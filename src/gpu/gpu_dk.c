/* gpu_dk.c -- the portable renderer's GPU layer on deko3D (docs/deko3d.md).
 *
 * One device, one graphics queue. Memory is deko3D's memory blocks, cut by a first-fit
 * allocator; buffers are ranges of them and a gpu_addr is the GPU address itself. Textures are
 * DkImages; table pools are runs of one device-wide image descriptor array and one sampler
 * descriptor array, which every recorder binds; a pipeline is the bound state, kept as one
 * record. Handles are indices + 1 into fixed tables, made with the device.
 *
 * Thread-safe where gpu.h says so (shaders and pipelines, made by the core's workers beside
 * the render thread): those take the device's lock. Everything else is the render thread's.
 */
/* From hazevauks/DemonSoulsNX @ 0621ef8, src/gpu/gpu_dk.c (MIT, (c) hazevauks).
 * Changed here since; the first changes were:
 *   - nx_paths.h is this port's (its folders on the SD card);
 *   - swap_exclusive and swap_hdr_offered, the two entries the newer GPU layer adds;
 *   - adapter says that the GPU is an integrated one (gpu_adapter_info.integrated);
 *   - swap_resize makes the images and the DkSwapchain again, where it answered 0 and
 *     did nothing;
 *   - the printf log stays: it is what says, in the NRO's log, what the GPU did.
 */
#if defined(PS3RECOMP_RSX_HAL) && defined(__SWITCH__)

#include <deko3d.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <switch.h>
#include "../platform/nx_system.h"
#include <malloc.h>
#include "../platform/nx_log.h"
#include "../platform/nx_paths.h"
#include "../platform/nx_waits.h"
#include "../platform/nx_salty.h"
#include "../platform/nx_display.h"

#include "gpu.h"
#include "gpu_cmd_ops.h"
#include "gpu_shader.h"
#include "gpu_dk_cmd.h"
#include "gpu_dk_sc.h"

#define MAX_BUFFERS    16384u
#define MAX_TEXTURES   16384u
#define MAX_VIEWS      32768u
#define MAX_SAMPLERS   2048u
#define MAX_SHADERS    4096u
#define MAX_LAYOUTS    128u
#define MAX_PIPELINES  8192u
#define MAX_QPOOLS     32u
#define MAX_HEAPS      512u
#define MAX_TPOOLS     32u
#define MAX_SLOTS      16u
#define MAX_IMAGES     4u
#define FENCES         256u
#define IMAGE_DESCS    (1u << 20)  /* the device's image descriptors, 32 MB. The core's SRV pool asks for
                                    * SRV_HEAP_SIZE = 32 + 2 × MAX_DRAWS(16384) × 16 + 1024 + 14 = 525 358
                                    * descriptors once frames are in flight (two window sets), so the old
                                    * 2^19 (524 288) refused the pool by 1 070 and the replay drew with no
                                    * SRV: `[D3D12] SRV heap creation failed` and a black image. */
#define SAMPLER_DESCS  4096u       /* the sampler handle's 12 bits */
#define CHUNK          (32u << 20)
#define CODE_SIZE      (16u << 20)
#define CMD_MEM        (1u << 20)
#define PUSH_UBO       256u        /* a CONST32 slot's uniform buffer */
#define FREES          4096u
#define INIT_MEM       (256u << 10)  /* the new targets' clears (init_target) */
#define INIT_BATCH     256u          /* clears a list holds before it is sent */

enum { MEM_GPU, MEM_UPLOAD, MEM_READBACK, MEM_IMAGE, MEM_KINDS };

/* The render thread's time inside the backend's commands, for gpu_dk_report (RSX_GPU_TIMES): only
 * the outermost command counts, so one that calls another is not counted twice. */
static uint64_t s_be_ticks;
static int s_be_depth;
static inline void be_end(uint64_t* t0)
{
    if (--s_be_depth == 0) s_be_ticks += armGetSystemTick() - *t0;
}
#define BE_SCOPE() uint64_t be_t0 __attribute__((cleanup(be_end))) = (s_be_depth++, armGetSystemTick())

/* An on/off setting from the environment (settings.txt), read once. */
static int knob(const char* name, int def)
{
    const char* e = getenv(name);
    return e && *e ? *e != '0' : def;
}

static uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

/* ---------------------------------------------------------------------------
 * Memory
 * -------------------------------------------------------------------------*/

typedef struct Range { uint32_t off, size; } Range;

typedef struct Chunk {
    DkMemBlock block;
    DkGpuAddr  gpu;
    uint8_t*   cpu;
    uint32_t   size, kind, used;
    Range*     free;
    uint32_t   nfree, capfree;
} Chunk;

typedef struct Alloc { uint32_t chunk, off, size; } Alloc;   /* chunk index + 1; 0 none */

/* ---------------------------------------------------------------------------
 * Objects
 * -------------------------------------------------------------------------*/

typedef struct Buf {
    uint32_t  live, memory, use;
    uint64_t  size;
    Alloc     a;
    DkGpuAddr gpu;
    uint8_t*  cpu;
} Buf;

typedef struct Tex {
    uint32_t      live, swap;
    DkImage       image;
    Alloc         a;               /* its own memory; none when placed or a swap chain's */
    DkImageFormat fmt;
    gpu_format    format;
    uint32_t      width, height, layers, mips, samples, use;
    uint32_t      views;           /* its first view, index + 1 */
    int           depth, stencil;  /* a depth format, and one with stencil */
    uint32_t      bpb, block;      /* bytes a texel (or 4x4 block) */
    /* Its last two sampled views' descriptors (write_tex, DESNX_DK_DESC_CACHE): a table entry rewritten with a
     * view this texture had before copies it instead of building the view and the descriptor again. */
    gpu_view_desc     dc_key[2];
    DkImageDescriptor dc[2];
    uint8_t           dc_n, dc_next;
} Tex;

typedef struct View {
    uint32_t      live;
    gpu_view_desc desc;
    DkImageView   view;
    uint32_t      tex, next;
} View;

typedef struct Smp {
    uint32_t            live;
    gpu_sampler_desc    desc;
    DkSamplerDescriptor sd;
} Smp;

typedef struct TPool {
    uint32_t       live, kind, count, base;
    gpu_view_desc* memo;           /* textures: what each entry holds (texture.id 0: empty) */
    uint32_t*      smemo;          /* samplers: the sampler each holds */
} TPool;

typedef struct Shd {
    uint32_t live, stage;
    DkShader shader;
    uint32_t hash, gprs, bytes;    /* the GPU profile's: its DKSH's hash, registers and size */
    uint32_t full;                 /* a lean pixel program's: the whole one's index + 1, once a pipeline needed it */
    uint64_t full_key;             /* ... and its key (gpu_dk_sc.h, gpu_dk_lean_tail), 0: this is a whole program */
    uint32_t waiting;              /* its program is not there (gpu_dk_wait) 1: being compiled; 2: that failed; 3: no draw needed it yet */
    void*    job;                  /* 3: what rsx_dk_wait_start takes */
} Shd;

typedef struct Lay {
    uint32_t        live;
    gpu_layout_desc desc;
    uint32_t        stages[GPU_MAX_SLOTS];   /* DkStageFlag_* that see each slot */
    uint32_t        static_desc[GPU_MAX_STATIC_SAMPLERS];   /* their sampler descriptors */
} Lay;

typedef struct Pipe {
    uint32_t            live, layout;
    DkShader const*     shaders[3];
    uint32_t            nshaders, stage_mask;
    DkRasterizerState   rast;
    DkMultisampleState  ms;
    DkColorState        color;
    DkColorWriteState   cw;
    DkBlendState        blend[4];
    DkDepthStencilState ds;
    DkVtxAttribState    attr[GPU_MAX_VERTEX_ATTRS];
    uint32_t            nattr, stride, nrt, strip_cut, depth_write;
    uint8_t             stencil_read, stencil_write, ready;   /* ready: none of its shaders waits any more */
} Pipe;

typedef struct QPool {
    uint32_t  live, type, count;
    Alloc     a;
    DkGpuAddr gpu;
} QPool;

typedef struct Heap {
    uint32_t   live;
    DkMemBlock block;
    uint64_t   size;
} Heap;

typedef struct Swap {
    uint32_t    live;
    DkSwapchain sc;
    DkMemBlock  mem;
    uint32_t    n, width, height;
    gpu_format  format;
    gpu_texture image[MAX_IMAGES];
    int         current;
    uint32_t    presents;
} Swap;

typedef struct Free { gpu_fence after; uint32_t kind, id; } Free;

/* The queue's flushes (each a kickoff, a request to nvservices), for nx_gpu_flushes. */
struct DkDev;
static void zc_probe(struct DkDev* dd);   /* (below, beside block()) */
static unsigned s_flushes;
/* DESNX_DK_LAZY_FLUSH (default 0): a submit without a signal is not flushed; the signal that follows it or the
 * present flushes both (a fence is only waited on once signalled, so flushed). Measured on the Lite (2026-12-09):
 * 600 flushes in 10 s either way, two a frame, so off. */
static int s_unflushed;
static int lazy_flush(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_LAZY_FLUSH");
        on = e && *e == '1';
    }
    return on;
}
unsigned nx_gpu_flushes(void) { return __atomic_exchange_n(&s_flushes, 0, __ATOMIC_RELAXED); }
enum { FREE_BUF, FREE_TEX };

/* A recorder. */
struct gpu_cmd {
    gpu_cmd_head  head;
    DkCmdBuf      cb;
    DkMemBlock    mem[8];          /* its command memory: the first, and more as it grows */
    uint32_t      nmem, used_mem;
    DkMemBlock    push;            /* the CONST32 slots' uniform buffers */
    DkGpuAddr     push_gpu;
    uint32_t      slot, open;
    DkCmdList     list;
    /* what is bound */
    uint32_t      layout;          /* index + 1 */
    uint32_t      pipeline;        /* index + 1 */
    gpu_table     table[GPU_MAX_SLOTS];
    uint32_t      tex_dirty;
    DkPrimitive   prim;
    DkImageView   rt[4], ds;
    uint32_t      nrt, has_ds;
    gpu_pass      pass;
    DkScissor     scissor;
    uint32_t      stencil_ref;
    uint32_t      barrier;         /* invalidate flags waiting for the next draw, clear or copy */
    uint32_t      desc_epoch;
    uint32_t      idx_size;        /* the bound index buffer's bytes per index */
    /* what DESNX_DK_DRAW_PROBE reads back (draw_probe) */
    DkGpuAddr     probe_vb, probe_ib, probe_cb[GPU_MAX_SLOTS];
    DkGpuAddr     raw_addr;        /* (DK_RAW_CHECK: the raw buffer bound last, and its size) */
    uint32_t      raw_size;
    uint32_t      vf_desc;         /* (DK_READ_CHECK: the last vf_desc pushed) */
    uint32_t      probe_stride;
    DkViewport    probe_vp;
    uint32_t      drawn;           /* targets written since the last barrier (pass_barrier) */
};

typedef struct DkDev {
    gpu_device  base;              /* first: a gpu_device* is this */
    DkDevice    dev;
    DkQueue     queue;
    Mutex       lock;
    uint32_t    lost;
    Chunk*      chunks;
    uint32_t    nchunks, capchunks;
    uint64_t    mem_used;
    /* descriptors */
    DkMemBlock  img_desc_mem, smp_desc_mem;
    DkImageDescriptor*   img_desc;
    DkSamplerDescriptor* smp_desc;
    DkGpuAddr   img_desc_gpu, smp_desc_gpu;
    uint32_t    img_desc_used, smp_desc_used;
    uint32_t    desc_epoch;
    DkImageDescriptor   empty_r8, empty_rgba8;   /* what an empty entry reads: zero */
    DkSamplerDescriptor empty_smp;
    gpu_texture dummy_r8, dummy_rgba8;
    /* shader code */
    DkMemBlock  code_mem;
    uint8_t*    code_cpu;
    uint32_t    code_used;
    /* tables */
    Buf*   buf;   uint32_t nbuf;   uint32_t* buf_free;  uint32_t nbuf_free;
    Tex*   tex;   uint32_t ntex;   uint32_t* tex_free;  uint32_t ntex_free;
    View*  view;  uint32_t nview;  uint32_t* view_free; uint32_t nview_free;
    uint8_t *buf_gen, *tex_gen, *view_gen;   /* each slot's generation (handle) */
    Smp*   smp;   uint32_t nsmp;
    Shd*   shd;   uint32_t nshd;   uint32_t* shd_free;  uint32_t nshd_free;
    Lay    lay[MAX_LAYOUTS];       uint32_t nlay;
    Pipe*  pipe;  uint32_t npipe;
    QPool  qpool[MAX_QPOOLS];      uint32_t nqpool;
    Heap   heap[MAX_HEAPS];        uint32_t nheap;
    TPool  tpool[MAX_TPOOLS];      uint32_t ntpool;
    Swap   swap[2];
    struct gpu_cmd cmd[MAX_SLOTS];
    uint32_t ncmd;
    /* the timeline */
    DkFence  fence[FENCES];
    uint64_t signalled, completed;
    Free     frees[FREES];
    uint32_t nfrees;
    uint32_t submits;
    /* the new targets' clears, sent before the next submit (init_target) */
    DkCmdBuf   init_cb;
    DkMemBlock init_mem;
    DkFence    init_fence;
    uint32_t   init_pending, init_fenced;
    uint32_t   targets_made;
    /* RSX_GPU_TIMES (gpu_ns): each recorder's first and last timestamp, 16-byte reports */
    DkMemBlock ts_mem;
    const volatile uint64_t* ts_cpu;
    DkGpuAddr  ts_gpu;
    uint64_t   gpu_ns_sum, gpu_ns_n;
    uint8_t    ts_live[MAX_SLOTS];
} DkDev;

#define DD(d) ((DkDev*)(d))

static const gpu_vt k_vt;
static const gpu_cmd_ops k_cmd_ops;

/* ---------------------------------------------------------------------------
 * The allocator
 * -------------------------------------------------------------------------*/

static uint32_t kind_flags(uint32_t kind)
{
    switch (kind) {
    case MEM_READBACK: return DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached;
    case MEM_IMAGE:    return DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    default:           return DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    }
}

static int chunk_new(DkDev* dd, uint32_t kind, uint32_t size)
{
    if (dd->nchunks == dd->capchunks) {
        const uint32_t cap = dd->capchunks ? dd->capchunks * 2 : 32;
        Chunk* c = realloc(dd->chunks, cap * sizeof *c);
        if (!c) return -1;
        dd->chunks = c;
        dd->capchunks = cap;
    }
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, dd->dev, (uint32_t)align_up(size, DK_MEMBLOCK_ALIGNMENT));
    m.flags = kind_flags(kind) | DkMemBlockFlags_ZeroFillInit;
    DkMemBlock b = nx_system_room(m.size) ? dkMemBlockCreate(&m) : NULL;   /* (deko3D aborts when memory is short) */
    if (!b) return -1;
    Chunk* c = &dd->chunks[dd->nchunks];
    memset(c, 0, sizeof *c);
    c->block = b;
    c->gpu = dkMemBlockGetGpuAddr(b);
    c->cpu = (uint8_t*)dkMemBlockGetCpuAddr(b);
    c->size = m.size;
    c->kind = kind;
    c->capfree = 16;
    c->free = malloc(c->capfree * sizeof *c->free);
    if (!c->free) { dkMemBlockDestroy(b); return -1; }
    c->free[0].off = 0;
    c->free[0].size = c->size;
    c->nfree = 1;
    return (int)dd->nchunks++;
}

static int chunk_take(Chunk* c, uint32_t size, uint32_t align, uint32_t* off)
{
    for (uint32_t i = 0; i < c->nfree; i++) {
        Range* r = &c->free[i];
        const uint32_t start = (uint32_t)align_up(r->off, align);
        if (start < r->off || start - r->off + (uint64_t)size > r->size) continue;
        const uint32_t before = start - r->off, after = r->size - before - size;
        if (before && after) {   /* split in two */
            if (c->nfree == c->capfree) {
                Range* f = realloc(c->free, c->capfree * 2 * sizeof *f);
                if (!f) return 0;
                c->free = f;
                c->capfree *= 2;
                r = &c->free[i];
            }
            memmove(&c->free[i + 2], &c->free[i + 1], (c->nfree - i - 1) * sizeof *r);
            c->free[i + 1].off = start + size;
            c->free[i + 1].size = after;
            r->size = before;
            c->nfree++;
        } else if (before) {
            r->size = before;
        } else if (after) {
            r->off = start + size;
            r->size = after;
        } else {
            memmove(r, r + 1, (c->nfree - i - 1) * sizeof *r);
            c->nfree--;
        }
        c->used += size;
        *off = start;
        return 1;
    }
    return 0;
}

static void chunk_give(Chunk* c, uint32_t off, uint32_t size)
{
    uint32_t i = 0;
    while (i < c->nfree && c->free[i].off < off) i++;
    const int prev = i > 0 && c->free[i - 1].off + c->free[i - 1].size == off;
    const int next = i < c->nfree && off + size == c->free[i].off;
    c->used -= size;
    if (prev && next) {
        c->free[i - 1].size += size + c->free[i].size;
        memmove(&c->free[i], &c->free[i + 1], (c->nfree - i - 1) * sizeof *c->free);
        c->nfree--;
    } else if (prev) {
        c->free[i - 1].size += size;
    } else if (next) {
        c->free[i].off = off;
        c->free[i].size += size;
    } else {
        if (c->nfree == c->capfree) {
            Range* f = realloc(c->free, c->capfree * 2 * sizeof *f);
            if (!f) return;   /* (the range is lost to the chunk, not to safety) */
            c->free = f;
            c->capfree *= 2;
        }
        memmove(&c->free[i + 1], &c->free[i], (c->nfree - i) * sizeof *c->free);
        c->free[i].off = off;
        c->free[i].size = size;
        c->nfree++;
    }
}

static Alloc mem_alloc(DkDev* dd, uint32_t kind, uint64_t size, uint32_t align)
{
    Alloc a = {0, 0, 0};
    if (!size) size = 1;
    size = align_up(size, 256);
    if (align < 256) align = 256;
    if (size > 0xFFFFF000u) return a;
    if (size <= CHUNK / 2)
        for (uint32_t i = 0; i < dd->nchunks; i++) {
            Chunk* c = &dd->chunks[i];
            if (c->kind != kind || c->size - c->used < size) continue;
            if (chunk_take(c, (uint32_t)size, align, &a.off)) {
                a.chunk = i + 1;
                a.size = (uint32_t)size;
                dd->mem_used += size;
                return a;
            }
        }
    const int n = chunk_new(dd, kind, size > CHUNK / 2 ? (uint32_t)align_up(size + align, DK_MEMBLOCK_ALIGNMENT) : CHUNK);
    if (n < 0) return a;
    if (chunk_take(&dd->chunks[n], (uint32_t)size, align, &a.off)) {
        a.chunk = (uint32_t)n + 1;
        a.size = (uint32_t)size;
        dd->mem_used += size;
    }
    return a;
}

static void mem_free(DkDev* dd, Alloc* a)
{
    if (!a->chunk) return;
    chunk_give(&dd->chunks[a->chunk - 1], a->off, a->size);
    dd->mem_used -= a->size;
    a->chunk = 0;
}

/* The chunk holding a GPU address, for the bytes a bind may read past it. */
static uint32_t bytes_from(DkDev* dd, DkGpuAddr addr, uint32_t cap)
{
    for (uint32_t i = 0; i < dd->nchunks; i++) {
        const Chunk* c = &dd->chunks[i];
        if (addr >= c->gpu && addr < c->gpu + c->size) {
            const uint64_t left = c->gpu + c->size - addr;
            return left < cap ? (uint32_t)left : cap;
        }
    }
    return cap;
}

/* ---------------------------------------------------------------------------
 * Formats
 * -------------------------------------------------------------------------*/

typedef struct Fmt { DkImageFormat dk; uint8_t bpb, block, depth, stencil; } Fmt;

/* use: a TYPELESS depth format is the depth image with GPU_USE_DS, a colour one without. */
static Fmt fmt_of(gpu_format f, uint32_t use)
{
    const int ds = (use & GPU_USE_DS) != 0;
    Fmt r = {DkImageFormat_None, 4, 0, 0, 0};
    switch (f) {
    case 2:  r.dk = DkImageFormat_RGBA32_Float; r.bpb = 16; break;
    case 6:  r.dk = DkImageFormat_RGB32_Float;  r.bpb = 12; break;
    case 10: r.dk = DkImageFormat_RGBA16_Float; r.bpb = 8; break;
    case 11: r.dk = DkImageFormat_RGBA16_Unorm; r.bpb = 8; break;
    case 16: r.dk = DkImageFormat_RG32_Float;   r.bpb = 8; break;
    case 19: case 20: r.dk = DkImageFormat_ZF32_X24S8; r.bpb = 8; r.depth = r.stencil = 1; break;
    case 21: case 22: r.dk = DkImageFormat_ZF32_X24S8; r.bpb = 8; r.depth = r.stencil = 1; break;
    case 24: r.dk = DkImageFormat_RGB10A2_Unorm; break;
    case 27: case 28: r.dk = DkImageFormat_RGBA8_Unorm; break;
    case 29: r.dk = DkImageFormat_RGBA8_Unorm_sRGB; break;
    case 34: r.dk = DkImageFormat_RG16_Float; break;
    case 35: r.dk = DkImageFormat_RG16_Unorm; break;
    case 39: if (ds) { r.dk = DkImageFormat_ZF32; r.depth = 1; } else r.dk = DkImageFormat_R32_Float; break;
    case 40: r.dk = DkImageFormat_ZF32; r.depth = 1; break;
    case 41: r.dk = DkImageFormat_R32_Float; break;
    case 42: r.dk = DkImageFormat_R32_Uint; break;
    case 44: case 45: case 46: case 47: r.dk = DkImageFormat_Z24S8; r.depth = r.stencil = 1; break;
    case 49: r.dk = DkImageFormat_RG8_Unorm; r.bpb = 2; break;
    case 54: r.dk = DkImageFormat_R16_Float; r.bpb = 2; break;
    case 55: r.dk = DkImageFormat_Z16; r.bpb = 2; r.depth = 1; break;
    case 56: r.dk = DkImageFormat_R16_Unorm; r.bpb = 2; break;
    case 57: r.dk = DkImageFormat_R16_Uint; r.bpb = 2; break;
    case 60: case 61: case 65: r.dk = DkImageFormat_R8_Unorm; r.bpb = 1; break;
    case 62: r.dk = DkImageFormat_R8_Uint; r.bpb = 1; break;
    case 70: case 71: r.dk = DkImageFormat_RGBA_BC1; r.bpb = 8; r.block = 1; break;
    case 73: case 74: r.dk = DkImageFormat_RGBA_BC2; r.bpb = 16; r.block = 1; break;
    case 76: case 77: r.dk = DkImageFormat_RGBA_BC3; r.bpb = 16; r.block = 1; break;
    case 85: r.dk = DkImageFormat_RGB565_Unorm; r.bpb = 2; break;
    case 86: r.dk = DkImageFormat_BGR5A1_Unorm; r.bpb = 2; break;
    case 87: r.dk = DkImageFormat_BGRA8_Unorm; break;
    case 88: r.dk = DkImageFormat_BGRX8_Unorm; break;
    case 90: case 91: r.dk = DkImageFormat_BGRA8_Unorm_sRGB; break;
    case 115: r.dk = DkImageFormat_RGBA4_Unorm; r.bpb = 2; break;
    default: break;
    }
    return r;
}

static uint32_t dk_format_support(gpu_device* d, gpu_format format, uint32_t samples)
{
    (void)d;
    const Fmt f = fmt_of(format, 0);
    const Fmt fd = fmt_of(format, GPU_USE_DS);
    if (fd.depth) return GPU_FMT_DS | GPU_FMT_SAMPLED | (samples > 1 ? GPU_FMT_MSAA : 0);
    if (f.dk == DkImageFormat_None) return 0;
    uint32_t bits = GPU_FMT_SAMPLED | GPU_FMT_FILTER;
    if (!f.block) bits |= GPU_FMT_RT | GPU_FMT_BLEND | (samples > 1 ? GPU_FMT_MSAA : 0);
    if (format == GPU_FORMAT_R8G8B8A8_UNORM || format == GPU_FORMAT_B8G8R8A8_UNORM) bits |= GPU_FMT_DISPLAY;
    return bits;
}

static DkImageSwizzle swz(uint32_t s)
{
    return s <= GPU_SWZ_A ? (DkImageSwizzle)(DkImageSwizzle_Red + s) : s == GPU_SWZ_ZERO ? DkImageSwizzle_Zero
                                                                                       : DkImageSwizzle_One;
}

/* ---------------------------------------------------------------------------
 * Handles
 * -------------------------------------------------------------------------*/

static uint32_t take(uint32_t* nused, uint32_t cap, uint32_t* free, uint32_t* nfree)
{
    if (free && *nfree) return free[--*nfree];
    if (*nused >= cap) return UINT32_MAX;
    return (*nused)++;
}

/* Handles (gpu.h): the slot + 1 below, the slot's generation in the top 8 bits. The generation
 * goes up each time a slot is freed, and a slot at 255 is retired, so a handle names one object
 * for the device's life. The core's table memo (write_tex) compares an entry by its description,
 * the texture's handle in it: with bare slots, a texture made in a slot just freed had the old
 * one's handle, the memo took the entry as written, and it kept the old image's address, size
 * and format (squares and stripes of other textures, and a stale picture in the water). */
static uint32_t handle(const uint8_t* gen, uint32_t i) { return GPU_HANDLE_MAKE(i, gen[i]); }

static int handle_ok(uint32_t id, uint32_t n, const uint8_t* gen)
{
    const uint32_t i = GPU_HANDLE_INDEX(id);
    return id && i < n && gen[i] == GPU_HANDLE_GEN(id);
}

static void slot_free(uint8_t* gen, uint32_t i, uint32_t* free, uint32_t* nfree)
{
    if (gen[i] == 255) return;   /* retired */
    gen[i]++;
    free[(*nfree)++] = i;
}

static Buf* buf_of(DkDev* dd, gpu_buffer b)
{
    Buf* r = handle_ok(b.id, dd->nbuf, dd->buf_gen) ? &dd->buf[GPU_HANDLE_INDEX(b.id)] : NULL;
    return r && r->live ? r : NULL;
}
static Tex* tex_of(DkDev* dd, gpu_texture t)
{
    Tex* r = handle_ok(t.id, dd->ntex, dd->tex_gen) ? &dd->tex[GPU_HANDLE_INDEX(t.id)] : NULL;
    return r && r->live ? r : NULL;
}
static View* view_of(DkDev* dd, gpu_view v)
{
    View* r = handle_ok(v.id, dd->nview, dd->view_gen) ? &dd->view[GPU_HANDLE_INDEX(v.id)] : NULL;
    return r && r->live ? r : NULL;
}

/* ---------------------------------------------------------------------------
 * The timeline
 * -------------------------------------------------------------------------*/

static void run_frees(DkDev* dd);

static uint64_t dk_fence_completed(gpu_device* d)
{
    DkDev* dd = DD(d);
    if (dd->lost) return UINT64_MAX;
    while (dd->completed < dd->signalled &&
           dkFenceWait(&dd->fence[(dd->completed + 1) % FENCES], 0) == DkResult_Success)
        dd->completed++;
    return dd->completed;
}

static int dk_fence_wait(gpu_device* d, gpu_fence f, uint32_t timeout_ms)
{
    DkDev* dd = DD(d);
    if (dd->lost || f <= dd->completed) return 0;
    if (f > dd->signalled) return 1;
    if (dkFenceWait(&dd->fence[f % FENCES], (int64_t)timeout_ms * 1000000) != DkResult_Success) return 1;
    dk_fence_completed(d);
    if (dd->completed < f) dd->completed = f;   /* (the ring's points pass in order) */
    return 0;
}

static gpu_fence dk_signal(gpu_device* d)
{
    DkDev* dd = DD(d);
    const uint64_t v = dd->signalled + 1;
    if (v - dd->completed >= FENCES) dk_fence_wait(d, v - FENCES + 1, 5000);   /* the ring's oldest point first */
    dkQueueSignalFence(dd->queue, &dd->fence[v % FENCES], true);
    dkQueueFlush(dd->queue);
    __atomic_fetch_add(&s_flushes, 1, __ATOMIC_RELAXED);
    s_unflushed = 0;
    dd->signalled = v;
    return v;
}

static void free_now(DkDev* dd, uint32_t kind, uint32_t id)
{
    const uint32_t i = GPU_HANDLE_INDEX(id);
    if (kind == FREE_BUF) {
        Buf* b = &dd->buf[i];
        mem_free(dd, &b->a);
        memset(b, 0, sizeof *b);
        slot_free(dd->buf_gen, i, dd->buf_free, &dd->nbuf_free);
        return;
    }
    Tex* t = &dd->tex[i];
    for (uint32_t v = t->views; v; ) {   /* (a texture's views: slots + 1) */
        View* vw = &dd->view[v - 1];
        const uint32_t next = vw->next;
        memset(vw, 0, sizeof *vw);
        slot_free(dd->view_gen, v - 1, dd->view_free, &dd->nview_free);
        v = next;
    }
    mem_free(dd, &t->a);
    memset(t, 0, sizeof *t);
    slot_free(dd->tex_gen, i, dd->tex_free, &dd->ntex_free);
}

/* Freed once the GPU has passed `after` (gpu.h); at once when it has, or when the list is full
 * (after waiting for it). */
static void defer_free(DkDev* dd, uint32_t kind, uint32_t id, gpu_fence after)
{
    if (after && after > dk_fence_completed(&dd->base)) {
        if (dd->nfrees < FREES) {
            dd->frees[dd->nfrees].after = after;
            dd->frees[dd->nfrees].kind = kind;
            dd->frees[dd->nfrees].id = id;
            dd->nfrees++;
            return;
        }
        dk_fence_wait(&dd->base, after, 5000);
    }
    free_now(dd, kind, id);
}

static void run_frees(DkDev* dd)
{
    const uint64_t done = dk_fence_completed(&dd->base);
    uint32_t keep = 0;
    for (uint32_t i = 0; i < dd->nfrees; i++) {
        const Free f = dd->frees[i];
        if (f.after <= done) free_now(dd, f.kind, f.id);
        else dd->frees[keep++] = f;
    }
    dd->nfrees = keep;
}

/* ---------------------------------------------------------------------------
 * The device
 * -------------------------------------------------------------------------*/

static void dk_destroy(gpu_device* d)
{
    DkDev* dd = DD(d);
    dkQueueWaitIdle(dd->queue);
    for (uint32_t i = 0; i < 2; i++)
        if (dd->swap[i].live) dkSwapchainDestroy(dd->swap[i].sc);
    for (uint32_t i = 0; i < dd->ncmd; i++) {
        dkCmdBufDestroy(dd->cmd[i].cb);
        for (uint32_t m = 0; m < dd->cmd[i].nmem; m++) dkMemBlockDestroy(dd->cmd[i].mem[m]);
        if (dd->cmd[i].push) dkMemBlockDestroy(dd->cmd[i].push);
    }
    dkQueueDestroy(dd->queue);
    for (uint32_t i = 0; i < 2; i++)
        if (dd->swap[i].mem) dkMemBlockDestroy(dd->swap[i].mem);
    for (uint32_t i = 0; i < dd->nheap; i++)
        if (dd->heap[i].block) dkMemBlockDestroy(dd->heap[i].block);
    for (uint32_t i = 0; i < dd->nchunks; i++) {
        dkMemBlockDestroy(dd->chunks[i].block);
        free(dd->chunks[i].free);
    }
    for (uint32_t i = 0; i < dd->ntpool; i++) {
        free(dd->tpool[i].memo);
        free(dd->tpool[i].smemo);
    }
    dkMemBlockDestroy(dd->code_mem);
    dkMemBlockDestroy(dd->img_desc_mem);
    dkMemBlockDestroy(dd->smp_desc_mem);
    dkDeviceDestroy(dd->dev);
    free(dd->chunks);
    free(dd->buf); free(dd->buf_free);
    free(dd->tex); free(dd->tex_free);
    free(dd->view); free(dd->view_free);
    free(dd->buf_gen); free(dd->tex_gen); free(dd->view_gen);
    free(dd->smp); free(dd->shd); free(dd->shd_free); free(dd->pipe);
    free(dd);
}

static void dk_adapter(gpu_device* d, gpu_adapter_info* out)
{
    (void)d;
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "NVIDIA Tegra X1 (Nintendo Switch)");
    snprintf(out->driver, sizeof out->driver, "deko3D");
    out->vendor = 0x10DE;
    out->integrated = 1;   /* (the GPU's memory is the system's, as D3D12's UMA) */
}

static uint32_t dk_lost(gpu_device* d)
{
    DkDev* dd = DD(d);
    if (!dd->lost && dkQueueIsInErrorState(dd->queue)) {
        dd->lost = GPU_DK_LOST_QUEUE;
        printf("[dk] the GPU queue is in its error state: the device is lost\n");
    }
    return dd->lost;
}

void gpu_dk_lose(gpu_device* d) { DD(d)->lost = GPU_DK_LOST_QUEUE; }

static void dk_wait_idle(gpu_device* d)
{
    DkDev* dd = DD(d);
    dkQueueWaitIdle(dd->queue);
    dd->completed = dd->signalled;
    run_frees(dd);
}

/* ---------------------------------------------------------------------------
 * Buffers
 * -------------------------------------------------------------------------*/

static gpu_buffer dk_buffer_create(gpu_device* d, const gpu_buffer_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_buffer none = {0};
    const uint32_t kind = desc->memory == GPU_MEM_READBACK ? MEM_READBACK
                          : desc->memory == GPU_MEM_UPLOAD ? MEM_UPLOAD : MEM_GPU;
    const uint32_t i = take(&dd->nbuf, MAX_BUFFERS, dd->buf_free, &dd->nbuf_free);
    if (i == UINT32_MAX) return none;
    Buf* b = &dd->buf[i];
    memset(b, 0, sizeof *b);
    b->a = mem_alloc(dd, kind, desc->size, 256);
    if (!b->a.chunk) {
        dd->buf_free[dd->nbuf_free++] = i;
        printf("[dk] buffer_create: no memory for %llu bytes (%s)\n", (unsigned long long)desc->size,
               desc->name ? desc->name : "?");
        return none;
    }
    const Chunk* c = &dd->chunks[b->a.chunk - 1];
    b->live = 1;
    b->memory = desc->memory;
    b->use = desc->use;
    b->size = desc->size;
    b->gpu = c->gpu + b->a.off;
    b->cpu = c->cpu + b->a.off;
    gpu_buffer h = {handle(dd->buf_gen, i)};
    return h;
}

static gpu_buffer dk_buffer_import_host(gpu_device* d, void* host, uint64_t size)
{
    (void)d; (void)host; (void)size;
    gpu_buffer none = {0};
    return none;   /* (no GPU_CAP_HOST_IMPORT: the guest window is not memory nvmap takes) */
}

static void dk_buffer_destroy(gpu_device* d, gpu_buffer b, gpu_fence after)
{
    DkDev* dd = DD(d);
    if (buf_of(dd, b)) defer_free(dd, FREE_BUF, b.id, after);
}

static void* dk_buffer_map(gpu_device* d, gpu_buffer b, uint64_t read_offset, uint64_t read_size)
{
    DkDev* dd = DD(d);
    Buf* bb = buf_of(dd, b);
    if (!bb) return NULL;
    if (bb->memory == GPU_MEM_READBACK && read_size) {
        const Chunk* c = &dd->chunks[bb->a.chunk - 1];
        dkMemBlockFlushCpuCache(c->block, bb->a.off + (uint32_t)read_offset, (uint32_t)read_size);
    }
    return bb->cpu;
}

static void dk_buffer_unmap(gpu_device* d, gpu_buffer b, uint64_t written_offset, uint64_t written_size)
{
    (void)d; (void)b; (void)written_offset; (void)written_size;   /* (upload memory is CPU-uncached) */
}

static gpu_addr dk_buffer_addr(gpu_device* d, gpu_buffer b)
{
    const Buf* bb = buf_of(DD(d), b);
    return bb ? bb->gpu : 0;
}

/* ---------------------------------------------------------------------------
 * The census
 *
 * DESNX_DK_CENSUS=1 (settings.txt): each kind of target the game makes, of copy it asks for and
 * of view that reads a texture as another format is named in the log once, the first time it
 * comes, with the submit it came in. For finding which of them shows as squares and stripes.
 * -------------------------------------------------------------------------*/

static uint32_t s_now;   /* submits so far, for the census's lines */

static int census_on(void)
{
    static int on = -1;
    if (on < 0) on = knob("DESNX_DK_CENSUS", 0);
    return on;
}

static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ull; }

/* 1 the first time key comes; 0 after, and once the table is full. */
static int census_new(uint64_t key)
{
    static uint64_t seen[4096];
    static uint32_t n;
    if (n >= 3072) return 0;
    key |= 1;
    uint32_t i = (uint32_t)(key ^ (key >> 31)) & 4095u;
    while (seen[i]) {
        if (seen[i] == key) return 0;
        i = (i + 1) & 4095u;
    }
    seen[i] = key;
    n++;
    return 1;
}

static uint64_t census_key(uint32_t what, const uint32_t* v, uint32_t n)
{
    uint64_t h = mix(0xcbf29ce484222325ull, what);
    for (uint32_t i = 0; i < n; i++) h = mix(h, v[i]);
    return h;
}

/* ---------------------------------------------------------------------------
 * Textures
 * -------------------------------------------------------------------------*/

static void layout_maker(DkDev* dd, const gpu_texture_desc* desc, const Fmt* f, DkImageLayoutMaker* m, uint32_t extra)
{
    dkImageLayoutMakerDefaults(m, dd->dev);
    const uint32_t layers = desc->layers ? desc->layers : 1;
    const uint32_t samples = desc->samples ? desc->samples : 1;
    m->type = samples > 1 ? (layers > 1 ? DkImageType_2DMSArray : DkImageType_2DMS)
                          : (layers > 1 ? DkImageType_2DArray : DkImageType_2D);
    m->format = f->dk;
    m->msMode = samples >= 8 ? DkMsMode_8x : samples >= 4 ? DkMsMode_4x : samples >= 2 ? DkMsMode_2x : DkMsMode_1x;
    m->dimensions[0] = desc->width ? desc->width : 1;
    m->dimensions[1] = desc->height ? desc->height : 1;
    m->dimensions[2] = layers;
    m->mipLevels = desc->mips ? desc->mips : 1;
    static int compress = -1;   /* DESNX_DK_COMPRESS=0 (settings.txt): targets without the hardware's compression */
    if (compress < 0) compress = knob("DESNX_DK_COMPRESS", 1);
    m->flags = extra;
    if (desc->use & (GPU_USE_RT | GPU_USE_DS))
        m->flags |= DkImageFlags_UsageRender | (compress ? DkImageFlags_HwCompression : 0);
    if (!f->block && !f->depth) m->flags |= DkImageFlags_Usage2DEngine;
}

static gpu_heap dk_heap_create(gpu_device* d, const gpu_heap_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_heap none = {0};
    if (dd->nheap >= MAX_HEAPS || !nx_system_room(desc->size + (128u << 20))) return none;   /* (the rest of the game needs some) */
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, dd->dev, (uint32_t)align_up(desc->size, DK_MEMBLOCK_ALIGNMENT));
    m.flags = kind_flags(MEM_IMAGE);
    DkMemBlock b = dkMemBlockCreate(&m);
    if (!b) return none;
    Heap* h = &dd->heap[dd->nheap];
    h->live = 1;
    h->block = b;
    h->size = desc->size;
    dd->mem_used += desc->size;
    gpu_heap r = {++dd->nheap};
    return r;
}

static void dk_texture_size(gpu_device* d, const gpu_texture_desc* desc, uint64_t* size, uint64_t* align)
{
    DkDev* dd = DD(d);
    const Fmt f = fmt_of(desc->format, desc->use);
    DkImageLayoutMaker m;
    layout_maker(dd, desc, &f, &m, 0);
    DkImageLayout l;
    dkImageLayoutInitialize(&l, &m);
    if (size) *size = dkImageLayoutGetSize(&l);
    if (align) *align = dkImageLayoutGetAlignment(&l);
}

/* GetCopyableFootprints as D3D12 lays out the formats (the null backend's arithmetic): rows of
 * row_pitch, a multiple of 256, from offsets that are multiples of 512; whole blocks for BC;
 * a planar depth's planes as R32 and R8. */
static uint64_t dk_texture_footprints(gpu_device* d, const gpu_texture_desc* desc, uint32_t first_sub, uint32_t n,
                                      uint64_t base_offset, gpu_footprint* out, uint32_t* rows, uint64_t* row_bytes)
{
    (void)d;
    const uint32_t mips = desc->mips ? desc->mips : 1u, layers = desc->layers ? desc->layers : 1u;
    const Fmt df = fmt_of(desc->format, GPU_USE_DS);
    const int planar = df.depth && df.stencil;
    uint64_t off = base_offset, end = base_offset;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t s = first_sub + i, mip = s % mips, plane = s / (mips * layers);
        uint32_t w = desc->width >> mip, h = desc->height >> mip;
        if (!w) w = 1;
        if (!h) h = 1;
        gpu_format pf = desc->format;
        uint32_t bytes;
        int block = 0;
        if (planar) {
            pf = plane ? (gpu_format)60 : GPU_FORMAT_R32_TYPELESS;
            bytes = plane ? 1 : 4;
        } else {
            const Fmt f = fmt_of(desc->format, desc->use);
            bytes = f.bpb ? f.bpb : 4;
            block = f.block;
        }
        uint32_t nrows = h;
        uint64_t rb = (uint64_t)w * bytes;
        if (block) {
            w = (w + 3) & ~3u;
            h = (h + 3) & ~3u;
            nrows = h / 4;
            rb = (uint64_t)(w / 4) * bytes;
        }
        const uint64_t pitch = align_up(rb, 256);
        off = align_up(off, 512);
        if (out) {
            out[i].offset = off;
            out[i].format = pf;
            out[i].width = w;
            out[i].height = h;
            out[i].depth = 1;
            out[i].row_pitch = (uint32_t)pitch;
        }
        if (rows) rows[i] = nrows;
        if (row_bytes) row_bytes[i] = rb;
        end = off + (uint64_t)(nrows - 1) * pitch + rb;
        off += (uint64_t)nrows * pitch;
    }
    return n ? end - base_offset : 0;
}

/* A new target starts as zeroes, as a D3D12 committed resource does: its memory may have held
 * another image, and on a compressed one the hardware's compression marks from it, which read
 * as squares and stripes of the old contents until every tile is drawn over. The clears go in a
 * list of their own, sent before the next submit (send_inits), so before anything that uses the
 * target. DESNX_DK_CLEAR_NEW=0 (settings.txt) leaves new targets as their memory was. */
static void send_inits(DkDev* dd)
{
    if (!dd->init_pending) return;
    dkCmdBufBarrier(dd->init_cb, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
    dkQueueSubmitCommands(dd->queue, dkCmdBufFinishList(dd->init_cb));
    dkQueueSignalFence(dd->queue, &dd->init_fence, true);
    dkQueueFlush(dd->queue);
    dd->init_fenced = 1;
    dd->init_pending = 0;
}

static void init_target(DkDev* dd, const Tex* t)
{
    static int on = -1;
    if (on < 0) on = knob("DESNX_DK_CLEAR_NEW", 1);
    if (!on || !dd->init_cb) return;
    DkCmdBuf cb = dd->init_cb;
    for (uint32_t mip = 0; mip < t->mips; mip++)
        for (uint32_t layer = 0; layer < t->layers; layer++) {
            if (dd->init_pending >= INIT_BATCH) send_inits(dd);
            if (!dd->init_pending) {   /* a new list */
                if (dd->init_fenced) dkFenceWait(&dd->init_fence, -1);   /* (its memory: the last list's) */
                dd->init_fenced = 0;
                dkCmdBufClear(cb);
                dkCmdBufAddMemory(cb, dd->init_mem, 0, INIT_MEM);
                dkCmdBufBarrier(cb, DkBarrier_Full, 0);   /* what used the memory before is done */
            }
            DkImageView v;
            dkImageViewDefaults(&v, &t->image);
            v.mipLevelOffset = (uint8_t)mip;
            v.mipLevelCount = 1;
            if (t->layers > 1) {
                v.type = t->samples > 1 ? DkImageType_2DMS : DkImageType_2D;
                v.layerOffset = (uint16_t)layer;
                v.layerCount = 1;
            }
            uint32_t w = t->width >> mip, h = t->height >> mip;
            DkScissor s = {0, 0, w ? w : 1, h ? h : 1};
            dkCmdBufSetScissors(cb, 0, &s, 1);
            if (t->depth) {
                dkCmdBufBindRenderTargets(cb, NULL, 0, &v);
                dkCmdBufClearDepthStencil(cb, true, 0.0f, t->stencil ? 0xFF : 0, 0);
            } else {
                DkImageView const* one = &v;
                dkCmdBufBindRenderTargets(cb, &one, 1, NULL);
                dkCmdBufClearColorFloat(cb, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 0.0f);
            }
            dd->init_pending++;
        }
}

static gpu_texture dk_texture_create(gpu_device* d, const gpu_texture_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_texture none = {0};
    const Fmt f = fmt_of(desc->format, desc->use);
    if (f.dk == DkImageFormat_None) {
        printf("[dk] texture_create: format %u is not mapped (%s)\n", desc->format, desc->name ? desc->name : "?");
        return none;
    }
    const uint32_t i = take(&dd->ntex, MAX_TEXTURES, dd->tex_free, &dd->ntex_free);
    if (i == UINT32_MAX) return none;
    Tex* t = &dd->tex[i];
    memset(t, 0, sizeof *t);
    DkImageLayoutMaker m;
    layout_maker(dd, desc, &f, &m, 0);
    DkImageLayout l;
    dkImageLayoutInitialize(&l, &m);
    const uint64_t size = dkImageLayoutGetSize(&l);
    const uint32_t align = dkImageLayoutGetAlignment(&l);
    if (desc->heap.id) {
        if (desc->heap.id > dd->nheap || desc->heap_offset + size > dd->heap[desc->heap.id - 1].size) {
            dd->tex_free[dd->ntex_free++] = i;
            return none;
        }
        dkImageInitialize(&t->image, &l, dd->heap[desc->heap.id - 1].block, (uint32_t)desc->heap_offset);
    } else {
        t->a = mem_alloc(dd, MEM_IMAGE, size, align);
        if (!t->a.chunk) {
            dd->tex_free[dd->ntex_free++] = i;
            printf("[dk] texture_create: no memory for %ux%u (%llu bytes, %s)\n", desc->width, desc->height,
                   (unsigned long long)size, desc->name ? desc->name : "?");
            return none;
        }
        dkImageInitialize(&t->image, &l, dd->chunks[t->a.chunk - 1].block, t->a.off);
    }
    t->live = 1;
    t->fmt = f.dk;
    t->format = desc->format;
    t->width = desc->width;
    t->height = desc->height;
    t->layers = desc->layers ? desc->layers : 1;
    t->mips = desc->mips ? desc->mips : 1;
    t->samples = desc->samples ? desc->samples : 1;
    t->use = desc->use;
    t->depth = f.depth;
    t->stencil = f.stencil;
    t->bpb = f.bpb;
    t->block = f.block;
    if (desc->use & (GPU_USE_RT | GPU_USE_DS)) {
        dd->targets_made++;
        const uint32_t k[] = {desc->format, t->width, t->height, t->layers, t->mips, t->samples, desc->use,
                              desc->heap.id != 0};
        if (census_on() && census_new(census_key(1, k, 8)))
            printf("[dk] census: target, format %u, %ux%u, %u layers, %u mips, %u samples, use %#x%s (submit %u)\n",
                   desc->format, t->width, t->height, t->layers, t->mips, t->samples, desc->use,
                   desc->heap.id ? ", placed" : "", s_now);
        init_target(dd, t);
    }
    gpu_texture h = {handle(dd->tex_gen, i)};
    return h;
}

static void dk_texture_destroy(gpu_device* d, gpu_texture t, gpu_fence after)
{
    DkDev* dd = DD(d);
    Tex* tt = tex_of(dd, t);
    if (!tt || tt->swap) return;
    defer_free(dd, FREE_TEX, t.id, after);
}

/* A DkImageView of a texture, for a view description (target, texture, or a copy's subresource). */
static void make_view(const Tex* t, const gpu_view_desc* v, DkImageView* out)
{
    dkImageViewDefaults(out, &t->image);
    if (v->format && v->format != t->format) {
        const Fmt f = fmt_of(v->format, v->kind == GPU_VIEW_DSV ? GPU_USE_DS : 0);
        if (f.dk != DkImageFormat_None && f.dk != t->fmt && !f.depth) out->format = f.dk;
    }
    if (t->depth && v->kind == GPU_VIEW_SRV &&
        (v->format == 47 || v->format == 22))   /* X24_TYPELESS_G8_UINT, X32_TYPELESS_G8X24_UINT */
        out->dsSource = DkDsSource_Stencil;
    if (v->kind == GPU_VIEW_SRV) {
        if (v->format == GPU_FORMAT_A8_UNORM) {
            out->swizzle[0] = out->swizzle[1] = out->swizzle[2] = DkImageSwizzle_Zero;
            out->swizzle[3] = DkImageSwizzle_Red;
        }
        if (v->swizzle && v->swizzle != GPU_SWIZZLE_IDENTITY) {
            DkImageSwizzle base[4];
            memcpy(base, out->swizzle, sizeof base);
            for (int c = 0; c < 4; c++) {
                const uint32_t s = GPU_SWIZZLE_GET(v->swizzle, c);
                out->swizzle[c] = s <= GPU_SWZ_A ? base[s] : swz(s);
            }
        }
        switch (v->dim) {
        case GPU_DIM_CUBE: out->type = DkImageType_Cubemap; break;
        case GPU_DIM_2D_ARRAY: out->type = DkImageType_2DArray; break;
        case GPU_DIM_2DMS: out->type = DkImageType_2DMS; break;
        default: if (t->layers > 1 && t->samples == 1) { out->type = DkImageType_2D; out->layerCount = 1; } break;
        }
        out->mipLevelOffset = (uint8_t)v->mip;
        out->mipLevelCount = v->mips ? v->mips : (uint8_t)(t->mips - v->mip);
    } else {
        out->mipLevelOffset = (uint8_t)v->mip;
        out->mipLevelCount = 1;
        if (t->layers > 1) {
            out->layerOffset = v->layer;
            out->layerCount = 1;
            out->type = t->samples > 1 ? DkImageType_2DMS : DkImageType_2D;
        }
    }
    if (census_on() && ((t->use & (GPU_USE_RT | GPU_USE_DS)) || (v->format && v->format != t->format))) {
        const uint32_t k[] = {t->format, v->format, v->kind, v->dim, v->swizzle, t->use & (GPU_USE_RT | GPU_USE_DS),
                              t->samples, t->layers > 1};
        if (census_new(census_key(2, k, 8)))
            printf("[dk] census: view, texture format %u (use %#x, %ux%u, %u layers) as %u, kind %u, dim %u, swizzle %#x "
                   "(submit %u)\n",
                   t->format, t->use, t->width, t->height, t->layers, v->format, v->kind, v->dim, v->swizzle, s_now);
    }
}

static gpu_view dk_view_get(gpu_device* d, const gpu_view_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_view none = {0};
    Tex* t = tex_of(dd, desc->texture);
    if (!t) return none;
    for (uint32_t v = t->views; v; v = dd->view[v - 1].next)
        if (!memcmp(&dd->view[v - 1].desc, desc, sizeof *desc)) {
            gpu_view h = {handle(dd->view_gen, v - 1)};
            return h;
        }
    const uint32_t i = take(&dd->nview, MAX_VIEWS, dd->view_free, &dd->nview_free);
    if (i == UINT32_MAX) return none;
    View* vw = &dd->view[i];
    memset(vw, 0, sizeof *vw);
    vw->live = 1;
    vw->desc = *desc;
    vw->tex = GPU_HANDLE_INDEX(desc->texture.id);
    make_view(t, desc, &vw->view);
    vw->next = t->views;
    t->views = i + 1;
    gpu_view h = {handle(dd->view_gen, i)};
    return h;
}

/* ---------------------------------------------------------------------------
 * Samplers and tables
 * -------------------------------------------------------------------------*/

static DkWrapMode wrap(uint32_t a)
{
    switch (a) {
    case GPU_ADDRESS_MIRROR: return DkWrapMode_MirroredRepeat;
    case GPU_ADDRESS_CLAMP: return DkWrapMode_ClampToEdge;
    case GPU_ADDRESS_BORDER: return DkWrapMode_ClampToBorder;
    case GPU_ADDRESS_MIRROR_ONCE: return DkWrapMode_MirrorClampToEdge;
    default: return DkWrapMode_Repeat;
    }
}

static void sampler_desc(DkDev* dd, const gpu_sampler_desc* s, DkSamplerDescriptor* out)
{
    (void)dd;
    DkSampler k;
    dkSamplerDefaults(&k);
    const uint32_t f = s->filter;
    const int aniso = GPU_FILTER_IS_ANISO(f);
    k.minFilter = (aniso || ((f >> 4) & 3)) ? DkFilter_Linear : DkFilter_Nearest;
    k.magFilter = (aniso || ((f >> 2) & 3)) ? DkFilter_Linear : DkFilter_Nearest;
    k.mipFilter = (aniso || (f & 3)) ? DkMipFilter_Linear : DkMipFilter_Nearest;
    k.wrapMode[0] = wrap(s->address_u);
    k.wrapMode[1] = wrap(s->address_v);
    k.wrapMode[2] = wrap(s->address_w);
    k.lodBias = s->mip_lod_bias;
    k.lodClampMin = s->min_lod;
    k.lodClampMax = s->max_lod > 1000.0f ? 1000.0f : s->max_lod;
    k.maxAnisotropy = aniso ? (float)(s->max_aniso ? s->max_aniso : 1) : 1.0f;
    if (((f >> 7) & 3) == GPU_REDUCE_COMPARE) {
        k.compareEnable = true;
        k.compareOp = (DkCompareOp)s->compare;   /* (the same numbers) */
    }
    for (int c = 0; c < 4; c++) k.borderColor[c].value_f = s->border[c];
    dkSamplerDescriptorInitialize(out, &k);
}

static gpu_sampler dk_sampler_get(gpu_device* d, const gpu_sampler_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_sampler none = {0};
    for (uint32_t i = 0; i < dd->nsmp; i++)
        if (!memcmp(&dd->smp[i].desc, desc, sizeof *desc)) {
            gpu_sampler h = {i + 1};
            return h;
        }
    if (dd->nsmp >= MAX_SAMPLERS) return none;
    Smp* s = &dd->smp[dd->nsmp];
    s->live = 1;
    s->desc = *desc;
    sampler_desc(dd, desc, &s->sd);
    gpu_sampler h = {++dd->nsmp};
    return h;
}

static gpu_table_pool dk_table_pool_create(gpu_device* d, const gpu_table_pool_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_table_pool none = {0};
    if (dd->ntpool >= MAX_TPOOLS || !desc->count) return none;
    TPool* p = &dd->tpool[dd->ntpool];
    memset(p, 0, sizeof *p);
    p->kind = desc->kind;
    p->count = desc->count;
    if (desc->kind == GPU_TABLE_TEX) {
        if (dd->img_desc_used + desc->count > IMAGE_DESCS) return none;
        p->base = dd->img_desc_used;
        dd->img_desc_used += desc->count;
        p->memo = calloc(desc->count, sizeof *p->memo);
        if (!p->memo) return none;
        for (uint32_t i = 0; i < desc->count; i++) dd->img_desc[p->base + i] = dd->empty_r8;
    } else {
        if (dd->smp_desc_used + desc->count > SAMPLER_DESCS) return none;
        p->base = dd->smp_desc_used;
        dd->smp_desc_used += desc->count;
        p->smemo = calloc(desc->count, sizeof *p->smemo);
        if (!p->smemo) return none;
        for (uint32_t i = 0; i < desc->count; i++) dd->smp_desc[p->base + i] = dd->empty_smp;
    }
    p->live = 1;
    dd->desc_epoch++;
    gpu_table_pool h = {++dd->ntpool};
    return h;
}

/* Two view descriptions that make the same view (each field; no padding compared). */
static int view_key_same(const gpu_view_desc* a, const gpu_view_desc* b)
{
    return a->texture.id == b->texture.id && a->kind == b->kind && a->dim == b->dim && a->flags == b->flags &&
           a->mips == b->mips && a->format == b->format && a->swizzle == b->swizzle && a->mip == b->mip &&
           a->layer == b->layer;
}

static void write_tex(DkDev* dd, TPool* p, uint32_t index, const gpu_view_desc* srv)
{
    if (!p || p->kind != GPU_TABLE_TEX || index >= p->count) return;
    gpu_view_desc* memo = &p->memo[index];
    if (srv) {
        if (memo->texture.id && gpu_view_memo_same(memo, srv, srv->swizzle ? srv->swizzle : GPU_SWIZZLE_IDENTITY))
            return;
        const Tex* t = tex_of(dd, srv->texture);
        if (!t) {
            dd->img_desc[p->base + index] = dd->empty_rgba8;
            memset(memo, 0, sizeof *memo);
        } else {
            gpu_view_desc k = *srv;
            k.kind = GPU_VIEW_SRV;
            Tex* tw = (Tex*)t;
            static int dcache = -1;
            if (dcache < 0) {
                const char* e = getenv("DESNX_DK_DESC_CACHE");
                dcache = !(e && *e == '0');
            }
            int hit = -1;
            if (dcache)
                for (int i = 0; i < tw->dc_n; i++)
                    if (view_key_same(&tw->dc_key[i], &k)) { hit = i; break; }
            if (hit >= 0) {
                dd->img_desc[p->base + index] = tw->dc[hit];
            } else {
                DkImageView v;
                make_view(t, &k, &v);
                dkImageDescriptorInitialize(&dd->img_desc[p->base + index], &v, false, false);
                if (dcache) {
                    const int i = tw->dc_n < 2 ? tw->dc_n++ : (tw->dc_next++ & 1);
                    tw->dc_key[i] = k;
                    tw->dc[i] = dd->img_desc[p->base + index];
                }
            }
            *memo = *srv;
            if (!memo->swizzle) memo->swizzle = GPU_SWIZZLE_IDENTITY;
        }
    } else {
        dd->img_desc[p->base + index] = dd->empty_rgba8;
        memset(memo, 0, sizeof *memo);
    }
    dd->desc_epoch++;
}

static void dk_table_write_tex(gpu_device* d, gpu_table_pool pool, uint32_t index, const gpu_view_desc* srv)
{
    BE_SCOPE();
    DkDev* dd = DD(d);
    write_tex(dd, pool.id && pool.id <= dd->ntpool ? &dd->tpool[pool.id - 1] : NULL, index, srv);
}

static void dk_table_write_sampler(gpu_device* d, gpu_table_pool pool, uint32_t index, gpu_sampler s)
{
    BE_SCOPE();
    DkDev* dd = DD(d);
    TPool* p = pool.id && pool.id <= dd->ntpool ? &dd->tpool[pool.id - 1] : NULL;
    if (!p || p->kind != GPU_TABLE_SAMPLER || index >= p->count) return;
    if (p->smemo[index] == s.id) return;
    dd->smp_desc[p->base + index] = s.id && s.id <= dd->nsmp ? dd->smp[s.id - 1].sd : dd->empty_smp;
    p->smemo[index] = s.id;
    dd->desc_epoch++;
}

static gpu_table_writer dk_table_writer_get(gpu_device* d, gpu_table_pool pool)
{
    (void)d;
    gpu_table_writer w = {pool.id};
    return w;
}

static void dk_table_writer_tex(gpu_device* d, gpu_table_writer w, uint32_t index, const gpu_view_desc* srv)
{
    BE_SCOPE();
    DkDev* dd = DD(d);
    write_tex(dd, w.v && w.v <= dd->ntpool ? &dd->tpool[w.v - 1] : NULL, index, srv);
}

/* A table: its kind in bit 48, its first descriptor's index + 1 below. */
static gpu_table dk_table_ref(gpu_device* d, gpu_table_pool pool, uint32_t index)
{
    DkDev* dd = DD(d);
    gpu_table t = {0};
    if (!pool.id || pool.id > dd->ntpool) return t;
    const TPool* p = &dd->tpool[pool.id - 1];
    if (index >= p->count) return t;
    t.v = ((uint64_t)p->kind << 48) | (uint64_t)(p->base + index + 1);
    return t;
}

/* ---------------------------------------------------------------------------
 * Shaders, layouts, pipelines
 * -------------------------------------------------------------------------*/

static int dk_compile_hook(gpu_device* d, const void* request, void* result)
{
    (void)d; (void)request; (void)result;
    return 0;   /* (the instance file compiles: rsxc_dk.c's rc_be_sc_compile) */
}

/* A DKSH into code memory and the shader at index i; under dd->lock. */
static int shader_put(DkDev* dd, uint32_t i, const void* bytes, size_t size)
{
    const uint32_t at = (uint32_t)align_up(dd->code_used, DK_SHADER_CODE_ALIGNMENT);
    if (at + size + DK_SHADER_CODE_UNUSABLE_SIZE > CODE_SIZE) {
        printf("[dk] shader_create: no room for a shader of %llu bytes\n", (unsigned long long)size);
        return 0;
    }
    memcpy(dd->code_cpu + at, bytes, size);
    dd->code_used = at + (uint32_t)size;
    Shd* s = &dd->shd[i];
    DkShaderMaker m;
    dkShaderMakerDefaults(&m, dd->code_mem, at);
    dkShaderInitialize(&s->shader, &m);
    if (!dkShaderIsValid(&s->shader)) {
        printf("[dk] shader_create: the DKSH was not taken\n");
        return 0;
    }
    s->hash = 2166136261u;
    for (uint64_t k = 0; k < size; k++) s->hash = (s->hash ^ ((const uint8_t*)bytes)[k]) * 16777619u;
    s->bytes = (uint32_t)size;
    /* (dksh.h: the programs' offset is the header's fifth word, the registers a program's third) */
    const uint32_t* h = bytes;
    s->gprs = h[4] + 12 <= size ? *(const uint32_t*)((const uint8_t*)bytes + h[4] + 8) : 0;
    return 1;
}

static gpu_shader dk_shader_create(gpu_device* d, const gpu_shader_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_shader none = {0};
    if (desc->code != GPU_CODE_DKSH || !desc->bytes || !desc->size) return none;
    uint64_t size = desc->size, full_key = 0;
    gpu_dk_wait wait = {0};
    gpu_dk_lean_tail tail;   /* (a lean pixel program's) */
    if (size == sizeof wait) memcpy(&wait, desc->bytes, sizeof wait);
    if (wait.magic == GPU_DK_WAIT_MAGIC) full_key = wait.full_key;
    else if (size > sizeof tail) {
        memcpy(&tail, (const uint8_t*)desc->bytes + size - sizeof tail, sizeof tail);
        if (tail.magic == GPU_DK_LEAN_MAGIC) { size -= sizeof tail; full_key = tail.full_key; }
    }
    mutexLock(&dd->lock);
    const uint32_t i = take(&dd->nshd, MAX_SHADERS, dd->shd_free, &dd->nshd_free);
    if (i == UINT32_MAX) {
        mutexUnlock(&dd->lock);
        printf("[dk] shader_create: more than %u shaders\n", (unsigned)MAX_SHADERS);
        return none;
    }
    Shd* s = &dd->shd[i];
    memset(s, 0, sizeof *s);
    s->waiting = wait.magic == GPU_DK_WAIT_MAGIC ? 3 : 0;
    s->job = wait.job;
    if (!s->waiting && !shader_put(dd, i, desc->bytes, size)) {
        dd->shd_free[dd->nshd_free++] = i;
        mutexUnlock(&dd->lock);
        return none;
    }
    s->live = 1;
    s->stage = desc->stage;
    s->full_key = full_key;
    mutexUnlock(&dd->lock);
    gpu_shader h = {i + 1};
    return h;
}
void gpu_dk_shader_fill(gpu_device* d, uint32_t i, const void* dksh, size_t size)   /* gpu_dk_sc.h; the compiling thread's */
{
    DkDev* dd = DD(d);
    mutexLock(&dd->lock);
    const int ok = dksh && shader_put(dd, i, dksh, size);
    __atomic_store_n(&dd->shd[i].waiting, ok ? 0u : 2u, __ATOMIC_RELEASE);
    mutexUnlock(&dd->lock);
}
/* A pipeline about to draw: 1 when its programs are all there. Those that are not are compiled from now on, and not from
 * their creation: the core makes each vertex program for any vertex format first, then for the draw's, and only the
 * second one draws (29 programs of 1 s compiled for nothing, 2026-12-23). */
static int pipe_ready(gpu_device* d, Pipe* p)
{
    int ready = 1;
    for (uint32_t i = 0; i < p->nshaders; i++) {
        Shd* const s = (Shd*)((char*)p->shaders[i] - offsetof(Shd, shader));
        uint32_t w = __atomic_load_n(&s->waiting, __ATOMIC_ACQUIRE);
        if (!w) continue;
        ready = 0;
        if (w == 3 && __atomic_compare_exchange_n(&s->waiting, &w, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            rsx_dk_wait_start(s->job, d, (uint32_t)(s - DD(d)->shd));
    }
    if (ready) p->ready = 1;
    return ready;
}

static void dk_shader_destroy(gpu_device* d, gpu_shader s)
{
    (void)d; (void)s;   /* (its code stays in code memory: pipelines made from it keep using it) */
}

static uint32_t vis_stages(uint32_t vis)
{
    switch (vis) {
    case GPU_VIS_VERTEX: return DkStageFlag_Vertex;
    case GPU_VIS_GEOMETRY: return DkStageFlag_Geometry;
    case GPU_VIS_PIXEL: return DkStageFlag_Fragment;
    default: return DkStageFlag_Vertex | DkStageFlag_Geometry | DkStageFlag_Fragment;
    }
}

static gpu_layout dk_layout_create(gpu_device* d, const gpu_layout_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_layout none = {0};
    mutexLock(&dd->lock);
    for (uint32_t i = 0; i < dd->nlay; i++)
        if (!memcmp(&dd->lay[i].desc, desc, sizeof *desc)) {
            mutexUnlock(&dd->lock);
            gpu_layout h = {i + 1};
            return h;
        }
    if (dd->nlay >= MAX_LAYOUTS || dd->smp_desc_used + desc->nstatic > SAMPLER_DESCS) {
        mutexUnlock(&dd->lock);
        return none;
    }
    Lay* l = &dd->lay[dd->nlay];
    memset(l, 0, sizeof *l);
    l->desc = *desc;
    for (uint32_t s = 0; s < desc->nslots && s < GPU_MAX_SLOTS; s++) l->stages[s] = vis_stages(desc->slot[s].visibility);
    for (uint32_t s = 0; s < desc->nstatic && s < GPU_MAX_STATIC_SAMPLERS; s++) {
        l->static_desc[s] = dd->smp_desc_used++;
        sampler_desc(dd, &desc->statics[s].desc, &dd->smp_desc[l->static_desc[s]]);
    }
    l->live = 1;
    dd->desc_epoch++;
    gpu_layout h = {++dd->nlay};
    mutexUnlock(&dd->lock);
    return h;
}

static int vtx_format(gpu_format f, DkVtxAttribState* a)
{
    a->isBgra = 0;
    switch (f) {
    case 2:  a->size = DkVtxAttribSize_4x32; a->type = DkVtxAttribType_Float; return 1;
    case 6:  a->size = DkVtxAttribSize_3x32; a->type = DkVtxAttribType_Float; return 1;
    case 16: a->size = DkVtxAttribSize_2x32; a->type = DkVtxAttribType_Float; return 1;
    case 41: a->size = DkVtxAttribSize_1x32; a->type = DkVtxAttribType_Float; return 1;
    case 42: a->size = DkVtxAttribSize_1x32; a->type = DkVtxAttribType_Uint; return 1;
    case 10: a->size = DkVtxAttribSize_4x16; a->type = DkVtxAttribType_Float; return 1;
    case 34: a->size = DkVtxAttribSize_2x16; a->type = DkVtxAttribType_Float; return 1;
    case 28: a->size = DkVtxAttribSize_4x8; a->type = DkVtxAttribType_Unorm; return 1;
    case 87: a->size = DkVtxAttribSize_4x8; a->type = DkVtxAttribType_Unorm; a->isBgra = 1; return 1;
    case 49: a->size = DkVtxAttribSize_2x8; a->type = DkVtxAttribType_Unorm; return 1;
    default: return 0;
    }
}

static DkBlendFactor blend_factor(uint8_t f)
{
    if (f == GPU_BLEND_BLEND_FACTOR) return DkBlendFactor_ConstColor;
    if (f == GPU_BLEND_INV_BLEND_FACTOR) return DkBlendFactor_InvConstColor;
    return (DkBlendFactor)f;   /* (D3D12's other numbers are deko3D's) */
}

/* Whether a lean pixel program (rsxc_dk.c, dk_lean_ps: one colour, limited to [0, 1]) draws what the whole one does into
 * these targets: at most one, of fixed point. */
static int lean_target(const gpu_pipeline_desc* desc)
{
    if (!desc->nrt) return 1;
    if (desc->nrt > 1) return 0;
    switch (desc->rt_format[0]) {
    case GPU_FORMAT_R8G8B8A8_UNORM: case GPU_FORMAT_R8G8B8A8_UNORM_SRGB: case GPU_FORMAT_B8G8R8A8_UNORM:
    case GPU_FORMAT_B8G8R8A8_UNORM_SRGB: case GPU_FORMAT_B8G8R8X8_UNORM: case GPU_FORMAT_B5G6R5_UNORM:
    case GPU_FORMAT_B5G5R5A1_UNORM: case GPU_FORMAT_B4G4R4A4_UNORM: case GPU_FORMAT_R10G10B10A2_UNORM:
    case GPU_FORMAT_R16G16B16A16_UNORM: case GPU_FORMAT_R16G16_UNORM: case GPU_FORMAT_R16_UNORM:
    case GPU_FORMAT_R8G8_UNORM: case GPU_FORMAT_R8_UNORM: return 1;
    default: return 0;
    }
}
/* The whole program of the lean one at index i (made once), or the lean one when it cannot be made. */
static uint32_t full_ps(gpu_device* d, uint32_t i)
{
    DkDev* dd = DD(d);
    mutexLock(&dd->lock);
    const uint32_t had = dd->shd[i].full;
    const uint64_t key = dd->shd[i].full_key;
    mutexUnlock(&dd->lock);
    if (had) return had - 1;
    void* code = NULL;
    size_t size = 0;
    gpu_shader f = {0};
    if (rsx_dk_full_ps(key, &code, &size)) {
        gpu_shader_desc sd;
        memset(&sd, 0, sizeof sd);
        sd.stage = dd->shd[i].stage;
        sd.code = GPU_CODE_DKSH;
        sd.bytes = code;
        sd.size = size;
        f = dk_shader_create(d, &sd);
        free(code);
    }
    static uint32_t said;
    if (said++ < 40) printf("[dk] pixel program %016llx: %s\n", (unsigned long long)key,
                            f.id ? "the whole one, for more than one target or a float one"
                                 : "the whole one could not be made: its lean one used");
    mutexLock(&dd->lock);
    dd->shd[i].full = f.id ? f.id : i + 1;
    mutexUnlock(&dd->lock);
    return dd->shd[i].full - 1;
}

static gpu_pipeline dk_pipeline_create(gpu_device* d, const gpu_pipeline_desc* desc, uint32_t flags, uint32_t* how)
{
    DkDev* dd = DD(d);
    gpu_pipeline none = {0};
    if (how) *how = GPU_PIPELINE_FAILED;
    gpu_shader sh[3] = {desc->vs, desc->gs, desc->ps};
    const uint32_t stage_of[3] = {DkStageFlag_Vertex, DkStageFlag_Geometry, DkStageFlag_Fragment};
    if (!desc->vs.id) return none;
    if (flags & GPU_PIPELINE_STORE_ONLY) {
        if (how) *how = GPU_PIPELINE_COMPILED;
        return none;
    }
    if (sh[2].id && sh[2].id <= dd->nshd && dd->shd[sh[2].id - 1].full_key && !lean_target(desc))
        sh[2].id = full_ps(d, sh[2].id - 1) + 1;
    mutexLock(&dd->lock);
    if (dd->npipe >= MAX_PIPELINES) { mutexUnlock(&dd->lock); return none; }
    Pipe* p = &dd->pipe[dd->npipe];
    memset(p, 0, sizeof *p);
    for (int s = 0; s < 3; s++) {
        if (!sh[s].id) continue;
        if (sh[s].id > dd->nshd || !dd->shd[sh[s].id - 1].live) { mutexUnlock(&dd->lock); return none; }
        p->shaders[p->nshaders++] = &dd->shd[sh[s].id - 1].shader;
        p->stage_mask |= stage_of[s];
    }
    if (!(p->stage_mask & DkStageFlag_Geometry)) p->stage_mask |= DkStageFlag_Geometry;   /* (unbinds a GS left bound) */
    p->stage_mask |= DkStageFlag_Fragment;
    p->layout = desc->layout.id;

    dkRasterizerStateDefaults(&p->rast);
    p->rast.cullMode = desc->cull == GPU_CULL_FRONT ? DkFace_Front : desc->cull == GPU_CULL_BACK ? DkFace_Back : DkFace_None;
    p->rast.frontFace = desc->front_ccw ? DkFrontFace_CCW : DkFrontFace_CW;
    p->rast.depthClampEnable = desc->depth_clip ? 0 : 1;

    dkMultisampleStateDefaults(&p->ms);
    const uint32_t samples = desc->samples ? desc->samples : 1;
    p->ms.mode = samples >= 8 ? DkMsMode_8x : samples >= 4 ? DkMsMode_4x : samples >= 2 ? DkMsMode_2x : DkMsMode_1x;
    p->ms.rasterizerMode = p->ms.mode;

    dkColorStateDefaults(&p->color);
    dkColorWriteStateDefaults(&p->cw);
    p->nrt = desc->nrt > 4 ? 4 : desc->nrt;
    for (uint32_t t = 0; t < 4; t++) {
        dkBlendStateDefaults(&p->blend[t]);
        dkBlendStateSetOps(&p->blend[t], (DkBlendOp)(desc->blend.op ? desc->blend.op : 1),
                           (DkBlendOp)(desc->blend.op_alpha ? desc->blend.op_alpha : 1));
        dkBlendStateSetFactors(&p->blend[t], blend_factor(desc->blend.src ? desc->blend.src : 2),
                               blend_factor(desc->blend.dst ? desc->blend.dst : 1),
                               blend_factor(desc->blend.src_alpha ? desc->blend.src_alpha : 2),
                               blend_factor(desc->blend.dst_alpha ? desc->blend.dst_alpha : 1));
        dkColorStateSetBlendEnable(&p->color, t, desc->blend.enable && t < p->nrt);
        dkColorWriteStateSetMask(&p->cw, t, t < p->nrt ? desc->blend.write_mask : 0);
    }

    dkDepthStencilStateDefaults(&p->ds);
    p->ds.depthTestEnable = desc->depth_test ? 1 : 0;
    p->ds.depthWriteEnable = desc->depth_write ? 1 : 0;
    p->ds.depthCompareOp = (DkCompareOp)(desc->depth_func ? desc->depth_func : GPU_CMP_LESS);
    p->depth_write = desc->depth_write;
    if (desc->stencil_test) {
        p->ds.stencilTestEnable = 1;
        p->ds.stencilFrontFailOp = (DkStencilOp)desc->stencil_front.fail;
        p->ds.stencilFrontPassOp = (DkStencilOp)desc->stencil_front.pass;
        p->ds.stencilFrontDepthFailOp = (DkStencilOp)desc->stencil_front.depth_fail;
        p->ds.stencilFrontCompareOp = (DkCompareOp)desc->stencil_front.func;
        p->ds.stencilBackFailOp = (DkStencilOp)desc->stencil_back.fail;
        p->ds.stencilBackPassOp = (DkStencilOp)desc->stencil_back.pass;
        p->ds.stencilBackDepthFailOp = (DkStencilOp)desc->stencil_back.depth_fail;
        p->ds.stencilBackCompareOp = (DkCompareOp)desc->stencil_back.func;
        p->stencil_read = desc->stencil_read_mask;
        p->stencil_write = desc->stencil_write_mask;
    }

    p->nattr = desc->vertex.count > GPU_MAX_VERTEX_ATTRS ? GPU_MAX_VERTEX_ATTRS : desc->vertex.count;
    p->stride = desc->vertex.stride;
    for (uint32_t a = 0; a < p->nattr; a++) {
        DkVtxAttribState* v = &p->attr[a];
        memset(v, 0, sizeof *v);
        v->bufferId = 0;
        v->offset = desc->vertex.attr[a].offset;
        if (!vtx_format(desc->vertex.attr[a].format, v)) {
            mutexUnlock(&dd->lock);
            printf("[dk] pipeline_create: vertex format %u is not mapped\n", desc->vertex.attr[a].format);
            return none;
        }
    }
    p->strip_cut = desc->strip_cut;
    p->live = 1;
    gpu_pipeline h = {++dd->npipe};
    mutexUnlock(&dd->lock);
    if (how) *how = GPU_PIPELINE_COMPILED;
    return h;
}

static int dk_pipeline_cache_load(gpu_device* d, const char* path) { (void)d; (void)path; return GPU_PIPELINE_CACHE_NONE; }
static int dk_pipeline_cache_save(gpu_device* d, const char* path) { (void)d; (void)path; return 0; }

static gpu_query_pool dk_query_pool_create(gpu_device* d, uint32_t type, uint32_t count)
{
    DkDev* dd = DD(d);
    gpu_query_pool none = {0};
    if (dd->nqpool >= MAX_QPOOLS || !count) return none;
    QPool* q = &dd->qpool[dd->nqpool];
    (void)chunk_new(dd, MEM_GPU, (uint32_t)align_up((uint64_t)count * 16, DK_MEMBLOCK_ALIGNMENT)); q->a = mem_alloc(dd, MEM_GPU, (uint64_t)count * 16, 256);   /* (a block its size: the first pool comes in play, and a 32 MB one is 16 ms of the drawing thread) */
    if (!q->a.chunk) return none;
    q->gpu = dd->chunks[q->a.chunk - 1].gpu + q->a.off;
    q->type = type;
    q->count = count;
    q->live = 1;
    gpu_query_pool h = {++dd->nqpool};
    return h;
}

/* ---------------------------------------------------------------------------
 * Recorders and submits
 * -------------------------------------------------------------------------*/

static void add_mem(void* user, DkCmdBuf cb, size_t min_size)
{
    gpu_cmd* c = (gpu_cmd*)user;
    DkDev* dd = DD(c->head.dev);
    if (c->used_mem < c->nmem) {   /* one it had before: begun again, it is free */
        dkCmdBufAddMemory(cb, c->mem[c->used_mem], 0, dkMemBlockGetSize(c->mem[c->used_mem]));
        c->used_mem++;
        return;
    }
    if (c->nmem == sizeof c->mem / sizeof c->mem[0]) {
        printf("[dk] a recorder ran out of command memory\n");
        return;
    }
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, dd->dev, (uint32_t)align_up(min_size > CMD_MEM ? min_size : CMD_MEM, DK_MEMBLOCK_ALIGNMENT));
    DkMemBlock b = dkMemBlockCreate(&m);
    if (!b) return;
    c->mem[c->nmem++] = b;
    c->used_mem = c->nmem;
    dkCmdBufAddMemory(cb, b, 0, m.size);
}

static void bind_descriptors(gpu_cmd* c)
{
    DkDev* dd = DD(c->head.dev);
    dkCmdBufBindImageDescriptorSet(c->cb, dd->img_desc_gpu, IMAGE_DESCS);
    dkCmdBufBindSamplerDescriptorSet(c->cb, dd->smp_desc_gpu, SAMPLER_DESCS);
    c->desc_epoch = dd->desc_epoch;
}

static void trace(gpu_cmd* c, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

/* ---------------------------------------------------------------------------
 * The GPU's profile (DESNX_GPU_PROFILE=1: by targets, 2: and by fragment program, 4: and the pixels shaded and passed)
 *
 * The GPU writes the time each time what is drawn changes; once the recording is done (its slot is recorded again) the
 * differences go to one line for each kind of work, and the log gets the dearest every 10 seconds, in ms an image. A
 * time is when the work before it was done, so a line has the waits for its targets' last work in it too: compare
 * lines, and the total against the GPU's time with the profile off.
 * -------------------------------------------------------------------------*/

#define PROF_MARKS  4096u       /* a recording */
#define PROF_KINDS  1024u
enum { PROF_DRAW = 1, PROF_CLEAR, PROF_COPY, PROF_END };

typedef struct ProfKind {
    uint32_t kind, fs, w, h, fmt, nrt, depth, gprs, bytes, blend, ztest;
    uint64_t ns, shaded, passed;   /* (the last two: level 4) */
    uint32_t marks, draws;
} ProfKind;

static int        s_gp_on = -1;
static DkMemBlock s_gp_mem;
static const volatile uint64_t* s_gp_cpu;
static DkGpuAddr  s_gp_gpu;
static ProfKind   s_gp[PROF_KINDS];
static uint32_t   s_gp_n, s_gp_images;
static uint16_t   s_gp_mark[MAX_SLOTS][PROF_MARKS];
static uint32_t   s_gp_marks[MAX_SLOTS], s_gp_last[MAX_SLOTS];
static Mutex      s_gp_lock;

static DkMemBlock block(DkDev* dd, uint32_t size, uint32_t flags);

static uint32_t prof_kind(const ProfKind* k)
{
    for (uint32_t i = 0; i < s_gp_n; i++)
        if (!memcmp(&s_gp[i], k, offsetof(ProfKind, ns))) return i;
    if (s_gp_n == PROF_KINDS) return PROF_KINDS - 1;
    s_gp[s_gp_n] = *k;
    return s_gp_n++;
}

static void prof_mark(gpu_cmd* c, uint32_t kind)
{
    const uint32_t slot = c->slot;
    if (s_gp_last[slot] == kind + 1 || s_gp_marks[slot] == PROF_MARKS) return;
    s_gp_last[slot] = kind + 1;
    const DkGpuAddr at = s_gp_gpu + ((DkGpuAddr)slot * PROF_MARKS + s_gp_marks[slot]) * 16;
    /* (a report is the counter's value, then the time) */
    dkCmdBufReportCounter(c->cb, s_gp_on > 3 ? DkCounter_FragmentShaderInvocations : DkCounter_Timestamp, at);
    if (s_gp_on > 3) dkCmdBufReportCounter(c->cb, DkCounter_SamplesPassed, at + MAX_SLOTS * PROF_MARKS * 16);
    s_gp_mark[slot][s_gp_marks[slot]++] = (uint16_t)kind;
}

/* DESNX_GPU_PROFILE=3: which of each fragment program's constants never change (SD_LOG/fpconst.txt): b1 is 16 texture
 * scales, the alpha test and the program's own 128 (rsxc_state.inc). */
#define FC_FIRST 17u
#define FC_KEEP  64u
typedef struct { uint32_t fs, draws; float v[FC_KEEP][4]; uint8_t moves[FC_KEEP]; } FpConst;
static FpConst* s_fc;
static uint32_t s_fc_n;
static const uint8_t* cpu_of(DkDev* dd, DkGpuAddr addr);
static const Lay* lay_of(gpu_cmd* c);
static void prof_consts(gpu_cmd* c, uint32_t fs)
{
    DkDev* dd = DD(c->head.dev);
    const Lay* l = lay_of(c);
    if (!s_fc) s_fc = calloc(256, sizeof *s_fc);
    if (!s_fc || !l) return;
    const uint8_t* b1 = NULL;
    for (uint32_t s = 0; s < l->desc.nslots; s++)
        if (l->desc.slot[s].kind == GPU_SLOT_CB && l->desc.slot[s].reg == 1 && c->probe_cb[s]) b1 = cpu_of(dd, c->probe_cb[s]);
    if (!b1) return;
    uint32_t i = 0;
    while (i < s_fc_n && s_fc[i].fs != fs) i++;
    if (i == 256) return;
    FpConst* f = &s_fc[i];
    float now[FC_KEEP][4];
    memcpy(now, b1 + FC_FIRST * 16, sizeof now);
    if (i == s_fc_n) {
        s_fc_n++;
        f->fs = fs;
        memcpy(f->v, now, sizeof now);
    }
    f->draws++;
    for (uint32_t r = 0; r < FC_KEEP; r++)
        for (uint32_t k = 0; k < 4; k++)
            if (memcmp(&f->v[r][k], &now[r][k], 4)) f->moves[r] |= (uint8_t)(1u << k);
}

static void prof_consts_write(void)
{
    if (!s_fc_n) return;
    FILE* o = fopen("sdmc:/switch/demons-souls/SD_LOG/fpconst.txt", "w");
    if (!o) return;
    for (uint32_t i = 0; i < s_fc_n; i++) {
        fprintf(o, "fs %08x %u\n", s_fc[i].fs, s_fc[i].draws);
        for (uint32_t r = 0; r < FC_KEEP; r++)
            fprintf(o, "%u %x %.9g %.9g %.9g %.9g\n", r, s_fc[i].moves[r], s_fc[i].v[r][0], s_fc[i].v[r][1], s_fc[i].v[r][2], s_fc[i].v[r][3]);
    }
    fclose(o);
}

static void prof_draw(gpu_cmd* c)
{
    if (s_gp_on <= 0) return;
    DkDev* dd = DD(c->head.dev);
    ProfKind k;
    memset(&k, 0, sizeof k);
    k.kind = PROF_DRAW;
    k.nrt = c->nrt;
    const View* v = view_of(dd, c->nrt ? c->pass.rt[0] : c->pass.ds);
    const View* z = view_of(dd, c->pass.ds);
    if (v) {
        k.w = dd->tex[v->tex].width >> v->desc.mip;
        k.h = dd->tex[v->tex].height >> v->desc.mip;
        k.fmt = dd->tex[v->tex].format;
    }
    k.depth = z ? dd->tex[z->tex].format : 0;
    if (s_gp_on > 1 && c->pipeline) {
        const Pipe* p = &dd->pipe[c->pipeline - 1];
        for (uint32_t i = 0; i < p->nshaders; i++) {
            const Shd* s = (const Shd*)((const char*)p->shaders[i] - offsetof(Shd, shader));
            if (s->stage == GPU_STAGE_PS) { k.fs = s->hash; k.gprs = s->gprs; k.bytes = s->bytes; }
        }
        k.blend = p->color.blendEnableMask;
        k.ztest = p->ds.depthTestEnable;
    }
    mutexLock(&s_gp_lock);
    const uint32_t i = prof_kind(&k);
    s_gp[i].draws++;
    if (s_gp_on == 3 && k.fs) prof_consts(c, k.fs);
    mutexUnlock(&s_gp_lock);
    prof_mark(c, i);
}

static void prof_other(gpu_cmd* c, uint32_t kind, const Tex* t)
{
    if (s_gp_on <= 0) return;
    ProfKind k;
    memset(&k, 0, sizeof k);
    k.kind = kind;
    if (t) { k.w = t->width; k.h = t->height; k.fmt = t->format; }
    mutexLock(&s_gp_lock);
    const uint32_t i = prof_kind(&k);
    s_gp[i].draws++;
    mutexUnlock(&s_gp_lock);
    prof_mark(c, i);
}

static void prof_end(gpu_cmd* c)
{
    if (s_gp_on > 0) prof_other(c, PROF_END, NULL);
}

/* The slot's last recording is done: its times, then a new one. */
static void prof_begin(gpu_cmd* c)
{
    DkDev* dd = DD(c->head.dev);
    if (s_gp_on < 0) {
        const char* e = getenv("DESNX_GPU_PROFILE");
        s_gp_on = e ? atoi(e) : 0;
        if (s_gp_on > 0) {
            s_gp_mem = block(dd, MAX_SLOTS * PROF_MARKS * 16 * 2, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
            if (!s_gp_mem) { s_gp_on = 0; return; }
            s_gp_cpu = dkMemBlockGetCpuAddr(s_gp_mem);
            s_gp_gpu = dkMemBlockGetGpuAddr(s_gp_mem);
        }
    }
    if (s_gp_on <= 0) return;
    const uint32_t slot = c->slot, n = s_gp_marks[slot];
    const volatile uint64_t* t = s_gp_cpu + (size_t)slot * PROF_MARKS * 2;
    mutexLock(&s_gp_lock);
    for (uint32_t i = 0; i + 1 < n; i++) {
        const uint64_t a = t[i * 2 + 1], b = t[i * 2 + 3];
        ProfKind* k = &s_gp[s_gp_mark[slot][i]];
        k->marks++;
        if (b > a) k->ns += dkTimestampToNs(b - a);
        if (s_gp_on > 3) {
            const volatile uint64_t* z = t + (size_t)MAX_SLOTS * PROF_MARKS * 2;
            if (t[i * 2 + 2] > t[i * 2]) k->shaded += t[i * 2 + 2] - t[i * 2];
            if (z[i * 2 + 2] > z[i * 2]) k->passed += z[i * 2 + 2] - z[i * 2];   /* (the title's own queries start it again) */
        }
    }
    if (n > 8) s_gp_images++;
    mutexUnlock(&s_gp_lock);
    s_gp_marks[slot] = s_gp_last[slot] = 0;
}

void nx_gpu_profile_report(void)
{
    if (s_gp_on <= 0) return;
    mutexLock(&s_gp_lock);
    double sum = 0;
    for (uint32_t i = 0; i < s_gp_n; i++) sum += (double)s_gp[i].ns / 1e6;
    const double im = s_gp_images ? s_gp_images : 1;
    printf("[gpu-profile] %u images, %.2f ms on each, %u kinds of work\n", s_gp_images, sum / im, s_gp_n);
    for (int r = 0; r < 48; r++) {
        uint32_t best = 0;
        for (uint32_t i = 1; i < s_gp_n; i++)
            if (s_gp[i].ns > s_gp[best].ns) best = i;
        ProfKind* k = &s_gp[best];
        if (!s_gp_n || (double)k->ns / 1e6 / im < 0.02) break;
        static const char* const name[] = {"?", "draw", "clear", "copy", "end"};
        printf("[gpu-profile] %6.2f ms %s %ux%u fmt %u, %u targets, depth %u, fs %08x (%u regs, %u bytes)%s%s: %.1f draws, %.1f times, %.0f kpix shaded, %.0f passed\n",
               (double)k->ns / 1e6 / im, name[k->kind], k->w, k->h, k->fmt, k->nrt, k->depth, k->fs, k->gprs, k->bytes,
               k->blend ? " blended" : "", k->ztest ? " ztest" : "", k->draws / im, k->marks / im,
               (double)k->shaded / 1e3 / im, (double)k->passed / 1e3 / im);
        k->ns = 0;
    }
    for (uint32_t i = 0; i < s_gp_n; i++) { s_gp[i].ns = s_gp[i].shaded = s_gp[i].passed = 0; s_gp[i].marks = s_gp[i].draws = 0; }
    s_gp_images = 0;
    prof_consts_write();
    mutexUnlock(&s_gp_lock);
}

/* With RSX_GPU_TIMES, the GPU's time in the recordings of over 3 ms since the last call, and how many. */
static uint64_t s_image_ns, s_fine_ns;
static unsigned s_image_n, s_fine_n;
double nx_gpu_image_ms(unsigned* n)
{
    const uint64_t ns = __atomic_exchange_n(&s_image_ns, 0, __ATOMIC_RELAXED);
    *n = __atomic_exchange_n(&s_image_n, 0, __ATOMIC_RELAXED);
    return *n ? (double)ns / 1e6 / *n : 0.0;
}

/* The same for DESNX_CPU_FINE's shorter windows (nx_game_threads.c), on counters of their own. */
double nx_gpu_image_ms_fine(unsigned* n)
{
    const uint64_t ns = __atomic_exchange_n(&s_fine_ns, 0, __ATOMIC_RELAXED);
    *n = __atomic_exchange_n(&s_fine_n, 0, __ATOMIC_RELAXED);
    return *n ? (double)ns / 1e6 / *n : 0.0;
}

static gpu_cmd* dk_cmd_begin(gpu_device* d, uint32_t slot)
{
    DkDev* dd = DD(d);
    if (slot >= dd->ncmd) return NULL;
    gpu_cmd* c = &dd->cmd[slot];
    run_frees(dd);
    dkCmdBufClear(c->cb);
    c->used_mem = 0;
    add_mem(c, c->cb, CMD_MEM);
    c->open = 1;
    c->layout = c->pipeline = 0;
    memset(c->table, 0, sizeof c->table);
    c->tex_dirty = 0;
    c->prim = DkPrimitive_Triangles;
    c->nrt = c->has_ds = 0;
    memset(&c->pass, 0, sizeof c->pass);
    c->scissor.x = c->scissor.y = 0;
    c->scissor.width = c->scissor.height = 0;
    c->stencil_ref = 0;
    c->idx_size = 2;
    /* what the CPU wrote since the last frame (descriptors, uploads) reaches the GPU's caches */
    dkCmdBufBarrier(c->cb, DkBarrier_None,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_Descriptors |
                        DkInvalidateFlags_L2Cache);
    bind_descriptors(c);
    c->barrier = 0;
    if (dd->ts_mem) {   /* RSX_GPU_TIMES: the last recording of this slot is done (the core waited for it) */
        if (dd->ts_live[slot]) {
            const uint64_t t0 = dd->ts_cpu[slot * 4 + 1], t1 = dd->ts_cpu[slot * 4 + 3];
            if (t1 > t0) {
                dd->gpu_ns_sum += dkTimestampToNs(t1 - t0);
                dd->gpu_ns_n++;
                if (dkTimestampToNs(t1 - t0) > 3000000) {   /* (an image, not a skip frame: nx_port_glue.c) */
                    __atomic_fetch_add(&s_image_ns, dkTimestampToNs(t1 - t0), __ATOMIC_RELAXED);
                    __atomic_fetch_add(&s_image_n, 1, __ATOMIC_RELAXED);
                    __atomic_fetch_add(&s_fine_ns, dkTimestampToNs(t1 - t0), __ATOMIC_RELAXED);
                    __atomic_fetch_add(&s_fine_n, 1, __ATOMIC_RELAXED);
                }
            }
        }
        dkCmdBufReportCounter(c->cb, DkCounter_TimestampPipelineTop, dd->ts_gpu + (DkGpuAddr)slot * 32);
        dd->ts_live[slot] = 1;
    }
    prof_begin(c);
    trace(c, "cmd_begin: slot %u", slot);
    return c;
}

static void dk_cmd_end(gpu_device* d, gpu_cmd* c)
{
    DkDev* dd = DD(d);
    if (!c || !c->open) return;
    dkCmdBufBarrier(c->cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);   /* (readbacks: the GPU's writes reach memory) */
    prof_end(c);
    if (dd->ts_mem) dkCmdBufReportCounter(c->cb, DkCounter_Timestamp, dd->ts_gpu + (DkGpuAddr)c->slot * 32 + 16);
    c->list = dkCmdBufFinishList(c->cb);
    c->open = 0;
}

static gpu_fence dk_submit(gpu_device* d, gpu_cmd* const* cmds, uint32_t n, const gpu_submit_desc* how)
{
    DkDev* dd = DD(d);
    send_inits(dd);   /* the new targets' clears first */
    for (uint32_t i = 0; i < n; i++)
        if (cmds[i] && cmds[i]->list) {
            dkQueueSubmitCommands(dd->queue, cmds[i]->list);
            cmds[i]->list = 0;
        }
    dd->submits++;
    s_now = dd->submits;
    if (how && (how->flags & GPU_SUBMIT_SIGNAL)) return dk_signal(d);
    if (lazy_flush()) {
        s_unflushed = 1;
        return 0;
    }
    dkQueueFlush(dd->queue);
    __atomic_fetch_add(&s_flushes, 1, __ATOMIC_RELAXED);
    return 0;
}

static int dk_cmd_split(gpu_device* d, gpu_cmd* c, const gpu_submit_desc* how)
{
    (void)d; (void)c; (void)how;
    return 1;   /* (not split: it goes on as one) */
}

/* RSX_GPU_TIMES (gpu.h): the GPU's time in the recordings read back so far, from each one's
 * first timestamp (the top of the pipe, as the GPU takes it up) to its last (all its work done). */
static uint64_t dk_gpu_ns(gpu_device* d, uint64_t* n)
{
    DkDev* dd = DD(d);
    if (n) *n = dd->gpu_ns_n;
    return dd->gpu_ns_sum;
}

/* ---------------------------------------------------------------------------
 * The swap chain
 * -------------------------------------------------------------------------*/

/* Makes s's images and its swap chain at s->n, s->width, s->height and s->format: 1, or 0
 * with everything it made freed again. Called by dk_swap_create, and by dk_swap_resize once
 * the old one is torn down (deko3D has no ResizeBuffers: a new size is a new DkSwapchain). */
static int swap_build(DkDev* dd, Swap* s)
{
    const Fmt f = fmt_of(s->format, GPU_USE_RT);
    DkImageLayoutMaker m;
    dkImageLayoutMakerDefaults(&m, dd->dev);
    /* DESNX_DK_PRESENT_PLAIN=1 (read when the swap chain is made): its images without hardware compression, so the
     * display engine reads them as they are, not through a decompression at each present (renut's port 479, from
     * ssasr-nx: the scan-out 0.54 -> 0.50 ms there). Off by default: here the frame's own writes to the image cost
     * more without compression, GPU 27.3 / 26.4 ms a frame against 26.2 / 26.1 (Erista, series e16, 2026-12-09). */
    static int plain = -1;
    if (plain < 0) {
        const char* e = getenv("DESNX_DK_PRESENT_PLAIN");
        plain = e && *e == '1';
    }
    m.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | (plain ? 0 : DkImageFlags_HwCompression) |
              DkImageFlags_Usage2DEngine;
    m.format = f.dk;
    m.dimensions[0] = s->width;
    m.dimensions[1] = s->height;
    DkImageLayout l;
    dkImageLayoutInitialize(&l, &m);
    const uint32_t align = dkImageLayoutGetAlignment(&l);
    const uint32_t size = (uint32_t)align_up(dkImageLayoutGetSize(&l), align);
    DkMemBlockMaker bm;
    dkMemBlockMakerDefaults(&bm, dd->dev, (uint32_t)align_up((uint64_t)size * s->n, DK_MEMBLOCK_ALIGNMENT));
    bm.flags = kind_flags(MEM_IMAGE);
    s->mem = dkMemBlockCreate(&bm);
    if (!s->mem) return 0;
    DkImage const* list[MAX_IMAGES];
    uint32_t made = 0;
    for (uint32_t i = 0; i < s->n; i++) {
        const uint32_t ti = take(&dd->ntex, MAX_TEXTURES, dd->tex_free, &dd->ntex_free);
        if (ti == UINT32_MAX) break;
        Tex* t = &dd->tex[ti];
        memset(t, 0, sizeof *t);
        dkImageInitialize(&t->image, &l, s->mem, i * size);
        t->live = t->swap = 1;
        t->fmt = f.dk;
        t->format = s->format;
        t->width = s->width;
        t->height = s->height;
        t->layers = t->mips = t->samples = 1;
        t->use = GPU_USE_RT | GPU_USE_COPY_DST | GPU_USE_COPY_SRC;
        t->bpb = 4;
        s->image[i].id = handle(dd->tex_gen, ti);
        list[i] = &t->image;
        made = i + 1;
    }
    s->sc = NULL;
    if (made == s->n) {
        DkSwapchainMaker sm;
        dkSwapchainMakerDefaults(&sm, dd->dev, nwindowGetDefault(), list, s->n);
        s->sc = dkSwapchainCreate(&sm);
    }
    if (!s->sc) {   /* (no half swap chain left behind: the slot is free for another try) */
        for (uint32_t i = 0; i < made; i++) {
            dd->tex[GPU_HANDLE_INDEX(s->image[i].id)].swap = 0;
            free_now(dd, FREE_TEX, s->image[i].id);
            s->image[i].id = 0;
        }
        dkMemBlockDestroy(s->mem);
        s->mem = NULL;
        return 0;
    }
    s->live = 1;
    s->current = -1;
    printf("[dk] swap chain: %u images of %ux%u on the default window\n", s->n, s->width, s->height);
    return 1;
}

static gpu_swapchain dk_swap_create(gpu_device* d, const gpu_swapchain_desc* desc)
{
    DkDev* dd = DD(d);
    gpu_swapchain none = {0};
    Swap* s = NULL;
    uint32_t si = 0;
    for (; si < 2; si++)
        if (!dd->swap[si].live) { s = &dd->swap[si]; break; }
    if (!s) return none;
    memset(s, 0, sizeof *s);
    /* DESNX_SWAP_IMAGES (3, whatever the core asks for; 2 as before 2026-12-22): with two, the one the next frame is drawn
     * to is the one on the screen until the next refresh, and the queue waits for it before any of that frame's work: the
     * GPU stood still up to 16.7 ms an image, and the render thread behind it (trace k55: its long fence waits all ended
     * at a refresh). */
    const char* e = getenv("DESNX_SWAP_IMAGES");
    const uint32_t want = e && atoi(e) > 0 ? (uint32_t)atoi(e) : 3u;
    s->n = want < 2 ? 2 : want > MAX_IMAGES ? MAX_IMAGES : want;
    s->width = desc->width ? desc->width : 1280;
    s->height = desc->height ? desc->height : 720;
    s->format = desc->format == GPU_FORMAT_B8G8R8A8_UNORM ? desc->format : GPU_FORMAT_R8G8B8A8_UNORM;
    if (!swap_build(dd, s)) {
        memset(s, 0, sizeof *s);
        return none;
    }
    gpu_swapchain h = {si + 1};
    return h;
}

static Swap* swap_of(DkDev* dd, gpu_swapchain sc)
{
    return sc.id && sc.id <= 2 && dd->swap[sc.id - 1].live ? &dd->swap[sc.id - 1] : NULL;
}

static void dk_swap_destroy(gpu_device* d, gpu_swapchain sc)
{
    DkDev* dd = DD(d);
    Swap* s = swap_of(dd, sc);
    if (!s) return;
    dkQueueWaitIdle(dd->queue);
    dkSwapchainDestroy(s->sc);
    for (uint32_t i = 0; i < s->n; i++) {
        Tex* t = &dd->tex[GPU_HANDLE_INDEX(s->image[i].id)];
        t->swap = 0;
        defer_free(dd, FREE_TEX, s->image[i].id, 0);
    }
    dkMemBlockDestroy(s->mem);
    memset(s, 0, sizeof *s);
}

/* A new size or format (ResizeBuffers' contract, gpu.h): the GPU is idle and no image is
 * acquired, deko3D has no ResizeBuffers, so the images and the swap chain are made again at
 * the new size. Their handles change, as gpu.h allows. 0 once the new ones are up; 1 if they
 * could not be made, and the swap chain is then destroyed (live 0), not left at the old size.
 * This is the R22 of the plan: his fork answered 0 and did nothing, which on the console would
 * leave a 1280x720 image stretched to 1920x1080 after a dock. */
static int dk_swap_resize(gpu_device* d, gpu_swapchain sc, uint32_t width, uint32_t height, gpu_format format)
{
    DkDev* dd = DD(d);
    Swap* s = swap_of(dd, sc);
    if (!s || !width || !height) return 1;
    format = format == GPU_FORMAT_B8G8R8A8_UNORM ? format : GPU_FORMAT_R8G8B8A8_UNORM;
    if (s->width == width && s->height == height && s->format == format) return 0;
    dkQueueWaitIdle(dd->queue);
    if (s->sc) dkSwapchainDestroy(s->sc);
    s->sc = NULL;
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->image[i].id) continue;
        dd->tex[GPU_HANDLE_INDEX(s->image[i].id)].swap = 0;
        free_now(dd, FREE_TEX, s->image[i].id);
        s->image[i].id = 0;
    }
    if (s->mem) dkMemBlockDestroy(s->mem);
    s->mem = NULL;
    const uint32_t old_w = s->width, old_h = s->height;
    s->width = width;
    s->height = height;
    s->format = format;
    if (!swap_build(dd, s)) {
        s->live = 0;
        s->width = old_w;
        s->height = old_h;
        return 1;
    }
    return 0;
}

static uint32_t dk_swap_acquire(gpu_device* d, gpu_swapchain sc, gpu_texture* image)
{
    DkDev* dd = DD(d);
    Swap* s = swap_of(dd, sc);
    if (!s) return 0;
    if (s->current < 0) s->current = dkQueueAcquireImage(dd->queue, s->sc);
    if (image) *image = s->image[s->current];
    return (uint32_t)s->current;
}

static uint32_t dk_swap_image_count(gpu_device* d, gpu_swapchain sc)
{
    Swap* s = swap_of(DD(d), sc);
    return s ? s->n : 0;
}

static gpu_texture dk_swap_image(gpu_device* d, gpu_swapchain sc, uint32_t index)
{
    gpu_texture none = {0};
    Swap* s = swap_of(DD(d), sc);
    return s && index < s->n ? s->image[index] : none;
}

/* ---------------------------------------------------------------------------
 * The target dump
 *
 * DESNX_DK_RT_DUMP=1 (settings.txt), then L3 and R3 pressed together: once the GPU is idle, every
 * colour target, and every texture the size of the screen, goes to SD_LOG/rt_dump/<n>/ on the
 * SD card as a BMP, with what it holds at the end of the frame, for finding the pass a fault
 * starts in. Floating point ones are written as |value| clamped to 0..1. The pictures are the
 * game's: they stay on the SD card and the PC, never in the repository.
 * -------------------------------------------------------------------------*/

static float half_to_float(uint16_t h)
{
    const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
    const float v = e ? ldexpf((float)(m | 1024u), (int)e - 25) : ldexpf((float)m, -24);
    return e == 31u ? 1.0f : v;
}

static uint8_t to_byte(float v)
{
    v = fabsf(v);
    return v >= 1.0f ? 255 : (uint8_t)(v * 255.0f + 0.5f);
}

/* One texture's level 0, layer 0, to path as a 24-bit BMP; 0 when its format is not one of
 * these: RGBA8, BGRA8, R32F, RGBA16F. */
static int dump_texture(DkDev* dd, const Tex* t, const char* path)
{
    const uint32_t bpp = t->format == 41 ? 4 : t->format == 10 ? 8 : 4;
    if (t->format != 27 && t->format != 28 && t->format != 29 && t->format != 87 && t->format != 88 &&
        t->format != 41 && t->format != 10)
        return 0;
    const uint32_t w = t->width, h = t->height, pitch = (uint32_t)align_up((uint64_t)w * bpp, 256);
    DkMemBlockMaker bm;
    dkMemBlockMakerDefaults(&bm, dd->dev, (uint32_t)align_up((uint64_t)pitch * h, DK_MEMBLOCK_ALIGNMENT));
    bm.flags = DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached;
    DkMemBlock buf = dkMemBlockCreate(&bm);
    dkMemBlockMakerDefaults(&bm, dd->dev, 64u << 10);
    bm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    DkMemBlock cmdmem = dkMemBlockCreate(&bm);
    DkCmdBufMaker cm;
    dkCmdBufMakerDefaults(&cm, dd->dev);
    DkCmdBuf cb = buf && cmdmem ? dkCmdBufCreate(&cm) : NULL;
    int ok = 0;
    if (cb) {
        dkCmdBufAddMemory(cb, cmdmem, 0, 64u << 10);
        DkImageView v;
        dkImageViewDefaults(&v, &t->image);
        if (t->layers > 1) {
            v.type = DkImageType_2D;
            v.layerCount = 1;
        }
        v.mipLevelCount = 1;
        const DkImageRect r = {0, 0, 0, w, h, 1};
        const DkCopyBuf to = {dkMemBlockGetGpuAddr(buf), pitch, 0};
        dkCmdBufCopyImageToBuffer(cb, &v, &r, &to, 0);
        dkCmdBufBarrier(cb, DkBarrier_Full, DkInvalidateFlags_L2Cache);
        dkQueueSubmitCommands(dd->queue, dkCmdBufFinishList(cb));
        dkQueueWaitIdle(dd->queue);
        dkMemBlockFlushCpuCache(buf, 0, dkMemBlockGetSize(buf));
        FILE* f = fopen(path, "wb");
        uint8_t* line = malloc((size_t)w * 3 + 4);
        if (f && line) {
            const uint32_t rowb = (w * 3 + 3) & ~3u, size = rowb * h;
            uint8_t hdr[54] = {'B', 'M'};
            const uint32_t fields[] = {54 + size, 0, 54, 40, w, h};
            memcpy(hdr + 2, fields, sizeof fields);
            hdr[26] = 1;
            hdr[28] = 24;
            memcpy(hdr + 34, &size, 4);
            fwrite(hdr, 1, sizeof hdr, f);
            const uint8_t* mem = dkMemBlockGetCpuAddr(buf);
            for (uint32_t y = h; y-- > 0;) {
                const uint8_t* s = mem + (size_t)y * pitch;
                memset(line, 0, rowb);
                for (uint32_t x = 0; x < w; x++) {
                    uint8_t* o = line + x * 3;   /* B, G, R */
                    if (t->format == 41) {
                        float fv;
                        memcpy(&fv, s + x * 4, 4);
                        o[0] = o[1] = o[2] = to_byte(fv);
                    } else if (t->format == 10) {
                        uint16_t hv[3];
                        memcpy(hv, s + x * 8, 6);
                        o[0] = to_byte(half_to_float(hv[2]));
                        o[1] = to_byte(half_to_float(hv[1]));
                        o[2] = to_byte(half_to_float(hv[0]));
                    } else if (t->format == 87 || t->format == 88) {
                        o[0] = s[x * 4 + 0];
                        o[1] = s[x * 4 + 1];
                        o[2] = s[x * 4 + 2];
                    } else {
                        o[0] = s[x * 4 + 2];
                        o[1] = s[x * 4 + 1];
                        o[2] = s[x * 4 + 0];
                    }
                }
                fwrite(line, 1, rowb, f);
            }
            ok = 1;
        }
        free(line);
        if (f) fclose(f);
        dkCmdBufDestroy(cb);
    }
    if (cmdmem) dkMemBlockDestroy(cmdmem);
    if (buf) dkMemBlockDestroy(buf);
    return ok;
}

static void rt_dump_check(DkDev* dd, const Swap* s)
{
    static int on = -1, held;
    static unsigned n;
    static PadState pad;
    if (on < 0) {
        on = knob("DESNX_DK_RT_DUMP", 0);
        if (on) padInitialize(&pad, HidNpadIdType_No1, HidNpadIdType_Handheld);
    }
    if (!on) return;
    padUpdate(&pad);
    const u64 both = HidNpadButton_StickL | HidNpadButton_StickR;
    const int now = (padGetButtons(&pad) & both) == both;
    const int pressed = now && !held;
    held = now;
    if (!pressed) return;
    char dir[160], path[224];
    mkdir(NX_LOG_DIR, 0777);
    snprintf(dir, sizeof dir, "%s/rt_dump", NX_LOG_DIR);
    mkdir(dir, 0777);
    snprintf(dir, sizeof dir, "%s/rt_dump/%u", NX_LOG_DIR, ++n);
    mkdir(dir, 0777);
    dkQueueWaitIdle(dd->queue);
    const u64 t0 = armGetSystemTick();
    unsigned wrote = 0;
    for (uint32_t i = 0; i < dd->ntex; i++) {
        const Tex* t = &dd->tex[i];
        if (!t->live || t->swap || t->depth || t->block || t->samples != 1) continue;
        if (!(t->use & GPU_USE_RT) && !(s && t->width == s->width && t->height == s->height)) continue;
        snprintf(path, sizeof path, "%s/tex%u_format%u_%ux%u%s.bmp", dir, i + 1, t->format, t->width, t->height,
                 t->use & GPU_USE_RT ? "_target" : "");
        if (dump_texture(dd, t, path)) wrote++;
    }
    printf("[dk] dump %u: %u textures to %s in %.1f s (present %u)\n", n, wrote, dir,
           (double)armTicksToNs(armGetSystemTick() - t0) / 1e9, s ? s->presents : 0);
}

/* "Compiling shaders (N)" at the bottom left while programs are compiled in the background, and a second after, as
 * ds2-nx's (the user's wish, 2026-12-23): copied over the finished image, from letters the start's screen left ready
 * (nx_screen.c). Nothing is made nor submitted while nothing compiles. DESNX_COMPILE_NOTICE=0: never; 2: always (a test). */
int nx_notice_draw(uint32_t* px, uint32_t pitch, uint32_t cap, uint32_t screen_h, unsigned n, uint32_t* w, uint32_t* h);
static void compile_notice(DkDev* dd, const Swap* s)
{
    static int on = -1;
    static uint64_t busy;   static unsigned shown;   /* the last time something was being compiled, in ns; its number, kept that second */
    if (on < 0) {
        const char* e = getenv("DESNX_COMPILE_NOTICE");
        on = e && *e ? atoi(e) : 1;
    }
    const unsigned n = rsx_dk_waiting();
    if (!on || (!n && !busy && on < 2)) return;
    const uint64_t now = armTicksToNs(armGetSystemTick());
    if (n) busy = now, shown = n;
    else if (on < 2 && now - busy > 1000000000ull) { busy = 0; return; }
    enum { SLOTS = 4, PX = 512u << 10, CMD = 8u << 10 };
    static DkMemBlock mem, cmdmem;
    static DkCmdBuf cb;
    static uint32_t slot;
    if (!cb) {
        DkMemBlockMaker bm;
        dkMemBlockMakerDefaults(&bm, dd->dev, SLOTS * PX);
        bm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        mem = dkMemBlockCreate(&bm);
        dkMemBlockMakerDefaults(&bm, dd->dev, (uint32_t)align_up(SLOTS * CMD, DK_MEMBLOCK_ALIGNMENT));
        bm.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        cmdmem = dkMemBlockCreate(&bm);
        DkCmdBufMaker cm;
        dkCmdBufMakerDefaults(&cm, dd->dev);
        cb = mem && cmdmem ? dkCmdBufCreate(&cm) : NULL;
        if (!cb) { on = 0; return; }
    }
    const Tex* t = &dd->tex[GPU_HANDLE_INDEX(s->image[s->current].id)];
    static uint32_t line[512 * 64];   /* (cached: the letters are blended) */
    uint32_t w = 0, h = 0;
    if (!nx_notice_draw(line, 512, 64, s->height, shown, &w, &h) || w > t->width || h > t->height) return;
    slot = (slot + 1) % SLOTS;   /* (the images in flight are three) */
    uint32_t* to = (uint32_t*)((uint8_t*)dkMemBlockGetCpuAddr(mem) + slot * PX);
    const int bgr = t->format == GPU_FORMAT_B8G8R8A8_UNORM || t->format == GPU_FORMAT_B8G8R8A8_UNORM_SRGB;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint32_t c = line[y * 512 + x];
            to[y * w + x] = bgr ? (c & 0xFF00FF00u) | (c & 255) << 16 | (c >> 16 & 255) : c;
        }
    const uint32_t gap = 12 * s->height / 720;
    dkCmdBufClear(cb);
    dkCmdBufAddMemory(cb, cmdmem, slot * CMD, CMD);
    DkImageView v;
    dkImageViewDefaults(&v, &t->image);
    const DkCopyBuf from = {dkMemBlockGetGpuAddr(mem) + slot * PX, w * 4, 0};
    const DkImageRect r = {gap, s->height - gap - h, 0, w, h, 1};
    dkCmdBufBarrier(cb, DkBarrier_Full, 0);
    dkCmdBufCopyBufferToImage(cb, &from, &v, &r, 0);
    dkQueueSubmitCommands(dd->queue, dkCmdBufFinishList(cb));
}

static int dk_swap_present(gpu_device* d, gpu_swapchain sc, uint32_t interval, uint32_t flags)
{
    nx_trace_mark(1);
    DkDev* dd = DD(d);
    (void)flags;
    Swap* s = swap_of(dd, sc);
    if (!s || s->current < 0) return GPU_PRESENT_FAILED;
    if (dk_lost(d)) return GPU_PRESENT_LOST;
    rt_dump_check(dd, s);
    zc_probe(dd);
    dkSwapchainSetSwapInterval(s->sc, interval);
    compile_notice(dd, s);
    if (s_unflushed) {   /* (DESNX_DK_LAZY_FLUSH: the frame's work before its present) */
        dkQueueFlush(dd->queue);
        __atomic_fetch_add(&s_flushes, 1, __ATOMIC_RELAXED);
        s_unflushed = 0;
    }
    dkQueuePresentImage(dd->queue, s->sc, s->current);
    s->current = -1;
    s->presents++;
    nx_display_presented(interval);
    {   /* (RSX_SCALE, the size the game's own 1280x720 is drawn at) */
        const char* e = getenv("RSX_SCALE");
        const unsigned pc = e && atoi(e) > 0 ? (unsigned)atoi(e) : 100;
        nx_salty_frame(1280 * pc / 100, 720 * pc / 100);
    }
    return GPU_PRESENTED;
}

static int dk_swap_stats(gpu_device* d, gpu_swapchain sc, gpu_present_stats* out)
{
    (void)d; (void)sc;
    /* The screen's vblanks (nx_display.c), for the core's display timing. What was shown, deko3D does not say. */
    int64_t at;
    uint32_t count;
    if (!nx_display_vblank(&at, &count)) return 1;
    out->sync_qpc = at;
    out->sync_refresh_count = count;
    return 0;
}

static int dk_swap_hdr(gpu_device* d, gpu_swapchain sc, uint32_t colour_space, const gpu_hdr_metadata* meta)
{
    (void)d; (void)sc; (void)meta;
    return colour_space == GPU_COLOR_SRGB;
}

/* Off Windows (gpu.h): the core's only word on a display's HDR. deko3D's swap chain is SDR
 * RGBA8 on Horizon, so sRGB and nothing else. */
static int dk_swap_hdr_offered(gpu_device* d, gpu_swapchain sc, uint32_t colour_space)
{
    (void)d; (void)sc;
    return colour_space == GPU_COLOR_SRGB;
}

/* Exclusive full screen is Windows' alone (gpu.h); on Horizon the system keeps the display.
 * 1 would say the swap chain holds it, so the answer is always 0. */
static int dk_swap_exclusive(gpu_device* d, gpu_swapchain sc, int on)
{
    (void)d; (void)sc; (void)on;
    return 0;
}

/* Only on a lost device (gpu.h): the core calls it after every frame's submit. */
static void dk_fault_report(gpu_device* d, const char* where)
{
    if (!dk_lost(d)) return;
    static int said;
    if (said++) return;
    printf("[dk] the device is lost (%s): deko3D says no more than that its queue is in its error state\n",
           where ? where : "?");
}

static void* dk_native(gpu_device* d, uint32_t kind, uint64_t handle)
{
    DkDev* dd = DD(d);
    (void)handle;
    if (kind == GPU_NATIVE_DEVICE) return dd->dev;
    if (kind == GPU_NATIVE_QUEUE) return dd->queue;
    return NULL;
}

void gpu_dk_report(gpu_device* d, uint32_t presents)
{
    DkDev* dd = DD(d);
    static uint64_t last_ticks;
    static uint32_t last_presents;
    if (presents > last_presents)
        printf("[dk] backend: %.1f ms a present in its commands (%u presents)\n",
               (double)armTicksToNs(s_be_ticks - last_ticks) / 1e6 / (double)(presents - last_presents),
               presents - last_presents);
    last_ticks = s_be_ticks;
    last_presents = presents;
    printf("[dk] present %u: %llu MB of GPU memory in %u blocks, %u textures, %u buffers, %u pipelines, %u shaders, "
           "fence %llu of %llu, %u targets made\n",
           presents, (unsigned long long)(dd->mem_used >> 20), dd->nchunks, dd->ntex - dd->ntex_free,
           dd->nbuf - dd->nbuf_free, dd->npipe, dd->nshd - dd->nshd_free, (unsigned long long)dd->completed,
           (unsigned long long)dd->signalled, dd->targets_made);
}

static void flush_barrier(gpu_cmd* c)
{
    if (c->barrier) {
        dkCmdBufBarrier(c->cb, DkBarrier_Full, c->barrier & ~0x80000000u);
        c->barrier = 0;
    }
    DkDev* dd = DD(c->head.dev);
    if (c->desc_epoch != dd->desc_epoch) {
        dkCmdBufBarrier(c->cb, DkBarrier_None, DkInvalidateFlags_Descriptors);
        c->desc_epoch = dd->desc_epoch;
    }
}

/* DESNX_DK_TRACE=<n> (settings.txt): each of the first n commands that give the GPU work is sent
 * on its own and waited for, and the first one after which the queue is in its error state is
 * named in the log with its arguments. For finding what the GPU faults on; slow. */
static int s_trace = -1;
static uint32_t s_traced;
/* What the GPU was doing when its channel stopped (the Nexus's load, 2026-12-12: the kickoff then fails with the driver's
 * Timeout, 5, and deko3D ends the process with no reason given).
 * Always: the driver's account of it (nvGpuChannelGetErrorInfo: an MMU fault has its address), and whose memory that is.
 * DESNX_DK_CRUMBS=1: each command that gives the GPU work is followed by its number, written by the GPU, and its text is
 * kept, so the last one finished and those after it are named too. A study: about one more GPU write a draw. */
#define CRUMBS 65536u
#define CRUMB_TEXT 112
static int s_crumbs = -1;
static uint32_t s_crumb_n;
static char (*s_crumb_text)[CRUMB_TEXT];
static const volatile uint32_t* s_crumb_cpu;
static DkGpuAddr s_crumb_gpu;
static DkDev* s_crumb_dev;

static void crumb(gpu_cmd* c, const char* fmt, va_list ap)
{
    DkDev* dd = DD(c->head.dev);
    if (s_crumbs < 0) {
        const char* e = getenv("DESNX_DK_CRUMBS");
        s_crumbs = e && *e == '1';
        if (s_crumbs) {
            DkMemBlock b = block(dd, DK_MEMBLOCK_ALIGNMENT, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
            s_crumb_text = calloc(CRUMBS, CRUMB_TEXT);
            if (!b || !s_crumb_text) { s_crumbs = 0; return; }
            s_crumb_cpu = dkMemBlockGetCpuAddr(b);
            s_crumb_gpu = dkMemBlockGetGpuAddr(b);
            printf("[dk] crumbs: each command's number written by the GPU (DESNX_DK_CRUMBS)\n");
        }
    }
    if (!s_crumbs) return;
    const uint32_t n = ++s_crumb_n;
    vsnprintf(s_crumb_text[n % CRUMBS], CRUMB_TEXT, fmt, ap);
    if (strncmp(fmt, "bind", 4) && strncmp(fmt, "push", 4) && strncmp(fmt, "set", 3))
        dkCmdBufReportValue(c->cb, n, s_crumb_gpu);
}

static void owner_of(DkDev* dd, uint64_t at)
{
    nx_log("[dk] lost: address 0x%llx:\n", (unsigned long long)at);
    for (uint32_t i = 0; i < dd->nchunks; i++)
        if (at + 0x100000 >= dd->chunks[i].gpu && at < dd->chunks[i].gpu + dd->chunks[i].size + 0x100000)
            nx_log("[dk] lost:   chunk %u (kind %u) 0x%llx, %u bytes: at %+lld\n", i, dd->chunks[i].kind,
                   (unsigned long long)dd->chunks[i].gpu, dd->chunks[i].size, (long long)(at - dd->chunks[i].gpu));
    for (uint32_t i = 0; i < dd->nheap; i++) {
        if (!dd->heap[i].live) continue;
        const uint64_t g = dkMemBlockGetGpuAddr(dd->heap[i].block);
        if (at + 0x100000 >= g && at < g + dd->heap[i].size + 0x100000)
            nx_log("[dk] lost:   texture heap %u 0x%llx, %llu bytes: at %+lld\n", i + 1, (unsigned long long)g,
                   (unsigned long long)dd->heap[i].size, (long long)(at - g));
    }
}

static void channel_lost(NvGpuChannel* ch, const char* where, Result rc)
{
    static int done;
    if (__atomic_exchange_n(&done, 1, __ATOMIC_ACQ_REL)) return;
    nx_log("[dk] lost: the GPU's channel stopped: %s gave 0x%x; %u entries waiting\n", where, rc, ch->num_entries);
    NvNotification no;
    Result r = nvGpuChannelGetErrorNotification(ch, &no);
    if (R_SUCCEEDED(r))     /* NvNotificationType: 8 a watchdog's timeout, 13 a graphics exception, 31 an MMU fault */
        nx_log("[dk] lost: notification %u, info %u, status 0x%x\n", no.info32, no.info16, no.status);
    else
        nx_log("[dk] lost: no notification (0x%x)\n", r);
    NvError er;
    memset(&er, 0, sizeof er);
    r = nvGpuChannelGetErrorInfo(ch, &er);
    char line[400];
    int len = 0;
    for (int i = 0; i < 31; i++) len += snprintf(line + len, sizeof line - (size_t)len, " %x", er.info[i]);
    nx_log("[dk] lost: error info (0x%x): type %u:%s\n", r, er.type, line);
    DkDev* dd = s_crumb_dev;
    if (!dd) return;
    for (uint32_t i = 0; i < dd->nchunks; i++)
        nx_log("[dk] lost: chunk %u kind %u 0x%llx + 0x%x\n", i, dd->chunks[i].kind,
               (unsigned long long)dd->chunks[i].gpu, dd->chunks[i].size);
    for (uint32_t i = 0; i < dd->nheap; i++)
        if (dd->heap[i].live)
            nx_log("[dk] lost: texture heap %u 0x%llx + 0x%llx\n", i + 1,
                   (unsigned long long)dkMemBlockGetGpuAddr(dd->heap[i].block), (unsigned long long)dd->heap[i].size);
    for (int i = 0; i + 1 < 8; i++) {   /* (whichever words hold the address: those that land near our memory say so) */
        const uint64_t at = er.info[i] | (uint64_t)er.info[i + 1] << 32;
        if (at >= 0x100000 && at < 1ull << 40) owner_of(dd, at);
    }
    if (s_crumbs <= 0) {
        nx_log("[dk] lost: DESNX_DK_CRUMBS=1 would name the command\n");
        return;
    }
    const uint32_t last = *s_crumb_cpu;
    nx_log("[dk] lost: the GPU finished command %u of %u\n", last, s_crumb_n);
    for (uint32_t n = last > 40 ? last - 40 : 1; n <= last + 60 && n <= s_crumb_n; n++)
        nx_log("[dk] lost: %s%u %s\n", n == last ? "* " : n < last ? "  " : "> ", n, s_crumb_text[n % CRUMBS]);
}

/* deko3D ends the process with diagAbortWithResult just after: no exception handler runs, and the log's last quarter
 * of a second is still in its ring (nx_log.c). */
void nx_log_drain(void);
void __real_diagAbortWithResult(Result rc) __attribute__((noreturn));
void __attribute__((noreturn)) __wrap_diagAbortWithResult(Result rc)
{
    nx_log("abort: result 0x%x (%u-%04u)\n", rc, 2000 + R_MODULE(rc), R_DESCRIPTION(rc));
    nx_log_drain();
    __real_diagAbortWithResult(rc);
}

/* deko3D's kickoffs (-Wl,--wrap). It hands the driver what it has queued at a flush, or when libnx's list is nearly
 * full: 2041 entries. The channel's ring has 2048 in all, and the driver adds its own: a kickoff that size waits for
 * room until the driver gives up with Timeout, which libnx does not try again (only Busy) and deko3D takes as fatal.
 * The Nexus's load, thousands of texture copies in one command list, ended that way each time.
 * DESNX_DK_KICK=<n> (default 512; 0 = deko3D's own): a kickoff each n entries. On Timeout, again for as long as the
 * channel reports no error, 5 s at most: a refused list is still whole. */
Result __real_nvGpuChannelKickoff(NvGpuChannel* c);
Result __real_nvGpuChannelAppendEntry(NvGpuChannel* c, iova_t start, size_t num_cmds, u32 flags, u32 flush_threshold);

static int kick_every(void)
{
    static int n = -1;
    if (n < 0) {
        const char* e = getenv("DESNX_DK_KICK");
        n = e && *e ? atoi(e) : 512;
        if (n < 0 || n > 2000) n = 512;
    }
    return n;
}

Result __wrap_nvGpuChannelKickoff(NvGpuChannel* c)
{
    const u32 entries = c->num_entries;
    Result rc = __real_nvGpuChannelKickoff(c);
    if (rc == MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_Timeout) && kick_every()) {
        const u64 t0 = armGetSystemTick();
        NvNotification no;
        int tries = 0;
        while (rc == MAKERESULT(Module_LibnxNvidia, LibnxNvidiaError_Timeout) &&
               armTicksToNs(armGetSystemTick() - t0) < 5000000000ull &&
               R_FAILED(nvGpuChannelGetErrorNotification(c, &no))) {
            svcSleepThread(1000000);
            rc = __real_nvGpuChannelKickoff(c);
            tries++;
        }
        nx_log("[dk] a kickoff of %u entries timed out: %s after %d more tries, %llu ms\n", entries,
               R_SUCCEEDED(rc) ? "taken" : "refused", tries, (unsigned long long)(armTicksToNs(armGetSystemTick() - t0) / 1000000));
    }
    if (R_FAILED(rc)) { channel_lost(c, "a kickoff", rc); nx_log_drain(); }
    return rc;
}

Result __wrap_nvGpuChannelAppendEntry(NvGpuChannel* c, iova_t start, size_t num_cmds, u32 flags, u32 flush_threshold)
{
    const int every = kick_every();
    if (every && c->num_entries >= (u32)every) {
        static int said;
        if (!said++) nx_log("[dk] a command list of over %d entries: in several kickoffs (DESNX_DK_KICK)\n", every);
        const Result rc = __wrap_nvGpuChannelKickoff(c);
        if (R_FAILED(rc)) return rc;
    }
    const Result rc = __real_nvGpuChannelAppendEntry(c, start, num_cmds, flags, flush_threshold);
    if (R_FAILED(rc)) { channel_lost(c, "an entry", rc); nx_log_drain(); }
    return rc;
}

static void trace(gpu_cmd* c, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void trace(gpu_cmd* c, const char* fmt, ...)
{
    if (s_crumbs) {
        va_list ap;
        va_start(ap, fmt);
        crumb(c, fmt, ap);
        va_end(ap);
    }
    extern int g_dk_trace_armed;   /* ppu_fs.cpp: DESNX_DK_TRACE_ARM's file opened */
    static int armed = -1;
    if (s_trace < 0) {
        const char* e = getenv("DESNX_DK_TRACE");
        s_trace = e ? atoi(e) : 0;
        if (s_trace > 0) printf("[dk] trace: the first %d commands one by one (DESNX_DK_TRACE)\n", s_trace);
        const char* a = getenv("DESNX_DK_TRACE_ARM");
        armed = a && *a ? 0 : 1;   /* 0: waits for the file; counts start there */
    }
    if (!s_trace) return;
    if (!armed) {
        if (!__atomic_load_n(&g_dk_trace_armed, __ATOMIC_ACQUIRE)) return;
        armed = 1;
        printf("[dk] trace: armed (DESNX_DK_TRACE_ARM), the next %d commands one by one\n", s_trace);
    }
    if (s_traced >= (uint32_t)s_trace) return;
    s_traced++;
    DkDev* dd = DD(c->head.dev);
    send_inits(dd);
    dkQueueSubmitCommands(dd->queue, dkCmdBufFinishList(c->cb));
    dkQueueWaitIdle(dd->queue);
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (dkQueueIsInErrorState(dd->queue)) {
        nx_log_fatal("[dk] trace: command %u left the queue in its error state: %s\n", s_traced, line);
        s_trace = 0;
    } else if (s_traced <= 64 || s_traced % 256 == 0) {
        printf("[dk] trace: command %u done: %s\n", s_traced, line);
    }
    if (s_trace && s_traced == (uint32_t)s_trace) printf("[dk] trace: %u commands, none faulted\n", s_traced);
}

/* A barrier before what may read what the last targets were given: a pass on other targets, a
 * copy or a resolve. D3D12 lets the core leave some out (a texture rendered to, then read, with
 * implicit state changes); on deko3D a read before the GPU has written its tiles out shows the
 * old contents in squares and stripes. DESNX_DK_PASS_BARRIER=0 leaves it to the core's own. */
static void pass_barrier(gpu_cmd* c)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_PASS_BARRIER");
        on = !(e && *e == '0');
    }
    if (on && c->drawn) c->barrier |= 0x80000000u | DkInvalidateFlags_Image;
    c->drawn = 0;
}

static void bind_pass(gpu_cmd* c)
{
    DkImageView const* colours[4];
    for (uint32_t i = 0; i < c->nrt; i++) colours[i] = &c->rt[i];
    dkCmdBufBindRenderTargets(c->cb, colours, c->nrt, c->has_ds ? &c->ds : NULL);
}

void gpu_dk_cmd_pass_begin(gpu_cmd* c, const gpu_pass* pass)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    if (memcmp(&c->pass, pass, sizeof *pass)) pass_barrier(c);
    c->pass = *pass;
    c->nrt = 0;
    for (uint32_t i = 0; i < pass->nrt && i < 4; i++) {
        const View* v = view_of(dd, pass->rt[i]);
        if (v) c->rt[c->nrt++] = v->view;
    }
    const View* ds = view_of(dd, pass->ds);
    c->has_ds = ds != NULL;
    if (ds) c->ds = ds->view;
    flush_barrier(c);
    bind_pass(c);
    trace(c, "pass_begin: %u targets%s", c->nrt, c->has_ds ? " and depth" : "");
}

void gpu_dk_cmd_pass_end(gpu_cmd* c) { (void)c; }

/* A view's size, at its mip. */
static void view_size(DkDev* dd, const View* v, uint32_t* w, uint32_t* h)
{
    const Tex* t = &dd->tex[v->tex];
    *w = t->width >> v->desc.mip;
    *h = t->height >> v->desc.mip;
    if (!*w) *w = 1;
    if (!*h) *h = 1;
}

static void clear_scissor(gpu_cmd* c, DkDev* dd, const View* v, const gpu_rect* rect)
{
    uint32_t w, h;
    view_size(dd, v, &w, &h);
    DkScissor s = {0, 0, w, h};
    if (rect) {
        s.x = rect->left > 0 ? (uint32_t)rect->left : 0;
        s.y = rect->top > 0 ? (uint32_t)rect->top : 0;
        s.width = rect->right > rect->left ? (uint32_t)(rect->right - rect->left) : 0;
        s.height = rect->bottom > rect->top ? (uint32_t)(rect->bottom - rect->top) : 0;
    }
    dkCmdBufSetScissors(c->cb, 0, &s, 1);
}

static void restore_scissor(gpu_cmd* c)
{
    if (c->scissor.width) dkCmdBufSetScissors(c->cb, 0, &c->scissor, 1);
}

/* DESNX_DK_TINT=1 (settings.txt): a clear to black clears to a colour that goes round the hues
 * every few seconds instead, so that the screen shows the clears, copies, blit and presents at
 * work while the game's own draws have no shaders (stage 12b's test). */
static const float* tint(DkDev* dd, const float rgba[4], float out[4])
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_TINT");
        on = e && *e && *e != '0';
    }
    if (!on || rgba[0] != 0.0f || rgba[1] != 0.0f || rgba[2] != 0.0f) return rgba;
    const float t = (float)dd->submits / 90.0f;
    out[0] = 0.5f + 0.5f * sinf(t);
    out[1] = 0.5f + 0.5f * sinf(t + 2.094f);
    out[2] = 0.5f + 0.5f * sinf(t + 4.189f);
    out[3] = 1.0f;
    return out;
}

void gpu_dk_cmd_clear_color(gpu_cmd* c, gpu_view rtv, const float rgba_in[4], const gpu_rect* rect)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    const View* v = view_of(dd, rtv);
    if (!v) return;
    float tinted[4];
    const float* rgba = tint(dd, rgba_in, tinted);
    prof_other(c, PROF_CLEAR, &dd->tex[v->tex]);
    flush_barrier(c);
    int at = -1;
    for (uint32_t i = 0; i < c->pass.nrt && i < 4; i++)
        if (c->pass.rt[i].id == rtv.id) { at = (int)i; break; }
    if (at < 0) {   /* a view not bound: bound alone for the clear, then the pass again */
        DkImageView const* one = &v->view;
        dkCmdBufBindRenderTargets(c->cb, &one, 1, NULL);
    }
    clear_scissor(c, dd, v, rect);
    dkCmdBufClearColorFloat(c->cb, at < 0 ? 0 : (uint32_t)at, DkColorMask_RGBA, rgba[0], rgba[1], rgba[2], rgba[3]);
    c->drawn = 1;
    restore_scissor(c);
    if (at < 0) bind_pass(c);
    trace(c, "clear_color: view %u (texture %u, format %u, %ux%u)%s", rtv.id, v->tex + 1, dd->tex[v->tex].format,
          dd->tex[v->tex].width, dd->tex[v->tex].height, at < 0 ? ", not bound" : "");
}

void gpu_dk_cmd_clear_depth(gpu_cmd* c, gpu_view dsv, uint32_t flags, float depth, uint8_t stencil, const gpu_rect* rect)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    const View* v = view_of(dd, dsv);
    if (!v) return;
    prof_other(c, PROF_CLEAR, &dd->tex[v->tex]);
    flush_barrier(c);
    const int bound = c->pass.ds.id == dsv.id;
    if (!bound) dkCmdBufBindRenderTargets(c->cb, NULL, 0, &v->view);
    clear_scissor(c, dd, v, rect);
    dkCmdBufClearDepthStencil(c->cb, (flags & GPU_CLEAR_DEPTH) != 0, depth, (flags & GPU_CLEAR_STENCIL) ? 0xFF : 0, stencil);
    c->drawn = 1;
    restore_scissor(c);
    if (!bound) bind_pass(c);
    trace(c, "clear_depth: view %u (format %u)%s", dsv.id, dd->tex[v->tex].format, bound ? "" : ", not bound");
}

void gpu_dk_cmd_set_layout(gpu_cmd* c, gpu_layout layout)
{
    BE_SCOPE();
    c->layout = layout.id;
    memset(c->table, 0, sizeof c->table);
    c->tex_dirty = 1;
    DkDev* dd = DD(c->head.dev);
    if (!layout.id || layout.id > dd->nlay) return;
    const Lay* l = &dd->lay[layout.id - 1];
    /* each CONST32 slot's uniform buffer, at its register */
    for (uint32_t s = 0; s < l->desc.nslots; s++)
        if (l->desc.slot[s].kind == GPU_SLOT_CONST32)
            for (uint32_t st = 0; st < DkStage_MaxGraphics; st++)
                if (l->stages[s] & (1u << st))
                    dkCmdBufBindUniformBuffer(c->cb, (DkStage)st, l->desc.slot[s].reg & 15,
                                              c->push_gpu + s * PUSH_UBO, PUSH_UBO);
}

void gpu_dk_cmd_set_pipeline(gpu_cmd* c, gpu_pipeline pipeline)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    if (!pipeline.v || pipeline.v > dd->npipe) return;
    Pipe* p = &dd->pipe[pipeline.v - 1];
    if (!p->ready && !pipe_ready(c->head.dev, p)) {   /* (its program is being compiled: no draw with it yet) */
        c->pipeline = 0;
        return;
    }
    c->pipeline = (uint32_t)pipeline.v;
    dkCmdBufBindShaders(c->cb, p->stage_mask, p->shaders, p->nshaders);
    dkCmdBufBindRasterizerState(c->cb, &p->rast);
    dkCmdBufBindMultisampleState(c->cb, &p->ms);
    dkCmdBufBindColorState(c->cb, &p->color);
    dkCmdBufBindColorWriteState(c->cb, &p->cw);
    dkCmdBufBindBlendStates(c->cb, 0, p->blend, 4);
    dkCmdBufBindDepthStencilState(c->cb, &p->ds);
    if (p->ds.stencilTestEnable) {
        dkCmdBufSetStencil(c->cb, DkFace_FrontAndBack, p->stencil_write, (uint8_t)c->stencil_ref, p->stencil_read);
    }
    if (p->nattr) {
        dkCmdBufBindVtxAttribState(c->cb, p->attr, p->nattr);
        const DkVtxBufferState vb = {p->stride, 0};
        dkCmdBufBindVtxBufferState(c->cb, &vb, 1);
    } else {
        dkCmdBufBindVtxAttribState(c->cb, NULL, 0);
        dkCmdBufBindVtxBufferState(c->cb, NULL, 0);
    }
    {   /* DK_RESTART_BARRIER=1 (diagnostic): a Primitives barrier when primitive restart changes */
        static int on = -1;
        static uint32_t last;
        if (on < 0) { const char* e = getenv("DK_RESTART_BARRIER"); on = e ? atoi(e) : 0; }
        const uint32_t r = (uint32_t)p->strip_cut + 1;
        if (on && last && last != r) dkCmdBufBarrier(c->cb, DkBarrier_Primitives, 0);
        last = r;
    }
    dkCmdBufSetPrimitiveRestart(c->cb, p->strip_cut != GPU_STRIP_CUT_NONE,
                                p->strip_cut == GPU_STRIP_CUT_FFFF ? 0xFFFFu : 0xFFFFFFFFu);
    trace(c, "set_pipeline: %u (%u shaders, %u attributes)", (unsigned)pipeline.v, p->nshaders, p->nattr);
}

void gpu_dk_cmd_set_topology(gpu_cmd* c, uint32_t topology)
{
    BE_SCOPE();
    switch (topology) {
    case GPU_TOPO_POINTLIST: c->prim = DkPrimitive_Points; break;
    case GPU_TOPO_LINELIST: c->prim = DkPrimitive_Lines; break;
    case GPU_TOPO_LINESTRIP: c->prim = DkPrimitive_LineStrip; break;
    case GPU_TOPO_TRIANGLESTRIP: c->prim = DkPrimitive_TriangleStrip; break;
    default: c->prim = DkPrimitive_Triangles; break;
    }
}

void gpu_dk_cmd_set_depth_write(gpu_cmd* c, uint32_t on)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    if (!c->pipeline) return;
    DkDepthStencilState ds = dd->pipe[c->pipeline - 1].ds;
    ds.depthWriteEnable = on && dd->pipe[c->pipeline - 1].depth_write ? 1 : 0;
    dkCmdBufBindDepthStencilState(c->cb, &ds);
}

void gpu_dk_cmd_set_viewport(gpu_cmd* c, const gpu_viewport* vp)
{
    BE_SCOPE();
    const DkViewport v = {vp->x, vp->y, vp->width, vp->height, vp->min_depth, vp->max_depth};
    dkCmdBufSetViewports(c->cb, 0, &v, 1);
    c->probe_vp = v;
}

void gpu_dk_cmd_set_scissor(gpu_cmd* c, const gpu_rect* rect)
{
    BE_SCOPE();
    c->scissor.x = rect->left > 0 ? (uint32_t)rect->left : 0;
    c->scissor.y = rect->top > 0 ? (uint32_t)rect->top : 0;
    c->scissor.width = rect->right > rect->left ? (uint32_t)(rect->right - rect->left) : 0;
    c->scissor.height = rect->bottom > rect->top ? (uint32_t)(rect->bottom - rect->top) : 0;
    dkCmdBufSetScissors(c->cb, 0, &c->scissor, 1);
}

void gpu_dk_cmd_set_table_pools(gpu_cmd* c, gpu_table_pool tex, gpu_table_pool samplers)
{
    (void)c; (void)tex; (void)samplers;   /* (every pool is in the device's one descriptor array each) */
}

static const Lay* lay_of(gpu_cmd* c)
{
    DkDev* dd = DD(c->head.dev);
    return c->layout && c->layout <= dd->nlay ? &dd->lay[c->layout - 1] : NULL;
}

void gpu_dk_cmd_bind_cb(gpu_cmd* c, uint32_t slot, gpu_addr addr)
{
    BE_SCOPE();
    const Lay* l = lay_of(c);
    if (!l || slot >= l->desc.nslots || !addr) return;
    c->probe_cb[slot] = addr;
    const uint32_t size = bytes_from(DD(c->head.dev), addr, DK_UNIFORM_BUF_MAX_SIZE) & ~0xFFu;
    for (uint32_t st = 0; st < DkStage_MaxGraphics; st++)
        if (l->stages[slot] & (1u << st))
            dkCmdBufBindUniformBuffer(c->cb, (DkStage)st, l->desc.slot[slot].reg & 15, addr, size ? size : 256);
    trace(c, "bind_cb: slot %u b%u at %#llx, %u bytes", slot, l->desc.slot[slot].reg, (unsigned long long)addr, size);
}

void gpu_dk_cmd_bind_raw(gpu_cmd* c, uint32_t slot, gpu_addr addr)
{
    BE_SCOPE();
    const Lay* l = lay_of(c);
    if (!l || slot >= l->desc.nslots || !addr) {
        static uint32_t said;
        if (said++ < 20) printf("[dk] raw check: bind_raw of slot %u at %#llx left out (layout %u, %u slots)\n", slot,
                                (unsigned long long)addr, c->layout, l ? l->desc.nslots : 0u);
        return;
    }
    const uint32_t reg = l->desc.slot[slot].reg;
    const uint32_t size = bytes_from(DD(c->head.dev), addr, 64u << 20);
    c->raw_addr = addr; c->raw_size = size;
    for (uint32_t st = 0; st < DkStage_MaxGraphics; st++)
        if (l->stages[slot] & (1u << st))
            dkCmdBufBindStorageBuffer(c->cb, (DkStage)st, (reg >= 16 ? reg - 16 : reg) & 15, addr, size);
    trace(c, "bind_raw: slot %u t%u at %#llx, %u bytes", slot, reg, (unsigned long long)addr, size);
}

void gpu_dk_cmd_bind_table(gpu_cmd* c, uint32_t slot, gpu_table table)
{
    BE_SCOPE();
    if (slot < GPU_MAX_SLOTS) {
        c->table[slot] = table;
        c->tex_dirty = 1;
    }
}

void gpu_dk_cmd_push_const(gpu_cmd* c, uint32_t slot, uint32_t count, const void* values, uint32_t first)
{
    BE_SCOPE();
    if (slot >= GPU_MAX_SLOTS || !count || (first + count) * 4 > PUSH_UBO) return;
    dkCmdBufPushConstants(c->cb, c->push_gpu + slot * PUSH_UBO, PUSH_UBO, first * 4, count * 4, values);
    if (slot == 5 && first == 0) {   /* (the vertex fetch's vf_desc: its 16 records inside the bound raw buffer?) */
        static uint32_t said, n, bad;
        const uint32_t v = *(const uint32_t*)values;
        c->vf_desc = v;
        n++;
        /* the records as the uniform buffer b3 (rsxc_dk.c, dk_fetch_records), which starts on 256 bytes
         * (VF_DESC_ALIGN); another program's offset (a sprite clamp's table) can be anywhere, and it reads no b3 */
        if (!((c->raw_addr + v) & 0xFFu) && (uint64_t)v + 512 <= c->raw_size)
            dkCmdBufBindUniformBuffer(c->cb, DkStage_Vertex, 3, c->raw_addr + v, 512);
        if ((uint64_t)v + 512 > c->raw_size || (v & 15)) {
            bad++;
            if (said++ < 30) printf("[dk] raw check: vf_desc %#x, raw buffer %#llx of %u bytes (%u of %u bad)\n", v,
                                    (unsigned long long)c->raw_addr, c->raw_size, bad, n);
        }
        if ((n & 0xFFFFF) == 0) printf("[dk] raw check: %u of %u vf_desc bad\n", bad, n);
    }
    trace(c, "push_const: slot %u, %u values from %u", slot, count, first);
}

void gpu_dk_cmd_push_const1(gpu_cmd* c, uint32_t slot, uint32_t value, uint32_t first)
{
    BE_SCOPE();
    gpu_dk_cmd_push_const(c, slot, 1, &value, first);
}

void gpu_dk_cmd_set_vb(gpu_cmd* c, uint32_t slot, gpu_addr addr, uint32_t size, uint32_t stride)
{
    BE_SCOPE();
    if (slot >= DK_MAX_VERTEX_BUFFERS) return;
    if (slot == 0) {
        c->probe_vb = addr;
        c->probe_stride = stride;
    }
    dkCmdBufBindVtxBuffer(c->cb, slot, addr, size);
    const DkVtxBufferState vb = {stride, 0};
    if (slot == 0) dkCmdBufBindVtxBufferState(c->cb, &vb, 1);
}

void gpu_dk_cmd_set_ib(gpu_cmd* c, gpu_addr addr, uint32_t size, gpu_format format)
{
    BE_SCOPE();
    (void)size;
    c->probe_ib = addr;
    c->idx_size = format == GPU_FORMAT_R32_UINT ? 4 : 2;
    dkCmdBufBindIdxBuffer(c->cb, format == GPU_FORMAT_R32_UINT ? DkIdxFormat_Uint32 : DkIdxFormat_Uint16, addr);
}

/* The textures the layout's tables give, each with its sampler (docs/deko3d.md). */
static void bind_textures(gpu_cmd* c)
{
    const Lay* l = lay_of(c);
    c->tex_dirty = 0;
    if (!l) return;
    for (uint32_t s = 0; s < l->desc.nslots; s++) {
        const gpu_layout_slot* ts = &l->desc.slot[s];
        if (ts->kind != GPU_SLOT_TABLE_TEX || !c->table[s].v) continue;
        const uint32_t img0 = (uint32_t)(c->table[s].v & 0xFFFFFFFFu) - 1;
        DkResHandle h[DK_NUM_TEXTURE_BINDINGS];
        const uint32_t n = ts->count > DK_NUM_TEXTURE_BINDINGS ? DK_NUM_TEXTURE_BINDINGS : ts->count;
        for (uint32_t j = 0; j < n; j++) {
            const uint32_t reg = ts->reg + j;
            uint32_t smp = 0;
            int found = 0;
            for (uint32_t q = 0; q < l->desc.nslots && !found; q++) {
                const gpu_layout_slot* ss = &l->desc.slot[q];
                if (ss->kind == GPU_SLOT_TABLE_SAMPLER && c->table[q].v && reg >= ss->reg && reg < ss->reg + ss->count) {
                    smp = (uint32_t)(c->table[q].v & 0xFFFFFFFFu) - 1 + (reg - ss->reg);
                    found = 1;
                }
            }
            for (uint32_t q = 0; q < l->desc.nstatic && !found; q++)
                if (l->desc.statics[q].reg == reg) { smp = l->static_desc[q]; found = 1; }
            if (!found && l->desc.nstatic == 1) smp = l->static_desc[0];
            h[j] = dkMakeTextureHandle(img0 + j, smp);
        }
        for (uint32_t st = 0; st < DkStage_MaxGraphics; st++)
            if (l->stages[s] & (1u << st))
                dkCmdBufBindTextures(c->cb, (DkStage)st, ts->reg, h, n);
    }
}

static uint32_t s_draw_count;   /* (DK_DRAW_ONLY, DK_BARRIER_DRAWS: the draw's vertices or indices) */

/* DK_READ_CHECK=<n> (diagnostic, 0 off): every n-th draw that fetches its vertices (vf_desc), what the GPU reads is
 * copied by the GPU itself just before the draw into a readback block (its 16 records, 512 bytes, and 512 bytes of
 * its first array from its lowest index), and compared, once the GPU is done, with the CPU's view of the same bytes
 * when the draw was recorded and again at the comparison: does the GPU see what the CPU wrote? Logged "[dk] read
 * check". */
static uint32_t s_draw_first;
static int32_t  s_draw_base;
static int      s_draw_indexed;

#define RC_N 64
#define RC_CB 3200   /* cb0's rows 0-199 (the vertex constants: the camera, the model, the bones) */
#define RC_B (1024 + RC_CB)
typedef struct { int used; uint64_t need; uint32_t pipe, count, voff, vlen, cblen; DkGpuAddr src_d, src_v, src_c; uint8_t cpu[RC_B]; } RcSample;
static RcSample s_rc[RC_N];
static uint32_t s_rc_count;   /* DK_READ_CHECK_COUNT=<n>: only the draws of n indices or vertices */
static DkMemBlock s_rc_mem;
static uint8_t* s_rc_cpu;
static DkGpuAddr s_rc_gpu;
static uint32_t s_rc_next;

static void read_check_compare(DkDev* dd, int all)
{
    static uint32_t said, seen, d_rec, d_gpu, d_cpu, v_gpu, v_cpu, c_gpu, c_cpu, c_said;
    if (!s_rc_mem) return;
    dk_fence_completed(&dd->base);
    for (uint32_t i = 0; i < RC_N; i++) {
        RcSample* r = &s_rc[i];
        if (!r->used || (!all && dd->completed < r->need)) continue;
        if (dd->completed < r->need) continue;
        dkMemBlockFlushCpuCache(s_rc_mem, i * RC_B, RC_B);
        const uint8_t* g = s_rc_cpu + i * RC_B;
        const uint8_t* now_d = cpu_of(dd, r->src_d);
        const uint8_t* now_v = r->vlen ? cpu_of(dd, r->src_v) : NULL;
        const int gd = memcmp(g, r->cpu, 512) != 0, cd = now_d && memcmp(now_d, r->cpu, 512) != 0;
        const int gv = r->vlen && memcmp(g + 512, r->cpu + 512, r->vlen) != 0;
        const int cv = now_v && memcmp(now_v, r->cpu + 512, r->vlen) != 0;
        seen++; d_gpu += gd; d_cpu += cd; v_gpu += gv; v_cpu += cv; (void)d_rec;
        if (r->cblen) {   /* cb0: what the GPU read against what the CPU had written, and the CPU's bytes now */
            const uint8_t* now_c = cpu_of(dd, r->src_c);
            const int gc = memcmp(g + 1024, r->cpu + 1024, r->cblen) != 0;
            const int cc = now_c && memcmp(now_c, r->cpu + 1024, r->cblen) != 0;
            c_gpu += gc; c_cpu += cc;
            if (gc && c_said++ < 60) {
                uint32_t at = 0;
                while (at < r->cblen && g[1024 + at] == r->cpu[1024 + at]) at++;
                const uint32_t row = at / 16;
                float gv4[4], cv4[4];
                memcpy(gv4, g + 1024 + row * 16, 16);
                memcpy(cv4, r->cpu + 1024 + row * 16, 16);
                uint32_t rows = 0;
                for (uint32_t q = 0; q < r->cblen / 16; q++) rows += memcmp(g + 1024 + q * 16, r->cpu + 1024 + q * 16, 16) != 0;
                printf("[dk] read check: pipeline %u, %u indices: GPU read other constants, %u rows from row %u: "
                       "GPU %g %g %g %g CPU %g %g %g %g (CPU now differs: %d)\n", r->pipe, r->count, rows, row, gv4[0],
                       gv4[1], gv4[2], gv4[3], cv4[0], cv4[1], cv4[2], cv4[3], cc);
            }
        }
        if ((gd || gv) && said++ < 40) {
            uint32_t at = 0;
            const uint8_t* a = gd ? g : g + 512;
            const uint8_t* b = gd ? r->cpu : r->cpu + 512;
            while (at < 512 && a[at] == b[at]) at++;
            printf("[dk] read check: pipeline %u, %u indices: GPU differs in the %s at byte %u (CPU now differs too: "
                   "records %d, vertices %d); GPU %02x%02x%02x%02x CPU %02x%02x%02x%02x\n",
                   r->pipe, r->count, gd ? "records" : "vertices", at, cd, cv, a[at & ~3u], a[(at & ~3u) + 1],
                   a[(at & ~3u) + 2], a[(at & ~3u) + 3], b[at & ~3u], b[(at & ~3u) + 1], b[(at & ~3u) + 2],
                   b[(at & ~3u) + 3]);
        }
        if ((seen & (s_rc_count ? 255 : 4095)) == 0)
            printf("[dk] read check: %u draws, GPU saw other records %u, other vertices %u, other constants %u; CPU "
                   "changed them since %u, %u, %u\n", seen, d_gpu, v_gpu, c_gpu, d_cpu, v_cpu, c_cpu);
        r->used = 0;
    }
}

/* DK_READ_CHECK_FULL=1 (with DK_READ_CHECK_COUNT): for the draws checked, every array's whole span from the lowest
 * index to the highest, and the draw's indices, copied by the GPU just before the draw, then set beside the CPU's bytes
 * of record time. Logged "[dk] full check". */
#define FC_N 8
#define FC_B (1u << 20)
typedef struct { int used; uint64_t need; uint32_t n, len[17], at[17]; DkGpuAddr src[17]; uint8_t* cpu; } FcSample;
static FcSample s_fck[FC_N];
static DkMemBlock s_fc_mem;
static uint8_t* s_fc_cpu;
static DkGpuAddr s_fc_gpu;
static uint32_t s_fc_next;

static void full_check_compare(DkDev* dd)
{
    static uint32_t seen, bad[17], said;
    dk_fence_completed(&dd->base);
    for (uint32_t i = 0; i < FC_N; i++) {
        FcSample* f = &s_fck[i];
        if (!f->used || dd->completed < f->need) continue;
        dkMemBlockFlushCpuCache(s_fc_mem, i * FC_B, FC_B);
        const uint8_t* g = s_fc_cpu + i * FC_B;
        seen++;
        for (uint32_t k = 0; k < f->n; k++) {
            if (!f->len[k] || !memcmp(g + f->at[k], f->cpu + f->at[k], f->len[k])) continue;
            bad[k]++;
            uint32_t b = 0;
            while (b < f->len[k] && g[f->at[k] + b] == f->cpu[f->at[k] + b]) b++;
            const uint8_t* now = cpu_of(dd, f->src[k]);
            if (said++ < 60)
                printf("[dk] full check: %s %u (%u bytes): GPU differs at byte %u (CPU now differs: %d)\n",
                       k == 16 ? "indices" : "array", k, f->len[k], b, now && memcmp(now, f->cpu + f->at[k], f->len[k]) != 0);
        }
        if ((seen & 63) == 0)
            printf("[dk] full check: %u draws; differ: indices %u, arrays %u %u %u %u %u %u %u %u\n", seen, bad[16], bad[0],
                   bad[1], bad[2], bad[3], bad[4], bad[5], bad[6], bad[7]);
        f->used = 0;
    }
}

/* (with the full check, once: the draw's records, c467, and attribute 7 times c467.x for its vertices: the bone index's
 * a0 = floor(v7.x * c467.x) in Demon's Souls' skinned programs) */
static float be_attr(const uint8_t* p, uint32_t type, uint32_t c)
{
    switch (type) {
    case 2: { uint32_t w = (uint32_t)p[c * 4] << 24 | (uint32_t)p[c * 4 + 1] << 16 | (uint32_t)p[c * 4 + 2] << 8 | p[c * 4 + 3];
              float f; memcpy(&f, &w, 4); return f; }
    case 4: return (float)p[c] / 255.0f;
    case 1: { const int16_t h = (int16_t)((uint16_t)p[c * 2] << 8 | p[c * 2 + 1]); return ((float)h * 2.0f + 1.0f) / 65535.0f; }
    case 5: return (float)(int16_t)((uint16_t)p[c * 2] << 8 | p[c * 2 + 1]);
    default: return (float)p[c];
    }
}
static void attr7_report(gpu_cmd* c, DkDev* dd, const uint8_t* desc, uint32_t lo, uint32_t hi)
{
    static int done;
    if (done++) return;
    for (uint32_t a = 0; a < 16; a++) {
        uint32_t rec[4]; float k[4];
        memcpy(rec, desc + a * 32, 16); memcpy(k, desc + a * 32 + 16, 16);
        printf("[dk] attr7: record %u: offset %u stride %u type %u size %u divider %u freq %u const %g %g %g %g\n", a, rec[0],
               rec[1], rec[2] & 15u, (rec[2] >> 4) & 7u, (rec[2] >> 8) & 3u, rec[3], k[0], k[1], k[2], k[3]);
    }
    const uint8_t* cb = c->probe_cb[0] ? cpu_of(dd, c->probe_cb[0]) : NULL;
    float c467[4] = {0, 0, 0, 0};
    if (cb) memcpy(c467, cb + 467 * 16, 16);
    printf("[dk] attr7: c467 %.9g %.9g %.9g %.9g, vertices %u to %u\n", c467[0], c467[1], c467[2], c467[3], lo, hi);
    uint32_t rec[4];
    memcpy(rec, desc + 7 * 32, 16);
    const uint32_t type = rec[2] & 15u;
    uint32_t n = 0, odd = 0, said = 0;
    for (uint32_t v = lo; v <= hi && type; v++) {
        const uint64_t off = rec[0] + (uint64_t)(v + (uint32_t)s_draw_base) * rec[1];
        if (off + 16 > c->raw_size) break;
        const uint8_t* p = cpu_of(dd, c->raw_addr + off);
        if (!p) break;
        const float x = be_attr(p, type, 0), prod = x * c467[0];
        const float fl = floorf(prod);
        n++;
        if (prod - fl > 0.001f && prod - fl < 0.999f) odd++;
        if (prod - fl > 0.999f || (prod - fl > 0.001f && prod - fl < 0.999f)) {
            if (said++ < 20)
                printf("[dk] attr7: vertex %u: v7.x %.9g * c467.x = %.9g (floor %g)\n", v, x, prod, fl);
        }
    }
    printf("[dk] attr7: %u vertices, %u with a product off a whole number (beyond 0.001), %u near below one\n", n, odd, said);
    {   /* the draw's primitive, indices and restart */
        const Pipe* pp = c->pipeline ? &dd->pipe[c->pipeline - 1] : NULL;
        const uint8_t* ib = s_draw_indexed && c->probe_ib ? cpu_of(dd, c->probe_ib) : NULL;
        uint32_t cut16 = 0, cut32 = 0, big = 0, mx = 0;
        for (uint32_t i = 0; ib && i < s_draw_count; i++) {
            const uint8_t* q = ib + (size_t)(s_draw_first + i) * c->idx_size;
            const uint32_t v = c->idx_size == 4 ? *(const uint32_t*)q : *(const uint16_t*)q;
            if (v == 0xFFFFu) cut16++;
            if (v == 0xFFFFFFFFu) { cut32++; continue; }
            if (v > hi) big++;
            if (v > mx) mx = v;
        }
        printf("[dk] attr7: prim %u, indexed %d, index size %u, count %u first %u base %d, strip_cut %u, "
               "cuts 16-bit %u 32-bit %u, indices past %u: %u (max %u), raw %u bytes\n",
               (unsigned)c->prim, s_draw_indexed, c->idx_size, s_draw_count, s_draw_first, s_draw_base,
               pp ? pp->strip_cut : 99u, cut16, cut32, hi, big, mx, c->raw_size);
    }
}

static void full_check(gpu_cmd* c, DkDev* dd, const uint8_t* desc)
{
    if (!s_fc_mem) {
        s_fc_mem = block(dd, FC_N * FC_B, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
        if (!s_fc_mem) return;
        s_fc_cpu = (uint8_t*)dkMemBlockGetCpuAddr(s_fc_mem);
        s_fc_gpu = dkMemBlockGetGpuAddr(s_fc_mem);
        for (uint32_t i = 0; i < FC_N; i++) s_fck[i].cpu = malloc(FC_B);
    }
    full_check_compare(dd);
    FcSample* f = &s_fck[s_fc_next++ % FC_N];
    if (f->used || !f->cpu) return;
    uint32_t lo = s_draw_first, hi = s_draw_first + s_draw_count - 1;
    const uint8_t* ib = s_draw_indexed && c->probe_ib ? cpu_of(dd, c->probe_ib) : NULL;
    uint32_t used = 0;
    f->n = 17;
    memset(f->len, 0, sizeof f->len);
    if (ib) {
        lo = ~0u; hi = 0;
        for (uint32_t j = 0; j < s_draw_count; j++) {
            const uint8_t* q = ib + (size_t)(s_draw_first + j) * c->idx_size;
            const uint32_t v = c->idx_size == 4 ? *(const uint32_t*)q : *(const uint16_t*)q;
            if (v == (c->idx_size == 4 ? 0xFFFFFFFFu : 0xFFFFu)) continue;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        if (lo > hi) return;
        attr7_report(c, dd, desc, lo, hi);
        const uint32_t len = s_draw_count * c->idx_size;
        f->src[16] = c->probe_ib + (uint64_t)s_draw_first * c->idx_size;
        f->at[16] = 0; f->len[16] = len; used = (len + 255) & ~255u;
        memcpy(f->cpu, ib + (size_t)s_draw_first * c->idx_size, len);
    }
    for (uint32_t a = 0; a < 16; a++) {
        uint32_t rec[4];
        memcpy(rec, desc + a * 32, 16);
        const uint32_t type = rec[2] & 15u, n = (rec[2] >> 4) & 7u, dv = (rec[2] >> 8) & 3u;
        if (!type || !n || dv) continue;
        static const uint8_t size[8] = {1, 2, 4, 2, 1, 2, 1, 1};
        const uint64_t from = rec[0] + (uint64_t)(lo + (uint32_t)s_draw_base) * rec[1];
        const uint64_t to = rec[0] + (uint64_t)(hi + (uint32_t)s_draw_base) * rec[1] + n * size[type & 7];
        if (to > c->raw_size || to <= from || used + (to - from) > FC_B) continue;
        const uint8_t* cv = cpu_of(dd, c->raw_addr + from);
        if (!cv) continue;
        f->src[a] = c->raw_addr + from; f->at[a] = used; f->len[a] = (uint32_t)(to - from);
        memcpy(f->cpu + used, cv, f->len[a]);
        used = (used + f->len[a] + 255) & ~255u;
    }
    f->need = dd->signalled + 2;
    f->used = 1;
    const uint32_t i = (uint32_t)(f - s_fck);
    for (uint32_t k = 0; k < 17; k++)
        if (f->len[k]) dkCmdBufCopyBuffer(c->cb, f->src[k], s_fc_gpu + (uint64_t)i * FC_B + f->at[k], f->len[k]);
}

static void read_check(gpu_cmd* c)
{
    static int every = -1;
    static uint32_t k;
    if (every < 0) {
        const char* e = getenv("DK_READ_CHECK");
        every = e ? atoi(e) : 0;
        const char* n = getenv("DK_READ_CHECK_COUNT");
        s_rc_count = n ? (uint32_t)atoi(n) : 0;
        if (every) printf("[dk] DK_READ_CHECK=%d, draws of %u\n", every, s_rc_count);
    }
    if (s_rc_count && s_draw_count != s_rc_count) return;
    if (every <= 0 || !c->raw_size || !c->raw_addr || c->vf_desc + 512 > c->raw_size || ++k % (uint32_t)every) return;
    DkDev* dd = DD(c->head.dev);
    if (!s_rc_mem) {
        s_rc_mem = block(dd, RC_N * RC_B, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
        s_rc_cpu = (uint8_t*)dkMemBlockGetCpuAddr(s_rc_mem);
        s_rc_gpu = dkMemBlockGetGpuAddr(s_rc_mem);
    }
    read_check_compare(dd, 0);
    const uint32_t i = s_rc_next++ % RC_N;
    RcSample* r = &s_rc[i];
    if (r->used) return;   /* (still in flight) */
    const DkGpuAddr d = c->raw_addr + c->vf_desc;
    const uint8_t* cd = cpu_of(dd, d);
    if (!cd) return;
    { static int full = -1;
      if (full < 0) { const char* e = getenv("DK_READ_CHECK_FULL"); full = e && atoi(e) > 0; }
      if (full && s_rc_count) full_check(c, dd, cd); }
    memcpy(r->cpu, cd, 512);
    /* the first array: its record's offset (from the raw buffer's start) and stride, at the draw's lowest index */
    r->vlen = 0;
    for (uint32_t a = 0; a < 16 && !r->vlen; a++) {
        uint32_t rec[4];
        memcpy(rec, cd + a * 32, 16);
        if ((rec[2] & 15u) == 0) continue;
        uint32_t lo = 0;
        const uint8_t* ib = s_draw_indexed && c->probe_ib ? cpu_of(dd, c->probe_ib) : NULL;
        if (ib) {
            lo = ~0u;
            for (uint32_t j = 0; j < s_draw_count; j++) {
                const uint8_t* q = ib + (size_t)(s_draw_first + j) * c->idx_size;
                const uint32_t v = c->idx_size == 4 ? *(const uint32_t*)q : *(const uint16_t*)q;
                if (v != (c->idx_size == 4 ? 0xFFFFFFFFu : 0xFFFFu) && v < lo) lo = v;
            }
            if (lo == ~0u) lo = 0;
        } else lo = s_draw_first;
        const uint32_t off = rec[0] + (lo + (uint32_t)s_draw_base) * rec[1];
        if ((uint64_t)off + 512 > c->raw_size) break;
        const uint8_t* cv = cpu_of(dd, c->raw_addr + off);
        if (!cv) break;
        memcpy(r->cpu + 512, cv, 512);
        r->voff = off; r->vlen = 512; r->src_v = c->raw_addr + off;
    }
    r->src_d = d; r->pipe = c->pipeline; r->count = s_draw_count;
    r->cblen = 0;
    {   const uint8_t* cc = c->probe_cb[0] ? cpu_of(dd, c->probe_cb[0]) : NULL;
        if (cc) { memcpy(r->cpu + 1024, cc, RC_CB); r->cblen = RC_CB; r->src_c = c->probe_cb[0]; } }
    r->need = dd->signalled + 2;
    r->used = 1;
    dkCmdBufCopyBuffer(c->cb, d, s_rc_gpu + i * RC_B, 512);
    if (r->vlen) dkCmdBufCopyBuffer(c->cb, r->src_v, s_rc_gpu + i * RC_B + 512, 512);
    if (r->cblen) dkCmdBufCopyBuffer(c->cb, r->src_c, s_rc_gpu + i * RC_B + 1024, RC_CB);
}

/* DK_BARRIER_DRAWS=<n>[,<n>...] (default none): a Primitives barrier before each draw of n indices or vertices. A
 * draw of Demon's Souls' destroyed debris at the Palace (model 04809690, 447 indices) flickered, and a Primitives
 * barrier before it cured it (DK_BARRIER_DRAWS=447, the default from 2026-12-16). The cause was uam's DomCSE pass,
 * as for the fountain (nv50_ir_peephole.cpp, banjoFlags): without it, 0 of 40 captures flicker without the barrier
 * too (series f50, 2026-12-17), so the barrier is off; the setting stays for tests.
 * DK_BARRIER_LOG=<n>: the first n draws of the pipeline of the first such draw, logged with what they bind. */
static int barrier_draw(gpu_cmd* c)
{
    static int n = -1, logn;
    static uint32_t list[8], log_pipe;
    if (n < 0) {
        const char* e = getenv("DK_BARRIER_DRAWS");
        const char* l = getenv("DK_BARRIER_LOG");
        if (!e) e = "";
        n = 0;
        while (*e && n < 8) {
            char* end;
            const unsigned long v = strtoul(e, &end, 0);
            if (end == e) break;
            if (v) list[n++] = (uint32_t)v;
            e = *end == ',' ? end + 1 : end;
        }
        logn = l ? atoi(l) : 0;
        printf("[dk] DK_BARRIER_DRAWS: %d counts%s\n", n, logn ? ", logged" : "");
    }
    int hit = 0;
    for (int i = 0; i < n; i++) hit |= s_draw_count == list[i];
    if (hit && logn && !log_pipe) log_pipe = c->pipeline;
    if (logn > 0 && log_pipe) {   /* (every draw from the first hit on) */
        logn--;
        uint32_t lo = ~0u, hi = 0;
        const uint8_t* ib = s_draw_indexed && c->probe_ib ? cpu_of(DD(c->head.dev), c->probe_ib) : NULL;
        for (uint32_t i = 0; ib && i < s_draw_count; i++) {
            const uint8_t* q = ib + (size_t)(s_draw_first + i) * c->idx_size;
            const uint32_t v = c->idx_size == 4 ? *(const uint32_t*)q : *(const uint16_t*)q;
            if (v == (c->idx_size == 4 ? 0xFFFFFFFFu : 0xFFFFu)) continue;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        printf("[dk] barrier log: vertices %u to %u, viewport %.0fx%.0f\n", lo, hi, c->probe_vp.width, c->probe_vp.height);
        printf("[dk] barrier log: pipeline %u, %s %u from %u base %d, prim %u, ib %#llx (%u bytes), vb %#llx, cb0 %#llx, "
               "drawn %d, hit %d\n",
               c->pipeline, s_draw_indexed ? "indices" : "vertices", s_draw_count, s_draw_first, s_draw_base,
               (unsigned)c->prim, (unsigned long long)c->probe_ib, c->idx_size, (unsigned long long)c->probe_vb,
               (unsigned long long)c->probe_cb[0], c->drawn, hit);
    }
    return hit;
}

static void before_draw(gpu_cmd* c)
{
    prof_draw(c);
    flush_barrier(c);
    {   /* DK_DRAW_INVALIDATE=1 (diagnostic): the GPU's caches invalidated before every draw, 2: and a full barrier.
         * DK_DRAW_INV_FLAGS=<mask> (deko3D's DkInvalidateFlags: 1 image, 2 shader, 4 descriptors, 8 zcull, 16 L2;
         * default 0x13), 0: the barrier alone. DK_DRAW_BARRIER=<DkBarrier> for 2 (default 4, full: 1 tiles,
         * 2 fragments, 3 primitives). DK_DRAW_ONLY=<n>: only before draws of n vertices or indices, -1: only
         * before the first draw on the targets of a pass, -2: only when the primitive type changes. */
        static int inv = -1, bar = DkBarrier_Full, only;
        static uint32_t fl;
        if (inv < 0) {
            const char* e = getenv("DK_DRAW_INVALIDATE");
            const char* f = getenv("DK_DRAW_INV_FLAGS");
            fl = f ? (uint32_t)strtoul(f, NULL, 0)
                   : DkInvalidateFlags_Image | DkInvalidateFlags_Shader | DkInvalidateFlags_L2Cache;
            const char* b = getenv("DK_DRAW_BARRIER");
            if (b) bar = atoi(b);
            const char* o = getenv("DK_DRAW_ONLY");
            only = o ? atoi(o) : 0;
            if (only) printf("[dk] DK_DRAW_ONLY=%d\n", only);
            inv = e ? atoi(e) : 0;
            if (inv) printf("[dk] DK_DRAW_INVALIDATE=%d, barrier %d, flags 0x%x before every draw\n", inv, bar, fl);
        }
        static uint32_t last_prim;
        const int prim_changed = last_prim && last_prim != (uint32_t)c->prim + 1;
        last_prim = (uint32_t)c->prim + 1;
        if (inv && (!only || (only == -2 ? prim_changed : only < 0 ? !c->drawn : s_draw_count == (uint32_t)only))) {
            static uint32_t said;
            if (only > 0 && said++ < 3) printf("[dk] DK_DRAW_ONLY: a draw of %u, pipeline %u\n", s_draw_count, c->pipeline);
            dkCmdBufBarrier(c->cb, inv >= 2 ? (DkBarrier)bar : DkBarrier_None, fl);
        }
    }
    if (barrier_draw(c)) dkCmdBufBarrier(c->cb, DkBarrier_Primitives, 0);
    read_check(c);
    if (c->tex_dirty) bind_textures(c);
}

/* The CPU's view of a GPU address in a CPU-visible block, or NULL. */
static const uint8_t* cpu_of(DkDev* dd, DkGpuAddr addr)
{
    for (uint32_t i = 0; i < dd->nchunks; i++) {
        const Chunk* k = &dd->chunks[i];
        if (k->cpu && addr >= k->gpu && addr < k->gpu + k->size) return k->cpu + (addr - k->gpu);
    }
    return NULL;
}

/* DESNX_DK_DRAW_PROBE=1 (settings.txt): the first draw of each pipeline into each colour target
 * smaller than the screen is described in the log once: the target, the viewport, the first
 * four vertices' position (attribute 0) and attribute 8 (the first texture coordinate of the
 * core's 256-byte vertices), and the vertex constants c[467], posscale and posoffset. For the
 * passes that reduce the picture (stage 14's streaks). */
static void draw_probe(gpu_cmd* c, int indexed, uint32_t count, uint32_t first, int32_t base)
{
    static int on = -1, lines;
    if (on < 0) on = knob("DESNX_DK_DRAW_PROBE", 0);
    if (!on || lines >= 60 || !c->pass.nrt) return;
    DkDev* dd = DD(c->head.dev);
    const View* rv = view_of(dd, c->pass.rt[0]);
    if (!rv) return;
    const Tex* rt = &dd->tex[rv->tex];
    const Swap* s = &dd->swap[0];
    if (rt->width >= s->width && rt->height >= s->height) return;
    const uint32_t k[] = {c->pipeline, rt->width, rt->height};
    if (!census_new(census_key(7, k, 3))) return;
    lines++;
    const Pipe* p = &dd->pipe[c->pipeline - 1];
    char line[1600];
    int n = snprintf(line, sizeof line,
                     "[dk] probe: pipeline %u (%u attributes, stride %u) to %ux%u format %u, viewport %.1f,%.1f %.1fx%.1f, "
                     "%s %u from %u (base %d):",
                     c->pipeline, p->nattr, c->probe_stride, rt->width, rt->height, rt->format, c->probe_vp.x,
                     c->probe_vp.y, c->probe_vp.width, c->probe_vp.height, indexed ? "indices" : "vertices", count, first,
                     base);
    const uint8_t* vb = p->nattr && c->probe_vb ? cpu_of(dd, c->probe_vb) : NULL;
    const uint8_t* ib = indexed && c->probe_ib ? cpu_of(dd, c->probe_ib) : NULL;
    for (uint32_t i = 0; vb && i < 4 && i < count && n < (int)sizeof line; i++) {
        int64_t vi = (int64_t)first + i;
        if (indexed) {
            if (!ib) break;
            const uint8_t* q = ib + (size_t)(first + i) * c->idx_size;
            uint32_t ix = 0;
            memcpy(&ix, q, c->idx_size);
            vi = (int64_t)ix + base;
        }
        float a0[4], a8[4];
        memcpy(a0, vb + (size_t)vi * c->probe_stride, sizeof a0);
        memcpy(a8, vb + (size_t)vi * c->probe_stride + 128, sizeof a8);
        n += snprintf(line + n, sizeof line - (size_t)n, " v%lld pos(%g %g %g %g) a8(%g %g %g %g);", (long long)vi,
                      a0[0], a0[1], a0[2], a0[3], a8[0], a8[1], a8[2], a8[3]);
    }
    const uint8_t* cb = c->probe_cb[0] ? cpu_of(dd, c->probe_cb[0]) : NULL;
    if (cb && n < (int)sizeof line) {
        float k467[4], ps[4], po[4];
        memcpy(k467, cb + 467 * 16, 16);
        memcpy(ps, cb + 512 * 16, 16);
        memcpy(po, cb + 513 * 16, 16);
        n += snprintf(line + n, sizeof line - (size_t)n,
                      " c467(%g %g %g %g) posscale(%g %g %g %g) posoffset(%g %g %g %g)", k467[0], k467[1], k467[2],
                      k467[3], ps[0], ps[1], ps[2], ps[3], po[0], po[1], po[2], po[3]);
    }
    /* the fragment program's b1 (rsx_texscale[0], [1]) and what its unit 0 holds */
    const Lay* l = lay_of(c);
    for (uint32_t s = 0; l && s < l->desc.nslots && n < (int)sizeof line; s++) {
        const gpu_layout_slot* ls = &l->desc.slot[s];
        if (ls->kind == GPU_SLOT_CB && ls->reg == 1 && c->probe_cb[s]) {
            const uint8_t* b1 = cpu_of(dd, c->probe_cb[s]);
            if (b1) {
                float t0[4], t1[4];
                memcpy(t0, b1, 16);
                memcpy(t1, b1 + 16, 16);
                n += snprintf(line + n, sizeof line - (size_t)n, " texscale0(%g %g) texscale1(%g %g)", t0[0], t0[1],
                              t1[0], t1[1]);
            }
        }
        if (ls->kind == GPU_SLOT_TABLE_TEX && c->table[s].v) {
            const uint32_t img0 = (uint32_t)(c->table[s].v & 0xFFFFFFFFu) - 1;
            for (uint32_t q = 0; q < dd->ntpool; q++) {
                const TPool* tp = &dd->tpool[q];
                if (tp->kind != GPU_TABLE_TEX || img0 < tp->base || img0 >= tp->base + tp->count || !tp->memo) continue;
                const gpu_view_desc* vd = &tp->memo[img0 - tp->base];
                const Tex* tt = tex_of(dd, vd->texture);
                if (tt)
                    n += snprintf(line + n, sizeof line - (size_t)n,
                                  " unit0: texture %ux%u format %u (use %#x, %u layers) as format %u dim %u swizzle %#x",
                                  tt->width, tt->height, tt->format, tt->use, tt->layers, vd->format, vd->dim,
                                  vd->swizzle);
                else
                    n += snprintf(line + n, sizeof line - (size_t)n, " unit0: empty");
                break;
            }
        }
    }
    printf("%s\n", line);
}

void gpu_dk_cmd_draw(gpu_cmd* c, uint32_t vertices, uint32_t instances, uint32_t first_vertex, uint32_t first_instance)
{
    BE_SCOPE();
    if (!c->pipeline) return;
    draw_probe(c, 0, vertices, first_vertex, 0);
    s_draw_count = vertices; s_draw_first = first_vertex; s_draw_base = 0; s_draw_indexed = 0;
    before_draw(c);
    dkCmdBufDraw(c->cb, c->prim, vertices, instances ? instances : 1, first_vertex, first_instance);
    c->drawn = 1;
    trace(c, "draw: %u vertices from %u, primitive %u, pipeline %u", vertices, first_vertex, (unsigned)c->prim, c->pipeline);
}

void gpu_dk_cmd_draw_indexed(gpu_cmd* c, uint32_t indices, uint32_t instances, uint32_t first_index, int32_t base_vertex,
                             uint32_t first_instance)
{
    BE_SCOPE();
    if (!c->pipeline) return;
    draw_probe(c, 1, indices, first_index, base_vertex);
    s_draw_count = indices; s_draw_first = first_index; s_draw_base = base_vertex; s_draw_indexed = 1;
    before_draw(c);
    dkCmdBufDrawIndexed(c->cb, c->prim, indices, instances ? instances : 1, first_index, base_vertex, first_instance);
    c->drawn = 1;
    trace(c, "draw_indexed: %u indices from %u, base %d, pipeline %u", indices, first_index, base_vertex, c->pipeline);
}

/* Barriers: gathered, and made coarse (deko3D has no per-resource ones). */
static uint32_t state_flags(gpu_state after)
{
    uint32_t f = 0x80000000u;   /* (a barrier, with no cache to invalidate) */
    if (after & (GPU_STATE_PIXEL_SHADER_RESOURCE | GPU_STATE_NON_PIXEL_SHADER_RESOURCE | GPU_STATE_COPY_SOURCE))
        f |= DkInvalidateFlags_Image;
    if (after & (GPU_STATE_VERTEX_AND_CONSTANT_BUFFER | GPU_STATE_INDEX_BUFFER)) f |= DkInvalidateFlags_Shader;
    if (after == GPU_STATE_COMMON) f |= DkInvalidateFlags_Image | DkInvalidateFlags_Shader;
    if (after & (GPU_STATE_DEPTH_WRITE | GPU_STATE_DEPTH_READ)) f |= DkInvalidateFlags_Zcull;
    return f;
}

void gpu_dk_cmd_barrier(gpu_cmd* c, gpu_texture texture, gpu_state before, gpu_state after)
{
    BE_SCOPE();
    (void)texture; (void)before;
    c->barrier |= state_flags(after);
}

void gpu_dk_cmd_barrier_n(gpu_cmd* c, uint32_t n, const gpu_barrier* list)
{
    BE_SCOPE();
    for (uint32_t i = 0; i < n; i++)
        c->barrier |= list[i].type == GPU_BARRIER_ALIASING ? 0x80000000u : state_flags(list[i].after);
}

/* A subresource's view for a copy: its mip, the whole of its layers (a rect's z picks one). */
static void copy_view(const Tex* t, uint32_t sub, DkImageView* v, uint32_t* layer)
{
    const uint32_t mip = sub % t->mips;
    *layer = (sub / t->mips) % t->layers;
    dkImageViewDefaults(v, &t->image);
    v->mipLevelOffset = (uint8_t)mip;
    v->mipLevelCount = 1;
    if (t->depth && sub / (t->mips * t->layers) == 1) v->dsSource = DkDsSource_Stencil;
}

static void sub_size(const Tex* t, uint32_t sub, uint32_t* w, uint32_t* h)
{
    const uint32_t mip = sub % t->mips;
    *w = t->width >> mip;
    *h = t->height >> mip;
    if (!*w) *w = 1;
    if (!*h) *h = 1;
}

void gpu_dk_cmd_copy_texture(gpu_cmd* c, gpu_texture dst, uint32_t dst_sub, uint32_t x, uint32_t y, uint32_t z,
                             gpu_texture src, uint32_t src_sub, const gpu_box* box)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    const Tex* d = tex_of(dd, dst);
    const Tex* s = tex_of(dd, src);
    if (!d || !s) return;
    prof_other(c, PROF_COPY, d);
    flush_barrier(c);
    DkImageView sv, dv;
    uint32_t sl, dl, w, h;
    copy_view(s, src_sub, &sv, &sl);
    copy_view(d, dst_sub, &dv, &dl);
    sub_size(s, src_sub, &w, &h);
    DkImageRect sr = {0, 0, sl, w, h, 1};
    if (box) {
        sr.x = box->left;
        sr.y = box->top;
        sr.width = box->right - box->left;
        sr.height = box->bottom - box->top;
    }
    const DkImageRect dr = {x, y, dl + z, sr.width, sr.height, 1};
    pass_barrier(c);
    flush_barrier(c);
    dkCmdBufCopyImage(c->cb, &sv, &sr, &dv, &dr, 0);
    c->drawn = 1;
    if (census_on()) {
        const uint32_t k[] = {s->format, d->format, s->width, s->height, d->width, d->height, sr.width, sr.height,
                              s->use, d->use};
        if (census_new(census_key(3, k, 10)))
            printf("[dk] census: copy, format %u (%ux%u, use %#x) %ux%u at %u,%u to format %u (%ux%u, use %#x) at %u,%u "
                   "(submit %u)\n",
                   s->format, s->width, s->height, s->use, sr.width, sr.height, sr.x, sr.y, d->format, d->width,
                   d->height, d->use, x, y, s_now);
    }
    trace(c, "copy_texture: %u (format %u) sub %u %ux%u at %u,%u to %u (format %u) sub %u at %u,%u,%u", src.id, s->format,
          src_sub, sr.width, sr.height, sr.x, sr.y, dst.id, d->format, dst_sub, x, y, dr.z);
}

void gpu_dk_cmd_copy_texture_whole(gpu_cmd* c, gpu_texture dst, gpu_texture src)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    const Tex* s = tex_of(dd, src);
    if (!s) return;
    for (uint32_t sub = 0; sub < s->mips * s->layers; sub++)
        gpu_dk_cmd_copy_texture(c, dst, sub, 0, 0, 0, src, sub, NULL);
}

void gpu_dk_cmd_copy_buf_to_tex(gpu_cmd* c, gpu_texture dst, uint32_t dst_sub, uint32_t x, uint32_t y, uint32_t z,
                                gpu_buffer src, const gpu_footprint* from)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    const Tex* t = tex_of(dd, dst);
    const Buf* b = buf_of(dd, src);
    if (!t || !b || !from) return;
    prof_other(c, PROF_COPY, t);
    flush_barrier(c);
    DkImageView v;
    uint32_t layer;
    copy_view(t, dst_sub, &v, &layer);
    uint32_t w = from->width, h = from->height;
    uint32_t sw, sh;
    sub_size(t, dst_sub, &sw, &sh);
    if (x + w > sw) w = sw > x ? sw - x : 0;   /* (a BC footprint's whole blocks past a small mip) */
    if (y + h > sh) h = sh > y ? sh - y : 0;
    if (!w || !h) return;
    const uint32_t rows = t->block ? (from->height + 3) / 4 : from->height;
    const DkCopyBuf cb = {b->gpu + from->offset, from->row_pitch, rows};
    const DkImageRect r = {x, y, layer + z, w, h, 1};
    pass_barrier(c);
    flush_barrier(c);
    dkCmdBufCopyBufferToImage(c->cb, &cb, &v, &r, 0);
    c->drawn = 1;
    if (census_on() && (t->use & (GPU_USE_RT | GPU_USE_DS))) {
        const uint32_t k[] = {t->format, t->width, t->height, w, h, t->use};
        if (census_new(census_key(4, k, 6)))
            printf("[dk] census: upload to a target, format %u (%ux%u, use %#x), %ux%u at %u,%u, pitch %u (submit %u)\n",
                   t->format, t->width, t->height, t->use, w, h, x, y, from->row_pitch, s_now);
    }
    trace(c, "copy_buf_to_tex: buffer %u (%llu bytes) at %llu, pitch %u, %u rows, to %u (format %u, %ux%u) sub %u, %ux%u at %u,%u,%u",
          src.id, (unsigned long long)b->size, (unsigned long long)from->offset, from->row_pitch, rows, dst.id, t->format,
          t->width, t->height, dst_sub, w, h, x, y, r.z);
}

void gpu_dk_cmd_copy_tex_to_buf(gpu_cmd* c, gpu_buffer dst, const gpu_footprint* to, gpu_texture src, uint32_t src_sub,
                                const gpu_box* box)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    const Tex* t = tex_of(dd, src);
    const Buf* b = buf_of(dd, dst);
    if (!t || !b || !to) return;
    prof_other(c, PROF_COPY, t);
    flush_barrier(c);
    DkImageView v;
    uint32_t layer, w, h;
    copy_view(t, src_sub, &v, &layer);
    sub_size(t, src_sub, &w, &h);
    DkImageRect r = {0, 0, layer, w, h, 1};
    if (box) {
        r.x = box->left;
        r.y = box->top;
        r.width = box->right - box->left;
        r.height = box->bottom - box->top;
    }
    const uint32_t rows = t->block ? (r.height + 3) / 4 : r.height;
    const DkCopyBuf cb = {b->gpu + to->offset, to->row_pitch, rows};
    pass_barrier(c);
    flush_barrier(c);
    dkCmdBufCopyImageToBuffer(c->cb, &v, &r, &cb, 0);
    c->drawn = 1;
    prof_other(c, PROF_END, NULL);   /* (what comes after it is not the copy's) */
    if (census_on()) {
        const uint32_t k[] = {t->format, t->width, t->height, r.width, r.height, t->use};
        if (census_new(census_key(5, k, 6)))
            printf("[dk] census: readback, format %u (%ux%u, use %#x), %ux%u at %u,%u (submit %u)\n", t->format, t->width,
                   t->height, t->use, r.width, r.height, r.x, r.y, s_now);
    }
    trace(c, "copy_tex_to_buf: %u (format %u) sub %u, %ux%u at %u,%u, to buffer %u (%llu bytes) at %llu, pitch %u", src.id,
          t->format, src_sub, r.width, r.height, r.x, r.y, dst.id, (unsigned long long)b->size,
          (unsigned long long)to->offset, to->row_pitch);
}

void gpu_dk_cmd_copy_buffer(gpu_cmd* c, gpu_buffer dst, uint64_t dst_offset, gpu_buffer src, uint64_t src_offset,
                            uint64_t size)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    const Buf* d = buf_of(dd, dst);
    const Buf* s = buf_of(dd, src);
    if (!d || !s || !size) return;
    flush_barrier(c);
    dkCmdBufCopyBuffer(c->cb, s->gpu + src_offset, d->gpu + dst_offset, (uint32_t)size);
    trace(c, "copy_buffer: %llu bytes from %u at %llu to %u at %llu", (unsigned long long)size, src.id,
          (unsigned long long)src_offset, dst.id, (unsigned long long)dst_offset);
}

void gpu_dk_cmd_resolve(gpu_cmd* c, gpu_texture dst, uint32_t dst_sub, gpu_texture src, uint32_t src_sub, gpu_format format)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    const Tex* d = tex_of(dd, dst);
    const Tex* s = tex_of(dd, src);
    (void)format;
    if (!d || !s) return;
    prof_other(c, PROF_COPY, d);
    flush_barrier(c);
    DkImageView sv, dv;
    uint32_t sl, dl;
    copy_view(s, src_sub, &sv, &sl);
    copy_view(d, dst_sub, &dv, &dl);
    pass_barrier(c);
    flush_barrier(c);
    dkCmdBufResolveImage(c->cb, &sv, &dv);
    c->drawn = 1;
    if (census_on()) {
        const uint32_t k[] = {s->format, d->format, s->width, s->height, s->samples};
        if (census_new(census_key(6, k, 5)))
            printf("[dk] census: resolve, format %u (%ux%u, %u samples) to format %u (submit %u)\n", s->format, s->width,
                   s->height, s->samples, d->format, s_now);
    }
    trace(c, "resolve: %u to %u", src.id, dst.id);
}

static const QPool* qpool_of(gpu_cmd* c, gpu_query_pool pool)
{
    DkDev* dd = DD(c->head.dev);
    return pool.id && pool.id <= dd->nqpool ? &dd->qpool[pool.id - 1] : NULL;
}

void gpu_dk_cmd_query_reset(gpu_cmd* c, gpu_query_pool pool, uint32_t first, uint32_t count)
{
    (void)c; (void)pool; (void)first; (void)count;   /* (query_begin resets the counter) */
}

void gpu_dk_cmd_query_begin(gpu_cmd* c, gpu_query_pool pool, uint32_t index)
{
    BE_SCOPE();
    const QPool* q = qpool_of(c, pool);
    if (!q || index >= q->count) return;
    dkCmdBufResetCounter(c->cb, DkCounter_SamplesPassed);
}

void gpu_dk_cmd_query_end(gpu_cmd* c, gpu_query_pool pool, uint32_t index)
{
    BE_SCOPE();
    const QPool* q = qpool_of(c, pool);
    if (!q || index >= q->count) return;
    dkCmdBufReportCounter(c->cb, DkCounter_SamplesPassed, q->gpu + (uint64_t)index * 16);
    trace(c, "query_end: %u", index);
}

void gpu_dk_cmd_query_resolve(gpu_cmd* c, gpu_query_pool pool, uint32_t first, uint32_t count, gpu_buffer dst,
                              uint64_t offset)
{
    DkDev* dd = DD(c->head.dev);
    const QPool* q = qpool_of(c, pool);
    const Buf* b = buf_of(dd, dst);
    if (!q || !b || first + count > q->count) return;
    dkCmdBufBarrier(c->cb, DkBarrier_Full, 0);
    for (uint32_t i = 0; i < count; i++)   /* each report is {value, timestamp}: the value */
        dkCmdBufCopyBuffer(c->cb, q->gpu + (uint64_t)(first + i) * 16, b->gpu + offset + (uint64_t)i * 8, 8);
    trace(c, "query_resolve: %u from %u", count, first);
}

void gpu_dk_cmd_set_stencil_ref(gpu_cmd* c, uint32_t ref)
{
    BE_SCOPE();
    DkDev* dd = DD(c->head.dev);
    c->stencil_ref = ref;
    if (!c->pipeline) return;
    const Pipe* p = &dd->pipe[c->pipeline - 1];
    dkCmdBufSetStencil(c->cb, DkFace_FrontAndBack, p->stencil_write, (uint8_t)ref, p->stencil_read);
}

void gpu_dk_cmd_set_blend_factor(gpu_cmd* c, const float rgba[4])
{
    BE_SCOPE();
    dkCmdBufSetBlendConst(c->cb, rgba[0], rgba[1], rgba[2], rgba[3]);
}

void gpu_dk_cmd_marker(gpu_cmd* c, const char* text, uint32_t len)
{
    (void)c; (void)text; (void)len;
}

/* The per-draw device calls. */
void gpu_dk_fast_table_write_tex(gpu_device* d, gpu_table_pool pool, uint32_t index, const gpu_view_desc* srv)
{
    dk_table_write_tex(d, pool, index, srv);
}
void gpu_dk_fast_table_writer_tex(gpu_device* d, gpu_table_writer w, uint32_t index, const gpu_view_desc* srv)
{
    dk_table_writer_tex(d, w, index, srv);
}
void gpu_dk_fast_table_write_sampler(gpu_device* d, gpu_table_pool pool, uint32_t index, gpu_sampler s)
{
    dk_table_write_sampler(d, pool, index, s);
}
gpu_table gpu_dk_fast_table_ref(gpu_device* d, gpu_table_pool pool, uint32_t index)
{
    return dk_table_ref(d, pool, index);
}
gpu_addr gpu_dk_fast_buffer_addr(gpu_device* d, gpu_buffer b) { return dk_buffer_addr(d, b); }

/* The tables of functions. */
#define DK_VT_ENTRY(name, form, ret, params, args) .name = dk_##name,
static const gpu_vt k_vt = { GPU_VT_FUNCS(DK_VT_ENTRY) };
#undef DK_VT_ENTRY

#define DK_OP_ENTRY(name, form, ret, params, args) .name = gpu_dk_cmd_##name,
static const gpu_cmd_ops k_cmd_ops = { GPU_CMD_OPS(DK_OP_ENTRY) };
#undef DK_OP_ENTRY

/* ---------------------------------------------------------------------------
 * The start
 * -------------------------------------------------------------------------*/

static void debug_cb(void* user, const char* context, DkResult result, const char* message)
{
    (void)user;
    /* deko3D stops the process after an error it reports (svcBreak, module 359, the result as description: the
     * Nexus's load died so, 2026-12-11): the line goes to the card at once, with the heap's state */
    struct mallinfo mi = mallinfo();
    extern char* fake_heap_end;
    const unsigned long long left = (unsigned long long)(fake_heap_end - (char*)sbrk(0));
    nx_log_fatal("[dk] deko3D: %s: %s (result %d); heap: %llu MB never taken, %llu MB in free blocks\n",
                 context ? context : "?", message ? message : "?", (int)result, left >> 20,
                 (unsigned long long)mi.fordblks >> 20);
}

/* Zero copy, step 1 (DESNX_DK_ZC_PROBE, default 1): can the GPU read guest memory where it is? Guest memory is heap
 * memory mapped into the 4 GB window with svcMapProcessCodeMemory (nx_guest.c); a memory block made on a piece of
 * the window says whether nvmap takes that memory, and a cache clean of it what keeping the GPU's view current would
 * cost (the GPU does not see the CPU's caches). Once, at the first present: "[dk] zero copy probe: ..." */
static void zc_probe(DkDev* dd)
{
    static int done;
    if (done) return;
    done = 1;
    const char* e = getenv("DESNX_DK_ZC_PROBE");
    if (e && *e == '0') return;
    extern uint8_t* vm_base;
    if (!vm_base) return;
    static const struct { const char* what; uint32_t ea, size; } at[] = {
        {"RSX local", 0xC0000000u, 16u << 20}, {"main", 0x00100000u, 16u << 20},
    };
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        uint8_t* host = vm_base + at[i].ea;
        DkMemBlockMaker m;
        dkMemBlockMakerDefaults(&m, dd->dev, at[i].size);
        m.flags = DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached;
        m.storage = host;
        const uint64_t t0 = armGetSystemTick();
        DkMemBlock b = dkMemBlockCreate(&m);
        const uint64_t t1 = armGetSystemTick();
        if (!b) {
            printf("[dk] zero copy probe: %s memory at 0x%08X (%u MB): no memory block (%.2f ms)\n", at[i].what,
                   at[i].ea, at[i].size >> 20, armTicksToNs(t1 - t0) / 1e6);
            continue;
        }
        const DkGpuAddr g = dkMemBlockGetGpuAddr(b);
        const uint64_t t2 = armGetSystemTick();
        armDCacheClean(host, at[i].size);
        const uint64_t t3 = armGetSystemTick();
        dkMemBlockDestroy(b);
        printf("[dk] zero copy probe: %s memory at 0x%08X (%u MB): a memory block, GPU address 0x%llX, made in %.2f ms;"
               " a cache clean of it %.2f ms\n", at[i].what, at[i].ea, at[i].size >> 20, (unsigned long long)g,
               armTicksToNs(t1 - t0) / 1e6, armTicksToNs(t3 - t2) / 1e6);
    }
}

static DkMemBlock block(DkDev* dd, uint32_t size, uint32_t flags)
{
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, dd->dev, (uint32_t)align_up(size, DK_MEMBLOCK_ALIGNMENT));
    m.flags = flags;
    return dkMemBlockCreate(&m);
}

gpu_device* gpu_dk_create(const gpu_device_desc* desc)
{
    DkDev* dd = calloc(1, sizeof *dd);
    if (!dd) return NULL;
    dd->base.vt = &k_vt;
    dd->base.caps.api = GPU_API_VULKAN;   /* (the nearest: explicit memory, y as D3D12 has it here) */
    dd->base.caps.bits = GPU_CAP_GS | GPU_CAP_D24S8 | GPU_CAP_DEPTH_CLAMP | GPU_CAP_MIRROR_ONCE | GPU_CAP_BORDER |
                         GPU_CAP_ANISO16 | GPU_CAP_SWIZZLE | GPU_CAP_BC | GPU_CAP_RGBA32F_BLEND |
                         GPU_CAP_RGBA32F_FILTER | GPU_CAP_OCCLUSION_PRECISE | GPU_CAP_NULL_DESCRIPTOR |
                         GPU_CAP_UNUSED_ATTACHMENTS;
    if (desc) dd->base.caps.bits &= ~desc->cap_mask;
    dd->base.caps.cb_align = DK_UNIFORM_BUF_ALIGNMENT;
    dd->base.caps.max_aniso = 16;
    dd->base.caps.host_import_align = 0;

    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dm.cbDebug = debug_cb;
    dd->dev = dkDeviceCreate(&dm);
    if (!dd->dev) { free(dd); return NULL; }
    s_crumb_dev = dd;
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, dd->dev);
    qm.flags = DkQueueFlags_Graphics | DkQueueFlags_HighPrio;
    qm.commandMemorySize = 4u << 20;
    qm.flushThreshold = 256u << 10;
    dd->queue = dkQueueCreate(&qm);

    dd->buf = calloc(MAX_BUFFERS, sizeof *dd->buf);
    dd->buf_free = calloc(MAX_BUFFERS, sizeof *dd->buf_free);
    dd->tex = calloc(MAX_TEXTURES, sizeof *dd->tex);
    dd->tex_free = calloc(MAX_TEXTURES, sizeof *dd->tex_free);
    dd->view = calloc(MAX_VIEWS, sizeof *dd->view);
    dd->view_free = calloc(MAX_VIEWS, sizeof *dd->view_free);
    dd->smp = calloc(MAX_SAMPLERS, sizeof *dd->smp);
    dd->shd = calloc(MAX_SHADERS, sizeof *dd->shd);
    dd->shd_free = calloc(MAX_SHADERS, sizeof *dd->shd_free);
    dd->pipe = calloc(MAX_PIPELINES, sizeof *dd->pipe);
    dd->buf_gen = calloc(MAX_BUFFERS, 1);
    dd->tex_gen = calloc(MAX_TEXTURES, 1);
    dd->view_gen = calloc(MAX_VIEWS, 1);
    const uint32_t flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    dd->img_desc_mem = block(dd, IMAGE_DESCS * sizeof(DkImageDescriptor), flags);
    dd->smp_desc_mem = block(dd, SAMPLER_DESCS * sizeof(DkSamplerDescriptor), flags);
    dd->code_mem = block(dd, CODE_SIZE, flags | DkMemBlockFlags_Code);
    if (!dd->queue || !dd->buf || !dd->tex || !dd->view || !dd->smp || !dd->shd || !dd->pipe || !dd->img_desc_mem ||
        !dd->smp_desc_mem || !dd->code_mem || !dd->buf_free || !dd->tex_free || !dd->view_free || !dd->shd_free ||
        !dd->buf_gen || !dd->tex_gen || !dd->view_gen) {
        printf("[dk] the device's start failed: out of memory\n");
        return NULL;
    }
    dd->img_desc = dkMemBlockGetCpuAddr(dd->img_desc_mem);
    dd->smp_desc = dkMemBlockGetCpuAddr(dd->smp_desc_mem);
    dd->img_desc_gpu = dkMemBlockGetGpuAddr(dd->img_desc_mem);
    dd->smp_desc_gpu = dkMemBlockGetGpuAddr(dd->smp_desc_mem);
    dd->code_cpu = dkMemBlockGetCpuAddr(dd->code_mem);

    /* what an empty entry reads: a 1x1 texture of zeroes, R8 and RGBA8, and a point sampler */
    gpu_texture_desc td;
    memset(&td, 0, sizeof td);
    td.width = td.height = 1;
    td.layers = td.mips = 1;
    td.samples = 1;
    td.use = GPU_USE_SAMPLED;
    td.format = GPU_FORMAT_R8_UNORM;
    dd->dummy_r8 = dk_texture_create(&dd->base, &td);
    td.format = GPU_FORMAT_R8G8B8A8_UNORM;
    dd->dummy_rgba8 = dk_texture_create(&dd->base, &td);
    if (!dd->dummy_r8.id || !dd->dummy_rgba8.id) return NULL;
    DkImageView v;
    dkImageViewDefaults(&v, &dd->tex[GPU_HANDLE_INDEX(dd->dummy_r8.id)].image);
    dkImageDescriptorInitialize(&dd->empty_r8, &v, false, false);
    dkImageViewDefaults(&v, &dd->tex[GPU_HANDLE_INDEX(dd->dummy_rgba8.id)].image);
    dkImageDescriptorInitialize(&dd->empty_rgba8, &v, false, false);
    gpu_sampler_desc sd;
    memset(&sd, 0, sizeof sd);
    sd.address_u = sd.address_v = sd.address_w = GPU_ADDRESS_CLAMP;
    sd.max_lod = GPU_LOD_MAX;
    sd.compare = GPU_CMP_NEVER;
    sampler_desc(dd, &sd, &dd->empty_smp);

    /* the recorders */
    dd->ncmd = desc && desc->cmd_slots ? (desc->cmd_slots > MAX_SLOTS ? MAX_SLOTS : desc->cmd_slots) : 2;
    for (uint32_t i = 0; i < dd->ncmd; i++) {
        gpu_cmd* c = &dd->cmd[i];
        c->head.ops = &k_cmd_ops;
        c->head.dev = &dd->base;
        c->slot = i;
        DkCmdBufMaker cm;
        dkCmdBufMakerDefaults(&cm, dd->dev);
        cm.userData = c;
        cm.cbAddMem = add_mem;
        c->cb = dkCmdBufCreate(&cm);
        c->push = block(dd, GPU_MAX_SLOTS * PUSH_UBO, flags);
        if (!c->cb || !c->push) return NULL;
        c->push_gpu = dkMemBlockGetGpuAddr(c->push);
    }
    {   /* RSX_GPU_TIMES=1 or 2: the recorders' timestamps (gpu_ns) */
        const char* e = getenv("RSX_GPU_TIMES");
        if (e && atoi(e) > 0) {
            dd->ts_mem = block(dd, DK_MEMBLOCK_ALIGNMENT, flags);
            if (dd->ts_mem) {
                dd->ts_cpu = dkMemBlockGetCpuAddr(dd->ts_mem);
                dd->ts_gpu = dkMemBlockGetGpuAddr(dd->ts_mem);
            }
        }
    }
    {   /* the new targets' clears (init_target) */
        DkCmdBufMaker cm;
        dkCmdBufMakerDefaults(&cm, dd->dev);
        dd->init_cb = dkCmdBufCreate(&cm);
        dd->init_mem = block(dd, INIT_MEM, flags);
        if (!dd->init_cb || !dd->init_mem) return NULL;
    }
    printf("[dk] device: deko3D, %u recorders, %u image and %u sampler descriptors\n", dd->ncmd, IMAGE_DESCS,
           SAMPLER_DESCS);
    return &dd->base;
}

#endif /* PS3RECOMP_RSX_HAL && __SWITCH__ */

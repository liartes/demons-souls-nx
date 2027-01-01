/*
 * ps3recomp - the portable renderer's core, compiled for the deko3D backend
 *
 * The route RSX_BACKEND=deko3d (libs/video/rsx_out.c), the Switch's default
 * one: the same fragments as rsxc_null.c and rsxc_vk.c, after the deko3D
 * backend's static inline command header (gpu_dk_cmd.h), so the core records
 * through gpu_dk.c (libs/video/gpu, the port's) and presents on the default
 * window. The console's other route is rsxc_null.c's, RSX_BACKEND=null.
 *
 * Where it comes from: DemonSoulsNX's src/gpu/rsxc_dk.c (MIT, (c) hazevauks,
 * commit 0621ef8), the deko3D instance written on the pinned ps3recomp
 * 63a7197a. Ported to this tree (29c7ffdb): the include paths are this tree's
 * and rc_be_frames_in_flight is the hook the core gained since (one frame in
 * flight, as Vulkan's). The rest is kept as it was, with its reasoning; the
 * backend itself is gpu_dk.c, gpu_dk_sc.cpp and the built-in passes' DKSH.
 *
 * What differs from the null instance, all in the rc_be_* hooks below:
 *   - headless as far as the core knows: it opens no window of its own (a
 *     window of the core's would take the default one), and the backend's
 *     swap chain is on the default window, whatever window the core hands it;
 *   - the shaders are DKSH. The core's built-in passes come by name from the
 *     ones compiled at build time (blit_vsh_dksh.h, blit_fsh_dksh.h: uam over
 *     the backend's GLSL); the game's programs go through the spv target and
 *     SPIR-V -> GLSL 4.60 -> DKSH (gpu_dk_sc.cpp), with a cache on the SD
 *     card. A program that does not compile leaves its draws out;
 *   - no pipeline library: deko3D has no pipeline objects to keep.
 *
 * Built only on the console: gpu_dk.c and its headers are Horizon's, and so
 * is the NRO this goes in. Elsewhere the file compiles to nothing, as the
 * other instances do without PS3RECOMP_RSX_HAL.
 */
#if defined(PS3RECOMP_RSX_HAL) && defined(__SWITCH__)

#include "../../third_party/ps3recomp/runtime/platform/win32_compat.h"
#include "rsxc_posix.h"
#include "rsxc_head.inc"
#include "gpu_dk_cmd.h"
#include "gpu_shader.h"

#include "gpu_shader_spv.h"
#include "nx_thread_alloc.h"
#include "gpu_dk_sc.h"
#include "dk_store.h"
#include "dk_ps_memo.h"
#include "dk_shader_list.h"

#include <ctype.h>
#include <sys/stat.h>
#include <dirent.h>
#include <pthread.h>
#include "../../third_party/ps3recomp/libs/video/rsx_shader_precompile.h"
#include "../../third_party/ps3recomp/libs/video/rsxcore/rsxc_shader.h"

/* The built-in passes' DKSH, as uam made them at build time (the port's
 * build generates these beside its objects). */
#include "blit_fsh_dksh.h"
#include "blit_vsh_dksh.h"
#include "depthfar_fsh_dksh.h"

/* The shader cache's folder, which the host owns: on the console the port
 * answers it with its SD card folder (the legacy renderer's, which is not
 * built there, declares it on Windows). */
const char* rsx_d3d12_shader_cache_path(void);

/* The device, and the spv target's post-passes for it: NoContraction and the invariant
 * position, no float controls (GLSL has none to carry them), and the vertex fetch kept inside
 * t20, as deko3D reads past a storage buffer's end as it finds it. */
void rsx_dk_spv_options(void)
{
    gpu_sc_spv_set_options((GPU_SC_SPV_DEFAULT & ~(GPU_SC_SPV_FLOAT_PRESERVE | GPU_SC_SPV_DENORM_PRESERVE)) |
                           GPU_SC_SPV_FETCH_CLAMP);
}
/* (also set by the start's screen before the boot, nx_screen.c: the DKSH key reads them, and gpu_spv_edits' E3 with
 * them; until 2026-12-10 the screen ran with the defaults and gave every program another key than the game's) */
static gpu_device* rc_be_create(const gpu_device_desc* dd)
{
    gpu_device* const d = gpu_dk_create(dd);
    if (d) rsx_dk_spv_options();
    return d;
}

/* The core opens no window: the swap chain is on the default one (gpu_dk.c). */
static const int rc_be_headless = 1;

/* A frame buffer that cannot be made does not fail the start (as on the null route): there is no
 * renderer to fall back on, and what does start says more in the log than nothing. */
static const int rc_be_start_strict = 0;

/* One frame in flight by default (RSX_FRAMES_IN_FLIGHT, rsxc_sync.inc), as on
 * Vulkan: the swap chain has three images and the backend's fences let the GPU
 * run one batch while the next is recorded. The knob turns it off (0 drains
 * the GPU at the start of every batch) if the parity halves ever disagree. */
static int rc_be_frames_in_flight(void) { return 1; }

static int rc_be_breadcrumbs(void) { return 0; }
static const char rc_be_lost_hint[] = "";

static const char* rc_be_lost_text(u32 reason)
{
    return reason == GPU_DK_LOST_QUEUE ? "the GPU queue went into its error state (a fault in the GPU's work)"
                                       : "an unknown reason";
}
static void rc_be_lose_device(gpu_device* d, int frames)
{
    fprintf(stderr, "[dk] RSX_LOSE_DEVICE_AT_FRAME: noting the device lost at frame %d%c", frames, 10);
    gpu_dk_lose(d);
}
static const u32 rc_be_surface_lost = 0;

/* The menu's renderer has nothing to draw with here. */
static void* rc_be_device(gpu_device* d) { (void)d; return NULL; }
static void* rc_be_queue(gpu_device* d)  { (void)d; return NULL; }
static void* rc_be_image(gpu_device* d, gpu_texture t) { (void)d; (void)t; return NULL; }

static const int rc_be_cache_files = 0;
static const char rc_be_lib_dir[] = "deko3d";   /* (never used: no pipeline library) */
static const char* rc_be_lib_file(gpu_device* d) { (void)d; return "pipelines.lib"; }
static int rc_be_cache_put(gpu_sc_stage stage, const char* hlsl);   /* (below, with the first start's pass) */

/* The shaders: the built-in passes' DKSH by name. */
static const uint32_t rc_be_shader_code = GPU_CODE_DKSH;
static const struct {
    const char* name;
    const uint8_t* code;
    const size_t* size;
} k_rc_dk_builtin[] = {
    {"blit_vs", blit_vsh_dksh, &blit_vsh_dksh_size},
    {"blit_ps", blit_fsh_dksh, &blit_fsh_dksh_size},
    {"depthfar_ps", depthfar_fsh_dksh, &depthfar_fsh_dksh_size},
};
/* The DKSH cache on the SD card: <shader cache>/dk/<key>.dksh, the key FNV-1a 64 over what the
 * code depends on: this file's version of the chain, the spv target's tag (its compilers, their
 * versions, its edits and the layout), the stage, the entry point and the text. */
static u64 dk_fnv(u64 h, const void* p, size_t n)
{
    for (size_t i = 0; i < n; i++) { h ^= ((const u8*)p)[i]; h *= 1099511628211ull; }
    return h;
}
static int dk_cache_file(gpu_sc_stage stage, const char* src, size_t n, const char* entry, const gpu_layout_desc* layout,
                         char* path, size_t cap)
{
    const char* dir = rsx_d3d12_shader_cache_path();
    if (!dir || !dir[0]) return 0;
    static int made;
    char sub[512];
    snprintf(sub, sizeof sub, "%s/dk", dir);
    if (!made) {
        mkdir(dir, 0777);
        mkdir(sub, 0777);
        made = 1;
    }
    char tag[512];
    gpu_spv_tag(layout, tag, sizeof tag);
    u64 h = 14695981039346656037ull;
    static const char version[] = "dksh 4: spirv-cross glsl 460 flip-y, uam 1.1.0 level 3 with Dark Souls II's patches (1439: no DomCSE; chained factors add up; no inverted SET_AND), mesa once past 20 KB;";
    h = dk_fnv(h, version, sizeof version - 1);
    {   /* the spv target's post-pass options (RSX_SPV_NOCONTRACT...): not in its tag, they change the program */
        const unsigned so = gpu_sc_spv_options();
        h = dk_fnv(h, &so, sizeof so);
    }
    if (gpu_dk_sc_nminmax()) {   /* gpu_dk_sc.h: FMin / FMax for NMin / NMax */
        static const char plain[] = "plain min and max;";
        h = dk_fnv(h, plain, sizeof plain - 1);
    }
    {   /* DESNX_DK_NOREUSE=1: uam sets no operand reuse flags (nv50_ir_emit_gm107.cpp, setReuseFlag) */
        const char* e = getenv("DESNX_DK_NOREUSE");
        if (e && *e == '1') { static const char nr[] = "no reuse;"; h = dk_fnv(h, nr, sizeof nr - 1); }
        const char* bj = getenv("DESNX_DK_BANJO");   /* uam's passes (nv50_ir_peephole.cpp, default 1439) */
        if (bj && *bj) { h = dk_fnv(h, "banjo ", 6); h = dk_fnv(h, bj, strlen(bj)); }
    }
    h = dk_fnv(h, tag, strlen(tag));
    const u32 st = (u32)stage;
    h = dk_fnv(h, &st, sizeof st);
    if (entry) h = dk_fnv(h, entry, strlen(entry));
    h = dk_fnv(h, src, n);
    snprintf(path, cap, "%s/%016llx.dksh", sub, (unsigned long long)h);
    return 1;
}

static int dk_file_read(const char* path, gpu_sc_blob* out)
{
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void* p = n > 0 ? malloc((size_t)n) : NULL;
    const int ok = p && fread(p, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    if (!ok) { free(p); return 0; }
    out->data = p;
    out->size = (size_t)n;
    out->impl = p;   /* (gpu_sc_blob_release frees it) */
    return 1;
}

/* The cache's one file (dk_store.h), under the names the separate files had. Until 2026-12-23 each DKSH and each kept text
 * was a file of its own: those are read once more, at the first start with the one file, and stay where they are. */
static u64 dk_ps_settings(void);   /* (below, with rc_be_ps_known) */
static void dk_ps_note(u64 id, const char* text, size_t n, int keep);
static volatile LONG s_dk_played;   /* 1: the start's screen is done, a read of the card is the game's */
static const char* dk_name(const char* path)
{
    const char* s = strrchr(path, '/');
    return s ? s + 1 : path;
}
static void dk_store_open(void)
{
    const char* dir = rsx_d3d12_shader_cache_path();
    if (!dir || !dir[0]) return;
    char d[600];
    snprintf(d, sizeof d, "%s/dk", dir);
    mkdir(dir, 0777);
    mkdir(d, 0777);
    dks_open(d);
    dkm_open(dk_ps_settings());
}
static void dk_store(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, dk_store_open);
}
static int dk_cache_read(const char* path, gpu_sc_blob* out)
{
    void* p;
    size_t n;
    dk_store();
    if (dks_read(dk_name(path), &p, &n)) {
        out->data = p;
        out->size = n;
        out->impl = p;
        return 1;
    }
    if (s_dk_played || dks_has("files.read")) return 0;   /* (the separate files are all in it already) */
    if (!dk_file_read(path, out)) return 0;
    dks_add(dk_name(path), out->data, out->size);
    return 1;
}
static int dk_cache_has(const char* path)
{
    gpu_sc_blob b;
    dk_store();
    if (dks_has(dk_name(path))) return 1;
    if (!dk_cache_read(path, &b)) return 0;
    free(b.impl);
    return 1;
}
static void dk_cache_write(const char* path, const void* p, size_t n) { dk_store(); dks_add(dk_name(path), p, n); }

/* What the compiles cost, every 50 (the log's). */
static volatile LONG s_dk_hits, s_dk_made, s_dk_failed;
static double s_dk_ms;
static void dk_count(int made, double ms)
{
    const LONG m = made ? InterlockedIncrement(&s_dk_made) : s_dk_made;
    if (made) s_dk_ms += ms;
    const LONG all = s_dk_made + s_dk_hits + s_dk_failed;
    if (all % 50 == 1)
        printf("[dk] shaders: %ld compiled (%.0f ms each on average), %ld from the SD card's cache, %ld failed\n",
               (long)m, m ? s_dk_ms / (double)m : 0.0, (long)s_dk_hits, (long)s_dk_failed);
}

static const char* dk_find(const char* text, size_t n, const char* what);
static char* dk_fetch_loops(const char* src, size_t n);
static char* dk_guest_edit(gpu_sc_stage stage, const char* src, size_t n);
static int dk_lean(void);
static int dk_compile(gpu_sc_stage stage, const char* src, size_t n, const char* name, const char* entry,
                      unsigned flags, const gpu_layout_desc* layout, gpu_sc_blob* out, char* msg, size_t cap);

/* DESNX_DK_HLSL_DUMP=1 (settings.txt): each program's HLSL as the core hands it over, once, in
 * <shader cache>/hlsl/<ps|vs>_<bytes>_<key>.hlsl, cached or not; <bytes> is the length FP_LIST
 * logs for a fragment program, which tells the files apart by program. For reading what a pass
 * does on the PC. Made from the game's own programs: it stays on the SD card and the PC, never
 * in the repository. */
static void dk_hlsl_dump(gpu_sc_stage stage, const char* src, size_t n)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_HLSL_DUMP");
        on = e && *e && *e != '0';
    }
    const char* dir = on ? rsx_d3d12_shader_cache_path() : NULL;
    if (!dir || !dir[0]) return;
    char path[600];
    snprintf(path, sizeof path, "%s/hlsl", dir);
    static int made;
    if (!made) {
        mkdir(dir, 0777);
        mkdir(path, 0777);
        made = 1;
    }
    const u64 h = dk_fnv(14695981039346656037ull, src, n);
    snprintf(path, sizeof path, "%s/hlsl/%s_%zu_%016llx.hlsl", dir, stage == GPU_SC_PS ? "ps" : "vs", n,
             (unsigned long long)h);
    struct stat st;
    if (stat(path, &st) == 0) return;
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(src, 1, n, f);
    fclose(f);
}

/* Shaders prepared ahead (as ds2-nx's PrecompilerVariantes, 2026-12-09). Each guest program's text the core hands over
 * is kept once on the SD card, <shader cache>/dk/src/<K>.vs|.ps (K: the core's key of the text, gpu_sc_key); at the start
 * DESNX_DK_PREPARE threads (default 2; 0: none) compile every kept text whose DKSH the cache lacks, at the lowest
 * priority, while the game boots and sits in its menus: after a change of the chain (its version, the spv options),
 * which gives every program a new DKSH key, the game no longer compiles them as it meets them. A program the game
 * meets first is compiled by the game as before, and kept. "[dk] prepared:" in the log. The texts are made from the
 * game's own programs: they stay on the SD card, never in the repository or a release. DESNX_DK_KEEP_TEXTS=0: none
 * kept. */
static int dkp_dir(char* out, size_t cap)
{
    const char* dir = rsx_d3d12_shader_cache_path();
    if (!dir || !dir[0]) return 0;
    snprintf(out, cap, "%s/dk/src", dir);
    return 1;
}
static int dkp_keeps(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_KEEP_TEXTS");
        on = !(e && *e == '0');
    }
    return on;
}
/* A vertex program that reads any vertex format: the core makes one of each, the heaviest of all, and no draw uses it
 * unless VS_FETCH_SPEC is set to 0 (one made for the draw's formats does). Not kept, nor prepared. */
static int dk_any_format(const char* src, size_t n)
{   /* (its call: the function itself is in the others too) */
    return getenv("VS_FETCH_SPEC") == NULL && dk_find(src, n, "= vf_fetch(_k, input.vid)") != NULL;
}
static void dkp_keep(gpu_sc_stage stage, const char* src, size_t n)
{
    if (!dkp_keeps() || (stage != GPU_SC_VS && stage != GPU_SC_PS) || (stage == GPU_SC_VS && dk_any_format(src, n))) return;
    char name[24];
    snprintf(name, sizeof name, "%016llx.%s", (unsigned long long)gpu_sc_key(src, n, stage == GPU_SC_PS ? "ps_5_0" : "vs_5_0"),
             stage == GPU_SC_PS ? "ps" : "vs");
    dk_cache_write(name, src, n);
}

typedef struct { u64 key; u8 ps; } DkpItem;
static DkpItem* s_dkp_items;
static u32 s_dkp_n;
static volatile LONG s_dkp_next, s_dkp_built, s_dkp_had, s_dkp_failed, s_dkp_live;
static double s_dkp_t0;
static double dkp_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
/* A guest program's text into the DKSH cache, as rc_be_sc_compile would compile it: 1 there already, 2 compiled,
 * 0 failed. */
static int dkp_build(gpu_sc_stage stage, const char* text, size_t len)
{
    /* the text as rc_be_sc_compile hands it to dk_compile: so the same DKSH key */
    char* edited = dk_guest_edit(stage, text, len);
    const char* src = edited ? edited : text;
    const size_t n = edited ? strlen(edited) : len;
    char dksh[600];
    int rc = 1;
    const int cached = dk_cache_file(stage, src, n, NULL, gpu_spv_guest_layout(), dksh, sizeof dksh);
    if (!cached || !dk_cache_has(dksh)) {
        gpu_sc_blob out;
        char msg[512];
        rc = dk_compile(stage, src, n, "prepared", NULL, 0, NULL, &out, msg, sizeof msg) ? 2 : 0;
        if (rc) gpu_sc_blob_release(&out);
    }
    free(edited);
    return rc;
}
static void dkp_one(const DkpItem* it, const char* dir)
{
    char path[640];
    snprintf(path, sizeof path, "%s/%016llx.%s", dir, (unsigned long long)it->key, it->ps ? "ps" : "vs");
    gpu_sc_blob t;
    if (!dk_cache_read(path, &t)) { InterlockedIncrement(&s_dkp_failed); return; }
    const int old = !it->ps && dk_any_format((const char*)t.data, t.size);
    const int rc = old ? 1 : dkp_build(it->ps ? GPU_SC_PS : GPU_SC_VS, (const char*)t.data, t.size);
    InterlockedIncrement(rc == 1 ? &s_dkp_had : rc == 2 ? &s_dkp_built : &s_dkp_failed);
    gpu_sc_blob_release(&t);
}
static void* dkp_worker(void* arg)
{
    (void)arg;
    { extern void nx_place(const char* name); nx_place("dkprep"); }
    char dir[600];
    nx_thread_alloc_on();   /* (its caches kept from one text to the next) */
    if (dkp_dir(dir, sizeof dir))
        for (LONG i; (i = InterlockedIncrement(&s_dkp_next) - 1) < (LONG)s_dkp_n;) dkp_one(&s_dkp_items[i], dir);
    nx_thread_alloc_off();
    if (InterlockedDecrement(&s_dkp_live) == 0)
        printf("[dk] prepared: %u kept texts, %ld compiled, %ld there already, %ld failed, in %.1f s\n", s_dkp_n,
               (long)s_dkp_built, (long)s_dkp_had, (long)s_dkp_failed, dkp_now() - s_dkp_t0);
    return NULL;
}
static void dkp_item(const char* nm)
{
    static u32 cap;
    if (strlen(nm) != 19 || nm[16] != '.' || (strcmp(nm + 17, "vs") && strcmp(nm + 17, "ps"))) return;
    if (s_dkp_n == cap) {
        DkpItem* g = (DkpItem*)realloc(s_dkp_items, (cap ? cap * 2 : 1024) * sizeof *g);
        if (!g) return;
        s_dkp_items = g;
        cap = cap ? cap * 2 : 1024;
    }
    s_dkp_items[s_dkp_n].key = strtoull(nm, NULL, 16);
    s_dkp_items[s_dkp_n].ps = nm[17] == 'p';
    s_dkp_n++;
}
static void dkp_list(void)
{
    const char* nm;
    char dir[600];
    dk_store();
    for (unsigned i = 0; dks_at(i, &nm); i++) dkp_item(nm);
    if (dks_has("files.read")) return;
    DIR* d = dkp_dir(dir, sizeof dir) ? opendir(dir) : NULL;   /* (the separate files of before dk_store.h) */
    for (struct dirent* e; d && (e = readdir(d));)
        if (!dks_has(e->d_name)) dkp_item(e->d_name);
    if (d) closedir(d);
}
/* The workers past the caller's own: 0 when none could start. */
static void dkp_spawn(int threads, pthread_t* keep)
{
    s_dkp_live = threads;
    for (int i = 1; i < threads; i++) {
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 4u << 20);
        if (pthread_create(&t, &a, dkp_worker, NULL) == 0) {
            if (keep) keep[i - 1] = t;
            else pthread_detach(t);
        } else {
            InterlockedDecrement(&s_dkp_live);
            if (keep) keep[i - 1] = (pthread_t)0;
        }
        pthread_attr_destroy(&a);
    }
}
static void* dkp_lister(void* arg)
{
    const int threads = (int)(intptr_t)arg;
    { extern void nx_place(const char* name); nx_place("dkprep"); }
    s_dkp_t0 = dkp_now();
    dkp_list();
    printf("[dk] prepare: %u kept texts, %d threads (%.1f s to list them)\n", s_dkp_n, threads, dkp_now() - s_dkp_t0);
    dkp_spawn(threads, NULL);
    return dkp_worker(NULL);
}
static int dka_on(void);
static volatile LONG s_dkp_once;
static void dkp_start(void)
{
    if (InterlockedCompareExchange(&s_dkp_once, 1, 0) != 0) return;
    const char* e = getenv("DESNX_DK_PREPARE");
    int threads = e && *e ? atoi(e) : 2;
    if (threads <= 0) return;
    if (threads > 4) threads = 4;
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 4u << 20);
    if (pthread_create(&t, &a, dkp_lister, (void*)(intptr_t)threads) == 0) pthread_detach(t);
    pthread_attr_destroy(&a);
}

/* The list the NRO carries (assets/shader_list.txt, dk_shader_list.h): its texts made from the game's files and kept, at the
 * first start and once for each build after (a change of the decompilers gives other texts); a few seconds. */
static void dkp_take(int fragment, unsigned long long id, const char* text, size_t n)
{
    dkp_keep(fragment ? GPU_SC_PS : GPU_SC_VS, text, n);
    if (fragment && !rsxc_fp_baked()) dk_ps_note(id, text, n, 0);
}
static int (*s_dkp_poll)(int making, unsigned done, unsigned total, unsigned built);
static int dkp_list_poll(unsigned done, unsigned total) { return s_dkp_poll ? s_dkp_poll(1, done, total, 1) : 0; }
static void dkp_known(const char* usrdir, const char* eboot)
{
    const char* e = getenv("DESNX_SHADER_LIST");   /* =0 (settings.txt): only what this console's game has met */
    if (!usrdir || !eboot || !dkp_keeps() || (e && *e == '0')) return;
    char mark[24];
    snprintf(mark, sizeof mark, "list.%016llx", (unsigned long long)dk_fnv(dk_shader_list_hash(), __DATE__ __TIME__, sizeof __DATE__ __TIME__));
    if (dks_has(mark) && dkm_ready()) return;
    const double t0 = dkp_now();
    const int n = dk_shader_list_run(usrdir, eboot, dkp_list_poll, dkp_take);
    printf("[dk] shader list: %d texts in %.1f s\n", n, dkp_now() - t0);
    if (n > 0 && !(s_dkp_poll && s_dkp_poll(1, 1, 1, 1))) {   /* (not when B stopped it) */
        dks_add(mark, "1", 1);
        dkm_save();
        printf("[dk] pixel programs known without their text: %u\n", dkm_count());
    }
}

/* The start's screen (nx_screen.c), as ds2-nx's PrecompilerVariantes: the known list, then every kept text compiled
 * before the game starts, on `threads` workers; `poll` runs on the caller's thread every 100 ms with the counts so far
 * (making: of the texts, before the compiles), and stops the rest when it returns nonzero (what is left is then compiled
 * as the game meets it). The list is then not run again in the background. Returns the texts listed. */
int rsx_dk_prepare_list(int threads, const char* usrdir, const char* eboot,
                        int (*poll)(int making, unsigned done, unsigned total, unsigned built))
{
    if (InterlockedCompareExchange(&s_dkp_once, 1, 0) != 0) return 0;
    if (threads < 1) threads = 1;
    if (threads > 4) threads = 4;
    s_dkp_t0 = dkp_now();
    s_dkp_poll = poll;
    dk_store();
    const double opened = dkp_now() - s_dkp_t0;
    dks_batch(1);
    dkp_known(usrdir, eboot);
    dkp_list();
    printf("[dk] prepare (the start's screen): %u kept texts, %d threads (%.1f s to read the cache, %.1f s to list them)\n",
           s_dkp_n, threads, opened, dkp_now() - s_dkp_t0);
    if (s_dkp_n) {
        pthread_t t[4];
        dkp_spawn(threads + 1, t);   /* `threads` workers; the caller counts as the last one */
        for (;;) {
            const unsigned done = (unsigned)(s_dkp_built + s_dkp_had + s_dkp_failed);
            if (done >= s_dkp_n || s_dkp_live <= 1) break;
            if (poll && poll(0, done, s_dkp_n, (unsigned)s_dkp_built))
                InterlockedExchange(&s_dkp_next, (LONG)s_dkp_n);   /* the workers take no more */
            struct timespec ts = {0, 50 * 1000 * 1000};
            nanosleep(&ts, NULL);
        }
        for (int i = 0; i < threads; i++)
            if (t[i]) pthread_join(t[i], NULL);
        const int whole = s_dkp_next >= (LONG)s_dkp_n && s_dkp_built + s_dkp_had + s_dkp_failed >= (LONG)s_dkp_n;
        InterlockedExchange(&s_dkp_next, (LONG)s_dkp_n);
        (void)dkp_worker(NULL);   /* (takes no text: the last one out prints the line) */
        if (whole) dks_add("files.read", "1", 1);   /* the separate files are not looked at any more */
        if (poll) (void)poll(0, (unsigned)(s_dkp_built + s_dkp_had + s_dkp_failed), s_dkp_n, (unsigned)s_dkp_built);
    }
    dks_batch(0);
    printf("[dk] in memory: %u of the cache's records, %.1f MB\n", dks_count(), dks_megabytes());
    if (s_dkp_built) nx_thread_alloc_report();
    InterlockedExchange(&s_dk_played, 1);
    if (dka_on()) dks_defer(1);   /* (the file: the background thread's from here) */
    return (int)s_dkp_n;
}

/* The first start's pass over the game's shader archives (des_prework.cpp, rsx_shader_precompile), into this cache:
 * each text kept (dkp_keep, so the list grows from the archives too) and compiled when its DKSH is not there.
 * DESNX_DK_FIRST=count: nothing compiled, each text only looked up in the kept list and the DKSH cache, for checking
 * that the pass makes the texts the game draws with ("[dk] first pass (count):" in the log). */
static volatile LONG s_dkf_texts, s_dkf_kept, s_dkf_dksh;
static int dk_first_count(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_FIRST");
        on = e && !strcmp(e, "count");
    }
    return on;
}
static int rc_be_cache_put(gpu_sc_stage stage, const char* hlsl)
{
    if (!hlsl || (stage != GPU_SC_VS && stage != GPU_SC_PS)) return 0;
    const size_t n = strlen(hlsl);
    if (dk_first_count()) {
        const u64 k = gpu_sc_key(hlsl, n, stage == GPU_SC_PS ? "ps_5_0" : "vs_5_0");
        char name[24], dksh[600];
        InterlockedIncrement(&s_dkf_texts);
        snprintf(name, sizeof name, "%016llx.%s", (unsigned long long)k, stage == GPU_SC_PS ? "ps" : "vs");
        dk_store();
        if (dks_has(name)) InterlockedIncrement(&s_dkf_kept);
        char* edited = dk_guest_edit(stage, hlsl, n);
        if (dk_cache_file(stage, edited ? edited : hlsl, edited ? strlen(edited) : n, NULL, gpu_spv_guest_layout(), dksh,
                          sizeof dksh) && dks_has(dk_name(dksh)))
            InterlockedIncrement(&s_dkf_dksh);
        free(edited);
        return 1;
    }
    static __thread int placed;   /* the pass's compile threads: on any core, as the list's */
    if (!placed) { extern void nx_place(const char* name); nx_place("dkprep"); placed = 1; }
    dkp_keep(stage, hlsl, n);
    return dkp_build(stage, hlsl, n);
}
void rsx_dk_first_report(void)
{
    if (dk_first_count())
        printf("[dk] first pass (count): %ld texts, %ld of them in the kept list, %ld with their DKSH in the cache\n",
               (long)s_dkf_texts, (long)s_dkf_kept, (long)s_dkf_dksh);
}
static int dk_pc_put(int fragment, const char* hlsl) { return rc_be_cache_put(fragment ? GPU_SC_PS : GPU_SC_VS, hlsl); }
static const char* dk_pc_tag(char* buf, size_t cap)
{
    /* what the DKSH keys depend on besides the text: the chain's version and the spv target's tag */
    char t[480];
    gpu_spv_tag(gpu_spv_guest_layout(), t, sizeof t);
    snprintf(buf, cap, "dk 1;%s;nocontract %s%s", t, getenv("RSX_SPV_NOCONTRACT") ? getenv("RSX_SPV_NOCONTRACT") : "",
             dk_first_count() ? ";count" : "");   /* (a count's stamp is not a full pass's) */
    return buf;
}
static const rsx_shader_precompile_sink s_dk_sink = {
    "dk", "glslang, SPIRV-Cross and uam", dk_pc_tag,
    rsxc_shader_hlsl, rsxc_shader_hdr, rsxc_shader_key, dk_pc_put,
    gpu_sc_cache_dir, rsxc_shader_fp_variants, rsxc_program_hash64,
    NULL, NULL, NULL, "gpu/dk/index.built"
};
/* rsx_shader_precompile.c: the deko3d target in the spv target's place (the spv files are Vulkan's, which the Switch
 * does not draw with). */
const rsx_shader_precompile_sink* rsx_precompile_sink_override(int target)
{
    return target == RSX_PRECOMPILE_SPV ? &s_dk_sink : NULL;
}

/* Compiling in the background, as ds2-nx's (the user's wish, 2026-12-23). A guest program the game meets in play and the
 * cache lacks was compiled by the drawing thread, 1 to 3 s of a still image. Its place is taken by a shader that waits
 * (gpu_dk_sc.h, gpu_dk_wait), its draws are left out, and one thread of the lowest priority compiles it; the file is
 * written by that thread too. What the core makes for itself (its passes, with an entry point or a layout of their own)
 * is still compiled at once. DESNX_DK_ASYNC=0 (settings.txt): everything at once, as before. */
typedef struct DkaJob { struct DkaJob* next; gpu_sc_stage stage; gpu_device* d; uint32_t shader; size_t n; char text[]; } DkaJob;
static DkaJob *s_dka_first, *s_dka_last;
static volatile LONG s_dka_waiting;
static pthread_mutex_t s_dka_lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_dka_cv = PTHREAD_COND_INITIALIZER;
static int dka_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_ASYNC");
        on = !(e && *e == '0');
    }
    return on && s_dk_played;
}
unsigned rsx_dk_waiting(void) { return (unsigned)s_dka_waiting; }
static void* dka_worker(void* arg)
{
    (void)arg;
    { extern void nx_place(const char* name); nx_place("dkprep"); }
    for (;;) {
        pthread_mutex_lock(&s_dka_lk);
        while (!s_dka_first && !dks_unwritten()) pthread_cond_wait(&s_dka_cv, &s_dka_lk);
        DkaJob* const j = s_dka_first;
        if (j && !(s_dka_first = j->next)) s_dka_last = NULL;
        pthread_mutex_unlock(&s_dka_lk);
        if (j) {
            gpu_sc_blob out;
            char msg[512];
            const double t0 = dkp_now();
            const int ok = dk_compile(j->stage, j->text, j->n, "met in play", NULL, 0, NULL, &out, msg, sizeof msg);
            gpu_dk_shader_fill(j->d, j->shader, ok ? out.data : NULL, ok ? out.size : 0);
            if (ok) gpu_sc_blob_release(&out);
            const LONG left = InterlockedDecrement(&s_dka_waiting);
            static unsigned said;
            if (said++ < 200) printf("[dk] in the background: a %s program %s in %.2f s, %ld more\n",
                                     j->stage == GPU_SC_PS ? "pixel" : "vertex", ok ? "ready" : "FAILED", dkp_now() - t0, (long)left);
            free(j);
        }
        dks_flush();
    }
    return NULL;
}
static void dka_wake(void)   /* a job, or a record to write */
{
    static volatile LONG started;
    if (InterlockedCompareExchange(&started, 1, 0) == 0) {
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 4u << 20);
        if (pthread_create(&t, &a, dka_worker, NULL) == 0) pthread_detach(t);
        else printf("[dk] in the background: no thread for the compiles\n");
        pthread_attr_destroy(&a);
    }
    pthread_mutex_lock(&s_dka_lk);
    pthread_cond_signal(&s_dka_cv);
    pthread_mutex_unlock(&s_dka_lk);
}
/* The program of this text (dk_guest_edit's) from the cache, or a waiting one; full: gpu_dk_wait's full_key. */
static int dka_program(gpu_sc_stage stage, const char* text, size_t n, u64 full, gpu_sc_blob* out)
{
    char path[600];
    if (!dk_cache_file(stage, text, n, NULL, gpu_spv_guest_layout(), path, sizeof path)) return 0;
    if (dk_cache_read(path, out)) {
        InterlockedIncrement(&s_dk_hits);
        return 1;
    }
    DkaJob* const j = (DkaJob*)malloc(sizeof *j + n + 1);
    gpu_dk_wait* const w = (gpu_dk_wait*)malloc(sizeof *w);
    if (!j || !w) { free(j); free(w); return 0; }
    j->next = NULL;
    j->stage = stage;
    j->n = n;
    memcpy(j->text, text, n);
    j->text[n] = 0;
    w->magic = GPU_DK_WAIT_MAGIC;
    w->full_key = full;
    w->job = j;
    out->data = out->impl = w;
    out->size = sizeof *w;
    return 1;
}
void rsx_dk_wait_start(void* job, gpu_device* d, uint32_t shader)
{
    DkaJob* const j = (DkaJob*)job;
    j->d = d;
    j->shader = shader;
    InterlockedIncrement(&s_dka_waiting);
    pthread_mutex_lock(&s_dka_lk);
    if (s_dka_last) s_dka_last->next = j;
    else s_dka_first = j;
    s_dka_last = j;
    pthread_mutex_unlock(&s_dka_lk);
    dka_wake();
}

static int rc_be_sc_compile(gpu_sc_stage stage, const char* src, size_t n, const char* name, const char* entry,
                            unsigned flags, const gpu_layout_desc* layout, gpu_sc_blob* out, char* msg, size_t cap)
{
    for (size_t i = 0; name && i < sizeof k_rc_dk_builtin / sizeof k_rc_dk_builtin[0]; i++)
        if (!strcmp(name, k_rc_dk_builtin[i].name)) {
            out->data = k_rc_dk_builtin[i].code;
            out->size = *k_rc_dk_builtin[i].size;
            out->impl = NULL;   /* (embedded: nothing to free) */
            if (msg && cap) msg[0] = 0;
            return 1;
        }
    if (!src) return 0;
    dkp_start();
    const int guest = !entry && !flags && !layout;   /* (a guest program's, compiled as rc_be_sc_load would) */
    if (guest) dkp_keep(stage, src, n);
    if (dks_unwritten() && dka_on()) dka_wake();
    dk_hlsl_dump(stage, src, n);
    /* everything else, the core's other built-in passes too, through the chain */
    char* edited = guest ? dk_guest_edit(stage, src, n) : dk_fetch_loops(src, n);
    const u64 full = edited && stage == GPU_SC_PS ? gpu_sc_key(src, n, "ps_5_0") : 0;
    if (edited) {
        src = edited;
        n = strlen(edited);
    }
    const int later = guest && dka_on() && dka_program(stage, src, n, full, out);
    const int rc = later || dk_compile(stage, src, n, name, entry, flags, layout, out, msg, cap);
    free(edited);
    if (rc && full && out->impl == out->data && !(later && out->size == sizeof(gpu_dk_wait))) {   /* a lean pixel program: the DKSH, then whose it is (gpu_dk_sc.h) */
        gpu_dk_lean_tail tail = {GPU_DK_LEAN_MAGIC, full};
        u8* const p = (u8*)realloc(out->impl, out->size + sizeof tail);
        if (p) {
            memcpy(p + out->size, &tail, sizeof tail);
            out->data = out->impl = p;
            out->size += sizeof tail;
        }
    }
    return rc;
}

/* The pixel programs known without their text (dk_ps_memo.h; the core's side is rsxc_ps_memo.inc). */
#define RC_BE_PS_MEMO 1
static u64 dk_ps_key(const char* src, size_t n)   /* the DKSH's name, from the text dk_compile gets; 0: none */
{
    char path[600];
    return dk_cache_file(GPU_SC_PS, src, n, NULL, gpu_spv_guest_layout(), path, sizeof path) ? strtoull(dk_name(path), NULL, 16) : 0;
}
static u64 dk_ps_settings(void)   /* what gives a text another DKSH, or a program another text, without another build */
{
    const char* const scale = getenv("RSX_SCALE");
    u64 h = dk_ps_key("settings", 8);
    const int lean = dk_lean();
    h = dk_fnv(h, &lean, sizeof lean);
    return scale ? dk_fnv(h, scale, strlen(scale)) : h;
}
static void dk_ps_note(u64 id, const char* text, size_t n, int keep)
{
    char* const edited = dk_guest_edit(GPU_SC_PS, text, n);
    dkm_add(id, dk_ps_key(edited ? edited : text, edited ? strlen(edited) : n), edited ? gpu_sc_key(text, n, "ps_5_0") : 0, keep);
    free(edited);
}
static int dk_ps_edited(void)   /* a setting that rewrites the texts, or shows them */
{
    static const char* const k[] = {"FP_CONSTBUF", "FP_DUMP", "FP_FORCE", "FP_IDCOLOR", "FP_KILL", "FP_LIST", "FP_ONE", "FP_PICK",
                                    "FP_SHOW", "FP_SUB", "FP_TEX", "DESNX_DK_HLSL_DUMP"};
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) if (getenv(k[i])) return 1;
    return 0;
}
static int rc_be_ps_known(u64 id, gpu_sc_blob* out)
{
    u64 dksh, full;
    void* p;
    size_t n;
    char name[24];
    dk_store();
    if (!dkm_find(id, &dksh, &full) || dk_ps_edited()) return 0;
    snprintf(name, sizeof name, "%016llx.dksh", (unsigned long long)dksh);
    if (!dks_read(name, &p, &n)) return 0;
    if (full) {   /* as rc_be_sc_compile ends */
        const gpu_dk_lean_tail tail = {GPU_DK_LEAN_MAGIC, full};
        u8* const q = (u8*)realloc(p, n + sizeof tail);
        if (!q) { free(p); return 0; }
        memcpy(q + n, &tail, sizeof tail);
        p = q;
        n += sizeof tail;
    }
    out->data = out->impl = p;
    out->size = n;
    InterlockedIncrement(&s_dk_hits);
    static unsigned said;
    if (++said % 100 == 1) printf("[dk] %u pixel programs taken without their text\n", said);
    return 1;
}
static void rc_be_ps_learn(u64 id, const char* hlsl)
{
    static unsigned said;
    if (dk_ps_edited()) return;
    if (said++ < 40) printf("[dk] a pixel program not in the table: its text was made (%016llx)\n", (unsigned long long)id);
    dk_ps_note(id, hlsl, strlen(hlsl), 1);
}

/* The whole pixel program of a lean one (dk_lean_ps), for a pipeline that needs it (gpu_dk.c, dk_pipeline_create): from
 * its kept text, through the cache. 1, or 0 with no program. */
int rsx_dk_full_ps(u64 key, void** code, size_t* size)
{
    char dir[600], path[640], msg[256];
    if (!dkp_dir(dir, sizeof dir)) return 0;
    snprintf(path, sizeof path, "%s/%016llx.ps", dir, (unsigned long long)key);
    gpu_sc_blob t, out;
    if (!dk_cache_read(path, &t)) return 0;
    const int ok = (dka_on() && dka_program(GPU_SC_PS, (const char*)t.data, t.size, 0, &out)) ||
                   dk_compile(GPU_SC_PS, (const char*)t.data, t.size, "full", NULL, 0, NULL, &out, msg, sizeof msg);
    gpu_sc_blob_release(&t);
    if (!ok) return 0;
    *code = out.impl;
    *size = out.size;
    return 1;
}

/* The vertex fetch of a guest vertex program that reads its own vertices (rsx_vp_decompiler.c's
 * fetch mode): it fetched all 16 attributes, unrolled, each with its 4 components times every
 * format's loads unrolled too. That made the SPIR-V 25 times its usual size and kept all 16
 * attributes live beside the program's 32 registers and 16 outputs, and uam took 66 to 89
 * seconds on one program. Here only the attributes the program reads are fetched, one line
 * each, and the components' loop stays a loop. The same values either way. NULL when the text
 * is not a fetch program.
 *
 * Its divided and repeated attributes (the RSX's frequency divider: vid / d.w, vid % d.w) get an
 * exact division too. Maxwell has no integer divide, and uam makes one of a float reciprocal with
 * no correction (nv50_ir_lowering_nvc0.cpp, emulateIDIVMOD): an exact multiple can come out one
 * short, 8 / 4 as 1 and 8 % 4 as 4, and the vertex then reads its neighbour's element. Here the
 * float estimate is corrected by its remainder, twice, which is exact for any 32-bit vertex
 * index; a divisor of 0 gives D3D's 0xFFFFFFFF quotient. */

/* A guest vertex program's multiply (rsx_vp_decompiler.c, vp_mul1): 0 times anything is 0, INF and NaN too, which the
 * text writes as two comparisons and a selection for each component. Maxwell's multiply has that rule as a mode
 * (FMZ), which uam sets for a whole program (DekoCompiler::SetMulZeroWins): the plain product then gives the same
 * values. A Palace program: 1143 instructions a vertex, 460 of them for the rule. DESNX_DK_FMZ=0 (settings.txt):
 * the rule written out, as before; Ryujinx does not know the mode and takes the plain product. */
static const char k_mul_rule[] = "float vp_mul1(float a, float b) { return (a == 0.0 || b == 0.0) ? 0.0 : a * b; }";
static const char k_mul_fmz[] = "float vp_mul1(float a, float b) { return a * b; }   /* FMZ */";
static int dk_fmz(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_FMZ");
        on = !(e && *e == '0');
    }
    return on;
}
static const char* dk_find(const char* text, size_t n, const char* what)
{
    const size_t w = strlen(what);
    for (size_t p = 0; p + w <= n; p++)
        if (text[p] == what[0] && !memcmp(text + p, what, w)) return text + p;
    return NULL;
}

/* (the exact division, for the comment above dk_fetch_edit) */
static const char k_udiv[] =
    "uint vf_udiv(uint a, uint b) {\n"
    "    if (b == 0u) return 0xFFFFFFFFu;\n"
    "    uint q = (uint)((float)a / (float)b);\n"
    "    int r = (int)(a - q * b);\n"
    "    q = (uint)((int)q + (int)floor((float)r / (float)b));\n"
    "    r = (int)(a - q * b);\n"
    "    if (r < 0) q -= 1u;\n"
    "    else if ((uint)r >= b) q += 1u;\n"
    "    return q;\n"
    "}\n"
    "float4 vf_fetch(uint k, uint vid) {";

/* Every `from` of *t made `to` (*t malloc'd, replaced); how many, or -1 without memory. */
static int dk_replace(char** t, const char* from, const char* to)
{
    const size_t fl = strlen(from), tl = strlen(to);
    int n = 0;
    for (const char* p = *t; (p = strstr(p, from)) != NULL; p += fl) n++;
    if (!n) return 0;
    char* const nt = (char*)malloc(strlen(*t) + (size_t)n * tl + 1);
    if (!nt) return -1;
    char* w = nt;
    const char* r = *t;
    for (const char* p; (p = strstr(r, from)) != NULL; r = p + fl) {
        memcpy(w, r, (size_t)(p - r)); w += p - r;
        memcpy(w, to, tl); w += tl;
    }
    strcpy(w, r);
    free(*t);
    *t = nt;
    return n;
}

/* A fetch program's 16 attribute records (vf_desc: 512 bytes in the raw buffer the vertices are in) read from a
 * uniform buffer, b3, which gpu_dk_cmd_push_const binds to them: an instruction then takes a record's word as an
 * operand, where each was a 64-bit address, a bounds check and a load, for every vertex. In a program made for its
 * formats (rsx_vp_decompiler.c, emit_fetch_spec) the vertices' own loads have one bound an attribute, its address
 * kept 16 bytes inside the buffer, in place of gpu_shader_spv_edit.cpp's E3, a check and a selection a word (the
 * declaration's second space keeps E3 away); a divided or repeated attribute gets the exact division (k_udiv).
 * DESNX_DK_VF_REC=0 (settings.txt): as before. NULL when the text has no such records. */
static const char k_vfd[] = "cbuffer VFDraw : register(b2) { uint vf_desc; };\n";
static const char k_vf_rec[] = "cbuffer VFRec : register(b3) { uint4 vf_rec[32]; };\n";
static int dk_vf_rec(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_VF_REC");
        on = !(e && *e == '0');
    }
    return on;
}
static char* dk_fetch_records(const char* src, size_t n)
{
    static const char k_raw[] = "ByteAddressBuffer vf_raw : register(t20);\n";
    static const char k_raw_own[] = "ByteAddressBuffer  vf_raw : register(t20);\n";
    static const char k_main[] = "VSOutput main(VSInput input) {\n";
    if (!dk_vf_rec() || !dk_find(src, n, k_vfd) || !dk_find(src, n, "\nByteAddressBuffer vf_raw")) return NULL;   /* (not RSX_VS_CAPTURE's, an RW one) */
    char* t = (char*)malloc(n + 1);
    if (!t) return NULL;
    memcpy(t, src, n);
    t[n] = 0;
    char from[96], to[64];
    int ok = dk_replace(&t, k_vfd, k_vf_rec) == 1;
    ok = ok && dk_replace(&t, "vf_raw.Load4(vf_desc + k * 32u)", "vf_rec[k * 2u]") >= 0 &&
         dk_replace(&t, "vf_raw.Load4(vf_desc + k * 32u + 16u)", "vf_rec[k * 2u + 1u]") >= 0;
    int made_for = 0;   /* the lines of emit_fetch_spec */
    for (unsigned k = 0; ok && k < 32; k++) {
        snprintf(from, sizeof from, "vf_raw.Load4(vf_desc + %uu)", k * 16u);
        snprintf(to, sizeof to, "vf_rec[%u]", k);
        const int r = dk_replace(&t, from, to);
        ok = r >= 0;
        if (r > 0) made_for = 1;
    }
    if (ok && made_for) {
        static const char* const vid[3][2] = {
            {"uint a = d.x + (input.vid) * d.y;", "uint a = min(d.x + input.vid * d.y, vf_lim);"},
            {"uint a = d.x + (input.vid / d.w) * d.y;", "uint a = min(d.x + vf_udiv(input.vid, d.w) * d.y, vf_lim);"},
            {"uint a = d.x + (input.vid % d.w) * d.y;",
             "uint a = min(d.x + (input.vid - vf_udiv(input.vid, d.w) * d.w) * d.y, vf_lim);"},
        };
        int got[3] = {0};
        for (int i = 0; ok && i < 3; i++) ok = (got[i] = dk_replace(&t, vid[i][0], vid[i][1])) >= 0;
        if (ok && got[1] + got[2]) ok = dk_replace(&t, "float4 vf_fetch(uint k, uint vid) {", k_udiv) == 1;
        ok = ok && !strstr(t, "uint a = d.x + (input.vid") && dk_replace(&t, k_raw, k_raw_own) == 1 &&
             dk_replace(&t, k_main, "VSOutput main(VSInput input) {\n"
                                    "    uint vf_lim; vf_raw.GetDimensions(vf_lim); vf_lim = vf_lim * 4u - 16u;\n") == 1;
    }
    if (ok && !strstr(t, "vf_desc")) return t;
    static int said;
    if (said++ < 4) printf("[dk] a fetch program keeps its records in the raw buffer (its text is not the one known)\n");
    free(t);
    return NULL;
}

/* A guest pixel program for one colour target of fixed point, which is what nearly every pipeline of the game has. The
 * decompiler gives a program as many colours as it wrote export registers (h0, h4, h6, h8), but most programs use h4 to
 * h8 as temporaries: they computed two or three colours nobody reads, and kept their registers to the end. And each
 * colour had its NaN made 0 by hand (three instructions a component), which the saturation of such a target's value
 * does: it is limited to [0, 1] before the blending anyway. 114 programs: 366 instructions down to 336, 27 registers
 * down to 24.6. A pipeline with more targets, or a float one, takes the whole program (rsx_dk_full_ps).
 * DESNX_DK_LEAN=0 (settings.txt): the whole programs, as before. NULL when the text is not one of those. */
static int dk_lean(void)
{
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("DESNX_DK_LEAN");
        on = !(e && *e == '0') && dkp_keeps();   /* (the whole program is made again from its kept text) */
    }
    return on;
}
static char* dk_lean_ps(const char* src, size_t n)
{
    static const char k_one[] = "    return (_o == _o) ? _o : (float4)0;\n";
    static const char k_t0[] = "    _out.t0 = (_o0 == _o0) ? _o0 : (float4)0;\n";
    if (!dk_lean()) return NULL;
    const int one = dk_find(src, n, k_one) != NULL;
    if (!one && !dk_find(src, n, k_t0)) return NULL;
    char* t = (char*)malloc(n + 1);
    if (!t) return NULL;
    memcpy(t, src, n);
    t[n] = 0;
    int ok;
    if (one) ok = dk_replace(&t, k_one, "    return saturate(_o);\n") == 1;
    else {
        ok = 1;
        for (int k = 1; ok && k < 4; k++) {
            char from[96], end[96];
            snprintf(from, sizeof from, "    float4 t%d : SV_TARGET%d;\n", k, k);
            if (dk_replace(&t, from, "") != 1) break;   /* (its last colour was k - 1) */
            snprintf(from, sizeof from, "    float4 _o%d = ", k);
            snprintf(end, sizeof end, "    _out.t%d = (_o%d == _o%d) ? _o%d : (float4)0;\n", k, k, k, k);
            char* const a = strstr(t, from);
            char* const b = a ? strchr(a, '\n') : NULL;
            ok = b && !strncmp(b + 1, end, strlen(end));
            if (ok) memmove(a, b + 1 + strlen(end), strlen(b + 1 + strlen(end)) + 1);
        }
        /* the alpha test compares the value before its saturation, its NaN 0 as before */
        ok = ok && dk_replace(&t, k_t0, "    _out.t0 = _o0;\n") == 1 &&
             dk_replace(&t, "rsx_alpha_pass(_out.t0.a)",
                        "rsx_alpha_pass((asuint(_o0.a) & 0x7FFFFFFFu) <= 0x7F800000u ? _o0.a : 0.0)") >= 0 &&
             dk_replace(&t, "    return _out;\n", "    _out.t0 = saturate(_out.t0);\n    return _out;\n") == 1;
    }
    if (ok && !strstr(t, "_out.t1") && !strstr(t, "SV_TARGET1")) return t;
    static int said;
    if (said++ < 4) printf("[dk] a pixel program keeps all its colours (its text is not the one known)\n");
    free(t);
    return NULL;
}

/* A guest program's text as the chain compiles it, or NULL when nothing is edited. */
static char* dk_guest_edit(gpu_sc_stage stage, const char* src, size_t n)
{
    return stage == GPU_SC_PS ? dk_lean_ps(src, n) : dk_fetch_loops(src, n);
}

static char* dk_fetch_edit(const char* src, size_t n);
/* The text as the chain compiles it: the three edits, or NULL when none applies. */
static char* dk_fetch_loops(const char* src, size_t n)
{
    char* t = dk_fetch_edit(src, n);
    char* const rec = dk_fetch_records(t ? t : src, t ? strlen(t) : n);
    if (rec) {
        free(t);
        t = rec;
    }
    const char* const text = t ? t : src;
    const size_t len = t ? strlen(t) : n, was = sizeof k_mul_rule - 1, is = sizeof k_mul_fmz - 1;
    const char* const at = dk_fmz() ? dk_find(text, len, k_mul_rule) : NULL;
    if (!at) return t;
    char* const m = (char*)malloc(len - was + is + 1);
    if (!m) return t;
    const size_t off = (size_t)(at - text);
    memcpy(m, text, off);
    memcpy(m + off, k_mul_fmz, is);
    memcpy(m + off + is, at + was, len - off - was);
    m[len - was + is] = 0;
    free(t);
    return m;
}

static char* dk_fetch_edit(const char* src, size_t n)
{
    static const char k_all[] = "[unroll] for (uint _k = 0u; _k < 16u; _k++) v[_k] = vf_fetch(_k, input.vid);";
    char used[16 * 48] = "";
    const char* loop = NULL;
    for (size_t p = 0; p + sizeof k_all - 1 <= n && !loop; p++)
        if (!memcmp(src + p, k_all, sizeof k_all - 1)) loop = src + p;
    if (loop) {   /* the attributes read after it: v[0] to v[15] */
        unsigned mask = 0;
        for (const char* p = loop + sizeof k_all - 1; p + 3 < src + n; p++)
            if (p[0] == 'v' && p[1] == '[' && p[2] >= '0' && p[2] <= '9' && (p == src || !isalnum((unsigned char)p[-1]))) {
                unsigned k = (unsigned)(p[2] - '0');
                if (p[3] >= '0' && p[3] <= '9') k = k * 10u + (unsigned)(p[3] - '0');
                if (k < 16) mask |= 1u << k;
            }
        size_t u = 0;
        for (unsigned k = 0; k < 16; k++)
            if (mask & (1u << k))
                u += (size_t)snprintf(used + u, sizeof used - u, "v[%u] = vf_fetch(%uu, input.vid); ", k, k);
        if (!u) snprintf(used, sizeof used, "v[0] = float4(0, 0, 0, 1);");
    }
    const char* const from[] = {
        loop ? k_all : NULL,
        "[unroll] for (uint c = 0u; c < 4u; c++) {",
        "uint ei = dv == 1u ? vid / d.w : dv == 2u ? vid % d.w : vid;",
        "float4 vf_fetch(uint k, uint vid) {",
    };
    const char* const to[] = {
        used,
        "[loop] for (uint c = 0u; c < 4u; c++) {",
        "uint ei = vid; if (dv != 0u) { const uint q = vf_udiv(vid, d.w); ei = dv == 1u ? q : vid - q * d.w; }",
        k_udiv,
    };
    if (!loop) return NULL;
    static int comp_loop = -1;   /* DESNX_DK_FETCH_LOOP=0 (settings.txt): the components' loop stays unrolled */
    if (comp_loop < 0) {
        const char* e = getenv("DESNX_DK_FETCH_LOOP");
        comp_loop = !(e && *e == '0');
    }
    char* t = NULL;
    for (int i = 0; i < 4; i++) {
        if (i == 1 && !comp_loop) continue;
        const char* text = t ? t : src;
        const size_t len = t ? strlen(t) : n;
        const char* at = NULL;
        const size_t fl = strlen(from[i]);
        for (size_t p = 0; p + fl <= len && !at; p++)
            if (!memcmp(text + p, from[i], fl)) at = text + p;
        if (!at) continue;
        const size_t tl = strlen(to[i]), off = (size_t)(at - text);
        char* nt = (char*)malloc(len - fl + tl + 1);
        if (!nt) break;
        memcpy(nt, text, off);
        memcpy(nt + off, to[i], tl);
        memcpy(nt + off + tl, at + fl, len - off - fl);
        nt[len - fl + tl] = 0;
        free(t);
        t = nt;
    }
    return t;
}

static int dk_compile_once(gpu_sc_stage stage, const char* src, size_t n, const char* name, const char* entry,
                           unsigned flags, const gpu_layout_desc* layout, gpu_sc_blob* out, char* msg, size_t cap)
{
    const gpu_layout_desc* const lay = layout ? layout : gpu_spv_guest_layout();
    char path[600];
    const int cached = dk_cache_file(stage, src, n, entry, lay, path, sizeof path);
    static int read_cache = -1;   /* DESNX_DK_CACHE=0: compile every program again (still written) */
    if (read_cache < 0) {
        const char* e = getenv("DESNX_DK_CACHE");
        read_cache = !(e && *e == '0');
    }
    if (cached && read_cache && dk_cache_read(path, out)) {
        InterlockedIncrement(&s_dk_hits);
        return 1;
    }
    /* A program with its records in b3 (dk_fetch_records): the guest programs' layout and that uniform buffer, which the
     * spv target checks each resource against. The pipelines' own layout has no such slot: gpu_dk_cmd_push_const binds it.
     * (The key above needs no more than the text.) */
    gpu_layout_desc rec;
    const gpu_layout_desc* with = layout;
    if (!layout && stage == GPU_SC_VS && dk_find(src, n, k_vf_rec)) {
        rec = *gpu_spv_guest_layout();
        const gpu_layout_slot b3 = {GPU_SLOT_CB, 3, 0, GPU_VIS_VERTEX};
        rec.slot[rec.nslots++] = b3;
        with = &rec;
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    nx_thread_alloc_on();   /* (from here to each return: nx_thread_alloc.h) */
    gpu_sc_blob spv;
    memset(&spv, 0, sizeof spv);
    if (gpu_sc_compile_layout(GPU_SC_SPV, stage, src, n, name, entry, with, flags | GPU_SC_NO_CACHE, &spv, msg, cap) !=
        GPU_SC_OK) {
        InterlockedIncrement(&s_dk_failed);
        static int said_spv;
        if (said_spv++ < 8) printf("[dk] shader %s: the spv target refused it: %s\n", name ? name : "?", msg ? msg : "?");
        dk_count(0, 0);
        nx_thread_alloc_off();
        return 0;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const double spv_ms = (double)(ts.tv_sec - t0.tv_sec) * 1e3 + (double)(ts.tv_nsec - t0.tv_nsec) / 1e6;
    if (spv_ms > 500.0 || getenv("DESNX_DK_SHADER_TIMES"))
        printf("[dk] shader %s: glslang and SPIRV-Tools %.0f ms (%zu bytes of HLSL)\n", name ? name : "?", spv_ms, n);
    void* dksh = NULL;
    size_t size = 0;
    const int ok = gpu_dk_sc_dksh(stage, (const uint32_t*)spv.data, spv.size / 4, with ? with : lay,
                                  dk_find(src, n, k_mul_fmz) != NULL, &dksh, &size, msg, cap);
    gpu_sc_blob_release(&spv);
    if (!ok) {
        InterlockedIncrement(&s_dk_failed);
        static int said;
        if (said++ < 8) printf("[dk] shader %s (%s) failed: %s\n", name ? name : "?", stage == GPU_SC_PS ? "ps" : "vs",
                               msg ? msg : "?");
        dk_count(0, 0);
        nx_thread_alloc_off();
        return 0;
    }
    nx_thread_alloc_off();
    if (cached) dk_cache_write(path, dksh, size);
    out->data = dksh;
    out->size = size;
    out->impl = dksh;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    dk_count(1, (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6);
    return 1;
}
static int dk_compile(gpu_sc_stage stage, const char* src, size_t n, const char* name, const char* entry,
                      unsigned flags, const gpu_layout_desc* layout, gpu_sc_blob* out, char* msg, size_t cap)
{
    if (dk_compile_once(stage, src, n, name, entry, flags, layout, out, msg, cap)) return 1;
    gpu_spv_all_passes(1);   /* (a text the short list of SPIR-V passes was not checked with) */
    const int ok = dk_compile_once(stage, src, n, name, entry, flags, layout, out, msg, cap);
    gpu_spv_all_passes(0);
    if (ok) printf("[dk] shader %s: made with every SPIR-V pass\n", name ? name : "?");
    return ok;
}
/* The program under key K: from its kept text (dkp_keep), through the cache. */
static int rc_be_sc_load(gpu_sc_stage stage, u64 key, gpu_sc_blob* out)
{
    char dir[600], path[640];
    if ((stage != GPU_SC_VS && stage != GPU_SC_PS) || !dkp_dir(dir, sizeof dir)) return 0;
    snprintf(path, sizeof path, "%s/%016llx.%s", dir, (unsigned long long)key, stage == GPU_SC_PS ? "ps" : "vs");
    gpu_sc_blob t;
    if (!dk_cache_read(path, &t)) return 0;
    char msg[256];
    const int ok = rc_be_sc_compile(stage, (const char*)t.data, t.size, NULL, NULL, 0, NULL, out, msg, sizeof msg);
    gpu_sc_blob_release(&t);
    return ok;
}

/* No pipeline library: no record, no name. */
typedef struct rc_be_pso_desc { u32 none; } rc_be_pso_desc;
static u64 rc_be_layout_hash(gpu_device* d, gpu_layout l) { (void)d; (void)l; return 0; }
static u64 rc_be_pso_name(gpu_device* d, const gpu_pipeline_desc* pd, u64 layout_hash)
{
    (void)d; (void)pd; (void)layout_hash;
    return 0;
}
static int rc_be_pso_record(gpu_device* d, const gpu_pipeline_desc* pd, u64 layout_hash, u64* name,
                            rc_be_pso_desc* rec, u32* nel, const void* code[2], u32 len[2])
{
    (void)d; (void)pd; (void)layout_hash; (void)name; (void)rec; (void)nel; (void)code; (void)len;
    return 0;
}
static int rc_be_pso_unrecord(const rc_be_pso_desc* rec, u32 nel, gpu_pipeline_desc* pd)
{
    (void)rec; (void)nel; (void)pd;
    return 0;
}

/* After each present: counted, and the backend's line every 300 (about 10 seconds). */
static u32 s_rc_dk_presents;
static void rc_be_presented(gpu_device* d)
{
    if (++s_rc_dk_presents % 300 == 1)
        gpu_dk_report(d, s_rc_dk_presents);
}

/* The frame slot after an acquire: the next one once a present has been made since the last acquire, else the same (an
 * image not presented stays acquired). Not the image's index: the swap chain has three images for FRAME_COUNT (2) slots
 * (gpu_dk.c, DESNX_SWAP_IMAGES). Vulkan's rule (rsxc_vk.c). */
static u32 rc_be_frame_slot(u32 prev, u32 image);

#include "rsxc_core.inc"

static u32 rc_be_frame_slot(u32 prev, u32 image)
{
    static unsigned long long at;
    (void)image;
    if ((unsigned long long)s_rc_dk_presents == at) return prev;
    at = (unsigned long long)s_rc_dk_presents;
    return (prev + 1u) % FRAME_COUNT;
}

#include "rsx_out.h"

#define RSXC_ROUTE_V_(name, legacy, params, args)      .name = rc_##name,
#define RSXC_ROUTE_R_(ret, name, legacy, params, args) .name = rc_##name,
const rsx_route rsxc_route_dk = {
    .name = "deko3d",
    RSX_OUT_FUNCS(RSXC_ROUTE_V_, RSXC_ROUTE_R_)
};
#undef RSXC_ROUTE_V_
#undef RSXC_ROUTE_R_

const rsx_route_gpu rsxc_route_gpu_dk = { rc_set_overlay_gpu, rc_gpu_device, rc_overlay_gpu_flush };

#endif /* PS3RECOMP_RSX_HAL && __SWITCH__ */

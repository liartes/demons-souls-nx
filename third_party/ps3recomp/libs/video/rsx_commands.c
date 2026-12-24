/*
 * ps3recomp - RSX Command Buffer Processor
 *
 * Parses NV47xx GPU methods from the command buffer and updates RSX state.
 * Dispatches to the registered graphics backend for actual rendering.
 *
 * Command buffer format (NV47xx FIFO):
 *   Each command is a 32-bit header followed by N data words.
 *   Header format: [31:29] type | [28:18] count | [17:13] subchannel | [12:2] method | [1:0] flags
 *
 *   Type 0 (increasing): method, method+4, method+8, ... for each data word
 *   Type 2 (non-increasing): same method repeated for each data word
 *   Type 1 (jump): jump to address in data
 *   Type 3 (call/return): call/return from subroutine
 */

#include "rsx_commands.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include "ps3emu/ps3_knob.h"
#include "ps3emu/milestone.h"   /* ps3_ms -- boot milestone log */
#include <stdio.h>
#include <stdlib.h>   /* getenv -- an implicit decl returns int, truncating the pointer */
#include <string.h>
#include "../../runtime/memory/vm.h"    /* VM_HLE_INJECT_BASE */
/* Console `trace` marks (boot_main sets this while a trace runs). */
extern void (*volatile g_rsx_trace_mark)(const char* name, u32 a, u32 b);
#define RSX_MARK(n, a, b) do { void (*_m)(const char*, u32, u32) = g_rsx_trace_mark; \
                               if (_m) _m((n), (a), (b)); } while (0)

/* ---------------------------------------------------------------------------
 * Global backend
 * -----------------------------------------------------------------------*/

static rsx_backend* s_backend = NULL;

/* Last NV406E_SET_REFERENCE value seen in the FIFO. The title writes a
 * reference then spins on the GCM control register's `ref` field until the RSX
 * reports it as reached; cellGcmSys mirrors this into the guest control
 * register after each drain so those waits (cellGcmFinish / wait-label) unblock. */
u32 g_rsx_last_reference = 0;

void rsx_set_backend(rsx_backend* backend)
{
    s_backend = backend;
}

rsx_backend* rsx_get_backend(void)
{
    return s_backend;
}

/* ---------------------------------------------------------------------------
 * State initialization
 * -----------------------------------------------------------------------*/

/* Bumped whenever any rsx_state's vertex-program store changes (and when a
 * state is reset): a backend may remember what it derived from the store
 * while this stays the same. */
u32 g_rsx_vp_ucode_ver = 1;

/* The same for the vertex attribute arrays (format, offset, the frequency
 * divider) and the constant attribute registers: bumped when one of those
 * words changes on any rsx_state, and when a state is reset or restored
 * (rsx_state_init; cellGcmSys.c after a capture is loaded or replayed). A
 * word that re-sends the value already stored is not a change. */
u32 g_rsx_vattr_ver = 1;

/* A vertex-program or constant word that re-sends the value already stored
 * is not a change, so g_rsx_vp_ucode_ver and vertex_constants_gen stay put
 * and the backend keeps what it derived from them. Demon's Souls re-sends its
 * vertex program, and many constants, before each of the ~2,240 draws of a
 * Palace frame, so the D3D12 backend sized, hashed and looked up the program
 * again, and copied a fresh 8 KB constant bank, for nearly every draw.
 * RSX_VP_UCODE_CMP=0 (program words) and RSX_VCONST_CMP=0 (constants) count
 * every write as a change again. Both live. */
static int rsx_vp_ucode_cmp(void)
{
    static int on = 1;
    PS3_KNOB(on, ps3_env_int("RSX_VP_UCODE_CMP", 1) != 0);
    return on;
}
static int rsx_vconst_cmp(void)
{
    static int on = 1;
    PS3_KNOB(on, ps3_env_int("RSX_VCONST_CMP", 1) != 0);
    return on;
}

void rsx_state_init(rsx_state* state)
{
    g_rsx_vp_ucode_ver++;
    g_rsx_vattr_ver++;
    memset(state, 0, sizeof(rsx_state));
    /* RSX reset value for the constant vertex attributes is (0,0,0,1); a zeroed
     * struct would leave w at 0. */
    for (int _i = 0; _i < RSX_MAX_VERTEX_ATTRIBS; _i++)
        state->vertex_data4f[_i][3] = 1.0f;

    /* Colour target A until the guest says otherwise (0 means "no colour
     * target": a depth-only pass). */
    state->color_target = 1;

    /* Default viewport */
    state->viewport_w = 1280;
    state->viewport_h = 720;
    state->clip_min = 0.0f;
    state->clip_max = 1.0f;

    /* Default scissor */
    state->scissor_w = 4096;
    state->scissor_h = 4096;

    /* Default depth */
    state->depth_func = 0x0201; /* LESS (GL enum, as the register holds it) */
    state->depth_mask = 1;

    /* Default cull */
    /* RSX reset state, as GL: cull BACK, front face CCW. Games that never
     * send SET_FRONT_FACE (Demon's Souls) rely on the CCW default. */
    state->cull_face = 0x0405; /* BACK */
    state->front_face = 0x0901; /* CCW */

    /* Depth outside the clip range is clipped, not clamped (RSX reset, as
     * RPCS3 has it). Demon's Souls never writes the register. */
    state->zminmax_control = 1;

    /* Default color mask: all channels writable (A|R|G|B) */
    state->color_mask = 0x01010101;

    /* Default stencil: sensible initial values */
    state->stencil_func = 0x0207; /* ALWAYS */
    state->stencil_ref = 0;
    state->stencil_mask = 0xFF;
    state->stencil_op_fail = 0x1E00;  /* KEEP */
    state->stencil_op_zfail = 0x1E00; /* KEEP */
    state->stencil_op_zpass = 0x1E00; /* KEEP */

    /* Default alpha test */
    state->alpha_func = 0x0207; /* ALWAYS */
    state->alpha_ref = 0;

    /* Default shader control: 32-bit colour exports (r0..) -- matches every
     * title that never programs the register. */
    state->shader_control = CELL_GCM_SHADER_CONTROL_32_BITS_EXPORTS;

    /* Mark everything dirty */
    state->surface_dirty = 1;
    state->viewport_dirty = 1;
    state->blend_dirty = 1;
    state->depth_dirty = 1;
    state->stencil_dirty = 1;
    state->texture_dirty = 1;
    state->vertex_dirty = 1;
    state->color_mask_dirty = 1;
    state->alpha_dirty = 1;
    state->shader_dirty = 1;
}

/* ---------------------------------------------------------------------------
 * Method processing
 * -----------------------------------------------------------------------*/

static int process_surface_method(rsx_state* state, u32 method, u32 data)
{
    switch (method) {
    case NV4097_SET_SURFACE_FORMAT:
        state->surface_format = data;
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_SURFACE_CLIP_HORIZONTAL:
        state->surface_clip_x = data & 0xFFFF;
        state->surface_clip_w = (data >> 16) & 0xFFFF;
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_SURFACE_CLIP_VERTICAL:
        state->surface_clip_y = data & 0xFFFF;
        state->surface_clip_h = (data >> 16) & 0xFFFF;
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_CONTEXT_DMA_COLOR_A: state->surface_color_dma[0] = data; return 0;
    case NV4097_SET_CONTEXT_DMA_COLOR_B: state->surface_color_dma[1] = data; return 0;
    case NV4097_SET_CONTEXT_DMA_COLOR_C: state->surface_color_dma[2] = data; return 0;
    case NV4097_SET_CONTEXT_DMA_COLOR_D: state->surface_color_dma[3] = data; return 0;
    case NV4097_SET_SURFACE_COLOR_AOFFSET:
        state->surface_color_offset[0] = data;
        { static int _s = -1; PS3_KNOB(_s, getenv("SURFDBG") ? 1 : 0);
          static unsigned _seen[32]; static int _n = 0;
          if (_s) { int f = 0; for (int k = 0; k < _n; k++) if (_seen[k] == data) f = 1;
              if (!f && _n < 32) { _seen[_n++] = data;
                  fprintf(stderr, "[SURF] color offset -> 0x%08X%c", data, 10); } } }
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_SURFACE_COLOR_BOFFSET:
        state->surface_color_offset[1] = data;
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_SURFACE_COLOR_COFFSET:
        state->surface_color_offset[2] = data;
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_SURFACE_COLOR_DOFFSET:
        state->surface_color_offset[3] = data;
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_SURFACE_ZETA_OFFSET:
        state->surface_zeta_offset = data;
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_SURFACE_COLOR_TARGET:
        { static int _ct=0; if (_ct < 24 && ++_ct && getenv("RTT_DUMP"))
            fprintf(stderr, "[RSXCT] color_target=0x%X offA=0x%X offB=0x%X offC=0x%X offD=0x%X%s",
                    data, state->surface_color_offset[0], state->surface_color_offset[1],
                    state->surface_color_offset[2], state->surface_color_offset[3], "\n"); }
        state->color_target = data;
        state->surface_dirty = 1;
        return 0;
    case NV4097_SET_SURFACE_PITCH_A:
        state->surface_color_pitch[0] = data;
        return 0;
    case NV4097_SET_SURFACE_PITCH_B:
        state->surface_color_pitch[1] = data;
        return 0;
    case NV4097_SET_SURFACE_PITCH_C:
        state->surface_color_pitch[2] = data;
        return 0;
    case NV4097_SET_SURFACE_PITCH_D:
        state->surface_color_pitch[3] = data;
        return 0;
    case NV4097_SET_SURFACE_PITCH_Z:
        state->surface_zeta_pitch = data;
        return 0;
    default:
        return -1;
    }
}

/* ---------------------------------------------------------------------------
 * Texture method processing
 *
 * Texture registers are laid out in 16 units, each spanning 0x20 bytes:
 *   Unit 0: 0x1A00..0x1A1C
 *   Unit 1: 0x1A20..0x1A3C
 *   ...
 *   Unit N: 0x1A00 + N*0x20 .. 0x1A1C + N*0x20
 * -----------------------------------------------------------------------*/

static int process_texture_method(rsx_state* state, u32 method, u32 data)
{
    /* Compute texture unit index and register offset within the unit */
    u32 base = method - NV4097_SET_TEXTURE_OFFSET; /* 0x1A00 */
    u32 unit = base / 0x20;
    u32 reg  = base % 0x20;

    if (unit >= RSX_MAX_TEXTURES)
        return -1;

    rsx_texture_state* tex = &state->textures[unit];

    switch (reg) {
    case 0x00: /* TEXTURE_OFFSET */
        tex->offset = data;
        break;
    case 0x04: /* TEXTURE_FORMAT */
        tex->format = data;
        break;
    case 0x08: /* TEXTURE_ADDRESS (wrap S/T/R) */
        tex->address = data;
        break;
    case 0x0C: /* TEXTURE_CONTROL0 (enable, min/max LOD, max aniso) */
        tex->control0 = data;
        break;
    case 0x10: /* TEXTURE_CONTROL1 (remap) */
        tex->control1 = data;
        break;
    case 0x14: /* TEXTURE_FILTER (bias, min/mag filter) */
        tex->filter = data;
        break;
    case 0x18: /* TEXTURE_IMAGE_RECT (width << 16 | height) */
        tex->image_rect = data;
        break;
    case 0x1C: /* TEXTURE_BORDER_COLOR */
        tex->border_color = data;
        break;
    default:
        return -1;
    }

    tex->dirty = 1;
    state->texture_dirty = 1;
    return 0;
}

/* Vertex texture unit block: 0x0900 + unit*0x20, eight words. Same order as a
 * fragment unit's except at +0x10, which is CONTROL3 (the row pitch) rather
 * than CONTROL1 (the component crossbar) -- a vertex unit has no crossbar. */
static int process_vertex_texture_method(rsx_state* state, u32 method, u32 data)
{
    u32 base = method - NV4097_SET_VERTEX_TEXTURE_OFFSET;
    u32 unit = base / 0x20;
    u32 reg  = base % 0x20;

    if (unit >= RSX_MAX_VERTEX_TEXTURES)
        return -1;

    rsx_texture_state* tex = &state->vertex_textures[unit];

    switch (reg) {
    case 0x00: tex->offset       = data; break;
    case 0x04: tex->format       = data; break;
    case 0x08: tex->address      = data; break;
    case 0x0C: tex->control0     = data; break;
    case 0x10: tex->control3     = data; break;   /* CONTROL1's slot */
    case 0x14: tex->filter       = data; break;
    case 0x18: tex->image_rect   = data; break;
    case 0x1C: tex->border_color = data; break;
    default:
        return -1;
    }

    tex->dirty = 1;
    state->texture_dirty = 1;
    return 0;
}

/* SET_TEXTURE_CONTROL3: 0x1840 + unit*4, one word per unit rather than a slot
 * in the 0x20-byte unit block. */
static int process_texture_control3(rsx_state* state, u32 method, u32 data)
{
    u32 unit = (method - NV4097_SET_TEXTURE_CONTROL3) / 4;
    if (unit >= RSX_MAX_TEXTURES)
        return -1;
    state->textures[unit].control3 = data;
    state->textures[unit].dirty = 1;
    state->texture_dirty = 1;
    return 0;
}

/* ---------------------------------------------------------------------------
 * Vertex attribute method processing
 *
 * FORMAT registers: 0x1740 + attrib*4  (16 attributes)
 * OFFSET registers: 0x1680 + attrib*4  (16 attributes)
 * -----------------------------------------------------------------------*/

static int process_vertex_attrib_method(rsx_state* state, u32 method, u32 data)
{
    if (method >= NV4097_SET_VERTEX_DATA_ARRAY_FORMAT &&
        method < NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + RSX_MAX_VERTEX_ATTRIBS * 4) {
        u32 index = (method - NV4097_SET_VERTEX_DATA_ARRAY_FORMAT) / 4;
        rsx_vertex_attrib* attr = &state->vertex_attribs[index];
        if (attr->format != data) g_rsx_vattr_ver++;

        /*
         * Format register layout:
         *   [3:0]   type   (float, half, ubyte, short, etc.)
         *   [7:4]   size   (number of components: 1-4)
         *   [15:8]  stride (bytes between consecutive elements)
         *   [16]    enable
         */
        attr->type      = data & 0xF;
        attr->size      = (data >> 4) & 0xF;
        attr->stride    = (data >> 8) & 0xFF;
        attr->frequency = (data >> 16) & 0xFFFF;   /* instancing divisor */
        /* SIZE (the component count) is what enables the attribute: NV4097 uses
         * size == 0 to mean "this array is off". Keying off `type` instead marked
         * every unused slot enabled-with-zero-components, because PSGL writes a
         * bare type (e.g. 0x00000002 = float32, size 0, stride 0) into the slots
         * it is NOT using -- so the input layout was built from 16 attributes of
         * which most were degenerate, and the draws rasterized nothing. */
        attr->enabled   = (attr->size != 0);
        attr->format    = data;
        state->vertex_dirty = 1;
        return 0;
    }

    if (method >= NV4097_SET_VERTEX_DATA_ARRAY_OFFSET &&
        method < NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + RSX_MAX_VERTEX_ATTRIBS * 4) {
        u32 index = (method - NV4097_SET_VERTEX_DATA_ARRAY_OFFSET) / 4;
        if (state->vertex_attribs[index].offset != data) g_rsx_vattr_ver++;
        state->vertex_attribs[index].offset = data;
        state->vertex_dirty = 1;
        return 0;
    }

    return -1;
}

/* ---------------------------------------------------------------------------
 * Main method dispatch
 * -----------------------------------------------------------------------*/

/* Occlusion-query methods, for a backend that counts samples:
 * NV4097_CLEAR_REPORT_VALUE (0x17C8), NV4097_SET_ZPASS_PIXEL_COUNT_ENABLE
 * (0x17CC) and NV4097_GET_REPORT (0x1800). They arrive here in stream order
 * with the draws, which is what places each query. NULL: no backend counts,
 * and the FIFO walker answers ZPASS reports with "visible". */
void (*g_rsx_report_hook)(u32 method, u32 data) = NULL;
/* RSX_DRAW_CENSUS=2: what the title said of the object a draw is of, from the offset its vertices are read at and its
 * vertex constants: 0 unknown, 1 to 3 the title's own classes. */
int (*g_rsx_census_what)(const float (*constants)[4], u32 vdata) = NULL;
void (*g_rsx_census_wrong)(u32 vdata, u64 samples) = NULL;
/* Told of every draw recorded (its vertex constants, its first vertex array's offset, the frame), when set: a diagnostic. */
void (*g_rsx_draw_watch)(const float (*constants)[4], u32 vdata, u32 frame, u32 pass) = NULL;
u32 g_rsx_draw_watch_count;   /* (the draw's indices, or its vertices, when g_rsx_draw_watch is called) */
/* The scene's depth for the title (rsxcore/rsxc_occ.inc). The first makes, from a draw's vertex constants and the offset
 * its vertices are read at, the matrix from the title's world to clip space, 0 when that draw does not tell it; the
 * second is given a picture's small depth (farthest of each block, rows top down, pitch in floats) with its matrix. */
int (*g_rsx_scene_matrix)(const float (*constants)[4], u32 vdata, float m[20]) = NULL;
void (*g_rsx_scene_depth)(const float* depth, u32 pitch, u32 w, u32 h, const float m[20]) = NULL;

/* Called before the RSX does anything the title can observe (a label, a
 * report, a semaphore, `get`): a backend with work still queued from earlier
 * methods finishes it first (the D3D12 backend's vertex fetch threads). */
void (*g_rsx_sync_hook)(void) = NULL;
/* Called before the 2D engine writes guest [ea, ea+len) (cellGcmSys's inline
 * transfers). A backend that sets it decides there whether the write needs
 * g_rsx_sync_hook's work; with it set, the 2D methods that write no memory
 * don't call g_rsx_sync_hook. */
void (*g_rsx_sync_write_hook)(u32 ea, u32 len) = NULL;

/* See rsx_commands.h: the new path's renderer counts into them. */
rsx_waits g_rsx_waits;
rsx_waits g_rsx_waits_rf;

/* See rsx_commands.h. The per-word handlers these replace are the
 * NV4097_SET_TRANSFORM_PROGRAM, _CONSTANT_LOAD and _CONSTANT cases of
 * rsx_process_method; the stores, counters and dirty range are the same. */
u32 rsx_process_method_run(rsx_state* state, u32 method, const u8* src, u32 count)
{
    /* The per-word debug output of those cases, and the method trace. */
    static int dbg = -1;
    PS3_KNOB(dbg, (getenv("RSX_TRACE") || getenv("LOAD_DBG") || getenv("TCONST_DBG") ||
                   getenv("SEQ_DBG")) ? 1 : 0);
    if (dbg) return 0;
#define RUN_WORD(i) (((u32)src[(i)*4] << 24) | ((u32)src[(i)*4+1] << 16) | \
                     ((u32)src[(i)*4+2] << 8) | (u32)src[(i)*4+3])
    u32 i = 0;
    if (method >= NV4097_SET_TRANSFORM_PROGRAM &&
        method <  NV4097_SET_TRANSFORM_PROGRAM + 32 * 4) {
        u32 w = state->vp_ucode_write, n = 0, chg = 0;
#if defined(__aarch64__)
        /* Four words at a time (0.24 ms an image word by word at the Palace: 2026-12-23). */
        {
            const u32 left = (NV4097_SET_TRANSFORM_PROGRAM + 32 * 4 - method + 3) / 4, words = count < left ? count : left;
            uint32x4_t d = vdupq_n_u32(0);
            for (; i + 4 <= words && w <= sizeof(state->vp_ucode) - 16; i += 4, w += 16, n += 4) {
                const uint8x16_t v = vrev32q_u8(vld1q_u8(src + i * 4));
                d = vorrq_u32(d, vreinterpretq_u32_u8(veorq_u8(v, vld1q_u8(&state->vp_ucode[w]))));
                vst1q_u8(&state->vp_ucode[w], v);
            }
            chg = vmaxvq_u32(d);
        }
#endif
        for (; i < count && method + i * 4 < NV4097_SET_TRANSFORM_PROGRAM + 32 * 4; i++) {
            if (w + 4 > sizeof(state->vp_ucode)) continue;   /* dropped, as per word */
            const u32 data = RUN_WORD(i);
            u32 old;
            memcpy(&old, &state->vp_ucode[w], 4);
            chg |= old ^ data;
            memcpy(&state->vp_ucode[w], &data, 4);           /* little-endian, as per word */
            w += 4; n++;
        }
        if (n) {
            state->vp_ucode_write = w;
            if (w > state->vp_ucode_bytes) { state->vp_ucode_bytes = w; chg = 1; }
            state->vp_dirty = 1;
            if (chg || !rsx_vp_ucode_cmp()) g_rsx_vp_ucode_ver += n;
        }
        return i;
    }
    /* Word i is method + 4*i: a LOAD block's first word is the slot, the rest
     * land in the 32-dword constant window that follows it. */
    if (method == NV4097_SET_TRANSFORM_CONSTANT_LOAD) {
        if (!count) return 0;
        state->transform_constant_load = RUN_WORD(0);
        i = 1;
    }
    const u32 load = state->transform_constant_load;
    const int cmp = rsx_vconst_cmp();
    for (; i < count; i++) {
        const u32 m = method + i * 4;
        if (m < NV4097_SET_TRANSFORM_CONSTANT ||
            m >= NV4097_SET_TRANSFORM_CONSTANT + NV4097_SET_TRANSFORM_CONSTANT_DWORDS * 4)
            break;
        const u32 reg_offset = (m - NV4097_SET_TRANSFORM_CONSTANT) / 4;
        const u32 slot = load + (reg_offset >> 2);
        if (slot >= RSX_MAX_VERTEX_CONSTANTS) continue;
#if defined(__aarch64__)
        /* A whole constant at once; vertex_constants_gen still counts the words that changed. */
        if (!(reg_offset & 3) && i + 4 <= count) {
            u8* const to = (u8*)state->vertex_constants[slot];
            const uint8x16_t v = vrev32q_u8(vld1q_u8(src + i * 4));
            const u32 same = 0u - vaddvq_u32(vceqq_u32(vreinterpretq_u32_u8(v), vreinterpretq_u32_u8(vld1q_u8(to))));
            i += 3;                                          /* (and the loop's own) */
            if (same == 4 && cmp) continue;
            vst1q_u8(to, v);
            state->vertex_constants_gen += cmp ? 4 - same : 4;
        } else
#endif
        {
        const u32 data = RUN_WORD(i);
        u32 old;
        memcpy(&old, &state->vertex_constants[slot][reg_offset & 3], 4);
        if (old == data && cmp) continue;
        memcpy(&state->vertex_constants[slot][reg_offset & 3], &data, 4);
        state->vertex_constants_gen++;
        }
        if (!state->vertex_constants_dirty) {
            state->vertex_constants_lo = slot;
            state->vertex_constants_hi = slot;
            state->vertex_constants_dirty = 1;
        } else {
            if (slot < state->vertex_constants_lo) state->vertex_constants_lo = slot;
            if (slot > state->vertex_constants_hi) state->vertex_constants_hi = slot;
        }
    }
#undef RUN_WORD
    return i;
}

/* See rsx_commands.h. RSX_JOIN_LOG=1: how many ranges came, and how many were left once joined. */
u32 g_rsx_range_join = 0;
static void index_ranges(rsx_state* state, const u32* head, const u8* src, u32 count)
{
    if (!s_backend || !s_backend->draw_indexed) return;
    const u32 prim = state->primitive_type;
    const u32 most = prim == RSX_PRIMITIVE_TRIANGLES || prim == RSX_PRIMITIVE_TRIANGLE_STRIP ||
                     prim == RSX_PRIMITIVE_TRIANGLE_FAN ? g_rsx_range_join : 0;
    u32 calls = 0;
    ps3_ms("rsx:draw_indexed");
    for (u32 i = 0; i < count || head; ) {
        u32 w;
        if (head) { w = *head; head = NULL; }
        else { memcpy(&w, src + (u64)i * 4, 4); w = __builtin_bswap32(w); i++; }
        const u32 first = w & 0xFFFFFFu;
        u32 n = (w >> 24) + 1u;
        for (; i < count; i++) {
            memcpy(&w, src + (u64)i * 4, 4); w = __builtin_bswap32(w);
            if ((w & 0xFFFFFFu) != first + n || n + (w >> 24) + 1u > most) break;
            n += (w >> 24) + 1u;
        }
        s_backend->draw_indexed(s_backend->userdata, prim, first, n);
        calls++;
    }
    static int log = -1;
    PS3_KNOB(log, ps3_env_int("RSX_JOIN_LOG", 0));
    if (log) {
        static u64 packets, words, left;
        words += count; left += calls;
        if (++packets % 10000u == 0)
            fprintf(stderr, "[RSX] index ranges: %llu packets, %llu ranges, %llu once joined%c",
                    (unsigned long long)packets, (unsigned long long)words, (unsigned long long)left, 10);
    }
}
void rsx_process_index_ranges(rsx_state* state, const u8* src, u32 count) { index_ranges(state, NULL, src, count); }
/* The same with a range before the packet's, from the packet of one range that came just before it. */
void rsx_process_index_ranges_from(rsx_state* state, u32 head, const u8* src, u32 count) { index_ranges(state, &head, src, count); }

int rsx_process_method(rsx_state* state, u32 method, u32 data)
{
    if ((method == 0x1D70 || method == 0x1D74 || method == 0x1800) && g_rsx_sync_hook)
        g_rsx_sync_hook();
    if ((method == 0x17C8 || method == 0x17CC || method == 0x1800) && g_rsx_report_hook)
        g_rsx_report_hook(method, data);
    /* RSX_TRACE=<N>: trace the first N methods (bare "1" keeps the old 250).
     * The fixed 250 was spent entirely on boot-time setup, so the methods around
     * the first real draw -- exactly the ones worth seeing -- were never traced. */
    { static int _rt=-1; if(_rt<0){ const char* e=getenv("RSX_TRACE");
        _rt = e ? (atoi(e) > 1 ? atoi(e) : 250) : 0; }
      if(_rt){ static int _m=0; if(_m<_rt && ++_m) fprintf(stderr,"[rsxm] method=0x%04X data=0x%08X\n", method, data); } }
    /* The methods with a test of their own below go straight to it: the draw's was the sixtieth. The ranges, and what is not
     * listed, take the tests in order. */
    switch (method) {
    case NV4097_SET_VIEWPORT_HORIZONTAL: goto m_NV4097_SET_VIEWPORT_HORIZONTAL;
    case NV4097_SET_VIEWPORT_VERTICAL: goto m_NV4097_SET_VIEWPORT_VERTICAL;
    case NV4097_SET_COLOR_MASK: goto m_NV4097_SET_COLOR_MASK;
    case NV4097_SET_ALPHA_TEST_ENABLE: goto m_NV4097_SET_ALPHA_TEST_ENABLE;
    case NV4097_SET_ALPHA_FUNC: goto m_NV4097_SET_ALPHA_FUNC;
    case NV4097_SET_ALPHA_REF: goto m_NV4097_SET_ALPHA_REF;
    case NV4097_SET_COLOR_CLEAR_VALUE: goto m_NV4097_SET_COLOR_CLEAR_VALUE;
    case NV4097_SET_ZSTENCIL_CLEAR_VALUE: goto m_NV4097_SET_ZSTENCIL_CLEAR_VALUE;
    case NV4097_CLEAR_SURFACE: goto m_NV4097_CLEAR_SURFACE;
    case NV4097_SET_BLEND_ENABLE: goto m_NV4097_SET_BLEND_ENABLE;
    case NV4097_SET_BLEND_FUNC_SFACTOR: goto m_NV4097_SET_BLEND_FUNC_SFACTOR;
    case NV4097_SET_BLEND_FUNC_DFACTOR: goto m_NV4097_SET_BLEND_FUNC_DFACTOR;
    case NV4097_SET_BLEND_EQUATION: goto m_NV4097_SET_BLEND_EQUATION;
    case NV4097_SET_DEPTH_TEST_ENABLE: goto m_NV4097_SET_DEPTH_TEST_ENABLE;
    case NV4097_SET_DEPTH_FUNC: goto m_NV4097_SET_DEPTH_FUNC;
    case NV4097_SET_DEPTH_MASK: goto m_NV4097_SET_DEPTH_MASK;
    case NV4097_SET_STENCIL_TEST_ENABLE: goto m_NV4097_SET_STENCIL_TEST_ENABLE;
    case NV4097_SET_STENCIL_FUNC: goto m_NV4097_SET_STENCIL_FUNC;
    case NV4097_SET_STENCIL_FUNC_REF: goto m_NV4097_SET_STENCIL_FUNC_REF;
    case NV4097_SET_STENCIL_FUNC_MASK: goto m_NV4097_SET_STENCIL_FUNC_MASK;
    case NV4097_SET_STENCIL_OP_FAIL: goto m_NV4097_SET_STENCIL_OP_FAIL;
    case NV4097_SET_STENCIL_OP_ZFAIL: goto m_NV4097_SET_STENCIL_OP_ZFAIL;
    case NV4097_SET_STENCIL_OP_ZPASS: goto m_NV4097_SET_STENCIL_OP_ZPASS;
    case NV4097_SET_CULL_FACE_ENABLE: goto m_NV4097_SET_CULL_FACE_ENABLE;
    case NV4097_SET_CULL_FACE: goto m_NV4097_SET_CULL_FACE;
    case NV4097_SET_FRONT_FACE: goto m_NV4097_SET_FRONT_FACE;
    case NV4097_SET_ZMIN_MAX_CONTROL: goto m_NV4097_SET_ZMIN_MAX_CONTROL;
    case NV4097_SET_SHADER_PROGRAM: goto m_NV4097_SET_SHADER_PROGRAM;
    case NV4097_SET_TRANSFORM_PROGRAM_LOAD: goto m_NV4097_SET_TRANSFORM_PROGRAM_LOAD;
    case NV4097_SET_TRANSFORM_PROGRAM_START: goto m_NV4097_SET_TRANSFORM_PROGRAM_START;
    case NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK: goto m_NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK;
    case NV4097_SET_TRANSFORM_CONSTANT_LOAD: goto m_NV4097_SET_TRANSFORM_CONSTANT_LOAD;
    case NV4097_SET_VERTEX_ATTRIB_INPUT_MASK: goto m_NV4097_SET_VERTEX_ATTRIB_INPUT_MASK;
    case NV4097_SET_TRANSFORM_BRANCH_BITS: goto m_NV4097_SET_TRANSFORM_BRANCH_BITS;
    case NV4097_INVALIDATE_L2: goto m_NV4097_INVALIDATE_L2;
    case NV4097_SET_BEGIN_END: goto m_NV4097_SET_BEGIN_END;
    case NV4097_DRAW_ARRAYS: goto m_NV4097_DRAW_ARRAYS;
    case NV4097_SET_SHADER_CONTROL: goto m_NV4097_SET_SHADER_CONTROL;
    case NV4097_SET_RESTART_INDEX_ENABLE: goto m_NV4097_SET_RESTART_INDEX_ENABLE;
    case NV4097_SET_RESTART_INDEX: goto m_NV4097_SET_RESTART_INDEX;
    case NV4097_SET_INDEX_ARRAY_ADDRESS: goto m_NV4097_SET_INDEX_ARRAY_ADDRESS;
    case NV4097_SET_INDEX_ARRAY_DMA: goto m_NV4097_SET_INDEX_ARRAY_DMA;
    case NV4097_DRAW_INDEX_ARRAY: goto m_NV4097_DRAW_INDEX_ARRAY;
    case NV4097_SET_SCISSOR_HORIZONTAL: goto m_NV4097_SET_SCISSOR_HORIZONTAL;
    case NV4097_SET_SCISSOR_VERTICAL: goto m_NV4097_SET_SCISSOR_VERTICAL;
    case 0x0050: goto m_SET_REFERENCE;
    default: break;
    }
    /* Back-end write label / semaphore (cellGcmSetWriteBackEndLabel): the RSX
     * writes a value to a report/label the CPU polls for CPU<->RSX sync (double
     * buffering). Real hardware DOES this; without it the game's frame-fence
     * loop (func_0006E6E0 polling label 0x41 @ 0x03000410) spins forever and
     * never reaches render. NV4097_SET_SEMAPHORE_OFFSET(0x1D6C)=offset (index*0x10
     * into the GCM label window @0x03000000); NV4097_BACK_END_WRITE_SEMAPHORE_
     * RELEASE(0x1D70)=value. Also NV406E semaphore release (0x0010 offset/0x0014
     * value) for the sub-channel path. */
    /* NV4097_SET_FREQUENCY_DIVIDER_OPERATION: per-attribute modulo/divide mask
     * for the frequency divisor (instancing). Captured for read_vp_vertex. */
    if (method == 0x00001FC0) {
        if (state->frequency_divider_op != data) g_rsx_vattr_ver++;
        state->frequency_divider_op = data;
        return 0;
    }

    { static u32 s_sem_off = 0;
      if (method == 0x1D6C) { s_sem_off = data; return 0; }
      if (method == 0x1D70) {
        extern void vm_write32(uint32_t a, uint32_t v);
        /* The RSX back-end semaphore write swaps bytes 0<->2 of the value (hw
         * quirk); libgcm's cellGcmSetWriteBackEndLabel PRE-swaps to compensate
         * (SDK gcm_implementation_sub.h: "// swap byte 0 and 2"). Writing the
         * FIFO value verbatim left the label byte-swapped, so gcmutil's
         * cellGcmUtilFinish poll (label 255 == sLabelVal, starts at 1) compared
         * 0x00010000 != 1 and spun forever (gcm/cube sample hang after init).
         * Apply the same swap the hardware does so the pre-swap cancels out. */
        u32 val = (data & 0xff00ff00u) | ((data >> 16) & 0xffu) | ((data & 0xffu) << 16);
        vm_write32(VM_HLE_INJECT_BASE + (s_sem_off & 0x00FFFFFFu), val);
        RSX_MARK("backend_label", s_sem_off, val);
        { static u32 seen[64]; static int ns = 0; int k;   /* first write per label */
          for (k = 0; k < ns && seen[k] != s_sem_off; k++) {}
          if (k == ns && ns < 64) { seen[ns++] = s_sem_off;
              fprintf(stderr, "[RSX] first back-end label write: off=0x%X value=0x%08X\n", s_sem_off, val); } }
        /* GCM_LABEL_LOG=<hex off>: every back-end write to that label, raw and stored. */
        { static long lo = -2; static int ln = 0;
          if (lo == -2) { const char* e = getenv("GCM_LABEL_LOG"); lo = e ? (long)strtoul(e, 0, 16) : -1; }
          if (lo >= 0 && (u32)lo == s_sem_off && ln < 400 && ++ln)
              fprintf(stderr, "[labellog] off=0x%X raw=0x%08X stored=0x%08X\n", s_sem_off, data, val); }
        { static int _l=0; if(_l < 8 && ++_l) fprintf(stderr,"[RSX] label write @0x%08X = 0x%08X (sync fence, raw 0x%08X)\n", VM_HLE_INJECT_BASE+(s_sem_off&0xFFFFFF), val, data); }
        return 0;
      }
      if (method == 0x1D74) {
        extern void vm_write32(uint32_t a, uint32_t v);
        vm_write32(VM_HLE_INJECT_BASE + (s_sem_off & 0x00FFFFFFu), data);
        RSX_MARK("texture_label", s_sem_off, data);
        return 0;
      } }
    if ((method >= 0x200 && method <= 0x23C) ||
        (method >= 0x280 && method <= 0x28C) ||
        method == 0x18C || method == 0x194 || method == 0x1B4 || method == 0x1B8)
        return process_surface_method(state, method, data);

    /* Texture methods: 0x1A00..0x1A00 + 16*0x20 - 1 */
    if (method >= 0x1A00 && method < 0x1A00 + RSX_MAX_TEXTURES * 0x20)
        return process_texture_method(state, method, data);

    /* Texture CONTROL3: 0x1840..0x187C */
    if (method >= NV4097_SET_TEXTURE_CONTROL3 &&
        method < NV4097_SET_TEXTURE_CONTROL3 + RSX_MAX_TEXTURES * 4)
        return process_texture_control3(state, method, data);

    /* Vertex texture units: 0x0900..0x097C */
    if (method >= NV4097_SET_VERTEX_TEXTURE_OFFSET &&
        method < NV4097_SET_VERTEX_TEXTURE_OFFSET + RSX_MAX_VERTEX_TEXTURES * 0x20)
        return process_vertex_texture_method(state, method, data);

    /* Vertex attribute FORMAT: 0x1740..0x177C */
    if (method >= 0x1740 && method < 0x1740 + RSX_MAX_VERTEX_ATTRIBS * 4)
        return process_vertex_attrib_method(state, method, data);

    /* Vertex attribute OFFSET: 0x1680..0x16BC */
    if (method >= 0x1680 && method < 0x1680 + RSX_MAX_VERTEX_ATTRIBS * 4)
        return process_vertex_attrib_method(state, method, data);

    /* Viewport */
    /* Viewport transform: window = ndc*scale + offset. The z lane is the
     * GL->[0,1] depth remap (offset.z=0.5/scale.z=0.5); without honoring it,
     * GL-convention projections (SDK gcm samples) get their near-camera
     * geometry clipped by D3D's 0<=z<=w rule (gcm/cube: missing polygons). */
    if (method >= 0x0A20 && method < 0x0A30) {
        u32 f = data; float v; memcpy(&v, &f, 4);
        state->viewport_offset[(method - 0x0A20) >> 2] = v;
        return 0;
    }
    if (method >= 0x0A30 && method < 0x0A40) {
        u32 f = data; float v; memcpy(&v, &f, 4);
        state->viewport_scale[(method - 0x0A30) >> 2] = v;
        return 0;
    }

m_NV4097_SET_VIEWPORT_HORIZONTAL:
    if (method == NV4097_SET_VIEWPORT_HORIZONTAL) {
        state->viewport_x = data & 0xFFFF;
        state->viewport_w = (data >> 16) & 0xFFFF;
        state->viewport_dirty = 1;
        return 0;
    }
m_NV4097_SET_VIEWPORT_VERTICAL:
    if (method == NV4097_SET_VIEWPORT_VERTICAL) {
        state->viewport_y = data & 0xFFFF;
        state->viewport_h = (data >> 16) & 0xFFFF;
        state->viewport_dirty = 1;
        return 0;
    }

    /* Color mask */
m_NV4097_SET_COLOR_MASK:
    if (method == NV4097_SET_COLOR_MASK) {
        /* 0 or 1 in each byte; hardware ignores a write with other bits set
         * and keeps the old mask (rsx_dispatch.c says the same). */
        if (data & 0xFEFEFEFEu) return 0;
        state->color_mask = data;
        state->color_mask_dirty = 1;
        return 0;
    }

    /* Alpha test */
m_NV4097_SET_ALPHA_TEST_ENABLE:
    if (method == NV4097_SET_ALPHA_TEST_ENABLE) {
        state->alpha_test_enable = data ? 1 : 0;
        state->alpha_dirty = 1;
        return 0;
    }
m_NV4097_SET_ALPHA_FUNC:
    if (method == NV4097_SET_ALPHA_FUNC) {
        state->alpha_func = data;
        state->alpha_dirty = 1;
        return 0;
    }
m_NV4097_SET_ALPHA_REF:
    if (method == NV4097_SET_ALPHA_REF) {
        state->alpha_ref = data;
        state->alpha_dirty = 1;
        return 0;
    }

    /* Clear */
m_NV4097_SET_COLOR_CLEAR_VALUE:
    if (method == NV4097_SET_COLOR_CLEAR_VALUE) {
        state->color_clear_value = data;
        return 0;
    }
m_NV4097_SET_ZSTENCIL_CLEAR_VALUE:
    if (method == NV4097_SET_ZSTENCIL_CLEAR_VALUE) {
        state->zstencil_clear_value = data;
        return 0;
    }
m_NV4097_CLEAR_SURFACE:
    if (method == NV4097_CLEAR_SURFACE) {
        { static int _c=0; if (_c < 12 && ++_c) fprintf(stderr, "[RSX] CLEAR_SURFACE mask=0x%X color=0x%08X\n", data, state->color_clear_value); }
        if (s_backend && s_backend->clear) {
            float depth = (float)(state->zstencil_clear_value >> 8) / (float)0xFFFFFF;
            u8 stencil = state->zstencil_clear_value & 0xFF;
            s_backend->clear(s_backend->userdata, data,
                           state->color_clear_value, depth, stencil);
        }
        return 0;
    }

    /* Blend */
m_NV4097_SET_BLEND_ENABLE:
    if (method == NV4097_SET_BLEND_ENABLE) {
        state->blend_enable = data ? 1 : 0;
        state->blend_dirty = 1;
        return 0;
    }
m_NV4097_SET_BLEND_FUNC_SFACTOR:
    if (method == NV4097_SET_BLEND_FUNC_SFACTOR) {
        state->blend_sfactor = data;
        state->blend_dirty = 1;
        return 0;
    }
m_NV4097_SET_BLEND_FUNC_DFACTOR:
    if (method == NV4097_SET_BLEND_FUNC_DFACTOR) {
        state->blend_dfactor = data;
        state->blend_dirty = 1;
        return 0;
    }
m_NV4097_SET_BLEND_EQUATION:
    if (method == NV4097_SET_BLEND_EQUATION) {
        state->blend_equation = data;
        state->blend_dirty = 1;
        return 0;
    }

    /* Depth */
m_NV4097_SET_DEPTH_TEST_ENABLE:
    if (method == NV4097_SET_DEPTH_TEST_ENABLE) {
        state->depth_test_enable = data ? 1 : 0;
        state->depth_dirty = 1;
        return 0;
    }
m_NV4097_SET_DEPTH_FUNC:
    if (method == NV4097_SET_DEPTH_FUNC) {
        state->depth_func = data;
        state->depth_dirty = 1;
        return 0;
    }
m_NV4097_SET_DEPTH_MASK:
    if (method == NV4097_SET_DEPTH_MASK) {
        state->depth_mask = data ? 1 : 0;
        state->depth_dirty = 1;
        return 0;
    }

    /* Stencil */
m_NV4097_SET_STENCIL_TEST_ENABLE:
    if (method == NV4097_SET_STENCIL_TEST_ENABLE) {
        state->stencil_test_enable = data ? 1 : 0;
        state->stencil_dirty = 1;
        return 0;
    }
m_NV4097_SET_STENCIL_FUNC:
    if (method == NV4097_SET_STENCIL_FUNC) {
        state->stencil_func = data;
        state->stencil_dirty = 1;
        return 0;
    }
m_NV4097_SET_STENCIL_FUNC_REF:
    if (method == NV4097_SET_STENCIL_FUNC_REF) {
        state->stencil_ref = data;
        state->stencil_dirty = 1;
        return 0;
    }
m_NV4097_SET_STENCIL_FUNC_MASK:
    if (method == NV4097_SET_STENCIL_FUNC_MASK) {
        state->stencil_mask = data;
        state->stencil_dirty = 1;
        return 0;
    }
m_NV4097_SET_STENCIL_OP_FAIL:
    if (method == NV4097_SET_STENCIL_OP_FAIL) {
        state->stencil_op_fail = data;
        state->stencil_dirty = 1;
        return 0;
    }
m_NV4097_SET_STENCIL_OP_ZFAIL:
    if (method == NV4097_SET_STENCIL_OP_ZFAIL) {
        state->stencil_op_zfail = data;
        state->stencil_dirty = 1;
        return 0;
    }
m_NV4097_SET_STENCIL_OP_ZPASS:
    if (method == NV4097_SET_STENCIL_OP_ZPASS) {
        state->stencil_op_zpass = data;
        state->stencil_dirty = 1;
        return 0;
    }

    /* Culling */
m_NV4097_SET_CULL_FACE_ENABLE:
    if (method == NV4097_SET_CULL_FACE_ENABLE) {
        state->cull_face_enable = data ? 1 : 0;
        return 0;
    }
m_NV4097_SET_CULL_FACE:
    if (method == NV4097_SET_CULL_FACE) {
        state->cull_face = data;
        return 0;
    }
m_NV4097_SET_FRONT_FACE:
    if (method == NV4097_SET_FRONT_FACE) {
        state->front_face = data;
        return 0;
    }
m_NV4097_SET_ZMIN_MAX_CONTROL:
    if (method == NV4097_SET_ZMIN_MAX_CONTROL) {
        state->zminmax_control = data;
        return 0;
    }

    /* Shader programs */
m_NV4097_SET_SHADER_PROGRAM:
    if (method == NV4097_SET_SHADER_PROGRAM) {
        /*
         * Fragment program address register:
         *   [1:0]  location (0 = local, 1 = main)
         *   [31:2] offset (4-byte aligned)
         */
        state->shader_program = data;
        state->fragment_program_addr = data & ~0x3u;
        state->shader_dirty = 1;
        return 0;
    }
m_NV4097_SET_TRANSFORM_PROGRAM_LOAD:
    if (method == NV4097_SET_TRANSFORM_PROGRAM_LOAD) {
        /* Vertex program load slot — instruction index (each = 16 bytes).
         * Following NV4097_SET_TRANSFORM_PROGRAM words fill from here. */
        state->transform_program_load = data;
        state->vp_ucode_write = data * 16;
        state->shader_dirty = 1;
        return 0;
    }

m_NV4097_SET_TRANSFORM_PROGRAM_START:
    if (method == NV4097_SET_TRANSFORM_PROGRAM_START) {
        if (state->transform_program_start != data) state->vp_dirty = 1;
        state->transform_program_start = data;
        state->shader_dirty = 1;
        return 0;
    }

    /* NV4097_SET_TRANSFORM_PROGRAM[0..31] — a run of 32-bit vertex-program
     * microcode words appended at the current write cursor. Capture them so the
     * backend can decompile the real VP (4 words = one NV40 instruction). */
    if (method >= NV4097_SET_TRANSFORM_PROGRAM &&
        method <  NV4097_SET_TRANSFORM_PROGRAM + 32 * 4) {
        u32 w = state->vp_ucode_write;
        if (w + 4 <= sizeof(state->vp_ucode)) {
            u32 old;
            memcpy(&old, &state->vp_ucode[w], 4);
            const int chg = old != data || w + 4 > state->vp_ucode_bytes || !rsx_vp_ucode_cmp();
            /* data is host-endian already; store as little-endian bytes. */
            state->vp_ucode[w+0] = (u8)(data);
            state->vp_ucode[w+1] = (u8)(data >> 8);
            state->vp_ucode[w+2] = (u8)(data >> 16);
            state->vp_ucode[w+3] = (u8)(data >> 24);
            state->vp_ucode_write = w + 4;
            if (w + 4 > state->vp_ucode_bytes) state->vp_ucode_bytes = w + 4;
            state->vp_dirty = 1;
            if (chg) g_rsx_vp_ucode_ver++;
        }
        return 0;
    }
m_NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK:
    if (method == NV4097_SET_VERTEX_ATTRIB_OUTPUT_MASK) {
        state->vertex_attrib_output_mask = data;
        return 0;
    }
    /* NV4097_SET_VERTEX_DATA4F_M (0x1C00): the constant/"current" value for each
     * vertex attribute, 16 attributes x 4 floats. The hardware feeds this to
     * every vertex when the attribute's ARRAY is disabled -- it is not zero.
     *
     * Rubber Ducky leaves attribute 3 (diffuse colour) disabled and sets it here
     * instead; its duck shader computes (lighting * col0) * texture + spec, so a
     * zero col0 multiplies the texture away and the ducks rendered as a dim grey
     * specular term only -- present in the framebuffer, invisible on screen.
     * SET_VERTEX_DATA2F/4UB/2S/4S are the other encodings of the same register
     * file; add them if a title needs them. */
    if (method >= 0x1C00u && method < 0x1C00u + RSX_MAX_VERTEX_ATTRIBS * 16u) {
        u32 idx  = (method - 0x1C00u) >> 4;         /* attribute */
        u32 lane = ((method - 0x1C00u) >> 2) & 3;   /* x/y/z/w   */
        float f; memcpy(&f, &data, 4);
        { u32 was; memcpy(&was, &state->vertex_data4f[idx][lane], 4);
          if (was != data) g_rsx_vattr_ver++; }
        state->vertex_data4f[idx][lane] = f;
        { static int _d = -1; PS3_KNOB(_d, getenv("VDATA_DBG") ? 1 : 0);
          static int _n = 0;
          if (_d && _n < 400) { _n++;
            fprintf(stderr, "[VDATA4F] attr=%u lane=%u = %.4f%c", idx, lane, f, 10); } }
        return 0;
    }

m_NV4097_SET_TRANSFORM_CONSTANT_LOAD:
    if (method == NV4097_SET_TRANSFORM_CONSTANT_LOAD) {
        { static int _n=0, _e=-1; PS3_KNOB(_e, getenv("LOAD_DBG") ? 1 : 0); if (_e && _n < 200 && ++_n)
            fprintf(stderr, "[LOAD] transform_constant_load = %u\n", data); }
        state->transform_constant_load = data;
        return 0;
    }

    /* Registers that sit right after the 32-dword constant window. Taken as
     * constants c(load+8..15) they overwrite whatever was uploaded there. */
m_NV4097_SET_VERTEX_ATTRIB_INPUT_MASK:
    if (method == NV4097_SET_VERTEX_ATTRIB_INPUT_MASK) {
        state->vertex_attrib_input_mask = data;
        return 0;
    }
m_NV4097_SET_TRANSFORM_BRANCH_BITS:
    if (method == NV4097_SET_TRANSFORM_BRANCH_BITS) {
        state->transform_branch_bits = data;
        return 0;
    }
m_NV4097_INVALIDATE_L2:
    if (method == NV4097_INVALIDATE_L2) {
        /* Post-transform/L2 cache invalidate: the host keeps no such cache,
         * nothing to drop. */
        return 0;
    }

    /* NV4097_SET_TRANSFORM_CONSTANT[0..31] — up to 32 dwords (8 vec4s) per
     * command, 0x1F00..0x1F7C. Each register slot writes to a lane of one
     * vertex constant vec4: vec_index = LOAD + (reg_offset/4), lane = reg_offset%4.
     * The data arrives as a host-endian u32; reinterpret the bits as float
     * because the game's intent is "these 32 bits are a float". The hardware
     * does NOT auto-advance LOAD between commands — games re-issue
     * SET_TRANSFORM_CONSTANT_LOAD before each block. */
    if (method >= NV4097_SET_TRANSFORM_CONSTANT &&
        method <  NV4097_SET_TRANSFORM_CONSTANT + NV4097_SET_TRANSFORM_CONSTANT_DWORDS * 4) {
        u32 reg_offset = (method - NV4097_SET_TRANSFORM_CONSTANT) / 4;
        u32 slot = state->transform_constant_load + (reg_offset >> 2);
        u32 lane = reg_offset & 3;
        if (slot < RSX_MAX_VERTEX_CONSTANTS) {
            float f;
            memcpy(&f, &data, 4);
            { static int _en=-1; if(_en<0){const char*e=getenv("TCONST_DBG");_en=e?1:0;}
              static int _n=0;
              static int _max=-1; if(_max<0){const char*m=getenv("TCONST_MAX");_max=m?atoi(m):64;}
              int _hit = _en && (getenv("TCONST_ALL") ? (_n<_max) : (slot>=12 && slot<=30 && _n<400));
              if(_hit){ _n++; fprintf(stderr,"[TCONST] load=%u slot=%u lane=%u = %.4f\n", state->transform_constant_load, slot, lane, f); } }
            u32 old;
            memcpy(&old, &state->vertex_constants[slot][lane], 4);
            const int same = old == data && rsx_vconst_cmp();
            state->vertex_constants[slot][lane] = f;
            if (!same) state->vertex_constants_gen++;
            { static int _sq=0, _e=-1; PS3_KNOB(_e, getenv("SEQ_DBG") ? 1 : 0); if (_e && slot==256 && lane==0 && _sq < 500 && ++_sq)
                fprintf(stderr, "[SEQ] upload c256.x=%.4f (load=%u)\n", f, state->transform_constant_load); }
            if (same) return 0;
            if (!state->vertex_constants_dirty) {
                state->vertex_constants_lo = slot;
                state->vertex_constants_hi = slot;
                state->vertex_constants_dirty = 1;
            } else {
                if (slot < state->vertex_constants_lo) state->vertex_constants_lo = slot;
                if (slot > state->vertex_constants_hi) state->vertex_constants_hi = slot;
            }
        }
        return 0;
    }

    /* Draw */
m_NV4097_SET_BEGIN_END:
    if (method == NV4097_SET_BEGIN_END) {
        if (data != 0) {
            state->primitive_type = data;
            state->in_begin_end = 1;
            state->begin_epoch++;

            /* Flush dirty state to backend before drawing */
            if (s_backend) {
                if (state->surface_dirty && s_backend->set_render_target)
                    s_backend->set_render_target(s_backend->userdata, state);
                if (state->viewport_dirty && s_backend->set_viewport)
                    s_backend->set_viewport(s_backend->userdata, state);
                if (state->blend_dirty && s_backend->set_blend)
                    s_backend->set_blend(s_backend->userdata, state);
                if ((state->depth_dirty || state->stencil_dirty) && s_backend->set_depth_stencil)
                    s_backend->set_depth_stencil(s_backend->userdata, state);
                if (state->color_mask_dirty && s_backend->set_color_mask)
                    s_backend->set_color_mask(s_backend->userdata, state);
                if (state->alpha_dirty && s_backend->set_alpha_test)
                    s_backend->set_alpha_test(s_backend->userdata, state);
                if (state->shader_dirty && s_backend->set_shader)
                    s_backend->set_shader(s_backend->userdata, state);
                if (state->vertex_dirty && s_backend->set_vertex_attribs)
                    s_backend->set_vertex_attribs(s_backend->userdata, state);

                /* Bind dirty textures */
                if (state->texture_dirty && s_backend->bind_texture) {
                    for (u32 i = 0; i < RSX_MAX_TEXTURES; i++) {
                        if (state->textures[i].dirty) {
                            s_backend->bind_texture(s_backend->userdata, i, &state->textures[i]);
                            state->textures[i].dirty = 0;
                        }
                    }
                }

                state->surface_dirty = 0;
                state->viewport_dirty = 0;
                state->blend_dirty = 0;
                state->depth_dirty = 0;
                state->stencil_dirty = 0;
                state->color_mask_dirty = 0;
                state->alpha_dirty = 0;
                state->shader_dirty = 0;
                state->vertex_dirty = 0;
                state->texture_dirty = 0;
            }
        } else {
            state->in_begin_end = 0;
        }
        return 0;
    }

m_NV4097_DRAW_ARRAYS:
    if (method == NV4097_DRAW_ARRAYS) {
        u32 first = data & 0xFFFFFF;
        u32 count = ((data >> 24) & 0xFF) + 1;
        { static int _d=0; if (_d < 32 && ++_d) fprintf(stderr, "[RSX] DRAW_ARRAYS prim=%u first=%u count=%u\n", state->primitive_type, first, count); }
        { static int _sq=0, _e=-1; PS3_KNOB(_e, getenv("SEQ_DBG") ? 1 : 0); if (_e && _sq < 500 && ++_sq)
            fprintf(stderr, "[SEQ] DRAW surf0=0x%X c256.x=%.4f c257.y=%.4f\n",
                    state->surface_color_offset[0], state->vertex_constants[256][0],
                    state->vertex_constants[257][1]); }
        /* MVPDBG: dump every non-zero vertex-constant slot the FIRST time a
         * G-buffer draw (surf0=0xCC0000) is dispatched -- the true MVP the GPU
         * will use, read live (no snapshot/parity indirection). */
        static int s_mvp = -1; PS3_KNOB(s_mvp, getenv("MVPDBG") ? 1 : 0);
        if (s_mvp && state->surface_color_offset[0] == 0xCC0000) {
            static int _once = 0;
            if (!_once) { _once = 1;
                for (int s = 0; s < RSX_MAX_VERTEX_CONSTANTS; s++) {
                    float* v = state->vertex_constants[s];
                    if (v[0]||v[1]||v[2]||v[3])
                        fprintf(stderr, "[MVP] c[%3d] = %10.4f %10.4f %10.4f %10.4f\n",
                                s, v[0], v[1], v[2], v[3]);
                }
            }
        }
        ps3_ms("rsx:draw_arrays");
        if (s_backend && s_backend->draw_arrays)
            s_backend->draw_arrays(s_backend->userdata, state->primitive_type, first, count);
        return 0;
    }

m_NV4097_SET_SHADER_CONTROL:
    if (method == NV4097_SET_SHADER_CONTROL) {
        { static int _sc=0; if (_sc < 12 && ++_sc && getenv("RTT_DUMP"))
            fprintf(stderr, "[RSXSC] shader_control=0x%X\n", data); }
        state->shader_control = data;
        state->shader_dirty = 1;
        return 0;
    }
m_NV4097_SET_RESTART_INDEX_ENABLE:
    if (method == NV4097_SET_RESTART_INDEX_ENABLE) {
        state->restart_index_enable = data & 1u;
        return 0;
    }
m_NV4097_SET_RESTART_INDEX:
    if (method == NV4097_SET_RESTART_INDEX) {
        state->restart_index = data;
        return 0;
    }
m_NV4097_SET_INDEX_ARRAY_ADDRESS:
    if (method == NV4097_SET_INDEX_ARRAY_ADDRESS) {
        state->index_array_offset = data;
        return 0;
    }
m_NV4097_SET_INDEX_ARRAY_DMA:
    if (method == NV4097_SET_INDEX_ARRAY_DMA) {
        state->index_array_dma = data;
        return 0;
    }
m_NV4097_DRAW_INDEX_ARRAY:
    if (method == NV4097_DRAW_INDEX_ARRAY) {
        /* [23:0] first index, [31:24] count-1 (same packing as DRAW_ARRAYS). */
        u32 first = data & 0xFFFFFF;
        u32 count = ((data >> 24) & 0xFF) + 1;
        { static int _d=0; if (_d < 8 && ++_d) fprintf(stderr, "[RSX] DRAW_INDEX_ARRAY prim=%u first=%u count=%u idxoff=0x%X dma=0x%X\n", state->primitive_type, first, count, state->index_array_offset, state->index_array_dma); }
        ps3_ms("rsx:draw_indexed");
        if (s_backend && s_backend->draw_indexed)
            s_backend->draw_indexed(s_backend->userdata, state->primitive_type,
                                    first, count);
        return 0;
    }

    /* Scissor */
m_NV4097_SET_SCISSOR_HORIZONTAL:
    if (method == NV4097_SET_SCISSOR_HORIZONTAL) {
        state->scissor_x = data & 0xFFFF;
        state->scissor_w = (data >> 16) & 0xFFFF;
        return 0;
    }
m_NV4097_SET_SCISSOR_VERTICAL:
    if (method == NV4097_SET_SCISSOR_VERTICAL) {
        state->scissor_y = data & 0xFFFF;
        state->scissor_h = (data >> 16) & 0xFFFF;
        return 0;
    }

    /* NV406E_SET_REFERENCE (0x0050): the title writes a reference value it then
     * spins on (cellGcmFinish / cellGcmSetWaitLabel). Record the latest so the
     * GCM control register can report completion back to the guest and unblock
     * the spin. Class 0 (software) method, no subchannel state needed here. */
m_SET_REFERENCE:
    if (method == 0x0050) {
        g_rsx_last_reference = data;
        return 0;
    }

    /* GCM_FLIP_HEAD (0xE920/0xE924): immediate display flip from the FIFO.
     * The draw engine handles the actual present; suppress the unknown log. */
    if (method == 0xE920 || method == 0xE924) return 0;

    /* Unrecognized method -- log in debug builds */
#ifndef NDEBUG
    static int s_unknown_count = 0;
    if (s_unknown_count < 50) {
        printf("[RSX] unknown method 0x%04X = 0x%08X\n", method, data);
        s_unknown_count++;
    }
#endif

    return -1;
}

/* A packet of 3D words, big-endian at p, as rsx_process_method takes them one at a time: `step` 4 when the method moves
 * on with each word, 0 when it stays. The registers that are only kept (texture units, vertex arrays), most of a
 * frame's words outside the bulk uploads, go straight to their place; the others through rsx_process_method. */
void rsx_process_packet(rsx_state* state, u32 method, u32 step, const u8* p, u32 count)
{
    for (u32 i = 0; i < count; i++, method += step, p += 4) {
        u32 data;
        memcpy(&data, p, 4);
        data = __builtin_bswap32(data);
        if (method - NV4097_SET_TEXTURE_OFFSET < RSX_MAX_TEXTURES * 0x20u) process_texture_method(state, method, data);
        else if (method - NV4097_SET_VERTEX_DATA_ARRAY_OFFSET < RSX_MAX_VERTEX_ATTRIBS * 4u ||
                 method - NV4097_SET_VERTEX_DATA_ARRAY_FORMAT < RSX_MAX_VERTEX_ATTRIBS * 4u)
            process_vertex_attrib_method(state, method, data);
        else if (method - NV4097_SET_TEXTURE_CONTROL3 < RSX_MAX_TEXTURES * 4u) process_texture_control3(state, method, data);
        else rsx_process_method(state, method, data);
    }
}

/* ---------------------------------------------------------------------------
 * Command buffer parsing
 * -----------------------------------------------------------------------*/

int rsx_process_command_buffer(rsx_state* state, const u32* buf, u32 size)
{
    int methods_processed = 0;
    u32 pos = 0;
    u32 count = size / 4; /* size in dwords */

    { static int _c=0; if (count && _c < 16 && ++_c) fprintf(stderr, "[RSX] process_cmd_buffer words=%u first_hdr=0x%08X\n", count, buf[0]); }
    while (pos < count) {
        u32 header = buf[pos++];
        u32 type = (header >> 29) & 0x7;

        if (type == 0 || type == 2) {
            /* Increasing or non-increasing method */
            u32 method = (header >> 2) & 0x7FF;
            method <<= 2; /* method addresses are dword-aligned */
            u32 num_data = (header >> 18) & 0x7FF;
            int increasing = (type == 0);

            for (u32 i = 0; i < num_data && pos < count; i++) {
                u32 data = buf[pos++];
                u32 m = increasing ? (method + i * 4) : method;
                rsx_process_method(state, m, data);
                methods_processed++;
            }
        } else if (type == 1) {
            /* Jump — change command buffer read position */
            /* In recomp context, this is handled by the caller */
            break;
        } else {
            /* Unknown type, skip */
            break;
        }
    }

    return methods_processed;
}

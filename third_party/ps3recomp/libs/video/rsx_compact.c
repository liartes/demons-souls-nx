/*
 * ps3recomp - RSX_COMPACT, commands of our own in the title's command list (rsx_commands.h)
 *
 * In a file of their own: functions put between those of rsx_commands.c would take their profile (PGO) from them.
 */
#include "rsx_commands.h"
#include "ps3emu/milestone.h"
#include "rsx_compact_inc.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* The programs, each kept as it was when it was sent: found by address and size, compared whole, never changed or
 * freed. A program whose bytes changed gets a new number. */
#define COMPACT_PROGRAMS 4096u
typedef struct { u32 ea, size, next; u8 code[]; } compact_program;
static compact_program* _Atomic s_cprog[COMPACT_PROGRAMS + 1];
static u32 s_cprog_n, s_cprog_head[1024];
static pthread_mutex_t s_cprog_lock = PTHREAD_MUTEX_INITIALIZER;

u32 rsx_compact_program(u32 ea, const u8* src, u32 size)
{
    if (!size || (size & 15u) || size > 512u * 16u) return 0;
    const u32 h = ((ea >> 4) ^ (ea >> 14)) & 1023u;
    pthread_mutex_lock(&s_cprog_lock);
    u32 id = s_cprog_head[h];
    for (; id; ) {
        const compact_program* const c = atomic_load_explicit(&s_cprog[id], memory_order_relaxed);
        if (c->ea == ea && c->size == size && !memcmp(c->code, src, size)) break;
        id = c->next;
    }
    if (!id && s_cprog_n < COMPACT_PROGRAMS) {
        compact_program* const c = malloc(sizeof *c + size);
        if (c) {
            c->ea = ea; c->size = size; c->next = s_cprog_head[h];
            memcpy(c->code, src, size);
            id = ++s_cprog_n;
            atomic_store_explicit(&s_cprog[id], c, memory_order_release);
            s_cprog_head[h] = id;
        }
    }
    pthread_mutex_unlock(&s_cprog_lock);
    return id;
}

static inline u32 cword(const u8* p, u32 i) { u32 w; memcpy(&w, p + 4u * i, 4); return __builtin_bswap32(w); }

/* The ranges a title's code makes of a draw: `head` indices first, then 256 at a time. */
static inline u32 crange(u32 head, u32 first, u32 all)
{
    const u32 n = !first && head ? head : all - first < 256u ? all - first : 256u;
    return n;
}

void rsx_compact_expand(u32 kind, const u8* p, u32 words, void (*f)(void* u, u32 method, u32 data), void* u)
{
    if (kind == RSX_COMPACT_VP && words == 3u) {
        const u32 id = cword(p, 0);
        const compact_program* const c = id && id <= COMPACT_PROGRAMS ? atomic_load_explicit(&s_cprog[id], memory_order_acquire) : NULL;
        if (!c) return;
        f(u, NV4097_SET_TRANSFORM_PROGRAM_LOAD, cword(p, 1));
        f(u, NV4097_SET_TRANSFORM_PROGRAM_START, cword(p, 2));
        for (u32 i = 0; i < c->size / 4u; i++) f(u, NV4097_SET_TRANSFORM_PROGRAM + 4u * (i & 31u), cword(c->code, i));
    } else if (kind == RSX_COMPACT_DRAW && words >= 6u) {
        const u32 m = cword(p, 0);
        u32 k = 1;
        for (u32 b = m >> 16; b; b &= b - 1u) f(u, NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 4u * (u32)__builtin_ctz(b), cword(p, k++));
        for (u32 b = m & 0xFFFFu; b; b &= b - 1u) f(u, NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 4u * (u32)__builtin_ctz(b), cword(p, k++));
        if (k + 5u != words) return;
        f(u, NV4097_SET_INDEX_ARRAY_ADDRESS, cword(p, k));
        f(u, NV4097_SET_INDEX_ARRAY_DMA, cword(p, k + 1u));
        f(u, NV4097_SET_BEGIN_END, cword(p, k + 2u));
        const u32 head = cword(p, k + 3u), all = cword(p, k + 4u);
        for (u32 at = 0, n; at < all; at += n) { n = crange(head, at, all); f(u, NV4097_DRAW_INDEX_ARRAY, at | (n - 1u) << 24); }
        f(u, NV4097_SET_BEGIN_END, 0);
    } else rsx_compact_expand_more(kind, p, words, f, u);
}

static void compact_word(void* u, u32 method, u32 data) { rsx_process_method((rsx_state*)u, method, data); }

void rsx_compact_run(rsx_state* state, u32 kind, const u8* p, u32 words)
{
    if (kind == RSX_COMPACT_VP && words == 3u) {
        const u32 id = cword(p, 0);
        const compact_program* const c = id && id <= COMPACT_PROGRAMS ? atomic_load_explicit(&s_cprog[id], memory_order_acquire) : NULL;
        if (!c) return;
        rsx_process_method(state, NV4097_SET_TRANSFORM_PROGRAM_LOAD, cword(p, 1));
        rsx_process_method(state, NV4097_SET_TRANSFORM_PROGRAM_START, cword(p, 2));
        for (u32 at = 0; at < c->size; at += 128u) {
            const u32 n = (c->size - at < 128u ? c->size - at : 128u) / 4u;
            for (u32 i = rsx_process_method_run(state, NV4097_SET_TRANSFORM_PROGRAM, c->code + at, n); i < n; i++)
                rsx_process_method(state, NV4097_SET_TRANSFORM_PROGRAM + 4u * i, cword(c->code + at, i));
        }
        return;
    }
    if (kind != RSX_COMPACT_DRAW || words < 6u) return;
    rsx_backend* const back = rsx_get_backend();
    if (!back || !back->draw_indexed || !g_rsx_range_join) { rsx_compact_expand(kind, p, words, compact_word, state); return; }
    const u32 m = cword(p, 0);
    if (1u + (u32)__builtin_popcount(m) + 5u != words) return;
    u32 k = 1;
    for (u32 b = m >> 16; b; b &= b - 1u) rsx_process_method(state, NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 4u * (u32)__builtin_ctz(b), cword(p, k++));
    for (u32 b = m & 0xFFFFu; b; b &= b - 1u) rsx_process_method(state, NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 4u * (u32)__builtin_ctz(b), cword(p, k++));
    state->index_array_offset = cword(p, k);
    state->index_array_dma = cword(p, k + 1u);
    rsx_process_method(state, NV4097_SET_BEGIN_END, cword(p, k + 2u));
    const u32 head = cword(p, k + 3u), all = cword(p, k + 4u), prim = state->primitive_type;
    const u32 most = prim == RSX_PRIMITIVE_TRIANGLES || prim == RSX_PRIMITIVE_TRIANGLE_STRIP ||
                     prim == RSX_PRIMITIVE_TRIANGLE_FAN ? g_rsx_range_join : 0;
    ps3_ms("rsx:draw_indexed");
    for (u32 at = 0; at < all; ) {      /* as index_ranges joins them */
        u32 n = crange(head, at, all);
        for (u32 r; at + n < all && n + (r = crange(head, at + n, all)) <= most; ) n += r;
        back->draw_indexed(back->userdata, prim, at, n);
        at += n;
    }
    rsx_process_method(state, NV4097_SET_BEGIN_END, 0);
}

/* ---- the constants (at the end: the functions above keep their lines, and so their profile) ---- */
void rsx_compact_expand_more(u32 kind, const u8* p, u32 words, void (*f)(void* u, u32 method, u32 data), void* u)
{
    if (kind == RSX_COMPACT_FPK) {
        for (u32 i = 0; i + 5u <= words; i += 5u) {
            const u32 at = cword(p, i);
            f(u, 0x6188u, 0xFEED0000u);
            f(u, 0x630Cu, at & ~63u);
            f(u, 0x6300u, 11u); f(u, 0x6304u, 0x10001000u);
            f(u, 0xA304u, (at & 63u) >> 2); f(u, 0xA308u, 0x10004u); f(u, 0xA30Cu, 0x10004u);
            for (u32 k = 0; k < 4u; k++) f(u, 0xA400u + 4u * k, cword(p, i + 1u + k));
        }
    } else if (kind == RSX_COMPACT_VC && words > 1u) {
        const u32 first = cword(p, 0);
        for (u32 i = 0; i < words - 1u; i++) {
            if (!(i & 31u)) f(u, NV4097_SET_TRANSFORM_CONSTANT_LOAD, first + (i >> 2));
            f(u, NV4097_SET_TRANSFORM_CONSTANT + 4u * (i & 31u), cword(p, 1u + i));
        }
    }
}

/* RSX_COMPACT_VC: what rsx_process_method_run does of the same constants eight at a time, in one go. */
void rsx_compact_constants(rsx_state* state, const u8* p, u32 words)
{
    static int cmp = 1;
    PS3_KNOB(cmp, ps3_env_int("RSX_VCONST_CMP", 1) != 0);       /* (as rsx_vconst_cmp) */
    if (words < 5u) return;
    const u32 first = cword(p, 0), n = (words - 1u) / 4u;
    state->transform_constant_load = first + ((n - 1u) & ~7u);
    u32 gen = 0, lo = ~0u, hi = 0;
    p += 4;
    for (u32 k = 0; k < n; k++, p += 16) {
        const u32 slot = first + k;
        if (slot >= RSX_MAX_VERTEX_CONSTANTS) break;
        u8* const to = (u8*)state->vertex_constants[slot];
#if defined(__aarch64__)
        const uint8x16_t v = vrev32q_u8(vld1q_u8(p));
        const u32 same = 0u - vaddvq_u32(vceqq_u32(vreinterpretq_u32_u8(v), vreinterpretq_u32_u8(vld1q_u8(to))));
        if (same == 4u && cmp) continue;
        vst1q_u8(to, v);
#else
        u32 v[4], old[4], same = 0;
        memcpy(old, to, 16);
        for (u32 j = 0; j < 4u; j++) { v[j] = cword(p, j); same += v[j] == old[j]; }
        if (same == 4u && cmp) continue;
        memcpy(to, v, 16);
#endif
        gen += cmp ? 4u - same : 4u;
        if (lo == ~0u) lo = slot;
        hi = slot;
    }
    state->vertex_constants_gen += gen;
    if (lo == ~0u) return;
    if (!state->vertex_constants_dirty) {
        state->vertex_constants_lo = lo;
        state->vertex_constants_hi = hi;
        state->vertex_constants_dirty = 1;
    } else {
        if (lo < state->vertex_constants_lo) state->vertex_constants_lo = lo;
        if (hi > state->vertex_constants_hi) state->vertex_constants_hi = hi;
    }
}

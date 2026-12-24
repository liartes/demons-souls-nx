/*
 * ps3recomp - native blocks for Demon's Souls' SPU image 5 (FX ClusterDraw)
 * (spu_lifter.py --native-block ADDR-END=SYMBOL; see spu_ring_hook.c for the
 * contract: return 1 having done the work of the instructions from ADDR up to
 * END, with every register and local-store byte as they leave them, or 0 to
 * run them lifted).
 *
 * Region 0x7DF8 is a third of the image's time (Palace, profile k7), most of
 * it in a loop over the cluster's elements (0x81AC). Its blocks here:
 *  - 0x8BC0-0x913C (exits 0x9780, 0x9734; 0x8C98 alone was 41 % of the
 *    region): squares a quaternion-like vector, builds a rotation in doubles
 *    (fesd / dfm / dfa / frds), transforms it by a 4x4 matrix (brsl 0x5D40, a
 *    leaf), and puts 43 words, one at a time (lq, cwd, shufb, stq), into the
 *    element's 176-byte record at r84 and into two others;
 *  - 0x89F8-0x8B2C (exit 0x8B48; 9 %): colour bytes (cfltu, cbd) and the
 *    setup of the call to 0x7440.
 * Region 0xE008 (12 % of the image), a loop through region 0xBFE8 (0xC4E4):
 *  - 0xE230-0xF064, about 900 instructions without a branch after the call
 *    to 0x7B80, most of the region (blocks E424 30 %, EEE4, EC44, EA3C...);
 *  - 0xE1D0-0xE22C, the setup of that call (E1F8 13 %).
 *
 * Function 0x7440 (--native-hook), an animated value at a time, called two to six
 * times an element: see fx_curve. Written by hand. The image after it
 * (spu_0005_at_0179CD00) has the same one (0x7A10) and its twin for a vector
 * (0x7390).
 *
 * A block returns 1 at its end, 2 and up when it left by a branch to an exit
 * (spu_lifter.py --native-block ADDR-END=SYMBOL@EXIT...).
 *
 * The blocks' bodies are generated from the lifted code by tools/spu_block_gen.py
 * at build time (build/spu_gen/spu_fx_gen.inc; the lifted code is not in the
 * repository): the same helper calls, with the registers in locals, the
 * values nothing reads left out, the call in line, and each word put as a
 * 4-byte store (see the tool for when).
 *
 * SPU_NATIVE_FX (live): 1 (default) the native block; 0 the lifted code;
 * 2 checks them: every SPU_NATIVE_FX_EVERY-th time (default 64) a block also
 * runs in the SPU interpreter on a copy of the context and its local store,
 * up to its end or the exit it took, and the registers, the local store and
 * the exit are compared ([spu-fx] lines). A mismatch turns the blocks off for
 * the session. SPU_NATIVE_FX_MASK (default all): 1 block 0x8BC0, 2 block 0x89F8,
 * 4 block 0xE230, 8 block 0xE1D0, 16 function 0x7440, 32 0x7A10, 64 0x7390, 128 0x7B80 (checked against
 * the lifted code).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_interp.h"

extern volatile int   g_spu_goto_slow;
extern volatile int   g_yz_lockstep_on;
extern void* volatile g_pm_flow_ctx;
extern _Thread_local uint32_t g_spu_interp_stop_also[3];

/* Local store access on ls (ctx->ls): a quadword, its words from big endian. */
static inline u128 fx_lq(const uint8_t* ls, uint32_t a)
{
    const uint8_t* p = ls + (a & SPU_LS_MASK & ~0xFu);
    u128 v;
#if defined(__aarch64__)
    vst1q_u8(v._u8, vrev32q_u8(vld1q_u8(p)));
#else
    uint32_t w[4];
    memcpy(w, p, 16);
    for (int i = 0; i < 4; i++) v._u32[i] = SPU_BSWAP32(w[i]);
#endif
    return v;
}
static inline void fx_stq(uint8_t* ls, uint32_t a, u128 v)
{
    uint8_t* p = ls + (a & SPU_LS_MASK & ~0xFu);
#if defined(__aarch64__)
    vst1q_u8(p, vrev32q_u8(vld1q_u8(v._u8)));
#else
    uint32_t w[4];
    for (int i = 0; i < 4; i++) w[i] = SPU_BSWAP32(v._u32[i]);
    memcpy(p, w, 16);
#endif
}
/* The word slot that cwd / cwx at position pos picks, in the quadword at a. */
static inline void fx_st32(uint8_t* ls, uint32_t a, uint32_t pos, uint32_t w)
{
    const uint32_t be = SPU_BSWAP32(w);
    memcpy(ls + ((a & SPU_LS_MASK & ~0xFu) | (pos & 0xCu)), &be, 4);
}
#define LQ(a)          fx_lq(ls, (uint32_t)(a))
#define STQ(a, v)      fx_stq(ls, (uint32_t)(a), (v))
#define ST32(a, p, w)  fx_st32(ls, (uint32_t)(a), (uint32_t)(p), (w))
/* Word 0 of rotqby(lqd(a), rot); the halfword or byte slot at pos of the quadword at a (spu_ls_read_w, spu_ls_write_h/b). */
static inline __attribute__((always_inline)) uint32_t fx_ld32(const uint8_t* ls, uint32_t a, uint32_t rot)
{
    const uint8_t* p = ls + (a & SPU_LS_MASK & ~0xFu);
    uint32_t w;
    rot &= 15;
    if (__builtin_expect(rot > 12, 0)) return spu_ls_read_w_round(p, rot);
    memcpy(&w, p + rot, 4);
    return SPU_BSWAP32(w);
}
static inline void fx_st16(uint8_t* ls, uint32_t a, uint32_t pos, uint32_t v)
{
    const uint16_t h = __builtin_bswap16((uint16_t)v);
    memcpy(ls + ((a & SPU_LS_MASK & ~0xFu) | (pos & 14u)), &h, 2);
}
#define LW(a, r)       fx_ld32(ls, (uint32_t)(a), (uint32_t)(r))
#define ST16(a, p, v)  fx_st16(ls, (uint32_t)(a), (uint32_t)(p), (v))
#define ST8(a, p, v)   (ls[((uint32_t)(a) & SPU_LS_MASK & ~0xFu) | ((uint32_t)(p) & 15u)] = (uint8_t)(v))

#include "spu_fx_gen.inc"

static volatile int s_fx_bad;   /* a check mismatch: off for the session */

static int native_fx_mode(void)
{
    static int mode = 1;
    PS3_KNOB(mode, ps3_env_int("SPU_NATIVE_FX", 1));
    return mode;
}

static int native_fx_mask(void)
{
    static int m = -1;
    PS3_KNOB(m, ps3_env_int("SPU_NATIVE_FX_MASK", -1));
    return m;
}

static unsigned native_fx_every(void)
{
    static int n = 64;
    PS3_KNOB(n, ps3_env_int("SPU_NATIVE_FX_EVERY", 64));
    return n > 0 ? (unsigned)n : 1u;
}

typedef int (*fx_block_fn)(spu_context*, uint8_t*);

/* SPU_NATIVE_FX=2: the interpreter on a copy from start to the end or an
 * exit, the block on the real context, and compare. */
/* A block's check counts: checks, mismatches, and how it left (end, exits). */
typedef struct { unsigned long long checked, bad, way[4]; } fx_counts;

/* The registers read after the block, a line a way out (spu_block_gen.py): bits 0-127 all of them, 128-255 those of which
 * more than word 0 is read. The block leaves in the others' last three words what it likes. */
typedef const unsigned long long (*fx_live)[4];

/* Block 0x8BC0 holds seven shuffle masks of its function for constants of the program (tools/spu_const.py), and so does
 * the compiled code: it no longer sets their registers (tools/spu_dead.py), which the interpreter reads. Its copy gets
 * them here. Without this every check failed, on r4 (seen 2026-12-23): it was the check, not the block.
 * Their numbers are in a table: spu_dead.py takes a number written as an index of gpr, in this file, for a register that
 * the hooks here read, and the compiled code would set the seven again. */
static void fx_masks_8bc0(spu_context* c)
{
    static const struct { uint8_t reg, word; uint32_t at; } M[7] = {    /* (at 0: spu_cwd of the stack and `word`) */
        { 112, 0, 0 }, { 109, 4, 0 }, { 120, 8, 0 }, { 121, 12, 0 }, { 118, 0, 0x122D0 }, { 123, 0, 0x12320 }, { 125, 0, 0x122B0 } };
    for (int k = 0; k < 7; k++)
        c->gpr[M[k].reg] = M[k].at ? fx_lq(c->ls, M[k].at) : spu_cwd(c->gpr[1], M[k].word);
}

static int fx_check(spu_context* ctx, fx_block_fn block, uint32_t start, uint32_t end, const uint32_t* exits,
                    int nexits, fx_live live, const char* name, fx_counts* n)
{
    static _Thread_local uint8_t* ls_copy;
    if (!ls_copy && !(ls_copy = (uint8_t*)malloc(SPU_LS_SIZE))) return 0;
    spu_context* c = (spu_context*)malloc(sizeof *c);
    if (!c) return 0;
    memcpy(c, ctx, sizeof *c);
    memcpy(ls_copy, ctx->ls, SPU_LS_SIZE);
    c->ls = ls_copy;
    c->image_id = 0x7FFF;   /* no lifted function to rejoin: see spu_diff_hook.c */
    if (block == spu_fx_8bc0) fx_masks_8bc0(c);
    for (int k = 0; k < 3; k++) g_spu_interp_stop_also[k] = k < nexits ? exits[k] : 0;
    const uint32_t at = spu_interp_run_until(c, start, end);
    g_spu_interp_stop_also[0] = g_spu_interp_stop_also[1] = g_spu_interp_stop_also[2] = 0;
    int want = at == end ? 1 : 0;
    for (int k = 0; k < nexits; k++) if (at == exits[k]) want = k + 2;
    if (!want) {
        static int said;
        if (!said++) fprintf(stderr, "[spu-fx] %s: check skipped: the interpreter stopped at 0x%X\n", name, at);
        free(c);
        return 0;
    }
    const int got = block(ctx, ctx->ls);
    const unsigned long long checked = __atomic_add_fetch(&n->checked, 1, __ATOMIC_RELAXED);
    if (got >= 1 && got <= 4) __atomic_add_fetch(&n->way[got - 1], 1, __ATOMIC_RELAXED);
    int reg = -1;
    for (int k = 0; k < 128 && reg < 0; k++)
        if ((live[want - 1][k >> 6] >> (k & 63) & 1) &&
            memcmp(&c->gpr[k], &ctx->gpr[k], live[want - 1][2 + (k >> 6)] >> (k & 63) & 1 ? sizeof(u128) : 4)) reg = k;
    unsigned lsoff = SPU_LS_SIZE;   /* none */
    if (memcmp(ls_copy, ctx->ls, SPU_LS_SIZE))
        for (unsigned i = 0; i < SPU_LS_SIZE; i++) if (ls_copy[i] != ctx->ls[i]) { lsoff = i; break; }
    const int mism = reg >= 0 || lsoff != SPU_LS_SIZE || got != want;
    if (mism) {
        __atomic_add_fetch(&n->bad, 1, __ATOMIC_RELAXED);
        s_fx_bad = 1;
        fprintf(stderr, "[spu-fx] %s MISMATCH: register %d, LS 0x%X (0x40000: none), exit %d (interpreter %d); "
                "off for the session\n", name, reg, lsoff, got, want);
        if (reg >= 0)
            fprintf(stderr, "[spu-fx]   r%d block %08X %08X %08X %08X, interpreter %08X %08X %08X %08X\n", reg,
                    ctx->gpr[reg]._u32[0], ctx->gpr[reg]._u32[1], ctx->gpr[reg]._u32[2], ctx->gpr[reg]._u32[3],
                    c->gpr[reg]._u32[0], c->gpr[reg]._u32[1], c->gpr[reg]._u32[2], c->gpr[reg]._u32[3]);
        if (lsoff != SPU_LS_SIZE)
            fprintf(stderr, "[spu-fx]   LS 0x%X block %02X, interpreter %02X\n", lsoff, ctx->ls[lsoff], ls_copy[lsoff]);
    }
    if (checked == 1 || (checked & (checked - 1)) == 0 || mism)
        fprintf(stderr, "[spu-fx] %s: %llu checked, %llu mismatches; left at the end %llu, by exits %llu %llu %llu\n",
                name, checked, n->bad, n->way[0], n->way[1], n->way[2], n->way[3]);
    free(c);
    return got;
}

static inline int fx_off(spu_context* ctx)
{
    return g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx || g_spu_trampoline_fn || g_spu_ls_dbg ||
           (ctx->int_enable && (__atomic_load_n(&ctx->event_status, __ATOMIC_RELAXED) & ctx->event_mask));
}

static inline int fx_run(spu_context* ctx, int bit, fx_block_fn block, uint32_t start, uint32_t end,
                         const uint32_t* exits, int nexits, fx_live live, const char* name, fx_counts* n)
{
    const int mode = native_fx_mode();
    if (!mode || s_fx_bad || !(native_fx_mask() & bit) || fx_off(ctx)) return 0;
    if (mode == 2) {
        static _Thread_local unsigned tick;
        if (++tick % native_fx_every() == 0)
            return fx_check(ctx, block, start, end, exits, nexits, live, name, n);
    }
    return block(ctx, ctx->ls);
}

int spu_hook_fx_8bc0(spu_context* ctx)
{
    static const uint32_t x[2] = { 0x9780u, 0x9734u };
    static fx_counts n;
    return fx_run(ctx, 1, spu_fx_8bc0, 0x8BC0u, 0x913Cu, x, 2, spu_fx_8bc0_live, "8bc0", &n);
}

int spu_hook_fx_89f8(spu_context* ctx)
{
    static const uint32_t x[1] = { 0x8B48u };
    static fx_counts n;
    return fx_run(ctx, 2, spu_fx_89f8, 0x89F8u, 0x8B2Cu, x, 1, spu_fx_89f8_live, "89f8", &n);
}

int spu_hook_fx_e230(spu_context* ctx)
{
    static fx_counts n;
    return fx_run(ctx, 4, spu_fx_e230, 0xE230u, 0xF064u, NULL, 0, spu_fx_e230_live, "e230", &n);
}

int spu_hook_fx_e1d0(spu_context* ctx)
{
    static fx_counts n;
    return fx_run(ctx, 8, spu_fx_e1d0, 0xE1D0u, 0xE22Cu, NULL, 0, spu_fx_e1d0_live, "e1d0", &n);
}

/* The word at a, a multiple of 4. */
static inline uint32_t fx_w(const uint8_t* ls, uint32_t a)
{
    uint32_t w;
    memcpy(&w, ls + (a & SPU_LS_MASK & ~3u), 4);
    return SPU_BSWAP32(w);
}
static inline float fx_f(const uint8_t* ls, uint32_t a)
{
    const uint32_t w = fx_w(ls, a);
    float f;
    memcpy(&f, &w, 4);
    return f;
}
/* lqd + rotqby: the quadword at a, turned so that a's word comes first. */
static inline u128 fx_lqr(const uint8_t* ls, uint32_t a) { return spu_qb_rot(fx_lq(ls, a), (int)(a & 0x0F)); }

/* A curve's value at a time: r3 the curve (its type, the addresses of its times
 * and of its values, their count), r5 the address of the time; the value in r3.
 * The types go through a table. Here the two that the game's particles use: 1
 * (`line`), between the values around the time (the last one past the end), and
 * 0 (`step`), the value of the last time reached. The other two take the time
 * modulo the last one, and more than 3 is an error's path: lifted (0).
 * The key is looked for from the last one down, as the title does. The value has
 * its four words as the lifted code leaves them; r0, r1 and r80 up are kept, and
 * r2 and r4-r79 are the caller's to save: left as they were.
 * vec: the values are vectors, 16 bytes each, else words. */
static inline __attribute__((always_inline)) int
fx_curve(spu_context* ctx, uint8_t* ls, uint32_t table, uint32_t step, uint32_t line, const int vec)
{
    const uint32_t curve = ctx->gpr[3]._u32[0], at = ctx->gpr[5]._u32[0];
    if ((curve | at) & 3u) return 0;
    const uint32_t type = fx_w(ls, curve);
    if (type > 1u || fx_w(ls, table + 4u * type) != (type ? line : step)) return 0;
    const uint32_t times = fx_w(ls, curve + 4u), values = fx_w(ls, curve + 8u), n = fx_w(ls, curve + 12u);
    if ((times | values) & 3u) return 0;
    fx_stq(ls, ctx->gpr[1]._u32[0] + 0x10u, ctx->gpr[0]);
    const float t = fx_f(ls, at);
    uint32_t i = n;
    while ((int32_t)--i > -1 && fx_f(ls, times + 4u * i) > t) {}
    const uint32_t k = times + 4u * i, v = values + (vec ? 16u : 4u) * i;
    if (!type || (int32_t)n <= (int32_t)(i + 1u)) {
        ctx->gpr[3] = vec ? fx_lq(ls, v) : fx_lqr(ls, v);
        return 1;
    }
    const u128 t0 = fx_lqr(ls, k);
    const u128 d = spu_fs(fx_lqr(ls, at), t0), len = spu_fs(fx_lqr(ls, k + 4u), t0);
    const u128 inv = spu_fi(len, spu_frest(len)), q = spu_fm(d, inv);
    const u128 x = spu_fma(spu_fnms(q, len, d), inv, q);      /* d / len */
    if (vec) {
        const u128 v0 = fx_lq(ls, v);
        ctx->gpr[3] = spu_fma(spu_fs(fx_lq(ls, v + 16u), v0), spu_v(x._u32[0]), v0);
    } else ctx->gpr[3] = spu_fma(spu_fs(spu_ilhu(0x3F80), x), fx_lqr(ls, v), spu_fm(x, fx_lqr(ls, v + 4u)));
    return 1;
}
static int fx_curve_7440(spu_context* ctx, uint8_t* ls) { return fx_curve(ctx, ls, 0x748Cu, 0x7A58u, 0x7950u, 0); }
static int fx_curve_7a10(spu_context* ctx, uint8_t* ls) { return fx_curve(ctx, ls, 0x7A5Cu, 0x8028u, 0x7F20u, 0); }
static int fx_curve_7390(spu_context* ctx, uint8_t* ls) { return fx_curve(ctx, ls, 0x73DCu, 0x7870u, 0x77E8u, 1); }

/* Words i, j, k and l of a then b (0-3 in a, 4-7 in b), all known here: one or two instructions, no table of bytes. */
typedef uint32_t fx_v4 __attribute__((vector_size(16)));
#define FX_PICK(a, b, i, j, k, l) __extension__ ({ \
    const u128 pa_ = (a), pb_ = (b); fx_v4 x_, y_; u128 r_; \
    memcpy(&x_, &pa_, 16); memcpy(&y_, &pb_, 16); \
    x_ = __builtin_shuffle(x_, y_, (fx_v4){ (i), (j), (k), (l) }); \
    memcpy(&r_, &x_, 16); r_; })
static inline u128 fx_w4(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const fx_v4 v = { a, b, c, d };
    u128 r;
    memcpy(&r, &v, 16);
    return r;
}

/* A turn of r5 (radians, its first word) around the axis r4 as the 4x4 matrix at r3: once a particle, before the block at
 * 0xE230. The title's own steps (its rounding is the lifted code's): the angle less its whole turns; the powers y to y^3, then
 * twelve terms of each series, four at a time, added two by two; the axis over its length (an axis of no length, or of an
 * infinite one, is left); then x*y*(1-cos) +- z*sin. The constants are the image's (0x12090 to 0x12380). */
static int fx_rotation_7b80(spu_context* ctx, uint8_t* ls)
{
    const uint32_t out = ctx->gpr[3]._u32[0];
    const u128 one = spu_v(0x3F800000u), half = spu_v(0x3F000000u), none = spu_v(0), turn = spu_v(0x40C90FDAu);
    const u128 per = spu_v(0x3E22FA4Eu), xyz = fx_w4(~0u, ~0u, ~0u, 0);

    const uint32_t angle = ctx->gpr[5]._u32[0];
    const u128 x = spu_v(angle), off = spu_fa(x, spu_v((angle & 0x80000000u) | 0x40490FDAu));
    const u128 q = spu_fm(off, per), turns = spu_fma(spu_fnms(q, turn, off), per, q);
    const u128 y = spu_fma(spu_csflt(spu_cflts(turns, 173), 155), spu_v(0xC0C90FDAu), x);
    const u128 y2 = spu_fm(y, y), y3 = spu_fm(y, y2);
    const u128 p = FX_PICK(FX_PICK(one, y, 0, 4, 0, 4), FX_PICK(y2, y3, 0, 4, 0, 4), 0, 1, 4, 5);
    const u128 e = spu_fm(p, p), o = spu_fm(e, y);                          /* 1 y2 y4 y6, y y3 y5 y7 */
    const u128 y8 = spu_fm(y2, FX_PICK(e, e, 3, 3, 3, 3)), e8 = spu_fm(e, y8), o8 = spu_fm(o, y8);
    const u128 c1 = spu_fm(e, fx_w4(0x3F800000u, 0xBF000000u, 0x3D2AAAAAu, 0xBAB60B60u));
    const u128 s1 = spu_fm(o, fx_w4(0x3F800000u, 0xBE2AAAAAu, 0x3C088888u, 0xB9500D00u));
    const u128 c2 = spu_fm(e8, fx_w4(0x37D00D00u, 0xB493F27Du, 0x310F76C7u, 0xAD49CBA5u));
    const u128 s2 = spu_fm(o8, fx_w4(0x3638EF1Du, 0xB2D7322Bu, 0x2F309230u, 0xAB573F9Fu));
    const u128 c3 = spu_fm(spu_fm(e8, y8), fx_w4(0x29573F9Fu, 0xA53413C3u, 0x20F2A15Du, 0x9C8671CBu));
    const u128 s3 = spu_fm(spu_fm(o8, y8), fx_w4(0x274A963Bu, 0xA317A4DAu, 0x1EB8DC77u, 0x9A3B0DA0u));
    const u128 t1 = spu_fa(FX_PICK(c1, s1, 0, 1, 4, 5), FX_PICK(c1, s1, 2, 3, 6, 7));
    const u128 t2 = spu_fa(FX_PICK(c2, s2, 0, 1, 4, 5), FX_PICK(c2, s2, 2, 3, 6, 7));
    const u128 t3 = spu_fa(FX_PICK(c3, s3, 0, 1, 4, 5), FX_PICK(c3, s3, 2, 3, 6, 7));
    const u128 u12 = spu_fa(FX_PICK(t1, t2, 0, 2, 4, 6), FX_PICK(t1, t2, 1, 3, 5, 7));      /* cos, sin of 1, of 2 */
    const u128 u3 = spu_fa(FX_PICK(t3, t3, 0, 2, 0, 2), FX_PICK(t3, t3, 1, 3, 1, 3));
    const u128 cs = spu_fa(spu_fa(u12, FX_PICK(u12, u12, 2, 3, 2, 3)), u3);
    const u128 c = FX_PICK(cs, cs, 0, 0, 0, 0), s = FX_PICK(cs, cs, 1, 1, 1, 1), k = spu_fs(one, c);

    const u128 v = spu_and(ctx->gpr[4], xyz), sq = spu_fm(v, v);
    const u128 n2 = spu_fa(sq, FX_PICK(sq, sq, 2, 3, 0, 1)), n = spu_fa(n2, FX_PICK(n2, n2, 1, 2, 3, 0));
    const u128 r = spu_fi(n, spu_frsqest(n));
    const u128 len1 = spu_fma(r, spu_fnms(spu_fm(n, half), spu_fm(r, r), half), r);           /* 1 / length */
    const u128 usual = spu_ceq(spu_ceq(n, spu_v(0x7F800000u)), spu_fceq(n, none));
    const u128 a = spu_and(spu_selb(n, spu_fma(v, len1, none), usual), xyz);

    const u128 side = spu_fm(spu_fm(k, FX_PICK(a, a, 1, 2, 0, 3)), FX_PICK(a, a, 2, 0, 1, 3));  /* yz zx xy, by 1-cos */
    const u128 d = spu_and(spu_fma(spu_fm(k, a), a, c), xyz);
    const u128 less = spu_fnms(s, a, side), more = spu_fma(s, a, side);
    fx_stq(ls, out, FX_PICK(FX_PICK(d, more, 0, 6, 3, 3), less, 0, 1, 5, 3));
    fx_stq(ls, out + 0x10u, FX_PICK(FX_PICK(d, less, 6, 1, 3, 3), more, 0, 1, 4, 3));
    fx_stq(ls, out + 0x20u, FX_PICK(FX_PICK(more, less, 1, 4, 1, 4), d, 0, 1, 6, 7));
    fx_stq(ls, out + 0x30u, fx_w4(0, 0, 0, 0x3F800000u));
    return 1;
}

static _Thread_local int t_fx_inside;
typedef void (*fx_lifted_fn)(spu_context*);
fx_lifted_fn spu_lookup(uint32_t addr, int image_id);   /* spu_channels.c */

/* SPU_NATIVE_FX=2 for a whole function: the native, then the lifted code from
 * the same state, and compare what a caller may read: r1, r3, r80 up, and the
 * local store but for the stack the call gave back. The lifted code's is kept. */
static int fx_check_function(spu_context* ctx, fx_block_fn fn, uint32_t entry, const char* name, fx_counts* n)
{
    const fx_lifted_fn lifted = spu_lookup(entry, (int)ctx->image_id);
    static _Thread_local uint8_t *was, *nat;
    static _Thread_local u128* gw;
    if (!lifted || (!was && !(was = (uint8_t*)malloc(SPU_LS_SIZE))) || (!nat && !(nat = (uint8_t*)malloc(SPU_LS_SIZE))) ||
        (!gw && !(gw = (u128*)malloc(2 * sizeof ctx->gpr)))) return 0;
    u128* const gn = gw + 128;
    uint8_t* const ls = ctx->ls;
    memcpy(was, ls, SPU_LS_SIZE);
    memcpy(gw, ctx->gpr, sizeof ctx->gpr);
    const int got = fn(ctx, ls);
    if (!got) {
        __atomic_add_fetch(&n->way[1], 1, __ATOMIC_RELAXED);   /* left to the lifted code, before any change */
        return 0;
    }
    memcpy(nat, ls, SPU_LS_SIZE);
    memcpy(gn, ctx->gpr, sizeof ctx->gpr);
    memcpy(ls, was, SPU_LS_SIZE);
    memcpy(ctx->gpr, gw, sizeof ctx->gpr);
    const uint32_t ret = ctx->gpr[0]._u32[0], sp = ctx->gpr[1]._u32[0];
    const int32_t si = (int32_t)ctx->image_id;
    t_fx_inside = 1;
    ctx->host_depth++;
    lifted(ctx);
    spu_call_done(ctx, ret, si);
    t_fx_inside = 0;
    const uint32_t lo = (sp - 0x1000u) & SPU_LS_MASK & ~15u, hi = sp & SPU_LS_MASK & ~15u;
    int reg = -1;
    for (int k = 0; k < 128 && reg < 0; k++)
        if ((k == 1 || k == 3 || k >= 80) && memcmp(&gn[k], &ctx->gpr[k], sizeof(u128))) reg = k;
    uint32_t off = SPU_LS_SIZE;   /* none */
    for (uint32_t a = 0; a < SPU_LS_SIZE && off == SPU_LS_SIZE; a += 16)
        if ((a < lo || a >= hi || lo > hi) && memcmp(nat + a, ls + a, 16)) off = a;
    const unsigned long long checked = __atomic_add_fetch(&n->checked, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&n->way[0], 1, __ATOMIC_RELAXED);
    const int mism = reg >= 0 || off != SPU_LS_SIZE;
    if (mism) {
        __atomic_add_fetch(&n->bad, 1, __ATOMIC_RELAXED);
        s_fx_bad = 1;
        fprintf(stderr, "[spu-fx] %s MISMATCH: register %d, LS 0x%X (0x40000: none); off for the session\n", name, reg, off);
        if (reg >= 0)
            fprintf(stderr, "[spu-fx]   r%d native %08X %08X %08X %08X, lifted %08X %08X %08X %08X\n", reg,
                    gn[reg]._u32[0], gn[reg]._u32[1], gn[reg]._u32[2], gn[reg]._u32[3], ctx->gpr[reg]._u32[0],
                    ctx->gpr[reg]._u32[1], ctx->gpr[reg]._u32[2], ctx->gpr[reg]._u32[3]);
    }
    if ((checked & (checked - 1)) == 0 || mism)
        fprintf(stderr, "[spu-fx] %s: %llu checked, %llu mismatches; %llu left to the lifted code\n",
                name, checked, n->bad, n->way[1]);
    return 1;   /* the lifted function ran: return as from it */
}

/* (The hooks themselves are written out, not made by a macro: tools/spu_dead.py finds a hook by its definition, and takes one it
 * does not find to read all 128 registers, which kept every value of the image in ctx.) */
static int fx_function(spu_context* ctx, fx_block_fn fn, int bit, uint32_t entry, const char* name, fx_counts* n)
{
    const int mode = native_fx_mode();
    if (!mode || s_fx_bad || t_fx_inside || !(native_fx_mask() & bit) || fx_off(ctx)) return 0;
    if (mode == 2) {
        static _Thread_local unsigned tick;
        if (++tick % native_fx_every() == 0) return fx_check_function(ctx, fn, entry, name, n);
    }
    return fn(ctx, ctx->ls);
}
int spu_hook_fx_7440(spu_context* ctx)
{
    static fx_counts n;
    return fx_function(ctx, fx_curve_7440, 16, 0x7440u, "7440", &n);
}
int spu_hook_fx_7a10(spu_context* ctx)
{
    static fx_counts n;
    return fx_function(ctx, fx_curve_7a10, 32, 0x7A10u, "7a10", &n);
}
int spu_hook_fx_7390(spu_context* ctx)
{
    static fx_counts n;
    return fx_function(ctx, fx_curve_7390, 64, 0x7390u, "7390", &n);
}
int spu_hook_fx_7b80(spu_context* ctx)
{
    static fx_counts n;
    return fx_function(ctx, fx_rotation_7b80, 128, 0x7B80u, "7b80", &n);
}

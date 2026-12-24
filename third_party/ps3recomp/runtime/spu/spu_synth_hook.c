/*
 * ps3recomp - native blocks for the four hot loops of a software synth's SPU
 * mixer (spu_lifter.py --native-block ADDR-END=SYMBOL; the contract is
 * spu_ring_hook.c's: return 1 having done the instructions from ADDR up to
 * END, or 0 to run them lifted).
 *
 * Demon's Souls mixes its sound on one SPU, in libsynth2's synth (a raw SPU
 * thread group, the image a port lifts as spu_0010_at_01818080). On a slower
 * CPU with many sounds playing at once (a few rolls, or walking in water) the
 * synth fell behind, and the game's stream mixer, finding no new block, played
 * its last 4096 samples (85 ms) again: the sound stutters and repeats. An
 * address profile of the synth with the game at its voice limit put 99% of
 * the synth's lifted time in four loops:
 *
 *   0x1090  the resampler, one output sample a pass: a phase step, then a
 *           four-tap interpolation from a 512-entry table (51% of it);
 *   0x0AC4  a 112-byte clear, one byte a pass (25%);
 *   0x63C8  the pan: each mono sample times two quadwords of gains, added to
 *           two quadwords of channel sums (13%);
 *   0x2C20  a gain ramp toward 1.0, applied to a buffer of floats (10%).
 *
 * Lifted, each pass goes through ctx->gpr in memory and back-edge tests, a
 * byte or word store is a quadword read, shuffle and write, and the float ops
 * work all four lanes where the loop uses one.
 *
 * Each block here does the passes it can natively and then returns 0, so the
 * lifted code runs the next pass from ADDR: the loop's last pass, or for the
 * resampler the first pass this block does not do. The registers a pass only
 * uses within itself are written again by that lifted pass before anything
 * reads them, so the block leaves them as they were; it writes every other
 * register a pass writes, exactly as the lifted passes would (all four lanes,
 * through the same helpers), and does the passes' local-store writes in their
 * order. So whatever follows reads what the lifted loop would have left. The
 * steps are counted as the lifted back edges count them.
 *
 * The resampler does a pass natively when its new position is 0 or 1 sample
 * ahead (the 0x10D4 / 0x0FB0 back edges) with no refill of the input due, and
 * leaves to the lifted code a pass that ends the buffer (0x1260), moves 2 or
 * more samples, refills the input (0x12B8) or whose output store would land
 * on the input counter (it reads that counter before the store).
 *
 * As with the other blocks, an event that arrives during the native passes is
 * taken at the next back edge the lifted code tests, a few microseconds
 * later. None runs (returns 0 at once) when the lifted code would leave its
 * region at the next back edge (the knobs and the pending-interrupt test of
 * SPU_RGOTO), a local-store probe is on, or the loop's inputs are outside
 * what the block was written for (a misaligned pointer, a count that would
 * wrap).
 *
 * SPU_NATIVE_SYNTH (live): 1 (default) on; 0 off, for A/B; 2 checks: every
 * SPU_NATIVE_SYNTH_EVERY-th call (default 64) of a block also runs its passes
 * in the SPU interpreter on a copy of the context and local store, one pass
 * at a time, and compares the registers the block writes and the whole local
 * store ([spu-synth] lines). A mismatch turns that block off for the session.
 * SPU_NATIVE_SYNTH_MASK (live, default 31): which blocks run, 1 the clear, 2
 * the gain ramp, 4 the pan, 8 the resampler, 16 the word fill. SPU_NATIVE_SYNTH_STATS=1 prints
 * the passes each block did and why the resampler stopped, now and then.
 */

/* The SPU helpers always inline here, as in spu_ring_hook.c (2026-12-10, walking stack survey e_piles_m1): GCC kept
 * spu_shufb out of line in voice_rs_run (0.6 % of a core), each u128 back through the stack. */
#ifndef SPU_HELPERS_FORCE
#define SPU_HELPERS_FORCE 1
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_interp.h"
#include "spu_synth_rsc.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

extern volatile int   g_spu_goto_slow;
extern volatile int   g_yz_lockstep_on;
extern void* volatile g_pm_flow_ctx;

/* A function of its own for each block, so that a sampling profile tells them apart. */
#if defined(__GNUC__)
#define SYN_OWN __attribute__((noinline))
#else
#define SYN_OWN
#endif

enum { SYN_FILL, SYN_GAIN, SYN_PAN, SYN_RESAMPLE, SYN_WORDS, SYN_ENV1, SYN_ENV2, SYN_ENV3, SYN_ENV4,
       SYN_SUMCLR, SYN_SUMADD, SYN_OUT, SYN_VSKIP, SYN_WB, SYN_LVL, SYN_N };
static const char* const syn_name[SYN_N] = { "clear", "gain", "pan", "resample", "words",
                                             "env1", "env2", "env3", "env4", "sumclr", "sumadd", "out", "vskip",
                                             "wb", "lvl" };
static const uint32_t syn_start[SYN_N] = { 0xAC4u, 0x2C20u, 0x63C8u, 0x1090u, 0xE18u,
                                           0x1DE8u, 0x1E28u, 0x1EB8u, 0x1F08u, 0x62B8u, 0x68F8u, 0x69B0u, 0x75B8u,
                                           0x8050u, 0x84E8u };

/* A block's passes per call at most: the loops here run a buffer's length
 * (the resampler a few hundred samples), so this only bounds a corrupt count. */
#define SYN_MAX_PASSES 65536u

static volatile int s_syn_bad[SYN_N];   /* a check mismatch: that block is off for the session */

static int syn_mode(void)
{
    static int mode = 1;
    PS3_KNOB(mode, ps3_env_int("SPU_NATIVE_SYNTH", 1));
    return mode;
}

static int syn_mask(void)
{
    static int m = 262143;
    PS3_KNOB(m, ps3_env_int("SPU_NATIVE_SYNTH_MASK", 262143));
    return m;
}

static unsigned syn_every(void)
{
    static int n = 64;
    PS3_KNOB(n, ps3_env_int("SPU_NATIVE_SYNTH_EVERY", 64));
    return n > 0 ? (unsigned)n : 1u;
}

/* SPU_NATIVE_SYNTH_STATS=1: [spu-synth] counts, every 2^20 calls of the blocks. */
static int syn_stats_on(void)
{
    static int on = 0;
    PS3_KNOB(on, ps3_env_int("SPU_NATIVE_SYNTH_STATS", 0));
    return on;
}

enum { RS_END, RS_ADV2, RS_ADV3, RS_ADVN, RS_REFILL, RS_ALIAS, RS_CAP, RS_N };
static const char* const rs_why[RS_N] = { "end", "adv2", "adv3", "adv4+", "refill", "alias", "cap" };
static unsigned long long s_calls[SYN_N], s_passes[SYN_N], s_rs_adv[2], s_rs_stop[RS_N];
/* voice_rs_run (0x6308): the calls it did, and why it left the others to the lifted code */
static unsigned long long s_voice_calls, s_voice_off, s_vbail[24];
/* voice_iter_run (0x6308-0x6408): the iterations it did, and why it left the others (e0-e4) */
static unsigned long long s_iter_done, s_iter_env[8];
static unsigned long long s_gain_flat;   /* the gain passes past the ramp's end */
/* The pan's passes whose two gain quadwords are all zero (a voice nobody hears: what the
 * resampler and the decoder made for it was thrown away), and those whose sample was 0. */
static unsigned long long s_pan_mute, s_pan_zero, s_rs_silent, s_rs_fast;   /* s_rs_fast: passes of finished voices done by the fast loop */   /* s_rs_silent: resampler passes on an all-zero history */

static void syn_stats_tick(void)
{
    static unsigned long long n;
    if ((++n & ((1ull << 20) - 1)) != 0) return;
    fprintf(stderr, "[spu-synth] calls/passes:");
    for (int i = 0; i < SYN_N; i++) fprintf(stderr, " %s %llu/%llu", syn_name[i], s_calls[i], s_passes[i]);
    fprintf(stderr, " | resample passes adv0 %llu adv1 %llu, stops:", s_rs_adv[0], s_rs_adv[1]);
    for (int i = 0; i < RS_N; i++) fprintf(stderr, " %s %llu", rs_why[i], s_rs_stop[i]);
    fprintf(stderr, " | gain passes past the ramp %llu | pan passes with zero gains %llu, zero samples %llu | resample on silence %llu, finished-voice fast %llu | voice calls %llu (inactive %llu), left:",
            s_gain_flat, s_pan_mute, s_pan_zero, s_rs_silent, s_rs_fast, s_voice_calls, s_voice_off);
    for (int i = 1; i < 24; i++) if (s_vbail[i]) fprintf(stderr, " %d:%llu", i, s_vbail[i]);
    fprintf(stderr, " | whole iterations %llu, left:", s_iter_done);
    for (int i = 0; i < 8; i++) if (s_iter_env[i]) fprintf(stderr, " e%d:%llu", i, s_iter_env[i]);
    fprintf(stderr, "\n");
}

/* The test of SPU_RGOTO, and the other states a block leaves to the lifted
 * code: a pending trampoline, a local-store probe. */
static inline int syn_slow(const spu_context* ctx)
{
    extern int g_spu_bbprof_img;   /* (SPU_BBPROF: the blocks still run, so the profile shows the lifted code left) */
    return (g_spu_goto_slow && !g_spu_bbprof_img) || g_yz_lockstep_on || g_pm_flow_ctx || g_spu_trampoline_fn || g_spu_ls_dbg ||
           (ctx->int_enable && (__atomic_load_n(&ctx->event_status, __ATOMIC_RELAXED) & ctx->event_mask));
}

/* The big-endian word at a local-store address, rounded down to a word: what
 * rotqby(lqd(a), a) puts in word 0 for an aligned a, and what shufb with
 * cwd(a, 0) and stqd at a replaces. */
static inline uint32_t ls_w(const uint8_t* ls, uint32_t a)
{
    uint32_t w;
    memcpy(&w, ls + (a & SPU_LS_MASK & ~3u), 4);
    return SPU_BSWAP32(w);
}

static inline void ls_set_w(uint8_t* ls, uint32_t a, uint32_t v)
{
    v = SPU_BSWAP32(v);
    memcpy(ls + (a & SPU_LS_MASK & ~3u), &v, 4);
}

/* Zero words from a to e (word aligned): one memset when the range does not wrap the local store,
 * else word by word (zero reads the same in either byte order). */
static inline void ls_zero_w(uint8_t* ls, uint32_t a, uint32_t e)
{
    if (a <= e && e <= SPU_LS_SIZE && !(a & 3u)) { memset(ls + a, 0, e - a); return; }
    for (; a != e; a += 4u) ls_set_w(ls, a, 0u);
}

static inline u128 q_w0(uint32_t w)   /* a register with w in word 0, for a helper whose word 0 alone is kept */
{
    u128 r;
    memset(&r, 0, sizeof r);
    r._u32[0] = w;
    return r;
}

static inline void add_lanes(u128* r, uint32_t n)
{
    for (int k = 0; k < 4; k++) r->_u32[k] += n;
}

/* selb(a, b, fcgt(a, b)): b in the lanes where a > b, else a. The masks are
 * whole lanes, so a blend of the same bits; spu_selb's 64-bit halves made the
 * compiler take each through general registers, on the loop's critical path. */
static inline u128 syn_sel_gt(u128 a, u128 b)
{
#ifdef SPU_FLOAT_SIMD
    const __m128 A = spu__ps(a), B = spu__ps(b);
    return spu__q(_mm_blendv_ps(A, B, _mm_cmpgt_ps(A, B)));
#else
    return spu_selb(a, b, spu_fcgt(a, b));
#endif
}

/* fm and fma on one lane, for a loop that keeps word 0 alone: spu_fm_ref's
 * and spu_fma_ref's rule and arithmetic for a lane (the SIMD forms give the
 * same bits, tests/test_spu_simd_paths.c). Four lanes in double cost about
 * three times as much, for three lanes the loop never reads. */
static inline float syn_f(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }
static inline uint32_t syn_w(float f) { uint32_t w; memcpy(&w, &f, 4); return w; }
static inline float syn_fm1(float a, float b) { return (a == 0.0f || b == 0.0f) ? 0.0f : a * b; }
#if defined(__aarch64__)   /* (fmadd: spu__fma_ps's arithmetic there, on one lane) */
static inline float syn_fma1(float a, float b, float c) { return (a == 0.0f || b == 0.0f) ? c : __builtin_fmaf(a, b, c); }
#else
static inline float syn_fma1(float a, float b, float c) { return (a == 0.0f || b == 0.0f) ? c : SPU__FMA(a, b, c); }
#endif

/* cflts(a, 165): each lane times 2^8 in double, clamped to int32, truncated.
 * spu_cflts does it a lane at a time; on x86 SSE2 does the four at once with
 * the same result for every input: min(MAX, x) and max(MIN, x) keep a NaN
 * (they return their second operand then), and a NaN converts to 0x80000000
 * as the scalar cast does. (sse2neon's min and max may not keep it: there the
 * scalar form.) */
static inline u128 syn_cflts165(u128 a)
{
#if defined(SPU_FLOAT_SIMD) && !defined(PS3_SSE2NEON)
    const __m128 A = spu__ps(a);
    const __m128d k = _mm_set1_pd(256.0), hi = _mm_set1_pd(2147483647.0), lo = _mm_set1_pd(-2147483648.0);
    const __m128d d0 = _mm_max_pd(lo, _mm_min_pd(hi, _mm_mul_pd(_mm_cvtps_pd(A), k)));
    const __m128d d1 = _mm_max_pd(lo, _mm_min_pd(hi, _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(A, A)), k)));
    const __m128i v = _mm_unpacklo_epi64(_mm_cvttpd_epi32(d0), _mm_cvttpd_epi32(d1));
    u128 r;
    memcpy(&r, &v, 16);
    return r;
#else
    return spu_cflts(a, 165);
#endif
}

/* syn_cflts165's word 0 alone, by the same instructions on one lane. */
static inline int32_t syn_cflts165_w0(u128 a)
{
#if defined(__aarch64__)
    int32_t w;   /* spu_cflts on one lane: truncated, saturated, NaN to 0 */
    __asm__("fcvtzs %w0, %s1, #8" : "=r"(w) : "w"(a._f32[0]));
    return w;
#elif defined(SPU_FLOAT_SIMD) && !defined(PS3_SSE2NEON)
    const __m128d v = _mm_mul_sd(_mm_cvtss_sd(_mm_setzero_pd(), spu__ps(a)), _mm_set_sd(256.0));
    return _mm_cvttsd_si32(_mm_max_sd(_mm_set_sd(-2147483648.0), _mm_min_sd(_mm_set_sd(2147483647.0), v)));
#else
    return spu_cflts(a, 165)._s32[0];
#endif
}

/* ---- 0x0AC4-0x0AE0: the 112-byte clear --------------------------------
 *   lqx r15,r5,r4 ; cbx r16,r5,r4 ; shufb r14,r7,r15,r16 ; stqx r14,r5,r4
 *   ai r5,r5,1 ; ceqi r13,r5,112 ; brz r13,0xAC4
 * Each pass stores r7's low byte at r4 + r5. All but the last pass; the
 * lifted code runs the last. Writes r5 (r13-r16 are the pass's own). */
/* Zero tests without memcmp's call (2026-12-10): 16 bytes, and 112 (seven quadwords). */
static inline __attribute__((always_inline)) int syn_zero16(const void* p)
{
    uint64_t a, b;
    memcpy(&a, p, 8); memcpy(&b, (const uint8_t*)p + 8, 8);
    return (a | b) == 0;
}
static inline __attribute__((always_inline)) int syn_zero112(const void* p)
{
    const uint8_t* q = (const uint8_t*)p;
    uint64_t o = 0;
    for (int i = 0; i < 14; i++) { uint64_t w; memcpy(&w, q + 8 * i, 8); o |= w; }
    return o == 0;
}
static SYN_OWN uint32_t fill_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    const uint32_t x = r[5]._u32[0];
    if (x >= 111u) return 0;   /* one pass left, or past 112: the lifted loop would wrap */
    const uint32_t fast = 111u - x;
    const uint32_t base = r[4]._u32[0];
    const uint8_t v = (uint8_t)r[7]._u32[0];
    uint8_t* const ls = ctx->ls;
    const uint32_t off = (base + x) & SPU_LS_MASK;
    if (off + fast <= SPU_LS_MASK + 1u)
        memset(ls + off, v, fast);
    else
        for (uint32_t i = x; i < 111u; i++) ls[(base + i) & SPU_LS_MASK] = v;
    add_lanes(&r[5], fast);
    ctx->steps += fast;
    return fast;
}

/* ---- 0x0E18-0x0E38: a word fill ----------------------------------------
 *   ai r6,r6,1 ; lqd r10,0(r5) ; cwd r11,0(r5) ; ceq r8,r85,r6
 *   shufb r9,r7,r10,r11 ; stqd r9,0(r5) ; ai r5,r5,4 ; brz r8,0xE18
 * A voice that plays nothing has its buffer zeroed here, a word a pass, every
 * round. On a Switch at 1020 MHz, at the game's silent title, this took 30% of
 * the synth's thread and the pan of those zeros another 30%. All but the last
 * pass. Writes r5 and r6. */
static SYN_OWN uint32_t words_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    const uint32_t n = r[85]._u32[0] - r[6]._u32[0];
    if (n < 2u || n > SYN_MAX_PASSES || (r[5]._u32[0] & 3u)) return 0;
    const uint32_t fast = n - 1u, v = r[7]._u32[0], p = r[5]._u32[0], off = p & SPU_LS_MASK;
    uint8_t* const ls = ctx->ls;
    if (v == 0 && off + 4u * fast <= SPU_LS_MASK + 1u)
        memset(ls + off, 0, 4u * (size_t)fast);
    else
        for (uint32_t i = 0; i < fast; i++) ls_set_w(ls, p + 4u * i, v);
    add_lanes(&r[5], fast * 4u);
    add_lanes(&r[6], fast);
    ctx->steps += fast;
    return fast;
}

/* ---- 0x1DE8, 0x1E28, 0x1EB8, 0x1F08: 0x1D90's word fills -----------------
 *   ai r5,r5,1 ; lqd rA,0(r8) ; cwd rB,0(r8) ; ceq rC,r11,r5
 *   shufb rD,rV,rA,rB ; stqd rD,0(r8) ; ai r8,r8,4 ; brz rC,loop
 * A block's per-sample volume, the same word n times (rV r9 or r6: the volume
 * or its sign flipped); 6% of the synth's lifted time at the Palace
 * (SPU_BBPROF, 2026-12-18). All but the last pass, which leaves the
 * temporaries as the loop does. Writes r5 and r8. */
static SYN_OWN uint32_t env_run(spu_context* ctx, int vreg)
{
    u128* r = ctx->gpr;
    const uint32_t n = r[11]._u32[0] - r[5]._u32[0];
    if (n < 2u || n > SYN_MAX_PASSES || (r[8]._u32[0] & 3u)) return 0;
    const uint32_t fast = n - 1u, v = r[vreg]._u32[0], p = r[8]._u32[0];
    uint8_t* const ls = ctx->ls;
    for (uint32_t i = 0; i < fast; i++) ls_set_w(ls, p + 4u * i, v);
    add_lanes(&r[5], fast);
    add_lanes(&r[8], fast * 4u);
    ctx->steps += fast;
    return fast;
}

/* A quadword of the local store as the lifted code holds it (word 0 the first big-endian word), and back. */
static inline u128 ls_q(const uint8_t* ls, uint32_t a)
{
    u128 v;
    a &= ~15u;
    for (int i = 0; i < 4; i++) v._u32[i] = ls_w(ls, a + 4u * (uint32_t)i);
    return v;
}
static inline void ls_set_q(uint8_t* ls, uint32_t a, u128 v)
{
    a &= ~15u;
    for (int i = 0; i < 4; i++) ls_set_w(ls, a + 4u * (uint32_t)i, v._u32[i]);
}

/* ---- 0x62B8-0x62D0: 0x6230 clears a block's two sums --------------------
 *   ai r4,r4,1 ; stqd r5,0x1000(r3) ; stqd r5,0xC00(r3) ; ceq r7,r82,r4 ; ai r3,r3,16 ; brz r7,0x62B8
 * All but the last pass. Writes r3 and r4. */
static SYN_OWN uint32_t sumclr_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    const uint32_t n = r[82]._u32[0] - r[4]._u32[0];
    if (n < 2u || n > SYN_MAX_PASSES) return 0;
    const uint32_t fast = n - 1u, p = r[3]._u32[0];
    const u128 v = r[5];
    uint8_t* const ls = ctx->ls;
    for (uint32_t i = 0; i < fast; i++) {
        ls_set_q(ls, p + 16u * i + 0x1000u, v);
        ls_set_q(ls, p + 16u * i + 0xC00u, v);
    }
    add_lanes(&r[3], fast * 16u);
    add_lanes(&r[4], fast);
    ctx->steps += fast;
    return fast;
}

/* ---- 0x68F8-0x6930: 0x6858 adds a block's sums to the core's -------------
 *   [r7+0xC00] += [r8], [r7+0x1000] += [r8+0x400] (fa), r7 and r8 a quadword on, r9 to r80.
 * All but the last pass. Writes r7, r8 and r9. */
static SYN_OWN uint32_t sumadd_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    const uint32_t n = r[80]._u32[0] - r[9]._u32[0];
    if (n < 2u || n > SYN_MAX_PASSES) return 0;
    const uint32_t fast = n - 1u, d = r[7]._u32[0], a = r[8]._u32[0];
    uint8_t* const ls = ctx->ls;
    for (uint32_t i = 0; i < fast; i++) {
        const uint32_t o = 16u * i;
        const u128 s0 = spu_fa(ls_q(ls, d + o + 0xC00u), ls_q(ls, a + o));
        const u128 s1 = spu_fa(ls_q(ls, d + o + 0x1000u), ls_q(ls, a + o + 0x400u));
        ls_set_q(ls, d + o + 0xC00u, s0);
        ls_set_q(ls, d + o + 0x1000u, s1);
    }
    add_lanes(&r[7], fast * 16u);
    add_lanes(&r[8], fast * 16u);
    add_lanes(&r[9], fast);
    ctx->steps += fast;
    return fast;
}

/* ---- 0x69B0-0x6A20: 0x6858's output, the sums interleaved and scaled -----
 * Each pass: the left and right sums' quadwords at r11+0xC00 and r11+0x1000 shuffled by r16 (LS 0x9580), times
 * four gains, the words at r10, r10+0x100, r10+21968 and r10+22224 (inserted into r12 by cwd masks of r1: words
 * 0 to 3 for an aligned r1); stored at r82. r10 a word on, r11 and r82 a quadword, r13 to r80. All but the last
 * pass. Writes r10, r11, r12, r13 and r82. */
static SYN_OWN uint32_t out_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    const uint32_t n = r[80]._u32[0] - r[13]._u32[0];
    if (n < 2u || n > SYN_MAX_PASSES || (r[1]._u32[0] & 15u) || (r[10]._u32[0] & 3u) ||
        r[15]._u32[0] != 21968u || r[14]._u32[0] != 22224u)
        return 0;
    const uint32_t fast = n - 1u, g = r[10]._u32[0], s = r[11]._u32[0], o = r[82]._u32[0];
    const u128 m = r[16];
    uint8_t* const ls = ctx->ls;
    u128 gv = r[12];
    for (uint32_t i = 0; i < fast; i++) {
        const uint32_t gi = g + 4u * i;
        gv._u32[0] = ls_w(ls, gi);
        gv._u32[1] = ls_w(ls, gi + 0x100u);
        gv._u32[2] = ls_w(ls, gi + 21968u);
        gv._u32[3] = ls_w(ls, gi + 22224u);
        const u128 x = spu_shufb(ls_q(ls, s + 16u * i + 0xC00u), ls_q(ls, s + 16u * i + 0x1000u), m);
        ls_set_q(ls, o + 16u * i, spu_fm(x, gv));
    }
    r[12] = gv;
    add_lanes(&r[10], fast * 4u);
    add_lanes(&r[11], fast * 16u);
    add_lanes(&r[13], fast);
    add_lanes(&r[82], fast * 16u);
    ctx->steps += fast;
    return fast;
}

/* ---- 0x75B8: 0x7418's loop on a block's 32 voices, the ones that did not change ----------------
 * For voice v (r90; r100 = 24v, r82 = r98 + 16v, r83 = r99 + 16v), each pass compares the voice's 24-byte entry in
 * the new table (r98 + 24v) with the old (r99 + 24v), bytes 0-5 and 8-15, and the 16 bytes at r82 + 0x300 with
 * r83 + 0x300, and calls a setter for each that differs. A voice where all are equal takes a path that only loads
 * and compares, then r90 += 1, r82 and r83 += 16, r100 += 24: nearly every voice of every round. Such a pass is
 * skipped here when the next voice's is one too, so the pass the lifted code runs after them, an unchanged
 * voice's, writes the same temporaries as the last one skipped would have, and the voice after a skip is never
 * the block's last. Writes r82, r83, r90 and r100. The tables of blocks 1 and 3 start 8 bytes into a quadword
 * (1304 a block): the loop reads each field at its own address all the same, so they are skipped too. */
static inline int vskip_same(const uint8_t* ls, uint32_t a, uint32_t b, uint32_t n)
{
    return a + n <= SPU_LS_SIZE && b + n <= SPU_LS_SIZE && !memcmp(ls + a, ls + b, n);
}
static SYN_OWN uint32_t vskip_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    uint32_t v = r[90]._u32[0];
    const uint32_t nw = r[98]._u32[0], ol = r[99]._u32[0];
    if (v >= 31u || r[100]._u32[0] != 24u * v || r[82]._u32[0] != nw + 16u * v || r[83]._u32[0] != ol + 16u * v)
        return 0;
    const uint8_t* const ls = ctx->ls;
#define VSAME(k) (vskip_same(ls, nw + 24u * (k), ol + 24u * (k), 6u) && \
                  vskip_same(ls, nw + 24u * (k) + 8u, ol + 24u * (k) + 8u, 8u) && \
                  vskip_same(ls, nw + 16u * (k) + 0x300u, ol + 16u * (k) + 0x300u, 16u))
    uint32_t n = 0;
    while (v + n + 1u < 32u && VSAME(v + n) && VSAME(v + n + 1u)) n++;
#undef VSAME
    if (!n) return 0;
    add_lanes(&r[90], n);
    add_lanes(&r[82], 16u * n);
    add_lanes(&r[83], 16u * n);
    add_lanes(&r[100], 24u * n);
    ctx->steps += 30u * n;
    return n;
}

/* ---- 0x8050: 0x7418's write-back loop, after the output's PUT ----------------
 * For voice v (r87; r85 = 24v, r88 = 208v, r89 = 1 << v in every lane) and each block k (base Bk = the word at
 * 0x1F8D0 + 21968k, the voice's resampler state V = Bk + 5136 + 208v), a pass calls 0x5AA0 -> 0x358, which stores
 * V's input offset (V + 0x94) in a stack slot (r1 + 0x30, 0x60, 0x50, 0x40 for k = 0-3) and returns the loop offset
 * (V + 0xA4 if it is not negative, else V + 0xA0); with V's base (V + 0x98) it writes base + offset and base + loop
 * offset as halfword pairs to the voice's table entry (0x23C70 + 1304k + 24v: + 0x14 and + 0x0C), and sets bit v of
 * r93, r92, r91, r90 (k = 0-3) when bit 0 of V's flags (V + 0x9C) is. Here the passes of voices v to 30, so that
 * the lifted code runs the last and leaves its temporaries as ever. Writes r85, r87, r88, r89, r90-r93. */
static SYN_OWN uint32_t wb_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    uint8_t* const ls = ctx->ls;
    const uint32_t v0 = r[87]._u32[0], sp = r[1]._u32[0], B0 = ls_w(ls, 0x1F8D0u);
    if (v0 >= 31u || r[85]._u32[0] != 24u * v0 || r[88]._u32[0] != 208u * v0 || r[89]._u32[0] != 1u << v0 ||
        r[42]._u32[0] != B0 || (sp & 15u) || sp < 0x100u || sp >= SPU_LS_SIZE ||
        B0 + 4u * 21968u > SPU_LS_SIZE || (B0 & 15u) ||
        r[97]._u32[0] != sp + 48u || r[102]._u32[0] != sp + 96u || r[101]._u32[0] != sp + 80u ||
        r[99]._u32[0] != sp + 64u || r[96]._u32[0] != 0x23C70u || r[105]._u32[0] != 0x23C80u ||
        r[98]._u32[0] != 0x24188u || r[100]._u32[0] != 0x24198u || r[106]._u32[0] != 0x246A0u ||
        r[107]._u32[0] != 0x246B0u || r[103]._u32[0] != 0x24BB8u || r[104]._u32[0] != 0x24BC8u ||
        r[94]._u32[0] != 27248u || r[95]._u32[0] != 0xC040u)
        return 0;
    static const uint32_t slot[4] = { 0x30u, 0x60u, 0x50u, 0x40u };
    static const uint8_t mreg[4] = { 93, 92, 91, 90 };
    uint32_t m[4] = { 0, 0, 0, 0 };
    for (uint32_t v = v0; v < 31u; v++)
        for (uint32_t k = 0; k < 4u; k++) {
            const uint32_t V = B0 + 21968u * k + 5136u + 208u * v, T = 0x23C70u + 1304u * k + 24u * v;
            const uint32_t off = ls_w(ls, V + 0x94u), base = ls_w(ls, V + 0x98u), a4 = ls_w(ls, V + 0xA4u);
            const uint32_t lp = (int32_t)a4 > -1 ? a4 : ls_w(ls, V + 0xA0u);
            ls_set_w(ls, sp + slot[k], off);
            ls_set_w(ls, T + 0x14u, base + off);
            ls_set_w(ls, T + 0x0Cu, base + lp);
            if (ls[V + 0x9Du] & 1u) m[k] |= 1u << v;
        }
    for (int k = 0; k < 4; k++)
        for (int l = 0; l < 4; l++) r[mreg[k]]._u32[l] |= m[k];
    const uint32_t n = 31u - v0;
    for (int l = 0; l < 4; l++) {
        r[87]._u32[l] += n;
        r[85]._u32[l] += 24u * n;
        r[88]._u32[l] += 208u * n;
        r[89]._u32[l] <<= n;
    }
    ctx->steps += 12u * n;
    return n;
}

/* ---- 0x84E8: 0x7418's loop on the voices' levels, after the write-back ----------------
 * A pass (r52 = 2j, voices v = 2j and 2j + 1) takes, for each block k (base Bk = the word at 0x1F8D0 + 21968k), each
 * voice's envelope value (Bk + 11792 + 40v + 0x24), times 32767 (fm), cfltu (scale 0), and stores its low halfword
 * at the voice's table entry + 6 (0x23C70 + 1304k + 24v + 6), then 0 there instead if bit 2 of the voice's flags
 * (halfword Bk + 5136 + 208v + 0x9C) is set. Here the passes j to 14, so that the lifted code runs the last and
 * leaves its temporaries as ever. Writes r40, r43-r52. */
static SYN_OWN uint32_t lvl_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    uint8_t* const ls = ctx->ls;
    const uint32_t j0 = r[52]._u32[0] / 2u, B0 = r[42]._u32[0];
    if ((r[52]._u32[0] & 1u) || j0 >= 15u || B0 != ls_w(ls, 0x1F8D0u) || B0 + 4u * 21968u > SPU_LS_SIZE ||
        r[40]._u32[0] != 0x23C76u + 48u * j0 || r[44]._u32[0] != B0 + 11868u + 80u * j0 ||
        r[43]._u32[0] != B0 + 33836u + 80u * j0 || r[45]._u32[0] != B0 + 55804u + 80u * j0 ||
        r[46]._u32[0] != B0 + 77772u + 80u * j0 || r[51]._u32[0] != 208u + 416u * j0 ||
        r[47]._u32[0] != B0 + 5500u + 416u * j0 || r[48]._u32[0] != B0 + 27260u + 416u * j0 ||
        r[49]._u32[0] != B0 + 49228u + 416u * j0 || r[50]._u32[0] != B0 + 71196u + 416u * j0 ||
        r[84]._u32[0] != 0x46FFFE00u || r[41]._u32[0] != 0u)
        return 0;
    for (uint32_t v = 2u * j0; v < 30u; v++)
        for (uint32_t k = 0; k < 4u; k++) {
            const uint32_t B = B0 + 21968u * k, T = 0x23C76u + 1304u * k + 24u * v;
            const float x = syn_f(ls_w(ls, B + 11792u + 40u * v + 0x24u)) * 32767.0f;
            const uint32_t u = !(x > 0.0f) ? 0u : x >= 4294967296.0f ? 0xFFFFFFFFu : (uint32_t)x;
            const uint32_t h = (ls[(B + 5136u + 208u * v + 0x9Du) & SPU_LS_MASK] & 2u) ? 0u : u & 0xFFFFu;
            ls[T] = (uint8_t)(h >> 8);
            ls[T + 1u] = (uint8_t)h;
        }
    const uint32_t n = 15u - j0;
    add_lanes(&r[52], 2u * n);
    add_lanes(&r[40], 48u * n);
    add_lanes(&r[44], 80u * n); add_lanes(&r[43], 80u * n); add_lanes(&r[45], 80u * n); add_lanes(&r[46], 80u * n);
    add_lanes(&r[51], 416u * n);
    add_lanes(&r[47], 416u * n); add_lanes(&r[48], 416u * n); add_lanes(&r[49], 416u * n); add_lanes(&r[50], 416u * n);
    ctx->steps += 4u * n;
    return n;
}

/* ---- 0x2C20-0x2C50: the gain ramp --------------------------------------
 *   fa r30,r9,r5 ; lqd r32,0(r7) ; ai r8,r8,-1 ; cwd r28,0(r7)
 *   fcgt r31,r30,r13 ; rotqby r29,r32,r7 ; selb r5,r30,r13,r31
 *   fm r27,r29,r5 ; shufb r25,r27,r32,r28 ; stqd r25,0(r7) ; ai r7,r7,4
 *   brnz r8,0x2C20
 * r5 steps by r9 up to r13 (1.0 in the game), and each word at r7 is
 * multiplied by it. Writes r5, r7 and r8.
 * Once a pass leaves r5 as it found it (bit for bit), every later pass does
 * too: the ramp is done (in the game r5 has reached 1.0), and the rest of the
 * words only take the multiply by its word 0, with no pass waiting on the
 * last. */
static SYN_OWN uint32_t gain_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    const uint32_t n = r[8]._u32[0];
    if (n < 2u || n > SYN_MAX_PASSES || (r[7]._u32[0] & 3u)) return 0;
    const uint32_t fast = n - 1u;
    const u128 r9 = r[9], r13 = r[13];
    u128 r5 = r[5];
    uint32_t p = r[7]._u32[0];
    uint8_t* const ls = ctx->ls;
    for (uint32_t i = 0; i < fast; i++, p += 4u) {
        const u128 r30 = spu_fa(r9, r5);
        const u128 n5 = syn_sel_gt(r30, r13);
        if (memcmp(&n5, &r5, sizeof r5) == 0) {
            const float g = r5._f32[0];
            const uint32_t cnt = fast - i, off = p & SPU_LS_MASK;
            if (off + 4u * cnt <= SPU_LS_MASK + 1u) {
                uint8_t* const q = ls + off;
                /* Four +0 words at once stay +0 (fm with a zero factor gives +0): neither the
                 * multiply nor the store. (-0 becomes +0, so it takes the multiply.) */
                uint32_t k = 0;
                for (; k + 4u <= cnt; k += 4u) {
                    if (syn_zero16(q + 4u * k)) continue;
                    for (uint32_t j = k; j < k + 4u; j++) {
                        uint32_t w;
                        memcpy(&w, q + 4u * j, 4);
                        w = SPU_BSWAP32(syn_w(syn_fm1(syn_f(SPU_BSWAP32(w)), g)));
                        memcpy(q + 4u * j, &w, 4);
                    }
                }
                for (; k < cnt; k++) {
                    uint32_t w;
                    memcpy(&w, q + 4u * k, 4);
                    w = SPU_BSWAP32(syn_w(syn_fm1(syn_f(SPU_BSWAP32(w)), g)));
                    memcpy(q + 4u * k, &w, 4);
                }
            } else {
                for (uint32_t k = 0; k < cnt; k++, p += 4u) ls_set_w(ls, p, syn_w(syn_fm1(syn_f(ls_w(ls, p)), g)));
            }
            if (syn_stats_on()) s_gain_flat += cnt;
            break;
        }
        r5 = n5;
        ls_set_w(ls, p, syn_w(syn_fm1(syn_f(ls_w(ls, p)), r5._f32[0])));
    }
    r[5] = r5;
    add_lanes(&r[7], fast * 4u);
    add_lanes(&r[8], 0u - fast);
    ctx->steps += fast;
    return fast;
}

/* ---- 0x63C8-0x6408: the pan --------------------------------------------
 *   ai r8,r8,1 ; lqd r52,0(r7) ; lqd r49,0xC00(r6) ; ceq r45,r82,r8
 *   lqd r50,0x1000(r6) ; rotqby r51,r52,r7 ; ai r7,r7,4
 *   shufb r48,r51,r51,r11 ; fma r47,r48,r9,r50 ; fma r46,r48,r10,r49
 *   stqd r47,0x1000(r6) ; stqd r46,0xC00(r6) ; ai r6,r6,16 ; brz r45,0x63C8
 * r11 splats word 0 (0x00010203 in each word). Writes r6, r7 and r8. */
/* SYN_VOICE_DUMP=<s> (debug): every <s> seconds, one round of each voice block's 32 voices as the pan
 * finds them (r83 the block's base, r80 the voice): the voice's 40-byte state at base + 11824 + 40v and
 * its resampler's 208 bytes at base + 5136 + 208v, in hex, to the log ([syn-voice]). To see what the
 * voices that play silence are doing. */
/* (weak: the host test has no guest memory) */
extern uint8_t* vm_base __attribute__((weak));

static void syn_voice_dump(spu_context* ctx)
{
    static int every = -1;
    if (every < 0) { const char* e = getenv("SYN_VOICE_DUMP"); every = e ? atoi(e) : 0; }
    if (every <= 0) return;
    static time_t next; static uint32_t armed_base = ~0u; static int armed;
    const uint32_t base = ctx->gpr[83]._u32[0], v = ctx->gpr[80]._u32[0];
    const time_t now = time(NULL);
    if (!armed && v == 0 && now >= next) {
        armed = 1; armed_base = base; next = now + every;
        /* the report the synth PUTs each round (0x8868: 5376 bytes from 0x23C70 to the EA in 0x20B00's
         * word 0), as the SPU has it and as the PPU's memory has it */
        const uint8_t* ls = ctx->ls;
        const uint32_t ea = ((uint32_t)ls[0x20B00] << 24) | ((uint32_t)ls[0x20B01] << 16) | ((uint32_t)ls[0x20B02] << 8) | ls[0x20B03];
        char l2[600]; int m = snprintf(l2, sizeof l2, "[syn-report] t=%ld ea=%08X ls=", (long)now, ea);
        for (uint32_t k = 0; k < 96; k++) m += snprintf(l2 + m, sizeof l2 - m, "%02x", ls[0x23C70 + k]);
        m += snprintf(l2 + m, sizeof l2 - m, " mem=");
        if (vm_base && ea) for (uint32_t k = 0; k < 96; k++) m += snprintf(l2 + m, sizeof l2 - m, "%02x", vm_base[ea + k]);
        fprintf(stderr, "%s\n", l2);
    }
    if (!armed || v >= 32) return;
    char line[1800]; int n = snprintf(line, sizeof line, "[syn-voice] t=%ld base=%05X v=%02u st=", (long)now, base, v);
    for (uint32_t k = 0; k < 40; k++) n += snprintf(line + n, sizeof line - n, "%02x", ctx->ls[(base + 11824u + 40u * v + k) & SPU_LS_MASK]);
    n += snprintf(line + n, sizeof line - n, " env=");
    for (uint32_t k = 0; k < 40; k++) n += snprintf(line + n, sizeof line - n, "%02x", ctx->ls[(base + 11792u + 40u * v + k) & SPU_LS_MASK]);
    n += snprintf(line + n, sizeof line - n, " pitch=");
    for (uint32_t k = 0; k < 4; k++) n += snprintf(line + n, sizeof line - n, "%02x", ctx->ls[(base + 13072u + 4u * v + k) & SPU_LS_MASK]);
    n += snprintf(line + n, sizeof line - n, " g800=");
    for (uint32_t k = 0; k < 16; k++) n += snprintf(line + n, sizeof line - n, "%02x", ctx->ls[(base + 0x800u + 16u * v + k) & SPU_LS_MASK]);
    n += snprintf(line + n, sizeof line - n, " gA00=");
    for (uint32_t k = 0; k < 16; k++) n += snprintf(line + n, sizeof line - n, "%02x", ctx->ls[(base + 0xA00u + 16u * v + k) & SPU_LS_MASK]);
    n += snprintf(line + n, sizeof line - n, " vs=");
    for (uint32_t k = 0; k < 208; k++) n += snprintf(line + n, sizeof line - n, "%02x", ctx->ls[(base + 5136u + 208u * v + k) & SPU_LS_MASK]);
    {   /* the guest memory now at the block the voice last read (+0xC0 word 0) and the next two */
        const uint8_t* q = ctx->ls + ((base + 5136u + 208u * v + 0xC0u) & SPU_LS_MASK);
        const uint32_t ea = ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | q[3];
        n += snprintf(line + n, sizeof line - n, " mem@%08X=", ea);
        if (vm_base && ea) for (uint32_t k = 0; k < 48; k++) n += snprintf(line + n, sizeof line - n, "%02x", vm_base[ea + k]);
    }
    fprintf(stderr, "%s\n", line);
    if (v == 31 && base != armed_base) armed = 0;   /* a second block's round done too */
    else if (v == 31) armed_base = ~1u;              /* this block done: dump the next block's round, then stop */
}

static SYN_OWN uint32_t pan_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    syn_voice_dump(ctx);
    const uint32_t n = r[82]._u32[0] - r[8]._u32[0];
    if (n < 2u || n > SYN_MAX_PASSES || (r[7]._u32[0] & 3u)) return 0;
    for (int k = 0; k < 4; k++)
        if (r[11]._u32[k] != 0x00010203u) return 0;
    const uint32_t fast = n - 1u;
    const u128 r9 = r[9], r10 = r[10];
    if (syn_stats_on()) {
        int mute = 1;
        for (int k = 0; k < 4; k++) mute &= r9._f32[k] == 0.0f && r10._f32[k] == 0.0f;
        if (mute) s_pan_mute += fast;
        for (uint32_t i = 0; i < fast; i++) s_pan_zero += syn_f(ls_w(ctx->ls, r[7]._u32[0] + 4u * i)) == 0.0f;
    }
    uint32_t p = r[7]._u32[0], q = r[6]._u32[0];
    const uint8_t* const ls = ctx->ls;
#if defined(__aarch64__) && defined(SPU_FLOAT_SIMD)
    /* spu_fma (one vfmaq a sum), with the gains' zero lanes found once for the loop. */
    float32x4_t g9, g10;
    memcpy(&g9, &r9, 16);
    memcpy(&g10, &r10, 16);
    const uint32x4_t z9 = vceqzq_f32(g9), z10 = vceqzq_f32(g10);
#endif
    for (uint32_t i = 0; i < fast; i++, p += 4u, q += 16u) {
        /* four samples of 0 at once: fma's zero rule leaves the sums as they are */
        if (i + 4u <= fast && (p & SPU_LS_MASK) + 16u <= SPU_LS_SIZE) {
            uint32_t w4[4];
            memcpy(w4, ls + (p & SPU_LS_MASK), 16);
            if (syn_f(SPU_BSWAP32(w4[0])) == 0.0f && syn_f(SPU_BSWAP32(w4[1])) == 0.0f &&
                syn_f(SPU_BSWAP32(w4[2])) == 0.0f && syn_f(SPU_BSWAP32(w4[3])) == 0.0f) {
                i += 3u; p += 12u; q += 48u;
                continue;
            }
        }
        const uint32_t s = ls_w(ls, p);
        /* fma's zero rule: a zero sample leaves both sums as they are, bit for bit. A voice that
         * plays nothing is all zeros. (A float compare: a flushed denormal is a zero to fma too.) */
        if (syn_f(s) == 0.0f) continue;
#if defined(__aarch64__) && defined(SPU_FLOAT_SIMD)
        {
            const u128 q49 = spu_ls_read128(ctx, q + 0xC00u), q50 = spu_ls_read128(ctx, q + 0x1000u);
            float32x4_t c49, c50;
            memcpy(&c49, &q49, 16);
            memcpy(&c50, &q50, 16);
            const float32x4_t s1 = vdupq_n_f32(syn_f(s));
            const float32x4_t a50 = vfmaq_f32(c50, s1, g9), a49 = vfmaq_f32(c49, s1, g10);
            const float32x4_t o50 = vbslq_f32(z9, c50, a50), o49 = vbslq_f32(z10, c49, a49);
            u128 w50, w49;
            memcpy(&w50, &o50, 16);
            memcpy(&w49, &o49, 16);
            spu_ls_write128(ctx, q + 0x1000u, w50);
            spu_ls_write128(ctx, q + 0xC00u, w49);
            continue;
        }
#endif
        u128 s4;
        s4._u32[0] = s4._u32[1] = s4._u32[2] = s4._u32[3] = s;
        const u128 r49 = spu_ls_read128(ctx, q + 0xC00u);
        const u128 r50 = spu_ls_read128(ctx, q + 0x1000u);
        spu_ls_write128(ctx, q + 0x1000u, spu_fma(s4, r9, r50));
        spu_ls_write128(ctx, q + 0xC00u, spu_fma(s4, r10, r49));
    }
    add_lanes(&r[6], fast * 16u);
    add_lanes(&r[7], fast * 4u);
    add_lanes(&r[8], fast);
    ctx->steps += fast;
    return fast;
}

/* ---- 0x1090: the resampler ---------------------------------------------
 * One output sample a pass (0x1090-0x1118): the table offsets from the
 * phase's fraction r88 (r90 + 4*(256+f), 4*f, 4*(511-f), 4*(255-f)), the
 * previous position r91 into word 3 of r80+0xA0, the phase r89 += r93, the
 * count r92 += 1 (the buffer ends when it reaches r85: 0x1260), then
 * fm/fma of the four history samples r86, r87, r82, r83 with the four table
 * words into the word at r81, and r81 += 4. At 0x1120: the new position and
 * fraction from cflts(r89, 165), and the step from the old position r11:
 *   1 (0x1138): if the input counter at r80+0x90 is past 27, refill (0x12B8);
 *     else the history moves up one (r87 = r86, r86 = r82, r82 = r83), r83 is
 *     the input sample at r80+0x10 + 4*counter, and the counter goes up one;
 *   0 or less (0x0FB0, to 0x1090): the history stays;
 *   2, 3, more: 0x1178, 0x11D4, the general path (lifted).
 * Registers the block writes: the loop's own (r81, r82, r83, r86, r87, r88,
 * r89, r91, r92), those written after the 0x1118 exit test (r64, r65) and those
 * of the step-1 and step-0 tails (r66-r72, r75, r43). The rest (r3-r28 but
 * r6, r84) every pass writes from 0x1090 on, before reading. */
static const uint8_t rs_regs[] = { 81, 82, 83, 86, 87, 88, 89, 91, 92, 64, 65, 66, 67, 68, 69, 70, 71, 72, 75, 43,
                                   0, 2, 6, 73 };

/* The phase (r89, r93) as the loop keeps it. As a u128 it lived on the stack: each
 * pass stored it as two 64-bit halves and read it back as one quadword, then stored
 * the sum as a quadword and read word 0 back -- two store-to-load forwarding stalls, a
 * third of the block's time on the console. In a NEON register the same per-lane adds
 * (spu_fa is a plain float add a lane) stay in the register. */
#if defined(__aarch64__)
typedef float32x4_t syn_ph;
static inline syn_ph ph_in(u128 a) { syn_ph v; memcpy(&v, &a, 16); return v; }
static inline u128 ph_out(syn_ph v) { u128 a; memcpy(&a, &v, 16); return a; }
static inline syn_ph ph_add(syn_ph a, syn_ph b) { return vaddq_f32(a, b); }
static inline int32_t ph_cflts165_w0(syn_ph v)
{
    int32_t w;
    __asm__("fcvtzs %w0, %s1, #8" : "=r"(w) : "w"(vgetq_lane_f32(v, 0)));
    return w;
}
#else
typedef u128 syn_ph;
static inline syn_ph ph_in(u128 a) { return a; }
static inline u128 ph_out(syn_ph v) { return v; }
static inline syn_ph ph_add(syn_ph a, syn_ph b) { return spu_fa(a, b); }
static inline int32_t ph_cflts165_w0(syn_ph v) { return syn_cflts165_w0(v); }
#endif

/* The fast loop of a finished voice in silence (resample_run, SPU_SYNTH_ENDED), a function of its own so
 * that its few variables stay in registers: inside resample_run the compiler had them on the stack, a
 * store and a reload of each a pass. The state in, the passes' results out. */
typedef struct {
    syn_ph r93, r89, r89_prev, z89_before, z89_after;
    int32_t p91; uint32_t r92w, s85, c, done;
    uint32_t f88, last_p91, ref_done, adv1, steps, nnorm, nref, shifts, c_any, c_norm, c_ref;
    int why, z_any, z_first, f88_valid, c1_any;
} rs_fast_t;
/* One pass of the fast loop, the phase n89 and its conversion n65w already in hand: what the passes
 * leave besides the phase chain itself. */
#define RS_FAST_PASS(n89_, n65w_, step_)                                                         \
    do {                                                                                         \
        last_p91 = (uint32_t)p91;                                                                \
        r92w++;                                                                                  \
        r89_prev = r89;                                                                          \
        r89 = (n89_);                                                                            \
        p91 = (n65w_) >> 8;                                                                      \
        f88 = (uint32_t)(n65w_) & 255u;                                                          \
        if ((step_) == 1) {                                                                      \
            c_any = c; c1_any = 1;                                                               \
            if ((int32_t)c > 27) { c_ref = c; ref_done = done + 1u; nref++; c = 0; steps += 120; } \
            else { c_norm = c; nnorm++; c++; steps += 1; }                                       \
            adv1++;                                                                              \
        } else {                                                                                 \
            zb = r89_prev; za = (n89_); z_first = done == 0; z_any = 1;                          \
            steps += 2;                                                                          \
        }                                                                                        \
    } while (0)

/* SPU_SYNTH_RS4 (live): 1 (default) the passes four at a time where none of the four can stop the
 * loop; 0 one at a time; 2 both, every SPU_NATIVE_SYNTH_EVERY-th call, compared ([spu-synth] rs4
 * lines; a mismatch turns the blocks off for the session). One pass at a time, each waited for its
 * phase's conversion (fcvtzs, float to integer) before its step test: 209 of the loop's 339 samples
 * on the Lite were on the instruction after it. Four at a time, the four phases are the same chain
 * of adds (each needs the last), converted in one vector instruction, and the four steps are
 * tested together. Same adds in the same order: the same bits. */
static int s_rs4_bad;
static int rs4_mode(void)
{
    static int m = 1;
    PS3_KNOB(m, ps3_env_int("SPU_SYNTH_RS4", 1));
    return s_rs4_bad ? 0 : m;
}
static SYN_OWN void rs_fast_loop_n(rs_fast_t* f, int four)
{
    syn_ph r89 = f->r89, r89_prev = f->r89_prev;
    const syn_ph r93 = f->r93;
    int32_t p91 = f->p91;
    uint32_t r92w = f->r92w, c = f->c, done = f->done, last_p91 = (uint32_t)p91, f88 = 0;
    uint32_t ref_done = 0, adv1 = 0, steps = 0, nnorm = 0, nref = 0, c_any = 0, c_norm = 0, c_ref = 0;
    int why = -1, z_any = 0, z_first = 0, c1_any = 0;
    syn_ph zb = f->z89_before, za = f->z89_after;
    const uint32_t s85 = f->s85, d0 = done;
#if defined(__aarch64__)
    if (four)
        while (done + 4u <= SYN_MAX_PASSES && (uint32_t)(s85 - r92w - 1u) >= 4u) {
            const syn_ph n1 = ph_add(r93, r89), n2 = ph_add(r93, n1), n3 = ph_add(r93, n2), n4 = ph_add(r93, n3);
            float32x4_t l = n1;
            l = vcopyq_laneq_f32(l, 1, n2, 0);
            l = vcopyq_laneq_f32(l, 2, n3, 0);
            l = vcopyq_laneq_f32(l, 3, n4, 0);
            int32_t w[4];
            vst1q_s32(w, vcvtq_n_s32_f32(l, 8));
            const int32_t s0 = (int32_t)((uint32_t)(w[0] >> 8) - (uint32_t)p91);
            const int32_t s1 = (int32_t)((uint32_t)(w[1] >> 8) - (uint32_t)(w[0] >> 8));
            const int32_t s2 = (int32_t)((uint32_t)(w[2] >> 8) - (uint32_t)(w[1] >> 8));
            const int32_t s3 = (int32_t)((uint32_t)(w[3] >> 8) - (uint32_t)(w[2] >> 8));
            if (s0 > 1 || s1 > 1 || s2 > 1 || s3 > 1) break;   /* the one-at-a-time loop stops there */
            RS_FAST_PASS(n1, w[0], s0); done++;
            RS_FAST_PASS(n2, w[1], s1); done++;
            RS_FAST_PASS(n3, w[2], s2); done++;
            RS_FAST_PASS(n4, w[3], s3); done++;
        }
#else
    (void)four;
#endif
    for (; done < SYN_MAX_PASSES; done++) {
        if (r92w + 1u == s85) { why = RS_END; break; }
        const syn_ph n89 = ph_add(r93, r89);
        const int32_t n65w = ph_cflts165_w0(n89);
        const int32_t n91w = n65w >> 8;
        const int32_t step = (int32_t)((uint32_t)n91w - (uint32_t)p91);
        if (step > 1) { why = step == 2 ? RS_ADV2 : step == 3 ? RS_ADV3 : RS_ADVN; break; }
        RS_FAST_PASS(n89, n65w, step);
    }
    f->r89 = r89; f->r89_prev = r89_prev; f->p91 = p91; f->r92w = r92w; f->c = c; f->done = done;
    f->f88 = f88; f->f88_valid = done != d0; f->last_p91 = last_p91; f->ref_done = ref_done; f->adv1 = adv1;
    f->steps = steps; f->nnorm = nnorm; f->nref = nref; f->shifts = adv1; f->c_any = c_any; f->c_norm = c_norm;
    f->c_ref = c_ref; f->why = why; f->z_any = z_any; f->z_first = z_first; f->z89_before = zb; f->z89_after = za;
    f->c1_any = c1_any;
}
static SYN_OWN void rs_fast_loop(rs_fast_t* f)
{
    const int m = rs4_mode();
    if (m != 2) { rs_fast_loop_n(f, m); return; }
    static unsigned long long n, checked;
    if (++n % syn_every()) { rs_fast_loop_n(f, 1); return; }
    rs_fast_t a, b;
    memcpy(&a, f, sizeof a);
    memcpy(&b, f, sizeof b);
    rs_fast_loop_n(&a, 0);
    rs_fast_loop_n(&b, 1);
    checked++;
    if (memcmp(&a, &b, sizeof a)) {
        s_rs4_bad = 1;
        fprintf(stderr, "[spu-synth] rs4 MISMATCH after %llu checks (done %u/%u, p91 %d/%d, c %u/%u): blocks off\n",
                checked, a.done, b.done, a.p91, b.p91, a.c, b.c);
    } else if ((checked & (checked - 1)) == 0 && checked >= 64) {
        fprintf(stderr, "[spu-synth] rs4 check: %llu compared, all the same\n", checked);
    }
    memcpy(f, &a, sizeof a);
}

static SYN_OWN uint32_t resample_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    /* The stack pointer's quadword slots (cwd r1,0 and cwd r1,12) are words 0
     * and 3, the table's words are aligned, as the rotates read them, and so
     * is r80, so an input sample is the word at its own address. */
    if ((r[1]._u32[0] & 0xFu) || (r[90]._u32[0] & 3u) || (r[80]._u32[0] & 3u)) return 0;
    const u128 r80q = r[80];
    const uint32_t s80 = r80q._u32[0], s90 = r[90]._u32[0], s85 = r[85]._u32[0];
    const uint32_t a90 = s80 + 0x90u, q90 = a90 & SPU_LS_MASK & ~0xFu;
    const uint32_t aA0w = ((s80 + 0xA0u) & ~0xFu) + 12u;
    uint8_t* const ls = ctx->ls;
    /* In the loop, word 0 alone of what the loop reads, as lanes of their
     * own: the phase moves all four lanes (one addps, its other lanes are
     * registers the block leaves), the rest is word 0. The registers are
     * made whole once at the end, from the last passes' phases and the
     * last four input quadwords, exactly as the passes leave them. Kept
     * whole, the history and the lanes did not fit the CPU's registers and
     * went to the stack and back every pass. */
    const u128 r91_in = r[91];
    syn_ph r89 = ph_in(r[89]), r89_prev = r89;
    const syn_ph r93 = ph_in(r[93]);
    uint32_t r81w = r[81]._u32[0], r92w = r[92]._u32[0];
    uint32_t f88 = r[88]._u32[0];
    int32_t p91 = (int32_t)r91_in._u32[0];
    float h86 = r[86]._f32[0], h87 = r[87]._f32[0], h82 = r[82]._f32[0], h83 = r[83]._f32[0];
    /* The input counter's quadword, as a step-1 pass reads it. Kept here: read
     * back right after the 4-byte store of the counter, a 16-byte load waits
     * for that store to reach the cache. Read again when an output store
     * lands in it. */
    u128 q90v = spu_ls_read128(ctx, a90);
    /* The last four step-1 passes' input quadwords and their r68, newest at
     * (m - 1) & 3, and the last such pass's r5. */
    u128 qin[4];
    uint32_t qa68[4] = { 0, 0, 0, 0 };
    u128 r5 = r[5], r5any = r[5], qin_n = r[67];
    uint32_t m = 0, nnorm = 0;
    /* A finished voice's refills (SPU_SYNTH_ENDED, below): how many, and the registers the last one leaves
     * that no later pass writes again. */
    uint32_t nref = 0;
    u128 ref_r2 = r[2], ref_r6 = r[6];
    static int ended_on = -1;
    PS3_KNOB(ended_on, ps3_env_int("SPU_SYNTH_ENDED", 1));
    /* The last step-0 pass's phases before and after it, and whether it was
     * the first pass (its r91 before is then the register's). */
    syn_ph z89_before = r89, z89_after = r89;
    int z_first = 0;
    uint32_t done = 0, steps = 0, adv1 = 0;
    int why = RS_CAP, any0 = 0;
    uint32_t any_silent = 0;
    /* A finished voice in silence (SPU_SYNTH_ENDED): the 0x200 flag with 1 and 2 already set (so a
     * refill writes them as they are), a zero history and its 28 input words zero (each refill clears
     * them again). Every pass then outputs +0 and reads a 0, and of its local-store writes only the
     * last value of each place stays: the outputs (all +0), 0xA0's word 3 (the last pass's old
     * position), the counter, and a refill's stack slots. So the passes are run here on the phase
     * and the counter alone and those places written once, at the end -- when none of them overlaps
     * another, checked first for the most passes the call can do. */
    {
        const uint32_t fl = q90v._u32[3] >> 16, sp = r[1]._u32[0];
        uint32_t maxp = s85 - r92w - 1u;
        if (maxp > SYN_MAX_PASSES) maxp = SYN_MAX_PASSES;
        int ok = ended_on && (fl & 0x200u) && (fl & 2u) && (!(fl & 0x100u) || (fl & 1u)) &&
                 h86 == 0.0f && h87 == 0.0f && h82 == 0.0f && h83 == 0.0f && (int32_t)maxp > 0;
        if (ok) {
            {
                const uint32_t in = (s80 + 0x10u) & SPU_LS_MASK;
                ok = in + 112u <= SPU_LS_SIZE && syn_zero112(ls + in); }
            const uint32_t o0 = r81w & SPU_LS_MASK, o1 = o0 + 4u * maxp;
            const uint32_t a0q = (s80 + 0xA0u) & SPU_LS_MASK & ~0xFu, in0 = (s80 + 0x10u) & SPU_LS_MASK;
#define SYN_APART(x0, x1) ((x1) <= o0 || (x0) >= o1)
            ok = ok && (r81w & 3u) == 0 && o1 <= SPU_LS_SIZE && SYN_APART(q90, q90 + 16u) && SYN_APART(a0q, a0q + 16u) &&
                 SYN_APART(in0, in0 + 112u) && SYN_APART((sp - 0x40u) & SPU_LS_MASK, ((sp - 0x40u) & SPU_LS_MASK) + 0x60u) &&
                 in0 + 112u <= SPU_LS_SIZE && q90 != a0q;
#undef SYN_APART
        }
        if (ok) {
            const uint32_t o0 = r81w;
            rs_fast_t f;
            f.r93 = r93; f.r89 = r89; f.r89_prev = r89_prev; f.z89_before = z89_before; f.z89_after = z89_after;
            f.p91 = p91; f.r92w = r92w; f.s85 = s85; f.c = q90v._u32[0]; f.done = done;
            rs_fast_loop(&f);
            /* the loop's state back, and the registers' sources as the passes leave them */
            const uint32_t k = f.done - done;
            r89 = f.r89; r89_prev = f.r89_prev; p91 = f.p91; r92w = f.r92w; r81w += 4u * k;
            f88 = f.f88_valid ? f.f88 : f88;
            if (f.z_any) { z89_before = f.z89_before; z89_after = f.z89_after; z_first = f.z_first; any0 = 1; }
            if (f.why >= 0) why = f.why;
            any_silent += k; adv1 += f.adv1; steps += f.steps;
            const uint32_t last_p91 = f.last_p91;
            const uint32_t ref_done = f.ref_done;
            if (f.c1_any) { q90v._u32[0] = f.c_any; r5any = q90v; }
            if (f.nnorm) { q90v._u32[0] = f.c_norm; r5 = q90v; qin_n = spu_il(0); nnorm += f.nnorm; }
            if (f.nref) { q90v._u32[0] = 28u; ref_r2 = q90v; nref += f.nref; ref_r2._u32[0] = f.c_ref; }
            for (uint32_t i = 0; i < f.shifts && i < 4u; i++) { qin[(m + i) & 3] = spu_il(0); qa68[(m + i) & 3] = 0; }
            m += f.shifts;
            done = f.done;
            const uint32_t c = f.c;
            /* the places' last values */
            ls_zero_w(ls, o0, r81w);
            if (done) ls_set_w(ls, aA0w, last_p91);
            if (nref) {
                const uint32_t sp = r[1]._u32[0];
                const u128 sp64 = spu_ai(r[1], -64);
                u128 r81q = r[81];
                for (int k = 0; k < 4; k++) r81q._u32[k] += 4u * ref_done;
                spu_ls_write128(ctx, sp - 0x10u, r80q);
                spu_ls_write128(ctx, sp + 0x10u, spu_link(0x12C0));
                spu_ls_write128(ctx, sp - 0x20u, r81q);
                spu_ls_write128(ctx, sp - 0x40u, r[1]);
                u128 r6v = spu_rotqbyi(ref_r2, 10);
                if (spu_andi(r6v, 256)._u32[0]) r6v = spu_ori(r6v, 1);
                ref_r6 = r6v;
                (void)sp64;
            }
            q90v._u32[0] = c;
            ls_set_w(ls, q90, c);
            if (syn_stats_on()) s_rs_fast += done;
        }
    }
    if (why == RS_CAP) for (; done < SYN_MAX_PASSES; done++) {
        if (r92w + 1u == s85) { why = RS_END; break; }
        const syn_ph n89 = ph_add(r93, r89);
        const int32_t n65w = ph_cflts165_w0(n89);
        const int32_t n91w = n65w >> 8;
        const int32_t step = (int32_t)((uint32_t)n91w - (uint32_t)p91);
        int refill = 0;
        if (step == 1) {
            if ((r81w & SPU_LS_MASK & ~0xFu) == q90) { why = RS_ALIAS; break; }
            if ((int32_t)q90v._u32[0] > 27) {
                /* A finished voice (bit 0x200 of the flags at +0x9C): 0x3A8 goes to 0xAA0 and only
                 * clears the input again; done here, the pass goes on (below). Any other refill
                 * reads and decodes a block: the lifted code's. */
                if (!ended_on || !((q90v._u32[3] >> 16) & 0x200u)) { why = RS_REFILL; break; }
                refill = 1;
            }
        } else if (step > 0) {
            why = step == 2 ? RS_ADV2 : step == 3 ? RS_ADV3 : RS_ADVN;
            break;
        }
        /* 0x1090-0x1118: only word 0 of the fm/fma chain is stored. */
        const uint32_t a8 = (f88 << 2) + s90, a17 = ((511u - f88) << 2) + s90, a15 = ((255u - f88) << 2) + s90;
        ls_set_w(ls, aA0w, (uint32_t)p91);
        /* The SPU's zero rule: fm with a zero factor gives +0, fma with one gives the sum it was
         * given. With the four history samples all zero -- a voice playing silence, nearly all of
         * them in the game (98% of the pan's samples are 0) -- the output is +0, table or not. */
        float t = 0.0f;
        const int silent = h86 == 0.0f && h87 == 0.0f && h82 == 0.0f && h83 == 0.0f;
        any_silent += silent;
        if (!silent) {
            t = syn_fm1(h86, syn_f(ls_w(ls, a8 + 0x400u)));
            t = syn_fma1(h87, syn_f(ls_w(ls, a8)), t);
            t = syn_fma1(h82, syn_f(ls_w(ls, a17)), t);
            t = syn_fma1(h83, syn_f(ls_w(ls, a15)), t);
        }
        ls_set_w(ls, r81w, syn_w(t));
        if ((r81w & SPU_LS_MASK & ~0xFu) == q90) q90v = spu_ls_read128(ctx, a90);
        r92w++;
        r81w += 4u;
        r89_prev = r89;
        r89 = n89;
        p91 = n91w;
        f88 = (uint32_t)n65w & 255u;
        if (refill) {
            /* 0x1120-0x1138 read the counter's quadword (r5), then 0x12B8 calls 0x3A8 with r3 = r80,
             * which on a finished voice (0x200) does, with the same helpers:
             *   its prologue's stores: r80 at sp - 0x10, the link 0x12C0 at sp + 0x10, r81 at
             *     sp - 0x20, r1 at sp - 0x40, and sp -= 64;
             *   r2 = the flags' quadword, r6 = it rotated by 10 (the flags in its preferred halfword),
             *     with 1 or'ed in (and stored) when 0x100 is set;
             *   0xAA0: the flags or 2 stored; 0xAC4: the 112 bytes from r80 + 0x10 cleared;
             *   0xAE0: the counter (word 0) 0; returns -1, sp back, r0/r80/r81 restored;
             * and 0x12C0 sees -1 (r73 = 0) and goes to 0x1540: the history moves up one with a 0. */
            const uint32_t sp = r[1]._u32[0];
            const u128 sp64 = spu_ai(r[1], -64);
            u128 r81q = r[81];
            for (int k = 0; k < 4; k++) r81q._u32[k] += 4u * (done + 1u);
            spu_ls_write128(ctx, sp - 0x10u, r80q);
            spu_ls_write128(ctx, sp + 0x10u, spu_link(0x12C0));
            spu_ls_write128(ctx, sp - 0x20u, r81q);
            spu_ls_write128(ctx, sp - 0x40u, r[1]);
            r5any = q90v;
            const u128 q2 = spu_ls_read128(ctx, a90);
            ref_r2 = q2;
            u128 r6v = spu_rotqbyi(q2, 10);
            if (spu_andi(r6v, 256)._u32[0]) {
                r6v = spu_ori(r6v, 1);
                spu_ls_write128(ctx, a90, spu_shufb(r6v, spu_ls_read128(ctx, a90), spu_chd(sp64, 12)));
            }
            ref_r6 = r6v;
            spu_ls_write128(ctx, a90, spu_shufb(spu_ori(r6v, 2), spu_ls_read128(ctx, a90), spu_chd(sp64, 12)));
            for (uint32_t k = 0; k < 112u; k++) ls[(s80 + 0x10u + k) & SPU_LS_MASK] = 0;
            spu_ls_write128(ctx, a90, spu_shufb(spu_il(0), spu_ls_read128(ctx, a90), spu_cwd(sp64, 0)));
            q90v = spu_ls_read128(ctx, a90);
            qin[m & 3] = spu_il(0);   /* rotated by anything: the 0 0x1540 shifts in */
            qa68[m & 3] = 0;
            m++;
            h87 = h86;
            h86 = h82;
            h82 = h83;
            h83 = 0.0f;
            nref++;
            steps += 120;   /* the calls, the clear's 112 back edges, the return to 0x1090 */
            adv1++;
        } else if (step == 1) {
            /* 0x1138-0x1174: r68 = (counter << 2) + r80; the quadword at
             * r68 + 0x10 rotated by r68 is the next input sample, its word 0
             * the word at r68 + 0x10; the counter goes up one in its word. */
            r5 = r5any = q90v;
            const uint32_t c = q90v._u32[0], a68 = (c << 2) + s80;
            qin_n = qin[m & 3] = spu_ls_read128(ctx, a68 + 0x10u);
            qa68[m & 3] = a68;
            m++;
            nnorm++;
            h87 = h86;
            h86 = h82;
            h82 = h83;
            h83 = syn_f(ls_w(ls, a68 + 0x10u));
            ls_set_w(ls, q90, c + 1u);
            q90v._u32[0] = c + 1u;
            steps += 1;   /* the back edge to 0x1090 */
            adv1++;
        } else {
            /* 0x0FB0-0x0FC8 */
            z89_before = r89_prev;
            z89_after = n89;
            z_first = done == 0;
            any0 = 1;
            steps += 2;   /* to 0x0FB0, and back to 0x1090 */
        }
    }
    if (syn_stats_on()) {
        s_rs_adv[0] += done - adv1;
        s_rs_adv[1] += adv1;
        s_rs_silent += any_silent;
        s_rs_stop[why]++;
    }
    if (!done) return 0;
    add_lanes(&r[81], 4u * done);
    add_lanes(&r[92], done);
    /* The history moves up one a step-1 pass: r87 = r86, r86 = r82,
     * r82 = r83, r83 = the input quadword rotated by its r68. */
    {
        u128 h[4] = { r[87], r[86], r[82], r[83] };   /* oldest first */
        const uint32_t n = m < 4 ? m : 4u;
        for (uint32_t k = 0; k < 4 - n; k++) h[k] = h[k + n];
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t s = (m - n + k) & 3u;
            h[4 - n + k] = spu_rotqby(qin[s], q_w0(qa68[s]));
        }
        r[87] = h[0]; r[86] = h[1]; r[82] = h[2]; r[83] = h[3];
    }
    const u128 n65 = syn_cflts165(ph_out(r89)), n91 = spu_rotmai(n65, -8);
    const u128 b91 = done == 1 ? r91_in : spu_rotmai(syn_cflts165(ph_out(r89_prev)), -8);
    r[88] = spu_andi(n65, 255);
    r[89] = ph_out(r89);
    r[91] = n91;
    r[64] = spu_ceqi(spu_sf(b91, n91), 1);
    r[65] = n65;
    if (m) r[66] = spu_cgti(r5any, 27);   /* (0x1138's test, also on a pass that refilled) */
    if (nref) {
        r[0] = spu_link(0x12C0);
        r[2] = ref_r2;
        r[6] = ref_r6;
        r[73] = spu_cgti(spu_il(-1), -1);
    }
    if (nnorm) {
        r[70] = spu_shli(r5, 2);
        r[71] = spu_cwd(r[1], 0);
        r[72] = spu_ai(r5, 1);
        r[68] = spu_a(r[70], r80q);
        u128 r69 = r5;
        r69._u32[0] = r[72]._u32[0];
        r[69] = r69;
        r[67] = qin_n;
    }
    if (any0) {
        const u128 zb = z_first ? r91_in : spu_rotmai(syn_cflts165(ph_out(z89_before)), -8);
        const u128 r3z = spu_sf(zb, spu_rotmai(syn_cflts165(ph_out(z89_after)), -8));
        r[75] = spu_ceqi(r3z, 2);
        r[43] = spu_cgti(r3z, 3);
    }
    ctx->steps += steps;
    return done;
}

/* ---- the check (SPU_NATIVE_SYNTH=2) ------------------------------------- */
static const uint8_t fill_regs[] = { 5 }, gain_regs[] = { 5, 7, 8 }, pan_regs[] = { 6, 7, 8 },
                     words_regs[] = { 5, 6 }, env_regs[] = { 5, 8 }, sumclr_regs[] = { 3, 4 },
                     sumadd_regs[] = { 7, 8, 9 }, out_regs[] = { 10, 11, 12, 13, 82 },
                     vskip_regs[] = { 82, 83, 90, 100 }, wb_regs[] = { 85, 87, 88, 89, 90, 91, 92, 93 },
                     lvl_regs[] = { 40, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52 };

static uint32_t syn_run(spu_context* ctx, int which)
{
    switch (which) {
    case SYN_FILL: return fill_run(ctx);
    case SYN_GAIN: return gain_run(ctx);
    case SYN_PAN: return pan_run(ctx);
    case SYN_WORDS: return words_run(ctx);
    case SYN_ENV1: case SYN_ENV4: return env_run(ctx, 9);
    case SYN_ENV2: case SYN_ENV3: return env_run(ctx, 6);
    case SYN_SUMCLR: return sumclr_run(ctx);
    case SYN_SUMADD: return sumadd_run(ctx);
    case SYN_OUT: return out_run(ctx);
    case SYN_VSKIP: return vskip_run(ctx);
    case SYN_WB: return wb_run(ctx);
    case SYN_LVL: return lvl_run(ctx);
    default: return resample_run(ctx);
    }
}

/* The block on the context, the interpreter on a copy for as many passes (each
 * from the loop's first instruction back to it), then the registers the block
 * writes and the local store compared. */
static void syn_check(spu_context* ctx, int which)
{
    static uint8_t* ls_copy;
    static unsigned long long checked[SYN_N], bad[SYN_N];
    const uint8_t* regs;
    int nregs;
    switch (which) {
    case SYN_FILL: regs = fill_regs; nregs = (int)sizeof fill_regs; break;
    case SYN_GAIN: regs = gain_regs; nregs = (int)sizeof gain_regs; break;
    case SYN_PAN: regs = pan_regs; nregs = (int)sizeof pan_regs; break;
    case SYN_WORDS: regs = words_regs; nregs = (int)sizeof words_regs; break;
    case SYN_ENV1: case SYN_ENV2: case SYN_ENV3: case SYN_ENV4: regs = env_regs; nregs = (int)sizeof env_regs; break;
    case SYN_SUMCLR: regs = sumclr_regs; nregs = (int)sizeof sumclr_regs; break;
    case SYN_SUMADD: regs = sumadd_regs; nregs = (int)sizeof sumadd_regs; break;
    case SYN_OUT: regs = out_regs; nregs = (int)sizeof out_regs; break;
    case SYN_VSKIP: regs = vskip_regs; nregs = (int)sizeof vskip_regs; break;
    case SYN_WB: regs = wb_regs; nregs = (int)sizeof wb_regs; break;
    case SYN_LVL: regs = lvl_regs; nregs = (int)sizeof lvl_regs; break;
    default: regs = rs_regs; nregs = (int)sizeof rs_regs; break;
    }
    if (!ls_copy && !(ls_copy = (uint8_t*)malloc(SPU_LS_SIZE))) { syn_run(ctx, which); return; }
    spu_context* c = (spu_context*)malloc(sizeof *c);
    if (!c) { syn_run(ctx, which); return; }
    memcpy(c, ctx, sizeof *c);
    memcpy(ls_copy, ctx->ls, SPU_LS_SIZE);
    c->ls = ls_copy;
    /* An image id nothing registered, as spu_diff_hook.c's check: the
     * interpreter finds no lifted function to rejoin. */
    c->image_id = 0x7FFF;
    const uint32_t passes = syn_run(ctx, which);
    const uint32_t a = syn_start[which];
    for (uint32_t i = 0; i < passes; i++) {
        if (spu_interp_run_until(c, a, a + 4u) != a + 4u || spu_interp_run_until(c, a + 4u, a) != a) {
            static int said;
            if (!said++)
                fprintf(stderr, "[spu-synth] %s check skipped: the interpreter stopped at 0x%X on pass %u\n",
                        syn_name[which], (unsigned)c->pc, i);
            free(c);
            return;
        }
    }
    if (!passes) { free(c); return; }
    checked[which]++;
    int reg = -1;
    for (int k = 0; k < nregs && reg < 0; k++)
        if (memcmp(&c->gpr[regs[k]], &ctx->gpr[regs[k]], sizeof(u128))) reg = regs[k];
    unsigned lsoff = SPU_LS_SIZE;   /* none */
    if (reg < 0 && memcmp(ls_copy, ctx->ls, SPU_LS_SIZE))
        for (unsigned i = 0; i < SPU_LS_SIZE; i++)
            if (ls_copy[i] != ctx->ls[i]) { lsoff = i; break; }
    const int mism = reg >= 0 || lsoff != SPU_LS_SIZE;
    if (mism) {
        bad[which]++;
        s_syn_bad[which] = 1;
        fprintf(stderr, "[spu-synth] %s MISMATCH after %u passes: register %d, LS 0x%X (0x40000: none); the "
                "block is off for the session\n", syn_name[which], passes, reg, lsoff);
        if (reg >= 0)
            fprintf(stderr, "[spu-synth]   r%d block %08X %08X %08X %08X, interpreter %08X %08X %08X %08X\n", reg,
                    ctx->gpr[reg]._u32[0], ctx->gpr[reg]._u32[1], ctx->gpr[reg]._u32[2], ctx->gpr[reg]._u32[3],
                    c->gpr[reg]._u32[0], c->gpr[reg]._u32[1], c->gpr[reg]._u32[2], c->gpr[reg]._u32[3]);
    }
    if (checked[which] == 1 || (checked[which] & (checked[which] - 1)) == 0 || mism)
        fprintf(stderr, "[spu-synth] %s: %llu checked, %llu mismatches\n", syn_name[which], checked[which],
                bad[which]);
    free(c);
}

static int syn_hook(spu_context* ctx, int which)
{
    const int mode = syn_mode();
    if (!mode || s_syn_bad[which] || !(syn_mask() & (1 << (which == SYN_WB ? 15 : which == SYN_LVL ? 16 : which))) || syn_slow(ctx)) return 0;
    if (mode == 2) {
        static unsigned tick[SYN_N];
        if (++tick[which] % syn_every() == 0) {
            syn_check(ctx, which);
            return 0;
        }
    }
    const uint32_t n = syn_run(ctx, which);
    if (syn_stats_on()) {
        s_calls[which]++;
        s_passes[which] += n;
        syn_stats_tick();
    }
    return 0;
}

/* ---- 0x6308-0x634C: a finished voice's whole call to the resampler --------------------
 * 6230's voice loop sets up the arguments (r3 = the voice, base + 5136 + 208v; r4 = n; r5 = its buffer;
 * r6 = its pitch, the word at base + 13072 + 4v) and calls 0x0D88. For a finished voice in silence
 * (resample_run's fast case, and the entry 0x0D88 -> 0x0E8C -> 0x0F54 -> 0x0F68 -> 0x1120 with a step of 0
 * there) the whole call is done here: the prologue's 16 stores, the passes, the refills' stack slots,
 * 0x1268's write-back of +0xA0 and +0xB0, and the epilogue's registers (r0 the link, r3 = 0, r80-r93 as
 * they were). Everything is worked out first; anything else returns 0 with nothing written, and the
 * lifted code makes the call. SPU_SYNTH_VOICE=0: off. Checked (SPU_NATIVE_SYNTH=2) against the
 * interpreter running 0x6308 to 0x634C. */
/* SPU_SYNTH_RSC (live): 1 (default) the finished voice's passes by stretches (spu_synth_rsc.h), the loop for what it
 * does not take; 0 the loop always; 2 both every SPU_NATIVE_SYNTH_EVERY-th call, compared ([spu-synth] rsc lines; a
 * mismatch turns the stretches off for the session). The fields voice_rs_run reads: the phase, the position, the
 * counter, the refills and the pass of the last, the steps. Phase and pitch are the same in the four words there. */
static int s_rsc_bad;
static unsigned long long s_rsc_n[2];   /* calls by the stretches, calls left to the loop */
static SYN_OWN int rsc_run(rs_fast_t* f, float x0, float d, uint32_t N)
{
    static int m = 1;
    PS3_KNOB(m, ps3_env_int("SPU_SYNTH_RSC", 1));
    if (!m || s_rsc_bad) return 0;
    rsc_out o;
    if (!rsc_solve(x0, d, f->p91, f->c, N, &o)) { s_rsc_n[1]++; return 0; }
    s_rsc_n[0]++;
    if (m == 2) {
        static unsigned long long n, checked;
        if (++n % syn_every() == 0) {
            rs_fast_t a;
            memcpy(&a, f, sizeof a);
            rs_fast_loop(&a);
            const float ax = syn_f(ph_out(a.r89)._u32[0]);
            checked++;
            if (a.why != RS_END || a.done != N || memcmp(&ax, &o.x, 4) || a.p91 != o.p || a.c != o.c ||
                a.nref != o.nref || (a.nref && a.ref_done != o.ref_done) || a.steps != o.steps) {
                s_rsc_bad = 1;
                fprintf(stderr, "[spu-synth] rsc MISMATCH after %llu checks (x0 %a d %a N %u: x %a/%a p %d/%d c %u/%u"
                                " nref %u/%u at %u/%u steps %u/%u): off\n", checked, (double)x0, (double)d, N,
                        (double)ax, (double)o.x, a.p91, o.p, a.c, o.c, a.nref, o.nref, a.ref_done, o.ref_done, a.steps,
                        o.steps);
                memcpy(f, &a, sizeof a);
                return 1;
            }
            if ((checked & (checked - 1)) == 0 && checked >= 64)
                fprintf(stderr, "[spu-synth] rsc check: %llu compared, all the same (%llu calls by stretches, %llu"
                                " by the loop)\n", checked, s_rsc_n[0], s_rsc_n[1]);
        }
    }
    { u128 xv; for (int i = 0; i < 4; i++) xv._u32[i] = syn_w(o.x); f->r89 = ph_in(xv); }
    f->p91 = o.p; f->c = o.c; f->nref = o.nref; f->ref_done = o.ref_done; f->steps = o.steps;
    f->done = N; f->why = RS_END;
    return 1;
}
static volatile int s_voice_bad;
#define VR_BAIL(k) (s_vbail[(k)]++, 0)
/* SYN_FREEZE (live; a change of the game's behaviour, chosen 2026-12-11): a finished voice (its history and
 * input all zero, the decoder's flags at +0x90 as voice_rs_run requires) is not resampled any more: its output
 * words are cleared and the prologue's stores made, but its input counter, position, phase and refill stay as
 * they are, until the game keys the voice again (which writes its state, so it is no longer finished).
 *   2 (default): every finished voice. 1: only those whose envelope keeps them silent for good (phase 6 done,
 *   phase 0); in the walking runs there were none. 0: off.
 * Series 58-59 (Erista, walking, SPU_NATIVE_SYNTH_STATS=1): ~120 voices finished at once; the game never lets
 * them go, it keys them again (far from their old read address 4 times in 5); the audible voices (the pan's
 * calls) the same with it (480,427) as without (479,478); the synth thread 30 -> 23 % of a core (rsc_run gone,
 * voice_rs_run 4.0 -> 2.5). Counted in [spu-synth] finished lines. */
static int syn_freeze_on(void)
{
    static int on = 2;
    PS3_KNOB(on, ps3_env_int("SYN_FREEZE", 2));
    return on;
}
static unsigned long long s_voice_frozen;
static inline uint32_t r83w(const spu_context* ctx) { return ctx->gpr[83]._u32[0]; }

static SYN_OWN int voice_rs_run(spu_context* ctx, int freeze)
{
    u128* r = ctx->gpr;
    uint8_t* const ls = ctx->ls;
    const u128 c80 = r[80], c82 = r[82], c83 = r[83], c84 = r[84];
    /* 0x6308-0x6348 */
    const u128 r40 = spu_mpyui(c80, 208), r39 = spu_mpyh(c80, spu_il(208));
    const u128 r41 = spu_a(c83, spu_shli(c80, 2));
    const u128 r35 = spu_ls_read128(ctx, r41._u32[0] + 13072u);
    const u128 pitch = spu_rotqby(r35, spu_a(r41, spu_il(13072)));
    const u128 V = spu_a(c83, spu_a(spu_a(r39, r40), spu_il(5136)));
    const uint32_t v = V._u32[0], n = c82._u32[0], buf = c84._u32[0], sp = r[1]._u32[0], sp2 = sp - 256u;
    if ((v & 0xFu) || (buf & 3u) || (sp & 0xFu) || (int32_t)n < 2 || n > SYN_MAX_PASSES ||
        v + 0xD0u > SPU_LS_SIZE || buf + 4u * n > SPU_LS_SIZE || sp + 0x20u > SPU_LS_SIZE || sp < 0x200u)
        return VR_BAIL(1);
    /* 0x0D88: active (0x0E8C), 0x0E8C: not the noise (0x0F54), 0x0F54: the old position > -1 */
    {
        const u128 r2 = spu_xsbh(spu_ceqbi(spu_rotqbyi(spu_ls_read128(ctx, v + 0xC0u), 4), 0));
        if (r2._u16[0] != 0) {
            /* an inactive voice: 0x0E18 clears its n output words, 0x0E38 sets r85 = 0, 0x0E40 returns
             * it (r3 = 0) with the registers back. Only the prologue's stores and the clear. */
            if (buf + 4u * n > sp - 0x100u && buf < sp + 0x20u) return VR_BAIL(2);
            const u128 c[16] = { r[85], r[80], r[81], r[83], spu_link(0x634C), r[82], r[84], r[86], r[87], r[88],
                                 r[89], r[90], r[91], r[92], r[93], r[1] };
            static const int16_t off[16] = { -0x60, -0x10, -0x20, -0x40, 0x10, -0x30, -0x50, -0x70, -0x80, -0x90,
                                             -0xA0, -0xB0, -0xC0, -0xD0, -0xE0, -0x100 };
            for (int k = 0; k < 16; k++) spu_ls_write128(ctx, sp + (uint32_t)(int32_t)off[k], c[k]);
            ls_zero_w(ls, buf, buf + 4u * n);
            r[0] = spu_link(0x634C);
            r[3] = spu_il(0);
            ctx->steps += n + 30u;
            s_voice_off++;
            return 1;
        }
        const u128 r6 = spu_xsbh(spu_ceqbi(spu_rotqbyi(spu_ls_read128(ctx, v + 0xC0u), 3), 0));
        if (r6._u16[0] == 0) return VR_BAIL(3);
    }
    const u128 A0 = spu_ls_read128(ctx, v + 0xA0u), B0 = spu_ls_read128(ctx, v + 0xB0u);
    const u128 r11 = spu_rotqbyi(A0, 12);
    if (!spu_cgti(r11, -1)._u32[0]) return VR_BAIL(4);
    if (!syn_zero16(&B0)) return VR_BAIL(5);   /* the history, all four samples 0 */
    /* 0x0F68 */
    const u128 r62 = spu_ila(0x10203);
    const u128 r93 = spu_shufb(pitch, pitch, r62);
    u128 r89 = spu_shufb(spu_rotqbyi(A0, 8), spu_rotqbyi(A0, 8), r62);
    /* 0x1120 */
    const u128 r65 = spu_cflts(r89, 165), r91 = spu_rotmai(r65, -8), r88 = spu_andi(r65, 255);
    const u128 r3s = spu_sf(r11, r91);
    const int32_t step0 = (int32_t)r3s._u32[0];
    if (step0 > 1) return VR_BAIL(6);   /* 0 (or back): straight to 0x1090; 1: a sample in first (below) */
    /* resample_run's fast case at 0x1090 */
    const u128 q90v = spu_ls_read128(ctx, v + 0x90u);
    const uint32_t fl = q90v._u32[3] >> 16;
    if (!((fl & 0x200u) && (fl & 2u) && (!(fl & 0x100u) || (fl & 1u)))) return VR_BAIL(7);
    {
        if (!syn_zero112(ls + v + 0x10u)) return VR_BAIL(8); }
    /* the places it writes, apart: the caller's frame, the refill's, the outputs, the voice */
#define VR_APART(a0, a1, b0, b1) ((a1) <= (b0) || (b1) <= (a0))
    {
        const uint32_t f0 = sp2 - 0x40u, f1 = sp + 0x20u, o0 = buf, o1 = buf + 4u * n;
        if (!VR_APART(f0, f1, o0, o1) || !VR_APART(f0, f1, v, v + 0xD0u) || !VR_APART(o0, o1, v, v + 0xD0u))
            return VR_BAIL(9);
    }
#undef VR_APART
    if (freeze) {   /* SYN_FREEZE: the prologue's stores and the cleared output, nothing else */
        const u128 c[16] = { r[85], r[80], r[81], r[83], spu_link(0x634C), r[82], r[84], r[86], r[87], r[88],
                             r[89], r[90], r[91], r[92], r[93], r[1] };
        static const int16_t off[16] = { -0x60, -0x10, -0x20, -0x40, 0x10, -0x30, -0x50, -0x70, -0x80, -0x90,
                                         -0xA0, -0xB0, -0xC0, -0xD0, -0xE0, -0x100 };
        for (int k = 0; k < 16; k++) spu_ls_write128(ctx, sp + (uint32_t)(int32_t)off[k], c[k]);
        ls_zero_w(ls, buf, buf + 4u * n);
        r[0] = spu_link(0x634C);
        r[3] = spu_il(0);
        ctx->steps += n + 30u;
        s_voice_frozen++;
        return 1;
    }
    /* a step of 1 at 0x1120: the input counter moves (0x1138) or, past 27, the refill (0x12B8, its stack
     * slots with r81 = the buffer) clears it -- a 0 into the history either way */
    uint32_t c0 = q90v._u32[0];
    int entry_ref = 0;
    if (step0 == 1) {
        if ((int32_t)c0 > 27) { entry_ref = 1; c0 = 0; }
        else c0++;
    }
    rs_fast_t f;
    memset(&f, 0, sizeof f);
    f.r93 = ph_in(r93); f.r89 = ph_in(r89); f.r89_prev = f.r89; f.z89_before = f.r89; f.z89_after = f.r89;
    f.p91 = (int32_t)r91._u32[0]; f.r92w = 0; f.s85 = n; f.c = c0; f.done = 0;
    if (!rsc_run(&f, syn_f(r89._u32[0]), syn_f(r93._u32[0]), n - 1u)) rs_fast_loop(&f);
    if (f.why != RS_END || f.done != n - 1u) return VR_BAIL(10);   /* a step of 2 or more: the lifted code's */
    /* the last pass (0x1090-0x111C, then out to 0x1260 before 0x1120) */
    const uint32_t p91_last = (uint32_t)f.p91;
    r89 = spu_fa(r93, ph_out(f.r89));
    /* ---- from here on, the writes ---- */
    const u128 c[16] = { r[85], r[80], r[81], r[83], spu_link(0x634C), r[82], r[84], r[86], r[87], r[88],
                         r[89], r[90], r[91], r[92], r[93], r[1] };
    static const int16_t off[16] = { -0x60, -0x10, -0x20, -0x40, 0x10, -0x30, -0x50, -0x70, -0x80, -0x90,
                                     -0xA0, -0xB0, -0xC0, -0xD0, -0xE0, -0x100 };
    for (int k = 0; k < 16; k++) spu_ls_write128(ctx, sp + (uint32_t)(int32_t)off[k], c[k]);
    ls_zero_w(ls, buf, buf + 4u * n);
    ls_set_w(ls, ((v + 0xA0u) & ~0xFu) + 12u, p91_last);
    if (f.nref || entry_ref) {
        u128 r81q = c84;
        const uint32_t rd = f.nref ? f.ref_done : 0u;
        for (int k = 0; k < 4; k++) r81q._u32[k] += 4u * rd;
        const u128 sp2q = spu_ai(r[1], -256);
        spu_ls_write128(ctx, sp2 - 0x10u, V);
        spu_ls_write128(ctx, sp2 + 0x10u, spu_link(0x12C0));
        spu_ls_write128(ctx, sp2 - 0x20u, r81q);
        spu_ls_write128(ctx, sp2 - 0x40u, sp2q);
    }
    ls_set_w(ls, v + 0x90u, f.c);
    /* 0x1260-0x1268: the position back to 0, the phase less it, the history (all 0) to +0xB0 */
    {
        const u128 sp2q = spu_ai(r[1], -256);
        const u128 a0 = spu_ls_read128(ctx, v + 0xA0u);
        const u128 q11 = spu_rotqbyi(a0, 12);
        const u128 r38 = spu_csflt(q11, 155), r39b = spu_ls_read128(ctx, v + 0xB0u);
        const u128 zq = spu_il(0);
        const u128 r35b = spu_shufb(zq, r39b, spu_cwd(sp2q, 0));
        const u128 r31 = spu_fs(r89, r38);
        const u128 r34 = spu_shufb(zq, r35b, spu_cwd(sp2q, 4));
        const u128 r93b = spu_shufb(r31, a0, spu_cwd(sp2q, 8));
        const u128 r30 = spu_shufb(zq, r34, spu_cwd(sp2q, 8));
        spu_ls_write128(ctx, v + 0xA0u, spu_shufb(spu_il(0), r93b, spu_cwd(sp2q, 12)));
        spu_ls_write128(ctx, v + 0xB0u, spu_shufb(zq, r30, spu_cwd(sp2q, 12)));
    }
    /* the epilogue's registers */
    r[0] = spu_link(0x634C);
    r[3] = spu_il(0);
    (void)r88; (void)p91_last;
    ctx->steps += f.steps + 2u * n + 40u;
    s_voice_calls++;
    return 1;
}


/* ---- 0x6308-0x6408: a finished or inactive voice's whole iteration of 6230's voice loop ----------------
 * After the call to 0x0D88 (voice_rs_run), the loop calls the envelope 0x2520 (r3 = its 40 bytes at
 * base + 11792 + 40v, r4 = n, r5 = the buffer), clears the voice's byte at base + 5335 + 208v when the
 * envelope's phase (its word at +0x20) is 0, and pans the buffer into the two sums (0x63C8). The relevés
 * of the voices (SYN_VOICE_DUMP) put them in two states: phase 6 with the halfword at +0x18 = 0 (0x25F4's
 * table sends that to the return), and phase 5 with the halfword at +0x0C = 1 (0x287C's table: the gain
 * ramp 0x2BE0) where the gain at +0x24 no longer moves (0.99998 + 2e-10 rounds back to itself). Either way
 * the buffer voice_rs_run left all +0 stays +0 (fm with a zero factor gives +0), the gain is stored back
 * as it was, and the pan of zero samples leaves the sums bit for bit (fma's zero rule). Phase 0 (0x2520
 * multiplies by +0) likewise. So the iteration is voice_rs_run, the gain's store, the voice's byte; the
 * registers after it are the loop's own (r80-r87, r1) and r0, r3, the rest dead at 0x6408 (the loop and the
 * epilogue write each before reading it). Any other envelope: 0 with nothing written, and the lifted code
 * runs the iteration. */
static SYN_OWN int voice_iter_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    uint8_t* const ls = ctx->ls;
    const uint32_t base = r[83]._u32[0], vi = r[80]._u32[0], n = r[82]._u32[0], buf = r[84]._u32[0];
    if (vi >= 32u) return 0;
    const uint32_t env = base + 11792u + 40u * vi, vb = base + 5335u + 208u * vi, sp = r[1]._u32[0];
    if ((env & 7u) || env + 40u > SPU_LS_SIZE || vb >= SPU_LS_SIZE || r[85]._u32[0] != env + 32u ||
        r[81]._u32[0] != vb || (int32_t)n < 2 || n > SYN_MAX_PASSES || buf + 4u * n > SPU_LS_SIZE)
        { s_iter_env[0]++; return 0; }
    /* the envelope's bytes apart from what voice_rs_run writes: the buffer, the frames, the voice */
#define VI_APART(a0, a1, b0, b1) ((a1) <= (b0) || (b1) <= (a0))
    {
        const uint32_t v = base + 5136u + 208u * vi;
        if (!VI_APART(env, env + 40u, buf, buf + 4u * n) || !VI_APART(env, env + 40u, sp - 0x180u, sp + 0x20u) ||
            !VI_APART(env, env + 40u, v, v + 0xD0u))
            { s_iter_env[1]++; return 0; }
    }
#undef VI_APART
    const uint32_t phase = ls_w(ls, env + 0x20u);
    const int32_t h18 = (int16_t)(ls_w(ls, env + 0x18u) >> 16), h0c = (int16_t)(ls_w(ls, env + 0x0Cu) >> 16);
    uint32_t gain = 0;
    int store_gain = 0;
    if (phase == 6u && h18 == 0) {
        /* 0x25A8: the table at 0x25F4, entry 2 = 0x2570, the return */
    } else if (phase == 5u && h0c == 1) {
        /* 0x2BE0: r9 = the step (+0x10), r5 = the gain (+0x24); r9 < 0 goes to 0x2D90 */
        const u128 r9 = q_w0(ls_w(ls, env + 0x10u)), g = q_w0(ls_w(ls, env + 0x24u));
        if (spu_fcgt(q_w0(0u), r9)._u32[0]) { s_iter_env[2]++; return 0; }
        const u128 g2 = syn_sel_gt(spu_fa(r9, g), spu_ilhu(0x3F80));
        if (g2._u32[0] != g._u32[0]) { s_iter_env[3]++; return 0; }   /* the ramp still moving */
        gain = g._u32[0]; store_gain = 1;
    } else if (phase == 0u) {
        /* 0x2520: each word times +0 */
    } else { s_iter_env[4]++; return 0; }
    const int fz = syn_freeze_on();   /* 1: phases 6 (done) and 0; 2: every finished voice */
    const int freeze = fz >= 2 || (fz == 1 && ((phase == 6u && h18 == 0) || phase == 0u));
    if (!voice_rs_run(ctx, freeze)) return 0;   /* nothing written; it counted why */
    /* (voice_rs_run wrote the buffer all +0: the envelope's multiply leaves it so) */
    if (store_gain) ls_set_w(ls, env + 0x24u, gain);
    if (phase == 0u) ls[vb & SPU_LS_MASK] = 0;   /* 0x6378-0x639C: the voice's byte from the phase's low byte */
    /* the pan of n zero samples: nothing. The registers 0x6408 reads are the loop's; r0 is 0x2520's link,
     * r3 its result (r12 = r4 = r82). */
    r[0] = spu_link(0x6378);
    r[3] = r[82];
    ctx->steps += 3u * n + 40u;
    s_iter_done++;
    return 1;
}

/* 1: the call is done (by the block, or by the interpreter after a mismatch); 0: the lifted code makes it */
static int voice_check(spu_context* ctx)
{
    static uint8_t* ls_copy;
    static unsigned long long checked, bad;
    if (!ls_copy && !(ls_copy = (uint8_t*)malloc(SPU_LS_SIZE))) return voice_iter_run(ctx);
    spu_context* c = (spu_context*)malloc(sizeof *c);
    if (!c) return voice_iter_run(ctx);
    memcpy(c, ctx, sizeof *c);
    memcpy(ls_copy, ctx->ls, SPU_LS_SIZE);
    c->ls = ls_copy;
    c->image_id = 0x7FFF;
    if (!voice_iter_run(ctx)) { free(c); return 0; }
    if (spu_interp_run_until(c, 0x6308u, 0x6408u) != 0x6408u) {
        static int said;
        if (!said++) fprintf(stderr, "[spu-synth] voice check skipped: the interpreter stopped at 0x%X\n", (unsigned)c->pc);
        free(c);
        return 1;   /* (the block's result stands) */
    }
    checked++;
    int reg = -1;
    static const uint8_t regs[] = { 0, 1, 3, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 91, 92, 93 };
    for (unsigned k = 0; k < sizeof regs && reg < 0; k++)
        if (memcmp(&c->gpr[regs[k]], &ctx->gpr[regs[k]], 16)) reg = regs[k];
    unsigned lsoff = SPU_LS_SIZE;
    if (reg < 0 && memcmp(ls_copy, ctx->ls, SPU_LS_SIZE))
        for (unsigned i = 0; i < SPU_LS_SIZE; i++) if (ls_copy[i] != ctx->ls[i]) { lsoff = i; break; }
    const int mism = reg >= 0 || lsoff != SPU_LS_SIZE;
    if (mism) {
        bad++;
        s_voice_bad = 1;
        fprintf(stderr, "[spu-synth] voice MISMATCH: register %d, LS 0x%X (0x40000: none); off for the session\n", reg, lsoff);
        if (reg >= 0)
            fprintf(stderr, "[spu-synth]   r%d block %08X %08X %08X %08X, interpreter %08X %08X %08X %08X\n", reg,
                    ctx->gpr[reg]._u32[0], ctx->gpr[reg]._u32[1], ctx->gpr[reg]._u32[2], ctx->gpr[reg]._u32[3],
                    c->gpr[reg]._u32[0], c->gpr[reg]._u32[1], c->gpr[reg]._u32[2], c->gpr[reg]._u32[3]);
        else if (lsoff != SPU_LS_SIZE)
            fprintf(stderr, "[spu-synth]   LS 0x%X block %02X interpreter %02X\n", lsoff, ctx->ls[lsoff], ls_copy[lsoff]);
        /* the interpreter's result is the right one: take it */
        memcpy(ctx->gpr, c->gpr, sizeof c->gpr);
        memcpy(ctx->ls, ls_copy, SPU_LS_SIZE);
    }
    if (checked == 1 || (checked & (checked - 1)) == 0 || mism)
        fprintf(stderr, "[spu-synth] voice: %llu checked, %llu mismatches\n", checked, bad);
    free(c);
    return 1;
}

/* SYN_VOICES_MAX=<n> (a measurement, not a fix; 0 = off): in each round of the voice loop, once n voices
 * have gone the full (lifted) way, a further active voice skips its iteration: nothing is resampled,
 * enveloped or panned, so it is silent and paused this round, its state untouched. A round starts again
 * when the first voice seen comes back. Every 10 s: the active voices a round, and how many skipped. */
static int syn_voices_max(void)
{
    static int n = -1;
    PS3_KNOB(n, ps3_env_int("SYN_VOICES_MAX", 0));
    return n;
}
static int voice_cap(spu_context* ctx)
{
    const int cap = syn_voices_max();
    if (cap <= 0) return voice_iter_run(ctx);
    static uint32_t first_key = 0xFFFFFFFFu;
    static unsigned in_round, rounds, active_sum, skipped_sum;
    static time_t next;
    const uint32_t key = (r83w(ctx) << 5) ^ ctx->gpr[80]._u32[0];
    if (first_key == 0xFFFFFFFFu) first_key = key;
    if (key == first_key) {
        rounds++; active_sum += in_round; in_round = 0;
        const time_t now = time(NULL);
        if (now >= next) {
            if (next && rounds)
                fprintf(stderr, "[spu-synth] SYN_VOICES_MAX=%d: %.1f active voices a round, %.1f skipped a round\n", cap,
                        (double)active_sum / rounds, (double)skipped_sum / rounds);
            rounds = active_sum = skipped_sum = 0;
            next = now + 10;
        }
    }
    if (voice_iter_run(ctx)) return 1;   /* finished or inactive: done natively */
    const uint32_t vi = ctx->gpr[80]._u32[0], n = ctx->gpr[82]._u32[0];
    if (++in_round <= (unsigned)cap || vi >= 32u || (int32_t)n < 2 || n > SYN_MAX_PASSES) return 0;
    /* skip the whole iteration 0x6308-0x6408: what voice_iter_run leaves at 0x6408 */
    ctx->gpr[0] = spu_link(0x6378);
    ctx->gpr[3] = ctx->gpr[82];
    ctx->steps += 40u;
    skipped_sum++;
    return 1;
}

int spu_hook_synth_voice(spu_context* ctx)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("SPU_SYNTH_VOICE", 1));
    const int mode = syn_mode();
    if (!on || !mode || s_voice_bad || syn_slow(ctx)) return 0;
    /* SYN_REVERB (default 0 since 2026-12-11, chosen by ear; 1: the game's reverb): 0x6858 renders four blocks of 32 voices, then runs
     * the effect 0x33A0 (a reverb whose delay lines are in main memory, 4-byte list DMAs) on the left sums
     * if the byte at block 0's base + 0x55C0 is not 0, and on the right sums if block 1's is not 0. Clearing
     * that byte before the check (the voice loop runs first) leaves the sound dry. */
    { static int rv = -1;
      PS3_KNOB(rv, ps3_env_int("SYN_REVERB", 0));
      if (!rv) {
          const uint32_t f = (r83w(ctx) + 0x55C0u) & SPU_LS_MASK;
          if (ctx->ls[f]) {
              static int said;
              if (!said++) fprintf(stderr, "[spu-synth] SYN_REVERB=0: the effect's byte at 0x%05X was 0x%02X, now 0\n",
                                   f, ctx->ls[f]);
              ctx->ls[f] = 0;
          }
      } }
    if (syn_voices_max() > 0) return voice_cap(ctx);
    if (mode == 2) {
        static unsigned tick;
        if (++tick % syn_every() == 0) {
            /* the check: the block on the context, the interpreter on a copy; on a mismatch the copy
             * (the right result) replaces the context */
            return voice_check(ctx);
        }
    }
    if (!syn_stats_on()) return voice_iter_run(ctx);
    /* SPU_NATIVE_SYNTH_STATS=1: each voice's run of finished rounds (keyed by its resampler's address v), and
     * how the run ends: the voice made inactive (the PPU's side let it go), or playing again with its read
     * address (v + 0xC0) near where the run began (the same sound going on: freezing it would have cut it) or
     * far from it (keyed again with another sound). And how far the read address moved during the runs. */
    static uint32_t streak[SPU_LS_SIZE >> 4], ea0[SPU_LS_SIZE >> 4];
    static unsigned long long n_off, n_same, n_new, len_off, len_same, len_new, moved;
    static time_t next;
    const uint32_t v = (r83w(ctx) + 5136u + 208u * ctx->gpr[80]._u32[0]) & SPU_LS_MASK;
    const unsigned long long f0 = s_voice_frozen, c0 = s_voice_calls, o0 = s_voice_off;
    const int done = voice_iter_run(ctx);
    const uint32_t ea = ls_w(ctx->ls, v + 0xC0u);
    if (s_voice_frozen != f0 || s_voice_calls != c0) {
        if (!streak[v >> 4]) ea0[v >> 4] = ea;
        streak[v >> 4]++;
    } else if (streak[v >> 4]) {
        const uint32_t d = ea - ea0[v >> 4];
        moved += d;
        if (s_voice_off != o0) { n_off++; len_off += streak[v >> 4]; }
        else if (d < 0x10000u) { n_same++; len_same += streak[v >> 4]; }
        else { n_new++; len_new += streak[v >> 4]; }
        streak[v >> 4] = 0;
    }
    const time_t now = time(NULL);
    if (now >= next) {
        static unsigned long long last;
        unsigned fin = 0, most = 0;
        for (uint32_t k = 0; k < (SPU_LS_SIZE >> 4); k++)
            if (streak[k]) { fin++; if (streak[k] > most) most = streak[k]; }
        const unsigned long long ends = n_off + n_same + n_new;
        if (next) fprintf(stderr, "[spu-synth] finished: %u voices now, the longest for %u rounds; runs ended: %llu inactive "
                          "(%.0f rounds), %llu playing on near (%.0f), %llu keyed again far (%.0f); read address moved "
                          "%.0f bytes a run; %.0f frozen calls/s\n", fin, most,
                          n_off, n_off ? (double)len_off / n_off : 0.0, n_same, n_same ? (double)len_same / n_same : 0.0,
                          n_new, n_new ? (double)len_new / n_new : 0.0, ends ? (double)moved / ends : 0.0,
                          (double)(s_voice_frozen - last) / 10.0);
        last = s_voice_frozen;
        next = now + 10;
    }
    return done;
}

int spu_hook_synth_fill(spu_context* ctx) { return syn_hook(ctx, SYN_FILL); }
int spu_hook_synth_gain(spu_context* ctx) { return syn_hook(ctx, SYN_GAIN); }
int spu_hook_synth_pan(spu_context* ctx) { return syn_hook(ctx, SYN_PAN); }
int spu_hook_synth_resample(spu_context* ctx) { return syn_hook(ctx, SYN_RESAMPLE); }
int spu_hook_synth_words(spu_context* ctx) { return syn_hook(ctx, SYN_WORDS); }
int spu_hook_synth_env1(spu_context* ctx) { return syn_hook(ctx, SYN_ENV1); }
int spu_hook_synth_env2(spu_context* ctx) { return syn_hook(ctx, SYN_ENV2); }
int spu_hook_synth_env3(spu_context* ctx) { return syn_hook(ctx, SYN_ENV3); }
int spu_hook_synth_env4(spu_context* ctx) { return syn_hook(ctx, SYN_ENV4); }
/* ---- 0x5B18-0x5B78: 0x7418 sets one of a voice's parameters ------------------------------
 * r3 the table, r4 the parameter (1 to 12), r5 the voice, r6 the value (word 0). A jump table at LS 0x5B44
 * picks the quadword (r3 + 2048 or 2560 + 16 * the voice) and the word in it (cwx of r1); the value goes
 * there and r7 = 0, which 0x5B78 returns. Lifted, each call took the indirect branch's trampoline: eight
 * calls a voice, 128 voices a round, 188 rounds a second. Mask bit 13 (SPU_NATIVE_SYNTH_MASK). Checked against
 * the interpreter with SPU_NATIVE_SYNTH=2 (every syn_every() calls): r7 and the local store. */
static volatile int s_reg_bad;
static int reg_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    const uint32_t idx = (uint32_t)((int32_t)(int16_t)(r[4]._u32[0] & 0xFFFFu) - 1);
    if (idx > 11u || (r[1]._u32[0] & 15u)) return 0;
    uint8_t* const ls = ctx->ls;
    uint32_t base, slot;
    switch (ls_w(ls, 0x5B44u + 4u * idx)) {
    case 0x5B80u: base = 2048u; slot = 0; break;
    case 0x5CB4u: base = 2048u; slot = 1; break;
    case 0x5C8Cu: base = 2048u; slot = 2; break;
    case 0x5C64u: base = 2048u; slot = 3; break;
    case 0x5C3Cu: base = 2560u; slot = 0; break;
    case 0x5C14u: base = 2560u; slot = 1; break;
    case 0x5BECu: base = 2560u; slot = 2; break;
    case 0x5BC4u: base = 2560u; slot = 3; break;
    default: return 0;
    }
    const int32_t v = (int32_t)(int16_t)(r[5]._u32[0] & 0xFFFFu);
    const uint32_t a = (r[3]._u32[0] + (uint32_t)v * 16u + base) & ~15u;
    ls_set_w(ls, a + 4u * slot, r[6]._u32[0]);
    memset(&r[7], 0, sizeof r[7]);
    ctx->steps += 4u;
    return 1;
}
/* A straight-line block against the interpreter (SPU_NATIVE_SYNTH=2): the block on the context, the interpreter on a
 * copy from start to end, then the registers given and the whole local store compared. On a mismatch the interpreter's
 * result is taken and *bad set (that block off for the session). Returns what run returned. */
static int blk_check(spu_context* ctx, const char* name, int (*run)(spu_context*), uint32_t start, uint32_t end,
                     const uint8_t* regs, int nregs, volatile int* bad_flag, unsigned long long* checked,
                     unsigned long long* bad)
{
    static uint8_t* ls_copy;
    if (!ls_copy && !(ls_copy = (uint8_t*)malloc(SPU_LS_SIZE))) return 0;
    spu_context* c = (spu_context*)malloc(sizeof *c);
    if (!c) return 0;
    memcpy(c, ctx, sizeof *c);
    memcpy(ls_copy, ctx->ls, SPU_LS_SIZE);
    c->ls = ls_copy;
    c->image_id = 0x7FFF;
    if (!run(ctx)) { free(c); return 0; }
    extern _Thread_local int g_spu_interp_no_rejoin;
    g_spu_interp_no_rejoin = 1;
    const uint32_t stopped = spu_interp_run_until(c, start, end);
    g_spu_interp_no_rejoin = 0;
    if (stopped != end) {
        static int said;
        if (!said++) fprintf(stderr, "[spu-synth] %s check skipped: the interpreter stopped at 0x%X\n", name, (unsigned)c->pc);
        free(c);
        return 1;
    }
    (*checked)++;
    int reg = -1;
    for (int k = 0; k < nregs && reg < 0; k++)
        if (memcmp(&c->gpr[regs[k]], &ctx->gpr[regs[k]], 16)) reg = regs[k];
    unsigned lsoff = SPU_LS_SIZE;
    if (memcmp(ls_copy, ctx->ls, SPU_LS_SIZE))
        for (unsigned i = 0; i < SPU_LS_SIZE; i++) if (ls_copy[i] != ctx->ls[i]) { lsoff = i; break; }
    const int mism = reg >= 0 || lsoff != SPU_LS_SIZE;
    if (mism) {
        (*bad)++;
        *bad_flag = 1;
        fprintf(stderr, "[spu-synth] %s MISMATCH: register %d, LS 0x%X (0x40000: none); off for the session\n", name,
                reg, lsoff);
        if (reg >= 0)
            fprintf(stderr, "[spu-synth]   r%d block %08X %08X %08X %08X, interpreter %08X %08X %08X %08X\n", reg,
                    ctx->gpr[reg]._u32[0], ctx->gpr[reg]._u32[1], ctx->gpr[reg]._u32[2], ctx->gpr[reg]._u32[3],
                    c->gpr[reg]._u32[0], c->gpr[reg]._u32[1], c->gpr[reg]._u32[2], c->gpr[reg]._u32[3]);
        else
            fprintf(stderr, "[spu-synth]   LS 0x%X block %02X interpreter %02X\n", lsoff, ctx->ls[lsoff], ls_copy[lsoff]);
        memcpy(ctx->gpr, c->gpr, sizeof c->gpr);
        memcpy(ctx->ls, ls_copy, SPU_LS_SIZE);
    }
    if (*checked == 1 || (*checked & (*checked - 1)) == 0 || mism)
        fprintf(stderr, "[spu-synth] %s: %llu checked, %llu mismatches\n", name, *checked, *bad);
    free(c);
    return 1;
}
static int reg_check(spu_context* ctx)
{
    static unsigned long long checked, bad;
    static const uint8_t regs[] = { 7 };
    return blk_check(ctx, "reg", reg_run, 0x5B18u, 0x5B78u, regs, 1, &s_reg_bad, &checked, &bad);
}

/* ---- 0x0468-0x09E8: 0x03A8 decodes a voice's next VAG frame ---------------------------------------
 * r80 the voice's decoder (the frame's 16 bytes at +0, 28 samples out at +0x10, the last two at +0x80), r42 the
 * frame's data (14 bytes, 28 nibbles, low then high), r7's low byte its header (shift, filter), r39 the word 1-3
 * of +0x90 to keep. Each sample: x = (nibble << 28) as a float times 2^-28 (csflt 127), times the shift's factor
 * (LS 0x9510); y = fma(c1, y[-2], fma(c0, y[-1], x)), c0 and c1 the filter's (0x94D0, 0x94F0). Stores the 28 y,
 * +0x80 = [y27, y26, its words 2-3], +0x90 = [0, r39's words 1-3]; r16 = 0, which 0x9E8 returns. Straight-line,
 * 360 lifted instructions a frame. Mask bit 14 (SPU_NATIVE_SYNTH_MASK). */
static volatile int s_dec_bad;
static inline u128 q_splat(uint32_t w) { u128 r; for (int i = 0; i < 4; i++) r._u32[i] = w; return r; }
static int dec_run(spu_context* ctx)
{
    u128* r = ctx->gpr;
    const uint32_t v = r[80]._u32[0], d = r[42]._u32[0];
    if ((v & 15u) || (r[1]._u32[0] & 15u) || v > SPU_LS_SIZE - 0xA0u) return 0;
    uint8_t* const ls = ctx->ls;
    const uint32_t hdr = r[7]._u32[0] & 0xFFu;
    const uint32_t shift = hdr & 15u, filter = (uint32_t)(((int32_t)(int8_t)hdr >> 4) & 15);
    const u128 F = q_splat(ls_w(ls, 0x9510u + 4u * shift));
    u128 c0, c1;
    memset(&c0, 0, sizeof c0); memset(&c1, 0, sizeof c1);
    c0._u32[0] = ls_w(ls, 0x94D0u + 4u * filter);
    c1._u32[0] = ls_w(ls, 0x94F0u + 4u * filter);
    const u128 hist = ls_q(ls, v + 0x80u);
    u128 y1, y2;
    memset(&y1, 0, sizeof y1); memset(&y2, 0, sizeof y2);
    y1._u32[0] = hist._u32[0];
    y2._u32[0] = hist._u32[1];
    uint32_t y[28];
    for (int j = 0; j < 7; j++) {
        const uint8_t b0 = ls[(d + 2u * (uint32_t)j) & SPU_LS_MASK], b1 = ls[(d + 2u * (uint32_t)j + 1u) & SPU_LS_MASK];
        u128 n;
        n._u32[0] = (uint32_t)b0 << 28; n._u32[1] = (uint32_t)(b0 >> 4) << 28;
        n._u32[2] = (uint32_t)b1 << 28; n._u32[3] = (uint32_t)(b1 >> 4) << 28;
        const u128 x = spu_fm(spu_csflt(n, 127), F);
        for (int k = 0; k < 4; k++) {
            u128 xs;
            memset(&xs, 0, sizeof xs);
            xs._u32[0] = x._u32[k];
            const u128 yn = spu_fma(c1, y2, spu_fma(c0, y1, xs));
            y[4 * j + k] = yn._u32[0];
            y2 = y1; y1 = yn;
            y2._u32[1] = y2._u32[2] = y2._u32[3] = 0;
            y1._u32[1] = y1._u32[2] = y1._u32[3] = 0;
        }
    }
    u128 nv = r[39];
    nv._u32[0] = 0;
    ls_set_q(ls, v + 0x90u, nv);
    for (int j = 0; j < 7; j++) {
        u128 o;
        for (int k = 0; k < 4; k++) o._u32[k] = y[4 * j + k];
        ls_set_q(ls, v + 0x10u + 16u * (uint32_t)j, o);
    }
    u128 h = hist;
    h._u32[0] = y[27];
    h._u32[1] = y[26];
    ls_set_q(ls, v + 0x80u, h);
    memset(&r[16], 0, sizeof r[16]);
    ctx->steps += 1u;
    return 1;
}
static int dec_check(spu_context* ctx)
{
    static unsigned long long checked, bad;
    static const uint8_t regs[] = { 16 };
    return blk_check(ctx, "dec", dec_run, 0x468u, 0x9E8u, regs, 1, &s_dec_bad, &checked, &bad);
}
int spu_hook_synth_dec(spu_context* ctx)
{
    const int mode = syn_mode();
    if (!mode || s_dec_bad || !(syn_mask() & (1 << 14)) || syn_slow(ctx)) return 0;
    if (mode == 2) {
        static unsigned tick;
        if (++tick % syn_every() == 0) return dec_check(ctx);
    }
    return dec_run(ctx);
}
int spu_hook_synth_reg(spu_context* ctx)
{
    const int mode = syn_mode();
    if (!mode || s_reg_bad || !(syn_mask() & (1 << 13)) || syn_slow(ctx)) return 0;
    if (mode == 2) {
        static unsigned tick;
        if (++tick % syn_every() == 0) return reg_check(ctx);
    }
    return reg_run(ctx);
}

int spu_hook_synth_sumclr(spu_context* ctx) { return syn_hook(ctx, SYN_SUMCLR); }
int spu_hook_synth_sumadd(spu_context* ctx) { return syn_hook(ctx, SYN_SUMADD); }
int spu_hook_synth_out(spu_context* ctx) { return syn_hook(ctx, SYN_OUT); }
int spu_hook_synth_vskip(spu_context* ctx) { return syn_hook(ctx, SYN_VSKIP); }
int spu_hook_synth_wb(spu_context* ctx) { return syn_hook(ctx, SYN_WB); }

/* ---- 0x7188 (with 0x4FD0): an effect's 34 parameter halfwords, new (r4) against old (r5), to its state (r3) ----
 * Called twice a round (0x7EF8, 0x7F10). When any halfword differs, each one that does is copied to the state at
 * + 68 + 2i (0x4FD0), and 13 words are worked out from them (h(k) the halfword at state + 68 + k, signed, csflt
 * scale 15): + 24 h4, + 28 h6, + 32 h8, + 36 h10, + 40 h12, + 64 h14, + 16 h16, + 20 h18, + 48 h60, + 52 h62,
 * + 56 h64, + 60 h66 (each / 32768), + 44 1 - h4 / 32768. Besides, the function keeps r0 at r1 + 0x10 (the caller's
 * link slot); the rest it writes is below r1, its frames. SPU_NATIVE_SYNTH=2: one call in 8 is worked out on a copy
 * as well, the lifted function runs, and the state is compared at the next call. */
static inline uint32_t ls_h(const uint8_t* ls, uint32_t a) { return (uint32_t)ls[a & SPU_LS_MASK] << 8 | ls[(a + 1u) & SPU_LS_MASK]; }
static void fx_run(uint8_t* ls, uint32_t D, uint32_t N, uint32_t O)
{
    int any = 0;
    for (uint32_t i = 0; i < 34u; i++)
        if (ls_h(ls, N + 2u * i) != ls_h(ls, O + 2u * i)) {
            any = 1;
            ls[(D + 68u + 2u * i) & SPU_LS_MASK] = ls[(N + 2u * i) & SPU_LS_MASK];
            ls[(D + 69u + 2u * i) & SPU_LS_MASK] = ls[(N + 2u * i + 1u) & SPU_LS_MASK];
        }
    if (!any) return;
#define FXH(k) ((float)(int16_t)ls_h(ls, D + 68u + (k)) * 0x1p-15f)
#define FXW(o, f) ls_set_w(ls, D + (o), syn_w(f))
    const float h4 = FXH(4);
    FXW(24, h4); FXW(28, FXH(6)); FXW(32, FXH(8)); FXW(36, FXH(10)); FXW(40, FXH(12)); FXW(64, FXH(14));
    FXW(16, FXH(16)); FXW(20, FXH(18)); FXW(48, FXH(60)); FXW(52, FXH(62)); FXW(56, FXH(64)); FXW(60, FXH(66));
    FXW(44, 1.0f - h4);
#undef FXH
#undef FXW
}
int spu_hook_synth_fx(spu_context* ctx)
{
    static int s_fx_bad;
    const int mode = syn_mode();
    if (!mode || s_fx_bad || !(syn_mask() & (1 << 17)) || syn_slow(ctx)) return 0;
    u128* r = ctx->gpr;
    uint8_t* const ls = ctx->ls;
    const uint32_t D = r[3]._u32[0], N = r[4]._u32[0], O = r[5]._u32[0], sp = r[1]._u32[0];
    if ((D | N | O) & 1u || D + 136u > SPU_LS_SIZE || N + 68u > SPU_LS_SIZE || O + 68u > SPU_LS_SIZE ||
        (sp & 15u) || sp + 0x20u > SPU_LS_SIZE)
        return 0;
    if (mode == 2) {
        static uint8_t want[136];
        static uint32_t want_d, pending;
        static unsigned long long checked, bad, tick;
        if (pending && pending == D) {
            pending = 0;
            checked++;
            if (memcmp(want, ls + want_d, 136)) {
                bad++; s_fx_bad = 1;
                for (uint32_t k = 0; k < 136u; k++)
                    if (want[k] != ls[want_d + k]) {
                        fprintf(stderr, "[spu-synth] fx MISMATCH at state + %u: %02X, lifted %02X\n", k, want[k],
                                ls[want_d + k]);
                        break;
                    }
            }
            if ((checked & (checked - 1)) == 0 || bad)
                fprintf(stderr, "[spu-synth] fx: %llu checked, %llu mismatches\n", checked, bad);
        }
        if (!pending && ++tick % 8u == 0u) {
            static uint8_t* cp;
            if (!cp && !(cp = (uint8_t*)malloc(SPU_LS_SIZE))) return 0;
            memcpy(cp, ls, SPU_LS_SIZE);
            fx_run(cp, D, N, O);
            memcpy(want, cp + D, 136);
            want_d = D; pending = D;
        }
        return 0;
    }
    fx_run(ls, D, N, O);
    ls_set_q(ls, sp + 0x10u, r[0]);
    r[3] = spu_il(0);
    ctx->steps += 40u;
    return 1;
}
int spu_hook_synth_lvl(spu_context* ctx) { return syn_hook(ctx, SYN_LVL); }

#include "spu_synth_engine.inc"

/*
 * ps3recomp - a native hook for Demon's Souls' audio mixer's inverse FFT
 * (spu_lifter.py --native-hook ADDR=SYMBOL: return 1 having done the
 * function's work, r1, r0 and the callee-saved registers as the function
 * leaves them; 0 runs the lifted function).
 *
 * The game's mixer (SPURS image 12, cellSurMixer's task) mixes in the
 * frequency domain. Each round (512 samples, 10.7 ms, ~94 a second) it turns
 * the 8 channels' spectra back into samples with the function at LS 0x57F0,
 * eight calls from the bus loop at 0x778C, and interleaves them for the
 * audio port (0x5C08). With SPU_MIX_TIME timers in the lifted code
 * (tools/spu_mix_time.py, tools/serie60.sh: build c59, Erista, walking) the
 * mixer was busy 137 ms a second, 104 of them in
 * these calls: 76 % of the thread, ~10 % of a core. Lifted, every value goes
 * through ctx->gpr and every local-store access swaps its four words one by
 * one; the same registers kept in locals (tools/spu_locals.py on the three
 * regions, build c60) was slower still (125 ms), too many registers for the
 * NEON file.
 *
 * 0x57F0(r3 = the half spectrum, 512 complex bins of float pairs, 4096 bytes;
 *        r4 = 512 samples out; r5 = a work area of two 4096-byte arrays;
 *        r6 = the 2048-byte overlap of the last call, or -1):
 *   0x57F0  the prologue (r80, r81, r0, r1 to the stack), r80 = r6, r81 = r4;
 *           the work arrays' addresses to LS 0x13030 / 0x13020;
 *   0x583C  the bins' real and imaginary parts to the two arrays (shufb with
 *           the masks at 0xFFF0 and 0x10000), 32 passes;
 *   0x58E0  the conjugate mirror into the arrays' upper halves (masks at
 *           0x10010-0x10040, the imaginary parts negated), 32 passes;
 *           then bin 512 from the last pair, and the addresses swapped;
 *   0x5230  the FFT's first radix-4 stage, then 0x4DF8 (its tail): stages 2
 *           to 4, 0x4A78 (a 4x4 transpose of the blocks the table at 0x12040
 *           names) and the last stage, 0x518C; twiddles at 0x10050-0x12030;
 *   0x59E0  the addresses swapped back; r6 == -1 goes to 0x5AA0 (a division
 *           by the spectrum, not taken by the bus: left to the lifted code);
 *   0x5A10  out = (the first 512 values + the overlap) / 1024, and the next
 *           512 values become the overlap, 32 passes; the epilogue.
 *
 * The hook runs those statements in their order on the same local-store
 * bytes (spu_ifft_body.inc), the registers in locals and a quadword loaded
 * and its words swapped at once, the stack stores included. Its float ops
 * come two ways: with the helpers (spu_fa, spu_fs, spu_fm, spu_fma, spu_fms),
 * every byte the lifted code's; or as plain float arithmetic, the SPU's
 * zero and infinity rules left out (see SPU_NATIVE_IFFT=2 below): the same
 * bytes but the sign of an exact zero. The helpers' rules were most of the
 * hook's time: on an x86 host, 19 us a call lifted, 12 with the helpers,
 * 5 plain; on the Erista (tools/serie60.sh), the eight calls a round 104 -> 70 ms a
 * second with the helpers (c61), 40 plain (c62): the mixer 137 -> 71 ms a
 * second, ~6.6 % of a core less. Not kept: the volatile registers r2-r79 as
 * the function leaves them (dead after a call, by the ABI); ctx->steps gets
 * the count of the region branches the lifted code takes (444).
 *
 * It leaves the call to the lifted code when r6 is -1, when an address is
 * not 16-byte aligned or a range leaves the local store, when the input, the
 * output, the work arrays, the overlap, the stack frames and the tables
 * (0xFFA0-0x12160, the addresses at 0x13020-0x1303F) are not all apart (so
 * the order of the reads and writes cannot matter), and when the lifted
 * code would leave its regions (the knobs and the pending-interrupt test of
 * SPU_RGOTO) or a local-store probe is on.
 *
 * SPU_NATIVE_IFFT (live): 2 (default) plain float arithmetic; 1 the helpers;
 * 0 runs the lifted function.
 * Test: runtime/spu/tests/test_spu_ifft_hook.c (the lifted regions, taken
 * from work/spu when the test is built, as the reference: 1 byte for byte,
 * 2 but the zeros' signs).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

extern volatile int   g_spu_goto_slow;
extern volatile int   g_yz_lockstep_on;
extern void* volatile g_pm_flow_ctx;

static int native_ifft_on(void)
{
    static int mode = 2;
    PS3_KNOB(mode, ps3_env_int("SPU_NATIVE_IFFT", 2));
    return mode;
}

/* The local store's quadword accessors, the address masked as spu_ls_read128 masks it. */
static inline __attribute__((always_inline)) u128 ifft_ld(const uint8_t* ls, uint32_t a)
{
    const uint8_t* p = ls + (a & (SPU_LS_MASK & ~0xFu));
    u128 v;
#if defined(__aarch64__)
    const uint8x16_t b = vrev32q_u8(vld1q_u8(p));
    memcpy(&v, &b, 16);
#else
    uint32_t w[4];
    memcpy(w, p, 16);
    for (int i = 0; i < 4; i++) v._u32[i] = __builtin_bswap32(w[i]);
#endif
    return v;
}
static inline __attribute__((always_inline)) void ifft_st(uint8_t* ls, uint32_t a, u128 v)
{
    uint8_t* p = ls + (a & (SPU_LS_MASK & ~0xFu));
#if defined(__aarch64__)
    uint8x16_t b;
    memcpy(&b, &v, 16);
    vst1q_u8(p, vrev32q_u8(b));
#else
    uint32_t w[4];
    for (int i = 0; i < 4; i++) w[i] = __builtin_bswap32(v._u32[i]);
    memcpy(p, w, 16);
#endif
}
#define LD(a)     ifft_ld(ls, (uint32_t)(a))
#define ST(a, v)  ifft_st(ls, (uint32_t)(a), (v))

static inline int ifft_apart(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1)
{
    return a1 <= b0 || b1 <= a0;
}


/* SPU_NATIVE_IFFT=1: the spu_* helpers, every byte as the lifted code writes it (the test checks it). */
#define IFFT_FN(n) n##_exact
#define FA  spu_fa
#define FS  spu_fs
#define FM  spu_fm
#define FMA spu_fma
#define FMS spu_fms
#include "spu_ifft_body.inc"
#undef IFFT_FN
#undef FA
#undef FS
#undef FM
#undef FMA
#undef FMS

/* SPU_NATIVE_IFFT=2: plain float arithmetic, one rounding for the fused ones as the helpers on arm64. The SPU's
 * rules it leaves out: a product with a zero operand is +0 (here its sign follows the operands), a fused
 * multiply-add with a zero factor gives the addend as it is (here addend + (+-0)), and an infinite operand of
 * fs/fms counts as the largest float. The values differ only there: the sign of an exact zero, or a sum
 * with an infinity, which finite audio samples never reach. */
typedef float ifft_v4 __attribute__((vector_size(16)));
static inline ifft_v4 ifft_v(u128 a) { ifft_v4 v; memcpy(&v, &a, 16); return v; }
static inline u128 ifft_q(ifft_v4 v) { u128 r; memcpy(&r, &v, 16); return r; }
static inline u128 ifft_fa(u128 a, u128 b) { return ifft_q(ifft_v(a) + ifft_v(b)); }
static inline u128 ifft_fs(u128 a, u128 b) { return ifft_q(ifft_v(a) - ifft_v(b)); }
static inline u128 ifft_fm(u128 a, u128 b) { return ifft_q(ifft_v(a) * ifft_v(b)); }
static inline u128 ifft_fma(u128 a, u128 b, u128 c)
{
#if defined(__aarch64__)
    float32x4_t x, y, z;
    memcpy(&x, &a, 16); memcpy(&y, &b, 16); memcpy(&z, &c, 16);
    z = vfmaq_f32(z, x, y);
    u128 r; memcpy(&r, &z, 16); return r;
#else
    const ifft_v4 x = ifft_v(a), y = ifft_v(b), z = ifft_v(c);
    ifft_v4 v;
    for (int i = 0; i < 4; i++) v[i] = __builtin_fmaf(x[i], y[i], z[i]);
    return ifft_q(v);
#endif
}
static inline u128 ifft_fms(u128 a, u128 b, u128 c) { return ifft_fma(a, b, ifft_q(-ifft_v(c))); }
/* SPU_IFFT_ZERO (live, mode 2 only): 1 (default) a silent channel skips its FFT (spu_ifft_body.inc), 0 off.
 * Every 2^16 calls, with SPU_IFFT_ZERO_STATS=1: how many were silent. */
static int ifft_zero_on(void)
{
    static int on = 1;
    PS3_KNOB(on, ps3_env_int("SPU_IFFT_ZERO", 1));
    return on;
}
static inline int ifft_is_zero(const uint8_t* p, uint32_t n)
{
#if defined(__aarch64__)
    uint64x2_t acc = vdupq_n_u64(0);
    for (uint32_t i = 0; i + 64u <= n; i += 64u)
        acc = vorrq_u64(acc, vorrq_u64(vorrq_u64(vld1q_u64((const uint64_t*)(p + i)), vld1q_u64((const uint64_t*)(p + i + 16))),
                                      vorrq_u64(vld1q_u64((const uint64_t*)(p + i + 32)), vld1q_u64((const uint64_t*)(p + i + 48)))));
    uint64_t t = vgetq_lane_u64(acc, 0) | vgetq_lane_u64(acc, 1);
    for (uint32_t i = n & ~63u; i < n; i++) t |= p[i];
    return t == 0;
#else
    uint64_t t = 0;
    for (uint32_t i = 0; i + 8u <= n; i += 8u) { uint64_t w; memcpy(&w, p + i, 8); t |= w; }
    for (uint32_t i = n & ~7u; i < n; i++) t |= p[i];
    return t == 0;
#endif
}
/* every call (mode 2) and the ones not silent: spu_audio_hle.c's silent rounds */
volatile unsigned g_ifft_calls, g_ifft_loud;
static void ifft_zero_count(int zero)
{
    g_ifft_calls++;
    g_ifft_loud += (unsigned)!zero;
    static int on = -1;
    if (on < 0) on = ps3_env_int("SPU_IFFT_ZERO_STATS", 0);
    if (!on) return;
    static unsigned calls, zeros;
    calls++; zeros += (unsigned)zero;
    if (calls == 65536u) {
        fprintf(stderr, "[spu-ifft] %u of %u calls silent (their FFT skipped)\n", zeros, calls);
        calls = zeros = 0;
    }
}
#define IFFT_ZERO_PATH
#define IFFT_FN(n) n##_fast
#define FA  ifft_fa
#define FS  ifft_fs
#define FM  ifft_fm
#define FMA ifft_fma
#define FMS ifft_fms
#include "spu_ifft_body.inc"
#undef IFFT_ZERO_PATH
#undef IFFT_FN
#undef FA
#undef FS
#undef FM
#undef FMA
#undef FMS

int spu_hook_mixer_ifft(spu_context* ctx)
{
    const int mode = native_ifft_on();
    return mode == 1 ? ifft_hook_exact(ctx) : mode >= 2 ? ifft_hook_fast(ctx) : 0;
}

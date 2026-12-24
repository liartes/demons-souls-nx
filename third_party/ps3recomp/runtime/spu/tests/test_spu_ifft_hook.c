/*
 * spu_ifft_hook.c's hook against the lifted function it stands for (LS 0x57F0
 * of Demon's Souls' SPU image 12 and the regions it calls, 0x5230 and 0x4A78),
 * on random local stores and arguments.
 *
 * Copy A runs the hook with the helpers (SPU_NATIVE_IFFT=1); copy B runs the
 * lifted 0x57F0 (its call to 0x5230, the tail jump to 0x4DF8 through the
 * trampoline, the call to 0x4A78). The whole local store, r0, r1, r80, r81
 * and the step count must agree. Copy F runs the plain-float hook
 * (SPU_NATIVE_IFFT=2): its bytes must be B's but for an exact zero's sign
 * (counted) or a relative 1e-5 (none so far). The masks pick whole words, as
 * the game's do: with bytes of different floats the shuffles make NaNs, whose
 * payload follows the operand order the compiler picks for a sum. Cases
 * the hook leaves to the lifted code (r6 = -1, an overlap, a misaligned
 * address) must return 0 and change nothing.
 *
 * The lifted regions are the game's code: they are taken from the lifted
 * image when the test is built, never kept in the tree.
 *
 * Build (x86-64 or arm64), from third_party/ps3recomp:
 *   python3 runtime/spu/tests/extract_regions.py \
 *       ../../work/spu/spu_0011_at_01822680/spu_recomp.c 57F0,5230,4A78 > /tmp/ifft_lifted.inc
 *   cc -std=gnu17 -O1 -I include -I runtime/spu -DLIFTED='"/tmp/ifft_lifted.inc"' \
 *      -o /tmp/test_spu_ifft_hook runtime/spu/tests/test_spu_ifft_hook.c -lm
 *
 * Exit code: 0 if all passed, 1 if any failed.
 */
#include "../spu_ifft_hook.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* What the hook and the lifted code read and the test never sets. */
volatile int   g_spu_goto_slow;
volatile int   g_yz_lockstep_on;
void* volatile g_pm_flow_ctx;
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*);
#if SPU_LS_PROBES
volatile int g_spu_ls_dbg;
void spu_ls_read_dbg(const spu_context* ctx, uint32_t lsa) { (void)ctx; (void)lsa; }
#endif

void spu_indirect_branch(spu_context* ctx) { (void)ctx; fprintf(stderr, "unexpected indirect branch\n"); exit(2); }
/* The trampoline until the call's return address (0x5230's tail jump to 0x4DF8). */
void spu_drain_call(spu_context* ctx, uint32_t return_pc)
{
    while (g_spu_trampoline_fn) {
        void (*fn)(spu_context*) = g_spu_trampoline_fn;
        g_spu_trampoline_fn = 0;
        fn(ctx);
    }
    if ((ctx->pc ^ return_pc) & SPU_LS_MASK) { fprintf(stderr, "drain: pc 0x%X, not 0x%X\n", ctx->pc, return_pc); exit(2); }
    ctx->drain_ret_pc = 0;
}

#include LIFTED

static uint32_t s_rng = 0x2468ACE1u;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }
static float rndf(void)
{
    switch (rnd() % 16u) {
    case 0: return 0.0f;
    case 1: return -0.0f;
    default: return ((float)(int32_t)rnd() / 2147483648.0f) * (float)(1u << (rnd() % 12u));
    }
}
static uint32_t word_mask(void)
{
    const uint32_t w = rnd() % 8u;
    return (4u * w) << 24 | (4u * w + 1u) << 16 | (4u * w + 2u) << 8 | (4u * w + 3u);
}
static void be32_put(uint8_t* ls, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(ls + a, &v, 4); }
static void bef_put(uint8_t* ls, uint32_t a, float f) { uint32_t v; memcpy(&v, &f, 4); be32_put(ls, a, v); }

int main(void)
{
    static spu_context a, b, f;
    long zsign = 0;
    double relmax = 0;
    int fails = 0, native = 0, cases = 1000;
    for (int c = 0; c < cases; c++) {
        memset(&a, 0, sizeof a);
        a.ls = a.ls_store;
        for (int i = 0; i < 128; i++)
            for (int w = 0; w < 4; w++) a.gpr[i]._u32[w] = rnd();
        for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) bef_put(a.ls, i, rndf());
        /* the tables: random shuffle masks and twiddles, block indices 0..63 */
        /* (masks that pick whole words of the two operands, as the game's do: no float made of pieces) */
        for (uint32_t i = 0xFFA0u; i < 0xFFE0u; i += 4) be32_put(a.ls, i, word_mask());
        for (uint32_t i = 0xFFF0u; i < 0x10050u; i += 4) be32_put(a.ls, i, word_mask());
        for (uint32_t i = 0x12040u; i < 0x12160u; i += 4) be32_put(a.ls, i, rnd() % 64u);
        const int shape = (int)(rnd() % 8u);
        uint32_t in = 0x25100u + 0x1000u * (rnd() % 8u), out = 0x13100u + 0x800u * (rnd() % 8u);
        uint32_t wk = 0x17100u, ov = 0x1F100u + 0x800u * (rnd() % 8u), sp = 0x3F000u + 0x10u * (rnd() % 64u);
        int expect = 1;
        if (shape == 1) { ov = 0xFFFFFFFFu; expect = 0; }            /* the division path: lifted */
        if (shape == 2) { out = wk + 0x1000u; expect = 0; }           /* overlap: lifted */
        if (shape == 3) { in += 4u; expect = 0; }                     /* misaligned: lifted */
        if (shape == 4) { in = ov - 0x1000u; expect = 0; }            /* the quadword after the input on the overlap */
        a.gpr[3]._u32[0] = in; a.gpr[4]._u32[0] = out; a.gpr[5]._u32[0] = wk; a.gpr[6]._u32[0] = ov;
        for (int w = 0; w < 4; w++) a.gpr[5]._u32[w] = wk;         /* il/iohl: all lanes */
        for (int w = 0; w < 4; w++) a.gpr[1]._u32[w] = sp - 0x10u * (uint32_t)w;
        a.gpr[0] = spu_link(0x77C4);
        a.host_depth = 1;
        if (shape == 5) a.int_enable = 1, a.event_mask = 1, a.event_status = 1, expect = 0;
        b = a;
        b.ls = b.ls_store;
        f = a;
        f.ls = f.ls_store;
        const int got = ifft_hook_exact(&a);      /* SPU_NATIVE_IFFT=1 */
        if (got != expect) {
            printf("case %d (shape %d): the hook returned %d, not %d\n", c, shape, got, expect);
            fails++;
            continue;
        }
        if (!got) {
            if (memcmp(a.ls_store, b.ls_store, SPU_LS_SIZE) || memcmp(a.gpr, b.gpr, sizeof a.gpr)) {
                printf("case %d (shape %d): returned 0 but changed the state\n", c, shape);
                fails++;
            }
            continue;
        }
        native++;
        b.event_status = 0;
        spu_0011_at_01822680_spu_func_000057F0(&b);
        int bad = 0;
        for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4)
            if (memcmp(a.ls_store + i, b.ls_store + i, 4)) {
                if (bad < 4) {
                    uint32_t x, y;
                    memcpy(&x, a.ls_store + i, 4); memcpy(&y, b.ls_store + i, 4);
                    printf("case %d: LS 0x%05X hook %08X lifted %08X\n", c, i, __builtin_bswap32(x), __builtin_bswap32(y));
                }
                bad++;
            }
        const int regs[4] = { 0, 1, 80, 81 };
        for (int k = 0; k < 4; k++)
            if (memcmp(&a.gpr[regs[k]], &b.gpr[regs[k]], 16)) { printf("case %d: r%d differs\n", c, regs[k]); bad++; }
        if (a.steps != b.steps) { printf("case %d: steps %u, lifted %u\n", c, (unsigned)a.steps, (unsigned)b.steps); bad++; }
        if (bad) { printf("case %d: %d differences\n", c, bad); fails++; }
        /* SPU_NATIVE_IFFT=2: the same bytes but where the SPU's float rules matter (the sign of an exact zero) or
         * a rounding apart (one fused rounding against the helpers' double sum off arm64), relative 1e-5 */
        if (ifft_hook_fast(&f) != 1) { printf("case %d: the fast hook returned 0\n", c); fails++; continue; }
        int fbad = 0;
        for (uint32_t i = 0; i < SPU_LS_SIZE; i += 4) {
            uint32_t x, y;
            memcpy(&x, f.ls_store + i, 4); memcpy(&y, b.ls_store + i, 4);
            if (x == y) continue;
            x = __builtin_bswap32(x); y = __builtin_bswap32(y);
            float fx, fy;
            memcpy(&fx, &x, 4); memcpy(&fy, &y, 4);
            if (fx == fy) { zsign++; continue; }        /* +0 and -0 */
            const double d = fabs((double)fx - (double)fy), m = fmax(fabs((double)fy), 1.0);
            if (d / m > relmax) relmax = d / m;
            if (!(d / m <= 1e-5)) {
                if (fbad < 4) printf("case %d: LS 0x%05X fast %g lifted %g\n", c, i, fx, fy);
                fbad++;
            }
        }
        if (fbad) { printf("case %d: %d differences in the fast hook\n", c, fbad); fails++; }
    }
    printf("fast hook: %ld zeros of the other sign, largest relative difference %g\n", zsign, relmax);
    printf("%d cases, %d by the hook, %d failed\n", cases, native, fails);
    return fails ? 1 : 0;
}

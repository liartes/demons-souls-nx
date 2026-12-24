/*
 * ps3recomp - a native block for a record copy loop
 * (spu_lifter.py --native-block ADDR-END=SYMBOL; see spu_ring_hook.c for the
 * contract: return 1 having done the work of the instructions from ADDR up to
 * END, with every register and local-store byte as they leave them, or 0 to
 * run them lifted).
 *
 * Demon's Souls' HighGraphics ring consumer (SPURS image 2), LS 0xB6F0-0xBA94,
 * in region 0xAB30: a loop that appends 132-byte records to a list in local
 * store. A pass of it (229 statements, no branch but the back edge, brz r73
 * at 0xBA94):
 *     the word r54 at r16 (the record's header);
 *     p = the word at r83 + 8 (the list's end), then the 32 words from r50 to
 *         p + 4 .. p + 128, one by one (rotqby, cwd, shufb);
 *     the word p + 132 at r83 + 8, r16 = p + 132 (all four lanes of the
 *         rotated quadword + 132), r50 += 128, r51 += 1 (all lanes), and back
 *         while r51 != r52.
 * The pass reads no register before writing it but r16, r50, r51, r52, r54
 * and r83, so a pass's other registers are only what the last pass leaves.
 * It was ~20% of the region's samples in a walking profile of the Erista
 * (console/e_piles_c53_k64, ~0.3% of a core).
 *
 * At the loop head the block does every pass but the last as plain copies
 * (the header word, a 128-byte memcpy, the end word) in the lifted order,
 * leaves r16, r50 and r51 as those passes leave them, counts their back
 * edges, and returns 0: the last pass runs lifted and writes every other
 * register as the lifted loop leaves it. It runs the lifted loop instead
 * (returns 0 having done nothing) when fewer than two passes are left, when
 * an address is not word-aligned or a range would wrap the local store, when
 * the source overlaps what the loop writes or the list's end word is inside
 * a copy (so that the order of the reads and writes cannot matter), and
 * whenever the lifted loop would leave its region at the next back edge (the
 * knobs and the pending-interrupt test of SPU_RGOTO) or a local-store probe
 * is on. An event that arrives during the skipped passes is taken at the
 * next back edge after the block, as if it had arrived then.
 *
 * END (0xBA98, the loop's exit) is never taken: the block always leaves the
 * last pass to the lifted code.
 *
 * SPU_NATIVE_COPY (live): 1 (default) as above; 0 runs the lifted loop. Walking profiles on the Erista
 * (series 54): region 0xAB30 at 0.88 and 0.86 % of a core in two runs of the build with the block, against
 * 1.12 to 1.76 (1.5 on average) in the nine walking profiles before it.
 * Test: runtime/spu/tests/test_spu_copy_hook.c (the lifted statements of the
 * loop as the reference).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"

extern volatile int   g_spu_goto_slow;
extern volatile int   g_yz_lockstep_on;
extern void* volatile g_pm_flow_ctx;

#define COPY_MAX_PASSES 0x800u   /* more than the local store can hold */

static int native_copy_mode(void)
{
    static int mode = 1;
    PS3_KNOB(mode, ps3_env_int("SPU_NATIVE_COPY", 1));
    return mode;
}

static inline uint32_t copy_be32(const uint8_t* p)
{
    uint32_t w;
    memcpy(&w, p, 4);
    return __builtin_bswap32(w);
}

static inline void copy_set_be32(uint8_t* p, uint32_t v)
{
    v = __builtin_bswap32(v);
    memcpy(p, &v, 4);
}

/* [a0, a1) and [b0, b1) share no byte. */
static inline int copy_apart(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1)
{
    return a1 <= b0 || b1 <= a0;
}

int spu_hook_record_copy(spu_context* ctx)
{
    if (!native_copy_mode()) return 0;
    if (g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx || g_spu_trampoline_fn || g_spu_ls_dbg ||
        (ctx->int_enable && (__atomic_load_n(&ctx->event_status, __ATOMIC_RELAXED) & ctx->event_mask)))
        return 0;
    u128* const r = ctx->gpr;
    const uint32_t k = r[52]._u32[0] - r[51]._u32[0];   /* passes left, the last included */
    if (k < 2u || k > COPY_MAX_PASSES) return 0;
    const uint32_t m = k - 1u;                          /* the ones done here */
    const uint32_t s = r[50]._u32[0], h = r[16]._u32[0], q = r[83]._u32[0] + 8u;
    if (((s | h | q) & 3u) || s >= SPU_LS_SIZE || h >= SPU_LS_SIZE || q >= SPU_LS_SIZE) return 0;
    uint8_t* const ls = ctx->ls;
    const uint32_t p = copy_be32(ls + q);
    if ((p & 3u) || p >= SPU_LS_SIZE) return 0;
    const uint32_t s1 = s + 128u * m, p1 = p + 132u * m;   /* the ends of what the m passes read and write */
    if (s1 > SPU_LS_SIZE || p1 > SPU_LS_SIZE) return 0;
    /* written: h, [p + 4, p1) (headers and data), q; read: [s, s1), q */
    if (!copy_apart(s, s1, p, p1) || !copy_apart(s, s1, h, h + 4u) || !copy_apart(s, s1, q, q + 4u) ||
        !copy_apart(p, p1, q, q + 4u) || q == h)
        return 0;
    const uint32_t hdr = r[54]._u32[0];
    uint32_t at = h, pj = p, sj = s;
    for (uint32_t j = 0; j + 1u < m; j++) {
        copy_set_be32(ls + at, hdr);
        memcpy(ls + pj + 4u, ls + sj, 128u);
        copy_set_be32(ls + q, pj + 132u);
        at = pj + 132u;
        pj += 132u;
        sj += 128u;
    }
    /* the last of them: r16 from the end word's quadword, as lifted (0xBA80-0xBA90) */
    copy_set_be32(ls + at, hdr);
    memcpy(ls + pj + 4u, ls + sj, 128u);
    const u128 r13 = spu_ls_read128(ctx, q);
    const u128 r3 = spu_rotqby(r13, spu_ai(r[83], 8));
    r[16] = spu_ai(r3, 132);
    copy_set_be32(ls + q, pj + 132u);
    r[50] = spu_ai(r[50], (int32_t)(128u * m));
    r[51] = spu_ai(r[51], (int32_t)m);
    ctx->steps += m;   /* one SPU_RGOTO per back edge taken */
    return 0;
}

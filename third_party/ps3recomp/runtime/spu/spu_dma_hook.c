/*
 * ps3recomp - native hooks for the SPU programs' long transfers (spu_lifter.py --native-hook ADDR=SYMBOL)
 *
 * Demon's Souls' SPU programs were linked with the same two routines, each at an address of its own:
 *
 *     cut(r3 = LSA, r4 = 64-bit EA, r5 = size, r6 = tag, r7 = MFC command)
 *
 * one command for each piece of a transfer of any size: 16384 bytes, then the whole quadwords left, then 8, 4, 2, 1. The
 * other one first brings the LSA to a quadword by pieces of 1, 2, 4 and 8. Neither waits for the tag. Lifted, a piece costs
 * some 25 instructions on registers kept in memory to work out its size before the command; the particle programs (images 5
 * and 6) make most of their transfers this way, and HighGraphics' ring consumer (image 2) sends its command segments so.
 *
 * Here the pieces are worked out in C and each is the same command, through spu_dma_cut (spu_channels.c): the channel
 * latches, the tag, the lock lines, the store cards and the wakes are as the program's own commands leave them. The
 * registers left are the volatile ones the routines leave: none of their 41 call sites reads one before writing it.
 *
 * SPU_NATIVE_CUT (live): 1 (default) as above, 0 runs the lifted routines.
 */
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"

extern int spu_dma_cut(spu_context* ctx, uint32_t lsa, uint64_t ea, uint32_t size, uint32_t tag, uint32_t cmd, int by_lsa);

static int cut(spu_context* ctx, int by_lsa)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("SPU_NATIVE_CUT", 1));
    if (!on) return 0;
    const u128* const r = ctx->gpr;
    return spu_dma_cut(ctx, r[3]._u32[0], (uint64_t)r[4]._u32[0] << 32 | r[4]._u32[1], r[5]._u32[0], r[6]._u32[0], r[7]._u32[0], by_lsa);
}
int spu_hook_dma_cut(spu_context* ctx) { return cut(ctx, 0); }
int spu_hook_dma_cut_lsa(spu_context* ctx) { return cut(ctx, 1); }

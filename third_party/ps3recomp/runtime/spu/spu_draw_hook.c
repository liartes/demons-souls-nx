/*
 * ps3recomp - native functions of HighGraphics' ring command 33 (SPURS image 2, a draw)
 * (spu_lifter.py --native-hook ADDR=SYMBOL)
 *
 * Ring command 33 (handler 0xCA40) is a draw: 0xCA40 calls 0x5400, which runs
 * seven steps one after the other (0x54B8, 0x59C0, 0x6B30, 0x6840, 0x7140,
 * 0x7D70, 0x8CB8, then 0x6180), each comparing a block of render state with
 * its shadow copy and writing the RSX methods of what changed into the local
 * command buffer; then 0xCA40 itself writes the vertex arrays, the index array
 * and the draw. Only 0x8CB8 (the vertex program: two GETs, tags 0 and 1) and
 * 0x6180 (the fragment program: GET, patch, PUT) touch the MFC; the others are
 * local store in, local store out. About 433 commands an image at the Palace,
 * 36 % of the image-2 thread lifted (2026-12-18), with no hot block: the cost
 * is the lifted code itself.
 *
 * Each step is replaced whole, at its entry (a --native-hook), by C that does
 * what it does to local store. The registers the steps' callers read again are
 * r1 and r80-r127 (callee-saved; the natives leave them alone) and none of
 * r2-r79: 0x5400 reloads r3 and r4 from r80/r81 after every call.
 *
 * The local command buffer's descriptor is a quadword {base, limit, cur, 0}
 * (r3 = 0x13380 here); a method is written as its header (count << 18 |
 * method) and its words at cur, and cur moves past them. The steps don't test
 * the limit: the end of the command does (0x3C90, spu_hook_ring_post).
 *
 * The ten functions (0x5400, 0xCA40 and the eight steps) are all written by
 * hand; 0x5400 and 0xCA40 call the steps' natives directly (draw_sub), or the
 * lifted step when that one's bit is off.
 *
 * SPU_NATIVE_DRAW (live): 1 (default) the natives, 0 the lifted code, 2 checks:
 * on every 8th call of a step the native runs on the real context, its local
 * store and registers are kept, both are put back and the lifted step runs,
 * and local store is compared (all of it but the 4 KB under sp, where the
 * lifted code keeps its frames) with r1 and r80-r127. The native's PUTs are
 * undone in main memory first. A mismatch prints the first differing word
 * ([spu-draw] lines) and turns that step's native off for the session. SPU_NATIVE_DRAW_MASK (live, default 0x3FF):
 * bit k = step k (0: 0x54B8, ...) native.
 */
/* the SPU helpers always inline here, as in the lifted code (-O3): at the runtime's -O2 the generated steps called
 * spu_shufb out of line, 3.6 % of a core on the Erista (console/prof_d33n) */
#define SPU_HELPERS_FORCE 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"

#define LSM 0x3FFFFu

/* ---- local store, big-endian words ----------------------------------------- */
typedef struct { uint32_t w[4]; } dq;   /* a quadword, w[0] = bytes 0-3 (the preferred word) */

static inline uint32_t be32(const uint8_t* p) { return __builtin_bswap32(*(const uint32_t*)(const void*)p); }
static inline void put_be32(uint8_t* p, uint32_t v) { *(uint32_t*)(void*)p = __builtin_bswap32(v); }

static inline dq lq(const uint8_t* ls, uint32_t a)
{
    const uint8_t* p = ls + (a & 0x3FFF0u);
    dq q = {{be32(p), be32(p + 4), be32(p + 8), be32(p + 12)}};
    return q;
}
static inline void stq(uint8_t* ls, uint32_t a, dq q)
{
    uint8_t* p = ls + (a & 0x3FFF0u);
    put_be32(p, q.w[0]); put_be32(p + 4, q.w[1]); put_be32(p + 8, q.w[2]); put_be32(p + 12, q.w[3]);
}
/* lqd + rotqby by the same address, word 0: the word at a when a is word-aligned. */
static inline uint32_t lw(const uint8_t* ls, uint32_t a) { return be32(ls + (a & 0x3FFFCu)); }
/* lq + cwd + shufb + stq: the word slot (a & 0xC) of the quadword at a & ~15. */
static inline void sw(uint8_t* ls, uint32_t a, uint32_t v) { put_be32(ls + (a & 0x3FFFCu), v); }

static inline void dq_bytes(dq q, uint8_t b[16]) { for (int i = 0; i < 4; i++) put_be32(b + 4 * i, q.w[i]); }
static inline dq dq_from(const uint8_t b[16]) { dq q = {{be32(b), be32(b + 4), be32(b + 8), be32(b + 12)}}; return q; }

#if defined(__aarch64__)
#include <arm_neon.h>
/* shufb with one table lookup: the words byte-swapped to the SPU's byte order, tbl over a:b, then the constant
 * bytes (10x 00, 110 FF, 111 80) */
static inline dq shufb(dq a, dq b, dq c)
{
    const uint8x16x2_t t = {{vrev32q_u8(vreinterpretq_u8_u32(vld1q_u32(a.w))), vrev32q_u8(vreinterpretq_u8_u32(vld1q_u32(b.w)))}};
    const uint8x16_t cb = vrev32q_u8(vreinterpretq_u8_u32(vld1q_u32(c.w)));
    const uint8x16_t pick = vqtbl2q_u8(t, vandq_u8(cb, vdupq_n_u8(0x1F)));
    const uint8x16_t k = vbslq_u8(vtstq_u8(cb, vdupq_n_u8(0x40)),
                                  vbslq_u8(vtstq_u8(cb, vdupq_n_u8(0x20)), vdupq_n_u8(0x80), vdupq_n_u8(0xFF)), vdupq_n_u8(0));
    dq r;
    vst1q_u32(r.w, vreinterpretq_u32_u8(vrev32q_u8(vbslq_u8(vtstq_u8(cb, vdupq_n_u8(0x80)), k, pick))));
    return r;
}
#else
static dq shufb(dq a, dq b, dq c)
{
    uint8_t ab[32], cb[16], r[16];
    dq_bytes(a, ab); dq_bytes(b, ab + 16); dq_bytes(c, cb);
    for (int i = 0; i < 16; i++) {
        const uint8_t x = cb[i];
        r[i] = (x & 0x80) ? ((x & 0xE0) == 0xE0 ? 0x80 : (x & 0xE0) == 0xC0 ? 0xFF : 0x00) : ab[x & 0x1F];   /* 10x 00, 110 FF, 111 80 */
    }
    return dq_from(r);
}
#endif
/* shlqby: left by (n & 31) bytes, zeros in. */
static dq shlqby(dq a, uint32_t n)
{
    uint8_t ab[16], r[16];
    dq_bytes(a, ab); n &= 31u;
    for (unsigned i = 0; i < 16; i++) r[i] = i + n < 16 ? ab[i + n] : 0;
    return dq_from(r);
}
static inline dq dq_and(dq a, dq b) { dq r; for (int i = 0; i < 4; i++) r.w[i] = a.w[i] & b.w[i]; return r; }
static inline dq selb(dq a, dq b, dq m) { dq r; for (int i = 0; i < 4; i++) r.w[i] = (a.w[i] & ~m.w[i]) | (b.w[i] & m.w[i]); return r; }
static inline int dq_ne(dq a, dq b) { return a.w[0] != b.w[0] || a.w[1] != b.w[1] || a.w[2] != b.w[2] || a.w[3] != b.w[3]; }

/* ---- the local command buffer ----------------------------------------------- */
/* cur is read again before every store, as the lifted steps do (so a store that lands on the descriptor reads the
 * same); a method's words go to cur + 4k, then cur moves. */
static inline uint32_t cur_of(const uint8_t* ls, uint32_t desc) { return lw(ls, desc + 8u); }
static inline void cur_set(uint8_t* ls, uint32_t desc, uint32_t v) { sw(ls, desc + 8u, v); }
static inline void emit1(uint8_t* ls, uint32_t desc, uint32_t hdr, uint32_t v0)
{
    sw(ls, cur_of(ls, desc), hdr);
    sw(ls, cur_of(ls, desc) + 4u, v0);
    cur_set(ls, desc, cur_of(ls, desc) + 8u);
}
static inline void emit2(uint8_t* ls, uint32_t desc, uint32_t hdr, uint32_t v0, uint32_t v1)
{
    sw(ls, cur_of(ls, desc), hdr);
    sw(ls, cur_of(ls, desc) + 4u, v0);
    sw(ls, cur_of(ls, desc) + 8u, v1);
    cur_set(ls, desc, cur_of(ls, desc) + 12u);
}

/* ---- step 0: 0x54B8 --------------------------------------------------------- */
/* The six blocks of state at arg[0x40] + 0x2850 (S) against their shadow at arg[0x50] + 112 (H), once a flag word at
 * arg[0x50] says the state changed: each block that differs goes to its shadow and its method(s) to the buffer:
 *   S+0x00 (word 3)      -> H+0x00, 0x304
 *   S+0x10 & C(12EC0)    -> H+0x10, 0x308 (2 words: w1 + 512, w0)          only when H+0x00's new word 0 != 0
 *   S+0x60 & C(12EC0) << 4 bytes -> H+0x20, 0x310, 0x36C (x*14)
 *   the 0x70/0x80 mix    -> H+0x30, 0x314 (2 words through two tables)     only when the 0x310 word != 0
 *   S+0x70 & C(12E90)    -> H+0x40, 0x31C (rotl 24), 0x37C (0)              same
 *   S+0x60/0x80 mix      -> H+0x50, 0x320 (a halfword table)               same */
static int step_54b8(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls; const u128* const g = ctx->gpr;
    const uint32_t desc = g[3]._u32[0], arg = g[4]._u32[0];
    const uint32_t P = lq(ls, arg + 0x50u).w[0];
    dq f = lq(ls, P);
    if (f.w[0] == 0) return 1;
    for (int i = 0; i < 4; i++) f.w[i] &= ~1u;
    stq(ls, P, f);
    const dq F00 = lq(ls, 0x12F00u), F10 = lq(ls, 0x12F10u), F20 = lq(ls, 0x12F20u), EC0 = lq(ls, 0x12EC0u),
             E90 = lq(ls, 0x12E90u);
    const uint32_t S = lq(ls, arg + 0x40u).w[0] + 10320u, H = lq(ls, arg + 0x50u).w[0] + 112u;
    const dq s80 = lq(ls, S + 0x80u), s70 = lq(ls, S + 0x70u), s60 = lq(ls, S + 0x60u), s00 = lq(ls, S),
             s10 = lq(ls, S + 0x10u);
    const dq h10 = lq(ls, H + 0x10u), h30 = lq(ls, H + 0x30u), h40 = lq(ls, H + 0x40u), h50 = lq(ls, H + 0x50u),
             h00 = lq(ls, H), h20 = lq(ls, H + 0x20u);
    const dq v40 = dq_and(s70, E90);                         /* r20 */
    const dq m37 = shufb(s70, s80, F00);                     /* r37 */
    dq z41; for (int i = 0; i < 4; i++) z41.w[i] = s60.w[i] == 0 ? ~0u : 0;
    const dq a39 = dq_and(s60, EC0);                         /* r39 */
    const dq v10 = dq_and(s10, EC0);                         /* r16 */
    const dq m36 = shufb(z41, z41, F10);
    const dq r17 = {{0, 0, m37.w[0], m37.w[1]}};
    const dq v00 = {{s00.w[3], 0, 0, 0}};                    /* r10 << 12 bytes */
    const dq v50 = shufb(s60, s80, F20);                     /* r22 */
    const dq v30 = selb(m37, r17, m36);                      /* r17 */
    const dq v20 = {{a39.w[1], a39.w[2], a39.w[3], 0}};      /* r14 */
    const int tA = dq_ne(h00, v00);
    const int tB = dq_ne(h10, v10) && v00.w[0] != 0;
    const int tC = dq_ne(h20, v20);
    const int tD = dq_ne(h30, v30) && v20.w[0] != 0;
    const int tE = dq_ne(h40, v40) && v20.w[0] != 0;
    const int tF = dq_ne(h50, v50) && v20.w[0] != 0;
    if (tA) { stq(ls, H, v00); emit1(ls, desc, 0x40304u, v00.w[0]); }
    if (tB) { stq(ls, H + 0x10u, v10); emit2(ls, desc, 0x80308u, v10.w[1] + 512u, v10.w[0]); }
    if (tC) {
        stq(ls, H + 0x20u, v20);
        const uint32_t x = v20.w[0], old = cur_of(ls, desc);
        sw(ls, old, 0x40310u); sw(ls, cur_of(ls, desc) + 4u, x); cur_set(ls, desc, cur_of(ls, desc) + 8u);
        sw(ls, old + 8u, 0x4036Cu);
        sw(ls, cur_of(ls, desc) + 4u, (x + x) | (x << 2) | (x << 3)); cur_set(ls, desc, cur_of(ls, desc) + 8u);
    }
    if (tD) {
        stq(ls, H + 0x30u, v30);
        const dq DC0 = lq(ls, 0x12DC0u), DD0 = lq(ls, 0x12DD0u);
        dq sh; for (int i = 0; i < 4; i++) sh.w[i] = v30.w[i] << 8;
        const dq t14 = shufb(DD0, DD0, v30), t41 = shufb(DC0, DC0, sh);
        const dq m = {{0x00FF00FFu, 0x00FF00FFu, 0x00FF00FFu, 0x00FF00FFu}};
        const dq t33 = selb(t41, t14, m);
        emit2(ls, desc, 0x80314u, (t33.w[2] << 16) | (t33.w[0] & 0xFFFFu), (t33.w[3] << 16) | (t33.w[1] & 0xFFFFu));
    }
    if (tE) {
        stq(ls, H + 0x40u, v40);
        const uint32_t x = v40.w[0], old = cur_of(ls, desc);
        sw(ls, old, 0x4031Cu); sw(ls, cur_of(ls, desc) + 4u, (x << 24) | (x >> 8)); cur_set(ls, desc, cur_of(ls, desc) + 8u);
        sw(ls, old + 8u, 0x4037Cu);
        sw(ls, cur_of(ls, desc) + 4u, 0); cur_set(ls, desc, cur_of(ls, desc) + 8u);
    }
    if (tF) {
        stq(ls, H + 0x50u, v50);
        const dq DE0 = lq(ls, 0x12DE0u);
        const uint32_t x = v50.w[0] + v50.w[0];
        const uint32_t lo = shlqby(DE0, x & 255u).w[0] << 16, hi = shlqby(DE0, x >> 16).w[0];
        emit1(ls, desc, 0x40320u, (lo & 0xFFFF0000u) | (hi & 0xFFFFu));
    }
    return 1;
}

static inline void emit3(uint8_t* ls, uint32_t desc, uint32_t hdr, uint32_t v0, uint32_t v1, uint32_t v2)
{
    sw(ls, cur_of(ls, desc), hdr);
    sw(ls, cur_of(ls, desc) + 4u, v0);
    sw(ls, cur_of(ls, desc) + 8u, v1);
    sw(ls, cur_of(ls, desc) + 12u, v2);
    cur_set(ls, desc, cur_of(ls, desc) + 16u);
}
/* The byte-table lookup of 0x5728 / 0x5BE8 / 0x5DD0: shufb(T1, T1, x) and shufb(T0, T0, x << 8), halfwords merged. */
static inline dq tab2(dq t0, dq t1, dq x)
{
    dq sh; for (int i = 0; i < 4; i++) sh.w[i] = x.w[i] << 8;
    const dq m = {{0x00FF00FFu, 0x00FF00FFu, 0x00FF00FFu, 0x00FF00FFu}};
    return selb(shufb(t0, t0, sh), shufb(t1, t1, x), m);
}

/* ---- step 1: 0x59C0 --------------------------------------------------------- */
/* Flag bit 1; state S = arg[0x40] + 0x2850, shadows at arg[0x50] + 80 (two, written every time) and + 208 (H, eleven
 * blocks, each compared and written with its method(s) when it differs). */
static int step_59c0(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls; const u128* const g = ctx->gpr;
    const uint32_t desc = g[3]._u32[0], arg = g[4]._u32[0];
    const uint32_t P = lq(ls, arg + 0x50u).w[0];
    dq f = lq(ls, P);
    if (f.w[0] == 0) return 1;
    for (int i = 0; i < 4; i++) f.w[i] &= ~2u;
    stq(ls, P, f);
    const dq F70 = lq(ls, 0x12F70u), FB0 = lq(ls, 0x12FB0u), FA0 = lq(ls, 0x12FA0u), F90 = lq(ls, 0x12F90u),
             E90 = lq(ls, 0x12E90u);
    const uint32_t S = lq(ls, arg + 0x40u).w[0] + 10320u, B = lq(ls, arg + 0x50u).w[0];
    const uint32_t H1 = B + 80u, H = B + 208u;
    const dq s20 = lq(ls, S + 0x20u), s30 = lq(ls, S + 0x30u), s10 = lq(ls, S + 0x10u), s50 = lq(ls, S + 0x50u),
             s60 = lq(ls, S + 0x60u), s40 = lq(ls, S + 0x40u);
    const dq v10 = dq_and(s20, E90);                          /* r26 */
    const dq v30 = shufb(s20, s20, FB0);                      /* r27 */
    const dq v50 = shufb(s20, s30, F70);                      /* r29 */
    const dq v40 = {{s10.w[3], 0, 0, 0}};                     /* r28 */
    const dq r55 = shufb(s10, s10, FB0);
    const dq vA0 = shufb(s50, s50, FA0);                      /* r33 */
    stq(ls, H1 + 0x10u, v50);
    stq(ls, H1, v40);
    dq v00; for (int i = 0; i < 4; i++) v00.w[i] = r55.w[i] & 1u;   /* r15 */
    const dq h10 = lq(ls, H + 0x10u), h30 = lq(ls, H + 0x30u), h40 = lq(ls, H + 0x40u), h50 = lq(ls, H + 0x50u),
             h60 = lq(ls, H + 0x60u), h70 = lq(ls, H + 0x70u), h80 = lq(ls, H + 0x80u), h90 = lq(ls, H + 0x90u),
             hA0 = lq(ls, H + 0xA0u), h00 = lq(ls, H), h20 = lq(ls, H + 0x20u);
    const dq v90 = shufb(s50, s60, F90);                      /* r32 */
    const dq v60 = shufb(s30, s40, F70);                      /* r21 */
    const dq v80 = shufb(s40, s50, F90);                      /* r20 */
    const dq v70 = shufb(s30, s30, FB0);                      /* r31 */
    const dq v20 = shufb(s20, s20, FA0);                      /* r16 */
    const int g15 = v00.w[0] != 0, g27 = v30.w[0] != 0, g16 = v20.w[0] != 0;
    const int t00 = dq_ne(h00, v00), t10 = dq_ne(h10, v10) && g15, t20 = dq_ne(h20, v20),
              t30 = dq_ne(h30, v30) && g16, t40 = dq_ne(h40, v40) && g15, t50 = dq_ne(h50, v50) && g16,
              t60 = dq_ne(h60, v60) && g16, t70 = dq_ne(h70, v70) && g16, t80 = dq_ne(h80, v80) && g27,
              t90 = dq_ne(h90, v90) && g27, tA0 = dq_ne(hA0, vA0) && g27;
    if (t00) { stq(ls, H, v00); emit1(ls, desc, 0x40A74u, v00.w[0]); }
    if (t10) { stq(ls, H + 0x10u, v10); emit1(ls, desc, 0x40A70u, v10.w[0]); }
    if (t20) { stq(ls, H + 0x20u, v20); emit1(ls, desc, 0x40328u, v20.w[0]); }
    if (t30) { stq(ls, H + 0x30u, v30); emit1(ls, desc, 0x40348u, v30.w[0]); }
    if (t40) { stq(ls, H + 0x40u, v40); emit1(ls, desc, 0x40A6Cu, v40.w[0] + 512u); }
    if (t50) { stq(ls, H + 0x50u, v50); emit3(ls, desc, 0xC0330u, v50.w[0] + 512u, v50.w[1], v50.w[2]); }
    if (t60) {
        stq(ls, H + 0x60u, v60);
        const dq t = tab2(lq(ls, 0x12DF0u), lq(ls, 0x12E00u), v60);
        emit3(ls, desc, 0xC033Cu, t.w[0], t.w[1], t.w[2]);
    }
    if (t70) { stq(ls, H + 0x70u, v70); emit1(ls, desc, 0x4032Cu, v70.w[0]); }
    if (t80) { stq(ls, H + 0x80u, v80); emit3(ls, desc, 0xC0350u, v80.w[0] + 512u, v80.w[1], v80.w[2]); }
    if (t90) {
        stq(ls, H + 0x90u, v90);
        const dq t = tab2(lq(ls, 0x12DF0u), lq(ls, 0x12E00u), v90);
        emit3(ls, desc, 0xC035Cu, t.w[0], t.w[1], t.w[2]);
    }
    if (tA0) { stq(ls, H + 0xA0u, vA0); emit1(ls, desc, 0x4034Cu, vA0.w[0]); }
    return 1;
}

/* The flag word at arg[0x50]: nothing when its word 0 is 0, else the step's bit is cleared in all four words. */
static inline int flag_take(uint8_t* ls, uint32_t arg, uint32_t bit)
{
    const uint32_t P = lq(ls, arg + 0x50u).w[0];
    dq f = lq(ls, P);
    if (f.w[0] == 0) return 0;
    for (int i = 0; i < 4; i++) f.w[i] &= ~bit;
    stq(ls, P, f);
    return 1;
}
/* hdr0 / v0 at cur, cur += 8, hdr1 at the OLD cur + 8, v1 at the new cur + 4, cur += 8 (0x5670, 0x57F0, 0x6A00 ...). */
static inline void emit1x2(uint8_t* ls, uint32_t desc, uint32_t hdr0, uint32_t v0, uint32_t hdr1, uint32_t v1)
{
    const uint32_t old = cur_of(ls, desc);
    sw(ls, old, hdr0); sw(ls, cur_of(ls, desc) + 4u, v0); cur_set(ls, desc, cur_of(ls, desc) + 8u);
    sw(ls, old + 8u, hdr1); sw(ls, cur_of(ls, desc) + 4u, v1); cur_set(ls, desc, cur_of(ls, desc) + 8u);
}

/* ---- step 3: 0x6840 (called after 0x6B30) ----------------------------------- */
static int step_6840(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls; const u128* const g = ctx->gpr;
    const uint32_t desc = g[3]._u32[0], arg = g[4]._u32[0];
    if (!flag_take(ls, arg, 8u)) return 1;
    const dq FB0 = lq(ls, 0x12FB0u), F80 = lq(ls, 0x12F80u);
    const uint32_t S = lq(ls, arg + 0x40u).w[0] + 10320u, H = lq(ls, arg + 0x50u).w[0] + 512u;
    const dq s150 = lq(ls, S + 0x150u), s140 = lq(ls, S + 0x140u), s00 = lq(ls, S), sA0 = lq(ls, S + 0xA0u);
    const dq h30 = lq(ls, H + 0x30u), h00 = lq(ls, H), h10 = lq(ls, H + 0x10u), h20 = lq(ls, H + 0x20u);
    const dq v30 = shufb(s140, s150, F80), v10 = shufb(sA0, sA0, FB0), v00 = shufb(s00, s00, FB0);
    const dq v20 = {{s150.w[3], 0, 0, 0}};
    const int t00 = dq_ne(h00, v00), t10 = dq_ne(h10, v10), t20 = dq_ne(h20, v20), t30 = dq_ne(h30, v30) && v20.w[0];
    if (t00) { stq(ls, H, v00); emit1(ls, desc, 0x40368u, v00.w[0] + 7424u); }
    if (t10) { stq(ls, H + 0x10u, v10); emit1x2(ls, desc, 0x41EE4u, v10.w[0], 0x41EE8u, v10.w[0] | 256u); }
    if (t20) { stq(ls, H + 0x20u, v20); emit1(ls, desc, 0x40380u, v20.w[0]); }
    if (t30) { stq(ls, H + 0x30u, v30); emit2(ls, desc, 0x80384u, v30.w[1], v30.w[0]); }
    return 1;
}

/* ---- step 2: 0x6B30 --------------------------------------------------------- */
static int step_6b30(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls; const u128* const g = ctx->gpr;
    const uint32_t desc = g[3]._u32[0], arg = g[4]._u32[0];
    if (!flag_take(ls, arg, 4u)) return 1;
    const dq E90 = lq(ls, 0x12E90u), FA0 = lq(ls, 0x12FA0u), F80 = lq(ls, 0x12F80u);
    const uint32_t S = lq(ls, arg + 0x40u).w[0] + 10320u, H = lq(ls, arg + 0x50u).w[0] + 384u;
    const dq s00 = lq(ls, S), sD0 = lq(ls, S + 0xD0u), sA0 = lq(ls, S + 0xA0u), sC0 = lq(ls, S + 0xC0u),
             sE0 = lq(ls, S + 0xE0u), s110 = lq(ls, S + 0x110u);
    const dq h10 = lq(ls, H + 0x10u), h50 = lq(ls, H + 0x50u), h00 = lq(ls, H), h20 = lq(ls, H + 0x20u),
             h30 = lq(ls, H + 0x30u), h40 = lq(ls, H + 0x40u), h60 = lq(ls, H + 0x60u), h70 = lq(ls, H + 0x70u);
    dq v00, v10, v20, v40;
    for (int i = 0; i < 4; i++) {
        v00.w[i] = (s00.w[i] == 0 ? 0 : E90.w[i]) >> 31;
        v10.w[i] = s00.w[i] & E90.w[i];
        v40.w[i] = sD0.w[i] & E90.w[i];
        v20.w[i] = E90.w[i] & (i < 3 ? s00.w[i + 1] : 0);
    }
    const dq v50 = shufb(sD0, sD0, FA0), v60 = shufb(s110, sC0, F80), v70 = shufb(sE0, sE0, FA0),
             v30 = shufb(sA0, sA0, FA0);
    const int t00 = dq_ne(h00, v00), t10 = dq_ne(h10, v10) && s00.w[0], t20 = dq_ne(h20, v20),
              t30 = dq_ne(h30, v30), t40 = dq_ne(h40, v40), t50 = dq_ne(h50, v50) && v40.w[0],
              t60 = dq_ne(h60, v60), t70 = dq_ne(h70, v70);
    if (t00) { stq(ls, H, v00); emit1(ls, desc, 0x4183Cu, v00.w[0]); }
    if (t10) { stq(ls, H + 0x10u, v10); emit1(ls, desc, 0x41830u, (v10.w[0] + 1028u) & ~2u); }
    if (t20) { stq(ls, H + 0x20u, v20); emit1x2(ls, desc, 0x41828u, v20.w[0] + 6912u, 0x4182Cu, v20.w[0] + 6912u); }
    if (t30) {
        stq(ls, H + 0x30u, v30);
        const uint32_t x = v30.w[0];
        emit1(ls, desc, 0x41478u, ((x & 1u) << 1) | ((x & 2u) << 4) | (((x & 4u) >> 1) << 8) | (((x & 8u) >> 2) << 12) |
                                   (((x & 16u) >> 3) << 16) | (((x & 32u) >> 4) << 20));
    }
    if (t40) { stq(ls, H + 0x40u, v40); emit1(ls, desc, 0x41DACu, v40.w[0]); }
    if (t50) { stq(ls, H + 0x50u, v50); emit1(ls, desc, 0x41DB0u, v50.w[0]); }
    if (t60) { stq(ls, H + 0x60u, v60); emit1(ls, desc, 0x41D7Cu, (v60.w[0] << 4) | v60.w[1] | 0xFFFF0000u); }
    if (t70) {
        stq(ls, H + 0x70u, v70);
        const uint32_t x = v70.w[0];
        const uint32_t a = ((x & 2u) << 7) | ((x & 1u) << 16) | ((x & 8u) << 21) | ((x & 4u) >> 2);
        const uint32_t b = ((x & 7u) + (x & 7u)) | ((x & 8u) >> 3);
        emit1x2(ls, desc, 0x40324u, a, 0x40370u, (b << 8) | (b << 4) | (b << 12));
    }
    return 1;
}

/* lq + rotqby: word 0 of the quadword at qa rotated left by (ra & 15) bytes (the byte and halfword loads at any
 * address: the byte read is the low byte, a halfword the low half). */
static inline uint32_t rotw(const uint8_t* ls, uint32_t qa, uint32_t ra)
{
    const uint8_t* q = ls + (qa & 0x3FFF0u);
    const unsigned o = ra & 15u;
    return ((uint32_t)q[o] << 24) | ((uint32_t)q[(o + 1) & 15] << 16) | ((uint32_t)q[(o + 2) & 15] << 8) | q[(o + 3) & 15];
}
/* The methods of one step as plain words from cur (the step's precondition keeps them off the descriptor). */
typedef struct { uint8_t* ls; uint32_t desc, c; } wr_t;
static inline wr_t wr_open(uint8_t* ls, uint32_t desc) { wr_t w = {ls, desc, cur_of(ls, desc)}; return w; }
static inline void wr(wr_t* w, uint32_t v) { sw(w->ls, w->c, v); w->c += 4u; }
static inline void wr_close(const wr_t* w) { cur_set(w->ls, w->desc, w->c); }
/* n words of the local store after one another, as n wr(lw()): at once when neither side wraps and what is written does
 * not reach what is still to be read, nor the reverse. */
static inline void wr_words(wr_t* w, uint32_t src, uint32_t n)
{
    const uint32_t s = src & 0x3FFFCu, d = w->c & 0x3FFFCu, z = 4u * n;
    if (__builtin_expect(s + z <= LSM + 1u && d + z <= LSM + 1u && (s + z <= d || d + z <= s), 1)) {
        const uint8_t* p = w->ls + s; uint8_t* q = w->ls + d; uint32_t k = z;
        for (; k >= 16u; k -= 16u, p += 16, q += 16) memcpy(q, p, 16);
        for (; k; k -= 4u, p += 4, q += 4) memcpy(q, p, 4);
        w->c += z;
        return;
    }
    for (uint32_t k = 0; k < n; k++) wr(w, lw(w->ls, src + 4u * k));
}
static inline void wr1(uint8_t* ls, uint32_t desc, uint32_t hdr, uint32_t v)
{
    wr_t w = wr_open(ls, desc); wr(&w, hdr); wr(&w, v); wr_close(&w);
}

/* ---- step 4: 0x7140, the textures ------------------------------------------- */
/* Two loops over texture units, each block compared with its shadow and written with its method(s) when it differs:
 * 16 fragment units (when arg[0x50][16] != 0; methods 0x1A00 + 32i and 0x1840 + 4i) and 4 vertex units (when
 * arg[0x50][32] != 0; 0x900 + 32j), then 0x1FD8 (1 after the fragment units, 2 after the vertex ones) unless a
 * fragment unit's control word was unchanged. The descriptor bytes are read at A + 244 + 32i, byte by byte. */
/* What a fragment unit's block does is a function of twelve quadwords (S, T and its shadow H) and of the image's own
 * constants. Most units are as they were at the last draw, and then nothing is written: here are the twelve of each
 * unit's last block that wrote nothing, and its part of `keep`; the same again, and the block is passed over. */
#if defined(__aarch64__)
typedef struct { uint32x4_t q[12]; } tex_in;
static __thread struct { tex_in in[16]; uint32x4_t k[9]; uint8_t set[16], eq30[16]; } t_tex;
static inline uint32x4_t raw_q(const uint8_t* ls, uint32_t a) { return vld1q_u32((const uint32_t*)(const void*)(ls + (a & 0x3FFF0u))); }
static inline void tex_read(tex_in* v, const uint8_t* ls, uint32_t S, uint32_t T, uint32_t H)
{
    v->q[0] = raw_q(ls, S); v->q[1] = raw_q(ls, S + 0x10u);
    v->q[2] = raw_q(ls, T); v->q[3] = raw_q(ls, T + 0x10u); v->q[4] = raw_q(ls, T + 0x20u); v->q[5] = raw_q(ls, T + 0x50u);
    for (uint32_t k = 0; k < 6u; k++) v->q[6u + k] = raw_q(ls, H + 16u * k);
}
static inline int tex_same(const tex_in* a, const tex_in* b)
{
    uint32x4_t d = veorq_u32(a->q[0], b->q[0]);
    for (int k = 1; k < 12; k++) d = vorrq_u32(d, veorq_u32(a->q[k], b->q[k]));
    return vmaxvq_u32(d) == 0;
}
#endif
static int step_7140(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls; const u128* const g = ctx->gpr;
    const uint32_t desc = g[3]._u32[0], arg = g[4]._u32[0];
    const uint32_t B = lq(ls, arg + 0x50u).w[0], A = lq(ls, arg + 0x40u).w[0];
    const dq zero = {{0, 0, 0, 0}};
    uint32_t keep = 0;   /* r34 word 0: a fragment unit's word at +0x30 equal to its shadow */
    const dq q16 = lq(ls, B + 16u), q32 = lq(ls, B + 32u);
    if (q16.w[0]) {
        const dq F30 = lq(ls, 0x12F30u), F40 = lq(ls, 0x12F40u), E80 = lq(ls, 0x12E80u), F60 = lq(ls, 0x12F60u),
                 C40 = lq(ls, 0x13040u), E20 = lq(ls, 0x12E20u), E10 = lq(ls, 0x12E10u), E30 = lq(ls, 0x12E30u),
                 E40 = lq(ls, 0x12E40u);
        stq(ls, B + 16u, zero);
#if defined(__aarch64__)
        {
            static const uint32_t ka[9] = { 0x12F30u, 0x12F40u, 0x12E80u, 0x12F60u, 0x13040u, 0x12E20u, 0x12E10u, 0x12E30u, 0x12E40u };
            uint32x4_t d = vdupq_n_u32(0);
            for (int k = 0; k < 9; k++) d = vorrq_u32(d, veorq_u32(t_tex.k[k], raw_q(ls, ka[k])));
            if (__builtin_expect(vmaxvq_u32(d) != 0, 0)) {
                for (int k = 0; k < 9; k++) t_tex.k[k] = raw_q(ls, ka[k]);
                memset(t_tex.set, 0, sizeof t_tex.set);
            }
        }
#endif
        for (uint32_t i = 0; i < 16; i++) {
            const uint32_t S = A + 240u + 32u * i, T = A + 10672u + 96u * i, H = B + 576u + 96u * i;
#if defined(__aarch64__)
            tex_in now;
            tex_read(&now, ls, S, T, H);
            if (t_tex.set[i] && tex_same(&now, &t_tex.in[i])) { keep |= t_tex.eq30[i] ? 0xFFFFu : 0u; continue; }
#endif
            const uint32_t m36 = 6684u + 32u * i, m39 = 6208u + 4u * i;
            const dq r17 = lq(ls, S), r66 = lq(ls, T), r67 = lq(ls, T + 0x50u), r19 = lq(ls, S + 0x10u);
            dq r16 = lq(ls, T + 0x10u), r20 = lq(ls, T + 0x20u);
            const dq h30 = lq(ls, H + 0x30u), h40 = lq(ls, H + 0x40u), h00 = lq(ls, H), h10 = lq(ls, H + 0x10u),
                     h20 = lq(ls, H + 0x20u), h50 = lq(ls, H + 0x50u);
            uint8_t b17[16], bC[16], bm[16];
            dq_bytes(r17, b17); dq_bytes(C40, bC);
            for (int k = 0; k < 16; k++) bm[k] = (uint8_t)(bC[k] & ~(b17[k] == 1 ? 0xFFu : 0u));
            const dq r63 = dq_from(bm);
            dq r10, r58, r59;
            for (int k = 0; k < 4; k++) {
                r10.w[k] = r19.w[k] == 0 ? 0 : ~0u;
                r58.w[k] = r16.w[k] + 4u;
                r59.w[k] = F40.w[k] + (k < 3 ? r63.w[k + 1] : 0);
            }
            const dq r15 = selb(shufb(r66, r67, F30), r17, E80);
            const dq r33 = {{r66.w[3], 0, 0, 0}};
            r20 = shufb(r20, r10, F60);
            r16 = shufb(r16, r58, r59);
            const int eq30 = h30.w[0] == r17.w[0];
            const int t0 = dq_ne(h00, r15), t1 = dq_ne(h10, r16), t2 = dq_ne(h20, r20),
                      t3 = r19.w[0] && (dq_ne(h40, r19) || dq_ne(h30, r17)), t4 = dq_ne(h50, r33);
            if (t0) {
                stq(ls, H, r15);
                const uint32_t a = shufb(E30, E30, (dq){{r15.w[0] >> 8, r15.w[1] >> 8, r15.w[2] >> 8, r15.w[3] >> 8}}).w[0];
                const uint32_t b = shufb(E40, E40, (dq){{r15.w[1], r15.w[2], r15.w[3], 0}}).w[0];
                wr1(ls, desc, (m36 - 20u) | 0x40000u,
                    ((a >> 16) & 255u) | (((a >> 8) & 255u) << 8) | ((a & 255u) << 16) | ((r15.w[2] & 255u) << 20) |
                    (((r15.w[0] & E80.w[0]) & 255u) << 12) | (b << 28));
            }
            if (t1) {
                stq(ls, H + 0x10u, r16);
                const uint32_t a = shufb(E10, E10, (dq){{r16.w[0] >> 16, r16.w[1] >> 16, r16.w[2] >> 16, r16.w[3] >> 16}}).w[0];
                wr1(ls, desc, (m36 - 8u) | 0x40000u,
                    (((r16.w[0] << 8) & 0xFFFFu) | 0x2000u) | ((a & 255u) << 16) | ((a >> 8) << 24));
            }
            if (t2) {
                const uint32_t x3 = r20.w[3] - 1u;
                const uint32_t sel = x3 & 0xBFBFBFBFu;
                const uint32_t a = shufb(E20, E20, (dq){{sel, 0, 0, 0}}).w[0];
                wr1(ls, desc, (m36 - 16u) | 0x40000u,
                    ((a & 255u) << 4) | (((r20.w[2] << 8) & 0xFFFFu) << 7) | ((r20.w[1] << 8) << 19) | (r20.w[0] << 31));
                stq(ls, H + 0x20u, r20);
            }
            if (t3) {
                stq(ls, H + 0x30u, r17);
                stq(ls, H + 0x40u, r19);
                const uint32_t p = S + 4u;
                const uint32_t b0 = rotw(ls, p, p + 13u) & 255u, b1 = rotw(ls, p + 1u, p + 14u) & 255u,
                               b2 = rotw(ls, p + 2u, p + 15u) & 255u, b3 = rotw(ls, p + 3u, p + 16u) & 255u,
                               b14 = rotw(ls, p + 14u, p + 27u) & 255u;
                wr_t w = wr_open(ls, desc);
                wr(&w, 0x80000u | (m36 - 28u));
                wr(&w, rotw(ls, p + 20u, p + 20u));
                wr(&w, (b14 + 1u) | (b3 << 2) | (b1 << 16) | (b2 << 4) | (b0 << 8) | 8u);
                wr(&w, 0x40000u | (m36 - 4u));
                wr(&w, (rotw(ls, p + 8u, p + 22u) << 16) | (rotw(ls, p + 10u, p + 24u) & 0xFFFFu));
                wr(&w, 0x40000u | m39);
                wr(&w, (rotw(ls, p + 12u, p + 26u) << 20) | rotw(ls, p + 16u, p));
                wr(&w, 0x40000u | (m36 - 12u));
                wr(&w, rotw(ls, p + 4u, p + 4u));
                wr_close(&w);
            }
            if (t4) { wr1(ls, desc, m36 | 0x40000u, r33.w[0]); stq(ls, H + 0x50u, r33); }
            keep |= eq30 ? 0xFFFFu : 0u;
#if defined(__aarch64__)
            if (!(t0 | t1 | t2 | t3 | t4)) { t_tex.in[i] = now; t_tex.eq30[i] = (uint8_t)eq30; t_tex.set[i] = 1; }
#endif
        }
        if (!keep) wr1(ls, desc, 0x41FD8u, 1u);
        if (!q32.w[0]) return 1;
    } else if (!q32.w[0]) return 1;
    const dq F30 = lq(ls, 0x12F30u), F60 = lq(ls, 0x12F60u), E30 = lq(ls, 0x12E30u);
    stq(ls, B + 32u, zero);
    for (uint32_t j = 0; j < 4; j++) {
        const uint32_t U = A + 240u + 32u * j, W = A + 10672u + 96u * j, G = B + 576u + 96u * j, m25 = 2332u + 32u * j;
        const dq r15 = lq(ls, U + 0x210u), r60 = lq(ls, W + 0x180u), r16s = lq(ls, W + 0x1A0u), r55 = lq(ls, W + 0x190u),
                 r26 = lq(ls, U + 0x200u);
        const dq g630 = lq(ls, G + 0x630u), g640 = lq(ls, G + 0x640u), g600 = lq(ls, G + 0x600u),
                 g610 = lq(ls, G + 0x610u), g620 = lq(ls, G + 0x620u), g650 = lq(ls, G + 0x650u);
        dq r75, r13;
        for (int k = 0; k < 4; k++) { r75.w[k] = r15.w[k] == 0 ? 0 : ~0u; r13.w[k] = r55.w[k] << 12; }
        const dq r12 = shufb(r60, zero, F30);
        const dq r24 = {{r60.w[3], 0, 0, 0}};
        const dq r16 = shufb(r16s, r75, F60);
        const int t0 = dq_ne(g600, r12), t1 = dq_ne(g610, r13), t2 = dq_ne(g620, r16),
                  t3 = r15.w[0] && (dq_ne(g630, r26) || dq_ne(g640, r15)), t4 = dq_ne(g650, r24);
        if (t0) {
            stq(ls, G + 0x600u, r12);
            const uint32_t a = shufb(E30, E30, (dq){{r12.w[0] >> 8, r12.w[1] >> 8, r12.w[2] >> 8, r12.w[3] >> 8}}).w[0];
            wr1(ls, desc, (m25 - 20u) | 0x40000u, (((a >> 8) & 255u) << 8) | ((a >> 16) & 255u));
        }
        if (t1) { stq(ls, G + 0x610u, r13); wr1(ls, desc, (m25 - 8u) | 0x40000u, (r13.w[0] << 8) & 0xFFFFu); }
        if (t2) {
            wr1(ls, desc, (m25 - 16u) | 0x40000u,
                (((r16.w[2] << 8) & 0xFFFFu) << 7) | ((r16.w[1] << 8) << 19) | (r16.w[0] << 31));
            stq(ls, G + 0x620u, r16);
        }
        if (t3) {
            stq(ls, G + 0x640u, r15);
            stq(ls, G + 0x630u, r26);
            const uint32_t p = U + 4u;
            const uint32_t b0 = rotw(ls, p, p + 13u) & 255u, b1 = rotw(ls, p + 1u, p + 14u) & 255u,
                           b2 = rotw(ls, p + 2u, p + 15u) & 255u, b14 = rotw(ls, p + 14u, p + 27u) & 255u;
            wr_t w = wr_open(ls, desc);
            wr(&w, 0x80000u | (m25 - 28u));
            wr(&w, rotw(ls, p + 20u, p + 20u));
            wr(&w, (b14 + 1u) | (b2 << 4) | (b0 << 8) | (b1 << 16));
            wr(&w, 0x40000u | (m25 - 12u));
            wr(&w, rotw(ls, p + 16u, p));
            wr(&w, 0x40000u | (m25 - 4u));
            wr(&w, (rotw(ls, p + 8u, p + 22u) << 16) | (rotw(ls, p + 10u, p + 24u) & 0xFFFFu));
            wr_close(&w);
        }
        if (t4) { wr1(ls, desc, m25 | 0x40000u, r24.w[0]); stq(ls, G + 0x650u, r24); }
    }
    if (!keep) wr1(ls, desc, 0x41FD8u, 2u);
    return 1;
}

/* ---- the hook ------------------------------------------------------------- */
/* A step, on the context: the hand-written ones read r3 and r4 and write local store; the generated ones
 * (spu_native_gen.py) do what the lifted code does, registers and channels included. */
typedef int (*draw_step_fn)(spu_context* ctx);

/* Check mode: a generated step's DMA runs twice (the native's, then the lifted step's). A GET twice reads the same;
 * a PUT the lifted run could read back (0x6180 gets a fragment program, patches it and puts it back) is undone
 * before the lifted run: the main memory it overwrote is kept here and put back. A list PUT is not kept: the check
 * is then skipped. */
extern uint8_t* vm_base;
u128 spu_rdch(spu_context* ctx, uint32_t channel);
void spu_wrch(spu_context* ctx, uint32_t channel, u128 value);
enum { UNDO_MAX = 64, UNDO_BYTES = 1u << 18 };
static __thread struct { int on, n, lost; uint32_t used; uint32_t ea[UNDO_MAX], size[UNDO_MAX], off[UNDO_MAX]; } t_undo;
static __thread uint8_t* t_undo_buf;
static void gen_wrch(spu_context* ctx, uint32_t channel, u128 value)
{
    if (__builtin_expect(t_undo.on, 0) && channel == MFC_Cmd) {
        const uint32_t cmd = value._u32[0] & 0xFFu;
        if (cmd >= 0x20 && cmd <= 0x22) {
            const uint32_t ea = ctx->mfc_eal, size = ctx->mfc_size;
            if (ctx->mfc_eah || t_undo.n >= UNDO_MAX || t_undo.used + size > UNDO_BYTES) t_undo.lost = 1;
            else {
                memcpy(t_undo_buf + t_undo.used, vm_base + ea, size);
                t_undo.ea[t_undo.n] = ea; t_undo.size[t_undo.n] = size; t_undo.off[t_undo.n] = t_undo.used;
                t_undo.used += size; t_undo.n++;
            }
        } else if (!(cmd & 0x40)) t_undo.lost = 1;   /* not a GET: a list PUT, a signal... */
    }
    spu_wrch(ctx, channel, value);
}
static void undo_puts(void)
{
    for (int i = t_undo.n - 1; i >= 0; i--) memcpy(vm_base + t_undo.ea[i], t_undo_buf + t_undo.off[i], t_undo.size[i]);
}

/* ---- the channels, as the lifted code has them (spu_lifter.py's header) ------------------------------------- */
u128 spu_rdch(spu_context* ctx, uint32_t channel);
extern int g_spu_ch_diag;
extern unsigned g_spu_ch_diag_gen;
static inline void spu_wrch_latch(spu_context* ctx, uint32_t channel, u128 value)
{
    if (__builtin_expect(g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag, 0)) {
        gen_wrch(ctx, channel, value);
        return;
    }
    const uint32_t v = value._u32[0];
    switch (channel) {
    case MFC_LSA:       ctx->mfc_lsa = v;        break;
    case MFC_EAH:       ctx->mfc_eah = v;        break;
    case MFC_EAL:       ctx->mfc_eal = v;        break;
    case MFC_Size:      ctx->mfc_size = v;       break;
    case MFC_TagID:     ctx->mfc_tag = v & 0x1F; break;
    case MFC_WrTagMask: ctx->mfc_tag_mask = v;   break;
    default:            gen_wrch(ctx, channel, value); break;
    }
}
static inline u128 spu_rdch_latch(spu_context* ctx, uint32_t channel)
{
    if (__builtin_expect(g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag, 0))
        return spu_rdch(ctx, channel);
    switch (channel) {
    case MFC_RdTagStat:    return spu_make_preferred_u32(ctx->mfc_tag_status);
    case MFC_RdAtomicStat: return spu_make_preferred_u32(ctx->atomic_stat);
    case MFC_RdTagMask:    return spu_make_preferred_u32(ctx->mfc_tag_mask);
    default:               return spu_rdch(ctx, channel);
    }
}
static inline void gen_stq(uint8_t* ls, uint32_t a, u128 v)
{
    dq q = {{v._u32[0], v._u32[1], v._u32[2], v._u32[3]}};
    stq(ls, a, q);
}
static int room(const uint8_t* ls, uint32_t desc, uint32_t n)
{
    const uint32_t c = cur_of(ls, desc);
    return (c & 3u) == 0 && c + n <= SPU_LS_SIZE && (c >= desc + 16u || c + n <= desc);
}
static inline void tag_wait(spu_context* ctx, uint32_t mask)
{
    u128 q;
    q._u32[0] = q._u32[1] = q._u32[2] = q._u32[3] = mask;
    spu_wrch_latch(ctx, MFC_WrTagMask, q);
    q._u32[0] = q._u32[1] = q._u32[2] = q._u32[3] = 2u;
    gen_wrch(ctx, MFC_WrTagUpdate, q);
    (void)spu_rdch_latch(ctx, MFC_RdTagStat);
}
static inline void dma(spu_context* ctx, uint32_t lsa, uint32_t ea, uint32_t size, uint32_t tag, uint32_t cmd)
{
    u128 q;
#define DMA_CH(ch, v) do { q._u32[0] = q._u32[1] = q._u32[2] = q._u32[3] = (v); spu_wrch_latch(ctx, (ch), q); } while (0)
    DMA_CH(MFC_LSA, lsa); DMA_CH(MFC_EAL, ea); DMA_CH(MFC_Size, size); DMA_CH(MFC_TagID, tag);
#undef DMA_CH
    q._u32[0] = q._u32[1] = q._u32[2] = q._u32[3] = cmd;
    gen_wrch(ctx, MFC_Cmd, q);
}
enum { DRAW_STEPS = 10 };
/* the steps in the order 0x5400 calls them, then 0x5400 (the steps and its tail 0x6180) and 0xCA40 (the command) */
static const char* const k_step_name[DRAW_STEPS] = {"54B8", "59C0", "6B30", "6840", "7140", "7D70", "8CB8", "5400", "CA40", "6180"};

static int draw_mode(void)
{
    static int mode = 1;
    PS3_KNOB(mode, ps3_env_int("SPU_NATIVE_DRAW", 1));
    return mode;
}
static int draw_mask(void)
{
    /* default: all ten, written by hand; together 19.2 i/s against 17.7 lifted on the Erista (Palace, same NRO,
     * console/h33_*, 2026-12-19), 15-18 ms less CPU an image */
    static int mask = 0x3FF;
    PS3_KNOB(mask, ps3_env_int("SPU_NATIVE_DRAW_MASK", 0x3FF));
    return mask;
}

/* The descriptor is a quadword, and the buffer from cur on (4 KB: more than any step writes) is clear of it and of the
 * end of local store, so a step's methods can be written as plain words. */
static int draw_pre(const uint8_t* ls, uint32_t desc)
{
    if (desc & 15u || desc >= SPU_LS_SIZE) return 0;
    const uint32_t c = cur_of(ls, desc);
    return (c & 3u) == 0 && c + 4096u <= SPU_LS_SIZE && (c >= desc + 16u || c + 4096u <= desc);
}

static __thread int t_inside;
static int s_bad[DRAW_STEPS];

typedef void (*draw_lifted_fn)(spu_context*);
draw_lifted_fn spu_lookup(uint32_t addr, int image_id);   /* spu_channels.c */

static int draw_check(spu_context* ctx, int k, draw_step_fn fn, uint32_t entry)
{
    static unsigned long long checked[DRAW_STEPS], tick[DRAW_STEPS];
    if (++tick[k] % 8u) return 0;
    const draw_lifted_fn lifted = spu_lookup(entry, (int)ctx->image_id);
    if (!lifted) return 0;
    /* the native on the context, its local store and registers kept aside, the context put back as it was, then the
     * lifted step: a DMA the step makes runs twice, with the same data */
    static __thread uint8_t *was, *nat;
    static __thread u128* gw;
    if (!was && !(was = (uint8_t*)malloc(SPU_LS_SIZE))) return 0;
    if (!nat && !(nat = (uint8_t*)malloc(SPU_LS_SIZE))) return 0;
    if (!gw && !(gw = (u128*)malloc(2 * 128 * sizeof(u128)))) return 0;
    u128* const gn = gw + 128;
    uint8_t* const ls = ctx->ls;
    const uint32_t r3 = ctx->gpr[3]._u32[0], r4 = ctx->gpr[4]._u32[0];
    memcpy(was, ls, SPU_LS_SIZE);
    memcpy(gw, ctx->gpr, 128 * sizeof(u128));
    if (!t_undo_buf && !(t_undo_buf = (uint8_t*)malloc(UNDO_BYTES))) return 0;
    t_undo.n = 0; t_undo.used = 0; t_undo.lost = 0; t_undo.on = 1;
    t_inside = 1;
    const int ok = fn(ctx);
    t_inside = 0;
    t_undo.on = 0;
    undo_puts();
    memcpy(nat, ls, SPU_LS_SIZE);
    memcpy(gn, ctx->gpr, 128 * sizeof(u128));
    memcpy(ls, was, SPU_LS_SIZE);
    memcpy(ctx->gpr, gw, 128 * sizeof(u128));
    if (!ok) return 0;
    if (t_undo.lost) {   /* a PUT that could not be kept: not this time (the lifted step runs below, unchecked) */
        static unsigned long long lost;
        ++lost;
        if ((lost & (lost - 1u)) == 0) fprintf(stderr, "[spu-draw] %s: %llu checks skipped (a PUT not kept)\n", k_step_name[k], lost);
    }
    const uint32_t ret = ctx->gpr[0]._u32[0], sp = ctx->gpr[1]._u32[0];
    const int32_t si = (int32_t)ctx->image_id;
    t_inside = 1;
    ctx->host_depth++;
    lifted(ctx);
    spu_call_done(ctx, ret, si);
    t_inside = 0;
    if (t_undo.lost) return 1;
    checked[k]++;
    const uint32_t lo = (sp - 0x1000u) & LSM & ~15u, hi = sp & LSM & ~15u;
    int bad = 0;
    for (int r = 0; r < 128 && !bad; r++)
        if ((r == 1 || r >= 80) && memcmp(&gn[r], &ctx->gpr[r], sizeof(u128))) {
            bad = 1;
            fprintf(stderr, "[spu-draw] %s MISMATCH in r%d: native %08X, lifted %08X\n", k_step_name[k], r, gn[r]._u32[0],
                    ctx->gpr[r]._u32[0]);
        }
    for (uint32_t a = 0; a < SPU_LS_SIZE && !bad; a += 16)
        if ((a < lo || a >= hi || lo > hi) && memcmp(nat + a, ls + a, 16)) {
            bad = 1;
            fprintf(stderr, "[spu-draw] %s MISMATCH at LS 0x%05X: native %08X %08X %08X %08X, lifted %08X %08X %08X %08X "
                    "(r3 %05X r4 %05X)\n", k_step_name[k], a, be32(nat + a), be32(nat + a + 4), be32(nat + a + 8),
                    be32(nat + a + 12), be32(ls + a), be32(ls + a + 4), be32(ls + a + 8), be32(ls + a + 12), r3, r4);
        }
    if (bad) { s_bad[k] = 1; fprintf(stderr, "[spu-draw] %s: native off (mismatch after %llu checks)\n", k_step_name[k], checked[k]); }
    else if ((checked[k] & (checked[k] - 1)) == 0)
        fprintf(stderr, "[spu-draw] %s: %llu checked, 0 mismatches\n", k_step_name[k], checked[k]);
    return 1;   /* the lifted step ran: the caller returns as from it */
}

static int draw_hook(spu_context* ctx, int k, draw_step_fn fn, uint32_t entry)
{
    const int mode = draw_mode();
    if (!mode || t_inside || s_bad[k] || !(draw_mask() & (1 << k))) return 0;
    if (!draw_pre(ctx->ls, ctx->gpr[3]._u32[0])) return 0;
    if (mode == 2) return draw_check(ctx, k, fn, entry);
    if (!fn(ctx)) return 0;
    ctx->steps += 100u;
    return 1;
}

int spu_hook_draw_54b8(spu_context* ctx) { return draw_hook(ctx, 0, step_54b8, 0x54B8u); }
int spu_hook_draw_59c0(spu_context* ctx) { return draw_hook(ctx, 1, step_59c0, 0x59C0u); }
int spu_hook_draw_6b30(spu_context* ctx) { return draw_hook(ctx, 2, step_6b30, 0x6B30u); }
int spu_hook_draw_6840(spu_context* ctx) { return draw_hook(ctx, 3, step_6840, 0x6840u); }
int spu_hook_draw_7140(spu_context* ctx) { return draw_hook(ctx, 4, step_7140, 0x7140u); }

/* ---- dq with the SPU's vector semantics (bytes big-endian: byte 0 = the top of word 0) ---------------------- */
static inline unsigned d_byte(dq q, unsigned k) { return (q.w[k >> 2] >> (24u - 8u * (k & 3u))) & 255u; }
static inline dq d_frombytes(const unsigned b[16])
{
    dq r;
    for (int i = 0; i < 4; i++) r.w[i] = (b[4 * i] << 24) | (b[4 * i + 1] << 16) | (b[4 * i + 2] << 8) | b[4 * i + 3];
    return r;
}
static inline dq d_splat(uint32_t v) { dq r = {{v, v, v, v}}; return r; }
#define D_LANES(expr) do { for (int i_ = 0; i_ < 4; i_++) { const uint32_t x = a.w[i_]; (void)x; r.w[i_] = (expr); } } while (0)
static inline dq d_ori(dq a, int imm) { dq r; D_LANES(x | (uint32_t)imm); return r; }
static inline dq d_andi(dq a, int imm) { dq r; D_LANES(x & (uint32_t)imm); return r; }
static inline dq d_ceqi(dq a, int imm) { dq r; D_LANES(x == (uint32_t)imm ? ~0u : 0u); return r; }
static inline dq d_clgti(dq a, int imm) { dq r; D_LANES(x > (uint32_t)imm ? ~0u : 0u); return r; }
static inline dq d_shli(dq a, int n) { dq r; n &= 0x3F; D_LANES(n > 31 ? 0u : x << n); return r; }
static inline dq d_a(dq a, dq b) { dq r; for (int i = 0; i < 4; i++) r.w[i] = a.w[i] + b.w[i]; return r; }
static inline dq d_selb(dq a, dq b, dq m) { return selb(a, b, m); }
static inline dq d_rotqbyi(dq a, int n)
{
    unsigned b[16];
    for (unsigned k = 0; k < 16; k++) b[k] = d_byte(a, (k + (unsigned)n) & 15u);
    return d_frombytes(b);
}
static inline dq d_rotqby(dq a, dq n) { return d_rotqbyi(a, (int)(n.w[0] & 15u)); }
static inline dq d_shlqbyi(dq a, int n)
{
    unsigned b[16];
    n &= 31;
    for (unsigned k = 0; k < 16; k++) b[k] = k + (unsigned)n < 16u ? d_byte(a, k + (unsigned)n) : 0u;
    return d_frombytes(b);
}
static inline dq d_cgtbi(dq a, int imm)
{
    unsigned b[16];
    for (unsigned k = 0; k < 16; k++) b[k] = (int8_t)d_byte(a, k) > (int8_t)imm ? 255u : 0u;
    return d_frombytes(b);
}
static inline dq d_ceqbi(dq a, int imm)
{
    unsigned b[16];
    for (unsigned k = 0; k < 16; k++) b[k] = d_byte(a, k) == ((unsigned)imm & 255u) ? 255u : 0u;
    return d_frombytes(b);
}
static inline dq d_xsbh(dq a)
{
    unsigned b[16];
    for (unsigned h = 0; h < 8; h++) {
        const unsigned lo = d_byte(a, 2u * h + 1u);
        b[2 * h] = (lo & 0x80u) ? 255u : 0u; b[2 * h + 1] = lo;
    }
    return d_frombytes(b);
}
static inline dq d_ceqhi(dq a, int imm)
{
    unsigned b[16];
    for (unsigned h = 0; h < 8; h++) {
        const unsigned v = (d_byte(a, 2u * h) << 8) | d_byte(a, 2u * h + 1u);
        b[2 * h] = b[2 * h + 1] = v == ((unsigned)imm & 0xFFFFu) ? 255u : 0u;
    }
    return d_frombytes(b);
}
#undef D_LANES
static inline dq u2d(u128 v) { dq r = {{v._u32[0], v._u32[1], v._u32[2], v._u32[3]}}; return r; }
static inline u128 d2u(dq v) { u128 r; for (int i = 0; i < 4; i++) r._u32[i] = v.w[i]; return r; }
static inline uint32_t clz32(uint32_t x) { return x ? (uint32_t)__builtin_clz(x) : 32u; }

/* ---- step 5: 0x7D70, the blend, the raster and the viewport ------------------------------------------------- */
/* Five blocks of A (A+0, ... A+0x40) against their shadows (B + 2496 + 0x100 ...): two words chosen by A+0x40's
 * low bits (0x1EA4, 0x1EAC), the whole state (a byte-by-byte selection, 0x7EE0, then a table of 16 by its index:
 * 0x194, 0x18C, 0x1B4, 0x198, 0x208, 0x22C, 0x280, 0x220, 0x2B8, 0x200, 0x1D88; indices without a case end the step),
 * the viewport (A+0x50, float scale and offset: 0xA00, 0x394, 0xA20 twice) and the scissor (A+0x60: 0x8C0). */
static int step_7d70(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t desc = ctx->gpr[3]._u32[0], arg = ctx->gpr[4]._u32[0];
    const uint32_t B = lq(ls, arg + 0x50u).w[0];
    if (!lq(ls, B + 48u).w[0]) return 1;
    stq(ls, B + 48u, d_splat(0));
    const dq K46 = lq(ls, 0x12F50u), K22 = lq(ls, 0x12E60u);
    const uint32_t A = lq(ls, arg + 0x40u).w[0], H = B + 2496u;
    const dq m61 = lq(ls, B + 80u), m21 = lq(ls, B + 96u);
    const dq a0 = lq(ls, A), a1 = lq(ls, A + 0x10u), a2 = lq(ls, A + 0x20u), a3 = lq(ls, A + 0x30u),
             a4 = lq(ls, A + 0x40u), a5 = lq(ls, A + 0x50u), a6 = lq(ls, A + 0x60u);
    dq m19, m47;
    for (int i = 0; i < 4; i++) {
        m19.w[i] = (m61.w[i] == 6u || m61.w[i] == 4u) ? 1u : 0u;
        m47.w[i] = ((a4.w[i] & 255u) == 2u || !m19.w[i]) ? 1u : 0u;
    }
    const uint32_t P = H + 16u * (a4.w[0] & 7u);
    const dq m39 = lq(ls, P), m38 = lq(ls, P + 0x80u), m2 = shufb(m47, m19, K46);
    const int t14 = dq_ne(lq(ls, H + 0x100u), a0) || dq_ne(lq(ls, H + 0x110u), a1) || dq_ne(lq(ls, H + 0x120u), a2) ||
                    dq_ne(lq(ls, H + 0x130u), a3) || dq_ne(lq(ls, H + 0x140u), a4);
    const int t4 = a4.w[2] && dq_ne(m39, m2), t13 = a4.w[2] && dq_ne(m38, m21);
    const int t35 = dq_ne(lq(ls, H + 0x150u), a5), t36 = dq_ne(lq(ls, H + 0x160u), a6);
    if (t4) {
        stq(ls, P, m2);
        emit1(ls, desc, 0x41EA4u, (m19.w[0] & 255u) | (((m2.w[0] >> 16) & 255u) << 4));
    }
    if (t13) {
        stq(ls, P + 0x80u, m21);
        emit1(ls, desc, 0x41EACu, (shufb(K22, K22, m21).w[0] & 255u) | ((m21.w[1] & 255u) << 16) | (m21.w[2] << 24));
    }
    if (t14) {
    dq r2 = {{0, 0, 0, 0}}, r3 = {{0, 0, 0, 0}}, r4 = {{0, 0, 0, 0}}, r5 = {{0, 0, 0, 0}}, r6 = {{0, 0, 0, 0}}, r7 = {{0, 0, 0, 0}}, r8 = {{0, 0, 0, 0}}, r9 = {{0, 0, 0, 0}}, r10 = {{0, 0, 0, 0}}, r11 = {{0, 0, 0, 0}}, r12 = {{0, 0, 0, 0}}, r13 = {{0, 0, 0, 0}}, r14 = {{0, 0, 0, 0}}, r15 = {{0, 0, 0, 0}}, r16 = {{0, 0, 0, 0}}, r17 = {{0, 0, 0, 0}}, r18 = {{0, 0, 0, 0}}, r19 = {{0, 0, 0, 0}}, r20 = {{0, 0, 0, 0}}, r21 = {{0, 0, 0, 0}}, r22 = {{0, 0, 0, 0}}, r23 = {{0, 0, 0, 0}}, r24 = {{0, 0, 0, 0}}, r25 = {{0, 0, 0, 0}}, r26 = {{0, 0, 0, 0}}, r27 = {{0, 0, 0, 0}}, r28 = {{0, 0, 0, 0}}, r29 = {{0, 0, 0, 0}}, r30 = {{0, 0, 0, 0}}, r31 = {{H, H, H, H}}, r37 = {{0, 0, 0, 0}}, r38 = {{0, 0, 0, 0}}, r39 = {{0, 0, 0, 0}}, r40 = {{0, 0, 0, 0}}, r41 = {{0, 0, 0, 0}}, r42 = {{0, 0, 0, 0}}, r43 = {{0, 0, 0, 0}}, r44 = {{0, 0, 0, 0}}, r45 = {{0, 0, 0, 0}}, r46 = {{0, 0, 0, 0}}, r47 = {{0, 0, 0, 0}}, r48 = {{0, 0, 0, 0}}, r49 = {{0, 0, 0, 0}}, r50 = {{0, 0, 0, 0}}, r51 = {{0, 0, 0, 0}}, r52 = {{0, 0, 0, 0}}, r53 = {{0, 0, 0, 0}}, r54 = {{0, 0, 0, 0}}, r55 = {{0, 0, 0, 0}}, r56 = {{0, 0, 0, 0}}, r57 = {{0, 0, 0, 0}}, r58 = {{0, 0, 0, 0}}, r59 = {{0, 0, 0, 0}}, r60 = {{0, 0, 0, 0}}, r61 = {{0, 0, 0, 0}}, r62 = {{0, 0, 0, 0}}, r63 = {{0, 0, 0, 0}}, r64 = {{0, 0, 0, 0}}, r65 = {{0, 0, 0, 0}}, r66 = {{0, 0, 0, 0}}, r67 = {{0, 0, 0, 0}}, r68 = {{0, 0, 0, 0}}, r69 = {{0, 0, 0, 0}}, r70 = {{0, 0, 0, 0}}, r71 = {{0, 0, 0, 0}}, r72 = {{0, 0, 0, 0}}, r73 = {{0, 0, 0, 0}}, r74 = {{0, 0, 0, 0}}, r75 = {{0, 0, 0, 0}}, r76 = {{0, 0, 0, 0}}, r77 = {{0, 0, 0, 0}}, r78 = {{0, 0, 0, 0}}, r79 = {{0, 0, 0, 0}};
    /* 7EE0 */ r28 = d_splat((uint32_t)(int32_t)0);
    /* 7EE4 */ r56 = a0;
    /* 7EE8 */ r26 = d_splat((uint32_t)(int32_t)0);
    /* 7EEC */ r43 = d_splat(0);
    /* 7EF0 */ r29 = d_splat((uint32_t)(int32_t)0);
    /* 7EF4 */ r40 = d_splat(0);
    /* 7EF8 */ r42 = d_splat((uint32_t)(int32_t)16);
    /* 7EFC */ r62 = d_splat(0);
    /* 7F00 */ r30 = d_splat((uint32_t)(int32_t)1);
    /* 7F04 */ r64 = d_splat((uint32_t)(int32_t)64);
    /* 7F08 */ stq(ls, r31.w[0] + (uint32_t)256, r56);
    /* 7F0C */ r55 = a1;
    /* 7F10 */ stq(ls, r31.w[0] + (uint32_t)272, r55);
    /* 7F14 */ r54 = a2;
    /* 7F18 */ stq(ls, r31.w[0] + (uint32_t)288, r54);
    /* 7F1C */ r53 = a3;
    /* 7F20 */ stq(ls, r31.w[0] + (uint32_t)304, r53);
    /* 7F24 */ r52 = a4;
    /* 7F28 */ stq(ls, r31.w[0] + (uint32_t)320, r52);
    /* 7F2C */ r14 = a0;
    /* 7F30 */ r63 = d_rotqbyi(r14, 8);
    /* 7F34 */ if (!r63.w[0]) goto L7F80;
    /* 7F38 */ r59 = d_splat((uint32_t)(int32_t)1);
    /* 7F3C */ r68 = a0;
    /* 7F40 */ r58 = d_splat((uint32_t)(int32_t)2);
    /* 7F44 */ r28 = d_splat((uint32_t)(int32_t)1);
    /* 7F48 */ r29 = d_splat((uint32_t)(int32_t)1);
    /* 7F50 */ r66 = d_cgtbi(r68, -1);
    /* 7F54 */ r42 = d_rotqbyi(r68, 13);
    /* 7F5C */ r62 = d_rotqbyi(r68, 14);
    /* 7F60 */ r61 = d_xsbh(r66);
    /* 7F64 */ r64 = d_rotqbyi(r68, 12);
    /* 7F6C */ r43 = d_rotqbyi(r68, 2);
    /* 7F70 */ r57 = d_ceqhi(r61, 0);
    /* 7F74 */ r26 = d_rotqbyi(r68, 4);
    /* 7F78 */ r40 = d_rotqbyi(r68, 15);
    /* 7F7C */ r30 = d_selb(r59, r58, r57);
L7F80:;
    /* 7F80 */ r73 = d_ori(r28, 2);
    /* 7F84 */ r12 = a1;
    /* 7F88 */ r5 = d_splat((uint32_t)(int32_t)1);
    /* 7F8C */ r52 = a2;
    /* 7F90 */ r2 = d_splat((uint32_t)(int32_t)1);
    /* 7F94 */ r44 = a3;
    /* 7F98 */ r67 = d_splat((uint32_t)(int32_t)1);
    /* 7F9C */ r17 = a4;
    /* 7FA0 */ r70 = d_splat((uint32_t)(int32_t)2);
    /* 7FA4 */ r16 = d_splat(0);
    /* 7FA8 */ r21 = d_splat((uint32_t)(int32_t)1);
    /* 7FB0 */ r4 = d_cgtbi(r12, -1);
    /* 7FB4 */ r37 = d_rotqbyi(r12, 8);
    /* 7FB8 */ r76 = d_ori(r12, 0);
    /* 7FBC */ r38 = d_rotqbyi(r52, 8);
    /* 7FC0 */ r9 = d_xsbh(r4);
    /* 7FC4 */ r39 = d_rotqbyi(r44, 8);
    /* 7FC8 */ r58 = d_ori(r17, 0);
    /* 7FCC */ r49 = d_rotqbyi(r12, 15);
    /* 7FD0 */ r79 = d_ceqi(r37, 0);
    /* 7FD4 */ r78 = d_rotqbyi(r12, 13);
    /* 7FD8 */ r61 = d_ceqi(r38, 0);
    /* 7FDC */ r27 = d_rotqbyi(r12, 4);
    /* 7FE0 */ r28 = d_selb(r73, r28, r79);
    /* 7FE4 */ r41 = d_rotqbyi(r12, 2);
    /* 7FE8 */ r48 = d_ceqi(r39, 0);
    /* 7FEC */ r47 = d_rotqbyi(r52, 15);
    /* 7FF0 */ r19 = d_ori(r28, 4);
    /* 7FF4 */ r13 = d_rotqbyi(r44, 13);
    /* 7FF8 */ r3 = d_ceqi(r37, 0);
    /* 7FFC */ r6 = d_rotqbyi(r44, 15);
    /* 8000 */ r18 = d_selb(r19, r28, r61);
    /* 8004 */ r55 = d_rotqbyi(r52, 13);
    /* 8008 */ r8 = d_selb(r5, r29, r3);
    /* 800C */ r60 = d_rotqbyi(r17, 8);
    /* 8010 */ r46 = d_ori(r18, 8);
    /* 8014 */ r51 = d_rotqbyi(r17, 4);
    /* 8018 */ r68 = d_ceqhi(r9, 0);
    /* 801C */ r66 = d_rotqbyi(r17, 15);
    /* 8020 */ r7 = d_selb(r46, r18, r48);
    /* 8024 */ r65 = d_rotqbyi(r17, 2);
    /* 8028 */ r10 = d_ceqi(r38, 0);
    /* 802C */ r59 = d_rotqbyi(r76, 14);
    /* 8030 */ r7 = d_andi(r7, 255);
    /* 8034 */ r57 = d_rotqbyi(r76, 12);
    /* 8038 */ r61 = d_selb(r2, r8, r10);
    /* 803C */ r56 = d_rotqbyi(r52, 14);
    /* 8040 */ r69 = d_shli(r7, 2);
    /* 8044 */ r54 = d_rotqbyi(r52, 12);
    /* 8048 */ r50 = d_selb(r67, r70, r68);
    /* 804C */ r53 = d_rotqbyi(r44, 14);
    /* 8050 */ r70 = d_splat(33196u & 0x3FFFFu);
    /* 8054 */ r73 = d_rotqbyi(r17, 14);
    /* 8058 */ r19 = d_ceqi(r39, 0);
    /* 805C */ r79 = d_rotqbyi(r17, 8);
    /* 8060 */ r12 = d_cgtbi(r52, -1);
    /* 8064 */ r76 = d_rotqbyi(r17, 12);
    /* 8068 */ r15 = d_selb(r21, r61, r19);
    /* 806C */ r19 = lq(ls, r70.w[0] + r69.w[0]);
    /* 8070 */ r28 = d_xsbh(r12);
    /* 8074 */ r52 = d_rotqbyi(r44, 12);
    /* 8078 */ r61 = d_a(r69, r70);
    /* 807C */ r48 = d_ceqhi(r28, 0);
    /* 8080 */ r14 = d_cgtbi(r44, -1);
    /* 8084 */ r44 = d_rotqbyi(r17, 13);
    /* 8088 */ r20 = d_ceqi(r37, 0);
    /* 8090 */ r17 = d_xsbh(r14);
    /* 8094 */ r28 = d_rotqby(r19, r61);
    /* 8098 */ r18 = d_splat((uint32_t)(int32_t)1);
    /* 809C */ r46 = d_splat((uint32_t)(int32_t)2);
    /* 80A0 */ r11 = d_cgtbi(r58, -1);
    /* 80A8 */ r3 = d_selb(r18, r46, r48);
    /* 80B0 */ r22 = d_selb(r49, r40, r20);
    /* 80B4 */ r18 = d_splat(0);
    /* 80B8 */ r5 = d_selb(r50, r30, r20);
    /* 80BC */ r45 = d_ceqi(r38, 0);
    /* 80C0 */ r10 = d_ceqhi(r17, 0);
    /* 80C4 */ r24 = d_xsbh(r11);
    /* 80C8 */ r4 = d_splat((uint32_t)(int32_t)1);
    /* 80CC */ r25 = d_splat((uint32_t)(int32_t)2);
    /* 80D0 */ r8 = d_ceqbi(r15, 0);
    /* 80D8 */ r40 = d_selb(r47, r22, r45);
    /* 80DC */ r47 = d_splat(0);
    /* 80E0 */ r30 = d_selb(r3, r5, r45);
    /* 80E4 */ r9 = d_selb(r4, r25, r10);
    /* 80E8 */ r77 = d_ceqi(r37, 0);
    /* 80EC */ r72 = d_ceqhi(r24, 0);
    /* 80F0 */ r2 = d_ceqi(r39, 0);
    /* 80F4 */ r20 = d_shlqbyi(r77, 0);
    /* 80F8 */ r71 = d_xsbh(r8);
    /* 80FC */ r75 = d_splat((uint32_t)(int32_t)1);
    /* 8100 */ r74 = d_splat((uint32_t)(int32_t)2);
    /* 8108 */ r50 = d_ceqhi(r71, 0);
    /* 810C */ r71 = d_splat(0);
    /* 8110 */ r23 = d_selb(r27, r26, r77);
    /* 8114 */ r29 = d_selb(r9, r30, r2);
    /* 8118 */ r25 = d_selb(r6, r40, r2);
    /* 8120 */ r42 = d_selb(r78, r42, r77);
    /* 8124 */ r78 = d_splat(0);
    /* 8128 */ r67 = d_selb(r75, r74, r72);
    /* 812C */ r24 = d_selb(r41, r43, r77);
    /* 8130 */ r68 = d_ceqi(r38, 0);
    /* 8134 */ r72 = d_ceqi(r60, 0);
    /* 8138 */ r48 = d_ceqi(r38, 0);
    /* 813C */ r27 = d_ceqi(r39, 0);
    /* 8140 */ r17 = d_splat((uint32_t)(int32_t)64);
    /* 8144 */ r9 = d_selb(r51, r23, r50);
    /* 8148 */ r45 = d_selb(r55, r42, r68);
    /* 814C */ r3 = d_selb(r67, r29, r50);
    /* 8150 */ r22 = d_selb(r66, r25, r50);
    /* 8154 */ r4 = d_selb(r65, r24, r50);
    /* 8158 */ r2 = d_splat((uint32_t)(int32_t)2);
    /* 815C */ r75 = d_splat((uint32_t)(int32_t)64);
    /* 8160 */ r70 = d_clgti(r7, 15);
    /* 8164 */ r19 = d_selb(r56, r47, r48);
    /* 8168 */ r16 = d_selb(r59, r16, r20);
    /* 816C */ r46 = d_selb(r57, r17, r20);
    /* 8170 */ r47 = d_selb(r54, r17, r48);
    /* 8174 */ r42 = d_selb(r13, r45, r27);
    /* 8178 */ r26 = d_selb(r9, r23, r72);
    /* 817C */ r13 = d_selb(r44, r2, r72);
    /* 8180 */ r20 = d_selb(r53, r18, r27);
    /* 8184 */ r48 = d_selb(r52, r17, r27);
    /* 8188 */ r30 = d_selb(r3, r29, r72);
    /* 818C */ r40 = d_selb(r22, r25, r72);
    /* 8190 */ r43 = d_selb(r4, r24, r72);
    /* 8194 */ r44 = d_selb(r79, r78, r72);
    /* 8198 */ r49 = d_selb(r76, r75, r72);
    /* 81A0 */ r23 = d_selb(r73, r71, r72);
    /* 81A4 */ if (r70.w[0]) return 1;

        static const int8_t k_case[16] = {0, 1, 2, 19, -1, -1, -1, 23, -1, -1, -1, -1, -1, -1, -1, 31};
        const int id = k_case[r7.w[0] & 15u];
        if (id < 0) return 1;
        const uint32_t F = 0xFEED0000u, x43 = r43.w[0] & 0xFFFFu, x26 = r26.w[0] & 0xFFFFu;
        const uint32_t v55 = ((31u - clz32(x26)) << 24) | ((31u - clz32(x43)) << 16) | ((r13.w[0] & 255u) << 5) |
                             ((r30.w[0] & 255u) << 8) | (r42.w[0] & 255u) | ((r40.w[0] & 255u) << 12);
        wr_t w = wr_open(ls, desc);
        wr(&w, 0x40194u); wr(&w, F + (r62.w[0] & 255u));
        wr(&w, 0x4018Cu); wr(&w, F + (r16.w[0] & 255u));
        wr(&w, 0x801B4u); wr(&w, F + (r19.w[0] & 255u)); wr(&w, F + (r20.w[0] & 255u));
        wr(&w, 0x40198u); wr(&w, F + (r23.w[0] & 255u));
        wr(&w, 0x180208u); wr(&w, v55); wr(&w, r64.w[0]); wr(&w, r63.w[0]); wr(&w, r44.w[0]); wr(&w, r37.w[0]); wr(&w, r46.w[0]);
        wr(&w, 0x4022Cu); wr(&w, r49.w[0]);
        wr(&w, 0x100280u); wr(&w, r47.w[0]); wr(&w, r48.w[0]); wr(&w, r38.w[0]); wr(&w, r39.w[0]);
        wr(&w, 0x40220u); wr(&w, (uint32_t)id);
        wr(&w, 0x402B8u); wr(&w, 0u);
        wr(&w, 0x80200u); wr(&w, x43 << 16); wr(&w, x26 << 16);
        wr(&w, 0x41D88u); wr(&w, (x26 - ((x26 >> 12) & 1u)) | 0x1000u);
        wr_close(&w);
    }
    if (t35) {
        stq(ls, H + 0x150u, a5);
        const dq K76 = lq(ls, 0x12FC0u), K47 = lq(ls, 0x12EB0u), K16 = lq(ls, 0x12E70u);
        dq d58, d56;
        const dq s4 = {{a5.w[1], a5.w[2], a5.w[3], 0}}, r48 = {{0, 0, a5.w[3], 0}};
        for (int i = 0; i < 4; i++) { d58.w[i] = s4.w[i] - a5.w[i]; d56.w[i] = a5.w[i] & K47.w[i]; }
        const u128 f73 = spu_cuflt(d2u(shufb(a5, a5, K76)), 155), f4 = spu_cuflt(d2u(shufb(d58, d58, K76)), 154);
        const u128 f18 = spu_fs(d2u(r48), d2u(d56));
        const dq f29 = u2d(spu_fma(f4, d2u(K16), f18)), f68 = u2d(spu_fa(spu_fa(f73, f4), d2u(d56)));
        wr_t w = wr_open(ls, desc);
        wr(&w, 0x80A00u); wr(&w, (d58.w[0] & 0xFFFF0000u) | (a5.w[0] >> 16)); wr(&w, (d58.w[0] << 16) | (a5.w[0] & 0xFFFFu));
        wr(&w, 0x80394u); wr(&w, a5.w[2]); wr(&w, a5.w[3]);
        for (int rep = 0; rep < 2; rep++) {
            wr(&w, 0x200A20u);
            for (int i = 0; i < 4; i++) wr(&w, f68.w[i]);
            for (int i = 0; i < 4; i++) wr(&w, f29.w[i]);
        }
        wr_close(&w);
    }
    if (t36) {
        stq(ls, H + 0x160u, a6);
        wr_t w = wr_open(ls, desc);
        wr(&w, 0x808C0u);
        wr(&w, ((a6.w[2] - a6.w[0]) << 16) | (a6.w[0] & 0xFFFFu));
        wr(&w, ((a6.w[3] - a6.w[1]) << 16) | (a6.w[1] & 0xFFFFu));
        wr_close(&w);
    }
    return 1;
}


/* ---- our own commands in the list (RSX_COMPACT, rsx_commands.h) ------------------------------------------------ */
/* Of the Palace's 34,200 words an image, 15,550 were vertex programs, the same bytes from the same places each time, and of
 * its 7,900 packets half said its 300 draws (2026-12-30). Not in the check mode: the lifted code writes the title's. */
#define RSX_COMPACT 0xFEAC0000u
#define RSX_COMPACT_VP 1u
#define RSX_COMPACT_DRAW 2u    /* (3, 4: the constants, below) */
extern uint32_t rsx_compact_program(uint32_t ea, const uint8_t* src, uint32_t size);
static __thread int t_compact;                 /* 1 + what compact() gives, while the check below runs a step both ways */
static int compact(void)
{
    static int on = 15;
    PS3_KNOB(on, ps3_env_int("RSX_COMPACT_ON", 15));
    if (__builtin_expect(t_compact != 0, 0)) return t_compact - 1;
    return draw_mode() == 1 ? on : 0;
}
static uint32_t vp_keep(uint32_t ea, uint32_t size)
{
    extern uint8_t* vm_base;
    extern uint8_t g_vm_page_bitmap[65536 / 8];
    if (!size || (ea & 15u) || ea + size < ea) return 0;
    for (uint32_t pg = ea >> 16; pg <= (ea + size - 1u) >> 16; pg++)
        if (!((g_vm_page_bitmap[pg >> 3] >> (pg & 7u)) & 1u)) return 0;
    return rsx_compact_program(ea, vm_base + ea, size);
}

/* RSX_COMPACT_CHECK=1: the steps that can write our own commands run both ways, and what the renderer is told is compared:
 * our packets given back as the title's (rsx_compact_expand). 0x1714, which tells it nothing, is left out, and the vertex
 * arrays' words between two other commands are taken by register. The local store must be the same too, but for the
 * commands and the program's bytes at arg[0x20], which only the step itself reads. what: 0 the vertex program and its
 * constants, 1 the draw, 2 the fragment program, whose PUT of its patched constants is undone in between: what main
 * memory holds there after the second run must be what the first one PUT. */
extern void rsx_compact_expand(uint32_t kind, const uint8_t* p, uint32_t words, void (*f)(void*, uint32_t, uint32_t), void* u);
typedef struct { uint32_t n, m[8192], d[8192], on, v[64]; } cmd_list;
static void cmd_flush(cmd_list* l)
{
    for (uint32_t k = 0; k < 64u; k++)
        if (l->v[k] != 0xDEAD1234u && l->n < 8192u) {
            l->m[l->n] = 0x1680u + 4u * k; l->d[l->n++] = l->v[k];
        }
    for (uint32_t k = 0; k < 64u; k++) l->v[k] = 0xDEAD1234u;
    l->on = 0;
}
#line 1157
static void cmd_add(void* u, uint32_t m, uint32_t d)
{
    cmd_list* const l = u;
    if (m == 0x1714u) return;
    if (m >= 0x1680u && m < 0x1780u) { l->v[(m - 0x1680u) >> 2] = d; l->on = ~0u; return; }
    if (l->on) cmd_flush(l);
    if (l->n < 8192u) { l->m[l->n] = m; l->d[l->n++] = d; }
}
static void cmd_read(cmd_list* l, const uint8_t* ls, uint32_t c, uint32_t end)
{
    l->n = 0; l->on = ~0u; cmd_flush(l); l->n = 0;
    while (c < end) {
        const uint32_t w = be32(ls + c), n = (w & 0xFFFF0000u) == RSX_COMPACT ? w & 255u : (w >> 18) & 0x7FFu;
        c += 4u;
        if ((w & 0xFFFF0000u) == RSX_COMPACT) rsx_compact_expand((w >> 8) & 255u, ls + c, n, cmd_add, l);
        else for (uint32_t i = 0; i < n; i++) cmd_add(l, (w & 0xFFFCu) + (w >> 30 ? 0u : 4u * i), be32(ls + c + 4u * i));
        c += 4u * n;
    }
    cmd_flush(l);
}
static int compact_checking(void)
{
    static int on = 0;
    PS3_KNOB(on, ps3_env_int("RSX_COMPACT_CHECK", 0));
    return on && !t_compact;
}
static int compact_check(spu_context* ctx, uint32_t desc, uint32_t arg, int (*fn)(spu_context*, uint32_t, uint32_t), int what)
{
    static __thread uint8_t *before, *plain; static __thread cmd_list *a, *b;
    static unsigned done[3], packed[3], bad;
    if (t_undo.on || (what == 2 && !t_undo_buf && !(t_undo_buf = (uint8_t*)malloc(UNDO_BYTES)))) return fn(ctx, desc, arg);
    if (!before) { before = malloc(SPU_LS_SIZE); plain = malloc(SPU_LS_SIZE); a = malloc(sizeof *a); b = malloc(sizeof *b); }
    if (!before || !plain || !a || !b) return fn(ctx, desc, arg);
    uint8_t* const ls = ctx->ls;
    u128 regs[128];
    const uint32_t c0 = cur_of(ls, desc), buf = lq(ls, arg + 0x20u).w[0] & LSM;
    memcpy(before, ls, SPU_LS_SIZE); memcpy(regs, ctx->gpr, sizeof regs);
    t_compact = 1;
    if (what == 2) { t_undo.n = 0; t_undo.used = 0; t_undo.lost = 0; t_undo.on = 1; }
    const int r0 = fn(ctx, desc, arg);
    if (what == 2) {
        t_undo.on = 0;
        if (t_undo.lost) { static unsigned n; if (!n++) fprintf(stderr, "[compact] 2: a PUT not kept, not checked\n"); t_compact = 0; return r0; }
        undo_puts();
    }
    const uint32_t c1 = cur_of(ls, desc);
    memcpy(plain, ls, SPU_LS_SIZE);
    memcpy(ls, before, SPU_LS_SIZE); memcpy(ctx->gpr, regs, sizeof regs);
    t_compact = 1 + 15;
    const int r1 = fn(ctx, desc, arg);
    const uint32_t c2 = cur_of(ls, desc);
    t_compact = 0;
    if (!r0 || !r1) { if (r0 != r1) fprintf(stderr, "[compact] %d: one way refused (%d %d)\n", what, r0, r1); return r1; }
    cmd_read(a, plain, c0, c1); cmd_read(b, ls, c0, c2);
    uint32_t k = 0, z = 0;
    while (k < a->n && k < b->n && a->m[k] == b->m[k] && a->d[k] == b->d[k]) k++;
    const uint32_t top = c1 > c2 ? c1 : c2;
    for (uint32_t i = 0; i < SPU_LS_SIZE && !z; i += 4u) {
        if ((i >= c0 && i < top) || i == ((desc + 8u) & ~3u) || (i >= buf && i < buf + 0x2400u)) continue;
        if (memcmp(ls + i, plain + i, 4)) z = i;
    }
    for (int i = 0; what == 2 && i < t_undo.n && !z; i++)
        if (memcmp(vm_base + t_undo.ea[i], plain + buf, t_undo.size[i])) z = t_undo.ea[i];
    done[what]++; packed[what] += c2 - c0 < c1 - c0;
    if ((k != a->n || k != b->n || z) && ++bad <= 40u)
        fprintf(stderr, "[compact] %d DIFFERS: word %u of %u/%u (%04X %08X, %04X %08X), local store %05X\n", what, k, a->n, b->n,
                k < a->n ? a->m[k] : 0, k < a->n ? a->d[k] : 0, k < b->n ? b->m[k] : 0, k < b->n ? b->d[k] : 0, z);
    if ((done[what] & 0x3FFFu) == 0x800u)
        fprintf(stderr, "[compact] checked %d: %u, %u of them packed, %u differ\n", what, done[what], packed[what], bad);
    return 1;
}

#line 1117
/* ---- step 6: 0x8CB8, the vertex program and its constants ----------------------------------------------------- */
/* The program (A+1152: count of quadwords in the low half of word 0, the start in its top half, the main-memory
 * address in word 2, a tail's address in word 3 and its size at A+1168) when it differs from its shadow at B+2864:
 * two GETs (tags 0 and 1) into arg[0x20], then at the end 0x1E9C, the program in 32-word pieces at 0xB80, 0x1FF0,
 * 0x1EF8 and the tail copied as is. The 256 constants (A+1232, two halves of 2 KB) when B+64 is set: each quadword
 * compared with and copied over its shadow (B+2896), then each run of changed quadwords sent at 0x1EFC in pieces of
 * 8; the eight lanes of 32 constants take their runs in turns, lane by lane. 0x1FF8 (A+12592) between the two. */
static void vp_const_run(uint8_t* ls, uint32_t desc, uint32_t src, uint32_t idx, uint32_t n)
{
    const uint32_t words = 4u * n, chunks = words >> 5, rem = words & 31u;
    if (n > 8u && n <= 32u && (compact() & 8)) {       /* one packet of our own; up to 8, the title's is as short */
        wr_t w = wr_open(ls, desc);
        wr(&w, RSX_COMPACT | 4u << 8 | (1u + words)); wr(&w, idx);
        wr_words(&w, src, words);
        wr_close(&w);
        return;
    }
    for (uint32_t c = 0; c < chunks; c++) {
        wr_t w = wr_open(ls, desc);
        wr(&w, 0x841EFCu); wr(&w, idx);
        wr_words(&w, src, 32u);
        wr_close(&w);
        src += 128u; idx += 8u;
    }
    if (rem) {
        wr_t w = wr_open(ls, desc);
        wr(&w, ((rem + 1u) << 18) | 0x1EFCu); wr(&w, idx);
        wr_words(&w, src, rem);
        wr_close(&w);
    }
}
#line 1141
/* 32 constants at n against their shadow at s (512 bytes each, apart and whole in the local store): bit 31 - i of the
 * result for each that differs, which is then copied. The others are left alone: they hold the same bytes. */
#if defined(__aarch64__)
static inline uint32_t vp_const_lane(uint8_t* s, const uint8_t* n)
{
    uint32_t m = 0;
    for (uint32_t i = 0; i < 32u; i += 8u, s += 128, n += 128) {    /* (one test for 128 bytes: most are the same) */
        const uint32x4x4_t a = vld1q_u32_x4((const uint32_t*)(const void*)n), b = vld1q_u32_x4((const uint32_t*)(const void*)s);
        const uint32x4x4_t c = vld1q_u32_x4((const uint32_t*)(const void*)(n + 64)), d = vld1q_u32_x4((const uint32_t*)(const void*)(s + 64));
        uint32x4_t x0 = vorrq_u32(veorq_u32(a.val[0], b.val[0]), veorq_u32(a.val[1], b.val[1]));
        uint32x4_t x1 = vorrq_u32(veorq_u32(a.val[2], b.val[2]), veorq_u32(a.val[3], b.val[3]));
        uint32x4_t x2 = vorrq_u32(veorq_u32(c.val[0], d.val[0]), veorq_u32(c.val[1], d.val[1]));
        uint32x4_t x3 = vorrq_u32(veorq_u32(c.val[2], d.val[2]), veorq_u32(c.val[3], d.val[3]));
        __asm__("" : "+w"(x0), "+w"(x1), "+w"(x2), "+w"(x3));    /* (GCC would make one chain of the seven) */
        if (__builtin_expect(vmaxvq_u32(vorrq_u32(vorrq_u32(x0, x1), vorrq_u32(x2, x3))) == 0, 1)) continue;
        for (uint32_t k = 0; k < 8u; k++) {
            const uint32x4_t v = vld1q_u32((const uint32_t*)(const void*)(n + 16u * k));
            if (vmaxvq_u32(veorq_u32(v, vld1q_u32((const uint32_t*)(const void*)(s + 16u * k))))) {
                m |= 0x80000000u >> (i + k);
                vst1q_u32((uint32_t*)(void*)(s + 16u * k), v);
            }
        }
    }
    return m;
}
#endif
static int body_8cb8(spu_context* ctx, uint32_t desc, uint32_t arg)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t A = lq(ls, arg + 0x40u).w[0], B = lq(ls, arg + 0x50u).w[0], buf = lq(ls, arg + 0x20u).w[0];
    if ((A & 15u) || (B & 15u) || (buf & 15u)) return 0;
    const dq p6 = lq(ls, A + 1152u), p65 = lq(ls, A + 1168u);
    const int prog = dq_ne(lq(ls, B + 2864u), p6);
    {   /* room for the worst case: every constant changed, and the program */
        const uint32_t q = p6.w[0] & 0xFFFFu;
        uint32_t need = 4352u + 8u;
        if (prog) need += 12u + (q >> 3) * 132u + ((q & 7u) ? 4u + 16u * (q & 7u) : 0u) + 16u + ((p65.w[0] + 3u) & ~3u);
        if (!room(ls, desc, need)) return 0;
    }
    gen_stq(ls, ctx->gpr[1]._u32[0] + 0x10u, ctx->gpr[0]);   /* the link, in the caller's frame, as 0x8CC4 */
    uint32_t tail = buf, kept = 0;
    if (prog) {
        const uint32_t size = (p6.w[0] & 0xFFFFu) << 4;
        if (compact() & 1) kept = vp_keep(p6.w[2], size);
        if (!kept) dma(ctx, buf, p6.w[2], size, 0u, 0x40u);
        tail = buf + size;
        stq(ls, B + 2864u, p6);
        if (p65.w[0]) dma(ctx, tail, p6.w[3], (p65.w[0] + 15u) & ~15u, 1u, 0x40u);
    }
    if (lq(ls, B + 64u).w[0]) {
        stq(ls, B + 64u, d_splat(0));
        uint32_t m[8] = {0};
        const uint32_t nl = (A + 1232u) & LSM, sl = (B + 2896u) & LSM;
        uint32_t h0 = 0;
#if defined(__aarch64__)
        if (nl <= LSM + 1u - 4096u && sl <= LSM + 1u - 4096u && (nl >= sl + 4096u || sl >= nl + 4096u)) {
            for (uint32_t L = 0; L < 8; L++) m[L] = vp_const_lane(ls + sl + 512u * L, ls + nl + 512u * L);
            h0 = 2;
        }
#endif
        for (uint32_t h = h0; h < 2; h++)
            for (uint32_t i = 0; i < 128u; i++) {
                const uint32_t sa = B + 2896u + 0x800u * h + 16u * i, na = A + 1232u + 0x800u * h + 16u * i;
                const dq nq = lq(ls, na);
                if (dq_ne(lq(ls, sa), nq)) m[4u * h + (i >> 5)] |= 0x80000000u >> (i & 31u);
                stq(ls, sa, nq);
            }
        uint32_t pos[8] = {0};
        while (m[0] | m[1] | m[2] | m[3] | m[4] | m[5] | m[6] | m[7]) {
            uint32_t start[8], run[8];
            for (int L = 0; L < 8; L++) {
                const uint32_t c = clz32(m[L]), sh = c > 31u ? 0u : m[L] << c, r = clz32(~sh);
                start[L] = pos[L] + c; run[L] = r;
                m[L] = r > 31u ? 0u : sh << r;
                pos[L] = start[L] + r;
            }
            for (uint32_t L = 0; L < 8; L++)
                if (run[L]) {
                    const uint32_t gi = 32u * L + start[L];
                    vp_const_run(ls, desc, A + 1232u + 16u * gi, gi, run[L]);
                }
        }
    }
    {
        const uint32_t v = lq(ls, A + 12592u).w[0];
        const dq q = lq(ls, B + 2880u);
        if (q.w[0] != v || q.w[1] || q.w[2] || q.w[3]) {
            const dq nq = {{v, 0u, 0u, 0u}};
            stq(ls, B + 2880u, nq);
            emit1(ls, desc, 0x41FF8u, v);
        }
    }
    if (prog) {
        if (!kept) tag_wait(ctx, 1u);
        const dq p = lq(ls, A + 1152u);
        const uint32_t q = kept ? 0u : p.w[0] & 0xFFFFu, chunks = q >> 3, remw = (q & 7u) << 2, top = p.w[0] >> 16;
        if (kept) {
            wr_t w = wr_open(ls, desc);
            wr(&w, RSX_COMPACT | RSX_COMPACT_VP << 8 | 3u); wr(&w, kept); wr(&w, top); wr(&w, top);
            wr_close(&w);
        } else emit2(ls, desc, 0x81E9Cu, top, top);
        uint32_t src = buf;
        for (uint32_t c = 0; c < chunks; c++) {
            wr_t w = wr_open(ls, desc);
            wr(&w, 0x800B80u);
            wr_words(&w, src, 32u);
            wr_close(&w);
            src += 128u;
        }
        if (remw) {
            wr_t w = wr_open(ls, desc);
            wr(&w, (remw << 18) | 0xB80u);
            wr_words(&w, src, remw);
            wr_close(&w);
        }
        emit1(ls, desc, 0x41FF0u, p.w[1] >> 16);
        emit1(ls, desc, 0x41EF8u, ((p.w[1] >> 8) & 255u) > 32u ? 0x30FFFFu : 0x20FFFFu);
        tag_wait(ctx, 2u);
        const uint32_t n = p65.w[0], dst = cur_of(ls, desc);
        for (uint32_t i = 0; i < n; i++) ls[(dst + i) & LSM] = ls[(tail + i) & LSM];
        cur_set(ls, desc, dst + n);
    }
    return 1;
}

static int step_8cb8(spu_context* ctx)
{
    const uint32_t desc = ctx->gpr[3]._u32[0], arg = ctx->gpr[4]._u32[0];
    if (compact_checking()) return compact_check(ctx, desc, arg, body_8cb8, 0);
    return body_8cb8(ctx, desc, arg);
}

#line 1262
/* ---- the tail: 0x6180, the fragment program ---------------------------------------------------------------- */
/* The fragment program's state (A + 1184: address word, the program's patch list, its size) against its shadow at
 * B + 6992. When the program has constants to patch (P+0x10 word 2 entries, P+0x20 word 1 bytes), it is fetched
 * (GET, tag 0, into arg[0x20]), each entry whose constant (A + 5328 + 16 * index) differs from the program's copy is
 * patched in and written with methods 0x1D88-0x1D8C-0x1E9C-ish (0x6188, 0x630C, 0x6300 x2, 0xA304 x3, 0xA400 x4),
 * and the program put back (PUT, tag 2). Then 0x8E4/0x1FF4/0xB40+4k/0x1D60 when the state changed, and 0x8E4 again
 * (address | 1) when a constant was patched and the state did not change. */
/* Whether every constant of the program's copy in main memory (n of them at ea, then n times {which of A's constants, where
 * in the program}) is the one A holds already, seen there without a GET. Nine times in ten at the Palace and the Nexus
 * (2026-12-31): the step GETs them all, finds nothing to patch, and PUTs back what it got. SPU_DIRECT_XFER (live, default
 * 1). 0 when it cannot tell: the step then goes the program's way. Not in the check modes' plain runs. */
static int fpk_same(const spu_context* ctx, uint32_t A, uint32_t ea, uint32_t n, uint32_t size)
{
    static int on = -1;
    extern uint8_t g_vm_page_bitmap[65536 / 8];
    PS3_KNOB(on, ps3_env_int("SPU_DIRECT_XFER", 1));
    if (!on || draw_mode() != 1 || t_compact == 1 || g_spu_ch_diag_gen != ps3_env_gen || g_spu_ch_diag) return 0;
    if ((ea & 15u) || ea < 0x10000u || n > 1024u || n * 24u > size || ea + size < ea) return 0;
    for (uint32_t pg = ea >> 16; pg <= (ea + size - 1u) >> 16; pg++)
        if (!((g_vm_page_bitmap[pg >> 3] >> (pg & 7u)) & 1u)) return 0;
    const uint8_t *m = vm_base + ea, *e = m + 16u * n;
    for (uint32_t k = 0; k < n; k++, m += 16, e += 8) {
        uint64_t a[2], b[2];
        memcpy(a, m, 16);
        memcpy(b, ctx->ls + (((be32(e) << 4) + A + 5328u) & (LSM & ~15u)), 16);
        if ((a[0] ^ b[0]) | (a[1] ^ b[1])) return 0;
    }
    return 1;
}
static int body_6180(spu_context* ctx, uint32_t desc, uint32_t arg)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t A = lq(ls, arg + 0x40u).w[0], B = lq(ls, arg + 0x50u).w[0], S = B + 6992u, P = A + 1184u;
    if ((S & 15u) || (P & 15u)) return 0;
    const dq q8 = lq(ls, P);
    if (!q8.w[0]) {
        if (lq(ls, S).w[0]) { const dq z = {{0, 0, 0, 0}}; stq(ls, S + 0x10u, z); stq(ls, S, z); }
        return 1;
    }
    const dq q14 = lq(ls, P + 0x20u), q12 = lq(ls, arg + 0x20u), q18 = lq(ls, P + 0x10u);
    const dq s0 = lq(ls, S), s1 = lq(ls, S + 0x10u);
    int big = (int32_t)q14.w[1] > 0;
    const uint32_t n = q18.w[2];
    if (!room(ls, desc, 192u + (big ? n * 72u : 0u)) || (big && !n)) return 0;
    if (big && fpk_same(ctx, A, q18.w[3], n, q14.w[1])) big = 0;
    if (big) { tag_wait(ctx, 4u); dma(ctx, q12.w[0], q18.w[3], q14.w[1], 0u, 0x40u); }
    const dq t = lq(ls, A + 10320u + 0xA0u);
    dq r20 = q8;
    r20.w[1] = (q8.w[1] & ~0xFC0u) | ((t.w[1] << 6) & 0xFC0u);
    stq(ls, S + 0x10u, q18);
    stq(ls, S, r20);
    const int changed = dq_ne(r20, s0) || dq_ne(q18, s1);
    int again = 0;
    const int own = compact() & 4;     /* {RSX_COMPACT 3, up to 32 times (the offset, the four words)} */
    uint32_t own_at = 0, own_n = 0;
    wr_t w = wr_open(ls, desc);
    if (big) {
        tag_wait(ctx, 1u);
        uint32_t idx = q12.w[0] + n * 16u, dat = q12.w[0], k = n;
        do {
            uint8_t b[16];
            dq_bytes(lq(ls, idx), b);
            const unsigned o = idx & 15u;
            uint8_t sh[16];
            for (int j = 0; j < 16; j++) sh[j] = (o + (unsigned)j < 16u) ? b[o + (unsigned)j] : 0;
            const dq r7 = dq_from(sh);
            const dq c = lq(ls, (r7.w[0] << 4) + A + 5328u);
            if (dq_ne(lq(ls, dat), c)) {
                stq(ls, dat, c);
                const uint32_t r9 = r7.w[1] + r20.w[0];
                if (own) {
                    if (own_n == 32u) { sw(ls, own_at, RSX_COMPACT | 3u << 8 | 160u); own_n = 0; }
                    if (!own_n++) { own_at = w.c; w.c += 4u; }
                    wr(&w, r9);
                } else {
                wr(&w, 0x46188u); wr(&w, 0xFEED0000u);
                wr(&w, 0x4630Cu); wr(&w, r9 & ~63u);
                wr(&w, 0x86300u); wr(&w, 11u); wr(&w, 0x10001000u);
                wr(&w, 0xCA304u); wr(&w, (r9 & 63u) >> 2); wr(&w, 0x10004u); wr(&w, 0x10004u);
                wr(&w, 0x10A400u);
                }
                for (int i = 0; i < 4; i++) wr(&w, (c.w[i] << 16) | (c.w[i] >> 16));
                again = !changed;
            }
            idx += 8u; dat += 16u;
        } while (--k != 0);
        if (own_n) sw(ls, own_at, RSX_COMPACT | 3u << 8 | 5u * own_n);
        wr_close(&w);
        dma(ctx, q12.w[0], q18.w[3], q18.w[2] << 4, 2u, 0x20u);
        w = wr_open(ls, desc);
    }
    if (changed) {
        wr(&w, 0x408E4u); wr(&w, (r20.w[0] & 0x3FFFFFFFu) | 1u);
        wr(&w, 0x41FF4u); wr(&w, r20.w[1]);
        uint32_t h8 = r20.w[2] >> 16, h10 = r20.w[2] & 0xFFFFu, h12 = r20.w[3] >> 16, m = 2880u;
        if (h8) do {
            if (h8 & 1u) { wr(&w, 0x40000u | m); wr(&w, (h10 & 1u) | ((h12 & 1u) << 4)); }
            h8 >>= 1; h10 >>= 1; h12 >>= 1; m += 4u;
        } while (h8);
        const uint32_t b20 = q18.w[1] >> 24;
        wr(&w, 0x41D60u); wr(&w, (b20 > 1u ? b20 << 24 : 0x02000000u) | q18.w[0]);
    }
    if (again) { wr(&w, 0x408E4u); wr(&w, r20.w[0] | 1u); }
    wr_close(&w);
    return 1;
}

static int step_6180(spu_context* ctx)
{
    const uint32_t desc = ctx->gpr[3]._u32[0], arg = ctx->gpr[4]._u32[0];
    if (compact_checking()) return compact_check(ctx, desc, arg, body_6180, 2);
    return body_6180(ctx, desc, arg);
}

#line 1338
/* A step called from a generated caller (0x5400, 0xCA40): its native, or when it may not run (off, its precondition
 * not met) the lifted step, nested as a brsl would run it. */
static int draw_sub(spu_context* ctx, int k, draw_step_fn fn, uint32_t entry)
{
    if (!s_bad[k] && (draw_mask() & (1 << k)) && draw_pre(ctx->ls, ctx->gpr[3]._u32[0]) && fn(ctx)) return 1;
    const draw_lifted_fn lifted = spu_lookup(entry, (int)ctx->image_id);
    if (!lifted) { fprintf(stderr, "[spu-draw] no lifted 0x%X\n", entry); abort(); }
    const uint32_t ret = ctx->gpr[0]._u32[0];
    const int32_t si = (int32_t)ctx->image_id;
    const int was = t_inside;
    t_inside = 1;
    ctx->host_depth++;
    lifted(ctx);
    spu_call_done(ctx, ret, si);
    t_inside = was;
    return 1;
}
static int sub_54b8(spu_context* ctx) { return draw_sub(ctx, 0, step_54b8, 0x54B8u); }
static int sub_59c0(spu_context* ctx) { return draw_sub(ctx, 1, step_59c0, 0x59C0u); }
static int sub_6b30(spu_context* ctx) { return draw_sub(ctx, 2, step_6b30, 0x6B30u); }
static int sub_6840(spu_context* ctx) { return draw_sub(ctx, 3, step_6840, 0x6840u); }
static int sub_7140(spu_context* ctx) { return draw_sub(ctx, 4, step_7140, 0x7140u); }
static int sub_7d70(spu_context* ctx) { return draw_sub(ctx, 5, step_7d70, 0x7D70u); }
static int sub_8cb8(spu_context* ctx) { return draw_sub(ctx, 6, step_8cb8, 0x8CB8u); }
static int sub_6180(spu_context* ctx) { return draw_sub(ctx, 9, step_6180, 0x6180u); }
/* ---- 0x5400: the seven steps one after the other (r3/r4 kept in r80/r81 across them), then the tail 0x6180 ---- */
static int step_5400(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls;
    const u128 g0 = ctx->gpr[0], g1 = ctx->gpr[1], g80 = ctx->gpr[80], g81 = ctx->gpr[81], q3 = ctx->gpr[3], q4 = ctx->gpr[4];
    const uint32_t sp = g1._u32[0];
    static int (*const steps[7])(spu_context*) = {sub_54b8, sub_59c0, sub_6b30, sub_6840, sub_7140, sub_7d70, sub_8cb8};
    static const uint32_t links[7] = {0x5430u, 0x5440u, 0x5450u, 0x5460u, 0x5470u, 0x5480u, 0x548Cu};
    gen_stq(ls, sp - 0x10u, g80);
    gen_stq(ls, sp - 0x20u, g81);
    gen_stq(ls, sp + 0x10u, g0);
    gen_stq(ls, sp - 0x40u, g1);
    ctx->gpr[80] = q3; ctx->gpr[81] = q4; ctx->gpr[1] = spu_ai(g1, -64);
    for (int i = 0; i < 7; i++) {
        ctx->gpr[3] = q3; ctx->gpr[4] = q4; ctx->gpr[0] = spu_link(links[i]);
        steps[i](ctx);
    }
    ctx->gpr[1] = g1; ctx->gpr[3] = q3; ctx->gpr[4] = q4; ctx->gpr[0] = g0; ctx->gpr[80] = g80; ctx->gpr[81] = g81;
    return sub_6180(ctx);
}
static int sub_5400(spu_context* ctx) { return draw_sub(ctx, 7, step_5400, 0x5400u); }
/* ---- the command: 0xCA40 ------------------------------------------------------------------------------------- */
/* 0x5400 (the state steps), then the 16 vertex attributes two by two (state A + 10192, 16 bytes a pair; shadows
 * B + 7024, 16 bytes each): an attribute on (a bit of A+0x480's shuffled word, a format byte) has its offset and
 * format against the shadow and writes 0x1740 + 4i (format) and 0x1680 + 4i (offset); one off whose shadow is set
 * writes both off. Then the index array (0x1714, 0x181C), the draw split in ranges (0x1824: 256 at most each, in
 * methods of 2047 words; 0x7FF00 a method) and the end (0x1808). Each word is written at cur as the lifted code
 * reads it at that point, so it is the same whatever the buffer overlaps. */
static int body_ca40(spu_context* ctx, uint32_t desc, uint32_t arg)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t A = lq(ls, arg + 0x40u).w[0], B = lq(ls, arg + 0x50u).w[0];
    const dq K8 = lq(ls, 0x12FD0u), K34 = lq(ls, 0x12EE0u), K27 = lq(ls, 0x12FE0u), K28 = lq(ls, 0x12EA0u);
    const dq r7 = lq(ls, A + 0x480u), r4 = lq(ls, lq(ls, arg).w[0]), r35 = lq(ls, A + 0x470u);
    const uint32_t on = shufb(r7, r7, K8).w[0];
    const int own = (compact() & 2) != 0 && r4.w[3] && r4.w[3] <= 0x7FF00u;
    uint32_t fmt[16], off[16], mf = 0, mo = 0;     /* `own`: the attributes' words, for the one packet */
#define FMT(n, v) do { if (own) { fmt[n] = (v); mf |= 1u << (n); } else emit1(ls, desc, 0x41740u + 4u * (n), (v)); } while (0)
#define OFF(n, v) do { if (own) { off[n] = (v); mo |= 1u << (n); } else emit1(ls, desc, 0x41680u + 4u * (n), (v)); } while (0)
    uint32_t st = A + 10192u, sh = B + 7024u;
    for (uint32_t i = 0; i < 16; i += 2, st += 16u, sh += 32u) {
        const dq r6 = lq(ls, st), s0 = lq(ls, sh), s1 = lq(ls, sh + 0x10u);
        const dq r16 = {{r6.w[2], r6.w[3], 0, 0}};
        const dq t0 = lq(ls, A + (r6.w[0] & K34.w[0]) + 0x370u), t1 = lq(ls, A + (r6.w[2] & K34.w[0]) + 0x370u);
        dq n0, n1;
        /* attribute i */
        if ((on & (1u << i)) && (r6.w[0] >> 24)) {
            const dq x = shufb(t0, r6, K27);
            for (int k = 0; k < 4; k++) n0.w[k] = x.w[k] + (t0.w[k] & K28.w[k]) + (r6.w[k] & K28.w[k]);
            if (s0.w[0] != n0.w[0])
                FMT(i, ((n0.w[0] & 255u) << 8) | (((n0.w[0] >> 8) & 255u) << 4) | (r6.w[0] >> 24));
            if (s0.w[1] != n0.w[1]) OFF(i, n0.w[1] | (t0.w[2] << 31));
        } else {
            if (s0.w[0]) { FMT(i, 2u); OFF(i, 0u); }
            n0 = (dq){{0, 0, 0, 0}};
        }
        /* attribute i + 1 */
        if ((on & (2u << i)) && (r16.w[0] >> 24)) {
            const dq x = shufb(t1, r16, K27);
            for (int k = 0; k < 4; k++) n1.w[k] = x.w[k] + (t1.w[k] & K28.w[k]) + (r16.w[k] & K28.w[k]);
            if (s1.w[0] != n1.w[0])
                FMT(i + 1u, ((n1.w[0] & 255u) << 8) | (((n1.w[0] >> 8) & 255u) << 4) | (r16.w[0] >> 24));
            if (s1.w[1] != n1.w[1]) OFF(i + 1u, n1.w[1] | (t1.w[2] << 31));
        } else {
            if (s1.w[0]) { FMT(i + 1u, 2u); OFF(i + 1u, 0u); }
            n1 = (dq){{0, 0, 0, 0}};
        }
        stq(ls, sh, n0);
        stq(ls, sh + 0x10u, n1);
    }
    /* the index array and the draw */
    const dq K40 = lq(ls, 0x12E50u);
    const uint32_t b = r35.w[1] & 255u;
    const dq x41 = {{r35.w[1], r35.w[2], r35.w[3], 0}};
    const uint32_t s = shufb(K40, K40, x41).w[0] & 15u;
    const uint32_t r55 = ((r4.w[2] << s) + r35.w[0]) & 0x3FFFFFFFu;
    const uint32_t r49 = (r35.w[2] & 255u) | (b << 4), r36 = r4.w[1] & 255u;
#undef FMT
#undef OFF
    if (own) {
        const uint32_t to = ((r55 + 127u) & ~127u) - r55, all = r4.w[3];
        const uint32_t half = b ? to >> 1 : to >> 2, head = half && all > half ? half : 0u;
        wr_t w = wr_open(ls, desc);
        wr(&w, RSX_COMPACT | RSX_COMPACT_DRAW << 8 | (6u + (uint32_t)__builtin_popcount(mf) + (uint32_t)__builtin_popcount(mo)));
        wr(&w, mf << 16 | mo);
        for (uint32_t m = mf; m; m &= m - 1u) wr(&w, fmt[__builtin_ctz(m)]);
        for (uint32_t m = mo; m; m &= m - 1u) wr(&w, off[__builtin_ctz(m)]);
        wr(&w, r55); wr(&w, r49); wr(&w, r36); wr(&w, head); wr(&w, all);
        wr_close(&w);
        return 1;
    }
    uint32_t c = cur_of(ls, desc);
    sw(ls, c, 0x41714u);
    sw(ls, cur_of(ls, desc) + 4u, 0u);
    c = cur_of(ls, desc); cur_set(ls, desc, c + 8u);
    sw(ls, c + 8u, 0x8181Cu);
    sw(ls, cur_of(ls, desc) + 4u, r55);
    sw(ls, cur_of(ls, desc) + 8u, r49);
    c = cur_of(ls, desc); cur_set(ls, desc, c + 12u);
    sw(ls, c + 12u, 0x41808u);
    sw(ls, cur_of(ls, desc) + 4u, r36);
    c = cur_of(ls, desc); cur_set(ls, desc, c + 8u);
    uint32_t p = c + 8u;   /* r15 */
    const uint32_t r77 = ((r55 + 127u) & ~127u) - r55;
    uint32_t n16 = b ? r77 >> 1 : r77 >> 2, n17 = r4.w[3];
    if (n16 && n17 > n16) {
        sw(ls, c + 8u, 0x41824u);
        sw(ls, cur_of(ls, desc) + 4u, (n16 - 1u) << 24);
        c = cur_of(ls, desc); p = c + 8u; cur_set(ls, desc, p);
        n17 -= n16;
    } else n16 = 0;
#define PUT(v) do { sw(ls, p, (v)); p = cur_of(ls, desc) + 4u; cur_set(ls, desc, p); } while (0)
    while (n17 > 0x7FF00u) {
        PUT(0x5FFC1824u);
        n17 -= 0x7FF00u;
        uint32_t v = n16;
        for (int k = 0; k < 2047; k++, v += 256u) PUT(v | 0xFF000000u);
        n16 += 0x7FF00u;
    }
    PUT((((n17 + 255u) >> 8) << 18) | 0x40001824u);
    while (n17 > 256u) { PUT(n16 | 0xFF000000u); n17 -= 256u; n16 += 256u; }
    if (n17) PUT(n16 | ((n17 - 1u) << 24));
#undef PUT
    sw(ls, p, 0x41808u);
    sw(ls, cur_of(ls, desc) + 4u, 0u);
    c = cur_of(ls, desc); cur_set(ls, desc, c + 8u);
    return 1;
}
static int step_ca40(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls;
    const u128 g0 = ctx->gpr[0], g1 = ctx->gpr[1], g80 = ctx->gpr[80], g81 = ctx->gpr[81], q3 = ctx->gpr[3], q4 = ctx->gpr[4];
    const uint32_t desc = q3._u32[0], arg = q4._u32[0], sp = g1._u32[0];
    gen_stq(ls, sp - 0x10u, g80);
    gen_stq(ls, sp - 0x20u, g81);
    gen_stq(ls, sp + 0x10u, g0);
    gen_stq(ls, sp - 0x40u, g1);
    ctx->gpr[80] = q4; ctx->gpr[81] = q3; ctx->gpr[0] = spu_link(0xCA70u); ctx->gpr[1] = spu_ai(g1, -64);
    sub_5400(ctx);
    if (compact_checking()) compact_check(ctx, desc, arg, body_ca40, 1);
    else body_ca40(ctx, desc, arg);
    ctx->gpr[0] = g0; ctx->gpr[1] = g1; ctx->gpr[80] = g80; ctx->gpr[81] = g81;
    return 1;
}

#line 1483
int spu_hook_draw_7d70(spu_context* ctx) { return draw_hook(ctx, 5, step_7d70, 0x7D70u); }
int spu_hook_draw_8cb8(spu_context* ctx) { return draw_hook(ctx, 6, step_8cb8, 0x8CB8u); }
int spu_hook_draw_5400(spu_context* ctx) { return draw_hook(ctx, 7, step_5400, 0x5400u); }
int spu_hook_draw_ca40(spu_context* ctx) { return draw_hook(ctx, 8, step_ca40, 0xCA40u); }
int spu_hook_draw_6180(spu_context* ctx) { return draw_hook(ctx, 9, step_6180, 0x6180u); }

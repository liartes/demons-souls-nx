/*
 * ps3recomp - SPU instruction semantics helpers
 *
 * Pure-C, header-only implementation of the per-instruction semantics used
 * by lifter-generated code. Extracted from spu_lifter.py so the helpers
 * have one source of truth and can be unit-tested directly (see
 * runtime/spu/tests/test_spu_helpers.c).
 *
 * Each helper is `static inline u128 spu_<mnemonic>(...)`. Naming, lane
 * widths and big-endian conventions match runtime/spu/spu_context.h.
 */

#ifndef SPU_HELPERS_H
#define SPU_HELPERS_H

#include "spu_context.h"
#include "ps3emu/ps3_sse.h"   /* PS3_SSE2NEON: the SSE4.1 paths below on arm64 */
#include <string.h>
#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The helpers the lift calls most (shufb, the c?d controls, the quadword
 * rotates). In a lifted region of thousands of statements GCC stops inlining
 * "static inline" ones: image 2's code called spu_shufb out of line 400 times,
 * spu_cwd_pos 234 and spu_qb_jx3, a constant, 83. SPU_HELPERS_FORCE makes them
 * always inline; on the Lite that was no less work (image 2: 1.47 % of a core
 * per frame against 1.44, the code larger by as much as the calls it saved),
 * so it is off. */
#if (defined(__GNUC__) || defined(__clang__)) && defined(SPU_HELPERS_FORCE)
#define SPU_HOT static inline __attribute__((always_inline))
#else
#define SPU_HOT static inline
#endif

#ifdef _MSC_VER
#include <intrin.h>
static inline int spu_clz32(uint32_t x) {
    unsigned long idx;
    if (!x) return 32;
    _BitScanReverse(&idx, x);
    return 31 - (int)idx;
}
#else
static inline int spu_clz32(uint32_t x) { return x ? __builtin_clz(x) : 32; }
#endif

/* Architectural SPU barrier -- the lifted `sync`/`dsync`/`syncc` emission.
 * SPU ISA v1.2 §13 (+ the per-instruction pages): order all earlier LS and
 * channel accesses before later ones; LS must be consistent "if it were\n * observed by another entity" (Table 13-6 is exactly this runtime's
 * host-thread producer -> SPU consumer handoff). A no-op is neither a
 * compiler nor a CPU barrier -- MSVC at /O2 may reorder plain LS accesses
 * across an empty statement (the PPU twin of this bug is LESSONS #11d). A
 * full fence: the locked exchange forces total order and is opaque to the
 * optimizer. */
#ifdef _MSC_VER
static inline void spu_arch_fence(void) { long spu_fence_tmp = 0; _InterlockedExchange(&spu_fence_tmp, 1); }
#else
static inline void spu_arch_fence(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
#endif

/* SPU byte position -> our _u8 index.
 * Our u128 is HOST-NATIVE little-endian (_u32[i]=SPU word i as a value via
 * spu_ls_read128's big-endian load), so within each 4-byte word the _u8[]
 * bytes are reversed vs SPU big-endian byte order. Any op defined in terms of
 * SPU *byte positions* (quadword byte rotates/shifts, gen-controls, shuffle
 * insertion) must map SPU byte P to our index W(P). Word-aligned operations
 * are unaffected (W is identity modulo the within-word reversal). */
#define SPU_W(P) (((P) & ~3) | (3 - ((P) & 3)))

/* ---- constructors ---- */
static inline u128 spu_splat_u32(uint32_t v) {
    u128 r; r._u32[0]=v; r._u32[1]=v; r._u32[2]=v; r._u32[3]=v; return r;
}
/* Link register value for brsl/bisl/bisled: the SPU writes the return address
 * into the PREFERRED word (word 0) and ZEROS the other three slots (matches
 * RPCS3 v128::from32r, SPUInterpreter.cpp BRSL). Splatting it (the old bug)
 * corrupts any code that saves/reloads/operates on the full 128-bit link. */
/* An SPU instruction the lifter could not translate. It emits a bare comment,
 * so an unsupported opcode on a live path silently does NOTHING and the guest
 * computes garbage from there on -- which surfaces much later as a wild DMA or
 * atomic address with no hint of where it came from. Most of these are data
 * embedded in .text that never executes; this fires only if one actually runs.
 * One line per site. */
static inline void spu_unsupported(uint32_t pc, const char* mnemonic)
{
    static int warned;
    if (warned < 64) {
        warned++;
        fprintf(stderr, "[spu] UNSUPPORTED %s at LS 0x%05X -- executed, "
                        "result is wrong from here\n", mnemonic, pc);
        fflush(stderr);
    }
}

static inline u128 spu_link(uint32_t addr) {
    u128 r; r._u32[0]=addr; r._u32[1]=0; r._u32[2]=0; r._u32[3]=0; return r;
}
/* Preferred-slot scalar: value in word 0, remaining slots ZERO. CBEA's scalar
 * channel convention -- rchcnt returns the count this way (RPCS3 measured
 * {1,0,0,0} where the old splat gave {1,1,1,1}). Same bug class as spu_link. */
static inline u128 spu_pref_u32(uint32_t v) {
    u128 r; r._u32[0]=v; r._u32[1]=0; r._u32[2]=0; r._u32[3]=0; return r;
}
static inline u128 spu_splat_u16(uint16_t v) {
    u128 r; for (int i=0;i<8;i++) r._u16[i]=v; return r;
}
static inline u128 spu_splat_u8(uint8_t v) {
    u128 r; for (int i=0;i<16;i++) r._u8[i]=v; return r;
}
static inline u128 spu_zero(void) { u128 r; memset(&r,0,sizeof r); return r; }

/* ---- integer arithmetic (SIMD) ---- */
static inline u128 spu_a_ref(u128 a, u128 b)  { u128 r; for(int i=0;i<4;i++) r._u32[i]=a._u32[i]+b._u32[i]; return r; }
static inline u128 spu_sf_ref(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._u32[i]=b._u32[i]-a._u32[i]; return r; }
static inline u128 spu_ah(u128 a, u128 b) { u128 r; for(int i=0;i<8;i++) r._u16[i]=a._u16[i]+b._u16[i]; return r; }
static inline u128 spu_sfh(u128 a, u128 b){ u128 r; for(int i=0;i<8;i++) r._u16[i]=b._u16[i]-a._u16[i]; return r; }
static inline u128 spu_ai_ref(u128 a, int32_t imm) { u128 r; for(int i=0;i<4;i++) r._u32[i]=a._u32[i]+(uint32_t)imm; return r; }
static inline u128 spu_ahi(u128 a, int32_t imm){ u128 r; for(int i=0;i<8;i++) r._u16[i]=a._u16[i]+(uint16_t)imm; return r; }
static inline u128 spu_sfi_ref(u128 a, int32_t imm) { u128 r; for(int i=0;i<4;i++) r._u32[i]=(uint32_t)imm-a._u32[i]; return r; }
static inline u128 spu_sfhi(u128 a, int32_t imm){ u128 r; for(int i=0;i<8;i++) r._u16[i]=(uint16_t)imm-a._u16[i]; return r; }

/* ---- multiply (low halfword of each word × ... -> 32-bit, per SPU mpy) ----
 * Sub-lane indexing assumes a little-endian host (matches the recompiler's
 * target). The "low halfword of word i" in SPU BE semantics is _s16[2i] on
 * an LE host (NOT _s16[2i+1], which would be correct on a BE host). */
static inline u128 spu_mpy(u128 a, u128 b)  { u128 r; for(int i=0;i<4;i++) r._s32[i]=(int32_t)a._s16[i*2]*(int32_t)b._s16[i*2]; return r; }
/* mpya: 16x16 signed multiply of low halves + add rc (per word, RRR form). */
static inline u128 spu_mpya(u128 a, u128 b, u128 c) { u128 r; for(int i=0;i<4;i++) r._s32[i]=(int32_t)a._s16[i*2]*(int32_t)b._s16[i*2]+c._s32[i]; return r; }
/* sfx: extended subtract rb-ra-1+carry; carry-in = low bit of old rt (RT is 3rd src). */
static inline u128 spu_sfx(u128 a, u128 b, u128 t) { u128 r; for(int i=0;i<4;i++) r._u32[i]=b._u32[i]+~a._u32[i]+(t._u32[i]&1u); return r; }
/* FI refines a frest/frsqest estimate in b with the fraction bits of a. It
 * works on the bit fields as the hardware does (RPCS3's approximate mode, the
 * one it runs Demon's Souls with): base fraction minus step times y, one
 * exponent down if that goes negative. An estimate of 1/0 or 1/sqrt(0) has
 * the all-ones exponent; the result is then the largest finite float, as the
 * SPU's 1/0 is, instead of the Inf/NaN a float decode of those bits gives on
 * x86, so a later multiply by zero still gives zero. */
static inline u128 spu_fi_ref(u128 a, u128 b) {
    u128 r;
    for (int i = 0; i < 4; i++) {
        const uint32_t rb = b._u32[i], ra = a._u32[i];
        const uint32_t base = (rb & 0x007FFC00u) << 9;
        const uint32_t ymul = (rb & 0x3FFu) * (ra & 0x7FFFFu);
        const uint32_t adj = ymul > base ? 1u : 0u;
        const uint32_t bnew = (base - ymul) >> (9u - adj);
        uint32_t expo = (rb & 0xFF800000u) - (adj << 23);
        if ((expo & 0x7F800000u) == 0x7F800000u) expo = (expo & 0x80000000u) | 0x7F7FFFFFu;
        r._u32[i] = expo | (bnew & 0x007FFFFFu);
    }
    return r;
}
#if defined(__aarch64__)
/* The same on the four lanes at once. The shift by 9 - adj is one of two. */
static inline u128 spu_fi(u128 a, u128 b)
{
    uint32x4_t ra, rb;
    memcpy(&ra, &a, 16); memcpy(&rb, &b, 16);
    const uint32x4_t base = vshlq_n_u32(vandq_u32(rb, vdupq_n_u32(0x007FFC00u)), 9);
    const uint32x4_t ymul = vmulq_u32(vandq_u32(rb, vdupq_n_u32(0x3FFu)), vandq_u32(ra, vdupq_n_u32(0x7FFFFu)));
    const uint32x4_t adj = vcgtq_u32(ymul, base), d = vsubq_u32(base, ymul);
    const uint32x4_t bnew = vbslq_u32(adj, vshrq_n_u32(d, 8), vshrq_n_u32(d, 9));
    uint32x4_t expo = vaddq_u32(vandq_u32(rb, vdupq_n_u32(0xFF800000u)), vshlq_n_u32(adj, 23));   /* (adj is -1) */
    const uint32x4_t top = vdupq_n_u32(0x7F800000u);
    const uint32x4_t over = vceqq_u32(vandq_u32(expo, top), top);
    /* 0x7F8 to 0x7F7FFFFF, the sign kept: one less */
    expo = vaddq_u32(expo, over);
    const uint32x4_t out = vorrq_u32(expo, vandq_u32(bnew, vdupq_n_u32(0x007FFFFFu)));
    u128 r; memcpy(&r, &out, 16); return r;
}
#else
static inline u128 spu_fi(u128 a, u128 b) { return spu_fi_ref(a, b); }
#endif
static inline u128 spu_mpyu(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._u32[i]=(uint32_t)a._u16[i*2]*(uint32_t)b._u16[i*2]; return r; }
static inline u128 spu_mpyi(u128 a, int32_t imm) { u128 r; for(int i=0;i<4;i++) r._s32[i]=(int32_t)a._s16[i*2]*(int16_t)imm; return r; }

/* ---- bitwise logic (whole 128 bits) ---- */
static inline u128 spu_and(u128 a, u128 b) { u128 r; r._u64[0]=a._u64[0]&b._u64[0]; r._u64[1]=a._u64[1]&b._u64[1]; return r; }
static inline u128 spu_or(u128 a, u128 b)  { u128 r; r._u64[0]=a._u64[0]|b._u64[0]; r._u64[1]=a._u64[1]|b._u64[1]; return r; }
static inline u128 spu_xor(u128 a, u128 b) { u128 r; r._u64[0]=a._u64[0]^b._u64[0]; r._u64[1]=a._u64[1]^b._u64[1]; return r; }
static inline u128 spu_nand(u128 a, u128 b){ u128 r; r._u64[0]=~(a._u64[0]&b._u64[0]); r._u64[1]=~(a._u64[1]&b._u64[1]); return r; }
static inline u128 spu_nor(u128 a, u128 b) { u128 r; r._u64[0]=~(a._u64[0]|b._u64[0]); r._u64[1]=~(a._u64[1]|b._u64[1]); return r; }
static inline u128 spu_andc(u128 a, u128 b){ u128 r; r._u64[0]=a._u64[0]&~b._u64[0]; r._u64[1]=a._u64[1]&~b._u64[1]; return r; }
static inline u128 spu_orc(u128 a, u128 b) { u128 r; r._u64[0]=a._u64[0]|~b._u64[0]; r._u64[1]=a._u64[1]|~b._u64[1]; return r; }
static inline u128 spu_andi_ref(u128 a, int32_t imm){ u128 r; for(int i=0;i<4;i++) r._u32[i]=a._u32[i]&(uint32_t)imm; return r; }
static inline u128 spu_ori_ref(u128 a, int32_t imm) { u128 r; for(int i=0;i<4;i++) r._u32[i]=a._u32[i]|(uint32_t)imm; return r; }
static inline u128 spu_xori_ref(u128 a, int32_t imm){ u128 r; for(int i=0;i<4;i++) r._u32[i]=a._u32[i]^(uint32_t)imm; return r; }

/* ---- count leading zeros / population count per byte ---- */
static inline u128 spu_clz(u128 a)  { u128 r; for(int i=0;i<4;i++) r._u32[i]=(uint32_t)spu_clz32(a._u32[i]); return r; }
static inline u128 spu_cntb_ref(u128 a) { u128 r; for(int i=0;i<16;i++){ uint8_t v=a._u8[i],c=0; while(v){c+=v&1;v>>=1;} r._u8[i]=c; } return r; }

/* ---- compares: all-ones / all-zeros per lane ---- */
static inline u128 spu_ceq_ref(u128 a, u128 b)  { u128 r; for(int i=0;i<4;i++) r._u32[i]=(a._u32[i]==b._u32[i])?0xFFFFFFFFu:0; return r; }
static inline u128 spu_ceqh(u128 a, u128 b) { u128 r; for(int i=0;i<8;i++) r._u16[i]=(a._u16[i]==b._u16[i])?0xFFFFu:0; return r; }
static inline u128 spu_ceqb(u128 a, u128 b) { u128 r; for(int i=0;i<16;i++) r._u8[i]=(a._u8[i]==b._u8[i])?0xFFu:0; return r; }
static inline u128 spu_cgt_ref(u128 a, u128 b)  { u128 r; for(int i=0;i<4;i++) r._u32[i]=(a._s32[i]>b._s32[i])?0xFFFFFFFFu:0; return r; }
static inline u128 spu_cgth(u128 a, u128 b) { u128 r; for(int i=0;i<8;i++) r._u16[i]=(a._s16[i]>b._s16[i])?0xFFFFu:0; return r; }
static inline u128 spu_cgtb(u128 a, u128 b) { u128 r; for(int i=0;i<16;i++) r._u8[i]=(a._s8[i]>b._s8[i])?0xFFu:0; return r; }
static inline u128 spu_clgt_ref(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._u32[i]=(a._u32[i]>b._u32[i])?0xFFFFFFFFu:0; return r; }
static inline u128 spu_clgth(u128 a, u128 b){ u128 r; for(int i=0;i<8;i++) r._u16[i]=(a._u16[i]>b._u16[i])?0xFFFFu:0; return r; }
static inline u128 spu_clgtb(u128 a, u128 b){ u128 r; for(int i=0;i<16;i++) r._u8[i]=(a._u8[i]>b._u8[i])?0xFFu:0; return r; }
static inline u128 spu_ceqi_ref(u128 a, int32_t imm) { u128 r; for(int i=0;i<4;i++) r._u32[i]=(a._s32[i]==imm)?0xFFFFFFFFu:0; return r; }
static inline u128 spu_cgti_ref(u128 a, int32_t imm) { u128 r; for(int i=0;i<4;i++) r._u32[i]=(a._s32[i]>imm)?0xFFFFFFFFu:0; return r; }
static inline u128 spu_clgti_ref(u128 a, int32_t imm){ u128 r; for(int i=0;i<4;i++) r._u32[i]=(a._u32[i]>(uint32_t)imm)?0xFFFFFFFFu:0; return r; }

/* ---- select / shuffle ---- */
static inline u128 spu_selb(u128 a, u128 b, u128 c) {
    u128 r;
    r._u64[0]=(a._u64[0]&~c._u64[0])|(b._u64[0]&c._u64[0]);
    r._u64[1]=(a._u64[1]&~c._u64[1])|(b._u64[1]&c._u64[1]);
    return r;
}
/* shufb special selectors per Cell BE ISA:
 *   sel & 0xE0 == 0xE0 -> 0x80
 *   sel & 0xC0 == 0xC0 -> 0xFF
 *   sel & 0xC0 == 0x80 -> 0x00
 *   otherwise           -> concat{a,b}[sel & 0x1F] */
#if defined(__SSE4_1__) || defined(PS3_SSE2NEON)
#if defined(__SSE4_1__)
#include <smmintrin.h>
#endif
/* pshufb version: one of the hottest SPU ops (~11% of GH3's FMOD mixer task
 * as the byte loop). It works in the host layout, where SPU byte P is host
 * byte P^3 (SPU_W). Result host byte j is SPU byte j^3, whose control is host
 * byte j of c, and the SPU source byte s it names is host byte (s&15)^3 of a
 * or b. So no operand needs swapping into SPU order: the selector's low four
 * bits xor 3 index both sources, bit 4 (moved to bit 7) picks between them,
 * and the top three bits pick the special values from a table. 10 ops; the
 * version that swapped a, b, c and the result took 20. */
#if defined(__aarch64__) && !defined(SPU_SHUFB_SSE)
/* arm64: the same, in NEON directly (the SSE version through sse2neon is
 * twice as many instructions). Result host byte j: control host byte j;
 * (c & 0x1F) ^ 3 indexes a:b as one 32-byte table (^3 stays inside each
 * half), and a control with its top bit set takes the special value of
 * c >> 5 (4, 5: 0x00; 6: 0xFF; 7: 0x80). spu_shufb_selftest checks it
 * against spu_shufb_ref. SPU_SHUFB_SSE: the SSE version. */
SPU_HOT u128 spu_shufb(u128 a, u128 b, u128 c) {
    uint8x16x2_t t;
    t.val[0] = vld1q_u8(a._u8);
    t.val[1] = vld1q_u8(b._u8);
    const uint8x16_t C = vld1q_u8(c._u8);
    uint8x16_t r = vqtbl2q_u8(t, veorq_u8(vandq_u8(C, vdupq_n_u8(0x1F)), vdupq_n_u8(3)));
    const uint8x16_t lut = vcombine_u8(vcreate_u8(0x80FF000000000000ull), vcreate_u8(0));
    const uint8x16_t sp = vqtbl1q_u8(lut, vshrq_n_u8(C, 5));
    r = vbslq_u8(vcltzq_s8(vreinterpretq_s8_u8(C)), sp, r);
    u128 out; vst1q_u8(out._u8, r); return out;
}
#else
SPU_HOT u128 spu_shufb(u128 a, u128 b, u128 c) {
    __m128i A, B, C; memcpy(&A, &a, 16); memcpy(&B, &b, 16); memcpy(&C, &c, 16);
    const __m128i idx = _mm_xor_si128(_mm_and_si128(C, _mm_set1_epi8(0x0F)), _mm_set1_epi8(0x03));
    __m128i r = _mm_blendv_epi8(_mm_shuffle_epi8(A, idx), _mm_shuffle_epi8(B, idx), _mm_slli_epi16(C, 3));
    /* Special selectors by the top nibble: 10x -> 0x00, 110 -> 0xFF, 111 -> 0x80. */
    const __m128i lut = _mm_setr_epi8(0,0,0,0, 0,0,0,0, 0,0,0,0, (char)0xFF,(char)0xFF,(char)0x80,(char)0x80);
    const __m128i special = _mm_shuffle_epi8(lut, _mm_and_si128(_mm_srli_epi16(C, 4), _mm_set1_epi8(0x0F)));
    r = _mm_blendv_epi8(r, special, C);
    u128 out; memcpy(&out, &r, 16); return out;
}
#endif
/* The byte loop stays as the reference (tests/test_spu_shufb.c checks both). */
static inline u128 spu_shufb_ref(u128 a, u128 b, u128 c) {
    /* shufb is defined on SPU byte positions. Our u128 is host-native LE, so SPU
     * byte P lives at _u8[SPU_W(P)]; map every access (the concat source, the
     * control, and the result) through SPU_W so a control supplied as an immediate
     * (ila/il) or an LS-loaded constant -- already in true SPU byte order -- is
     * interpreted correctly. The cbd/chd/cwd/cdd generators below produce true
     * SPU-byte-order selectors to match. */
    uint8_t cat[32];
    for (int j=0;j<16;j++) cat[j]    = a._u8[SPU_W(j)];   /* concat SPU byte j  = a SPU byte j */
    for (int j=0;j<16;j++) cat[16+j] = b._u8[SPU_W(j)];   /* concat SPU byte 16+j = b SPU byte j */
    u128 r;
    for (int t=0;t<16;t++) {                              /* result SPU byte t */
        uint8_t s = c._u8[SPU_W(t)];                      /* control SPU byte t */
        uint8_t v;
        if      ((s & 0xE0)==0xE0) v=0x80;
        else if ((s & 0xC0)==0xC0) v=0xFF;
        else if ((s & 0xC0)==0x80) v=0x00;
        else                       v=cat[s & 0x1F];       /* concat SPU byte (s & 0x1F) */
        r._u8[SPU_W(t)] = v;
    }
    return r;
}
#else
SPU_HOT u128 spu_shufb(u128 a, u128 b, u128 c) {
    /* shufb is defined on SPU byte positions. Our u128 is host-native LE, so SPU
     * byte P lives at _u8[SPU_W(P)]; map every access (the concat source, the
     * control, and the result) through SPU_W so a control supplied as an immediate
     * (ila/il) or an LS-loaded constant -- already in true SPU byte order -- is
     * interpreted correctly. The cbd/chd/cwd/cdd generators below produce true
     * SPU-byte-order selectors to match. */
    uint8_t cat[32];
    for (int j=0;j<16;j++) cat[j]    = a._u8[SPU_W(j)];   /* concat SPU byte j  = a SPU byte j */
    for (int j=0;j<16;j++) cat[16+j] = b._u8[SPU_W(j)];   /* concat SPU byte 16+j = b SPU byte j */
    u128 r;
    for (int t=0;t<16;t++) {                              /* result SPU byte t */
        uint8_t s = c._u8[SPU_W(t)];                      /* control SPU byte t */
        uint8_t v;
        if      ((s & 0xE0)==0xE0) v=0x80;
        else if ((s & 0xC0)==0xC0) v=0xFF;
        else if ((s & 0xC0)==0x80) v=0x00;
        else                       v=cat[s & 0x1F];       /* concat SPU byte (s & 0x1F) */
        r._u8[SPU_W(t)] = v;
    }
    return r;
}
#define spu_shufb_ref spu_shufb
#endif

/* ---- shift / rotate immediate (word lanes) ---- */
static inline u128 spu_shli_ref(u128 a, int sh)  { u128 r; sh&=0x3F; for(int i=0;i<4;i++) r._u32[i]=(sh>31)?0:(a._u32[i]<<sh); return r; }
static inline u128 spu_shlhi(u128 a, int sh) { u128 r; sh&=0x1F; for(int i=0;i<8;i++) r._u16[i]=(sh>15)?0:(uint16_t)(a._u16[i]<<sh); return r; }
static inline u128 spu_roti(u128 a, int sh)  { u128 r; sh&=31; for(int i=0;i<4;i++) r._u32[i]= sh ? ((a._u32[i]<<sh)|(a._u32[i]>>(32-sh))) : a._u32[i]; return r; }
static inline u128 spu_rothi(u128 a, int sh) { u128 r; sh&=15; for(int i=0;i<8;i++) r._u16[i]=(uint16_t)((a._u16[i]<<sh)|(a._u16[i]>>(16-sh))); return r; }
static inline u128 spu_rotmi_ref(u128 a, int i7)  { u128 r; int sh=(0-i7)&0x3F; for(int i=0;i<4;i++) r._u32[i]=(sh>31)?0:(a._u32[i]>>sh); return r; }
static inline u128 spu_rotmai_ref(u128 a, int i7) { u128 r; int sh=(0-i7)&0x3F; for(int i=0;i<4;i++) r._s32[i]=(sh>31)?(a._s32[i]>>31):(a._s32[i]>>sh); return r; }
static inline u128 spu_rotmhi(u128 a, int i7) { u128 r; int sh=(0-i7)&0x1F; for(int i=0;i<8;i++) r._u16[i]=(sh>15)?0:(uint16_t)(a._u16[i]>>sh); return r; }

/* ---- the word helpers above, one vector instruction each ----------------
 * As loops they compiled to four scalar passes through the stack wherever the
 * result went to memory that could alias an operand (ctx->gpr under
 * -fno-strict-aliasing): the native blocks' code (ring_lazy, 20% of SPU image
 * 2, was mostly such loops). GCC's vector extensions make each one NEON
 * instruction. The _ref loops stay the definition: spu_lanes_selftest
 * (spu_workload.c) checks these against them. SPU_LANES_SCALAR: the loops. */
#if defined(__GNUC__) && defined(__aarch64__) && !defined(SPU_LANES_SCALAR)
typedef uint32_t spu_v4u __attribute__((vector_size(16)));
typedef int32_t  spu_v4s __attribute__((vector_size(16)));
static inline spu_v4u spu_vu(u128 a) { spu_v4u v; memcpy(&v, &a, 16); return v; }
static inline spu_v4s spu_vs(u128 a) { spu_v4s v; memcpy(&v, &a, 16); return v; }
static inline u128 spu_uv(spu_v4u v) { u128 r; memcpy(&r, &v, 16); return r; }
static inline u128 spu_sv(spu_v4s v) { u128 r; memcpy(&r, &v, 16); return r; }
static inline u128 spu_a(u128 a, u128 b)        { return spu_uv(spu_vu(a) + spu_vu(b)); }
static inline u128 spu_sf(u128 a, u128 b)       { return spu_uv(spu_vu(b) - spu_vu(a)); }
static inline u128 spu_ai(u128 a, int32_t imm)  { return spu_uv(spu_vu(a) + (uint32_t)imm); }
static inline u128 spu_sfi(u128 a, int32_t imm) { return spu_uv((uint32_t)imm - spu_vu(a)); }
static inline u128 spu_andi(u128 a, int32_t imm){ return spu_uv(spu_vu(a) & (uint32_t)imm); }
static inline u128 spu_ori(u128 a, int32_t imm) { return spu_uv(spu_vu(a) | (uint32_t)imm); }
static inline u128 spu_xori(u128 a, int32_t imm){ return spu_uv(spu_vu(a) ^ (uint32_t)imm); }
static inline u128 spu_ceq(u128 a, u128 b)      { return spu_sv(spu_vu(a) == spu_vu(b)); }
static inline u128 spu_cgt(u128 a, u128 b)      { return spu_sv(spu_vs(a) > spu_vs(b)); }
static inline u128 spu_clgt(u128 a, u128 b)     { return spu_sv(spu_vu(a) > spu_vu(b)); }
static inline u128 spu_ceqi(u128 a, int32_t imm){ return spu_sv(spu_vs(a) == imm); }
static inline u128 spu_cgti(u128 a, int32_t imm){ return spu_sv(spu_vs(a) > imm); }
static inline u128 spu_clgti(u128 a, int32_t imm){ return spu_sv(spu_vu(a) > (uint32_t)imm); }
static inline u128 spu_shli(u128 a, int sh)     { sh &= 0x3F; return sh > 31 ? spu_zero() : spu_uv(spu_vu(a) << sh); }
static inline u128 spu_rotmi(u128 a, int i7)    { const int sh = (0 - i7) & 0x3F; return sh > 31 ? spu_zero() : spu_uv(spu_vu(a) >> sh); }
static inline u128 spu_rotmai(u128 a, int i7)   { const int sh = (0 - i7) & 0x3F; return spu_sv(spu_vs(a) >> (sh > 31 ? 31 : sh)); }
#else
static inline u128 spu_a(u128 a, u128 b) { return spu_a_ref(a, b); }
static inline u128 spu_sf(u128 a, u128 b) { return spu_sf_ref(a, b); }
static inline u128 spu_ai(u128 a, int32_t imm) { return spu_ai_ref(a, imm); }
static inline u128 spu_sfi(u128 a, int32_t imm) { return spu_sfi_ref(a, imm); }
static inline u128 spu_andi(u128 a, int32_t imm) { return spu_andi_ref(a, imm); }
static inline u128 spu_ori(u128 a, int32_t imm) { return spu_ori_ref(a, imm); }
static inline u128 spu_xori(u128 a, int32_t imm) { return spu_xori_ref(a, imm); }
static inline u128 spu_ceq(u128 a, u128 b) { return spu_ceq_ref(a, b); }
static inline u128 spu_cgt(u128 a, u128 b) { return spu_cgt_ref(a, b); }
static inline u128 spu_clgt(u128 a, u128 b) { return spu_clgt_ref(a, b); }
static inline u128 spu_ceqi(u128 a, int32_t imm) { return spu_ceqi_ref(a, imm); }
static inline u128 spu_cgti(u128 a, int32_t imm) { return spu_cgti_ref(a, imm); }
static inline u128 spu_clgti(u128 a, int32_t imm) { return spu_clgti_ref(a, imm); }
static inline u128 spu_shli(u128 a, int sh) { return spu_shli_ref(a, sh); }
static inline u128 spu_rotmi(u128 a, int i7) { return spu_rotmi_ref(a, i7); }
static inline u128 spu_rotmai(u128 a, int i7) { return spu_rotmai_ref(a, i7); }
#endif
#if defined(__SSE4_1__) || defined(PS3_SSE2NEON)
/* Whole-quadword byte shifts and rotates as one pshufb. Host byte j holds SPU
 * byte j^3 (SPU_W), so result host byte j takes source host byte
 * (((j^3) + sh) ^ 3) for a left shift/rotate and (((j^3) - sh) ^ 3) for a
 * right shift; an index with its top bit set makes pshufb write 0. As byte
 * loops these were ~70 instructions through the stack each, and rotqby (the
 * second half of every unaligned scalar load) is one of the commonest SPU
 * ops. tests/test_spu_helpers.c checks them against the loops. */
SPU_HOT __m128i spu_qb_jx3(void) { return _mm_setr_epi8(3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12); }
SPU_HOT u128 spu_qb_shuf(u128 a, __m128i idx)
{
    __m128i A; memcpy(&A, &a, 16);
    const __m128i r = _mm_shuffle_epi8(A, idx);
    u128 out; memcpy(&out, &r, 16); return out;
}
#if defined(__aarch64__) && !defined(SPU_QB_SSE)
/* arm64: the index vector from a table (SPU byte j^3 is host byte j, as above), one tbl. An index of 16 or more
 * gives 0, as pshufb's top bit does. tests/test_spu_helpers.c's cases hold for both. */
static inline uint8x16_t spu_qb_idx(int sh)   /* host byte j <- ((j^3) + sh) ^ 3, sh -16..31 */
{
    static const uint8_t jx3[16] = {3,2,1,0, 7,6,5,4, 11,10,9,8, 15,14,13,12};
    const uint8x16_t t = vaddq_u8(vld1q_u8(jx3), vdupq_n_u8((uint8_t)sh));
    return t;
}
static inline u128 spu_qb_tbl(u128 a, uint8x16_t idx)
{
    uint8x16_t A; memcpy(&A, &a, 16);
    const uint8x16_t r = vqtbl1q_u8(A, idx);
    u128 out; memcpy(&out, &r, 16); return out;
}
/* sh 0..15 */
static inline __attribute__((always_inline)) u128 spu_qb_rot(u128 a, int sh)
{
    return spu_qb_tbl(a, veorq_u8(vandq_u8(spu_qb_idx(sh), vdupq_n_u8(0x0F)), vdupq_n_u8(3)));
}
/* sh 0..31, 16 and up give 0 (t of 16..46 stays 16 or more through ^3) */
static inline __attribute__((always_inline)) u128 spu_qb_shl(u128 a, int sh)
{
    return spu_qb_tbl(a, veorq_u8(spu_qb_idx(sh), vdupq_n_u8(3)));
}
/* sh 0..31, 16 and up give 0: a negative index wraps to 225 and up */
static inline __attribute__((always_inline)) u128 spu_qb_shr(u128 a, int sh)
{
    return spu_qb_tbl(a, veorq_u8(spu_qb_idx(-sh), vdupq_n_u8(3)));
}
#else
/* sh 0..15 */
SPU_HOT u128 spu_qb_rot(u128 a, int sh)
{
    const __m128i t = _mm_and_si128(_mm_add_epi8(spu_qb_jx3(), _mm_set1_epi8((char)sh)), _mm_set1_epi8(0x0F));
    return spu_qb_shuf(a, _mm_xor_si128(t, _mm_set1_epi8(3)));
}
/* sh 0..31, 16 and up give 0 */
SPU_HOT u128 spu_qb_shl(u128 a, int sh)
{
    const __m128i t = _mm_add_epi8(spu_qb_jx3(), _mm_set1_epi8((char)sh));
    const __m128i over = _mm_and_si128(_mm_cmpgt_epi8(t, _mm_set1_epi8(15)), _mm_set1_epi8((char)0x80));
    return spu_qb_shuf(a, _mm_or_si128(_mm_xor_si128(t, _mm_set1_epi8(3)), over));
}
/* sh 0..31, 16 and up give 0: a negative index keeps its top bit through ^3 */
SPU_HOT u128 spu_qb_shr(u128 a, int sh)
{
    const __m128i t = _mm_sub_epi8(spu_qb_jx3(), _mm_set1_epi8((char)sh));
    return spu_qb_shuf(a, _mm_xor_si128(t, _mm_set1_epi8(3)));
}
#endif
#endif
#if defined(__SSE4_1__) || defined(PS3_SSE2NEON)
static inline u128 spu_shlqbyi(u128 a, int sh) { return spu_qb_shl(a, sh & 0x1F); }
static inline u128 spu_rotqbyi(u128 a, int sh) { return spu_qb_rot(a, sh & 0x0F); }
#else
static inline u128 spu_shlqbyi(u128 a, int sh) { u128 r=spu_zero(); sh&=0x1F; for(int i=0;i<16;i++){ int s=i+sh; if(s<16) r._u8[SPU_W(i)]=a._u8[SPU_W(s)]; } return r; }
static inline u128 spu_rotqbyi(u128 a, int sh) { u128 r; sh&=0x0F; for(int i=0;i<16;i++) r._u8[SPU_W(i)]=a._u8[SPU_W((i+sh)&0x0F)]; return r; }
#endif
/* Bit-level quadword shifts/rotates operate on the WHOLE 128-bit big-endian
 * value. Our _u64[0]/_u64[1] are word-SCRAMBLED (host-LE: _u64[0] = word0 |
 * word1<<32, but SPU's MS half is word0<<32 | word1), so native shifts on them
 * corrupt any bits crossing a 32-bit boundary. Assemble the logical hi/lo halves
 * with _u32[0] as most-significant, shift, then disassemble. */
static inline u128 spu_shlqbii_ref(u128 a, int sh) { sh&=7; if(!sh) return a;
    uint64_t hi=((uint64_t)a._u32[0]<<32)|a._u32[1], lo=((uint64_t)a._u32[2]<<32)|a._u32[3];
    uint64_t nhi=(hi<<sh)|(lo>>(64-sh)), nlo=(lo<<sh);
    u128 r; r._u32[0]=(uint32_t)(nhi>>32); r._u32[1]=(uint32_t)nhi; r._u32[2]=(uint32_t)(nlo>>32); r._u32[3]=(uint32_t)nlo; return r; }
static inline u128 spu_rotqbii_ref(u128 a, int sh) { sh&=7; if(!sh) return a;
    uint64_t hi=((uint64_t)a._u32[0]<<32)|a._u32[1], lo=((uint64_t)a._u32[2]<<32)|a._u32[3];
    uint64_t nhi=(hi<<sh)|(lo>>(64-sh)), nlo=(lo<<sh)|(hi>>(64-sh));
    u128 r; r._u32[0]=(uint32_t)(nhi>>32); r._u32[1]=(uint32_t)nhi; r._u32[2]=(uint32_t)(nlo>>32); r._u32[3]=(uint32_t)nlo; return r; }

/* ---- single-precision float (4 lanes) ---- */
static inline u128 spu_fa(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._f32[i]=a._f32[i]+b._f32[i]; return r; }
/* Approximate xfloat as RPCS3 does it: the SPU has no Inf or NaN, so a product
 * with a zero operand is zero (fm) and an fma with a zero multiplier gives the
 * addend; fs, fms and fnms clamp an infinite operand to the largest float. */
static inline float spu_clamp_smax(float v) {
    uint32_t u; memcpy(&u, &v, 4);
    if ((u & 0x7FFFFFFFu) == 0x7F800000u) { u = (u & 0x80000000u) | 0x7F7FFFFFu; memcpy(&v, &u, 4); }
    return v;
}
static inline u128 spu_fs_ref(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._f32[i]=a._f32[i]-spu_clamp_smax(b._f32[i]); return r; }

/* RI8 scale: float-to-int uses 2^(173-i8), int-to-float 2^(i8-155).
 * The canonical immediates 173 and 155 are identity conversions. */
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
/* arm64's conversion does what the loop below does: truncate, saturate, NaN to 0 (as the C cast gives there).
 * The scale is a power of two, so the product in float is exact, or an infinity, which saturates. */
static inline u128 spu_cflts(u128 a, int i8) {
    float32x4_t v; memcpy(&v, &a, 16);
    const int32x4_t i = vcvtq_s32_f32(vmulq_n_f32(v, (float)exp2((double)(173 - i8))));
    u128 r; memcpy(&r, &i, 16); return r;
}
#else
static inline u128 spu_cflts(u128 a, int i8){ u128 r; double f=exp2((double)(173-i8));
    for(int i=0;i<4;i++){ double v=(double)a._f32[i]*f; if(v>2147483647.0)v=2147483647.0; if(v<-2147483648.0)v=-2147483648.0; r._s32[i]=(int32_t)v; } return r; }
#endif
static inline u128 spu_cfltu_ref(u128 a, int i8){ u128 r; double f=exp2((double)(173-i8));
    for(int i=0;i<4;i++){ double v=(double)a._f32[i]*f; if(v<0)v=0; if(v>4294967295.0)v=4294967295.0; r._u32[i]=(uint32_t)v; } return r; }
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
/* (as spu_cflts: below 0 and NaN give 0, too large saturates) */
static inline u128 spu_cfltu(u128 a, int i8) {
    float32x4_t v; memcpy(&v, &a, 16);
    const uint32x4_t i = vcvtq_u32_f32(vmulq_n_f32(v, (float)exp2((double)(173 - i8))));
    u128 r; memcpy(&r, &i, 16); return r;
}
#else
static inline u128 spu_cfltu(u128 a, int i8) { return spu_cfltu_ref(a, i8); }
#endif
static inline u128 spu_csflt_ref(u128 a, int i8){ u128 r; double f=exp2((double)(i8-155));
    for(int i=0;i<4;i++) r._f32[i]=(float)((double)a._s32[i]*f); return r; }
static inline u128 spu_cuflt_ref(u128 a, int i8){ u128 r; double f=exp2((double)(i8-155));
    for(int i=0;i<4;i++) r._f32[i]=(float)((double)a._u32[i]*f); return r; }
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
/* The integer rounds to float once, and the scale, a power of two, is exact: the double's one rounding. */
static inline u128 spu_cuflt(u128 a, int i8) {
    uint32x4_t v; memcpy(&v, &a, 16);
    const float32x4_t f = vmulq_n_f32(vcvtq_f32_u32(v), (float)exp2((double)(i8 - 155)));
    u128 r; memcpy(&r, &f, 16); return r;
}
#else
static inline u128 spu_cuflt(u128 a, int i8) { return spu_cuflt_ref(a, i8); }
#endif
static inline u128 spu_fm_ref(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._f32[i]=(a._f32[i]==0.0f||b._f32[i]==0.0f)?0.0f:a._f32[i]*b._f32[i]; return r; }
/* Fused multiply-add. Without an FMA unit (__FMA__ unset), fmaf is the CRT
 * software routine (~3% of an SPU-heavy profile). The float product is exact
 * in double (24+24 bits < 53), so double mul+add then one rounding matches
 * fmaf except in rare double-rounding ties -- and the SPU itself truncates
 * rather than rounds, so neither is bit-exact to hardware anyway. */
#if defined(__FMA__)
#define SPU__FMA(a, b, c) fmaf((a), (b), (c))
#else
#define SPU__FMA(a, b, c) ((float)((double)(a) * (double)(b) + (double)(c)))
#endif
static inline u128 spu_fma_ref(u128 a, u128 b, u128 c)  { u128 r; for(int i=0;i<4;i++) r._f32[i]=(a._f32[i]==0.0f||b._f32[i]==0.0f)?c._f32[i]:SPU__FMA(a._f32[i], b._f32[i], c._f32[i]); return r; }
static inline u128 spu_fms_ref(u128 a, u128 b, u128 c)  { u128 r; for(int i=0;i<4;i++) r._f32[i]=SPU__FMA(spu_clamp_smax(a._f32[i]), spu_clamp_smax(b._f32[i]), -c._f32[i]); return r; }
static inline u128 spu_fnms_ref(u128 a, u128 b, u128 c) { u128 r; for(int i=0;i<4;i++) r._f32[i]=SPU__FMA(spu_clamp_smax(a._f32[i]), -spu_clamp_smax(b._f32[i]), c._f32[i]); return r; }
static inline u128 spu_fceq_ref(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._u32[i]=(a._f32[i]==b._f32[i])?0xFFFFFFFFu:0; return r; }
static inline u128 spu_fcgt_ref(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._u32[i]=(a._f32[i]>b._f32[i])?0xFFFFFFFFu:0; return r; }

/* The same float ops as four lanes in one register. The loops above were
 * lane by lane, with a branch per lane for fm's and fma's zero rule and two
 * conversions per operand for the double-precision fma, and each result
 * reached ctx->gpr a lane at a time: the next 16-byte read of that register
 * then waited for the four stores (no store forwarding). libsynth2's synth,
 * which mixes Demon's Souls' sound on one SPU, runs these all the time; in
 * Stonefang Tunnel its busiest instruction was such a read. Behind on a
 * slower CPU, its mixer replayed the last 85 ms of sound (issue #435).
 * The arithmetic is the loops': the float operands in
 * double, one product and one sum (the float product is exact in double, so
 * a fused sum gives the same), one rounding to float, under the thread's
 * MXCSR as before. The loops stay as the reference
 * (tests/test_spu_simd_paths.c checks each form against them). Off with
 * __FMA__, where SPU__FMA is fmaf. */
#if (defined(__SSE4_1__) || defined(PS3_SSE2NEON)) && !defined(__FMA__)
static inline __m128 spu__ps(u128 a) { __m128 v; memcpy(&v, &a, 16); return v; }
static inline u128 spu__q(__m128 v) { u128 r; memcpy(&r, &v, 16); return r; }
static inline __m128 spu__fneg_ps(__m128 v) { return _mm_xor_ps(v, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u))); }
/* spu_clamp_smax on each lane: an infinity to the largest float of its sign. */
static inline __m128 spu__clamp_smax_ps(__m128 v) {
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
    /* The largest float is the infinity's bits less one, and the compare's mask is -1. */
    const float32x4_t f = vreinterpretq_f32_m128(v);
    const uint32x4_t inf = vcageq_f32(f, vreinterpretq_f32_u32(vdupq_n_u32(0x7F800000u)));
    return vreinterpretq_m128_f32(vreinterpretq_f32_u32(vaddq_u32(vreinterpretq_u32_f32(f), inf)));
#else
    const __m128i u = _mm_castps_si128(v);
    const __m128i inf = _mm_cmpeq_epi32(_mm_and_si128(u, _mm_set1_epi32(0x7FFFFFFF)), _mm_set1_epi32(0x7F800000));
    const __m128i big = _mm_or_si128(_mm_and_si128(u, _mm_set1_epi32((int)0x80000000u)), _mm_set1_epi32(0x7F7FFFFF));
    return _mm_castsi128_ps(_mm_blendv_epi8(u, big, inf));
#endif
}
/* SPU__FMA on each lane: (float)((double)a * (double)b + (double)c). */
static inline __m128 spu__fma_ps(__m128 a, __m128 b, __m128 c) {
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
    /* One instruction, one rounding. The sum in double rounds twice, which differs in the last bit on a tie
     * of the first, about once in 2^29; the SPU itself rounds once. */
    return vreinterpretq_m128_f32(vfmaq_f32(vreinterpretq_f32_m128(c), vreinterpretq_f32_m128(a), vreinterpretq_f32_m128(b)));
#else
    const __m128d lo = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b)), _mm_cvtps_pd(c));
    const __m128d hi = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b))),
                                  _mm_cvtps_pd(_mm_movehl_ps(c, c)));
    return _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi));
#endif
}
/* The lanes where a or b is zero (fm's and fma's rule). */
static inline __m128 spu__zero_op_ps(__m128 a, __m128 b) {
    const __m128 z = _mm_setzero_ps();
    return _mm_or_ps(_mm_cmpeq_ps(a, z), _mm_cmpeq_ps(b, z));
}
static inline u128 spu_fs(u128 a, u128 b) { return spu__q(_mm_sub_ps(spu__ps(a), spu__clamp_smax_ps(spu__ps(b)))); }
static inline u128 spu_fm(u128 a, u128 b) {
    const __m128 A = spu__ps(a), B = spu__ps(b);
    return spu__q(_mm_andnot_ps(spu__zero_op_ps(A, B), _mm_mul_ps(A, B)));
}
static inline u128 spu_fma(u128 a, u128 b, u128 c) {
    const __m128 A = spu__ps(a), B = spu__ps(b), C = spu__ps(c);
    return spu__q(_mm_blendv_ps(spu__fma_ps(A, B, C), C, spu__zero_op_ps(A, B)));
}
static inline u128 spu_fms(u128 a, u128 b, u128 c) {
    return spu__q(spu__fma_ps(spu__clamp_smax_ps(spu__ps(a)), spu__clamp_smax_ps(spu__ps(b)), spu__fneg_ps(spu__ps(c))));
}
static inline u128 spu_fnms(u128 a, u128 b, u128 c) {
    return spu__q(spu__fma_ps(spu__clamp_smax_ps(spu__ps(a)), spu__fneg_ps(spu__clamp_smax_ps(spu__ps(b))), spu__ps(c)));
}
static inline u128 spu_fceq(u128 a, u128 b) { return spu__q(_mm_cmpeq_ps(spu__ps(a), spu__ps(b))); }
static inline u128 spu_fcgt(u128 a, u128 b) { return spu__q(_mm_cmpgt_ps(spu__ps(a), spu__ps(b))); }
static inline u128 spu_csflt(u128 a, int i8) {
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
    int32x4_t n; memcpy(&n, &a, 16);   /* (as spu_cuflt) */
    return spu__q(vreinterpretq_m128_f32(vmulq_n_f32(vcvtq_f32_s32(n), (float)exp2((double)(i8 - 155)))));
#endif
    const __m128d f = _mm_set1_pd(exp2((double)(i8 - 155)));
    __m128i v; memcpy(&v, &a, 16);
    const __m128d lo = _mm_mul_pd(_mm_cvtepi32_pd(v), f);
    const __m128d hi = _mm_mul_pd(_mm_cvtepi32_pd(_mm_shuffle_epi32(v, 0xEE)), f);
    return spu__q(_mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi)));
}
#define SPU_FLOAT_SIMD 1
#else
static inline u128 spu_fs(u128 a, u128 b) { return spu_fs_ref(a, b); }
static inline u128 spu_fm(u128 a, u128 b) { return spu_fm_ref(a, b); }
static inline u128 spu_fma(u128 a, u128 b, u128 c)  { return spu_fma_ref(a, b, c); }
static inline u128 spu_fms(u128 a, u128 b, u128 c)  { return spu_fms_ref(a, b, c); }
static inline u128 spu_fnms(u128 a, u128 b, u128 c) { return spu_fnms_ref(a, b, c); }
static inline u128 spu_fceq(u128 a, u128 b) { return spu_fceq_ref(a, b); }
static inline u128 spu_fcgt(u128 a, u128 b) { return spu_fcgt_ref(a, b); }
static inline u128 spu_csflt(u128 a, int i8) { return spu_csflt_ref(a, i8); }
#endif

/* ---- SPU double-precision (2 doubles/reg; dword i = words 2i(high),2i+1(low)).
 * Reassemble via _u32 -- our u128 is host-LE, so a naive _f64[i] would SWAP the
 * two words. Semantics from RPCS3 SPUInterpreter (DFASM / DFMA / FESD / FRDS). ---- */
static inline double spu__dget(u128 r, int i) {
    uint64_t u = ((uint64_t)r._u32[i*2] << 32) | r._u32[i*2+1];
    double d; memcpy(&d, &u, sizeof d); return d;
}
static inline void spu__dset(u128* r, int i, double d) {
    uint64_t u; memcpy(&u, &d, sizeof u);
    r->_u32[i*2] = (uint32_t)(u >> 32); r->_u32[i*2+1] = (uint32_t)u;
}
static inline u128 spu_dfa_ref(u128 a, u128 b) { u128 r; for(int i=0;i<2;i++) spu__dset(&r,i, spu__dget(a,i)+spu__dget(b,i)); return r; }
static inline u128 spu_dfs_ref(u128 a, u128 b) { u128 r; for(int i=0;i<2;i++) spu__dset(&r,i, spu__dget(a,i)-spu__dget(b,i)); return r; }
static inline u128 spu_dfm_ref(u128 a, u128 b) { u128 r; for(int i=0;i<2;i++) spu__dset(&r,i, spu__dget(a,i)*spu__dget(b,i)); return r; }
/* double FMA family: c = rt (accumulator, 3-register). */
static inline u128 spu_dfma(u128 a, u128 b, u128 t)  { u128 r; for(int i=0;i<2;i++) spu__dset(&r,i, spu__dget(a,i)*spu__dget(b,i)+spu__dget(t,i)); return r; }
static inline u128 spu_dfms(u128 a, u128 b, u128 t)  { u128 r; for(int i=0;i<2;i++) spu__dset(&r,i, spu__dget(a,i)*spu__dget(b,i)-spu__dget(t,i)); return r; }
static inline u128 spu_dfnms(u128 a, u128 b, u128 t) { u128 r; for(int i=0;i<2;i++) spu__dset(&r,i, spu__dget(t,i)-spu__dget(a,i)*spu__dget(b,i)); return r; }
static inline u128 spu_dfnma(u128 a, u128 b, u128 t) { u128 r; for(int i=0;i<2;i++) spu__dset(&r,i, -(spu__dget(a,i)*spu__dget(b,i)+spu__dget(t,i))); return r; }
/* double compares -> per-lane 64-bit mask (RPCS3 stubs these; sane impl here). */
static inline u128 spu_dfceq_ref(u128 a, u128 b)  { u128 r; for(int i=0;i<2;i++){ uint64_t m=(spu__dget(a,i)==spu__dget(b,i))?~0ull:0ull; r._u32[i*2]=(uint32_t)(m>>32); r._u32[i*2+1]=(uint32_t)m; } return r; }
static inline u128 spu_dfcmeq(u128 a, u128 b) { u128 r; for(int i=0;i<2;i++){ double x=spu__dget(a,i),y=spu__dget(b,i); if(x<0)x=-x; if(y<0)y=-y; uint64_t m=(x==y)?~0ull:0ull; r._u32[i*2]=(uint32_t)(m>>32); r._u32[i*2+1]=(uint32_t)m; } return r; }
/* Singles occupy preferred words 0 and 2 when converting doubleword lanes. */
static inline u128 spu_fesd_ref(u128 a) { u128 r; memset(&r,0,sizeof r); for(int i=0;i<2;i++) spu__dset(&r,i,(double)a._f32[i*2]); return r; }
static inline u128 spu_frds_ref(u128 a) { u128 r; memset(&r,0,sizeof r); for(int i=0;i<2;i++) r._f32[i*2]=(float)spu__dget(a,i); return r; }
/* The same on arm64: a doubleword's two words change places on the way in and out, where the loops above went through
 * memory (the FX blocks of images 5 and 6 are full of them: 2026-12-23). No product and sum are put in one rounding: the
 * exchange stands between them. */
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
static inline __attribute__((always_inline)) float64x2_t spu__d2(u128 a)
{
    uint32x4_t v; memcpy(&v, &a, 16);
    return vreinterpretq_f64_u32(vrev64q_u32(v));
}
static inline __attribute__((always_inline)) u128 spu__q2(float64x2_t d)
{
    const uint32x4_t v = vrev64q_u32(vreinterpretq_u32_f64(d));
    u128 r; memcpy(&r, &v, 16); return r;
}
static inline __attribute__((always_inline)) u128 spu_dfa(u128 a, u128 b) { return spu__q2(vaddq_f64(spu__d2(a), spu__d2(b))); }
static inline __attribute__((always_inline)) u128 spu_dfs(u128 a, u128 b) { return spu__q2(vsubq_f64(spu__d2(a), spu__d2(b))); }
static inline __attribute__((always_inline)) u128 spu_dfm(u128 a, u128 b) { return spu__q2(vmulq_f64(spu__d2(a), spu__d2(b))); }
static inline __attribute__((always_inline)) u128 spu_dfceq(u128 a, u128 b)
{
    const uint64x2_t m = vceqq_f64(spu__d2(a), spu__d2(b));
    u128 r; memcpy(&r, &m, 16); return r;
}
static inline __attribute__((always_inline)) u128 spu_fesd(u128 a)
{
    float32x4_t v; memcpy(&v, &a, 16);
    return spu__q2(vcvt_f64_f32(vget_low_f32(vuzp1q_f32(v, v))));
}
static inline __attribute__((always_inline)) u128 spu_frds(u128 a)
{
    const uint64x2_t v = vmovl_u32(vreinterpret_u32_f32(vcvt_f32_f64(spu__d2(a))));
    u128 r; memcpy(&r, &v, 16); return r;
}
#else
static inline u128 spu_dfa(u128 a, u128 b) { return spu_dfa_ref(a, b); }
static inline u128 spu_dfs(u128 a, u128 b) { return spu_dfs_ref(a, b); }
static inline u128 spu_dfm(u128 a, u128 b) { return spu_dfm_ref(a, b); }
static inline u128 spu_dfceq(u128 a, u128 b) { return spu_dfceq_ref(a, b); }
static inline u128 spu_fesd(u128 a) { return spu_fesd_ref(a); }
static inline u128 spu_frds(u128 a) { return spu_frds_ref(a); }
#endif
/* mpyhhu: high-16 x high-16 of each word, unsigned, full 32-bit product. */
static inline u128 spu_mpyhhu_ref(u128 a, u128 b){ u128 r; for(int i=0;i<4;i++) r._u32[i]=(uint32_t)a._u16[2*i+1]*(uint32_t)b._u16[2*i+1]; return r; }
/* cgx: extended carry-generate, carry-in = low bit of old rt (RPCS3 CGX). */
static inline u128 spu_cgx(u128 a, u128 b, u128 t){ u128 r; for(int i=0;i<4;i++) r._u32[i]=(uint32_t)(((uint64_t)(t._u32[i]&1u)+a._u32[i]+b._u32[i])>>32); return r; }

/* ---- remaining SPU ISA ops (RPCS3 SPUInterpreter: EQV/ABSDB/AVGB/MPYHHA/
 * MPYHHAU/DFCGT/DFCMGT/XORBI/DFTSV). Completes the lifter's opcode coverage. ---- */
static inline u128 spu_eqv(u128 a, u128 b)   { u128 r; for(int i=0;i<4;i++) r._u32[i]=~(a._u32[i]^b._u32[i]); return r; }
static inline u128 spu_xorbi(u128 a, int32_t imm){ u128 r; for(int i=0;i<16;i++) r._u8[i]=(uint8_t)(a._u8[i]^(uint8_t)imm); return r; }
static inline u128 spu_absdb(u128 a, u128 b)  { u128 r; for(int i=0;i<16;i++){ uint8_t x=a._u8[i],y=b._u8[i]; r._u8[i]=(uint8_t)(x>y?x-y:y-x); } return r; }
static inline u128 spu_avgb(u128 a, u128 b)   { u128 r; for(int i=0;i<16;i++) r._u8[i]=(uint8_t)(((uint32_t)a._u8[i]+(uint32_t)b._u8[i]+1u)>>1); return r; }
/* mpyhha/mpyhhau: high-16 x high-16, ACCUMULATE into rt (3-register). */
static inline u128 spu_mpyhha(u128 a, u128 b, u128 t)  { u128 r; for(int i=0;i<4;i++) r._s32[i]=t._s32[i]+(int32_t)a._s16[2*i+1]*(int32_t)b._s16[2*i+1]; return r; }
static inline u128 spu_mpyhhau(u128 a, u128 b, u128 t) { u128 r; for(int i=0;i<4;i++) r._u32[i]=t._u32[i]+(uint32_t)a._u16[2*i+1]*(uint32_t)b._u16[2*i+1]; return r; }
/* double compare greater (RPCS3 stubs these; sane impl) -> per-lane mask. */
static inline u128 spu_dfcgt(u128 a, u128 b)  { u128 r; for(int i=0;i<2;i++){ uint64_t m=(spu__dget(a,i)>spu__dget(b,i))?~0ull:0ull; r._u32[i*2]=(uint32_t)(m>>32); r._u32[i*2+1]=(uint32_t)m; } return r; }
static inline u128 spu_dfcmgt(u128 a, u128 b) { u128 r; for(int i=0;i<2;i++){ double x=spu__dget(a,i),y=spu__dget(b,i); if(x<0)x=-x; if(y<0)y=-y; uint64_t m=(x>y)?~0ull:0ull; r._u32[i*2]=(uint32_t)(m>>32); r._u32[i*2+1]=(uint32_t)m; } return r; }
/* dftsv: double test special value -- RPCS3 stubs (fatal); 0 = no special. */
static inline u128 spu_dftsv(u128 a, int32_t imm){ (void)a; (void)imm; u128 r; memset(&r,0,sizeof r); return r; }

/* ---- Phase 2: register-variable shifts/rotates ---- */
static inline u128 spu_shl_ref(u128 a, u128 b)   { u128 r; for(int i=0;i<4;i++){ uint32_t sh=b._u32[i]&0x3F; r._u32[i]=(sh>31)?0:(a._u32[i]<<sh); } return r; }
static inline u128 spu_shlh_ref(u128 a, u128 b)  { u128 r; for(int i=0;i<8;i++){ uint32_t sh=b._u16[i]&0x1F; r._u16[i]=(sh>15)?0:(uint16_t)(a._u16[i]<<sh); } return r; }
static inline u128 spu_rot_ref(u128 a, u128 b)   { u128 r; for(int i=0;i<4;i++){ uint32_t sh=b._u32[i]&31; r._u32[i]= sh ? ((a._u32[i]<<sh)|(a._u32[i]>>(32-sh))) : a._u32[i]; } return r; }
static inline u128 spu_roth(u128 a, u128 b)  { u128 r; for(int i=0;i<8;i++){ uint32_t sh=b._u16[i]&15; r._u16[i]= sh ? (uint16_t)((a._u16[i]<<sh)|(a._u16[i]>>(16-sh))) : a._u16[i]; } return r; }
static inline u128 spu_shlqbi_ref(u128 a, u128 b){ int sh=b._u32[0]&7; if(!sh) return a;
    uint64_t hi=((uint64_t)a._u32[0]<<32)|a._u32[1], lo=((uint64_t)a._u32[2]<<32)|a._u32[3];
    uint64_t nhi=(hi<<sh)|(lo>>(64-sh)), nlo=(lo<<sh);
    u128 r; r._u32[0]=(uint32_t)(nhi>>32); r._u32[1]=(uint32_t)nhi; r._u32[2]=(uint32_t)(nlo>>32); r._u32[3]=(uint32_t)nlo; return r; }
static inline u128 spu_rotqbi_ref(u128 a, u128 b){ int sh=b._u32[0]&7; if(!sh) return a;
    uint64_t hi=((uint64_t)a._u32[0]<<32)|a._u32[1], lo=((uint64_t)a._u32[2]<<32)|a._u32[3];
    uint64_t nhi=(hi<<sh)|(lo>>(64-sh)), nlo=(lo<<sh)|(hi>>(64-sh));
    u128 r; r._u32[0]=(uint32_t)(nhi>>32); r._u32[1]=(uint32_t)nhi; r._u32[2]=(uint32_t)(nlo>>32); r._u32[3]=(uint32_t)nlo; return r; }
#if defined(__SSE4_1__) || defined(PS3_SSE2NEON)
static inline u128 spu_shlqby(u128 a, u128 b)  { return spu_qb_shl(a, b._u32[0] & 0x1F); }
#if defined(__aarch64__)
/* The 16 selectors of a rotation by bytes ready made (spu_qb_idx's, for each count): one load instead of the count's copy to
 * every lane and three operations on it. */
#define SPU_ROW_(s, i)  (uint8_t)(((((i) ^ 3) + (s)) & 15) ^ 3)
#define SPU_ROW(s)      { SPU_ROW_(s,0), SPU_ROW_(s,1), SPU_ROW_(s,2), SPU_ROW_(s,3), SPU_ROW_(s,4), SPU_ROW_(s,5), SPU_ROW_(s,6), \
                          SPU_ROW_(s,7), SPU_ROW_(s,8), SPU_ROW_(s,9), SPU_ROW_(s,10), SPU_ROW_(s,11), SPU_ROW_(s,12), \
                          SPU_ROW_(s,13), SPU_ROW_(s,14), SPU_ROW_(s,15) }
static const uint8_t spu__rotqb_tab[16][16] __attribute__((aligned(64))) = {
    SPU_ROW(0), SPU_ROW(1), SPU_ROW(2), SPU_ROW(3), SPU_ROW(4), SPU_ROW(5), SPU_ROW(6), SPU_ROW(7),
    SPU_ROW(8), SPU_ROW(9), SPU_ROW(10), SPU_ROW(11), SPU_ROW(12), SPU_ROW(13), SPU_ROW(14), SPU_ROW(15) };
static inline u128 spu_rotqby(u128 a, u128 b)  { return spu_qb_tbl(a, vld1q_u8(spu__rotqb_tab[b._u32[0] & 0x0F])); }
#else
static inline u128 spu_rotqby(u128 a, u128 b)  { return spu_qb_rot(a, b._u32[0] & 0x0F); }
#endif
static inline u128 spu_shlqbybi(u128 a, u128 b){ return spu_qb_shl(a, (b._u32[0] >> 3) & 0x1F); }
#if defined(__aarch64__)
static inline u128 spu_rotqbybi(u128 a, u128 b){ return spu_qb_tbl(a, vld1q_u8(spu__rotqb_tab[(b._u32[0] >> 3) & 0x0F])); }
#else
static inline u128 spu_rotqbybi(u128 a, u128 b){ return spu_qb_rot(a, (b._u32[0] >> 3) & 0x0F); }
#endif
#else
static inline u128 spu_shlqby(u128 a, u128 b){ int sh=b._u32[0]&0x1F; u128 r=spu_zero(); if(sh>=16) return r; for(int i=0;i<16;i++){ int s=i+sh; if(s<16) r._u8[SPU_W(i)]=a._u8[SPU_W(s)]; } return r; }
static inline u128 spu_rotqby(u128 a, u128 b){ int sh=b._u32[0]&0x0F; u128 r; for(int i=0;i<16;i++) r._u8[SPU_W(i)]=a._u8[SPU_W((i+sh)&0x0F)]; return r; }
static inline u128 spu_shlqbybi(u128 a, u128 b){ int sh=(b._u32[0]>>3)&0x1F; u128 r=spu_zero(); if(sh>=16) return r; for(int i=0;i<16;i++){ int s=i+sh; if(s<16) r._u8[SPU_W(i)]=a._u8[SPU_W(s)]; } return r; }
static inline u128 spu_rotqbybi(u128 a, u128 b){ int sh=(b._u32[0]>>3)&0x0F; u128 r; for(int i=0;i<16;i++) r._u8[SPU_W(i)]=a._u8[SPU_W((i+sh)&0x0F)]; return r; }
#endif

/* ---- Phase 2: rotmahi ---- */
static inline u128 spu_rotmahi(u128 a, int i7) { u128 r; int sh=(0-i7)&0x1F; for(int i=0;i<8;i++) r._s16[i]=(sh>15)?(a._s16[i]>>15):(a._s16[i]>>sh); return r; }

/* ---- Phase 2: byte/half immediate compares ---- */
static inline u128 spu_ceqbi(u128 a, int32_t imm)  { u128 r; uint8_t v=(uint8_t)imm; for(int i=0;i<16;i++) r._u8[i]=(a._u8[i]==v)?0xFFu:0; return r; }
static inline u128 spu_ceqhi(u128 a, int32_t imm)  { u128 r; int16_t v=(int16_t)imm; for(int i=0;i<8;i++) r._u16[i]=(a._s16[i]==v)?0xFFFFu:0; return r; }
static inline u128 spu_clgtbi(u128 a, int32_t imm) { u128 r; uint8_t v=(uint8_t)imm; for(int i=0;i<16;i++) r._u8[i]=(a._u8[i]>v)?0xFFu:0; return r; }
static inline u128 spu_clgthi(u128 a, int32_t imm) { u128 r; uint16_t v=(uint16_t)imm; for(int i=0;i<8;i++) r._u16[i]=(a._u16[i]>v)?0xFFFFu:0; return r; }
static inline u128 spu_cgthi(u128 a, int32_t imm)  { u128 r; int16_t v=(int16_t)imm; for(int i=0;i<8;i++) r._u16[i]=(a._s16[i]>v)?0xFFFFu:0; return r; }
static inline u128 spu_cgtbi(u128 a, int32_t imm)  { u128 r; int8_t v=(int8_t)imm; for(int i=0;i<16;i++) r._u8[i]=(a._s8[i]>v)?0xFFu:0; return r; }

/* ---- Phase 2: misc one-offs ---- */
static inline u128 spu_fscrrd(u128 a) { (void)a; return spu_zero(); }
static inline u128 spu_gb_ref(u128 a) {
    uint32_t v = ((a._u32[0]&1)<<3)|((a._u32[1]&1)<<2)|((a._u32[2]&1)<<1)|(a._u32[3]&1);
    u128 r = spu_zero(); r._u32[0]=v; return r;
}
static inline u128 spu_gbh(u128 a) {
    /* gather LSB of each SPU halfword H into bit (7-H). SPU halfword H maps to
     * our _u16[H^1] (the within-word halfword swap of the value layout). */
    uint32_t v=0; for(int i=0;i<8;i++) v |= ((uint32_t)(a._u16[i^1]&1) << (7-i));
    u128 r = spu_zero(); r._u32[0]=v; return r;
}
/* gather LSB of each SPU byte i into bit (15-i); exact inverse of spu_fsmb.
 * SPU byte i lives at our _u8[SPU_W(i)] (byte-reversed within each word). */
static inline u128 spu_gbb(u128 a) {
    uint32_t v=0; for(int i=0;i<16;i++) v |= ((uint32_t)(a._u8[SPU_W(i)]&1) << (15-i));
    u128 r = spu_zero(); r._u32[0]=v; return r;
}
static inline u128 spu_cg(u128 a, u128 b)   { u128 r; for(int i=0;i<4;i++) r._u32[i]=(uint32_t)(((uint64_t)a._u32[i]+(uint64_t)b._u32[i])>>32); return r; }
/* sumb: sum the 4 bytes of each word. Per CBEA, RT halfword 2i (the HIGH half of
 * word i) = sum of RB's 4 bytes of word i; halfword 2i+1 (LOW half) = sum of RA's
 * 4 bytes of word i. Computed on word VALUES so byte order is irrelevant. */
static inline u128 spu_sumb(u128 a, u128 b) {
    u128 r;
    for(int i=0;i<4;i++) {
        uint32_t wa=a._u32[i], wb=b._u32[i];
        uint32_t sa=((wa>>24)&0xFF)+((wa>>16)&0xFF)+((wa>>8)&0xFF)+(wa&0xFF);
        uint32_t sb=((wb>>24)&0xFF)+((wb>>16)&0xFF)+((wb>>8)&0xFF)+(wb&0xFF);
        r._u32[i]=(sb<<16)|sa;
    }
    return r;
}
/* Borrow generate: carry-out of (b + ~a + 1) == (b >= a unsigned ? 1 : 0).
 * The subtract-side sibling of cg; pairs with sf/sfx for extended subtraction. */
static inline u128 spu_bg(u128 a, u128 b)   { u128 r; for(int i=0;i<4;i++) r._u32[i]=(uint32_t)(((uint64_t)b._u32[i]+(uint64_t)(~a._u32[i])+1u)>>32); return r; }
static inline u128 spu_addx(u128 a, u128 b, u128 t) { u128 r; for(int i=0;i<4;i++) r._u32[i]=a._u32[i]+b._u32[i]+(t._u32[i]&1); return r; }
/* LE host: high half of word i = _s16[2i+1], low half = _s16[2i]. */
static inline u128 spu_mpyh_ref(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++) r._s32[i]=((int32_t)a._s16[2*i+1] * (int32_t)b._s16[2*i]) << 16; return r; }
#if defined(__aarch64__)
/* The product's low 16 bits, all that is kept, come from b's low 16. */
static inline u128 spu_mpyh(u128 a, u128 b) {
    uint32x4_t x, y; memcpy(&x, &a, 16); memcpy(&y, &b, 16);
    x = vshlq_n_u32(vmulq_u32(vshrq_n_u32(x, 16), y), 16);
    u128 r; memcpy(&r, &x, 16); return r;
}
#else
static inline u128 spu_mpyh(u128 a, u128 b) { return spu_mpyh_ref(a, b); }
#endif
static inline u128 spu_mpyhh_ref(u128 a, u128 b){ u128 r; for(int i=0;i<4;i++) r._s32[i]=(int32_t)a._s16[2*i+1] * (int32_t)b._s16[2*i+1]; return r; }
static inline u128 spu_mpys(u128 a, u128 b) { u128 r; for(int i=0;i<4;i++){ int32_t p=(int32_t)a._s16[2*i]*(int32_t)b._s16[2*i]; r._s32[i]=(int16_t)(p>>16); } return r; }
static inline u128 spu_mpyui(u128 a, int32_t imm) { u128 r; for(int i=0;i<4;i++) r._u32[i]=(uint32_t)a._u16[2*i]*(uint32_t)(uint16_t)imm; return r; }
static inline u128 spu_fcmeq(u128 a, u128 b){ u128 r; for(int i=0;i<4;i++){ float fa=fabsf(a._f32[i]),fb=fabsf(b._f32[i]); r._u32[i]=(fa==fb)?0xFFFFFFFFu:0; } return r; }
static inline u128 spu_fcmgt(u128 a, u128 b){ u128 r; for(int i=0;i<4;i++){ float fa=fabsf(a._f32[i]),fb=fabsf(b._f32[i]); r._u32[i]=(fa>fb)?0xFFFFFFFFu:0; } return r; }
static const uint32_t spu_frest_fraction_lut[32] = {
    0x7FFBE0, 0x7F87A6, 0x70EF72, 0x708B40, 0x638B12, 0x633AEA, 0x5792C4, 0x574AA0,
    0x4CCA7E, 0x4C9262, 0x430A44, 0x42D62A, 0x3A2E12, 0x39FDFA, 0x3215E4, 0x31F1D2,
    0x2AA9BE, 0x2A85AC, 0x23D59A, 0x23BD8E, 0x1D8576, 0x1D8576, 0x17AD5A, 0x17AD5A,
    0x124543, 0x124543, 0x0D392D, 0x0D392D, 0x08851A, 0x08851A, 0x041D07, 0x041D07
};

static const uint32_t spu_frsqest_fraction_lut[64] = {
    0x350160, 0x34E954, 0x2F993D, 0x2F993D, 0x2AA523, 0x2AA523, 0x26190D, 0x26190D,
    0x21E4F9, 0x21E4F9, 0x1E00E9, 0x1E00E9, 0x1A5CD9, 0x1A5CD9, 0x16F8CB, 0x16F8CB,
    0x13CCC0, 0x13CCC0, 0x10CCB3, 0x10CCB3, 0x0E00AA, 0x0E00AA, 0x0B58A1, 0x0B58A1,
    0x08D498, 0x08D498, 0x067491, 0x067491, 0x043089, 0x043089, 0x020C83, 0x020C83,
    0x7FFDF4, 0x7FD1DE, 0x7859C8, 0x783DBA, 0x71559C, 0x71559C, 0x6AE57C, 0x6AE57C,
    0x64F561, 0x64F561, 0x5F7149, 0x5F7149, 0x5A4D33, 0x5A4D33, 0x55811F, 0x55811F,
    0x51050F, 0x51050F, 0x4CC8FE, 0x4CC8FE, 0x48D0F0, 0x48D0F0, 0x4510E4, 0x4510E4,
    0x4180D7, 0x4180D7, 0x3E24CC, 0x3E24CC, 0x3AF4C3, 0x3AF4C3, 0x37E8BA, 0x37E8BA
};

static inline u128 spu_frsqest_ref(u128 a) {
    u128 r;
    for (int i = 0; i < 4; i++) {
        uint32_t bits = a._u32[i];
        uint32_t exp  = (bits >> 23) & 0xFFu;
        uint32_t frac_idx = (bits >> 18) & 0x3Fu;
        uint32_t rexp = (exp == 0u) ? 0xFFu : (190u - (exp + 1u) / 2u);
        uint32_t fraction = spu_frsqest_fraction_lut[frac_idx];
        uint32_t out = (rexp << 23) | (fraction & 0x7FFFFFu);
        memcpy(&r._f32[i], &out, sizeof out);
    }
    return r;
}
/* frest: reciprocal estimate (refined by the following spu_fi Newton step).
 * Full-precision 1/x is exact after fi and >= HW-estimate accuracy. */
static inline u128 spu_frest_ref(u128 a) {
    u128 r;
    for (int i = 0; i < 4; i++) {
        uint32_t bits = a._u32[i];
        uint32_t sign = bits & 0x80000000u;
        uint32_t exp  = (bits >> 23) & 0xFFu;
        uint32_t frac_idx = (bits >> 18) & 0x1Fu;
        uint32_t out;
        if (exp == 0u) {
            /* zero or denormal operand: ISA p.215 "1/0 is defined to give the
             * maximum SPU single-precision extended-range fp number", sign of
             * the (zero) input preserved. Same bucket for true denormals
             * (their biased exponent field is also 0). */
            out = sign | 0x7FFFFFFFu;
        } else {
            /* result biased exponent = 253 - input biased exponent (253 =
             * 2*127-1, i.e. reciprocal negates the unbiased exponent),
             * clamped to 0 on underflow (ISA p.215 "Big: if |x|>=2^126,
             * 1/x underflows to zero"). Verified bit-exact against RPCS3's
             * raw 256-entry spu_frest_exponent_lut for all 256 inputs. */
            uint32_t rexp = (exp >= 253u) ? 0u : (253u - exp);
            uint32_t fraction = spu_frest_fraction_lut[frac_idx];
            out = sign | (rexp << 23) | (fraction & 0x7FFFFFu);
        }
        memcpy(&r._f32[i], &out, sizeof out);
    }
    return r;
}
#if defined(__aarch64__)
/* Both estimates on the four lanes at once: the fraction's three bytes from byte tables (the tables above, one byte of each
 * entry in each), the exponent worked out in the lanes. SPU_OPS_CHECK (spu_ops_check.c) compares them with the loops. */
static const uint8_t spu__frest_tab[3][32] = {
    {   0xE0, 0xA6, 0x72, 0x40, 0x12, 0xEA, 0xC4, 0xA0, 0x7E, 0x62, 0x44, 0x2A, 0x12, 0xFA, 0xE4, 0xD2,
        0xBE, 0xAC, 0x9A, 0x8E, 0x76, 0x76, 0x5A, 0x5A, 0x43, 0x43, 0x2D, 0x2D, 0x1A, 0x1A, 0x07, 0x07 },
    {   0xFB, 0x87, 0xEF, 0x8B, 0x8B, 0x3A, 0x92, 0x4A, 0xCA, 0x92, 0x0A, 0xD6, 0x2E, 0xFD, 0x15, 0xF1,
        0xA9, 0x85, 0xD5, 0xBD, 0x85, 0x85, 0xAD, 0xAD, 0x45, 0x45, 0x39, 0x39, 0x85, 0x85, 0x1D, 0x1D },
    {   0x7F, 0x7F, 0x70, 0x70, 0x63, 0x63, 0x57, 0x57, 0x4C, 0x4C, 0x43, 0x42, 0x3A, 0x39, 0x32, 0x31,
        0x2A, 0x2A, 0x23, 0x23, 0x1D, 0x1D, 0x17, 0x17, 0x12, 0x12, 0x0D, 0x0D, 0x08, 0x08, 0x04, 0x04 } };
static const uint8_t spu__frsqest_tab[3][64] = {
    {   0x60, 0x54, 0x3D, 0x3D, 0x23, 0x23, 0x0D, 0x0D, 0xF9, 0xF9, 0xE9, 0xE9, 0xD9, 0xD9, 0xCB, 0xCB,
        0xC0, 0xC0, 0xB3, 0xB3, 0xAA, 0xAA, 0xA1, 0xA1, 0x98, 0x98, 0x91, 0x91, 0x89, 0x89, 0x83, 0x83,
        0xF4, 0xDE, 0xC8, 0xBA, 0x9C, 0x9C, 0x7C, 0x7C, 0x61, 0x61, 0x49, 0x49, 0x33, 0x33, 0x1F, 0x1F,
        0x0F, 0x0F, 0xFE, 0xFE, 0xF0, 0xF0, 0xE4, 0xE4, 0xD7, 0xD7, 0xCC, 0xCC, 0xC3, 0xC3, 0xBA, 0xBA },
    {   0x01, 0xE9, 0x99, 0x99, 0xA5, 0xA5, 0x19, 0x19, 0xE4, 0xE4, 0x00, 0x00, 0x5C, 0x5C, 0xF8, 0xF8,
        0xCC, 0xCC, 0xCC, 0xCC, 0x00, 0x00, 0x58, 0x58, 0xD4, 0xD4, 0x74, 0x74, 0x30, 0x30, 0x0C, 0x0C,
        0xFD, 0xD1, 0x59, 0x3D, 0x55, 0x55, 0xE5, 0xE5, 0xF5, 0xF5, 0x71, 0x71, 0x4D, 0x4D, 0x81, 0x81,
        0x05, 0x05, 0xC8, 0xC8, 0xD0, 0xD0, 0x10, 0x10, 0x80, 0x80, 0x24, 0x24, 0xF4, 0xF4, 0xE8, 0xE8 },
    {   0x35, 0x34, 0x2F, 0x2F, 0x2A, 0x2A, 0x26, 0x26, 0x21, 0x21, 0x1E, 0x1E, 0x1A, 0x1A, 0x16, 0x16,
        0x13, 0x13, 0x10, 0x10, 0x0E, 0x0E, 0x0B, 0x0B, 0x08, 0x08, 0x06, 0x06, 0x04, 0x04, 0x02, 0x02,
        0x7F, 0x7F, 0x78, 0x78, 0x71, 0x71, 0x6A, 0x6A, 0x64, 0x64, 0x5F, 0x5F, 0x5A, 0x5A, 0x55, 0x55,
        0x51, 0x51, 0x4C, 0x4C, 0x48, 0x48, 0x45, 0x45, 0x41, 0x41, 0x3E, 0x3E, 0x3A, 0x3A, 0x37, 0x37 } };
static inline uint32x4_t spu__est_byte(uint8x16_t looked_up) { return vandq_u32(vreinterpretq_u32_u8(looked_up), vdupq_n_u32(0xFFu)); }
static inline u128 spu_frsqest(u128 a) {
    uint32x4_t v; memcpy(&v, &a, 16);
    const uint32x4_t exp = vandq_u32(vshrq_n_u32(v, 23), vdupq_n_u32(0xFFu));
    const uint8x16_t ix = vreinterpretq_u8_u32(vandq_u32(vshrq_n_u32(v, 18), vdupq_n_u32(0x3Fu)));
    const uint32x4_t b0 = spu__est_byte(vqtbl4q_u8(vld1q_u8_x4(spu__frsqest_tab[0]), ix));
    const uint32x4_t b1 = spu__est_byte(vqtbl4q_u8(vld1q_u8_x4(spu__frsqest_tab[1]), ix));
    const uint32x4_t b2 = spu__est_byte(vqtbl4q_u8(vld1q_u8_x4(spu__frsqest_tab[2]), ix));
    const uint32x4_t rexp = vbslq_u32(vceqzq_u32(exp), vdupq_n_u32(0xFFu),
                                      vsubq_u32(vdupq_n_u32(190u), vshrq_n_u32(vaddq_u32(exp, vdupq_n_u32(1u)), 1)));
    const uint32x4_t out = vorrq_u32(vorrq_u32(vshlq_n_u32(rexp, 23), b0), vorrq_u32(vshlq_n_u32(b1, 8), vshlq_n_u32(b2, 16)));
    u128 r; memcpy(&r, &out, 16); return r;
}
static inline u128 spu_frest(u128 a) {
    uint32x4_t v; memcpy(&v, &a, 16);
    const uint32x4_t exp = vandq_u32(vshrq_n_u32(v, 23), vdupq_n_u32(0xFFu));
    const uint8x16_t ix = vreinterpretq_u8_u32(vandq_u32(vshrq_n_u32(v, 18), vdupq_n_u32(0x1Fu)));
    const uint32x4_t b0 = spu__est_byte(vqtbl2q_u8(vld1q_u8_x2(spu__frest_tab[0]), ix));
    const uint32x4_t b1 = spu__est_byte(vqtbl2q_u8(vld1q_u8_x2(spu__frest_tab[1]), ix));
    const uint32x4_t b2 = spu__est_byte(vqtbl2q_u8(vld1q_u8_x2(spu__frest_tab[2]), ix));
    const uint32x4_t rexp = vqsubq_u32(vdupq_n_u32(253u), exp);   /* (253 and more: 0) */
    uint32x4_t m = vorrq_u32(vorrq_u32(vshlq_n_u32(rexp, 23), b0), vorrq_u32(vshlq_n_u32(b1, 8), vshlq_n_u32(b2, 16)));
    m = vbslq_u32(vceqzq_u32(exp), vdupq_n_u32(0x7FFFFFFFu), m);
    const uint32x4_t out = vbslq_u32(vdupq_n_u32(0x80000000u), v, m);
    u128 r; memcpy(&r, &out, 16); return r;
}
#else
static inline u128 spu_frsqest(u128 a) { return spu_frsqest_ref(a); }
static inline u128 spu_frest(u128 a) { return spu_frest_ref(a); }
#endif

/* ---- Phase 3: sign extension ----
 * LE host: low sub-lane = _u8[2i] / _s16[2i] / _s32[2i] (the byte/half/word
 * at the *lower* storage address). Same caveat as the mpy family. */
static inline u128 spu_xsbh(u128 a) { u128 r; for(int i=0;i<8;i++) r._s16[i] = (int8_t)a._u8[2*i]; return r; }
static inline u128 spu_xshw(u128 a) { u128 r; for(int i=0;i<4;i++) r._s32[i] = (int16_t)a._s16[2*i]; return r; }
/* xswd: rt.doubleword[d] = sign_extend_64(ra.word[2d+1]) -- the ODD word of
 * each doubleword, because that is the low half in big-endian order.
 *
 * This read the EVEN words (2d) and wrote the result through _s64, which is a
 * host little-endian lane: writing it puts the value in _u32[2d] (SPU word 2d,
 * the HIGH half) and the sign fill in _u32[2d+1]. Both halves were therefore
 * wrong, and the common case -- a small positive value -- came out as ZERO.
 *
 * You Don't Know Jack's FMOD mixer hit exactly that: a compiler-generated
 * 64-bit multiply helper received `1 * 0` instead of `1 * 16`, so the mixer's
 * block count was zero and it stopped on its own assert. Unlike its siblings
 * xsbh/xshw, whose source and destination swaps cancel, nothing cancels here.
 * Write the two words explicitly. */
static inline u128 spu_xswd(u128 a) {
    u128 r;
    for (int d = 0; d < 2; d++) {
        int32_t v = (int32_t)a._u32[2*d + 1];
        r._u32[2*d]     = (uint32_t)(v >> 31);   /* sign fill (high word) */
        r._u32[2*d + 1] = (uint32_t)v;           /* value      (low word) */
    }
    return r;
}

/* ---- Phase 3: OR across ---- */
static inline u128 spu_orx_ref(u128 a) {
    u128 r = spu_zero();
    r._u32[0] = a._u32[0] | a._u32[1] | a._u32[2] | a._u32[3];
    return r;
}

/* ---- Phase 3: form-select mask from bits ---- */
static inline u128 spu_fsm_ref(u128 a) {
    u128 r; uint32_t v = a._u32[0] & 0xF;
    for(int i=0;i<4;i++) r._u32[i] = ((v>>(3-i))&1) ? 0xFFFFFFFFu : 0;
    return r;
}
/* fsmh: per-halfword mask from 8 bits. SPU halfword H <- bit (7-H); store at
 * our _u16[H^1] (within-word halfword swap of the value layout). Per-halfword
 * both bytes are identical so byte order within a halfword is irrelevant, but
 * the halfword ORDER within each word must be swapped. */
static inline u128 spu_fsmh(u128 a) {
    u128 r; uint32_t v = a._u32[0] & 0xFF;
    for(int i=0;i<8;i++) r._u16[i^1] = ((v>>(7-i))&1) ? 0xFFFFu : 0;
    return r;
}
/* fsmb/fsmbi: per-byte mask from 16 bits. SPU byte position P <- bit (15-P);
 * store at our _u8[SPU_W(P)] (byte-reversed within each word). A bit set at SPU
 * byte P must land at our _u8[SPU_W(P)] so that downstream word arithmetic (e.g.
 * andbi(fsmbi(0x101),-128) building a +0x80 EA offset in the low byte of words
 * 1,3) places the value in the correct byte lane. Raw _u8[P] would put 0x80 in
 * the high byte (bit 31) instead -> wrong DMA EA. */
static inline u128 spu_fsmb(u128 a) {
    u128 r; uint32_t v = a._u32[0] & 0xFFFF;
    for(int i=0;i<16;i++) r._u8[SPU_W(i)] = ((v>>(15-i))&1) ? 0xFFu : 0;
    return r;
}
static inline u128 spu_fsmbi(int32_t imm) {
    u128 r; uint32_t v = imm & 0xFFFF;
    for(int i=0;i<16;i++) r._u8[SPU_W(i)] = ((v>>(15-i))&1) ? 0xFFu : 0;
    return r;
}

/* ---- Phase 3: constant generators (insertion shuffle patterns) ---- */
/* Generate-controls (cbd/chd/cwd/cdd) — insertion selectors for the (now
 * SPU-byte-correct) shufb. Each builds a control in TRUE SPU byte order: the
 * base selects b's SPU byte t at result SPU byte t (selector 0x10+t), and the
 * insert positions select a's preferred scalar bytes -- SPU byte 3 for a byte
 * (selector 0x03), SPU bytes 2,3 for a halfword (0x02,0x03), SPU bytes 0..3 for
 * a word, 0..7 for a doubleword. Every store is mapped through SPU_W to land at
 * the right host index. Verified to compose correctly with the fixed shufb for
 * both cbd-generated and immediate/LS-constant controls. */
#if defined(PS3_SSE2NEON) && defined(__aarch64__)
/* On ARM the controls are read from tables (a general register to a vector one costs as much as a load), and a shuffle
 * by one of them is an insertion: spu_ins_* below, which tools/spu_dead.py writes in place of spu_shufb where the control
 * can only be one of these (nine tenths of the shuffles of the hot images). Host bytes: word w of the base is
 * 0x10111213 + 0x04040404 * w. */
#define SPU_CB(w) (0x10111213u + 0x04040404u * (w))
static const uint32_t spu_cw_tab[4][4] __attribute__((aligned(16))) = {
    { 0x00010203u, SPU_CB(1), SPU_CB(2), SPU_CB(3) }, { SPU_CB(0), 0x00010203u, SPU_CB(2), SPU_CB(3) },
    { SPU_CB(0), SPU_CB(1), 0x00010203u, SPU_CB(3) }, { SPU_CB(0), SPU_CB(1), SPU_CB(2), 0x00010203u } };
static const uint32_t spu_cd_tab[2][4] __attribute__((aligned(16))) = {
    { 0x00010203u, 0x04050607u, SPU_CB(2), SPU_CB(3) }, { SPU_CB(0), SPU_CB(1), 0x00010203u, 0x04050607u } };
#define SPU_CH(p, w) ((p) >> 2 != (w) ? SPU_CB(w) : (p) & 2 ? (SPU_CB(w) & 0xFFFF0000u) | 0x0203u : (SPU_CB(w) & 0xFFFFu) | 0x02030000u)
#define SPU_CHL(p) { SPU_CH(p, 0), SPU_CH(p, 1), SPU_CH(p, 2), SPU_CH(p, 3) }
static const uint32_t spu_ch_tab[8][4] __attribute__((aligned(16))) = {
    SPU_CHL(0), SPU_CHL(2), SPU_CHL(4), SPU_CHL(6), SPU_CHL(8), SPU_CHL(10), SPU_CHL(12), SPU_CHL(14) };
#define SPU_C1(p, w) ((p) >> 2 != (w) ? SPU_CB(w) : (SPU_CB(w) & ~(0xFFu << (24 - 8 * ((p) & 3)))) | (3u << (24 - 8 * ((p) & 3))))
#define SPU_C1L(p) { SPU_C1(p, 0), SPU_C1(p, 1), SPU_C1(p, 2), SPU_C1(p, 3) }
static const uint32_t spu_cb_tab[16][4] __attribute__((aligned(16))) = {
    SPU_C1L(0), SPU_C1L(1), SPU_C1L(2), SPU_C1L(3), SPU_C1L(4), SPU_C1L(5), SPU_C1L(6), SPU_C1L(7),
    SPU_C1L(8), SPU_C1L(9), SPU_C1L(10), SPU_C1L(11), SPU_C1L(12), SPU_C1L(13), SPU_C1L(14), SPU_C1L(15) };
SPU_HOT u128 spu_c_load(const uint32_t* p) { u128 r; const uint32x4_t v = vld1q_u32(p); memcpy(&r, &v, 16); return r; }
SPU_HOT u128 spu_cwd_pos(int pos) { return spu_c_load(spu_cw_tab[((uint32_t)pos >> 2) & 3]); }
SPU_HOT u128 spu_cdd_pos(int pos) { return spu_c_load(spu_cd_tab[((uint32_t)pos >> 3) & 1]); }
SPU_HOT u128 spu_chd_pos(int pos) { return spu_c_load(spu_ch_tab[((uint32_t)pos >> 1) & 7]); }
SPU_HOT u128 spu_cbd_pos(int pos) { return spu_c_load(spu_cb_tab[(uint32_t)pos & 15]); }
/* spu_shufb(a, b, c) where c comes from cwd/cwx, chd/chx, cbd/cbx, cdd/cdx: a's preferred word, halfword, byte or
 * doubleword where c's bytes are below 0x10, b elsewhere. */
#define SPU_INS(name, dup) \
SPU_HOT u128 name(u128 a, u128 b, u128 c) { \
    uint8x16_t A, B, C; memcpy(&A, &a, 16); memcpy(&B, &b, 16); memcpy(&C, &c, 16); \
    const uint8x16_t r = vbslq_u8(vtstq_u8(C, vdupq_n_u8(0x10)), B, dup); \
    u128 out; memcpy(&out, &r, 16); return out; }
SPU_INS(spu_ins_w, vreinterpretq_u8_u32(vdupq_laneq_u32(vreinterpretq_u32_u8(A), 0)))
SPU_INS(spu_ins_h, vreinterpretq_u8_u16(vdupq_laneq_u16(vreinterpretq_u16_u8(A), 0)))
SPU_INS(spu_ins_b, vdupq_laneq_u8(A, 0))
SPU_INS(spu_ins_d, vreinterpretq_u8_u64(vdupq_laneq_u64(vreinterpretq_u64_u8(A), 0)))
#elif defined(__SSE4_1__) || defined(PS3_SSE2NEON)
/* The same controls without the narrow store into a just-built vector (which
 * stalls store forwarding on the read back). In host layout the inserted part
 * is one whole lane: cwd's word is _u32[p/4] = 0x00010203, cdd's dword is
 * _u64[p/8] = 0x0405060700010203, chd's halfword is _u16[(p>>1)^1] = 0x0203 and
 * cbd's byte is host byte p^3 = 0x03. Each is a compare against the lane index
 * and a blend into the base pattern (host byte j = 0x10 + (j^3)). */
static inline __m128i spu_c_base(void) { return _mm_setr_epi8(0x13,0x12,0x11,0x10, 0x17,0x16,0x15,0x14, 0x1B,0x1A,0x19,0x18, 0x1F,0x1E,0x1D,0x1C); }
SPU_HOT u128 spu_c_blend(__m128i ins, __m128i sel)
{
    const __m128i r = _mm_blendv_epi8(spu_c_base(), ins, sel);
    u128 out; memcpy(&out, &r, 16); return out;
}
SPU_HOT u128 spu_cbd_pos(int pos) {
    const __m128i sel = _mm_cmpeq_epi8(_mm_setr_epi8(0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15), _mm_set1_epi8((char)((pos & 0xF) ^ 3)));
    return spu_c_blend(_mm_set1_epi8(0x03), sel);
}
SPU_HOT u128 spu_chd_pos(int pos) {
    const __m128i sel = _mm_cmpeq_epi16(_mm_setr_epi16(0,1,2,3,4,5,6,7), _mm_set1_epi16((short)(((pos & 0xF) >> 1) ^ 1)));
    return spu_c_blend(_mm_set1_epi16(0x0203), sel);
}
SPU_HOT u128 spu_cwd_pos(int pos) {
    const __m128i sel = _mm_cmpeq_epi32(_mm_setr_epi32(0,1,2,3), _mm_set1_epi32((pos & 0xF) >> 2));
    return spu_c_blend(_mm_set1_epi32(0x00010203), sel);
}
SPU_HOT u128 spu_cdd_pos(int pos) {
    const __m128i sel = _mm_cmpeq_epi64(_mm_set_epi64x(1, 0), _mm_set1_epi64x((pos & 0xF) >> 3));
    return spu_c_blend(_mm_set1_epi64x(0x0405060700010203LL), sel);
}
#else
SPU_HOT u128 spu_cbd_pos(int pos) {
    u128 r; for(int t=0;t<16;t++) r._u8[SPU_W(t)] = (uint8_t)(0x10 + t);
    r._u8[SPU_W(pos & 0xF)] = 0x03;                 /* a's preferred byte = SPU byte 3 */
    return r;
}
SPU_HOT u128 spu_chd_pos(int pos) {
    u128 r; for(int t=0;t<16;t++) r._u8[SPU_W(t)] = (uint8_t)(0x10 + t);
    int p = (pos & 0xF) & ~1;                       /* SPU halfword byte positions p, p+1 */
    r._u8[SPU_W(p)]   = 0x02;                        /* a SPU byte 2 (hi byte of preferred hw) */
    r._u8[SPU_W(p+1)] = 0x03;                        /* a SPU byte 3 (lo byte) */
    return r;
}
SPU_HOT u128 spu_cwd_pos(int pos) {
    u128 r; for(int t=0;t<16;t++) r._u8[SPU_W(t)] = (uint8_t)(0x10 + t);
    int p = (pos & 0xF) & ~3;
    for(int k=0;k<4;k++) r._u8[SPU_W(p+k)] = (uint8_t)k;   /* a SPU bytes 0..3 (preferred word) */
    return r;
}
SPU_HOT u128 spu_cdd_pos(int pos) {
    u128 r; for(int t=0;t<16;t++) r._u8[SPU_W(t)] = (uint8_t)(0x10 + t);
    int p = (pos & 0xF) & ~7;
    for(int k=0;k<8;k++) r._u8[SPU_W(p+k)] = (uint8_t)k;   /* a SPU bytes 0..7 (preferred dword) */
    return r;
}
#endif
static inline u128 spu_cbd(u128 a, int i7){ return spu_cbd_pos((int)a._u32[0]+i7); }
static inline u128 spu_chd(u128 a, int i7){ return spu_chd_pos((int)a._u32[0]+i7); }
static inline u128 spu_cwd(u128 a, int i7){ return spu_cwd_pos((int)a._u32[0]+i7); }
static inline u128 spu_cdd(u128 a, int i7){ return spu_cdd_pos((int)a._u32[0]+i7); }
static inline u128 spu_cbx(u128 a, u128 b){ return spu_cbd_pos((int)(a._u32[0]+b._u32[0])); }
static inline u128 spu_chx(u128 a, u128 b){ return spu_chd_pos((int)(a._u32[0]+b._u32[0])); }
static inline u128 spu_cwx(u128 a, u128 b){ return spu_cwd_pos((int)(a._u32[0]+b._u32[0])); }
static inline u128 spu_cdx(u128 a, u128 b){ return spu_cdd_pos((int)(a._u32[0]+b._u32[0])); }
#if !(defined(PS3_SSE2NEON) && defined(__aarch64__))
#define spu_ins_w spu_shufb
#define spu_ins_h spu_shufb
#define spu_ins_b spu_shufb
#define spu_ins_d spu_shufb
#endif

/* ---- Phase 3: rotate-and-mask family ---- */
static inline u128 spu_rotm_ref(u128 a, u128 b)   { u128 r; for(int i=0;i<4;i++){ uint32_t sh=(0-b._u32[i])&0x3F; r._u32[i]=(sh>31)?0:(a._u32[i]>>sh); } return r; }
static inline u128 spu_rotma_ref(u128 a, u128 b)  { u128 r; for(int i=0;i<4;i++){ uint32_t sh=(0-b._u32[i])&0x3F; r._s32[i]=(sh>31)?(a._s32[i]>>31):(a._s32[i]>>sh); } return r; }
static inline u128 spu_rothm_ref(u128 a, u128 b)  { u128 r; for(int i=0;i<8;i++){ uint32_t sh=(0-b._u16[i])&0x1F; r._u16[i]=(sh>15)?0:(uint16_t)(a._u16[i]>>sh); } return r; }
static inline u128 spu_rothma_ref(u128 a, u128 b) { u128 r; for(int i=0;i<8;i++){ uint32_t sh=(0-b._u16[i])&0x1F; r._s16[i]=(sh>15)?(a._s16[i]>>15):(a._s16[i]>>sh); } return r; }
static inline u128 spu_rothmi(u128 a, int i7) { u128 r; int sh=(0-i7)&0x1F; for(int i=0;i<8;i++) r._u16[i]=(sh>15)?0:(uint16_t)(a._u16[i]>>sh); return r; }
static inline u128 spu_rotqmbi_ref(u128 a, u128 b)   { int sh=(0-(int)b._u32[0])&7; if(!sh) return a;
    uint64_t hi=((uint64_t)a._u32[0]<<32)|a._u32[1], lo=((uint64_t)a._u32[2]<<32)|a._u32[3];
    uint64_t nlo=(lo>>sh)|(hi<<(64-sh)), nhi=(hi>>sh);
    u128 r; r._u32[0]=(uint32_t)(nhi>>32); r._u32[1]=(uint32_t)nhi; r._u32[2]=(uint32_t)(nlo>>32); r._u32[3]=(uint32_t)nlo; return r; }
#if defined(__SSE4_1__) || defined(PS3_SSE2NEON)
static inline u128 spu_rotqmby(u128 a, u128 b)   { return spu_qb_shr(a, (0-(int)b._u32[0])&0x1F); }
static inline u128 spu_rotqmbybi(u128 a, u128 b) { return spu_qb_shr(a, (0-((int)b._u32[0]>>3))&0x1F); }
#else
static inline u128 spu_rotqmby(u128 a, u128 b)   { int sh=(0-(int)b._u32[0])&0x1F; u128 r=spu_zero(); if(sh>=16) return r; for(int i=0;i<16;i++){ int s=i-sh; if(s>=0) r._u8[SPU_W(i)]=a._u8[SPU_W(s)]; } return r; }
static inline u128 spu_rotqmbybi(u128 a, u128 b) { int sh=(0-((int)b._u32[0]>>3))&0x1F; u128 r=spu_zero(); if(sh>=16) return r; for(int i=0;i<16;i++){ int s=i-sh; if(s>=0) r._u8[SPU_W(i)]=a._u8[SPU_W(s)]; } return r; }
#endif
static inline u128 spu_rotqmbii_ref(u128 a, int i7)  { int sh=(0-i7)&7; if(!sh) return a;
    uint64_t hi=((uint64_t)a._u32[0]<<32)|a._u32[1], lo=((uint64_t)a._u32[2]<<32)|a._u32[3];
    uint64_t nlo=(lo>>sh)|(hi<<(64-sh)), nhi=(hi>>sh);
    u128 r; r._u32[0]=(uint32_t)(nhi>>32); r._u32[1]=(uint32_t)nhi; r._u32[2]=(uint32_t)(nlo>>32); r._u32[3]=(uint32_t)nlo; return r; }

#if defined(__aarch64__)
/* The shifts by a register, the bit shifts of the whole quadword and the gather/form masks on the four lanes at once; the loops
 * above are their references (SPU_OPS_CHECK, spu_ops_check.c). USHL and SSHL take each lane's count from its low byte, a negative
 * one shifting right, and give 0 (or the sign) for a count of the lane's width and more, as the SPU does.
 * Word 0 is lane 0: the quadword's next word down is the next lane. */
static inline uint32x4_t spu__nu(u128 a) { uint32x4_t v; memcpy(&v, &a, 16); return v; }
static inline u128 spu__un(uint32x4_t v) { u128 r; memcpy(&r, &v, 16); return r; }
#define SPU__S32(v) vreinterpretq_s32_u32(v)
#define SPU__S16(v) vreinterpretq_s16_u32(v)
#define SPU__U16(v) vreinterpretq_u16_u32(v)
static inline uint32x4_t spu__next(uint32x4_t v, uint32x4_t in) { return vextq_u32(v, in, 1); }   /* lanes 1 2 3, then in's 0 */
static inline uint32x4_t spu__prev(uint32x4_t v) { return vextq_u32(vdupq_n_u32(0), v, 3); }      /* 0, then lanes 0 1 2 */
static inline u128 spu_shl(u128 a, u128 b)   { return spu__un(vshlq_u32(spu__nu(a), SPU__S32(vandq_u32(spu__nu(b), vdupq_n_u32(0x3F))))); }
static inline int32x4_t spu__right32(u128 b) { return vnegq_s32(vandq_s32(vnegq_s32(SPU__S32(spu__nu(b))), vdupq_n_s32(0x3F))); }
static inline u128 spu_rotm(u128 a, u128 b)  { return spu__un(vshlq_u32(spu__nu(a), spu__right32(b))); }
static inline u128 spu_rotma(u128 a, u128 b) { return spu__un(vreinterpretq_u32_s32(vshlq_s32(SPU__S32(spu__nu(a)), spu__right32(b)))); }
static inline u128 spu_shlh(u128 a, u128 b)  { return spu__un(vreinterpretq_u32_u16(vshlq_u16(SPU__U16(spu__nu(a)), vandq_s16(SPU__S16(spu__nu(b)), vdupq_n_s16(0x1F))))); }
static inline int16x8_t spu__right16(u128 b) { return vnegq_s16(vandq_s16(vnegq_s16(SPU__S16(spu__nu(b))), vdupq_n_s16(0x1F))); }
static inline u128 spu_rothm(u128 a, u128 b) { return spu__un(vreinterpretq_u32_u16(vshlq_u16(SPU__U16(spu__nu(a)), spu__right16(b)))); }
static inline u128 spu_rothma(u128 a, u128 b){ return spu__un(vreinterpretq_u32_s16(vshlq_s16(SPU__S16(spu__nu(a)), spu__right16(b)))); }
static inline u128 spu_rot(u128 a, u128 b)
{
    const uint32x4_t x = spu__nu(a);
    const int32x4_t s = vandq_s32(SPU__S32(spu__nu(b)), vdupq_n_s32(31));
    return spu__un(vorrq_u32(vshlq_u32(x, s), vshlq_u32(x, vsubq_s32(s, vdupq_n_s32(32)))));
}
static inline uint32x4_t spu__left_bits(uint32x4_t x, uint32x4_t next, u128 b)
{
    const int32x4_t s = vandq_s32(vdupq_laneq_s32(SPU__S32(spu__nu(b)), 0), vdupq_n_s32(7));
    return vorrq_u32(vshlq_u32(x, s), vshlq_u32(next, vsubq_s32(s, vdupq_n_s32(32))));
}
static inline u128 spu_shlqbi(u128 a, u128 b)  { const uint32x4_t x = spu__nu(a); return spu__un(spu__left_bits(x, spu__next(x, vdupq_n_u32(0)), b)); }
static inline u128 spu_rotqbi(u128 a, u128 b)  { const uint32x4_t x = spu__nu(a); return spu__un(spu__left_bits(x, spu__next(x, x), b)); }
static inline u128 spu_rotqmbi(u128 a, u128 b)
{
    const uint32x4_t x = spu__nu(a);
    const int32x4_t s = vandq_s32(vnegq_s32(vdupq_laneq_s32(SPU__S32(spu__nu(b)), 0)), vdupq_n_s32(7));
    return spu__un(vorrq_u32(vshlq_u32(x, vnegq_s32(s)), vshlq_u32(spu__prev(x), vsubq_s32(vdupq_n_s32(32), s))));
}
/* (by a count the code has: the compiler's own vector shifts, which become the immediate ones) */
static inline u128 spu_shlqbii(u128 a, int sh)
{
    sh &= 7; if (!sh) return a;
    const uint32x4_t x = spu__nu(a);
    return spu__un((x << sh) | (spu__next(x, vdupq_n_u32(0)) >> (32 - sh)));
}
static inline u128 spu_rotqbii(u128 a, int sh)
{
    sh &= 7; if (!sh) return a;
    const uint32x4_t x = spu__nu(a);
    return spu__un((x << sh) | (spu__next(x, x) >> (32 - sh)));
}
static inline u128 spu_rotqmbii(u128 a, int i7)
{
    const int sh = (0 - i7) & 7; if (!sh) return a;
    const uint32x4_t x = spu__nu(a);
    return spu__un((x >> sh) | (spu__prev(x) << (32 - sh)));
}
static inline u128 spu_fsm(u128 a)
{
    static const uint32_t bit[4] = { 8, 4, 2, 1 };
    return spu__un(vtstq_u32(vdupq_laneq_u32(spu__nu(a), 0), vld1q_u32(bit)));
}
static inline u128 spu_gb(u128 a)
{
    static const int32_t place[4] = { 3, 2, 1, 0 };
    const uint32x4_t v = vshlq_u32(vandq_u32(spu__nu(a), vdupq_n_u32(1)), vld1q_s32(place));
    return spu__un(vsetq_lane_u32(vaddvq_u32(v), vdupq_n_u32(0), 0));
}
static inline u128 spu_orx(u128 a)
{
    uint32x4_t v = spu__nu(a);
    v = vorrq_u32(v, vextq_u32(v, v, 2));
    v = vorrq_u32(v, vextq_u32(v, v, 1));
    return spu__un(vextq_u32(v, vdupq_n_u32(0), 3));   /* lane 3, then 0 0 0 */
}
static inline u128 spu_mpyhh(u128 a, u128 b)
{ return spu__un(vreinterpretq_u32_s32(vmulq_s32(vshrq_n_s32(SPU__S32(spu__nu(a)), 16), vshrq_n_s32(SPU__S32(spu__nu(b)), 16)))); }
static inline u128 spu_mpyhhu(u128 a, u128 b) { return spu__un(vmulq_u32(vshrq_n_u32(spu__nu(a), 16), vshrq_n_u32(spu__nu(b), 16))); }
static inline u128 spu_cntb(u128 a) { return spu__un(vreinterpretq_u32_u8(vcntq_u8(vreinterpretq_u8_u32(spu__nu(a))))); }
#else
static inline u128 spu_shl(u128 a, u128 b) { return spu_shl_ref(a, b); }
static inline u128 spu_shlh(u128 a, u128 b) { return spu_shlh_ref(a, b); }
static inline u128 spu_rot(u128 a, u128 b) { return spu_rot_ref(a, b); }
static inline u128 spu_rotm(u128 a, u128 b) { return spu_rotm_ref(a, b); }
static inline u128 spu_rotma(u128 a, u128 b) { return spu_rotma_ref(a, b); }
static inline u128 spu_rothm(u128 a, u128 b) { return spu_rothm_ref(a, b); }
static inline u128 spu_rothma(u128 a, u128 b) { return spu_rothma_ref(a, b); }
static inline u128 spu_shlqbi(u128 a, u128 b) { return spu_shlqbi_ref(a, b); }
static inline u128 spu_rotqbi(u128 a, u128 b) { return spu_rotqbi_ref(a, b); }
static inline u128 spu_rotqmbi(u128 a, u128 b) { return spu_rotqmbi_ref(a, b); }
static inline u128 spu_mpyhh(u128 a, u128 b) { return spu_mpyhh_ref(a, b); }
static inline u128 spu_mpyhhu(u128 a, u128 b) { return spu_mpyhhu_ref(a, b); }
static inline u128 spu_shlqbii(u128 a, int i7) { return spu_shlqbii_ref(a, i7); }
static inline u128 spu_rotqbii(u128 a, int i7) { return spu_rotqbii_ref(a, i7); }
static inline u128 spu_rotqmbii(u128 a, int i7) { return spu_rotqmbii_ref(a, i7); }
static inline u128 spu_gb(u128 a) { return spu_gb_ref(a); }
static inline u128 spu_fsm(u128 a) { return spu_fsm_ref(a); }
static inline u128 spu_orx(u128 a) { return spu_orx_ref(a); }
static inline u128 spu_cntb(u128 a) { return spu_cntb_ref(a); }
#endif
#if defined(__SSE4_1__) || defined(PS3_SSE2NEON)
static inline u128 spu_rotqmbyi(u128 a, int i7)  { return spu_qb_shr(a, (0-i7)&0x1F); }
#else
static inline u128 spu_rotqmbyi(u128 a, int i7)  { int sh=(0-i7)&0x1F; u128 r=spu_zero(); if(sh>=16) return r; for(int i=0;i<16;i++){ int s=i-sh; if(s>=0) r._u8[SPU_W(i)]=a._u8[SPU_W(s)]; } return r; }
#endif

/* ---- Phase 3: halfword/byte immediate logic ---- */
static inline u128 spu_andhi(u128 a, int32_t imm) { u128 r; uint16_t v=(uint16_t)imm; for(int i=0;i<8;i++) r._u16[i]=a._u16[i]&v; return r; }
static inline u128 spu_andbi(u128 a, int32_t imm) { u128 r; uint8_t  v=(uint8_t)imm;  for(int i=0;i<16;i++) r._u8[i]=a._u8[i]&v;   return r; }
static inline u128 spu_orhi(u128 a, int32_t imm)  { u128 r; uint16_t v=(uint16_t)imm; for(int i=0;i<8;i++) r._u16[i]=a._u16[i]|v; return r; }
static inline u128 spu_orbi(u128 a, int32_t imm)  { u128 r; uint8_t  v=(uint8_t)imm;  for(int i=0;i<16;i++) r._u8[i]=a._u8[i]|v;   return r; }
static inline u128 spu_xorhi(u128 a, int32_t imm) { u128 r; uint16_t v=(uint16_t)imm; for(int i=0;i<8;i++) r._u16[i]=a._u16[i]^v; return r; }

/* ---- Phase 3: borrow-generate extended ---- */
static inline u128 spu_bgx(u128 a, u128 b, u128 t) {
    u128 r;
    for(int i=0;i<4;i++) {
        uint64_t s = (uint64_t)b._u32[i] + (uint64_t)(~a._u32[i]) + (uint64_t)(t._u32[i]&1);
        r._u32[i] = (uint32_t)(s >> 32);
    }
    return r;
}

/* ---- Phase 3: mfspr stub ---- */
static inline u128 spu_mfspr(u128 a) { (void)a; return spu_zero(); }

/* ---- immediate loaders ---- */
static inline u128 spu_il(int32_t imm)   { return spu_splat_u32((uint32_t)imm); }
static inline u128 spu_ila(uint32_t i18) { return spu_splat_u32(i18 & 0x3FFFF); }
static inline u128 spu_ilh(uint16_t imm) { return spu_splat_u16(imm); }
static inline u128 spu_ilhu(uint16_t imm){ return spu_splat_u32((uint32_t)imm << 16); }
static inline u128 spu_iohl(u128 a, uint16_t imm){ u128 r; for(int i=0;i<4;i++) r._u32[i]=a._u32[i]|(uint32_t)imm; return r; }

/* ---- One word of a register (tools/spu_dead.py) --------------------------
 * A value of which nothing reads more than the preferred word (an address, a count, a test) is an integer in the lifted
 * images: spu_s_* are the word 0 of the instructions of the same name, spu_v the register again (only its word 0 counts).
 * spu_ls_read_w: word 0 of rotqby(lqd(a), rot), one load instead of a quadword's and a table lookup.
 * spu_ls_write_w/h/b: stqd(insertion of v's preferred slot at pos in lqd(a), a): the word (or part) alone is written. */
SPU_HOT u128 spu_v(uint32_t w)
{
#if PS3_SSE2NEON && defined(__aarch64__)
    const uint32x4_t v = vdupq_n_u32(w); u128 r; memcpy(&r, &v, 16); return r;
#else
    return spu_splat_u32(w);
#endif
}
SPU_HOT uint32_t spu_s_shl(uint32_t a, uint32_t b)    { b &= 0x3F; return b > 31 ? 0 : a << b; }
SPU_HOT uint32_t spu_s_rotm(uint32_t a, uint32_t b)   { b = (0u - b) & 0x3F; return b > 31 ? 0 : a >> b; }
SPU_HOT uint32_t spu_s_rotma(uint32_t a, uint32_t b)  { b = (0u - b) & 0x3F; return (uint32_t)((int32_t)a >> (b > 31 ? 31 : b)); }
SPU_HOT uint32_t spu_s_rot(uint32_t a, uint32_t b)    { b &= 31; return a << b | a >> ((32 - b) & 31); }
SPU_HOT uint32_t spu_s_xsbh(uint32_t a)               { return (uint32_t)(uint16_t)(int16_t)(int8_t)a | (uint32_t)(uint16_t)(int16_t)(int8_t)(a >> 16) << 16; }
SPU_HOT uint32_t spu_s_ceqbi(uint32_t a, int32_t imm)
{
    const uint8_t v = (uint8_t)imm;
    return ((uint8_t)a == v ? 0xFFu : 0) | ((uint8_t)(a >> 8) == v ? 0xFF00u : 0) | ((uint8_t)(a >> 16) == v ? 0xFF0000u : 0) | ((uint8_t)(a >> 24) == v ? 0xFF000000u : 0);
}
SPU_HOT uint32_t spu_s_ceqhi(uint32_t a, int32_t imm) { return ((int16_t)a == (int16_t)imm ? 0xFFFFu : 0) | ((int16_t)(a >> 16) == (int16_t)imm ? 0xFFFF0000u : 0); }
SPU_HOT uint32_t spu_s_clz(uint32_t a)                { return a ? (uint32_t)__builtin_clz(a) : 32u; }
/* The title's division of whole numbers, a loop of its compiler (tools/spu_const.py), in one instruction; by zero, what the
 * loop leaves: a one for each turn, and the number itself. */
SPU_HOT uint32_t spu_s_quot(uint32_t n, uint32_t d)   { return __builtin_expect(d != 0, 1) ? n / d : (uint32_t)((2ull << (n ? 32 - __builtin_clz(n) : 0)) - 1u) & (n >> 31 ? 0u : ~0u); }
SPU_HOT uint32_t spu_s_rem(uint32_t n, uint32_t d)    { return __builtin_expect(d != 0, 1) ? n % d : n; }
SPU_HOT u128 spu_quot(u128 n, u128 d)                 { return spu_v(spu_s_quot(n._u32[0], d._u32[0])); }
SPU_HOT u128 spu_rem(u128 n, u128 d)                  { return spu_v(spu_s_rem(n._u32[0], d._u32[0])); }
/* (SPU_CONST=2: the loop as it was, and its results compared) */
static __thread uint32_t t_spu_div[2];
static inline void spu_div_note(spu_context* ctx, u128 n, u128 d)
{
    (void)ctx; t_spu_div[0] = n._u32[0]; t_spu_div[1] = d._u32[0];
}
static inline void spu_div_same(spu_context* ctx, u128 q, u128 r, int line)
{
    static uint32_t count, bad; const uint32_t n = t_spu_div[0], d = t_spu_div[1];
    if (q._u32[0] != spu_s_quot(n, d) || r._u32[0] != spu_s_rem(n, d)) {
        if (bad++ < 8) fprintf(stderr, "[spu-div] image %d line %d: %u / %u DIFFERENT, %u and %u%c", (int)ctx->image_id, line, n, d, q._u32[0], r._u32[0], 10);
    } else if (++count >= 0x1000u && !(count & (count - 1))) fprintf(stderr, "[spu-div] image %d: %u divisions the same, %u different%c", (int)ctx->image_id, count, bad, 10);
}
SPU_HOT uint32_t spu_s_selb(uint32_t a, uint32_t b, uint32_t c) { return (a & ~c) | (b & c); }
/* Bytes rot..rot+3 of the quadword at p when they pass its end: they go round. Out of line: seldom, and 12 instructions. */
#if defined(__GNUC__)
static __attribute__((noinline, cold, pure, unused))
#else
static
#endif
uint32_t spu_ls_read_w_round(const uint8_t* p, uint32_t rot)
{
    uint32_t w, v; memcpy(&w, p + 12, 4); memcpy(&v, p, 4); rot = (rot - 12) * 8;
    return SPU_BSWAP32(w) << rot | SPU_BSWAP32(v) >> (32 - rot);
}
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))          /* (called out of line from 7DF8, 8E48 and BFE8: 0.1 ms an image) */
#endif
static inline uint32_t spu_ls_read_w(const spu_context* ctx, uint32_t a, uint32_t rot)
{
    const uint8_t* p = &SPU_LS(ctx)[a & (SPU_LS_MASK & ~0xFu)]; uint32_t w; rot &= 15;
    if (__builtin_expect(rot > 12, 0)) return spu_ls_read_w_round(p, rot);
    memcpy(&w, p + rot, 4); return SPU_BSWAP32(w);
}
/* The same insertions at a place known when the code is made (tools/spu_dead.py): word, halfword, byte or doubleword k of b, as
 * the SPU numbers them. */
#if defined(PS3_SSE2NEON) && defined(__aarch64__)
#define spu_put_w(a, b, k) __extension__ ({ u128 a_ = (a), b_ = (b); vst1q_u32(b_._u32, vcopyq_laneq_u32(vld1q_u32(b_._u32), k, vld1q_u32(a_._u32), 0)); b_; })
#define spu_put_h(a, b, k) __extension__ ({ u128 a_ = (a), b_ = (b); vst1q_u16(b_._u16, vcopyq_laneq_u16(vld1q_u16(b_._u16), (k) ^ 1, vld1q_u16(a_._u16), 0)); b_; })
#define spu_put_b(a, b, k) __extension__ ({ u128 a_ = (a), b_ = (b); vst1q_u8(b_._u8, vcopyq_laneq_u8(vld1q_u8(b_._u8), (k) ^ 3, vld1q_u8(a_._u8), 0)); b_; })
#else
#define spu_put_w(a, b, k) spu_shufb(a, b, spu_cwd_pos((k) * 4))
#define spu_put_h(a, b, k) spu_shufb(a, b, spu_chd_pos((k) * 2))
#define spu_put_b(a, b, k) spu_shufb(a, b, spu_cbd_pos(k))
#endif
#define spu_put_d(a, b, k) spu_ins_d(a, b, spu_cdd_pos((k) * 8))

/* A shuffle whose control is a constant of the program (tools/spu_const.py): byte j of the result is byte m[j] of a then b, all in
 * the host's order. The compiler makes it one instruction or two, or a table of its own. SHUFKS: some bytes are set (k: those
 * kept, s: the others). spu_shufb_known (a build to check with, --check): the shuffle as it was, and the control compared. */
typedef uint8_t spu_v16_t __attribute__((vector_size(16)));
#define SPU_SHUFK(a, b, ...) __extension__ ({ \
    const u128 ka_ = (a), kb_ = (b); spu_v16_t kx_, ky_; u128 kr_; memcpy(&kx_, &ka_, 16); memcpy(&ky_, &kb_, 16); \
    kx_ = __builtin_shuffle(kx_, ky_, (spu_v16_t){ __VA_ARGS__ }); memcpy(&kr_, &kx_, 16); kr_; })
#define SPU_SHUFKS(a, b, k0, k1, k2, k3, s0, s1, s2, s3, ...) \
    spu_or(spu_and(SPU_SHUFK(a, b, __VA_ARGS__), spu_k4(k0, k1, k2, k3)), spu_k4(s0, s1, s2, s3))
SPU_HOT u128 spu_k4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { u128 r; r._u32[0] = a; r._u32[1] = b; r._u32[2] = c; r._u32[3] = d; return r; }
static inline u128 spu_shufb_known(u128 a, u128 b, u128 c, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    static uint32_t n, bad;
    if (c._u32[0] != w0 || c._u32[1] != w1 || c._u32[2] != w2 || c._u32[3] != w3) {
        if (bad++ < 8) fprintf(stderr, "[spu-const] a control is %08X %08X %08X %08X, NOT the constant %08X %08X %08X %08X%c",
                               c._u32[0], c._u32[1], c._u32[2], c._u32[3], w0, w1, w2, w3, 10);
    } else if (++n >= 0x1000u && !(n & (n - 1))) fprintf(stderr, "[spu-const] %u controls checked, %u wrong%c", n, bad, 10);
    return spu_shufb(a, b, c);
}
static inline u128 spu_rotqby_known(u128 a, u128 c, uint32_t k)     /* the same for a rotation by a known number */
{
    static uint32_t n, bad;
    if ((c._u32[0] & 15) != k) {
        if (bad++ < 8) fprintf(stderr, "[spu-const] a rotation is by %u, NOT the constant %u%c", c._u32[0] & 15, k, 10);
    } else if (++n >= 0x1000u && !(n & (n - 1))) fprintf(stderr, "[spu-const] %u rotations checked, %u wrong%c", n, bad, 10);
    return spu_rotqby(a, c);
}

/* A build made with SPU_DEAD_RMW=2 (tools/spu_dead.py): the quadword a word is about to be stored in is still the one the
 * program read to insert the word in. */
static inline void spu_rmw_check(spu_context* ctx, uint32_t a, u128 was, int line)
{
    static uint32_t n, bad;
    const u128 now = spu_ls_read128(ctx, a);
    if (now._u64[0] == was._u64[0] && now._u64[1] == was._u64[1]) {
        if (++n >= 0x1000u && !(n & (n - 1))) fprintf(stderr, "[spu-rmw] image %d: %u stores checked, %u changed%c", (int)ctx->image_id, n, bad, 10);
        return;
    }
    if (bad++ < 8) fprintf(stderr, "[spu-rmw] image %d line %d: the quadword at 0x%05X CHANGED before the store%c", (int)ctx->image_id, line, a & SPU_LS_MASK, 10);
}
SPU_HOT void spu_ls_write_w(spu_context* ctx, uint32_t a, uint32_t pos, uint32_t v)
{
    uint8_t* p = &SPU_LS(ctx)[a & (SPU_LS_MASK & ~0xFu)];
#if SPU_LS_TYPED
    ((spu_lsq_t*)p)->v[(pos >> 2) & 3] = SPU_BSWAP32(v);   /* (through the quadword's type: ordered with the quadwords read) */
#else
    v = SPU_BSWAP32(v); memcpy(p + (pos & 12), &v, 4);
#endif
}
SPU_HOT void spu_ls_write_h(spu_context* ctx, uint32_t a, uint32_t pos, uint32_t v)
{
    uint8_t* p = &SPU_LS(ctx)[a & (SPU_LS_MASK & ~0xFu)] + (pos & 14); const uint16_t h = __builtin_bswap16((uint16_t)v);
    memcpy(p, &h, 2);
}
SPU_HOT void spu_ls_write_b(spu_context* ctx, uint32_t a, uint32_t pos, uint32_t v) { SPU_LS(ctx)[(a & (SPU_LS_MASK & ~0xFu)) + (pos & 15)] = (uint8_t)v; }

/* SPU_FLOAT_COUNT (desnx, 2026-12-16; DESNX_SPU_FLOAT_COUNT=ON, the lifted images only): every float op of the lifted
 * SPU code counts, lane by lane, the infinities and NaNs (exponent 255: on the SPU, plain large numbers), and the
 * denormals (exponent 0: zero on the SPU), it takes and gives. Each image is one file, so one table a file, registered
 * at start; spu_fcount_report (src/platform/nx_game_threads.c) logs what changed. To compare the console with Ryujinx:
 * the same build, the same place, then where the counts part. Slow: a diagnostic. */
#if defined(SPU_FLOAT_COUNT) && !defined(__cplusplus)
enum { SPU_FC_FA, SPU_FC_FS, SPU_FC_FM, SPU_FC_FMA, SPU_FC_FMS, SPU_FC_FNMS, SPU_FC_FI, SPU_FC_FREST, SPU_FC_FRSQEST,
       SPU_FC_CFLTS, SPU_FC_CFLTU, SPU_FC_FCGT, SPU_FC_FCEQ, SPU_FC_FCMGT, SPU_FC_FCMEQ, SPU_FC_OPS };
/* by op: calls, results NaN, results inf, results denormal, operands of exponent 255, operands denormal */
enum { SPU_FC_CALLS, SPU_FC_NAN, SPU_FC_INF, SPU_FC_DEN, SPU_FC_IN255, SPU_FC_INDEN, SPU_FC_KINDS };
void spu_fcount_register(const char *file, unsigned long long *table);
static unsigned long long spu__fc[SPU_FC_OPS][SPU_FC_KINDS];
__attribute__((constructor)) static void spu__fc_reg(void) { spu_fcount_register(__FILE__, &spu__fc[0][0]); }
static inline void spu__fc_in(int op, u128 a) {
    for (int i = 0; i < 4; i++) {
        const uint32_t u = a._u32[i], e = u >> 23 & 0xFF;
        if (e == 0xFF) spu__fc[op][SPU_FC_IN255]++;
        else if (!e && (u & 0x7FFFFF)) spu__fc[op][SPU_FC_INDEN]++;
    }
}
static inline u128 spu__fc_out(int op, u128 r) {
    spu__fc[op][SPU_FC_CALLS]++;
    for (int i = 0; i < 4; i++) {
        const uint32_t u = r._u32[i], e = u >> 23 & 0xFF;
        if (e == 0xFF) spu__fc[op][(u & 0x7FFFFF) ? SPU_FC_NAN : SPU_FC_INF]++;
        else if (!e && (u & 0x7FFFFF)) spu__fc[op][SPU_FC_DEN]++;
    }
    return r;
}
static inline u128 spu__fc_cmp(int op, u128 r) { spu__fc[op][SPU_FC_CALLS]++; return r; }
/* (inside its own expansion a macro's name is not expanded again: f(...) below calls the function) */
#define SPU__FC1(op, f, a) ({ const u128 _fa = (a); spu__fc_in(op, _fa); spu__fc_out(op, f(_fa)); })
#define SPU__FC2(op, f, a, b) ({ const u128 _fa = (a), _fb = (b); spu__fc_in(op, _fa); spu__fc_in(op, _fb); \
                                 spu__fc_out(op, f(_fa, _fb)); })
#define SPU__FC3(op, f, a, b, c) ({ const u128 _fa = (a), _fb = (b), _fc = (c); spu__fc_in(op, _fa); spu__fc_in(op, _fb); \
                                    spu__fc_in(op, _fc); spu__fc_out(op, f(_fa, _fb, _fc)); })
#define SPU__FCC(op, f, a, b) ({ const u128 _fa = (a), _fb = (b); spu__fc_in(op, _fa); spu__fc_in(op, _fb); \
                                 spu__fc_cmp(op, f(_fa, _fb)); })
#define SPU__FCI(op, f, a, i8) ({ const u128 _fa = (a); spu__fc_in(op, _fa); spu__fc_cmp(op, f(_fa, i8)); })
#define spu_fa(a, b)        SPU__FC2(SPU_FC_FA, spu_fa, a, b)
#define spu_fs(a, b)        SPU__FC2(SPU_FC_FS, spu_fs, a, b)
#define spu_fm(a, b)        SPU__FC2(SPU_FC_FM, spu_fm, a, b)
#define spu_fma(a, b, c)    SPU__FC3(SPU_FC_FMA, spu_fma, a, b, c)
#define spu_fms(a, b, c)    SPU__FC3(SPU_FC_FMS, spu_fms, a, b, c)
#define spu_fnms(a, b, c)   SPU__FC3(SPU_FC_FNMS, spu_fnms, a, b, c)
#define spu_fi(a, b)        SPU__FC2(SPU_FC_FI, spu_fi, a, b)
#define spu_frest(a)        SPU__FC1(SPU_FC_FREST, spu_frest, a)
#define spu_frsqest(a)      SPU__FC1(SPU_FC_FRSQEST, spu_frsqest, a)
#define spu_cflts(a, i8)    SPU__FCI(SPU_FC_CFLTS, spu_cflts, a, i8)
#define spu_cfltu(a, i8)    SPU__FCI(SPU_FC_CFLTU, spu_cfltu, a, i8)
#define spu_fcgt(a, b)      SPU__FCC(SPU_FC_FCGT, spu_fcgt, a, b)
#define spu_fceq(a, b)      SPU__FCC(SPU_FC_FCEQ, spu_fceq, a, b)
#define spu_fcmgt(a, b)     SPU__FCC(SPU_FC_FCMGT, spu_fcmgt, a, b)
#define spu_fcmeq(a, b)     SPU__FCC(SPU_FC_FCMEQ, spu_fcmeq, a, b)
#endif

#ifdef __cplusplus
}
#endif

#endif /* SPU_HELPERS_H */

/* ppu_vmx_neon.h -- the lift's VMX helpers as arm64 NEON, for the chunks tools/ppu_locals.py rewrites
 * (DESNX_PPU_NEON). The lift writes them for x86 (pshufb, blendv), which sse2neon turns into several NEON
 * instructions each; here each is the one ARM has. Byte i of a vector register is guest byte i, as in the lift.
 * src/platform/nx_vmx_selftest.c checks each against the lift's own loop at boot ("[ppu] vmx self-test"). */
#ifndef PPU_VMX_NEON_H
#define PPU_VMX_NEON_H
#if defined(__aarch64__)
#include <arm_neon.h>
#include <stdint.h>
#define PPU_NEON_INL static inline __attribute__((always_inline))
/* vperm: byte i takes byte c[i] & 31 of vA||vB, one tbl on the 32-byte pair */
PPU_NEON_INL void ppu_vperm_n(void* d, const void* a, const void* b, const void* c)
{
    uint8x16x2_t t;
    t.val[0] = vld1q_u8((const uint8_t*)a);
    t.val[1] = vld1q_u8((const uint8_t*)b);
    vst1q_u8((uint8_t*)d, vqtbl2q_u8(t, vandq_u8(vld1q_u8((const uint8_t*)c), vdupq_n_u8(0x1F))));
}
static const uint8_t ppu_neon_iota[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
/* lvlx: bytes sh..15 of the quadword m, then zeros (tbl gives 0 for an index of 16 or more) */
PPU_NEON_INL void ppu_lvlx_n(void* d, const uint8_t* m, uint32_t sh)
{
    const uint8x16_t idx = vaddq_u8(vld1q_u8(ppu_neon_iota), vdupq_n_u8((uint8_t)sh));
    vst1q_u8((uint8_t*)d, vqtbl1q_u8(vld1q_u8(m), idx));
}
/* lvrx: zeros, then bytes 0..sh-1 of m at the end (the index sh-16+i, from 240 up below 0: a zero) */
PPU_NEON_INL void ppu_lvrx_n(void* d, const uint8_t* m, uint32_t sh)
{
    const uint8x16_t idx = vaddq_u8(vld1q_u8(ppu_neon_iota), vdupq_n_u8((uint8_t)(sh - 16u)));
    vst1q_u8((uint8_t*)d, vqtbl1q_u8(vld1q_u8(m), idx));
}
PPU_NEON_INL float32x4_t ppu_vld_n(const void* p) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8((const uint8_t*)p))); }
PPU_NEON_INL void ppu_vst_n(void* p, float32x4_t v) { vst1q_u8((uint8_t*)p, vrev32q_u8(vreinterpretq_u8_f32(v))); }
/* FMAX/FMIN as vmaxfp/vminfp: +0 over -0 for a max, -0 over +0 for a min, a NaN operand gives itself quieted
 * (FPCR.DN clear, as the self-test checks). FMAX takes a signaling NaN before a quiet one; the PPU takes vA's
 * whichever it is, so a NaN vA is put back, quieted. */
PPU_NEON_INL float32x4_t ppu_va_nan_n(float32x4_t A, float32x4_t r)
{
    const uint32x4_t nan = vmvnq_u32(vceqq_f32(A, A));
    const float32x4_t q = vreinterpretq_f32_u32(vorrq_u32(vreinterpretq_u32_f32(A), vdupq_n_u32(0x00400000u)));
    return vbslq_f32(nan, q, r);
}
PPU_NEON_INL void ppu_vmaxfp_n(void* d, const void* a, const void* b)
{
    const float32x4_t A = ppu_vld_n(a);
    ppu_vst_n(d, ppu_va_nan_n(A, vmaxq_f32(A, ppu_vld_n(b))));
}
PPU_NEON_INL void ppu_vminfp_n(void* d, const void* a, const void* b)
{
    const float32x4_t A = ppu_vld_n(a);
    ppu_vst_n(d, ppu_va_nan_n(A, vminq_f32(A, ppu_vld_n(b))));
}
/* vmaddfp d = a * c + b, fused as the PPU's is (one rounding) */
PPU_NEON_INL void ppu_vmaddfp_n(void* d, const void* a, const void* c, const void* b)
{
    ppu_vst_n(d, vfmaq_f32(ppu_vld_n(b), ppu_vld_n(a), ppu_vld_n(c)));
}
/* vperm with vA and vB the same register: byte i takes byte c[i] & 15 of it, a tbl on one register, not on a pair */
PPU_NEON_INL void ppu_vperm1_n(void* d, const void* a, const void* c)
{
    vst1q_u8((uint8_t*)d, vqtbl1q_u8(vld1q_u8((const uint8_t*)a), vandq_u8(vld1q_u8((const uint8_t*)c), vdupq_n_u8(0x0F))));
}
#endif
#endif

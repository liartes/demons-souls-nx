/* nx_vmx_selftest.c -- ps3emu/ppu_vmx_neon.h against the lift's own loops (ppu_lifter.py's portable helpers), once at
 * boot, on random operands with NaNs (quiet and signaling), zeros of both signs, infinities and denormals in them:
 * "[ppu] vmx self-test: N mismatches in M". vmaddfp is checked against fmaf, lane by lane (the PPU's is fused). */
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "nx_log.h"
#include "ps3emu/ppu_vmx_neon.h"

static uint32_t bs(uint32_t x) { return __builtin_bswap32(x); }
static void ldf(const uint8_t* p, float o[4]) { for (int i = 0; i < 4; i++) { uint32_t b; memcpy(&b, p + 4 * i, 4); b = bs(b); memcpy(&o[i], &b, 4); } }
static void stf(uint8_t* p, const float in[4]) { for (int i = 0; i < 4; i++) { uint32_t b; memcpy(&b, &in[i], 4); b = bs(b); memcpy(p + 4 * i, &b, 4); } }

static uint32_t s_x = 0x6A09E667u;
static uint32_t rnd(void) { s_x ^= s_x << 13; s_x ^= s_x >> 17; s_x ^= s_x << 5; return s_x; }
static uint32_t rnd_float_bits(void)
{
    static const uint32_t special[] = {0x00000000u, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FA00001u,
                                       0xFFC12345u, 0x00000001u, 0x807FFFFFu, 0x3F800000u, 0xBF800000u};
    const uint32_t r = rnd();
    if ((r & 7) == 0) return special[(r >> 3) % (sizeof special / sizeof special[0])];
    return (rnd() & 0x8FFFFFFFu) | ((r & 0x3F) << 24 & 0x3F000000u) | 0x30000000u;   /* moderate exponents */
}

void nx_vmx_selftest(void)
{
#if defined(__aarch64__)
    unsigned bad = 0, n = 0, by[6] = {0};   /* vperm lvlx lvrx vmaxfp vminfp vmaddfp */
    for (int k = 0; k < 4096; k++) {
        uint8_t a[16], b[16], c[16], m[16], r[16], e[16];
        for (int i = 0; i < 16; i++) { a[i] = (uint8_t)rnd(); b[i] = (uint8_t)rnd(); c[i] = (uint8_t)rnd(); m[i] = (uint8_t)rnd(); }
        /* vperm */
        for (int i = 0; i < 16; i++) { const uint8_t s = c[i] & 0x1F; e[i] = s < 16 ? a[s] : b[s - 16]; }
        ppu_vperm_n(r, a, b, c); n++; if (memcmp(r, e, 16)) { bad++; by[0]++; }
        ppu_vperm_n(e, a, a, c); ppu_vperm1_n(r, a, c); n++; if (memcmp(r, e, 16)) { bad++; by[0]++; }
        /* lvlx, lvrx */
        const uint32_t sh = (uint32_t)k & 15;
        for (int i = 0; i < 16; i++) e[i] = sh + i < 16 ? m[sh + i] : 0;
        ppu_lvlx_n(r, m, sh); n++; if (memcmp(r, e, 16)) { bad++; by[1]++; }
        for (int i = 0; i < 16; i++) e[i] = i >= 16 - (int)sh ? m[i - (16 - (int)sh)] : 0;
        ppu_lvrx_n(r, m, sh); n++; if (memcmp(r, e, 16)) { bad++; by[2]++; }
        /* the float ones, from words in guest order */
        uint8_t fa[16], fb[16], fc[16];
        for (int i = 0; i < 4; i++) {
            uint32_t w = bs(rnd_float_bits()); memcpy(fa + 4 * i, &w, 4);
            w = bs((k & 3) == 0 ? bs(*(uint32_t*)(fa + 4 * i)) : rnd_float_bits()); memcpy(fb + 4 * i, &w, 4);
            w = bs(rnd_float_bits()); memcpy(fc + 4 * i, &w, 4);
        }
        float A[4], B[4], C[4], D[4];
        ldf(fa, A); ldf(fb, B); ldf(fc, C);
        for (int i = 0; i < 4; i++)
            D[i] = (A[i] != A[i]) ? A[i] + A[i] : (B[i] != B[i]) ? B[i] + B[i] :
                   ((A[i] > B[i]) ? A[i] : (B[i] > A[i]) ? B[i] : (signbit(A[i]) ? B[i] : A[i]));
        stf(e, D); ppu_vmaxfp_n(r, fa, fb); n++; if (memcmp(r, e, 16)) { bad++; by[3]++; }
        for (int i = 0; i < 4; i++)
            D[i] = (A[i] != A[i]) ? A[i] + A[i] : (B[i] != B[i]) ? B[i] + B[i] :
                   ((A[i] < B[i]) ? A[i] : (B[i] < A[i]) ? B[i] : (signbit(A[i]) ? A[i] : B[i]));
        stf(e, D); ppu_vminfp_n(r, fa, fb); n++; if (memcmp(r, e, 16)) { bad++; by[4]++; }
        /* vmaddfp: a * c + b; NaN results compared as NaN (their payload is the FPU's either way) */
        for (int i = 0; i < 4; i++) D[i] = fmaf(A[i], C[i], B[i]);
        ppu_vmaddfp_n(r, fa, fc, fb);
        float R[4]; ldf(r, R); n++;
        for (int i = 0; i < 4; i++)
            if (!(D[i] != D[i] && R[i] != R[i]) && memcmp(&D[i], &R[i], 4)) { bad++; by[5]++; break; }
    }
    nx_log("[ppu] vmx self-test: %u mismatches in %u (vperm %u, lvlx %u, lvrx %u, vmaxfp %u, vminfp %u, vmaddfp %u)\n",
           bad, n, by[0], by[1], by[2], by[3], by[4], by[5]);
#endif
}

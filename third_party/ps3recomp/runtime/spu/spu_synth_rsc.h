/* spu_synth_rsc.h -- the fast loop of a finished voice (spu_synth_hook.c, voice_rs_run) worked out by stretches
 * instead of pass by pass. Same bits as the loop (checked against it: tests/test_spu_synth_rsc.c on the host, and
 * SPU_SYNTH_RSC=2 on the console).
 *
 * The loop adds the pitch d to the phase x once a pass (a float add, round to nearest), N times, and counts the
 * passes where the phase's integer part moves (a "step", the input position advancing), with the refill every 29th
 * step. Each add waited for the one before (5 cycles on the A57), and the step test after it was a branch the
 * predictor missed: 5.5 % of a core on the Erista walking (c46), the synth's largest cost.
 *
 * Within one binade [2^e, 2^(e+1)) the floats are the multiples of u = 2^(e-23). x is one of them, so rounding x + d
 * to that grid gives x + delta, delta = d rounded to the grid, whatever x is -- unless d's remainder is exactly half
 * of u (then the even rule looks at x: done one add at a time). So while x + delta stays below 2^(e+1), m passes
 * are x + m*delta, exact in double; the pass that leaves the binade is one float add, as in the loop. A call of ~63
 * passes is ~6 stretches. With 0 < d < 1 and x below 2^20 the integer part moves by 0 or 1 a pass, so the steps are
 * the integer part's rise, the refills follow from the counter, and the pass of the last refill is where x first
 * reaches its integer, found in its stretch. Anything outside that (d >= 1, a negative, subnormal or huge phase,
 * too many stretches) returns 0: the loop does it. */
#ifndef SPU_SYNTH_RSC_H
#define SPU_SYNTH_RSC_H
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    float x;            /* the phase after the N passes */
    int32_t p;          /* its integer part, as the loop's conversion gives it */
    uint32_t c, nref, ref_done, steps;   /* the counter after, the refills, the pass of the last one (1-based), steps */
} rsc_out;

#define RSC_SEGS 64
static inline double rsc_p2(int e)
{
    const uint64_t b = (uint64_t)(int64_t)(e + 1023) << 52;
    double r;
    memcpy(&r, &b, 8);
    return r;
}
/* The loop's integer part: the phase times 256 to an integer (toward zero), shifted down 8. */
static inline int32_t rsc_int(float x) { return (int32_t)(x * 256.0f) >> 8; }

/* x0 the phase before, d the pitch, p0 the integer part before (the loop's p91), c0 the counter, N the passes. */
static inline int rsc_solve(float x0, float d, int32_t p0, uint32_t c0, uint32_t N, rsc_out* o)
{
    uint32_t db, xb;
    memcpy(&db, &d, 4);
    memcpy(&xb, &x0, 4);
    if (!(d > 0.0f && d < 1.0f) || !(db >> 23)) return 0;                  /* d normal, in (0, 1) */
    if ((xb >> 31) || (xb && !(xb >> 23)) || x0 >= 1048576.0f) return 0;   /* x0 +0 or normal, below 2^20 */
    if (rsc_int(x0) != p0) return 0;
    struct { uint32_t k, m; double xs, dl; } sg[RSC_SEGS];
    int ns = 0;
    const uint32_t de = db >> 23, dm = (db & 0x7FFFFFu) | 0x800000u;   /* d = dm * 2^(de - 150) */
    float xf = x0;
    uint32_t k = 0;
    while (k < N) {
        if (ns >= RSC_SEGS - 1 || !(xf < 1048576.0f)) return 0;
        memcpy(&xb, &xf, 4);
        const uint32_t be = xb >> 23;
        /* In x's binade (grid u = 2^(be - 150)): x / u = X, d / u rounded = D (a tie: one add at a time). */
        if (be > de) {
            const uint32_t sh = be - de, X = (xb & 0x7FFFFFu) | 0x800000u;
            const uint32_t rem = sh < 32 ? dm & ((1u << sh) - 1u) : dm, half = sh <= 32 ? 1u << (sh - 1u) : 0u;
            if (rem != half || sh > 32) {
                const uint32_t D = sh < 32 ? (dm >> sh) + (rem > half) : (uint32_t)(sh == 32 && rem > half);
                uint32_t m = D ? (0x1000000u - X - 1u) / D : N - k;   /* x + m*delta below 2^(e+1) */
                if (m > N - k) m = N - k;
                if (m) {
                    const double u = rsc_p2((int)be - 150);
                    sg[ns].k = k; sg[ns].m = m; sg[ns].xs = (double)X * u; sg[ns].dl = (double)D * u; ns++;
                    const uint32_t nb = (be << 23) | ((X + m * D) & 0x7FFFFFu);
                    memcpy(&xf, &nb, 4);
                    k += m;
                    if (k == N) break;
                }
            }
        }
        /* one add, the loop's own: the pass that leaves the binade (or any the stretches do not take) */
        const float nx = xf + d;
        sg[ns].k = k; sg[ns].m = 1; sg[ns].xs = xf; sg[ns].dl = (double)nx - (double)xf; ns++;
        xf = nx;
        k++;
    }
    const int32_t pf = rsc_int(xf);
    const int64_t S = (int64_t)pf - p0;
    if (S < 0 || S > (int64_t)N) return 0;
    const int64_t t1 = (int32_t)c0 > 27 ? 1 : 29 - (int64_t)(int32_t)c0;   /* the step that first refills */
    const uint32_t nref = S >= t1 ? (uint32_t)(1 + (S - t1) / 29) : 0u;
    uint32_t c = c0 + (uint32_t)S, ref_done = 0;
    if (nref) {
        const int64_t tl = t1 + 29 * (int64_t)(nref - 1u);
        c = (uint32_t)(S - tl);
        const double T = (double)p0 + (double)tl;   /* the pass of the last refill: x first reaches T */
        int found = 0;
        for (int s = 0; s < ns && !found; s++) {
            const double xs = sg[s].xs, dl = sg[s].dl;
            if (xs + (double)sg[s].m * dl < T) continue;
            double ie = dl > 0.0 ? ceil((T - xs) / dl) : 1.0;
            if (ie < 1.0) ie = 1.0;
            uint32_t i = ie > (double)sg[s].m ? sg[s].m : (uint32_t)ie;
            while (i > 1 && xs + (double)(i - 1u) * dl >= T) i--;
            while (i < sg[s].m && xs + (double)i * dl < T) i++;
            ref_done = sg[s].k + i;
            found = 1;
        }
        if (!found) return 0;
    }
    o->x = xf;
    o->p = pf;
    o->c = c;
    o->nref = nref;
    o->ref_done = ref_done;
    o->steps = (uint32_t)(S - nref) + 120u * nref + 2u * (uint32_t)((int64_t)N - S);
    return 1;
}
#endif

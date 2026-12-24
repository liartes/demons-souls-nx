/* test_spu_synth_rsc.c -- spu_synth_rsc.h (the finished voice's passes by stretches) against the pass-by-pass loop of
 * spu_synth_hook.c (rs_fast_loop_n, one at a time), on random phases, pitches, counters and pass counts.
 *   cc -O2 -ffp-contract=off -I.. test_spu_synth_rsc.c -o /tmp/rsc -lm && /tmp/rsc [cases] */
#include <stdio.h>
#include <stdlib.h>
#include "spu_synth_rsc.h"
/* the loop's semantics, pass by pass (spu_synth_hook.c rs_fast_loop_n, one at a time, r92w from 0, s85 = N + 1) */
static int ref(float x, float d, int32_t p91, uint32_t c, uint32_t N, rsc_out* o)
{
    uint32_t nref = 0, ref_done = 0, steps = 0;
    for (uint32_t done = 0; done < N; done++) {
        volatile float n89 = d + x;
        const int32_t n65w = (int32_t)(n89 * 256.0f);
        const int32_t step = (int32_t)((uint32_t)(n65w >> 8) - (uint32_t)p91);
        if (step > 1) return 0;
        x = n89; p91 = n65w >> 8;
        if (step == 1) {
            if ((int32_t)c > 27) { ref_done = done + 1u; nref++; c = 0; steps += 120; }
            else { c++; steps += 1; }
        } else steps += 2;
    }
    o->x = x; o->p = p91; o->c = c; o->nref = nref; o->ref_done = ref_done; o->steps = steps;
    return 1;
}
static uint64_t s = 88172645463325252ull;
static uint64_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
static float rf(void) { return (float)((rnd() >> 11) * (1.0 / 9007199254740992.0)); }
int main(int argc, char** argv)
{
    long n = argc > 1 ? atol(argv[1]) : 2000000, used = 0, bad = 0, refok = 0;
    for (long t = 0; t < n; t++) {
        float x0, d;
        const int kind = rnd() % 8;
        switch (kind) {
        case 0: d = 44100.0f / 48000.0f; break;
        case 1: d = (float)(rnd() % 64) / 64.0f; break;             /* dyadic: ties possible */
        case 2: d = (float)ldexp((double)(rnd() % 4096 * 2 + 1), -13); break;
        case 3: d = rf() * 1e-3f; break;
        case 4: { uint32_t b = 0x3F000000u + (uint32_t)(rnd() % 0x800000u); memcpy(&d, &b, 4); } break;
        default: d = rf(); break;
        }
        switch (rnd() % 6) {
        case 0: x0 = 0.0f; break;
        case 1: x0 = rf() * 1e-6f; break;
        case 2: x0 = rf() * 3000.0f; break;
        case 3: x0 = (float)(rnd() % 8) + (float)(rnd() % 256) / 256.0f; break;
        default: x0 = rf(); break;
        }
        const uint32_t c0 = rnd() % 5 == 0 ? (uint32_t)(rnd() % 40) - 5u : (uint32_t)(rnd() % 29);
        const uint32_t N = rnd() % 3 == 0 ? (uint32_t)(rnd() % 1200) : (uint32_t)(rnd() % 300);
        const int32_t p0 = rsc_int(x0);
        rsc_out a, b;
        const int ra = rsc_solve(x0, d, p0, c0, N, &a);
        const int rb = ref(x0, d, p0, c0, N, &b);
        refok += rb;
        if (!ra) continue;
        used++;
        if (!rb || memcmp(&a.x, &b.x, 4) || a.p != b.p || a.c != b.c || a.nref != b.nref || a.ref_done != b.ref_done ||
            a.steps != b.steps) {
            if (bad++ < 10)
                printf("MISMATCH x0=%a d=%a c0=%u N=%u: x %a/%a p %d/%d c %u/%u nref %u/%u rd %u/%u st %u/%u (ref ok %d)\n",
                       x0, d, c0, N, a.x, b.x, a.p, b.p, a.c, b.c, a.nref, b.nref, a.ref_done, b.ref_done, a.steps,
                       b.steps, rb);
        }
    }
    printf("%ld cases, %ld solved, %ld mismatches (ref ok %ld)\n", n, used, bad, refok);
    return bad != 0;
}

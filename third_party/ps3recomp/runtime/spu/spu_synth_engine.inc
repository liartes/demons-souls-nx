/* The synth's render in C (image 11, LS 0x7F50-0x7F98), included by spu_synth_hook.c.
 *
 * Step 2 of the native sound engine (docs/son_natif.md, plan of 2026-12-17). The round (0x7418) reads the PPU's
 * voice table, sets the voices whose registers changed, then renders the round's n samples (r107, 256 in the game)
 * by calling 0x6858 for each 64 of them, into LS 0x25180 (n quads: left A, right A, left B, right B, as 0x6858's
 * output loop shuffles the sums with the mask at 0x9580), and sends that out. This replaces the calls to 0x6858.
 *
 * What 0x6858 does for 64 samples, from the lifted code:
 *   for each of the four blocks of 32 voices (base B = LS 0x1F8D0's word + 21968 k):
 *     0x6230: 0x1D90 twice (the block's volume ramps, B + 13200 -> B + 21440 and B + 13220 -> B + 21696);
 *       the sums cleared (B + 0xC00 and B + 0x1000, a quad a sample: two outputs of 4 lanes);
 *       each voice v: a key-on pending (the envelope's phase word at B + 11792 + 40 v + 0x20 is 2) runs 0x0D00
 *       on its resampler state V = B + 5136 + 208 v; 0x0D88 renders it (r6 = the pitch word at B + 13072 + 4 v)
 *       into its buffer B + 13248 + 256 v; 0x2520 runs its envelope on the buffer; a phase of 0 clears V's
 *       active byte (+0xC7); the buffer is panned into the sums with the gains at B + 0x800 + 16 v (first sum)
 *       and B + 0xA00 + 16 v (second);
 *     blocks 1-3's sums added to block 0's;
 *   the effect 0x33A0 on block 0's first sum and on its second if their bytes (B0 + 0x55C0, B1 + 0x55C0) are set;
 *   out[i] = (sum1[i].0 * rampA_L[i], sum1[i].1 * rampA_R[i], sum2[i].0 * rampB_L[i], sum2[i].1 * rampB_R[i]),
 *   the ramps of blocks 0 (A) and 1 (B).
 * Lanes 2 and 3 of the sums are the effect's sends: without the effect (SYN_REVERB=0, the default) nothing reads
 * them, so the engine keeps only lanes 0 and 1 of each sum, one quad a sample: stereo, twice. Same arithmetic as
 * the lifted code on the lanes it keeps (fma's and fm's zero rules, the same order), so the output is the same to
 * the bit; the sums and the voices' buffers (scratch the lifted code rewrites before reading) are no longer in LS.
 *
 * A voice that adds nothing and whose state would not change is skipped without a call: the cases
 * voice_iter_run settles (an envelope that is silent for good or a steady sustain, and a resampler that is
 * inactive, or finished and frozen by SYN_FREEZE). The others still call the lifted 0x0D00 / 0x0D88 / 0x2520 (with
 * their own native blocks inside): those are the next steps. A block's fixed volume (0x1D90) is native, a sweep
 * still the lifted 0x1D90. Since then: a voice's render (0x0D88, noise aside) and its envelope (0x2520) native too.
 *
 * SPU_SYN_ENGINE: 0 = the lifted loop, 1 (default) = this, 2 = this, and every SPU_NATIVE_SYNTH_EVERY rounds the
 * lifted loop on a copy, compared ([spu-synth] engine lines): the output, and the whole local store but for the
 * stack, the sums, the ramps and the voices' buffers. On a mismatch the copy's result replaces the context's and the engine
 * stays off. */

static int eng_mode(void)
{
    static int m = 1;
    PS3_KNOB(m, ps3_env_int("SPU_SYN_ENGINE", 1));
    return m;
}

static int s_eng_bad;
static unsigned long long s_eng_rounds, s_eng_keyon;
static unsigned long long s_eng_voices_x, s_eng_skipped_x;
#define s_eng_voices s_eng_voices_x
#define s_eng_skipped s_eng_skipped_x

/* SPU_AUDIO_HLE_TIME=1: the engine's time too, every 5 s ([spu-synth] engine time): the whole render, the voices it
 * renders (0x0D88 + 0x2520), the ramps, and the rest. */
static int eng_time_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("SPU_AUDIO_HLE_TIME", 0));
    return on;
}
static inline uint64_t eng_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
enum { ET_RENDER, ET_VOICE, ET_QUIET, ET_RAMP, ET_ENV, ET_BLOCK, ET_N };
static uint64_t s_et[ET_N];
static void eng_time_report(void)
{
    static uint64_t t0;
    static unsigned long long v0, q0;
    const uint64_t t = eng_now();
    if (!t0) { t0 = t; return; }
    if (t - t0 < 5000000000ull) return;
    const double sec = (double)(t - t0) / 1e9;
    fprintf(stderr, "[spu-synth] engine time: render %.1f ms/s, of which voices %.1f (%.0f/s; envelopes %.1f), ramps %.1f, the "
            "rest (%.0f quiet voices/s, pans, sums, output) %.1f\n", s_et[ET_RENDER] / 1e6 / sec,
            s_et[ET_VOICE] / 1e6 / sec, (s_eng_voices_x - v0) / sec, (double)s_et[ET_ENV] / 1e6 / sec, s_et[ET_RAMP] / 1e6 / sec, (s_eng_skipped_x - q0) / sec,
            (double)(s_et[ET_RENDER] - s_et[ET_VOICE] - s_et[ET_RAMP]) / 1e6 / sec);
    if (s_et[ET_BLOCK])
        fprintf(stderr, "[spu-synth] engine time: blocks %.1f ms/s (their quiet voices and pans %.1f), sums and "
                "output %.1f\n", s_et[ET_BLOCK] / 1e6 / sec,
                (double)(s_et[ET_BLOCK] - s_et[ET_VOICE] - s_et[ET_RAMP]) / 1e6 / sec,
                (double)(s_et[ET_RENDER] - s_et[ET_BLOCK]) / 1e6 / sec);
    memset(s_et, 0, sizeof s_et);
    v0 = s_eng_voices_x; q0 = s_eng_skipped_x; t0 = t;
}
/* A lifted function of the synth by its LS address, called as a brsl at ret would (image 11 only). */
static spu_lifted_fn eng_fn(spu_context* c, uint32_t lsa)
{
    static spu_lifted_fn cache[8];
    static const uint16_t at[8] = { 0x0D00, 0x0D88, 0x2520, 0x1D90, 0x6858, 0x33A0, 0, 0 };
    for (int k = 0; k < 6; k++)
        if (at[k] == lsa) {
            if (!cache[k]) cache[k] = spu_lifted_lookup(c, lsa);
            return cache[k];
        }
    return spu_lifted_lookup(c, lsa);
}

static void eng_call(spu_context* c, uint32_t lsa, uint32_t ret, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6)
{
    spu_lifted_fn fn = eng_fn(c, lsa);
    for (int k = 0; k < 4; k++) {
        c->gpr[3]._u32[k] = a3; c->gpr[4]._u32[k] = a4; c->gpr[5]._u32[k] = a5; c->gpr[6]._u32[k] = a6;
    }
    const int32_t si = (int32_t)c->image_id;
    c->gpr[0] = spu_link(ret);
    c->host_depth++;
    fn(c);
    spu_call_done(c, ret, si);
}

/* voice_iter_run's cases, read only: 1 when voice v of block B neither adds to the sums nor changes (but for the
 * active byte a phase of 0 clears, done here), as voice_iter_run + voice_rs_run would leave it. */
static int eng_voice_quiet(const spu_context* c, uint32_t B, uint32_t v)
{
    const uint8_t* const ls = c->ls;
    const uint32_t env = B + 11792u + 40u * v, V = B + 5136u + 208u * v;
    const uint32_t phase = ls_w(ls, env + 0x20u);
    if (phase == 0u && ls[(V + 0xC7u) & SPU_LS_MASK] == 0) return 1;           /* off: the common case first */
    const int32_t h18 = (int16_t)(ls_w(ls, env + 0x18u) >> 16), h0c = (int16_t)(ls_w(ls, env + 0x0Cu) >> 16);
    int env_ok = 0;
    if (phase == 6u && h18 == 0) env_ok = 1;
    else if (phase == 0u) env_ok = 1;
    else if (phase == 5u && h0c == 1) {
        const u128 r9 = q_w0(ls_w(ls, env + 0x10u)), g = q_w0(ls_w(ls, env + 0x24u));
        if (!spu_fcgt(q_w0(0u), r9)._u32[0]) {
            const u128 g2 = syn_sel_gt(spu_fa(r9, g), spu_ilhu(0x3F80));
            env_ok = g2._u32[0] == g._u32[0];
        }
    }
    if (!env_ok) return 0;
    if (ls[(V + 0xC7u) & SPU_LS_MASK] == 0) return 1;   /* inactive: 0x0D88 writes zeros, nothing else */
    /* active: only a finished voice SYN_FREEZE freezes (voice_rs_run's checks before its freeze) */
    const int fz = syn_freeze_on();
    if (!(fz >= 2 || (fz == 1 && ((phase == 6u && h18 == 0) || phase == 0u)))) return 0;
    if (ls[(V + 0xC6u) & SPU_LS_MASK] != 0) return 0;   /* (voice_rs_run: not the case it settles) */
    const u128 A0 = spu_ls_read128((spu_context*)c, V + 0xA0u), B0 = spu_ls_read128((spu_context*)c, V + 0xB0u);
    const u128 r11 = spu_rotqbyi(A0, 12);
    if (!spu_cgti(r11, -1)._u32[0] || !syn_zero16(&B0)) return 0;
    const u128 r62 = spu_ila(0x10203);
    const u128 r89 = spu_shufb(spu_rotqbyi(A0, 8), spu_rotqbyi(A0, 8), r62);
    const u128 r91 = spu_rotmai(spu_cflts(r89, 165), -8);
    if ((int32_t)spu_sf(r11, r91)._u32[0] > 1) return 0;
    const uint32_t fl = ls_w(ls, V + 0x9Cu) >> 16;
    if (!((fl & 0x200u) && (fl & 2u) && (!(fl & 0x100u) || (fl & 1u)))) return 0;
    if (!syn_zero112(ls + ((V + 0x10u) & SPU_LS_MASK))) return 0;
    return 1;
}

/* ---- a voice's render (0x0D88) ------------------------------------------------------------------------------
 * The resampler's state V (208 bytes): +0x00 the VAG frame just read (16 bytes), +0x10 its 28 decoded samples,
 * +0x80 the decoder's history (y[-1], y[-2]), +0x90 [the input count, the frame's offset, the sound's base address,
 * flags (halfword +0x9C)], +0xA0 [the loop's offset, a loop offset set by the game (-1: none), the phase, the
 * position], +0xB0 the 4 samples of history (oldest first), +0xC6 noise, +0xC7 active. */
extern uint8_t* vm_base;
static inline float eng_lf(const uint8_t* ls, uint32_t a) { return syn_f(ls_w(ls, a)); }

/* 0x03A8: the next frame. 0: decoded, the input count back to 0; -1: the sound was over (the input cleared). */
static int eng_refill(spu_context* c, uint32_t V)
{
    uint8_t* const ls = c->ls;
    uint32_t w3 = ls_w(ls, V + 0x9Cu);
    if (w3 & 0x01000000u) { w3 |= 0x00010000u; ls_set_w(ls, V + 0x9Cu, w3); }   /* flags bit 256: bit 1 */
    if (w3 & 0x02000000u) {                                                     /* bit 512: over */
        ls_set_w(ls, V + 0x9Cu, w3 | 0x00020000u);
        memset(ls + V + 0x10u, 0, 112);
        ls_set_w(ls, V + 0x90u, 0);
        return -1;
    }
    const uint32_t off = ls_w(ls, V + 0x94u), ea = off + ls_w(ls, V + 0x98u) + ls_w(ls, 0x1FD80u);
    if (!vm_base || (uint64_t)ea + 16u > 0x100000000ull) return -2;
    memcpy(ls + V, vm_base + ea, 16);                                           /* 0x6C70's GET */
    if ((uint64_t)ea + 80u <= 0x100000000ull) __builtin_prefetch(vm_base + ea + 64u);   /* (the frames that follow) */
    const int32_t vf = (int8_t)ls[V + 1u];
    int end = 0;
    if (vf & 4) ls_set_w(ls, V + 0xA0u, off);                                   /* a loop starts here */
    if (!(vf & 1)) ls_set_w(ls, V + 0x94u, off + 16u);
    else {
        w3 = ls_w(ls, V + 0x9Cu) | 0x01000000u;
        if (vf & 2) {                                                           /* repeat */
            const int32_t lo = (int32_t)ls_w(ls, V + 0xA4u);
            ls_set_w(ls, V + 0x94u, lo >= 0 ? (uint32_t)lo : ls_w(ls, V + 0xA0u));
        } else end = 1;
        if (end) w3 |= 0x02000000u;
        ls_set_w(ls, V + 0x9Cu, w3);
    }
    /* 0x0468: the frame's 28 samples (dec_run's arithmetic) */
    const uint32_t hdr = ls[V], shift = hdr & 15u, filter = (uint32_t)(((int32_t)(int8_t)hdr >> 4) & 15);
    const float F = eng_lf(ls, 0x9510u + 4u * shift), c0 = eng_lf(ls, 0x94D0u + 4u * filter),
                c1 = eng_lf(ls, 0x94F0u + 4u * filter);
    float y1 = eng_lf(ls, V + 0x80u), y2 = eng_lf(ls, V + 0x84u);
    for (uint32_t j = 0; j < 28u; j++) {
        const uint8_t b = ls[V + 2u + j / 2u];
        const uint32_t nib = (j & 1u) ? (uint32_t)(b >> 4) : (uint32_t)(b & 15u);
        const float x = syn_fm1((float)(int32_t)(nib << 28) * 0x1p-28f, F);
#if defined(__aarch64__)   /* (as the interpolation: the zero rules only for a zero result) */
        float y = __builtin_fmaf(c1, y2, __builtin_fmaf(c0, y1, x));
        if (y == 0.0f) y = syn_fma1(c1, y2, syn_fma1(c0, y1, x));
#else
        const float y = syn_fma1(c1, y2, syn_fma1(c0, y1, x));
#endif
        ls_set_w(ls, V + 0x10u + 4u * j, syn_w(y));
        y2 = y1; y1 = y;
    }
    ls_set_w(ls, V + 0x80u, syn_w(y1));
    ls_set_w(ls, V + 0x84u, syn_w(y2));
    ls_set_w(ls, V + 0x90u, 0);
    return 0;
}

/* the next input sample, *cnt the input count (V + 0x90's word 0, kept here): 0 at the end of the sound */
static inline float eng_in(spu_context* c, uint32_t V, uint32_t* cnt, int* bad)
{
    uint8_t* const ls = c->ls;
    uint32_t n = *cnt;
    if ((int32_t)n > 27) {
        ls_set_w(ls, V + 0x90u, n);
        const int r = eng_refill(c, V);
        *cnt = 0;
        if (r == -2) { *bad = 1; *cnt = n; return 0.0f; }
        if (r < 0) return 0.0f;
        n = 0;
    }
    *cnt = n + 1u;
    return eng_lf(ls, V + 0x10u + 4u * n);
}

/* SPU cflts(x, 165): x * 256 truncated to an int, saturated */
static inline int32_t eng_cflts8(float x)
{
    const float t = x * 256.0f;
    if (t >= 2147483648.0f) return INT32_MAX;
    if (t <= -2147483648.0f) return INT32_MIN;
    return (int32_t)t;
}

/* 0x0D88 for an active voice that is not noise: n samples into out. 1 done, 0: the lifted one runs. */
static int eng_voice_render(spu_context* c, uint32_t V, uint32_t n, uint32_t pitch, float* out)
{
    uint8_t* const ls = c->ls;
    if (ls[V + 0xC7u] == 0 || ls[V + 0xC6u] != 0 || (V & 15u) || V + 0xD0u > SPU_LS_SIZE) return 0;
    int bad = 0;
    float h[4];
    for (int k = 0; k < 4; k++) h[k] = eng_lf(ls, V + 0xB0u + 4u * (uint32_t)k);
    int32_t pos = (int32_t)ls_w(ls, V + 0xACu);
    if (pos < 0) {                                                              /* 0x14B4: a new sound's first 4 */
        uint32_t k = 0;
        while (k < 4u) {
            const uint32_t cnt = ls_w(ls, V + 0x90u);
            if ((int32_t)cnt > 27) {
                const int r = eng_refill(c, V);
                if (r == -2) return 0;
                if (r < 0) break;
                continue;
            }
            h[k] = eng_lf(ls, V + 0x10u + 4u * cnt);
            ls_set_w(ls, V + 0xB0u + 4u * k, syn_w(h[k]));
            ls_set_w(ls, V + 0x90u, cnt + 1u);
            k++;
        }
        pos = 0;
        ls_set_w(ls, V + 0xACu, 0);
    }
    static float T[512];
    static int t_ok;
    if (!t_ok) { for (uint32_t k = 0; k < 512u; k++) T[k] = eng_lf(ls, 0x97A0u + 4u * k); t_ok = 1; }
    float phase = eng_lf(ls, V + 0xA8u);
    const float step = syn_f(pitch);
    uint32_t cnt = ls_w(ls, V + 0x90u);
    for (uint32_t i = 0; i < n; i++) {
        const int32_t q = eng_cflts8(phase);
        const int32_t ip = q >> 8, f = q & 255, d = ip - pos;
        if (d >= 1) {
            if (d == 1) { h[0] = h[1]; h[1] = h[2]; h[2] = h[3]; h[3] = eng_in(c, V, &cnt, &bad); }
            else if (d == 2) { h[0] = h[2]; h[1] = h[3]; h[2] = eng_in(c, V, &cnt, &bad); h[3] = eng_in(c, V, &cnt, &bad); }
            else if (d == 3) {
                h[0] = h[3]; h[1] = eng_in(c, V, &cnt, &bad); h[2] = eng_in(c, V, &cnt, &bad); h[3] = eng_in(c, V, &cnt, &bad);
            } else for (int k = 0; k < 4; k++) h[k] = eng_in(c, V, &cnt, &bad);
        }
        /* the SPU's zero rules (syn_fm1, syn_fma1) can only change the sign of a zero, every value here being
         * finite: the plain chain, and the exact one when it gives 0 */
#if defined(__aarch64__)   /* (syn_fma1 is fmadd there) */
        float y = __builtin_fmaf(h[3], T[255 - f], __builtin_fmaf(h[2], T[511 - f],
                  __builtin_fmaf(h[0], T[f], h[1] * T[256 + f])));
#else
        float y = 0.0f;
#endif
        if (y == 0.0f)
            y = syn_fma1(h[3], T[255 - f], syn_fma1(h[2], T[511 - f], syn_fma1(h[0], T[f], syn_fm1(h[1], T[256 + f]))));
        out[i] = y;
        pos = ip;
        phase = phase + step;
    }
    ls_set_w(ls, V + 0x90u, cnt);
    if (bad) { static int said; if (!said++) fprintf(stderr, "[spu-synth] engine: a VAG address outside memory\n"); }
    phase = phase - syn_f(spu_csflt(q_w0((uint32_t)pos), 155)._u32[0]);       /* 0x1268 */
    ls_set_w(ls, V + 0xA8u, syn_w(phase));
    ls_set_w(ls, V + 0xACu, 0);
    for (int k = 0; k < 4; k++) ls_set_w(ls, V + 0xB0u + 4u * (uint32_t)k, syn_w(h[k]));
    return 1;
}

/* ---- a voice's envelope (0x2520) -----------------------------------------------------------------------------
 * The 40 bytes at env: +0x00 the attack's mode (halfword; 2 = fast below 0.75, a quarter of the rate above), +0x04
 * its rate, +0x08 the decay's factor, +0x0C the sustain's mode (halfword, -2..2), +0x10 its rate, +0x14 the
 * sustain level, +0x18 the release's mode (halfword), +0x1C its rate, +0x20 the phase (0 off, 1 a fast fade before a
 * key-on, 2 key-on, 3 attack, 4 decay, 5 sustain, 6 release), +0x24 the value. Each sample x[i] *= the value (fm),
 * as the value moves; a phase that ends goes on into the next in the same call (attack -> decay -> sustain). */
static inline float eng_min1(float v) { return v > 1.0f ? 1.0f : v; }
static inline float eng_max0(float v) { return 0.0f > v ? 0.0f : v; }
static void eng_env(uint8_t* ls, uint32_t env, uint32_t n, float* x)
{
    uint32_t ph = ls_w(ls, env + 0x20u), i = 0;
    float v;
    if (ph == 0u) { for (; i < n; i++) x[i] = syn_fm1(x[i], 0.0f); return; }
    if (ph == 1u) {                                                             /* 0x2608: v *= 0.89 in double */
        uint64_t kb = ((uint64_t)ls_w(ls, 0x9560u) << 32) | ls_w(ls, 0x9564u);
        double k; memcpy(&k, &kb, 8);
        v = eng_lf(ls, env + 0x24u);
        for (; i < n; i++) { v = (float)((double)v * k); x[i] = syn_fm1(x[i], v); }
        ls_set_w(ls, env + 0x24u, syn_w(v));
        ls_set_w(ls, env + 0x20u, 2u);
        return;
    }
    if (ph == 2u) {                                                             /* 0x28D8: key-on */
        ls_set_w(ls, env + 0x24u, 0);
        if (n) { x[0] = syn_fm1(x[0], 0.0f); i = 1; }
        ls_set_w(ls, env + 0x20u, 3u);
        ph = 3u;
    }
    if (ph == 3u) {                                                             /* 0x2698: attack */
        const float ar = eng_lf(ls, env + 0x04u), ar4 = syn_fm1(ar, 0.25f);
        const int fast = (int16_t)(ls_w(ls, env) >> 16) == 2;
        v = eng_lf(ls, env + 0x24u);
        int top = 0;
        while (i < n) {
            v = v + (fast && !(0.75f > v) ? ar4 : ar);
            if (!(1.0f > v)) { top = 1; break; }
            x[i] = syn_fm1(x[i], v); i++;
        }
        if (top) {                                                              /* 0x2728 */
            ls_set_w(ls, env + 0x20u, 4u);
            v = 1.0f;
            x[i] = syn_fm1(x[i], 1.0f); i++;
            ph = 4u;
        }
        ls_set_w(ls, env + 0x24u, syn_w(v));
        if (ph != 4u) return;
    }
    if (ph == 4u) {                                                             /* 0x2790: decay */
        const float df = eng_lf(ls, env + 0x08u), sl = eng_lf(ls, env + 0x14u);
        v = eng_lf(ls, env + 0x24u);
        int sus = 0;
        while (i < n) {
            v = syn_fm1(v, df);
            x[i] = syn_fm1(x[i], v); i++;
            if (!(v > sl)) { sus = 1; ls_set_w(ls, env + 0x20u, 5u); break; }
        }
        ls_set_w(ls, env + 0x24u, syn_w(v));
        if (!sus) return;
        ph = 5u;
    }
    if (ph == 5u) {                                                             /* 0x2840: sustain */
        const int32_t m = (int16_t)(ls_w(ls, env + 0x0Cu) >> 16);
        const float sr = eng_lf(ls, env + 0x10u), nsr = -sr;
        v = eng_lf(ls, env + 0x24u);
        switch (m) {
        case -2:                                                                /* 0x2AB0 */
            if (nsr > 0.0f) {
                const float q = syn_fm1(nsr, 0.25f);
                for (; i < n; i++) { v = eng_min1(0.75f > v ? nsr + v : q + v); x[i] = syn_fm1(x[i], v); }
            } else for (; i < n; i++) { v = syn_fm1(v, sr); x[i] = syn_fm1(x[i], v); }
            break;
        case -1:                                                                /* 0x2B48 */
            if (0.0f > nsr) for (; i < n; i++) { v = eng_max0(nsr + v); x[i] = syn_fm1(x[i], v); }
            else for (; i < n; i++) { v = eng_min1(nsr + v); x[i] = syn_fm1(x[i], v); }
            break;
        case 1:                                                                 /* 0x2BE0 */
            if (0.0f > sr) for (; i < n; i++) { v = eng_max0(sr + v); x[i] = syn_fm1(x[i], v); }
            else for (; i < n; i++) { v = eng_min1(sr + v); x[i] = syn_fm1(x[i], v); }
            break;
        case 2:                                                                 /* 0x2C58 */
            if (sr > 0.0f) {
                const float q = syn_fm1(sr, 0.25f);
                for (; i < n; i++) { v = eng_min1(0.75f > v ? sr + v : q + v); x[i] = syn_fm1(x[i], v); }
            } else for (; i < n; i++) { v = syn_fm1(v, nsr); x[i] = syn_fm1(x[i], v); }
            break;
        default: return;                                                        /* 0 or out of range: as it is */
        }
        ls_set_w(ls, env + 0x24u, syn_w(v));
        return;
    }
    if (ph == 6u) {                                                             /* 0x25A8: release */
        const int32_t m = (int16_t)(ls_w(ls, env + 0x18u) >> 16);
        const float rr = eng_lf(ls, env + 0x1Cu), nrr = -rr;
        v = eng_lf(ls, env + 0x24u);
        if (m == -1 || m == 1) {                                                /* 0x2930 */
            if (0.0f > nrr) for (; i < n; i++) { v = eng_max0(nrr + v); x[i] = syn_fm1(x[i], v); }
            else for (; i < n; i++) { v = eng_min1(nrr + v); x[i] = syn_fm1(x[i], v); }
        } else if (m == -2 || m == 2) {                                         /* 0x29E8 */
            if (nrr > 0.0f) {
                const float q = syn_fm1(nrr, 0.25f);
                for (; i < n; i++) { v = eng_min1(0.75f > v ? nrr + v : q + v); x[i] = syn_fm1(x[i], v); }
            } else for (; i < n; i++) { v = syn_fm1(v, rr); x[i] = syn_fm1(x[i], v); }
        } else return;
        ls_set_w(ls, env + 0x24u, syn_w(v));                                   /* 0x2CE8 */
        if (0x1p-15f > v) { ls_set_w(ls, env + 0x24u, 0); ls_set_w(ls, env + 0x20u, 0); }
    }
}

/* 0x1D90 for a block's volume ramp whose state is at st (+0 the value, +4 a byte: the value negated, +8 the mode,
 * 5 a sweep): a fixed volume is n times the value (its sign flipped if the byte is set), what the lifted loops
 * 0x1DE8 / 0x1E28 store, and nothing else is written; a sweep runs the lifted 0x1D90 into LS lsout. Into r. */
static void eng_ramp(spu_context* c, uint32_t st, uint32_t n, uint32_t lsout, uint32_t ret, uint32_t sp, float* r)
{
    const uint8_t* const ls = c->ls;
    if (ls_w(ls, st + 8u) != 5u) {
        uint32_t w = ls_w(ls, st);
        if (ls[(st + 4u) & SPU_LS_MASK]) w ^= 0x80000000u;
        const float f = syn_f(w);
        for (uint32_t i = 0; i < n; i++) r[i] = f;
        return;
    }
    c->gpr[1]._u32[0] = sp;
    eng_call(c, 0x1D90, ret, st, n, lsout, 0);
    for (uint32_t i = 0; i < n; i++) r[i] = syn_f(ls_w(ls, lsout + 4u * i));
}

typedef struct { float s[64][4]; } eng_sums;
static uint8_t s_eng_quiet[4][32];   /* the round's quiet voices (blocks 0-3) */   /* a sample: first sum's lanes 0, 1, second sum's lanes 0, 1 */

/* 0x6230 for block B, n samples, into S. 1: something was added to S. */
static int eng_block(spu_context* c, uint32_t B, uint32_t n, eng_sums* S, uint32_t sp, float (*ramp)[64])
{
    uint8_t* const ls = c->ls;
    const int tm = eng_time_on() >= 2;   /* (2: the per-voice split, three clock reads a voice) */
    uint64_t t = tm ? eng_now() : 0, t2;
    eng_ramp(c, B + 13200u, n, B + 21440u, 0x6288, sp, ramp[0]);
    eng_ramp(c, B + 13220u, n, B + 21696u, 0x62A0, sp, ramp[1]);
    if (tm) { t2 = eng_now(); s_et[ET_RAMP] += t2 - t; t = t2; }
    int any = 0;
    uint8_t* const qblk = s_eng_quiet[(B - ls_w(ls, 0x1F8D0u)) / 21968u & 3u];
    for (uint32_t v = 0; v < 32u; v++) {
        /* a voice found quiet in this round's first chunk is skipped before anything of it is read: it cannot be
         * keyed on (phase 2) during the round, and its active byte is already as the chunk left it */
        if (qblk[v]) { s_eng_skipped++; continue; }
        const uint32_t env = B + 11792u + 40u * v, V = B + 5136u + 208u * v, buf = B + 13248u + 256u * v;
        if (ls_w(ls, env + 0x20u) == 2u) {
            c->gpr[1]._u32[0] = sp;
            eng_call(c, 0x0D00, 0x6488, V, 0, 0, 0);
            s_eng_keyon++;
        }
        /* a quiet voice stays so for the round: nothing but the engine runs until its end, and the engine leaves
         * a quiet voice as it is (the active byte of a phase 0 aside, which keeps it quiet) */
        uint8_t* const qc = &qblk[v];
        const int quiet = (*qc = (uint8_t)eng_voice_quiet(c, B, v));
        if (quiet) {
            if (ls_w(ls, env + 0x20u) == 0u) ls[(V + 0xC7u) & SPU_LS_MASK] = 0;
            s_eng_skipped++;
            continue;
        }
        s_eng_voices++;
        if (tm) t = eng_now();
        /* the registers 6230's loop holds at the calls, for the native blocks inside that read them */
        c->gpr[80] = spu_il((int32_t)v); c->gpr[82] = spu_il((int32_t)n);
        for (int k = 0; k < 4; k++) {
            c->gpr[83]._u32[k] = B; c->gpr[84]._u32[k] = buf; c->gpr[85]._u32[k] = env + 32u;
            c->gpr[81]._u32[k] = V + 199u; c->gpr[86]._u32[k] = B + 16u * v;
        }
        static float vout[64];
        static int vr = -1;
        PS3_KNOB(vr, ps3_env_int("SPU_SYN_ENGINE_VOICE", 1));
        if (!vr || n > 64u || !eng_voice_render(c, V, n, ls_w(ls, B + 13072u + 4u * v), vout)) {
            c->gpr[1]._u32[0] = sp;
            eng_call(c, 0x0D88, 0x634C, V, n, buf, ls_w(ls, B + 13072u + 4u * v));
            for (uint32_t i = 0; i < n && i < 64u; i++) vout[i] = syn_f(ls_w(ls, buf + 4u * i));
        }
        if (tm) { t2 = eng_now(); s_et[ET_ENV] -= t2; }
        static int er = -1;
        PS3_KNOB(er, ps3_env_int("SPU_SYN_ENGINE_ENV", 1));
        if (er && n <= 64u) eng_env(ls, env, n, vout);
        else {
            for (uint32_t i = 0; i < n && i < 64u; i++) ls_set_w(ls, buf + 4u * i, syn_w(vout[i]));
            c->gpr[1]._u32[0] = sp;
            eng_call(c, 0x2520, 0x6378, env, n, buf, 0);
            for (uint32_t i = 0; i < n && i < 64u; i++) vout[i] = syn_f(ls_w(ls, buf + 4u * i));
        }
        if (ls_w(ls, env + 0x20u) == 0u) ls[(V + 0xC7u) & SPU_LS_MASK] = 0;
        if (tm) { t2 = eng_now(); s_et[ET_ENV] += t2; s_et[ET_VOICE] += t2 - t; t = t2; }
        const float g[4] = { syn_f(ls_w(ls, B + 0x800u + 16u * v)), syn_f(ls_w(ls, B + 0x804u + 16u * v)),
                             syn_f(ls_w(ls, B + 0xA00u + 16u * v)), syn_f(ls_w(ls, B + 0xA04u + 16u * v)) };
        if (g[0] == 0.0f && g[1] == 0.0f && g[2] == 0.0f && g[3] == 0.0f) continue;
#if defined(__aarch64__)
        {   /* syn_fma1 four lanes at once: a fused multiply-add, a lane whose gain is 0 kept as it is */
            const float32x4_t vg = vld1q_f32(g);
            const uint32x4_t gz = vceqzq_f32(vg);
            for (uint32_t i = 0; i < n; i++) {
                const float s = vout[i];
                if (s == 0.0f) continue;
                const float32x4_t a = vld1q_f32(S->s[i]);
                vst1q_f32(S->s[i], vbslq_f32(gz, a, vfmaq_n_f32(a, vg, s)));
            }
        }
#else
        for (uint32_t i = 0; i < n; i++) {
            const float s = vout[i];
            if (s == 0.0f) continue;
            for (int k = 0; k < 4; k++) S->s[i][k] = syn_fma1(s, g[k], S->s[i][k]);
        }
#endif
        any = 1;
    }
    return any;
}

/* The loop 0x7F50-0x7F98: 1 when done (the registers as the loop leaves them), 0 to let the lifted loop run. */
static int eng_cmp_block(spu_context* e, spu_context* l, uint32_t B0, uint32_t k, uint32_t chunk, const uint8_t* quiet,
                         uint32_t sp0);
static int eng_render(spu_context* c, spu_context* chk)
{
    uint8_t* const ls = c->ls;
    const uint32_t n_all = c->gpr[107]._u32[0], B0 = ls_w(ls, 0x1F8D0u), sp0 = c->gpr[1]._u32[0];
    if ((B0 & 0xFu) || B0 + 4u * 21968u + 0x100u > SPU_LS_SIZE || (sp0 & 0xFu) || sp0 < 0x1000u) return 0;
    /* SYN_REVERB=0 (spu_hook_synth_voice's): the effect's bytes cleared; with it on, the lifted loop */
    {
        static int rv = -1;
        PS3_KNOB(rv, ps3_env_int("SYN_REVERB", 0));
        for (uint32_t k = 0; k < 2u; k++) {
            uint8_t* f = &ls[(B0 + 21968u * k + 0x55C0u) & SPU_LS_MASK];
            if (*f) { if (rv) return 0; *f = 0; }
        }
    }
    const uint64_t t_r = eng_time_on() ? eng_now() : 0;
    const u128 save[9] = { c->gpr[80], c->gpr[81], c->gpr[82], c->gpr[83], c->gpr[84], c->gpr[85], c->gpr[86],
                           c->gpr[87], c->gpr[88] };
    const uint32_t sp = sp0 - 176u - 160u;   /* 0x6858's frame, then 0x6230's */
    uint32_t done = 0, out = 0x25180u;
    memset(s_eng_quiet, 0, sizeof s_eng_quiet);
    static eng_sums S[4];
    static float R[4][2][64];   /* the blocks' ramps */
    while ((int32_t)(n_all - done) > 63) {
        const uint32_t n = 64u;
        int used[4];
        for (uint32_t k = 0; k < 4u; k++) {
            memset(&S[k], 0, sizeof S[k]);
            uint8_t quiet[32];
            if (chk) for (uint32_t v = 0; v < 32u; v++) quiet[v] = (uint8_t)eng_voice_quiet(chk, B0 + 21968u * k, v);
            const uint64_t tb = eng_time_on() >= 2 ? eng_now() : 0;
            used[k] = eng_block(c, B0 + 21968u * k, n, &S[k], sp, R[k]);
            if (tb) s_et[ET_BLOCK] += eng_now() - tb;
            if (chk) {
                chk->gpr[1]._u32[0] = sp + 160u;
                eng_call(chk, 0x6230, 0x68C0, B0 + 21968u * k, n, 0, 0);
                if (eng_cmp_block(c, chk, B0, k, done / 64u, quiet, sp0)) chk = NULL;
            }
        }
        for (uint32_t k = 1; k < 4u; k++)
            if (used[k])
                for (uint32_t i = 0; i < n; i++)
                    for (int l = 0; l < 4; l++) S[0].s[i][l] = S[0].s[i][l] + S[k].s[i][l];
        for (uint32_t i = 0; i < n; i++) {
            const float r[4] = { R[0][0][i], R[0][1][i], R[1][0][i], R[1][1][i] };
            for (int l = 0; l < 4; l++) ls_set_w(ls, out + 16u * i + 4u * l, syn_w(syn_fm1(S[0].s[i][l], r[l])));
        }
        done += n; out += 1024u;
    }
    for (int k = 0; k < 9; k++) c->gpr[80 + k] = save[k];
    /* what the loop leaves: r80 the output's end, r81 the samples done, r82 1024, r83 0x25180, r92 n - done */
    c->gpr[80] = spu_il(0); for (int k = 0; k < 4; k++) c->gpr[80]._u32[k] = 0x25180u + 1024u * (done / 64u);
    c->gpr[81] = spu_il((int32_t)done);
    c->gpr[82] = spu_il(1024);
    c->gpr[83] = spu_ila(0x25180);
    c->gpr[92] = spu_il((int32_t)(n_all - done));
    c->gpr[1]._u32[0] = sp0;
    c->gpr[0] = spu_link(done ? 0x7F90u : 0x7F50u);
    s_eng_rounds++;
    if (t_r) { s_et[ET_RENDER] += eng_now() - t_r; eng_time_report(); }
    return 1;
}

static unsigned long long s_chk_n, s_chk_bad;

/* After block k of a chunk: the engine's context e against the lifted 0x6230's l, all of LS but the stack, the
 * sums and the voices' buffers. 1 on a mismatch (reported, the engine off from now on). */
static int eng_cmp_block(spu_context* e, spu_context* l, uint32_t B0, uint32_t k, uint32_t chunk, const uint8_t* quiet,
                         uint32_t sp0)
{
    long first = -1;
    for (uint32_t a = 0; a < SPU_LS_SIZE && first < 0; a += 4u) {
        if (a >= sp0 - 0x1000u && a < sp0 + 0x100u) continue;       /* the stack */
        if (a >= 0x25180u && a < 0x27180u) continue;                 /* the output: the engine's alone here */
        int scratch = 0;
        for (uint32_t b = 0; b < 4u && !scratch; b++) {
            const uint32_t B = B0 + 21968u * b;
            if ((a >= B + 0xC00u && a < B + 0x1400u) || (a >= B + 13248u && a < B + 21952u)) scratch = 1;
        }
        if (scratch) continue;
        if (memcmp(e->ls + a, l->ls + a, 4)) first = (long)a;
    }
    if (first < 0) return 0;
    s_chk_bad++;
    s_eng_bad = 1;
    const uint32_t a = (uint32_t)first, rel = a - B0, kb = rel / 21968u, o = rel % 21968u;
    fprintf(stderr, "[spu-synth] engine MISMATCH after block %u of chunk %u at LS 0x%05X (B0=0x%05X, block %u + %u",
            k, chunk, a, B0, kb, o);
    int vv = -1;
    if (o >= 5136u && o < 5136u + 32u * 208u) { vv = (int)((o - 5136u) / 208u); fprintf(stderr, ", resampler of voice %d + 0x%X", vv, (o - 5136u) % 208u); }
    if (o >= 11792u && o < 11792u + 32u * 40u) { vv = (int)((o - 11792u) / 40u); fprintf(stderr, ", envelope of voice %d + 0x%X", vv, (o - 11792u) % 40u); }
    fprintf(stderr, "): engine %08X, lifted %08X; the engine off\n", ls_w(e->ls, a), ls_w(l->ls, a));
    if (vv >= 0) {
        const uint32_t B = B0 + 21968u * kb, env = B + 11792u + 40u * (uint32_t)vv, V = B + 5136u + 208u * (uint32_t)vv;
        fprintf(stderr, "[spu-synth]   voice %d: the engine found it quiet: %u\n", vv, kb == k ? quiet[vv] : 255u);
        for (uint32_t q = env & ~15u; q < env + 48u; q += 16u)
            fprintf(stderr, "[spu-synth]   env %05X: engine %08X %08X %08X %08X lifted %08X %08X %08X %08X\n", q,
                    ls_w(e->ls, q), ls_w(e->ls, q + 4), ls_w(e->ls, q + 8), ls_w(e->ls, q + 12),
                    ls_w(l->ls, q), ls_w(l->ls, q + 4), ls_w(l->ls, q + 8), ls_w(l->ls, q + 12));
        for (uint32_t q = V; q < V + 208u; q += 16u)
            fprintf(stderr, "[spu-synth]   res %05X: engine %08X %08X %08X %08X lifted %08X %08X %08X %08X\n", q,
                    ls_w(e->ls, q), ls_w(e->ls, q + 4), ls_w(e->ls, q + 8), ls_w(e->ls, q + 12),
                    ls_w(l->ls, q), ls_w(l->ls, q + 4), ls_w(l->ls, q + 8), ls_w(l->ls, q + 12));
    }
    return 1;
}

/* SPU_SYN_ENGINE=2: each block's 0x6230 also run lifted on a copy, compared after it. */
static int eng_check(spu_context* ctx)
{
    spu_context* c = (spu_context*)malloc(sizeof *c);
    if (!c) return eng_render(ctx, NULL);
    memcpy(c, ctx, sizeof *c);
    c->ls = c->ls_store;
    /* and a second copy for the whole lifted loop: its output against the engine's */
    spu_context* d = (spu_context*)malloc(sizeof *d);
    if (d) { memcpy(d, ctx, sizeof *d); d->ls = d->ls_store; }
    const uint32_t B0 = ls_w(ctx->ls, 0x1F8D0u), sp0 = ctx->gpr[1]._u32[0], n_all = ctx->gpr[107]._u32[0];
    const unsigned long long bad0 = s_chk_bad;
    const int r = eng_render(ctx, c);
    if (r && d && s_chk_bad == bad0) {
        uint32_t done = 0, out = 0x25180u;
        while ((int32_t)(n_all - done) > 63) {
            done += 64u;
            d->gpr[1]._u32[0] = sp0;
            eng_call(d, 0x6858, 0x7F90, B0, 64u, out, 0);
            out += 1024u;
        }
        for (uint32_t a = 0x25180u; a < out; a += 4u)
            if (memcmp(ctx->ls + a, d->ls + a, 4)) {
                s_chk_bad++;
                s_eng_bad = 1;
                fprintf(stderr, "[spu-synth] engine MISMATCH in the output at LS 0x%05X (sample %u lane %u): engine "
                        "%08X, lifted %08X; the engine off\n", a, (a - 0x25180u) / 16u, (a & 15u) / 4u,
                        ls_w(ctx->ls, a), ls_w(d->ls, a));
                break;
            }
    }
    free(d);
    s_chk_n++;
    if (s_chk_n == 1 || (s_chk_n & (s_chk_n - 1)) == 0 || s_chk_bad != bad0)
        fprintf(stderr, "[spu-synth] engine: %llu checked, %llu mismatches; %llu rounds, %llu voices rendered, %llu "
                "skipped, %llu key-ons\n", s_chk_n, s_chk_bad, s_eng_rounds, s_eng_voices, s_eng_skipped, s_eng_keyon);
    free(c);
    return r;
}

int spu_hook_synth_render(spu_context* ctx)
{
    const int m = eng_mode();
    if (!m || s_eng_bad || syn_slow(ctx)) return 0;
    if (m == 2) {
        static unsigned tick;
        if (++tick % syn_every() == 0) return eng_check(ctx);
    }
    return eng_render(ctx, NULL);
}

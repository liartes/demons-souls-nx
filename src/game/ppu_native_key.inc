/* ppu_native_key.inc (in ppu_native.cpp, after ppu_native_mopp.inc) -- func_0131D570 (r3 a position, r4 a quaternion, r6 a
 * body, f1 = 1 / the time step): the velocities that bring a body there in one step, Havok's hard key frame, for each of the
 * characters' bodies on ChrInsManThread; 0.45 ms an image at the Palace (k47), 0.21 of them in acosf (func_0152B7A8).
 *
 * body: +8 its world, +0xB8 its island, +0xD0 its motion: [motion] the table of its methods, +0x80 (body +0x150) its turn,
 * +0x60 its centre of mass in the world, +0x90 that centre in the body; the methods at +0x44 and +0x48 put the vector r4 at
 * motion +0xD0 and +0xE0, the two velocities. Each is preceded by the call that wakes the body, func_011A8308, which
 * returns at once when the island is awake or the body never sleeps: looked at here first.
 *
 * Same operations in the same order as the lift, vmaddfp fused: same bits (tools/ez_banc/neon.py key, on a PC). */
#if defined(__aarch64__) || defined(NAT_NEON_PC)

/* The constants, as the EBOOT has them: looked at once a TOC. */
static int key_ok(ppu_context* ctx)
{
    static uint32_t good;
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    if (__builtin_expect(__atomic_load_n(&good, __ATOMIC_RELAXED) == toc, 1)) return 1;
    static const struct { uint16_t off; uint32_t w[4]; } vec[] = {
        { 0x16F8, { 0x04050607u, 0x08090A0Bu, 0x00010203u, 0x0C0D0E0Fu } },     /* y z x w */
        { 0x16FC, { 0x08090A0Bu, 0x00010203u, 0x04050607u, 0x0C0D0E0Fu } },     /* z x y w */
        { 0x1700, { 0, 0, 0, 0xFFFFFFFFu } },
        { 0x16E0, { 0xBF000000u, 0xBF000000u, 0xBF000000u, 0xBF000000u } },
        { 0x16D8, { 0x3F000000u, 0x3F000000u, 0x3F000000u, 0x3F000000u } },
        { 0x16DC, { 0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u } },
    };
    static const struct { uint16_t off; uint32_t w; } one[] = {
        { 0x16BC, 0x3F800000u }, { 0x16D0, 0 }, { 0x16F4, 0x40C90FDBu }, { 0x306C, 0x3F3504F3u }, { 0x3070, 0x3F800000u } };
    /* acosf's square root and arc tangent, under the game's own TOC */
    static const struct { uint16_t off; uint32_t w; } low[] = {
        { 0x6F18, 0x3F35D97Fu }, { 0x6F1C, 0xBDCC5437u }, { 0x6F14, 0x3EC5F06Fu }, { 0x6F10, 0x3E800000u }, { 0x6EA8, 0x3E8930A3u },
        { 0x6EA4, 0x3FDDB3D7u }, { 0x6EA0, 0x3F800000u }, { 0x6E98, 0x3F03D56Au }, { 0x6E94, 0x3DA9942Bu }, { 0x6E90, 0x3F592AB8u } };
    for (const auto& v : vec) {
        const uint32_t p = g32(toc + v.off) & ~0xFu;
        for (uint32_t k = 0; k < 4; k++) if (g32(p + 4u * k) != v.w[k]) return 0;
    }
    for (const auto& o : one) if (g32(toc + o.off) != o.w) return 0;
    if (g32(g32(toc + 0x16F0) + 0x18) != 0x34000000u) return 0;
    const uint32_t t2 = toc - 0x20000u + 0x1494u, tab = g32(t2 - 0x6E8C);
    for (const auto& o : low) if (g32(t2 - o.off) != o.w) return 0;
    if (g32(g32(t2 - 0x6E9C)) != 0x39800000u) return 0;
    if (g32(tab) || g32(tab + 4) != 0x3F060A92u || g32(tab + 8) != 0x3FC90FDBu || g32(tab + 12) != 0x3F860A92u) return 0;
    __atomic_store_n(&good, toc, __ATOMIC_RELAXED);
    return 1;
}

static inline double key_s(double r) { return (double)(float)r; }

/* func_00950178, sqrtf, of a normal positive number: the root of its mantissa by a parabola and two of Newton's steps */
static inline double key_sqrt(double x)
{
    uint32_t b; float f = (float)x; memcpy(&b, &f, 4);
    int e = (int)(b >> 23) - 126;
    b = (b & 0x007FFFFFu) | 0x3F000000u; memcpy(&f, &b, 4);
    double m = f;
    if (e & 1) { m = m + m; e--; }
    double y = key_s(fma(m, (double)-0x1.98a86ep-4f, (double)0x1.6bb2fep-1f));
    y = key_s(fma(m, y, (double)0x1.8be0dep-2f));
    y = key_s(y + key_s(m / y));
    y = key_s(fma(y, 0.25, key_s(m / y)));
    f = (float)y; memcpy(&b, &f, 4); b += (uint32_t)(e / 2) << 23; memcpy(&f, &b, 4);
    return f;
}

/* func_0152B7A8, acosf, of a number of [0, 1): the arc tangent (func_00950950) of x / sqrt(1 - x^2) or of its inverse */
static inline double key_acos(double x)
{
    static const float at[4] = { 0.0f, 0x1.0c1524p-1f, 0x1.921fb6p+0f, 0x1.0c1524p+0f };
    uint32_t k; double y = key_s(1.0 - x);
    if (x <= (double)0x1.6a09e6p-1f) { y = key_s(x / key_sqrt(key_s(y * key_s(x + 1.0)))); k = 2; }
    else { y = key_s(key_sqrt(key_s(fma(x, y, y))) / x); k = 0; }
    if (y > (double)0x1.126146p-2f) {
        const double d = key_s(y + (double)0x1.bb67aep+0f);
        y = key_s(key_s(fma(y, (double)0x1.bb67aep+0f, -1.0)) / d); k |= 1;
    }
    if (y > 0x1p-12 || y < -0x1p-12) {
        const double t = key_s(y * y);
        const double n = key_s(fma(key_s(y * t), (double)0x1.07aad4p-1f, y));
        y = key_s(n / key_s(fma(t, key_s(fma(t, (double)0x1.532856p-4f, (double)0x1.b25570p-1f)), 1.0)));
    }
    if (k & 2) y = -y;
    return key_s(y + (double)at[k]);
}

static inline float32x4_t key_perm(float32x4_t v, const uint8x16_t p) { return vreinterpretq_f32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(v), p)); }
/* 1 / sqrt(s) and one of Newton's steps, as vrsqrtefp here gives the whole of the first */
static inline float key_rsqrt(float s)
{
    const float e = 1.0f / sqrtf(s), n = s * (e * e + 0.0f), h = e * 0.5f + 0.0f;
    return fmaf(1.0f - n, h, e);
}
static inline void key_wake(ppu_context* ctx, uint32_t body)
{
    const uint32_t island = g32(body + 0xB8);
    if (island && (g32(island + 0x24) >> 12 & 3)) return;
    if (vm_base[body + 0xD8] == 7 || !g32(body + 8)) return;
    ctx->gpr[3] = body; func_011A8308(ctx); DRAIN_TRAMPOLINE(ctx);
}

NATIVE(0131D570)
{
    const uint32_t pos = (uint32_t)ctx->gpr[3], turn = (uint32_t)ctx->gpr[4], body = (uint32_t)ctx->gpr[6];
    const double rate = ctx->fpr[1];
    if (rate != rate || !key_ok(ctx)) return 0;
    const uint32_t vt = g32(body + 0xD0);
    if (g32(g32(vt + 0x44)) != 0x011B38F0u || g32(g32(vt + 0x48)) != 0x011B3900u) return 0;    /* another kind of motion */
    NAT_GATE(0131D570);
    static const uint8_t yzxw[16] = { 4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3, 12, 13, 14, 15 }, zxyw[16] = { 8, 9, 10, 11, 0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 14, 15 };
    const uint8x16_t P = vld1q_u8(yzxw), Q = vld1q_u8(zxyw);
    const float32x4_t z = vdupq_n_f32(0.0f);
    {   /* where the centre of mass goes, less where it is */
        const float32x4_t q = gv(turn), c = gv(body + 0x160u);
        const float w = vgetq_lane_f32(q, 3);
        const float32x4_t p = vfmaq_f32(z, q, c);
        const float dot = (vgetq_lane_f32(p, 0) + vgetq_lane_f32(p, 2)) + vgetq_lane_f32(p, 1);
        const float32x4_t x = vsubq_f32(vfmaq_f32(z, key_perm(q, P), key_perm(c, Q)), vmulq_f32(key_perm(q, Q), key_perm(c, P)));
        float32x4_t v = vfmaq_f32(vfmaq_f32(z, c, vdupq_n_f32(fmaf(w, w, -0.5f))), q, vdupq_n_f32(dot));
        v = vfmaq_f32(v, vdupq_n_f32(w), x);
        v = vaddq_f32(v, v);
        v = vsubq_f32(vaddq_f32(v, gv(pos)), gv(body + 0x130u));
        v = vfmaq_f32(z, v, vdupq_n_f32((float)rate));
        if (!t_chk) key_wake(ctx, body);
        pv(body + 0x1A0u, v);
    }
    float32x4_t v = z;
    {   /* the turn from the body's own to the one asked for, as an axis times an angle */
        const float32x4_t q = gv(turn), r = gv(body + 0x150u);
        const float32x4_t p = vfmaq_f32(z, q, r);
        const float32x4_t x = vsubq_f32(vfmaq_f32(z, key_perm(r, P), key_perm(q, Q)), vmulq_f32(key_perm(r, Q), key_perm(q, P)));
        float32x4_t d = vfmaq_f32(vsubq_f32(x, vmulq_f32(r, vdupq_n_f32(vgetq_lane_f32(q, 3)))), q, vdupq_n_f32(vgetq_lane_f32(r, 3)));
        d = vsetq_lane_f32((vgetq_lane_f32(p, 0) + vgetq_lane_f32(p, 2)) + (vgetq_lane_f32(p, 1) + vgetq_lane_f32(p, 3)), d, 3);
        float32x4_t s = vfmaq_f32(z, d, d);
        const float s4 = (vgetq_lane_f32(s, 0) + vgetq_lane_f32(s, 2)) + (vgetq_lane_f32(s, 1) + vgetq_lane_f32(s, 3));
        d = vfmaq_f32(z, d, vdupq_n_f32(s4 == 0.0f ? 0.0f : key_rsqrt(s4)));
        s = vfmaq_f32(z, d, d);
        const float s3 = (vgetq_lane_f32(s, 0) + vgetq_lane_f32(s, 2)) + vgetq_lane_f32(s, 1), over = s3 == 0.0f ? 0.0f : key_rsqrt(s3);
        if (s3 * over + 0.0f > 0x1p-23f) {
            const float w = vgetq_lane_f32(d, 3), a = fabsf(w);
            const double half = a < 1.0f ? key_acos((double)a) : 0.0;
            const double angle = a < 1.0f ? key_s(half + half) : a > 0.0f ? 0.0 : (double)0x1.921fb6p+2f;
            v = vfmaq_f32(z, d, vdupq_n_f32(over));
            if (w < 0.0f) v = vsubq_f32(z, v);
            v = vfmaq_f32(z, v, vdupq_n_f32((float)(rate * angle)));
        }
    }
    if (!t_chk) key_wake(ctx, body);
    pv(body + 0x1B0u, v);
    NAT_DONE();
}
#endif

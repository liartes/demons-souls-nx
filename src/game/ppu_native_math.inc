/* ppu_native_math.inc (in ppu_native.cpp) -- the engine's small math, called by every thread of the critical path
 * (ChrInsManThread most: 0.8 ms an image at the Palace, 1.2 in all, profile k37): products of 3x3 matrices, a
 * quaternion to its matrix, a position / rotation / scale to a matrix, an axis and an angle to a quaternion, sine and
 * cosine, a matrix to its quaternion. All leaves, or trees of one another, followed here in one piece; same operations in the
 * same order as the lift (vmaddfp fused, vnmsubfp a product then a difference), so the same bits. No caller reads a
 * volatile register after them (tools/native_abi.py). */
#if defined(__aarch64__)

/* The constants these read through the TOC, as the EBOOT has them: they are the code's own data, never written. Looked
 * at once a TOC, so that another build of the game goes to the lift. */
static int nat_math_ok(ppu_context* ctx)
{
    static uint32_t good;   /* the TOC they were found under */
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    if (__builtin_expect(__atomic_load_n(&good, __ATOMIC_RELAXED) == toc, 1)) return 1;
    static const struct { uint16_t off, add; uint32_t w[4]; } vec[] = {
        { 0x3650, 0,    { 0x04050607u, 0x08090A0Bu, 0x00010203u, 0x0C0D0E0Fu } },   /* y z x w */
        { 0x364C, 0,    { 0x08090A0Bu, 0x00010203u, 0x04050607u, 0x0C0D0E0Fu } },   /* z x y w */
        { 0x3648, 0,    { 0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u } },
        { 0x3644, 0x80, { 0xFFFFFFFFu, 0, 0, 0 } },
        { 0x3644, 0x20, { 0, 0, 0xFFFFFFFFu, 0 } },
        { 0x361C, 0,    { 0, 0, 0, 0xFFFFFFFFu } },
        { 0x3618, 0,    { 0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u } },
    };
    static const struct { uint16_t off; uint32_t w; } one[] = {
        { 0x35DC, 0 }, { 0x35E8, 0x3F800000u }, { 0x35E4, 0x3F000000u }, { 0x350C, 0x3FA2F983u }, { 0x3508, 0x3F800000u },
        { 0x3504, 0xB9A71AEDu }, { 0x3500, 0x3C81D732u }, { 0x34FC, 0x3E9DE9C6u }, { 0x34F8, 0x3F7FFFFFu },
        { 0x34F4, 0xB816C97Du }, { 0x34F0, 0x3B232F49u }, { 0x34EC, 0x3DA55DDDu }, { 0x34E8, 0x3F490FDBu },
    };
    for (const auto& v : vec) {
        const uint32_t p = (g32(toc - v.off) + v.add) & ~0xFu;
        for (uint32_t k = 0; k < 4; k++) if (g32(p + 4u * k) != v.w[k]) return 0;
    }
    for (const auto& o : one) if (g32(toc - o.off) != o.w) return 0;
    __atomic_store_n(&good, toc, __ATOMIC_RELAXED);
    return 1;
}

struct nat_m3 { float32x4_t r0, r1, r2; };

/* out[j] = a0 b[j].x + a1 b[j].y + a2 b[j].z */
static inline nat_m3 nat_mul33(const nat_m3& a, const nat_m3& b)
{
    const float32x4_t z = vdupq_n_f32(0.0f);
    nat_m3 o;
    o.r0 = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(z, a.r0, b.r0, 0), a.r1, b.r0, 1), a.r2, b.r0, 2);
    o.r1 = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(z, a.r0, b.r1, 0), a.r1, b.r1, 1), a.r2, b.r1, 2);
    o.r2 = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(z, a.r0, b.r2, 0), a.r1, b.r2, 1), a.r2, b.r2, 2);
    return o;
}
static inline float32x4_t nat_yzxw(float32x4_t v)
{
    static const uint8_t t[16] = { 4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3, 12, 13, 14, 15 };
    return vreinterpretq_f32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(v), vld1q_u8(t)));
}
static inline float32x4_t nat_zxyw(float32x4_t v)
{
    static const uint8_t t[16] = { 8, 9, 10, 11, 0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 14, 15 };
    return vreinterpretq_f32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(v), vld1q_u8(t)));
}
static inline nat_m3 nat_quat33(float32x4_t q)
{
    const float32x4_t z = vdupq_n_f32(0.0f), t = vaddq_f32(q, q);
    const float32x4_t qa = nat_yzxw(q), qb = nat_zxyw(q), ta = nat_yzxw(t), tb = nat_zxyw(t);
    const float32x4_t w = vdupq_laneq_f32(q, 3);
    const float32x4_t e = vsubq_f32(vfmaq_f32(z, qa, t), vmulq_f32(tb, w));                      /* v8 */
    const float32x4_t d = vsubq_f32(vsubq_f32(vdupq_n_f32(1.0f), vmulq_f32(qa, ta)), vmulq_f32(qb, tb));   /* v13 */
    const float32x4_t f = vfmaq_f32(vfmaq_f32(z, ta, w), qb, t);                                  /* v1 */
    static const uint32_t mx[4] = { ~0u, 0, 0, 0 }, mz[4] = { 0, 0, ~0u, 0 };
    const uint32x4_t m1 = vld1q_u32(mx), m2 = vld1q_u32(mz);
    nat_m3 o;
    o.r1 = vbslq_f32(m2, f, vbslq_f32(m1, e, d));
    o.r2 = vbslq_f32(m2, d, vbslq_f32(m1, f, e));
    o.r0 = vbslq_f32(m2, e, vbslq_f32(m1, d, f));
    return o;
}
static inline float32x4_t nat_w0(float32x4_t v) { return vsetq_lane_f32(0.0f, v, 3); }

/* func_0109FFB0, func_0109F848 (the same code twice): r3 = r4 x r5, three rows of 16 bytes each. */
static inline int nat_mul33_call(ppu_context* ctx)
{
    const uint32_t d = (uint32_t)ctx->gpr[3], a = (uint32_t)ctx->gpr[4], b = (uint32_t)ctx->gpr[5];
    const nat_m3 o = nat_mul33({ gv(a), gv(a + 16u), gv(a + 32u) }, { gv(b), gv(b + 16u), gv(b + 32u) });
    pv(d + 32u, o.r2); pv(d + 16u, o.r1); pv(d, o.r0);
    NAT_DONE();
}
NATIVE(0109FFB0) { NAT_GATE(0109FFB0); return nat_mul33_call(ctx); }
NATIVE(0109F848) { NAT_GATE(0109F848); return nat_mul33_call(ctx); }

/* func_010A0610: r3 = the 3x3 matrix of the quaternion r4. */
NATIVE(010A0610)
{
    if (!nat_math_ok(ctx)) return 0;
    NAT_GATE(010A0610);
    const uint32_t d = (uint32_t)ctx->gpr[3];
    const nat_m3 o = nat_quat33(gv((uint32_t)ctx->gpr[4]));
    pv(d, o.r0); pv(d + 32u, o.r2); pv(d + 16u, o.r1);
    NAT_DONE();
}

/* func_010A0CC8: r4 = the 4x4 matrix of the transform r3 (three rows and a position): the fourth column 0 0 0 1. Then the port's
 * hook (des_body_xform: a moving body's matrix between two physics steps), with r3 and r4 where the game has them. */
extern "C" void des_body_xform(ppu_context* ctx, uint32_t addr);
NATIVE(010A0CC8)
{
    if (!nat_math_ok(ctx)) return 0;
    NAT_GATE(010A0CC8);
    const uint32_t s = (uint32_t)ctx->gpr[3], d = (uint32_t)ctx->gpr[4];
    pv(d, nat_w0(gv(s))); pv(d + 16u, nat_w0(gv(s + 16u))); pv(d + 32u, nat_w0(gv(s + 32u)));
    pv(d + 48u, vsetq_lane_f32(1.0f, gv(s + 48u), 3));
    if (!t_chk) {
        ctx->gpr[3] = s + 48u; ctx->gpr[4] = d + 48u;
        des_body_xform(ctx, 0x0109F2C4u);
    } else if (s >= 0x100E0u && (vm_read32(s - 0xE0u) >> 20) == 0x18u && gf(s - 0xE0u + 0x19Cu) > 0.0f)
        t_j_skip = 1;   /* checking: the transform of a moving body, which the hook after the lift rewrites (soulbrandt's des_options.cpp) */
    NAT_DONE();
}

/* func_010A16A0: r4 = the 4x4 matrix of r3: a position, a quaternion, a scale. (The hook of func_010A0CC8 is for a transform inside a
 * body; this one's is on the stack.) */
NATIVE(010A16A0)
{
    if (!nat_math_ok(ctx)) return 0;
    NAT_GATE(010A16A0);
    const uint32_t s = (uint32_t)ctx->gpr[3], d = (uint32_t)ctx->gpr[4];
    const float32x4_t z = vdupq_n_f32(0.0f);
    const nat_m3 r = nat_quat33(gv(s + 16u));
    const nat_m3 k = { vsetq_lane_f32(gf(s + 32u), z, 0), vsetq_lane_f32(gf(s + 36u), z, 1), vsetq_lane_f32(gf(s + 40u), z, 2) };
    const nat_m3 o = nat_mul33(r, k);
    const float32x4_t p = gv(s);
    pv(d, nat_w0(o.r0)); pv(d + 16u, nat_w0(o.r1)); pv(d + 32u, nat_w0(o.r2));
    pv(d + 48u, vsetq_lane_f32(1.0f, p, 3));
    NAT_DONE();
}

/* func_010A5A48 (sine) and func_010A5F40 (cosine), f1 -> f1: x (4 / pi) = n + y, n truncated, y put back the other way for an odd n, then
 * one of two polynomials in y^2 by the octant. */
struct nat_oct { double y; uint32_t n; };
static inline nat_oct nat_octant(double x)
{
    const double k = (double)nat_f32(0x3FA2F983u), v = nat_single(nat_bin(x, k, x * k));
    const int32_t n = (int32_t)nat_f2i32z(v);
    const double f = nat_frsp((double)n);
    double y = nat_single(nat_bin(v, f, v - f));
    if (n & 1) y = nat_single(nat_bin(1.0, y, 1.0 - y));
    return { y, (uint32_t)n };
}
static inline double nat_mul1(double a, double b) { return nat_single(nat_bin(a, b, a * b)); }
static inline double nat_oct_cos(double y)
{
    double f = nat_mul1(y, (double)nat_f32(0xB9A71AEDu));
    f = nat_single(nat_madd(y, f, (double)nat_f32(0x3C81D732u)));
    f = nat_mul1(y, f);
    f = nat_single(nat_madd(y, f, -(double)nat_f32(0x3E9DE9C6u)));
    f = nat_mul1(y, f);
    return nat_single(nat_madd(y, f, (double)nat_f32(0x3F7FFFFFu)));
}
static inline double nat_oct_sin(double y)
{
    double f = nat_mul1(y, (double)nat_f32(0xB816C97Du));
    f = nat_single(nat_madd(y, f, (double)nat_f32(0x3B232F49u)));
    f = nat_mul1(y, f);
    f = nat_single(nat_madd(y, f, -(double)nat_f32(0x3DA55DDDu)));
    f = nat_mul1(y, f);
    f = nat_single(nat_madd(y, f, (double)nat_f32(0x3F490FDBu)));
    return nat_mul1(y, f);
}
static inline double nat_oct_s(const nat_oct& o)
{
    const double r = (o.n + 1u) & 2u ? nat_oct_cos(o.y) : nat_oct_sin(o.y);
    return (o.n & 7u) > 3u ? -r : r;
}
static inline double nat_oct_c(const nat_oct& o)
{
    const double r = (o.n + 1u) & 2u ? nat_oct_sin(o.y) : nat_oct_cos(o.y);
    return ((o.n + 2u) & 7u) > 3u ? -r : r;
}
static inline int nat_negative(double x) { const float f = (float)x; uint32_t b; memcpy(&b, &f, 4); return b >> 31; }

NATIVE(010A5A48)
{
    if (ctx->fpr[1] != ctx->fpr[1] || !nat_math_ok(ctx)) return 0;
    NAT_GATE(010A5A48);
    const double x = ctx->fpr[1];
    const int neg = nat_negative(x);
    const double s = nat_oct_s(nat_octant(neg ? -x : x));
    NAT_RETF1(neg ? -s : s);
}
NATIVE(010A5F40)
{
    if (ctx->fpr[1] != ctx->fpr[1] || !nat_math_ok(ctx)) return 0;
    NAT_GATE(010A5F40);
    const double x = ctx->fpr[1];
    NAT_RETF1(nat_oct_c(nat_octant(nat_negative(x) ? -x : x)));
}

/* func_010A2118: r3 = the quaternion of a turn of f1 around r4 (a unit vector): r4 sin(f1 / 2), and cos(f1 / 2) in its w. */
NATIVE(010A2118)
{
    const uint32_t d = (uint32_t)ctx->gpr[3];
    if ((d & 15u) || ctx->fpr[1] != ctx->fpr[1] || !nat_math_ok(ctx)) return 0;
    NAT_GATE(010A2118);
    const double h = nat_mul1(ctx->fpr[1], 0.5);
    const int neg = nat_negative(h);
    const nat_oct o = nat_octant(neg ? -h : h);
    const double s = nat_oct_s(o), c = nat_oct_c(o);
    const float32x4_t v = vfmaq_n_f32(vdupq_n_f32(0.0f), gv((uint32_t)ctx->gpr[4]), (float)(neg ? -s : s));
    pv(d, vsetq_lane_f32((float)c, v, 3));
    NAT_DONE();
}

/* func_010A31C0: r3 = the quaternion of the 3x3 matrix r4, when its trace is above 0 (the lift does the others). */
NATIVE(010A31C0)
{
    if (!nat_math_ok(ctx)) return 0;
    const uint32_t m = (uint32_t)ctx->gpr[4];
    const float a = gf(m), b = gf(m + 0x14u), c = gf(m + 0x28u);
    const float tr = nofuse(a + b) + c;
    if (!(tr > 0.0f)) return 0;
    NAT_GATE(010A31C0);
    const float r = sqrtf(tr + 1.0f), k = 0.5f / r;
    const float32x4_t d = { nofuse(gf(m + 0x18u) - gf(m + 0x24u)), nofuse(gf(m + 0x20u) - gf(m + 8u)),
                            nofuse(gf(m + 4u) - gf(m + 0x10u)), 0.0f };
    pv((uint32_t)ctx->gpr[3], vsetq_lane_f32(r * 0.5f, vmulq_n_f32(d, k), 3));
    NAT_DONE();
}
#endif

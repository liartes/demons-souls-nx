/* ppu_native_ai.inc -- the enemies' minds (2026-12-24). Included by ppu_native.cpp.
 *
 * Once a second, for each of the game's four teams (func_0067ADD8, func_006E5100), func_006E4B28 takes each member in turn and
 * sorts all the others by their distance to it (std::sort, func_006E2218 and func_006E1898; the compare is func_006E0800:
 * r3 the place, r4 and r5 two members, 1 when r4's is the nearer). Each compare asks both members where they are, by a
 * virtual call, and works both distances out: with Phalanx and its 38 hoplites the main thread took 2 to 14 ms more for that
 * one image of each second (Erista, e_ph_p). Nobody moves during a sort: a member's distance to the place is kept until the
 * place changes or the next func_006E4B28 begins. */
static struct ai_far { uint32_t who, when; float d; } s_ai_far[256];
static uint32_t s_ai_when = 1;
static uint32_t s_ai_from[4];

NATIVE(006E4B28)   /* after the profile */
{
    s_ai_when++;
    return 0;
}

static float ai_far_of(ppu_context* ctx, uint32_t from, uint32_t who, uint32_t mask)
{
    ai_far* const e = &s_ai_far[(who >> 4 ^ who >> 12) & 255u];
    if (__builtin_expect(e->who == who && e->when == s_ai_when, 1)) return e->d;
    ctx->gpr[3] = who;
    func_006A69B0(ctx); DRAIN_TRAMPOLINE(ctx);
    const uint32_t at = (g32((uint32_t)ctx->gpr[3] + 0x10u) + 0x10u) & ~0xFu;
    float v[4];
    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t p = g32(at + 4 * i), q = g32(from + 4 * i), m = g32(mask + 4 * i);
        float a, b; memcpy(&a, &p, 4); memcpy(&b, &q, 4);
        a -= b;
        uint32_t w; memcpy(&w, &a, 4); w &= m; memcpy(&a, &w, 4);
        v[i] = nofuse(a * a);
    }
    const float s = nofuse(nofuse(v[0] + v[2]) + nofuse(v[1] + v[3])), r = nofuse(1.0f / nofuse(sqrtf(s)));
    const float h = nofuse(0.5f - nofuse(nofuse(s * 0.5f) * nofuse(r * r)));   /* (one of Newton's steps, as the lift's) */
    e->d = h == h || r != r ? nofuse(s * nofuse(nofuse(r * h) + r)) : s;
    e->who = who; e->when = s_ai_when;
    return e->d;
}

NATIVE(006E0800)   /* after the profile */
{
    const uint32_t from = (uint32_t)ctx->gpr[3] & ~0xFu, a = (uint32_t)ctx->gpr[4], b = (uint32_t)ctx->gpr[5];
    NAT_GATE(006E0800);
    if (!a) NAT_RET3(0);
    if (!b) NAT_RET3(1);
    if (memcmp(s_ai_from, vm_base + from, 16)) { memcpy(s_ai_from, vm_base + from, 16); s_ai_when++; }
    const uint32_t mask = g32(g32((uint32_t)ctx->gpr[2] - 0x739Cu) - 0x7F98u) & ~0xFu;
    const uint64_t r3 = ctx->gpr[3], lr = ctx->lr;
    const float da = ai_far_of(ctx, from, a, mask), db = ai_far_of(ctx, from, b, mask);
    ctx->gpr[3] = r3; ctx->lr = lr;
    NAT_RET3(da < db ? 1 : 0);
}

/* The awake characters' cold reads, asked for ahead (ppu_native_ahead.inc says how and why). By instruction, on
 * ChrInsManThread with Phalanx and its 38 hoplites (Erista, e_ph_p): 60 % of func_01007268 (0.28 ms an image), 35 % of
 * func_010068C0 (0.21) and 65 % of func_0131D570 (0.25) are waits on a few loads, one after another. */
static inline uint32_t ai_count(uint32_t n) { return n > 96u ? 0u : n; }

/* An animated skeleton's controls ([+0x10], [+0x14] of them): each one's lines, its binding's (+0x28), the animation's. */
static void ai_controls(uint32_t skel)
{
    if (skel < 0x10000u) return;
    const uint32_t at = g32(skel + 0x10u), n = ai_count(g32(skel + 0x14u));
    if (at < 0x10000u) return;
    for (uint32_t i = 0; i < n; i++) { const uint32_t c = g32(at + 4u * i); ahead(c); ahead(c + 0x28u); ahead(c + 0x7Cu); }
    for (uint32_t i = 0; i < n; i++) ahead(ahead_ptr(g32(at + 4u * i) + 0x28u));
    for (uint32_t i = 0; i < n; i++) ahead(ahead_ptr(ahead_ptr(g32(at + 4u * i) + 0x28u)));
}
NATIVE(00FFC738)   /* after the profile */
{
    if (ahead_mode()) ai_controls((uint32_t)ctx->gpr[3]);
    return 0;
}
NATIVE(003CB5D0)   /* after the profile */
{
    if (ahead_mode()) ai_controls(ahead_ptr((uint32_t)ctx->gpr[4] + 0xCu));
    return 0;
}

/* A character's bodies moved to where its bones are (func_0131D570 for each, once the pose is worked out). */
NATIVE(001F04F8)   /* after the profile */
{
    if (!ahead_mode()) return 0;
    const uint32_t o = ahead_ptr((uint32_t)ctx->gpr[3] + 0x1Cu); if (o < 0x10000u) return 0;
    const uint32_t bones = ai_count(ahead_ptr(ahead_ptr(o + 0x2Cu) + 0x10u)), of = g32(o + 0x20u), all = g32(o + 8u);
    if (of < 0x10000u || all < 0x10000u) return 0;
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < bones; i++) {
            const int32_t k = (int32_t)g32(of + 4u * i); if (k < 0 || k > 255) continue;
            const uint32_t b = g32(all + 4u * (uint32_t)k); if (b < 0x10000u) continue;
            if (pass) { const uint32_t isle = g32(b + 0xB8u); if (isle) ahead(isle + 0x24u); continue; }
            ahead(b + 0xB8u); ahead(b + 0x130u); ahead(b + 0x160u); ahead(b + 0x1A0u);
        }
    return 0;
}

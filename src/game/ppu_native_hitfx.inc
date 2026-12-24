/* ppu_native_hitfx.inc -- of many identical sparks on one character, the first ones are enough (2026-12-24).
 *
 * func_002672F0 makes the effect of a hit on a body, one at each point touched, by func_005177F8 (the effect's handle r3, its
 * character r4, its number r5, its place r6). On the bridge past Phalanx, the dragon's fire touches each soldier with many
 * flames, each at many points: 411 times the same effect (201) in 48 images, on some eight soldiers, up to 17 at one place in
 * one image. That makes 763 clusters of particles instead of 47: the particles' SPU program takes 28 ms an image instead of 4,
 * the drawing's three threads 41 more, and the game's three cores are full: 47 images of 60 to 70 ms (Erista). The dragon's
 * next passes touch nobody, and cost nothing.
 *
 * DES_HIT_FX_KEEP=<n> (4 by default, the user's choice of 2026-12-24 on pictures; 0: all of them, as the game does): n of the same effect within 1.5 m in 0.6 s, what the sparks live. For
 * one past that, the handle is left empty, as func_01446048 makes it: what the game itself has for an effect it cannot make.
 * Only this caller's: the others' effects (a spell's missiles, which may start from one place) are never counted. The bridge's
 * first pass, images over 34 ms and refreshes lost (Erista): all 47 and 60, with 8 18 and 14, with 4 14 and 10, with 1 13 and 8. */
enum { HIT_FX_KEEP = 4, HIT_FX_MS = 600 };
NATIVE(005177F8)   /* after the profile */
{
    if ((uint32_t)ctx->lr != 0x002676E0u) return 0;
    static int keep = HIT_FX_KEEP;
    PS3_KNOB(keep, ps3_env_int("DES_HIT_FX_KEEP", HIT_FX_KEEP));
    const uint32_t out = (uint32_t)ctx->gpr[3], id = (uint32_t)ctx->gpr[5], at = (uint32_t)ctx->gpr[6];
    if (keep <= 0 || !out || !at) return 0;
    static struct { uint32_t id; float x, y, z; int64_t ms; } s[64];
    static unsigned next, made, spared;
    static int busy;
    if (__atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) return 0;      /* (another thread is here: this one is made) */
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    const int64_t now = (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000 + 1;
    const float x = gf(at), y = gf(at + 4), z = gf(at + 8);
    int near = 0;
    for (const auto& k : s) {
        if (k.id != id || !k.ms || now - k.ms > HIT_FX_MS) continue;
        const float dx = k.x - x, dy = k.y - y, dz = k.z - z;
        near += dx * dx + dy * dy + dz * dz < 1.5f * 1.5f;
    }
    const int spare = near >= keep;
    if (!spare) { s[next % 64] = { id, x, y, z, now }; next++; made++; } else spared++;
    if ((made + spared) % 100 == 0) fprintf(stderr, "[fx] %u effects of hits made, %u spared (%d of one kind at one place)\n", made, spared, keep);
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
    if (!spare) return 0;
    vm_write32(out, g32(g32(0x019D3DDCu + 0x242Cu) - 0x8000u));
    for (uint32_t k = 4; k <= 0x10; k += 4) vm_write32(out + k, 0);
    ctx->gpr[3] = out;
    return 1;
}

/* DES_DEBRIS_FAR=<m> (15 by default, the user's choice of 2026-12-24 on pictures; 0: no difference): the pieces of what breaks farther than that from the player have an
 * allowance of their own in debris_spare, a quarter of the near ones'. The dragon's fire breaks the bridge's carts 15 to 55 m
 * away: each piece collides with the ground's triangles, and an image waits for the physics (Havok's thread 7 ms an image,
 * then 18 to 25). The place: hkpMotion's transform, its translation at the body's +0x110; the characters' manager is at [01B3D960] (01B3D6E0 on the US disc), the player at its +0x1BC. */
extern "C" int debris_far(uint32_t list, uint32_t n)
{
    static int far_m = 15;
    PS3_KNOB(far_m, ps3_env_int("DES_DEBRIS_FAR", 15));
    const uint32_t man = g32(0x01B3D960u);
    float me[3];
    if (far_m <= 0 || man < 0x10000u || man >= 0x4A500000u || !chr_at(g32(man + 0x1BCu), me)) return 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t b = g32(list + 4 * i), l = b ? g32(b + 0x2Cu) & 63u : 0u;
        if ((l != 14 && l != 15) || (g32(b + 0x28u) & 0xFFFFu) <= 2) continue;
        float d2 = 0.0f;
        for (uint32_t k = 0; k < 3; k++) { const float d = gf(b + 0x110u + 4 * k) - me[k]; d2 += d * d; }
        if (ps3_env_int("DESNX_PHYS_LOG", 0))
            fprintf(stderr, "[phys] a piece at %.1f %.1f %.1f, %.1f m from the player\n", (double)gf(b + 0x110u), (double)gf(b + 0x114u), (double)gf(b + 0x118u), (double)sqrtf(d2));
        return d2 > (float)(far_m * far_m);   /* (one batch is one broken object, or a few that break together) */
    }
    return 0;
}

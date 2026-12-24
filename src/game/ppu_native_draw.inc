/* ppu_native_draw.inc -- included by ppu_native.cpp after ppu_native_ring.inc: func_000F98C8, the loop HighGraphics draws a
 * model's meshes with (2026-12-23), and the small functions it calls. The lift opened the ring, wrote put and made a full
 * barrier for each command of a mesh; here one ring is kept open over the loop and put goes out twice a mesh: before the
 * parameter set's own method (it may write commands), and after the draw. */
extern "C" void desnx_cull_ahead(uint32_t params, uint32_t bones, uint32_t mesh);   /* (the same file) */
extern "C" int desnx_cull_mesh_of(uint32_t params, uint32_t bones, uint32_t context, uint32_t mesh);   /* nx_des_cull.c */

/* func_001025E0 (list, which, near): what a material's kind says of the passes it is drawn in. */
static inline uint32_t nat_kind(uint32_t list, uint32_t which, int near_)
{
    if ((int32_t)which < 0 || (int32_t)g32(list + 4u) <= (int32_t)which) return 0;
    const uint32_t T = nat_material(list, which);
    if (!(g32(T + 0x1ECu) & 1u)) return 0;
    switch (g32(T + 0x1F4u)) {
    case 0: return near_ ? 0x01000000u : 0x40000101u;
    case 1: return near_ ? 0x01000000u : 0x80010010u;
    case 3: return 0x00500000u;
    case 2: case 4: case 5: case 6: case 7: case 8: return 0x01000000u;
    }
    return 0;
}
NATIVE(001025E0)
{
    NAT_GATE(001025E0);
    NAT_RET3(nat_kind((uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], (int32_t)ctx->gpr[5] != 0));
}

/* func_00105BE0 (list, dev, which): the blending of a material's kind, render states 0x1B to 0x1E. */
static inline void nat_blend(nat_ring* r, uint32_t dev, uint32_t T)
{
    static const uint8_t by[5][4] = { {0, 0, 4, 1}, {2, 0, 4, 1}, {0, 0, 8, 0}, {0, 0, 8, 1}, {2, 0, 8, 1} };
    static const uint8_t other[4] = { 0, 0, 4, 5 };
    if (!(g32(T + 0x1ECu) & 1u)) return;
    const uint32_t kind = g32(T + 0x1F4u) - 4u, st = g32(dev + 8u);
    const uint8_t* const v = kind <= 4u ? by[kind] : other;
    for (uint32_t i = 0; i < 4u; i++) ring_render(r, st, 0x1Bu + i, v[i]);
}
NATIVE(00105BE0)
{
    NAT_GATE(00105BE0);
    nat_ring r = ring_open(ctx, g32(g32((uint32_t)ctx->gpr[2] - 0x7D3Cu) - 0x7F8Cu));
    nat_blend(&r, (uint32_t)ctx->gpr[4], nat_material((uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[5]));
    ring_publish(&r);
    NAT_DONE();
}

/* func_005EE9B0 (lights, i) and func_005EEF78 (lights, i, j): the texture of light i, or its j-th other one; 0: none, or
 * one that is not the light's any more. */
static inline uint32_t nat_light(uint32_t set, int32_t i, int32_t j)   /* j < 0: the first function */
{
    if (i < 0 || (int32_t)g16(g32(set + 0x10u) + 0xAu) <= i) return 0;
    const uint32_t e = g32(set + 0x1Cu) + (uint32_t)i * 0x2Cu, p = g32(e);
    const uint32_t at = j < 0 ? 0 : 4u * (uint32_t)j + 4u;
    if (g32(p + 0xC0u + at) != g32(e + 4u + at)) return 0;
    const uint32_t q = g32(e + 0x18u + at);
    return q ? g32(q + 0x18u) : 0;
}
/* func_000BA498 (dev, list, which, light a, light b): the two lights' textures, samplers 11 to 14. -1: one is missing, which
 * the lift makes; nothing was sent then. */
static int nat_lights(ppu_context* ctx, nat_ring* r, uint32_t kq, uint32_t kd, uint32_t dev, uint32_t T, int32_t a, int32_t b)
{
    if (g32(g32(kq - 0x8000u)) != 3u && g32(T + 0x1F8u) != 3u) return 1;
    const uint32_t w = g32(dev + 0x2380u);
    uint32_t set = g32(w + 0x20u);
    if (!set && !(set = g32(w + 0x1Cu))) return 1;
    const int32_t j = (int32_t)g32(T + 0x220u);
    if (j < 0) return -1;
    uint32_t h[4];
    if (!(h[0] = nat_light(set, a, -1)) || !(h[1] = nat_light(set, a, j))) return -1;
    if (a == b) { h[2] = h[0]; h[3] = h[1]; }
    else if (!(h[2] = nat_light(set, b, -1)) || !(h[3] = nat_light(set, b, j))) return -1;
    static const uint8_t in[4] = { 0, 2, 1, 3 };   /* (the lift's order: 11, 13, 12, 14) */
    for (uint32_t i = 0; i < 4u; i++) {
        const uint32_t s = 11u + in[i];
        nat_seven(r, g32(dev + 8u), s);
        if (!nat_texture(ctx, r, kd, dev, s, h[in[i]])) return 0;
    }
    return 1;
}
NATIVE(000BA498)
{
    NAT_GATE(000BA498);
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    nat_ring r = ring_open(ctx, g32(g32(toc - 0x7DE8u) - 0x7FA8u));
    const int did = nat_lights(ctx, &r, g32(toc - 0x7C14u), g32(toc - 0x660Cu), (uint32_t)ctx->gpr[3],
                               nat_material((uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5]), (int32_t)ctx->gpr[6], (int32_t)ctx->gpr[7]);
    if (did < 0) t_j_skip = t_chk;
    if (did <= 0) return 0;
    ring_publish(&r);
    NAT_DONE();
}

/* The four numbers func_00102758 makes of the parameters are its arguments r6 to r10 here. */
NATIVE(00102758)
{
    const uint32_t toc = (uint32_t)ctx->gpr[2], a = (uint32_t)ctx->gpr[6], b = (uint32_t)ctx->gpr[7];
    const uint32_t c = !(uint32_t)ctx->gpr[8] ? 0u : !((uint32_t)ctx->gpr[9] & 0xFFu) ? 1u : 2u;
    const uint32_t T = nat_material((uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[5]);
    const uint32_t h = nat_pick(g32(toc - 0x7C14u), T, a, b, c, ((uint32_t)ctx->gpr[10] & 0xFFu) != 0);
    if (!h) return 0;
    NAT_GATE(00102758);
    const uint32_t kd = g32(toc - 0x660Cu);
    nat_ring r = ring_open(ctx, g32(kd - 0x8000u));
    if (!nat_technique(ctx, &r, kd, (uint32_t)ctx->gpr[4], h)) return 0;
    ring_publish(&r);
    NAT_DONE();
}

#if defined(__aarch64__)
/* func_0006CAB8, 0006D500 and 0006D5D0 (o, a vector in v2): one of the fragment program's vectors. */
static inline void nat_one(uint32_t o, uint32_t from, uint32_t to, float32x4_t v)
{
    const uint32_t S = g32(o + 0x30u);
    if (!nat_differs(gv(S + from), v)) return;
    nat_mark f = nat_mark_open(S, 0x11F0u);
    nat_mark_put(&f, from, to, v);
    nat_mark_end(&f);
}
static inline float32x4_t nat_v2(const ppu_context* ctx) { uint8_t b[16]; memcpy(b, &ctx->vr[2], 16); return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(b))); }
#endif
NATIVE(0006CAB8)
{
#if defined(__aarch64__)
    NAT_GATE(0006CAB8); nat_one((uint32_t)ctx->gpr[3], 0x390u, 0xA00u, nat_v2(ctx)); NAT_DONE();
#else
    return 0;
#endif
}
NATIVE(0006D500)
{
#if defined(__aarch64__)
    NAT_GATE(0006D500); nat_one((uint32_t)ctx->gpr[3], 0x330u, 0x7E0u, nat_v2(ctx)); NAT_DONE();
#else
    return 0;
#endif
}
NATIVE(0006D5D0)
{
#if defined(__aarch64__)
    NAT_GATE(0006D5D0); nat_one((uint32_t)ctx->gpr[3], 0x1A0u, 0x8F0u, nat_v2(ctx)); NAT_DONE();
#else
    return 0;
#endif
}

#if defined(__aarch64__)
/* A call into the lift from the loop: what is written goes out first, and the ring is looked at again after it. */
#define NAT_LIFT(fn, ...) do { ring_publish(&r); { nat_frame f_(ctx); __VA_ARGS__; fn(ctx); DRAIN_TRAMPOLINE(ctx); } r = ring_open(ctx, r.c); } while (0)
#endif
/* func_000F98C8 (model M, parameters P, the bones of its two skeletons): M +0x34 the meshes (+4 how many, +8 0x6C bytes
 * each), +0x44 the materials' list (+4 how many, +8 16 bytes each: the material T, .., +0xC the subsets it belongs to), +0x50
 * the textures; P +0 the device dev. A mesh that is of the subset asked for (P+8), is in the view and not hidden
 * (nx_des_cull.c), and whose kind is drawn in this pass (dev+0x10) is drawn: its technique, its bones, its material's
 * numbers, its textures, the lights', its vertices, then the constants that changed and command 33 (primitive, first,
 * count). At the end the pass's counts. Checking (DESNX_NATIVE_CHECK=1), the loop is the lift's and what it calls is compared. */
#if defined(__aarch64__)
static void nat_model_seen(ppu_context* ctx, uint32_t P);   /* (ppu_native_model.inc) */
#endif
NATIVE(000F98C8)
{
#if defined(__aarch64__)
    if (__builtin_expect(nat_check(), 0)) nat_model_seen(ctx, (uint32_t)ctx->gpr[4]);
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) on = nat_on(0x000F98C8u) && !nat_check();
    if (!on) return 0;
    const uint32_t toc = (uint32_t)ctx->gpr[2], M = (uint32_t)ctx->gpr[3], P = (uint32_t)ctx->gpr[4], dev = g32(P);
    const uint32_t bones[2] = { (uint32_t)ctx->gpr[5], (uint32_t)ctx->gpr[6] };
    const uint32_t k = g32(toc - 0x7D4Cu), kt = g32(toc - 0x7D3Cu), kd = g32(toc - 0x660Cu), kc = g32(toc - 0x6600u);
    const uint32_t kq = g32(toc - 0x7C14u), c = g32(k - 0x7F2Cu), next = g32(kc - 0x7FCCu);
    if (g32(kt - 0x7F8Cu) != c || g32(kd - 0x8000u) != c || g32(kc - 0x7FD0u) != c || g32(g32(toc - 0x7DE8u) - 0x7FA8u) != c) return 0;
    nat_ring r = ring_open(ctx, c);
    {
        const uint32_t st = g32(dev + 8u);
        ring_render(&r, st, 0x34u, vm_base[M + 0x94u] != 0);
        if (vm_base[M + 0x94u]) ring_render(&r, st, 0x35u, g32(M + 0x98u));
    }
    const uint32_t views = g32(g32(dev + 0x2380u) + 0x10u), list = M + 0x44u, subset = g32(P + 8u) | 0x80000000u;
    const int near_ = gf(P + 0x2Cu) < gf(k - 0x7FA4u);
    const int32_t n = (int32_t)g32(M + 0x38u);
    const float32x4_t one = gv(g32(k - 0x7FB4u));
    uint32_t drawn = 0, sum0 = 0, sum1 = 0, sum2 = 0;
    /* The meshes two and four places on (DESNX_AHEAD_MESH, live, default 1): the lines of one, then what they name. */
    static int far_ = -1;
    PS3_KNOB(far_, ps3_env_int("DESNX_AHEAD_MESH", 1));
    const uint32_t meshes = g32(M + 0x3Cu), entries = g32(list + 8u);
    const auto look = [&](int32_t j) {
        const uint32_t m = meshes + 0x6Cu * (uint32_t)j, e = entries + (g32(m + 4u) << 4);
        if (!(subset & g32(e + 0xCu))) return;
        const uint32_t T = g32(e);
        __builtin_prefetch(vm_base + T + 0x1ECu, 0, 3); __builtin_prefetch(vm_base + T + 0x240u, 0, 3);
        desnx_cull_ahead(P, bones[vm_base[m + 8u] != 0], m);
    };
    if (far_ && n > 1) look(1);
    for (int32_t i = 0; i < n; i++) {
        if (far_) {
            if (i + 4 < n) { __builtin_prefetch(vm_base + meshes + 0x6Cu * (uint32_t)(i + 4), 0, 3);
                             __builtin_prefetch(vm_base + meshes + 0x6Cu * (uint32_t)(i + 4) + 0x36u, 0, 3); }
            if (i + 2 < n) look(i + 2);
        }
        const uint32_t mesh = g32(M + 0x3Cu) + 0x6Cu * (uint32_t)i, which = g32(mesh + 4u), entry = g32(list + 8u) + (which << 4);
        if (!(subset & g32(entry + 0xCu))) continue;
        const uint32_t skeleton = bones[vm_base[mesh + 8u] != 0];
        if (desnx_cull_mesh_of(P, skeleton, dev, mesh)) continue;
        const uint32_t kind = nat_kind(list, which, near_);
        if (!(kind & g32(dev + 0x10u))) continue;
        const uint32_t T = g32(entry), flags = g32(T + 0x1ECu);
        sum2 += g32(mesh + 0x2Cu); sum1 += g32(mesh + 0x24u) - g32(mesh + 0x28u); sum0 += g32(mesh + 0x30u); drawn++;
        if (kind & 0x01000000u) nat_blend(&r, dev, T);
        const uint32_t la = g32(P + 0x38u), lb = g32(P + 0x3Cu);
        const uint32_t h = nat_pick(kq, T, g32(P + 0xCu), (uint32_t)(int32_t)(int8_t)vm_base[P + 0x15u],
                                    !vm_base[P + 0x14u] ? 0u : !vm_base[P + 0x80u] ? 1u : 2u, la != lb);
        if (h) nat_technique(ctx, &r, kd, dev, h);
        else NAT_LIFT(func_00CF8E70, ctx->gpr[3] = dev; ctx->gpr[4] = 0);
        const uint32_t o = g32(dev + 0x88u);
        ring_render(&r, g32(dev + 8u), 0, g32(mesh + 0x10u));
        nat_mesh_bones(ctx, o, skeleton, mesh + 0x34u, g32(P + 4u), vm_base[P + 0x81u], g32(P + 0x88u));
        const float by = gf(P + 0x10u);
        nat_material_b(ctx, g32(o + 0x30u), T);
        nat_material_c(g32(o + 0x30u), T, by);
        nat_material_a(ctx, g32(o + 0x40u), T);
        if (flags >> 30 & 1u) NAT_LIFT(func_000819D0, ctx->gpr[3] = g32(o + 0x4Cu); ctx->gpr[5] = T; ctx->fpr[1] = by);   /* (func_0006D660) */
        nat_textures(ctx, &r, kt, kd, entry, dev, M + 0x50u, views, g32(P + 0x84u));
        if (nat_lights(ctx, &r, kq, kd, dev, T, (int32_t)la, (int32_t)lb) < 0)
            NAT_LIFT(func_000BA498, ctx->gpr[3] = dev; ctx->gpr[4] = list; ctx->gpr[5] = (int64_t)(int32_t)which;
                     ctx->gpr[6] = (int64_t)(int32_t)la; ctx->gpr[7] = (int64_t)(int32_t)lb);
        if (flags & 0x8000u)
            NAT_LIFT(func_00105018, ctx->gpr[3] = list; ctx->gpr[4] = dev; ctx->gpr[5] = (int64_t)(int32_t)which;
                     ctx->gpr[6] = g32(P + 0x30u); ctx->gpr[7] = g32(P + 0x34u));
        nat_one(o, 0x390u, 0xA00u, g32(T + 0x244u) == 1u ? gv(P + 0x50u) : one);
        const int lit = g32(T + 0x248u) == 1u;
        if (lit) nat_one(o, 0x1A0u, 0x8F0u, vmulq_f32(gv(P + 0x20u), gv(P + 0x60u)));
        nat_one(o, 0x330u, 0x7E0u, vminq_f32(vdupq_n_f32(1.0f), vmaxq_f32(vmulq_n_f32(gv(P + 0x70u), gf(T + 0x240u)), vdupq_n_f32(0.0f))));
        nat_streams(&r, kd, dev, g32(mesh));
        const uint32_t prim = g32(mesh + 0xCu), first = g32(mesh + 0x20u), count = g32(mesh + 0x24u);
        ring_publish(&r);
        for (int a = 5; a < 10; a++) ctx->gpr[a] = (int64_t)(int32_t)g32(mesh + 4u * (uint32_t)a);   /* (+0x14 to +0x24) */
        nat_vcall<5>(ctx, g32(dev + 0x88u), 0x2Cu, prim);
        r = ring_open(ctx, c);
        nat_constants(&r, dev + 0x100u, next);
        ring_cmd4(&r, 33, vm_base[g32(kd - 0x7F80u) + prim], first, count);
        nat_one(o, 0x390u, 0xA00u, one);
        if (lit) nat_one(o, 0x1A0u, 0x8F0u, gv(P + 0x20u));
        ring_publish(&r);
    }
    ring_publish(&r);
    const uint32_t t = g32(g32(g32(dev + 0x2380u) + 0x48u) + 0x14u) + g32(dev + 0xCu) * 20u + 4u;
    p32(t, g32(t) + sum0); p32(t + 4u, g32(t + 4u) + sum1); p32(t + 8u, g32(t + 8u) + sum2); p32(t + 0xCu, g32(t + 0xCu) + drawn);
    if (drawn) p32(t + 0x10u, g32(t + 0x10u) + 1u);
    return 1;
#else
    return 0;
#endif
}

/* func_000F87F8 (as func_000F98C8): the same loop for the shadow maps and the depth pass. A mesh has its technique, its bones,
 * its vertices; its three pairs of numbers and its textures only when its kind reads them (0x80000010: a cut-out). No mesh is
 * asked of nx_des_cull.c. Checking, the lift's too. */
NATIVE(000F87F8)
{
#if defined(__aarch64__)
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) on = nat_on(0x000F87F8u) && !nat_check();
    if (!on) return 0;
    const uint32_t toc = (uint32_t)ctx->gpr[2], M = (uint32_t)ctx->gpr[3], P = (uint32_t)ctx->gpr[4], dev = g32(P);
    const uint32_t bones[2] = { (uint32_t)ctx->gpr[5], (uint32_t)ctx->gpr[6] };
    const uint32_t k = g32(toc - 0x7D4Cu), kt = g32(toc - 0x7D3Cu), kd = g32(toc - 0x660Cu), kc = g32(toc - 0x6600u);
    const uint32_t kq = g32(toc - 0x7C14u), c = g32(k - 0x7F2Cu), next = g32(kc - 0x7FCCu);
    if (g32(kt - 0x7F8Cu) != c || g32(kd - 0x8000u) != c || g32(kc - 0x7FD0u) != c) return 0;
    nat_ring r = ring_open(ctx, c);
    {
        const uint32_t st = g32(dev + 8u);
        ring_render(&r, st, 0x34u, vm_base[M + 0x94u] != 0);
        if (vm_base[M + 0x94u]) ring_render(&r, st, 0x35u, g32(M + 0x98u));
    }
    const uint32_t views = g32(g32(dev + 0x2380u) + 0x10u), list = M + 0x44u, subset = g32(P + 8u) | 0x80000000u;
    const int near_ = gf(P + 0x2Cu) < gf(k - 0x7FA4u);
    const int32_t n = (int32_t)g32(M + 0x38u);
    uint32_t drawn = 0, sum0 = 0, sum1 = 0, sum2 = 0;
    for (int32_t i = 0; i < n; i++) {
        const uint32_t mesh = g32(M + 0x3Cu) + 0x6Cu * (uint32_t)i, which = g32(mesh + 4u), entry = g32(list + 8u) + (which << 4);
        if (!(subset & g32(entry + 0xCu))) continue;
        const uint32_t kind = nat_kind(list, which, near_);
        if (!(kind & g32(dev + 0x10u))) continue;
        const uint32_t T = g32(entry);
        sum2 += g32(mesh + 0x2Cu); sum1 += g32(mesh + 0x24u) - g32(mesh + 0x28u); sum0 += g32(mesh + 0x30u); drawn++;
        const uint32_t h = nat_pick(kq, T, g32(P + 0xCu), (uint32_t)(int32_t)(int8_t)vm_base[P + 0x15u],
                                    !vm_base[P + 0x14u] ? 0u : !vm_base[P + 0x80u] ? 1u : 2u, g32(P + 0x38u) != g32(P + 0x3Cu));
        if (h) nat_technique(ctx, &r, kd, dev, h);
        else NAT_LIFT(func_00CF8E70, ctx->gpr[3] = dev; ctx->gpr[4] = 0);
        const uint32_t o = g32(dev + 0x88u);
        ring_render(&r, g32(dev + 8u), 0, g32(mesh + 0x10u));
        nat_mesh_bones(ctx, o, bones[vm_base[mesh + 8u] != 0], mesh + 0x34u, g32(P + 4u), vm_base[P + 0x81u], g32(P + 0x88u));
        if (kind & 0x80000010u) {
            nat_material_c(g32(o + 0x30u), T, gf(P + 0x10u));
            nat_textures(ctx, &r, kt, kd, entry, dev, M + 0x50u, views, g32(P + 0x84u));
        }
        nat_streams(&r, kd, dev, g32(mesh));
        const uint32_t prim = g32(mesh + 0xCu), first = g32(mesh + 0x20u), count = g32(mesh + 0x24u);
        ring_publish(&r);
        for (int a = 5; a < 10; a++) ctx->gpr[a] = (int64_t)(int32_t)g32(mesh + 4u * (uint32_t)a);   /* (+0x14 to +0x24) */
        nat_vcall<8>(ctx, g32(dev + 0x88u), 0x2Cu, prim);
        r = ring_open(ctx, c);
        nat_constants(&r, dev + 0x100u, next);
        ring_cmd4(&r, 33, vm_base[g32(kd - 0x7F80u) + prim], first, count);
        ring_publish(&r);
    }
    ring_publish(&r);
    const uint32_t t = g32(g32(g32(dev + 0x2380u) + 0x48u) + 0x14u) + g32(dev + 0xCu) * 20u + 4u;
    p32(t, g32(t) + sum0); p32(t + 4u, g32(t + 4u) + sum1); p32(t + 8u, g32(t + 8u) + sum2); p32(t + 0xCu, g32(t + 0xCu) + drawn);
    if (drawn) p32(t + 0x10u, g32(t + 0x10u) + 1u);
    return 1;
#else
    return 0;
#endif
}

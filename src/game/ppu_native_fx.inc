/* ppu_native_fx.inc (in ppu_native.cpp, after ppu_native_ez.inc) -- the effects' trees, on PPUMain: func_01425130 walks a
 * std::map of effects, func_0143EA40 a node's children, each node down to its own. 0.41 ms an image of their own at the
 * Palace (k37) out of 0.7 with what they call, on the critical path.
 *
 * A node n: +0x20 its parent bone or -1, +0x30 a position, +0x40 a quaternion, +0x50 its matrix in the world (three rows
 * of four), +0x98 its parameters, +0xA0 the next one, +0xA4 its children (the first at [[+0xA4] + 0x1C] + 4). Its owner
 * o: +4 the node, +8 whether it follows its parent, +0xC +0x10 +0x14 three objects of the game's. For each node free of
 * a bone: the game's calls that move it (the quaternion and the position change there), then matrix = parent x (rotation |
 * position), written at +0x50, then the call that uses it. The children get that matrix as their parent's, with its
 * inverse, which only the second call reads and only when the node follows its parent: made at its first use here, at
 * each node in the lift.
 *
 * Same operations in the same order as the lift, vmaddfp fused: same bits. The calls act on the game, so DESNX_NATIVE_CHECK
 * leaves these to the lift, as EzState; checked by tools/ez_banc/neon.py fx on a PC. */
#if defined(__aarch64__) || defined(NAT_NEON_PC)

struct fx_m34 { float32x4_t r[3]; };
static inline fx_m34 fx_get(uint32_t ea) { return { { gv(ea), gv(ea + 16u), gv(ea + 32u) } }; }
static inline void fx_put(uint32_t ea, const fx_m34& m)
{
    for (uint32_t k = 0; k < 3; k++) {
        vst1q_u8(vm_base + ((ea + 16u * k) & ~0xFu), vrev32q_u8(vreinterpretq_u8_f32(m.r[k])));
        vm_card_mark((ea + 16u * k) & ~0xFu);
    }
}

/* The constants, as the EBOOT has them, the TOC's words that lead to them the same in both functions: looked at once. */
static int fx_ok(ppu_context* ctx)
{
    static uint32_t good;
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    if (__builtin_expect(__atomic_load_n(&good, __ATOMIC_RELAXED) == toc, 1)) return 1;
    static const uint16_t tab[2][16] = {   /* [toc + 0x2420] and [toc + 0x2408] less these */
        { 0x7F88, 0x7F04, 0x7F8C, 0x7FB4, 0x7FB0, 0x7FAC, 0x7FA8, 0x7FA4, 0x7F98, 0x7F94, 0x7F90, 0x7EFC, 0x7EF8, 0x7F08, 0x7F00, 0x7F10 },
        { 0x7F8C, 0x7E4C, 0x7F90, 0x7FB8, 0x7FB4, 0x7FB0, 0x7FAC, 0x7FA8, 0x7F9C, 0x7F98, 0x7F94, 0x7E48, 0x7E44, 0x7E3C, 0x7F08, 0x7E40 } };
    static const uint32_t want[14][4] = {
        { 0, 0, 0, 0x3F800000u }, { 0xBF800000u, 0xBF800000u, 0xBF800000u, 0x3F800000u }, { 0x3F800000u, 0x3F800000u, 0x3F800000u, 0 },
        { 0x00010203u, 0x00010203u, 0x04050607u, 0x0C0D0E0Fu }, { 0x08090A0Bu, 0x04050607u, 0x08090A0Bu, 0x0C0D0E0Fu },
        { 0x04050607u, 0x08090A0Bu, 0x00010203u, 0x0C0D0E0Fu }, { 0x04050607u, 0x00010203u, 0x00010203u, 0x1C1D1E1Fu },
        { 0x08090A0Bu, 0x08090A0Bu, 0x04050607u, 0x1C1D1E1Fu }, { 0x00010203u, 0x10111213u, 0x14151617u, 0x0C0D0E0Fu },
        { 0x18191A1Bu, 0x04050607u, 0x1C1D1E1Fu, 0x0C0D0E0Fu }, { 0x10111213u, 0x14151617u, 0x08090A0Bu, 0x0C0D0E0Fu },
        { 0x14151617u, 0x00010203u, 0x04050607u, 0x18191A1Bu }, { 0x10111213u, 0x08090A0Bu, 0x10111213u, 0x08090A0Bu },
        { 0, 0, 0, 0xFFFFFFFFu } };
    const uint32_t base[2] = { g32(toc + 0x2420u), g32(toc + 0x2408u) };
    for (int k = 0; k < 16; k++) {
        const uint32_t p = g32(base[0] - tab[0][k]);
        if (p != g32(base[1] - tab[1][k])) return 0;
        for (uint32_t w = 0; k < 14 && w < 4; w++) if (g32((p & ~0xFu) + 4u * w) != want[k][w]) return 0;
    }
    __atomic_store_n(&good, toc, __ATOMIC_RELAXED);
    return 1;
}

/* p x (the rotation of the quaternion at n + 0x40 | the position at n + 0x30) */
static inline fx_m34 fx_world(const fx_m34& p, uint32_t n)
{
    static const uint8_t xxy[16] = { 0, 1, 2, 3, 0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 14, 15 }, zyz[16] = { 8, 9, 10, 11, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
                         yxx[16] = { 4, 5, 6, 7, 0, 1, 2, 3, 0, 1, 2, 3, 255, 255, 255, 255 }, zzy[16] = { 8, 9, 10, 11, 8, 9, 10, 11, 4, 5, 6, 7, 255, 255, 255, 255 },
                         yzx[16] = { 4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3, 12, 13, 14, 15 };
    static const float ones[4] = { 1.0f, 1.0f, 1.0f, 0.0f }, last[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
#define FX_P(v, t) vreinterpretq_f32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(v), vld1q_u8(t)))
    const float32x4_t q = gv(n + 0x40u), t = vaddq_f32(q, q), qt = vmulq_f32(q, t);
    const float32x4_t a = vmulq_f32(FX_P(q, xxy), FX_P(t, zyz));                 /* xz xy yz */
    const float32x4_t b = vmulq_laneq_f32(FX_P(t, yzx), q, 3);                   /* wy wz wx */
    const float32x4_t m = vsubq_f32(a, b), s = vaddq_f32(a, b);
    const float32x4_t d = vsubq_f32(vsubq_f32(vld1q_f32(ones), FX_P(qt, yxx)), FX_P(qt, zzy));
#undef FX_P
    /* rows: d.x m.y s.x x | s.y d.y m.z y | m.x s.z d.z z */
    const float32x4_t l0 = vsetq_lane_f32(gf(n + 0x30u), vcopyq_laneq_f32(vcopyq_laneq_f32(d, 1, m, 1), 2, s, 0), 3);
    const float32x4_t l1 = vsetq_lane_f32(gf(n + 0x34u), vcopyq_laneq_f32(vcopyq_laneq_f32(d, 0, s, 1), 2, m, 2), 3);
    const float32x4_t l2 = vsetq_lane_f32(gf(n + 0x38u), vcopyq_laneq_f32(vcopyq_laneq_f32(d, 0, m, 0), 1, s, 2), 3);
    const float32x4_t e = vld1q_f32(last);
    fx_m34 o;
    for (int k = 0; k < 3; k++)
        o.r[k] = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(l0, p.r[k], 0), l1, p.r[k], 1), l2, p.r[k], 2), e, p.r[k], 3);
    return o;
}

/* The inverse of a rotation and a position: the rotation's columns, and less the position along each. */
static inline fx_m34 fx_inverse(const fx_m34& w)
{
    /* -(x y . z), a product as in the lift: a negation turns a NaN's sign too */
    const float32x4_t c = vmulq_f32(vdupq_n_f32(-1.0f), vsetq_lane_f32(vgetq_lane_f32(w.r[1], 3), vsetq_lane_f32(vgetq_lane_f32(w.r[0], 3), w.r[2], 0), 1));
    const float32x4_t d = vaddq_f32(vaddq_f32(vmulq_laneq_f32(w.r[1], c, 1), vdupq_n_f32(0.0f)),
                                    vaddq_f32(vmulq_laneq_f32(w.r[0], c, 0), vmulq_laneq_f32(w.r[2], c, 3)));
    const float32x4_t xy0 = vzip1q_f32(w.r[0], w.r[2]), xy1 = vzip1q_f32(w.r[1], d);   /* 00 20 01 21 | 10 d0 11 d1 */
    const float32x4_t z0 = vzip2q_f32(w.r[0], w.r[2]), z1 = vzip2q_f32(w.r[1], d);
    return { { vzip1q_f32(xy0, xy1), vzip2q_f32(xy0, xy1), vzip1q_f32(z0, z1) } };
}

/* A node's parent: its matrix, and its inverse once a node asked for it. */
struct fx_up { fx_m34 m, inv; int has; };
struct fx_k { uint32_t frame, id, glob; };   /* the calls' arguments on the stack; where the unit matrix is; the global they get */
enum { FX_FRAME = 0xD0, FX_ARG = 0x70 };

static void fx_children(ppu_context* ctx, const fx_k& k, uint32_t list, fx_up& up);

/* The node of the owner o, and what is under it. */
static inline void fx_node(ppu_context* ctx, const fx_k& k, uint32_t o, fx_up& up)
{
    const uint32_t n = g32(o + 4);
    if (g32(n + 0x20u) == 0xFFFFFFFFu) {
        const uint32_t mover = g32(g32(o + 0x14u) + 0xA0u);
        if (mover) {
            ctx->gpr[3] = mover; ctx->gpr[4] = o;
            ez_call(ctx, g32(g32(mover) + 8u));
        }
        const uint32_t shape = g32(o + 0x10u);
        if (shape) {
            if (vm_base[o + 8u]) {
                if (!up.has) { up.inv = fx_inverse(up.m); up.has = 1; }
                fx_put(k.frame + FX_ARG, up.inv);
            } else fx_put(k.frame + FX_ARG, fx_get(k.id));
            ctx->gpr[3] = shape; ctx->gpr[4] = n; ctx->gpr[5] = k.frame + FX_ARG;
            ez_call(ctx, g32(g32(shape)));
        }
        const fx_m34 w = vm_base[o + 8u] ? fx_world(up.m, n) : fx_world(fx_get(k.id), n);
        fx_put(n + 0x50u, w);
        const uint32_t user = g32(o + 0xCu);
        if (user) {
            fx_put(k.frame + FX_ARG, w);
            ctx->gpr[3] = user; ctx->gpr[4] = k.frame + FX_ARG; ctx->gpr[5] = n + 0x98u;
            ctx->gpr[6] = g32(k.glob); ctx->gpr[7] = g32(o + 0x14u);
            ez_call(ctx, g32(g32(user) + 8u));
        }
    }
    const uint32_t kids = g32(n + 0xA4u);
    if (kids) {
        const uint32_t list = g32(kids + 0x1Cu);
        if (!g32(list + 4u)) return;
        fx_up me; me.m = fx_get(n + 0x50u); me.has = 0;
        fx_children(ctx, k, list, me);
    }
}
static void fx_children(ppu_context* ctx, const fx_k& k, uint32_t list, fx_up& up)
{
    for (uint32_t c = g32(list + 4u); c; c = g32(c + 0xA0u)) fx_node(ctx, k, g32(c + 0x1Cu), up);
}
static inline fx_k fx_open(ppu_context* ctx, uint64_t sp0)
{
    const uint32_t base = g32((uint32_t)ctx->gpr[2] + 0x2420u), sp = (uint32_t)sp0 - FX_FRAME;
    vm_write64_stk(sp, sp0);
    ctx->gpr[1] = sp0 - FX_FRAME;
    return { sp, g32(base - 0x7F00u), g32(base - 0x7F10u) };
}

/* func_0143EA40: r3 = a list of nodes, r4 = their parent's matrix, r5 = its inverse. */
NATIVE(0143EA40)
{
    if (!fx_ok(ctx)) return 0;
    EZ_GATE(0143EA40);
    const uint64_t sp0 = ctx->gpr[1], lr = ctx->lr;
    const uint32_t list = (uint32_t)ctx->gpr[3];
    if (!g32(list + 4u)) return 1;
    fx_up up; up.m = fx_get((uint32_t)ctx->gpr[4]); up.inv = fx_get((uint32_t)ctx->gpr[5]); up.has = 1;
    fx_children(ctx, fx_open(ctx, sp0), list, up);
    ctx->gpr[1] = sp0; ctx->lr = lr;
    return 1;
}

/* func_01425130: r3 = the effects: a map at +4 (its end at [+0x14]; an element: left, parent, right, the owner at +0xC, nil at
 * +0x11), a parent's matrix and its inverse at [owner + 0x14] + 0x30 and + 0x60. */
NATIVE(01425130)
{
    if (!fx_ok(ctx)) return 0;
    EZ_GATE(01425130);
    const uint64_t sp0 = ctx->gpr[1], lr = ctx->lr;
    const uint32_t end = (uint32_t)ctx->gpr[3] + 0x14u;
    const fx_k k = fx_open(ctx, sp0);
    for (uint32_t e = g32(g32(end)); e != g32(end); ) {
        const uint32_t o = g32(e + 0xCu), g = g32(o + 0x14u);
        fx_up up; up.m = fx_get(g + 0x30u); up.inv = fx_get(g + 0x60u); up.has = 1;
        fx_node(ctx, k, o, up);
        if (vm_base[e + 0x11u]) continue;               /* (as the game's: the end itself, nowhere to go) */
        uint32_t r = g32(e + 8u);
        if (!vm_base[r + 0x11u]) {
            for (uint32_t l; !vm_base[(l = g32(r)) + 0x11u]; ) r = l;
            e = r;
        } else {
            uint32_t up_ = g32(e + 4u);
            for (uint32_t c = e; !vm_base[up_ + 0x11u] && g32(up_ + 8u) == c; ) { c = up_; up_ = g32(up_ + 4u); }
            e = up_;
        }
    }
    ctx->gpr[1] = sp0; ctx->lr = lr;
    return 1;
}
#else
NATIVE(0143EA40) { (void)ctx; return 0; }
NATIVE(01425130) { (void)ctx; return 0; }
#endif

/* func_014C5690(o, n) (HighGraphics): wait until o's effects jobs have come as far as job n. Each finished job leaves an
 * entry {list, count} in the queue [o + 0x40000 - 0x559C]; count - 1 goes to the list's word at o + 0x40000 - 0x5590 + 0xC,
 * and the wait is over when the word of n's list is n (n less the list's base) or more. The lift pops until something comes,
 * without a pause; here the pops between two entries are left to spurs_q_wait_push (spurs_queue.c).
 * DES_FXWAIT (live): 0 the lift, 1 sleeps of 30 us, 2 woken by the SPU's store. DES_FXWAIT_SPIN: the spin before, in us. */
extern "C" { uint32_t spurs_q_pop(uint32_t q, uint32_t dest, uint32_t blocking); int spurs_own_nid(uint32_t nid);
             void spurs_q_wait_push(uint32_t q, int how, uint32_t spin_us);
             extern struct sq_watch { uint64_t spun, slept, late, lost, ns; } g_sq_watch_stats; }
NATIVE(014C5690)
{
    static int how = 1, spin = 10, log = 0;
    PS3_KNOB(how, ps3_env_int("DES_FXWAIT", 1)); PS3_KNOB(spin, ps3_env_int("DES_FXWAIT_SPIN", 10)); PS3_KNOB(log, ps3_env_int("DES_FXWAIT_LOG", 0));
    NAT_GATE(014C5690);
    if (t_chk) { t_j_skip = 1; return 0; }          /* what it waits for is not the same twice */
    if (!how || !spurs_own_nid(0x91066667u)) return 0;
    const uint32_t o = (uint32_t)ctx->gpr[3], dest = (uint32_t)ctx->gpr[1] - 0x40u;   /* the lift's own place: its frame + 0x70 */
    /* Words, as the lift compares them: the first two without a sign, the rest with one -- a list of which no job is done
     * yet stands at -1. (Compared in 64 bits, -1 was above all: it never waited, f39 and f40.) */
    const uint32_t n = (uint32_t)ctx->gpr[4];
    uint32_t base = 0, list = 0;
    if (g32(o) <= n) {
        base = 0x1D4Cu - g32(o + 0x70u);
        if (n < base || (int32_t)base < 0) return 1;
        list = 1;
    }
    const uint32_t words = o + 0x40000u - 21904u + 0xCu, q = g32(o + 0x40000u - 0x559Cu);
    const int32_t want = (int32_t)(n - base);
    uint32_t waits = 0;
    while ((int32_t)g32(words + 4u * list) < want) {
        const uint32_t rc = spurs_q_pop(q, dest, 0);
        if (!rc) p32(words + 4u * g32(dest), g32(dest + 4u) - 1u);
        else if (rc == 0x80410901u || (rc & 0xFFFFu) == 0x0901u) { spurs_q_wait_push(q, how, (uint32_t)spin); waits++; }
        else return 0;                              /* an error: the lift, which tries again for ever as the game does */
    }
    if (log) {
        static uint32_t calls, waited; calls++; waited += waits != 0;
        if (calls % 2000 == 0) {
            fprintf(stderr, "[fx-wait] %u calls, %u waited: %llu spins ended by a push, %llu sleeps (%llu ran out, %llu wake-ups lost), %.1f ms in all\n", calls, waited,
                    (unsigned long long)g_sq_watch_stats.spun, (unsigned long long)g_sq_watch_stats.slept, (unsigned long long)g_sq_watch_stats.late,
                    (unsigned long long)g_sq_watch_stats.lost,
                    (double)g_sq_watch_stats.ns * 1e-6);
            memset(&g_sq_watch_stats, 0, sizeof g_sq_watch_stats); waited = calls = 0;
        }
    }
    return 1;
}

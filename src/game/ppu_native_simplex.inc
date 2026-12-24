/* ppu_native_simplex.inc (in ppu_native.cpp) -- func_015D9E30, Havok's simplex solver (hkSimplexSolverSolve), 2026-12-24.
 *
 * A character's proxy asks it, for each of its moves, where to go given the planes it touches: the ground, the walls, and
 * everyone around it. It follows the wanted velocity until a plane is met, then goes along that plane, along the edge of two,
 * or to the corner of three. Surrounded by Phalanx's hoplites it was 1.1 ms of ChrProxyThread's 8.5 an image and 4.1 of the
 * 17.5 in the heaviest ones (Erista, e_co_7p): the program has every case written out in line, 310 KB once lifted, more than
 * the instruction caches hold.
 *
 * The same steps and the same roundings here, on copies; the guest's memory is written once, at the end. Four planes at once
 * and three that make no corner are here too: left to the lift, they were 2.7 ms of ChrProxyThread's 13.7 in its heavy images
 * (e_co_11p); here, 0.4 of 13.3 (e_co_15p). No scene under Ryujinx meets them: compared with the lift on 60,000 made-up calls,
 * 11,000 of each (sx_try: DESNX_SIMPLEX_TRY, in a trial build).
 *
 * The input (r3): the position +0x00, the velocity +0x10, the largest surface velocity +0x20, up +0x30, the time +0x40, the
 * least time +0x44, the constraints +0x48 (64 bytes each: the plane, its velocity, the static friction and what is added to
 * it going up and down, the dynamic one, the priority) and their count +0x4C. The output (r4): the position, the velocity,
 * the time spent +0x20, the interactions +0x24 (16 bytes a constraint: touched, 0, the time on it, its slack, its status). */
#if defined(__aarch64__)
enum { SX_MAX = 256 };
struct sx_plane { float32x4_t plane, vel; float still, up, down, slide; int32_t priority; };
struct sx_known { uint8x16_t a, b; float zero, one, eps, tiny, start, half, back; int ok; };
#ifdef DESNX_TOUR                                              /* the way a made-up call went, a letter a step (sx_try) */
static __thread int t_sx_try;
static __thread uint32_t t_sx_way_n;
static __thread char t_sx_way[400];
static __thread float32x4_t t_sx_vel;
#define SX_WAY(c) do { if (t_sx_try && t_sx_way_n < sizeof t_sx_way - 1) t_sx_way[t_sx_way_n++] = (c); } while (0)
#else
#define SX_WAY(c) ((void)0)
#endif
struct sx_job { const sx_known* k; float32x4_t in, up, most; };

static inline float32x4_t sx_mul(float32x4_t a, float32x4_t b) { return vfmaq_f32(vdupq_n_f32(0.0f), a, b); }
static inline float32x4_t sx_less(float32x4_t a, float32x4_t b, float32x4_t c)   /* a - b * c: rounded twice by the lift, a + b * c once */
{
    float32x4_t p = vmulq_f32(b, c);
    __asm__("" : "+w"(p));
    return vsubq_f32(a, p);
}
static inline float sx_sum(float32x4_t v) { return nofuse(nofuse(vgetq_lane_f32(v, 0) + vgetq_lane_f32(v, 2)) + vgetq_lane_f32(v, 1)); }
static inline float sx_dot(float32x4_t a, float32x4_t b) { return sx_sum(sx_mul(a, b)); }
static inline float32x4_t sx_perm(float32x4_t v, uint8x16_t t) { return vreinterpretq_f32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(v), t)); }
static inline float32x4_t sx_cross(const sx_known* k, float32x4_t a, float32x4_t b)
{
    return sx_less(sx_mul(sx_perm(a, k->a), sx_perm(b, k->b)), sx_perm(a, k->b), sx_perm(b, k->a));
}
static inline float sx_x(float a, float b) { return nofuse(a * b); }
static inline float sx_mad(float a, float c, float b) { return nofuse((float)fma((double)a, (double)c, (double)b)); }

static int sx_word(uint32_t ea, uint8_t* t)      /* a vperm mask that moves whole words, as a table for vqtbl1q */
{
    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t m = g32((ea & ~0xFu) + 4u * i), w = m >> 26 & 3u;
        if ((m & 0x0F0F0F0Fu) != 0x00010203u + 0x04040404u * w) return 0;
        for (uint32_t j = 0; j < 4; j++) t[4 * i + j] = (uint8_t)(4 * w + j);
    }
    return 1;
}
static const sx_known* sx_known_of(uint32_t toc)
{
    static sx_known k; static int state = 0;                  /* 0 not read, 1 being read, 2 read */
    if (__builtin_expect(__atomic_load_n(&state, __ATOMIC_ACQUIRE) == 2, 1)) return k.ok ? &k : NULL;
    int was = 0;
    if (!__atomic_compare_exchange_n(&state, &was, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return NULL;
    uint8_t a[16], b[16];
    int ok = sx_word(g32(toc + 0x444Cu), a) && sx_word(g32(toc + 0x4450u), b);
    k.a = vld1q_u8(a); k.b = vld1q_u8(b);
    k.one = gf(toc + 0x4430u); k.start = gf(toc + 0x4434u); k.half = gf(toc + 0x4438u); k.zero = gf(toc + 0x4444u);
    k.tiny = gf(toc + 0x4448u); k.back = gf(toc + 0x4454u); k.eps = gf(g32(toc + 0x442Cu) + 0x18u);
    const uint32_t sign = g32(toc + 0x4458u) & ~0xFu, xyz = (g32(toc + 0x4440u) + 0xE0u) & ~0xFu;
    for (uint32_t i = 0; i < 4; i++) ok &= g32(sign + 4u * i) == 0x80000000u && g32(xyz + 4u * i) == (i < 3 ? ~0u : 0u);
    ok &= k.zero == 0.0f && k.one == 1.0f;
    k.ok = ok;
    fprintf(stderr, "[native] func_015D9E30: %s (%g %g %g %g %g)\n", ok ? "its constants are known" : "other constants, left to the lift",
            (double)k.start, (double)k.half, (double)k.tiny, (double)k.back, (double)k.eps);
    __atomic_store_n(&state, 2, __ATOMIC_RELEASE);
    return ok ? &k : NULL;
}

/* one plane: v without what goes into it, slowed or stopped by the friction */
static float32x4_t sx_one(const sx_job* q, const sx_plane* c, float32x4_t v)
{
    const sx_known* const k = q->k;
    const float32x4_t rel = vsubq_f32(v, c->vel);
    const float d = sx_dot(rel, c->plane), all = sx_dot(rel, rel), into = nofuse(d * d + 0.0f);
    float32x4_t along = sx_less(rel, c->plane, vdupq_n_f32(d));
    const float more = sx_dot(along, q->up) > k->zero ? c->up : c->down;
    float side2 = k->zero, side = k->zero;
    if (more > k->zero) {
        float32x4_t w = sx_cross(k, q->up, c->plane);         /* sideways on the plane */
        const float n2 = sx_dot(w, w);
        if (k->eps < n2) {
            const float inv = nofuse(k->one / nofuse(sqrtf(n2))), f = sx_x(into, sx_x(c->still, c->still));
            w = sx_mul(w, vdupq_n_f32(inv));
            side = sx_dot(along, w); side2 = sx_x(side, side);
            if (f >= side2) { SX_WAY('b'); along = sx_less(along, w, vdupq_n_f32(side)); side = side2 = k->zero; }
        }
        const float s = nofuse(more + c->still), left = nofuse(nofuse(all - side2) - into);
        if (left <= sx_x(into, sx_x(s, s))) {
            if (side == k->zero) { SX_WAY('c'); return c->vel; }
            SX_WAY('d');
            along = sx_mul(w, vdupq_n_f32(side));
        }
    } else if (sx_x(into, sx_mad(c->still, c->still, k->one)) >= all) { SX_WAY('e'); return c->vel; }
    if (c->slide < k->one) {
        const float now = sx_dot(along, along);
        if (k->eps <= now && sx_x(all, k->start) < now) {
            const float s = sx_mad(nofuse(sqrtf(nofuse(all / now))), nofuse(k->one - c->slide), c->slide);
            along = sx_mul(along, vdupq_n_f32(s));
            along = sx_less(along, c->plane, vdupq_n_f32(sx_dot(c->plane, along)));
            SX_WAY('f');
        }
    }
    return vaddq_f32(along, c->vel);
}

/* two planes that make no edge: one after the other, the one of the higher priority last */
static float32x4_t sx_apart(const sx_job* q, const sx_plane* a, const sx_plane* b, float32x4_t in)
{
    if (a->priority > b->priority) return sx_one(q, a, sx_one(q, b, in));
    return sx_one(q, b, sx_one(q, a, in));
}
static inline int sx_over(const sx_job* q, float32x4_t v)
{
    const uint32x4_t o = vcgtq_f32(vabsq_f32(v), q->most);
    return (vgetq_lane_u32(o, 0) | vgetq_lane_u32(o, 1) | vgetq_lane_u32(o, 2)) != 0;
}

/* two planes: along their edge. 0: they make none, or it goes too fast */
static int sx_two(const sx_job* q, const sx_plane* a, const sx_plane* b, float32x4_t in, float32x4_t* to)
{
    const sx_known* const k = q->k;
    const float32x4_t r = sx_cross(k, a->plane, b->plane);
    const float n2 = sx_dot(r, r);
    if (k->eps >= n2) { SX_WAY('g'); return 0; }
    const float inv = nofuse(k->one / nofuse(sqrtf(n2)));
    const float32x4_t e = sx_mul(r, vdupq_n_f32(inv)), ra = sx_cross(k, b->plane, e), rb = sx_cross(k, e, a->plane);
    const float da = sx_dot(a->plane, a->vel), db = sx_dot(b->plane, b->vel);
    const float de = sx_x(k->half, sx_dot(e, vaddq_f32(a->vel, b->vel)));
    float32x4_t v = vfmaq_n_f32(vfmaq_n_f32(sx_mul(r, vdupq_n_f32(de)), ra, da), rb, db);
    v = sx_mul(v, vdupq_n_f32(inv));
    if (sx_over(q, v)) { SX_WAY('h'); return 0; }
    const float up = sx_dot(q->up, e);
    const float32x4_t rel = vsubq_f32(in, v);
    float go = sx_dot(rel, e);
    const float all = sx_dot(rel, rel), still = nofuse(a->still + b->still);
    const float more = sx_x(up, go) > k->zero ? nofuse(a->up + b->up) : nofuse(a->down + b->down);
    float f = sx_x(sx_mad(up, more, still), k->half);
    const float go2 = sx_x(go, go);
    f = sx_x(sx_x(f, f), nofuse(all - go2));
    if (f >= go2) { SX_WAY('i'); *to = v; return 1; }
    const float slide = sx_x(nofuse(a->slide + b->slide), k->half);
    if (slide < k->one && sx_x(all, k->start) < go2) {
        const float s = sx_x(nofuse(sqrtf(all)), fabsf(nofuse(k->one / go)));
        go = sx_x(go, sx_mad(s, nofuse(k->one - slide), slide));
        SX_WAY('j');
    }
    SX_WAY('k');
    *to = vfmaq_n_f32(v, e, go);
    return 1;
}

/* three planes: their corner. 0: they make none, or it goes too fast */
static int sx_three(const sx_job* q, const sx_plane* a, const sx_plane* b, const sx_plane* c, float32x4_t* to)
{
    const sx_known* const k = q->k;
    const float32x4_t ra = sx_cross(k, b->plane, c->plane), rb = sx_cross(k, c->plane, a->plane), rc = sx_cross(k, a->plane, b->plane);
    const float det = sx_dot(ra, a->plane);
    if (k->eps > fabsf(det)) { SX_WAY('l'); return 0; }
    const float inv = nofuse(k->one / det);
    float32x4_t v = sx_mul(ra, vdupq_n_f32(sx_dot(a->plane, a->vel)));
    v = vfmaq_n_f32(v, rb, sx_dot(b->plane, b->vel));
    v = vfmaq_n_f32(v, rc, sx_dot(c->plane, c->vel));
    v = sx_mul(v, vdupq_n_f32(inv));
    if (sx_over(q, v)) { SX_WAY('h'); return 0; }
    *to = v;
    return 1;
}
static inline int sx_clear(const sx_job* q, const sx_plane* c, float32x4_t v)     /* v does not go into that plane */
{
    return sx_dot(vsubq_f32(v, c->vel), c->plane) >= q->k->back;
}
/* three planes without a corner: the edge of each pair, each from where the one before led */
static float32x4_t sx_pairs(const sx_job* q, const sx_plane* c, uint8_t* state, const uint32_t* on, float32x4_t v)
{
    static const uint8_t pair[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
    state[on[0]] = state[on[1]] = state[on[2]] = 1;
    for (int p = 0; p < 3; p++) {
        const uint32_t a = on[pair[p][0]], b = on[pair[p][1]];
        float32x4_t to;
        if (!sx_two(q, &c[a], &c[b], v, &to)) { state[a] = state[b] = 2; to = sx_apart(q, &c[a], &c[b], v); }
        v = to;
    }
    return v;
}
static float32x4_t sx_corner(const sx_job* q, const sx_plane* c, uint8_t* state, uint32_t a, uint32_t b, uint32_t d, float32x4_t v)
{
    const uint32_t on[3] = { a, b, d };
    float32x4_t to;
    return sx_three(q, &c[a], &c[b], &c[d], &to) ? to : sx_pairs(q, c, state, on, v);
}
/* the planes in the order of their priorities, the slower first among equals (and two that are the same change places) */
static void sx_sort(const sx_plane* c, uint32_t* on, uint32_t m)
{
    for (uint32_t i = 0; i + 1 < m; i++) for (uint32_t j = i + 1; j < m; j++) {
        const sx_plane* const a = &c[on[i]]; const sx_plane* const b = &c[on[j]];
        if (a->priority < b->priority || (a->priority == b->priority && sx_dot(a->vel, a->vel) < sx_dot(b->vel, b->vel))) continue;
        const uint32_t t = on[i]; on[i] = on[j]; on[j] = t;
    }
}

#ifdef DESNX_TOUR
static void sx_try(const ppu_context* from);
#endif
NATIVE(015D9E30)   /* after the profile */
{
#ifdef DESNX_TOUR
    if (nat_check() && !t_chk) sx_try(ctx);
#endif
    NAT_GATE(015D9E30);
    const uint32_t in = (uint32_t)ctx->gpr[3], out = (uint32_t)ctx->gpr[4];
    const sx_known* const k = sx_known_of((uint32_t)ctx->gpr[2]);
    const uint32_t n = g32(in + 0x4Cu), from = g32(in + 0x48u), inter = g32(out + 0x24u);
    if (!k || n > SX_MAX) { t_j_skip = t_chk; return 0; }
    sx_plane c[SX_MAX];
    float held[SX_MAX], slack[SX_MAX];
    uint8_t met[SX_MAX], state[SX_MAX];
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = from + 64u * i;
        c[i].plane = gv(p); c[i].vel = gv(p + 0x10u);
        c[i].still = gf(p + 0x20u); c[i].up = gf(p + 0x24u); c[i].down = gf(p + 0x28u); c[i].slide = gf(p + 0x2Cu);
        c[i].priority = (int32_t)g32(p + 0x30u);
        held[i] = slack[i] = 0.0f; met[i] = state[i] = 0;
    }
    sx_job q; q.k = k; q.in = gv(in + 0x10u); q.up = gv(in + 0x30u); q.most = gv(in + 0x20u);
    float32x4_t pos = gv(in), vel = q.in;
    const float whole = gf(in + 0x40u), least = gf(in + 0x44u);
    float left = whole, now = 0.0f, spent = 0.0f;
    int said = 0;                                             /* the time spent is to be written */
    uint32_t on[4], m = 0;                                    /* the planes gone along */
    while (left >= k->zero) {
        int hit = -1;
        float first = left;
        const float back = -now;
        const float32x4_t there = pos;
        for (uint32_t i = 0; i < n; i++) {
            if ((m > 0 && on[0] == i) || (m > 1 && on[1] == i) || (m > 2 && on[2] == i) || state[i]) continue;
            const float speed = -sx_dot(vsubq_f32(vel, c[i].vel), c[i].plane);
            if (speed <= k->zero) continue;
            const float32x4_t at = sx_mul(c[i].plane, vfmaq_n_f32(there, c[i].vel, back));
            float d = nofuse(sx_sum(at) + vgetq_lane_f32(c[i].plane, 3));
            if (k->eps >= d) d = k->zero;
            d = nofuse(d + slack[i]);
            if (sx_x(speed, first) > d) { hit = (int)i; first = nofuse(d / speed); }
        }
        if (first > k->tiny) {
            now = nofuse(now + first);
            pos = vfmaq_n_f32(pos, vel, first);
            for (uint32_t j = 0; j < m; j++) { held[on[j]] = nofuse(held[on[j]] + first); met[on[j]] = 1; }
            spent = now; said = 1;
            if (now > least) break;
            left = nofuse(left - first);
        }
        if (hit < 0) { spent = whole; said = 1; break; }
        on[m++] = (uint32_t)hit;
        slack[hit] = nofuse(slack[hit] + k->eps); slack[hit] = nofuse(slack[hit] + slack[hit]);
        if (m == 4) {
            SX_WAY('H');
            sx_sort(c, on, 4);
            for (uint32_t i = 0; i < 3 && m == 4; i++) {      /* the corner of the last one and of two others, without the third */
                const float32x4_t v = sx_corner(&q, c, state, on[(i + 1) % 3], on[(i + 2) % 3], on[3], q.in);
                if (sx_clear(&q, &c[on[i]], v)) { on[i] = on[2]; on[2] = on[3]; m = 3; SX_WAY('I'); }
            }
            if (m == 4) {                                     /* none: every corner, then the worst of the four is let go */
                SX_WAY('J');
                float32x4_t v = sx_corner(&q, c, state, on[0], on[1], on[2], q.in);
                v = sx_corner(&q, c, state, on[0], on[1], on[3], v);
                v = sx_corner(&q, c, state, on[0], on[2], on[3], v);
                vel = sx_corner(&q, c, state, on[1], on[2], on[3], v);
                uint8_t worst = 0;
                for (uint32_t i = 0; i < 4; i++) if (state[on[i]] > worst) worst = state[on[i]];
                for (uint32_t i = 0; i < 4; i++) if (state[on[i]] == worst) { on[i] = on[3]; break; }
                m = 3;
                state[on[0]] = state[on[1]] = state[on[2]] = 0;
                continue;
            }
        }
        if (m == 3) {
            const float32x4_t v = sx_one(&q, &c[on[2]], q.in);
            if (sx_clear(&q, &c[on[0]], v) && sx_clear(&q, &c[on[1]], v)) { SX_WAY('D'); vel = v; on[0] = on[2]; m = 1; continue; }
            for (int j = 1; j >= 0 && m == 3; j--) {          /* the edge of the new one and of each of the others */
                const uint32_t i = on[1 - j];
                float32x4_t e;
                if (!sx_two(&q, &c[i], &c[on[2]], q.in, &e)) { state[i] = state[on[2]] = 2; e = sx_apart(&q, &c[i], &c[on[2]], q.in); }
                if (sx_clear(&q, &c[on[j]], e)) { SX_WAY('E'); on[j] = on[1]; on[1] = on[2]; m = 2; }
            }
            if (m == 3) {
                if (!sx_three(&q, &c[on[0]], &c[on[1]], &c[on[2]], &vel)) { SX_WAY('G'); sx_sort(c, on, 3); vel = sx_pairs(&q, c, state, on, q.in); }
                continue;
            }
        }
        if (m == 1) { SX_WAY('A'); vel = sx_one(&q, &c[on[0]], q.in); continue; }
        const float32x4_t v = sx_one(&q, &c[on[1]], q.in);
        if (sx_clear(&q, &c[on[0]], v)) { SX_WAY('B'); vel = v; on[0] = on[1]; m = 1; continue; }
        SX_WAY('C');
        if (!sx_two(&q, &c[on[0]], &c[on[1]], q.in, &vel)) { state[on[0]] = state[on[1]] = 2; vel = sx_apart(&q, &c[on[0]], &c[on[1]], q.in); }
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t p = inter + 16u * i;
        p32(p, (uint32_t)met[i] << 24 | (g32(p) & 0xFFFFu));
        pf(p + 4u, held[i]); pf(p + 8u, slack[i]); p32(p + 12u, state[i]);
    }
#ifdef DESNX_TOUR
    if (t_sx_try) t_sx_vel = vel;
#endif
    pv(out, pos); pv(out + 0x10u, vel);
    if (said) pf(out + 0x20u, spent);
    NAT_DONE();
}
#ifdef DESNX_TOUR
/* A trial build, checking (DESNX_NATIVE_CHECK=1), DESNX_SIMPLEX_TRY=<n>: before its first real call, n made-up ones below the
 * caller's stack: scenes under Ryujinx never give it four planes, nor three without a corner. */
void func_015D9E30(ppu_context* ctx);
static uint32_t sx_rnd(void) { static uint32_t x = 2463534242u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x; }
static float sx_rnd1(void) { return (float)(sx_rnd() >> 8) * (1.0f / 16777216.0f); }
static float32x4_t sx_rndv(int flat)                          /* a direction */
{
    float v[4] = { 0, 0, 0, 0 }, n = 0.0f;
    while (n < 0.01f || n > 1.0f) {
        for (int i = 0; i < 3; i++) v[i] = i == 1 && flat ? 0.0f : 2.0f * sx_rnd1() - 1.0f;
        n = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    }
    return vmulq_n_f32(vld1q_f32(v), 1.0f / sqrtf(n));
}
static void sx_try(const ppu_context* from)
{
    static int done = 0;
    const int n = ps3_env_int("DESNX_SIMPLEX_TRY", 0);
    if (n <= 0 || __atomic_exchange_n(&done, 1, __ATOMIC_ACQ_REL)) return;
    ppu_context* const c = (ppu_context*)malloc(sizeof *c);
    const uint32_t base = ((uint32_t)from->gpr[1] & ~0xFu) - 0xE00u, in = base, out = base + 0x60u, inter = base + 0xA0u, from_c = base + 0x300u;
    static const float some[4] = { 0.0f, 0.5f, 1.0f, 1.0f };
    static uint32_t low[26][2], high[26][2];
    uint32_t all = 0, said = 0;
    t_sx_try = 1;
    for (int k = 0; k < n; k++) {
        const uint32_t m = 3 + sx_rnd() % 18, kind = sx_rnd() & 3u;
        float32x4_t few[3] = { sx_rndv(0), sx_rndv(1), sx_rndv(1) };
        for (uint32_t i = 0; i < m; i++) {
            const uint32_t p = from_c + 64u * i;
            float32x4_t d = kind == 0 ? sx_rndv(0) : kind == 1 ? sx_rndv(1) : few[sx_rnd() % 3];
            if (kind == 3 && (sx_rnd() & 1u)) d = vnegq_f32(d);
            if (kind == 1 && i == 0) { const float up[4] = { 0, 1, 0, 0 }; d = vld1q_f32(up); }
            pv(p, vsetq_lane_f32(0.06f * sx_rnd1() - (sx_rnd() & 3u ? 0.0f : 0.03f), d, 3));
            pv(p + 0x10u, sx_rnd() & 1u ? vdupq_n_f32(0.0f) : vmulq_n_f32(sx_rndv(0), 3.0f * sx_rnd1()));
            for (uint32_t j = 0; j < 4; j++) pf(p + 0x20u + 4u * j, some[sx_rnd() & 3u]);
            for (uint32_t j = 0; j < 4; j++) p32(p + 0x30u + 4u * j, j ? 0u : sx_rnd() % 3u);
        }
        const float up[4] = { 0, 1, 0, 0 };
        pv(in, vdupq_n_f32(0.0f)); pv(in + 0x10u, vmulq_n_f32(sx_rndv(0), 6.0f * sx_rnd1()));
        pv(in + 0x20u, vdupq_n_f32(sx_rnd() & 7u ? 10.0f : 1.5f)); pv(in + 0x30u, vld1q_f32(up));
        pf(in + 0x40u, 1.0f / 30.0f); pf(in + 0x44u, sx_rnd() & 1u ? 1.0f / 30.0f : 0.01f);
        p32(in + 0x48u, from_c); p32(in + 0x4Cu, m);
        for (uint32_t i = 0; i < 0x30u; i += 4) p32(out + i, 0);
        p32(out + 0x24u, inter);
        for (uint32_t i = 0; i < 16u * m; i += 4) p32(inter + i, 0);
        *c = *from;
        t_sx_way_n = 0;
        c->gpr[1] = base - 0x100u; c->gpr[3] = in; c->gpr[4] = out;
        func_015D9E30(c);
        t_sx_way[t_sx_way_n] = 0;
        const float32x4_t e = vsubq_f32(gv(out + 0x10u), t_sx_vel);
        const int bad = sx_dot(e, e) != 0.0f;
        uint32_t has = 0, big = 0;
        for (const char* w = t_sx_way; *w; w++) if (*w >= 'a') has |= 1u << (*w - 'a'); else big |= 1u << (*w - 'A');
        for (int i = 0; i < 26; i++) { low[i][0] += has >> i & 1u; low[i][1] += bad && (has >> i & 1u); high[i][0] += big >> i & 1u; high[i][1] += bad && (big >> i & 1u); }
        all += bad;
        if (bad && said < 24) { said++; fprintf(stderr, "[native]   way %s (kind %u, %u planes)\n", t_sx_way, kind, m); }
    }
    t_sx_try = 0;
    free(c);
    char line[900]; int o = 0;
    for (int i = 0; i < 26; i++) if (high[i][0]) o += snprintf(line + o, sizeof line - o, " %c %u/%u", 'A' + i, high[i][1], high[i][0]);
    for (int i = 0; i < 26; i++) if (low[i][0]) o += snprintf(line + o, sizeof line - o, " %c %u/%u", 'a' + i, low[i][1], low[i][0]);
    fprintf(stderr, "[native] func_015D9E30: %d made-up calls, %u of another velocity; by step, different/met:%s\n", n, all, line);
}
#endif
#else
extern "C" int desnx_nat_015D9E30(ppu_context*) { return 0; }
#endif

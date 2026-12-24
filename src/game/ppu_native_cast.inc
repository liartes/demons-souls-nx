/* ppu_native_cast.inc (in ppu_native.cpp) -- the whole of func_0123A228, Havok's cast of a segment through its three-axis
 * sweep (hk3AxisSweep), 2026-12-24. Each character asks for the ground under it several times an image, and each cast goes
 * over every box of the world: with Phalanx and its 38 hoplites it was a quarter of ChrProxyThread (Erista, e_ph_p).
 *
 * The lift zeroed a byte a box, walked the three axes' sorted ends to flip its bits (ppu_native_ray.inc), then read all the
 * bytes again for the boxes that hold the segment's start (7: the three axes). A box's node says where its own two ends
 * stand on each axis, so the byte is had from the node alone, 16 boxes at a time, and those that make 7 are seen on the way:
 * on an axis, a box holds [lo, hi] when its start stands before the first end past hi and its end not before the first end
 * past lo. Then the segment is followed from end to end, as the lift does, with the same roundings.
 *
 * With the caller's own lists of ends (an Aabb cache, input +0x30) the nodes say nothing of them: the lift goes on, and
 * desnx_ray_axes in it. tools/native_patch.py puts the calls in; DESNX_NATIVE_OFF=0123A229: this part only.
 * DESNX_NATIVE_CHECK=1: the lift does the work, what it asked and was told is kept, and the native version is then run on
 * the same segment with those answers: it must ask for the same boxes in the same order and end at the same place. */
#if defined(__aarch64__)
enum { CAST_ASKED = 512 };
struct cast_in { uint32_t nodes, n, axes, self, in, toc, lo[3], hi[3]; float near_[3], far_[3], best; };
struct cast_rec { cast_in q; uint32_t on, n, k, bad, who[CAST_ASKED]; float got[CAST_ASKED]; uint32_t calls, differ, lists; uint8_t* b; uint32_t room; };
static __thread cast_rec* t_cast;

static inline float cast_f(uint32_t ea) { const uint32_t v = g32(ea); float f; memcpy(&f, &v, 4); return f; }

/* the first of the ends 1 .. cnt-1 whose value is past v (the last one is the world's own, past everything) */
static inline uint32_t cast_past(const uint8_t* e, uint32_t cnt, uint32_t v)
{
    const uint32_t w = v << 16 | 0xFFFFu;
    uint32_t at = 1, len = cnt - 2u;
    while (len) {
        const uint32_t half = len >> 1, le = ray_end(e + 4u * (at + half)) <= w;
        at = le ? at + half + 1u : at;
        len = le ? len - half - 1u : half;
    }
    return at;
}

/* four nodes: { min y, min z, max y, max z, min x, max x, the handle }, 16 bits each but the last; a bit an axis */
static inline uint16x8_t cast_four(const uint8_t* p, uint16x8_t t0, uint16x8_t t1, uint16x8_t t2)
{
    static const uint16_t k_odd[8] = { 0, 0xFFFF, 0, 0xFFFF, 0, 0xFFFF, 0, 0xFFFF }, k_yz[8] = { 2, 4, 2, 4, 2, 4, 2, 4 }, k_x[8] = { 1, 0, 1, 0, 1, 0, 1, 0 };
    const uint32x4x4_t w = vld4q_u32((const uint32_t*)p);
#define CAST_BE(v) vreinterpretq_u16_u8(vrev16q_u8(vreinterpretq_u8_u32(v)))
    const uint16x8_t yz = vandq_u16(vcgtq_u16(t0, CAST_BE(w.val[0])), vcgtq_u16(t1, vmvnq_u16(CAST_BE(w.val[1]))));
    const uint16x8_t xx = vcgtq_u16(t2, veorq_u16(CAST_BE(w.val[2]), vld1q_u16(k_odd)));
#undef CAST_BE
    const uint16x8_t x = vandq_u16(xx, vreinterpretq_u16_u8(vrev32q_u8(vrev16q_u8(vreinterpretq_u8_u16(xx)))));
    return vorrq_u16(vandq_u16(yz, vld1q_u16(k_yz)), vandq_u16(x, vld1q_u16(k_x)));
}

static inline uint32_t cast_least(const float* t)   /* (of two equal, the later) */
{
    uint32_t k = 0; float v = t[0];
    if (v >= t[1]) { v = t[1]; k = 1; }
    if (v >= t[2]) k = 2;
    return k;
}

static float cast_ask(ppu_context* ctx, uint32_t coll, uint32_t handle, float best, cast_rec* again)
{
    float f;
    if (__builtin_expect(again != 0, 0)) {
        const uint32_t k = again->k++;
        if (k >= again->n || again->who[k] != handle) { again->bad = 1; return best; }
        f = again->got[k];
    } else {
        ctx->gpr[3] = coll; ctx->gpr[4] = handle; ctx->gpr[5] = 0;
        ez_call(ctx, g32(g32(coll) + 8u));
        f = (float)ctx->fpr[1];
    }
    return best - f >= 0.0f ? f : best;
}

static float cast_go(ppu_context* ctx, const cast_in* q, uint8_t* b, uint32_t coll, cast_rec* again)
{
    const uint32_t nodes = q->nodes, n = q->n;
    const uint8_t *in[3], *past[3];
    uint16_t at_in[3], at_past[3];
    for (uint32_t i = 0; i < 3; i++) {
        const uint8_t* const e = vm_base + g32(q->axes + 12u * i);
        const uint32_t cnt = g32(q->axes + 12u * i + 4u), a = cast_past(e, cnt, q->lo[i]), z = cast_past(e, cnt, q->hi[i]);
        in[i] = e + 4u * a; past[i] = e + 4u * z;
        at_in[i] = (uint16_t)(0u - a); at_past[i] = (uint16_t)z;   /* (max >= a: ~max < 65536 - a) */
    }
    const uint16_t t0_[8] = { at_past[1], at_past[2], at_past[1], at_past[2], at_past[1], at_past[2], at_past[1], at_past[2] };
    const uint16_t t1_[8] = { at_in[1], at_in[2], at_in[1], at_in[2], at_in[1], at_in[2], at_in[1], at_in[2] };
    const uint16_t t2_[8] = { at_past[0], at_in[0], at_past[0], at_in[0], at_past[0], at_in[0], at_past[0], at_in[0] };
    float best = q->best;
    for (uint32_t i = 0; i < n; i += 16) {
        const uint16x8_t t0 = vld1q_u16(t0_), t1 = vld1q_u16(t1_), t2 = vld1q_u16(t2_);
        const uint8_t* p = vm_base + nodes + 16u * i;
        uint8_t last[256];
        if (__builtin_expect(n - i < 16u, 0)) { memset(last, 0, sizeof last); memcpy(last, p, 16u * (n - i)); p = last; }
        const uint16x8_t u = vpaddq_u16(cast_four(p, t0, t1, t2), cast_four(p + 64, t0, t1, t2));
        const uint16x8_t v = vpaddq_u16(cast_four(p + 128, t0, t1, t2), cast_four(p + 192, t0, t1, t2));
        const uint8x16_t r = vuzp1q_u8(vreinterpretq_u8_u16(u), vreinterpretq_u8_u16(v));
        vst1q_u8(b + i, r);
        uint64_t hit = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(vceqq_u8(r, vdupq_n_u8(7))), 4)), 0);
        if (!i) { hit &= ~0xFull; b[0] = 0; }   /* (the first box is the world's) */
        while (hit) {
            const uint32_t k = (uint32_t)__builtin_ctzll(hit) >> 2;
            hit &= ~(0xFull << (4u * k));
            const uint32_t h = g32(nodes + 16u * (i + k) + 0xCu);
            if (!(h & 1u)) best = cast_ask(ctx, coll, h, best, again);
        }
    }

    const uint32_t toc = q->toc;
    const float one = cast_f(toc + 0x58u), least = cast_f(toc + 0xD4u), never = cast_f(toc + 0xC0u), gone = cast_f(toc + 0xD0u);
    const float slack = cast_f(g32(toc + 0xBCu) + 0x18u), sub = cast_f(q->self + 0xDCu);
    float inv[3], off_in[3], off_past[3], t_in[3], t_past[3];
    uint32_t flag_in[3], flag_past[3];
    intptr_t step[3];
    for (uint32_t i = 0; i < 3; i++) {
        const float s = cast_f(q->self + 0x60u + 4u * i), o = cast_f(q->self + 0x40u + 4u * i), to = cast_f(q->in + 0x10u + 4u * i);
        const float d = nofuse(s * nofuse(to - cast_f(q->in + 4u * i))), len = fabsf(d);
        float nr = q->near_[i], fr = q->far_[i];
        if (d > least) { step[i] = 4; flag_past[i] = 1; flag_in[i] = 0; }
        else {
            const uint8_t* const p = in[i]; in[i] = past[i] - 4; past[i] = p - 4;
            const float f = nr; nr = fr; fr = f;
            step[i] = -4; flag_past[i] = 0; flag_in[i] = 1;
        }
        const float a = nofuse(o + nr), z = nofuse(o + fr);
        if (nofuse(nofuse(a * s) * slack) > len || nofuse(nofuse(s * nofuse(o + to)) * slack) > len) {
            inv[i] = 0.0f; off_in[i] = off_past[i] = never;
        } else {
            inv[i] = one / d;
            off_in[i] = nofuse(inv[i] * (float)fma((double)a, (double)s, -(double)sub));
            off_past[i] = nofuse(inv[i] * (float)fma((double)z, (double)s, -(double)sub));
        }
        t_in[i] = (float)fma((double)(ray_end(in[i]) >> 16), (double)inv[i], -(double)off_in[i]);
        t_past[i] = (float)fma((double)(ray_end(past[i]) >> 16), (double)inv[i], -(double)off_past[i]);
    }
    b[0] = 8;
    uint32_t ki = cast_least(t_in), kp = cast_least(t_past);
    for (;;) {
        if (t_past[kp] < t_in[ki]) {               /* the next end met lets a box in */
            const uint32_t i = kp, bit = 1u << i;
            if (best < t_past[i]) break;
            const uint8_t* p = past[i];
            uint32_t w = ray_end(p), next;
            for (;;) {
                const uint32_t box = w & 0xFFFFu, r = (flag_past[i] ^ (w >> 16 & 1u)) ? bit : 0u, is = b[box] ^ r;
                b[box] = (uint8_t)is;
                if (is > 6u && r) {
                    if (!box) { t_past[i] = gone; goto past_done; }
                    const uint32_t h = g32(nodes + 16u * box + 0xCu);
                    if (!(h & 1u)) best = cast_ask(ctx, coll, h, best, again);
                }
                p += step[i]; next = ray_end(p);
                if ((next ^ w) >> 16) break;
                w = next;
            }
            past[i] = p;
            t_past[i] = nofuse(nofuse(nofuse((float)(next >> 16) * inv[i]) + 0.0f) - off_past[i]);
past_done:
            kp = cast_least(t_past);
        } else {                                   /* lets one out */
            const uint32_t i = ki, bit = 1u << i;
            if (best < t_in[i]) break;
            const uint8_t* p = in[i];
            uint32_t w = ray_end(p), next;
            for (;;) {
                const uint32_t box = w & 0xFFFFu, is = b[box] ^ ((flag_in[i] ^ (w >> 16 & 1u)) ? bit : 0u);
                b[box] = (uint8_t)is;
                if (is > 8u) { t_in[i] = gone; goto in_done; }
                p += step[i]; next = ray_end(p);
                if ((next ^ w) >> 16) break;
                w = next;
            }
            in[i] = p;
            t_in[i] = nofuse(nofuse(nofuse((float)(next >> 16) * inv[i]) + 0.0f) - off_in[i]);
in_done:
            ki = cast_least(t_in);
        }
    }
    return best;
}

/* The constants the lift reads for its shuffles and bits are those written here (they are the program's own). */
static int cast_known(uint32_t toc)
{
    int ok = g32(g32(toc + 0x5Cu) & ~0xFu) == 16u && g32(g32(toc + 0xD8u) & ~0xFu) == 0x04050607u && g32(g32(toc + 0xE0u) & ~0xFu) == 0x08090A0Bu;
    for (uint32_t i = 0; i < 3; i++) {
        ok &= g32((g32(toc + 0xDCu) & ~0xFu) + 4u * i) == i && g32(g32(toc + 0x54u) + 4u * i) == 1u << i;
        for (uint32_t j = 0; j < 3; j++) ok &= g32((g32(toc + 0x60u) & ~0xFu) + 16u * i + 4u * j) == (i == j ? ~0u : 0u);
    }
    fprintf(stderr, "[native] func_0123A228, the whole cast: %s\n", ok ? "its constants are known" : "other constants, left to the lift");
    return ok;
}

/* at loc_0123A428: r3 the bytes, r18 the input, r20 the collector, r23 the sweep. 1: done, to loc_0123B238. */
extern "C" int desnx_ray_cast(ppu_context* ctx)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) on = nat_on(0x0123A228u) && nat_on(0x0123A229u) && cast_known((uint32_t)ctx->gpr[2]);
    if (!on) return 0;
    const uint32_t bits = (uint32_t)ctx->gpr[3], sp = (uint32_t)ctx->gpr[1], in = (uint32_t)ctx->gpr[18], self = (uint32_t)ctx->gpr[23];
    const uint32_t n = g32(self + 0xA4u), len = (n >> 4) * 16u + 16u;
    const int chk = nat_check();
    if (g32(in + 0x30u) || !n || n >= 1u << 16) {
        if (chk && t_cast) t_cast->lists++;
        return 0;
    }
    for (uint32_t p = bits >> VM_CARD_SHIFT; p <= (bits + len - 1u) >> VM_CARD_SHIFT; p++) if (g_vm_pages.ask[p]) return 0;
    cast_in q;
    q.nodes = g32(self + 0xA0u); q.n = n; q.axes = self + 0xACu; q.self = self; q.in = in; q.toc = (uint32_t)ctx->gpr[2];
    q.best = cast_f(q.toc + 0x58u);
    for (uint32_t i = 0; i < 3; i++) {
        if (g32(q.axes + 12u * i + 4u) - 3u > 65532u) return 0;
        q.lo[i] = g32(sp + 0x160u + 4u * i); q.hi[i] = g32(sp + 0xF0u + 4u * i);
        q.near_[i] = cast_f(sp + 0xD0u + 4u * i); q.far_[i] = cast_f(sp + 0xE0u + 4u * i);
    }
    if (__builtin_expect(chk, 0)) {
        if (!t_cast && !(t_cast = (cast_rec*)calloc(1, sizeof(cast_rec)))) return 0;
        cast_rec* const c = t_cast;
        if (c->on) return 0;
        if (c->room < len) { free(c->b); c->room = (c->b = (uint8_t*)malloc(len)) ? len : 0u; if (!c->room) return 0; }
        c->q = q; c->on = 1; c->n = c->k = c->bad = 0;
        return 0;
    }
    cast_go(ctx, &q, vm_base + bits, (uint32_t)ctx->gpr[20], 0);
    vm_card_mark_range(bits, len);
    return 1;
}
extern "C" void desnx_ray_asks(ppu_context* ctx, int told)   /* (checking) before and after each of the lift's questions */
{
    cast_rec* const c = t_cast;
    if (__builtin_expect(!c || !c->on, 1)) return;
    if (!told) { if (c->on == 1 && c->n < CAST_ASKED) c->who[c->n] = (uint32_t)ctx->gpr[4]; c->on++; return; }
    if (--c->on != 1) return;                    /* (a cast within a question) */
    if (c->n < CAST_ASKED) c->got[c->n] = (float)ctx->fpr[1];
    c->n++;
}
extern "C" void desnx_ray_cast_post(ppu_context* ctx)        /* (checking) at loc_0123B238 */
{
    cast_rec* const c = t_cast;
    if (__builtin_expect(!c || c->on != 1, 1)) return;
    c->on = 0;
    if (c->n > CAST_ASKED) return;
    const float best = cast_go(ctx, &c->q, c->b, 0, c);
    const int bad = c->bad || c->k != c->n || best != (float)ctx->fpr[31];
    c->calls++; c->differ += (uint32_t)bad;
    if ((bad && c->differ <= 20) || !(c->calls & (c->calls - 1u)))
        fprintf(stderr, "[native] %s: func_0123A228, the whole cast, %u calls, %u differed, %u with the caller's lists (this one: %u boxes, asked %u of %u, %g for %g)\n",
                bad ? "differs" : c->differ ? "count" : "same", c->calls, c->differ, c->lists, c->q.n, c->k, c->n, (double)best, ctx->fpr[31]);
}

/* func_01237F50, the same for several segments from one point (hk3AxisSweep::castRayGroup): only its first part here, the
 * boxes that hold the point. A byte a box again, each axis' bit in both halves of it (0x77: inside), and for each axis the
 * first end past the point, left in its frame at +0x84. At loc_012380D0: r25 the bytes, r22 the nodes' array, r17 the
 * input (its own lists at +0x1C), the point at sp +0xF0. 1: done, to loc_012383D0. */
static __thread struct { uint8_t *want, *was; uint32_t room, len, bits, sp, at[3], calls, differ, moved, nodes, n; } t_from;
extern "C" int desnx_ray_from(ppu_context* ctx)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) on = nat_on(0x01237F50u);
    const uint32_t bits = (uint32_t)ctx->gpr[25], arr = (uint32_t)ctx->gpr[22], sp = (uint32_t)ctx->gpr[1];
    const uint32_t nodes = g32(arr), n = g32(arr + 4u), len = (n >> 4) * 16u + 16u;
    if (!on || g32((uint32_t)ctx->gpr[17] + 0x1Cu) || !n || n >= 1u << 16) return 0;
    for (uint32_t p = bits >> VM_CARD_SHIFT; p <= (bits + len - 1u) >> VM_CARD_SHIFT; p++) if (g_vm_pages.ask[p]) return 0;
    uint32_t at[3], ea[3];
    for (uint32_t i = 0; i < 3; i++) {
        const uint32_t e = g32(arr + 0xCu + 12u * i), cnt = g32(arr + 0x10u + 12u * i);
        if (cnt - 3u > 65532u) return 0;
        at[i] = cast_past(vm_base + e, cnt, g32(sp + 0xF0u + 4u * i)); ea[i] = e + 4u * at[i];
    }
    uint8_t* b = vm_base + bits;
    const int chk = nat_check();
    if (__builtin_expect(chk, 0)) {
        if (t_from.room < len) {
            free(t_from.want); t_from.room = (t_from.want = (uint8_t*)malloc(len + 16u * len)) ? len : 0u;
            if (!t_from.room) return 0;
        }
        t_from.was = t_from.want + t_from.room; t_from.nodes = nodes; t_from.n = n; memcpy(t_from.was, vm_base + nodes, 16u * n);
        b = t_from.want; t_from.len = len; t_from.bits = bits; t_from.sp = sp; memcpy(t_from.at, ea, sizeof ea);
    }
    const uint32_t past_yz = (at[1] & 0xFFFFu) | at[2] << 16, in_yz = (0u - at[1] & 0xFFFFu) | (0u - at[2]) << 16, x = (at[0] & 0xFFFFu) | (0u - at[0]) << 16;
    const uint16x8_t t0 = vreinterpretq_u16_u32(vdupq_n_u32(past_yz)), t1 = vreinterpretq_u16_u32(vdupq_n_u32(in_yz)), t2 = vreinterpretq_u16_u32(vdupq_n_u32(x));
    for (uint32_t i = 0; i < n; i += 16) {
        const uint8_t* p = vm_base + nodes + 16u * i;
        uint8_t last[256];
        if (__builtin_expect(n - i < 16u, 0)) { memset(last, 0, sizeof last); memcpy(last, p, 16u * (n - i)); p = last; }
        const uint16x8_t u = vpaddq_u16(cast_four(p, t0, t1, t2), cast_four(p + 64, t0, t1, t2));
        const uint16x8_t v = vpaddq_u16(cast_four(p + 128, t0, t1, t2), cast_four(p + 192, t0, t1, t2));
        const uint8x16_t r = vuzp1q_u8(vreinterpretq_u8_u16(u), vreinterpretq_u8_u16(v));
        vst1q_u8(b + i, vorrq_u8(r, vshlq_n_u8(r, 4)));
    }
    if (!(n & 15u)) memset(b + n, 0, 16);            /* (the lift reads up to four bytes past the last box) */
    b[0] = 0;                                        /* the world's own box */
    if (__builtin_expect(chk, 0)) return 0;
    for (uint32_t i = 0; i < 3; i++) p32(sp + 0x84u + 4u * i, ea[i]);
    vm_card_mark_range(bits, len);
    return 1;
}
extern "C" void desnx_ray_from_post(void)                    /* (checking) at loc_012383D0 */
{
    if (__builtin_expect(!t_from.len, 1)) return;
    const uint8_t* const got = vm_base + t_from.bits;
    uint32_t bytes = 0, ends = 0, first = 0, boxes = 0;
    for (uint32_t i = t_from.len; i-- > 0;) if (got[i] != t_from.want[i]) { bytes++; first = i; }
    for (uint32_t i = 0; i < 3; i++) ends += g32(t_from.sp + 0x84u + 4u * i) != t_from.at[i];
    t_from.len = 0; t_from.calls++;
    const int bad = bytes || ends;
    if (bad) {                                               /* ChrProxyThread moves boxes meanwhile: not a difference */
        for (uint32_t i = 0; i < t_from.n; i++) boxes += memcmp(vm_base + t_from.nodes + 16u * i, t_from.was + 16u * i, 12) != 0;
        if (boxes) t_from.moved++; else t_from.differ++;
    }
    if ((bad && t_from.differ + t_from.moved <= 20) || !(t_from.calls & (t_from.calls - 1u)))
        fprintf(stderr, "[native] %s: func_01237F50's boxes, %u calls, %u differed, %u moved meanwhile (this one: %u bytes, the first %u: %02X for %02X, %u ends; %u boxes moved)\n",
                bad ? boxes ? "moved" : "differs" : t_from.differ ? "count" : "same", t_from.calls, t_from.differ, t_from.moved, bytes, first, t_from.want[first], got[first], ends, boxes);
}
#else
extern "C" int desnx_ray_from(ppu_context*) { return 0; }
extern "C" void desnx_ray_from_post(void) {}
extern "C" int desnx_ray_cast(ppu_context*) { return 0; }
extern "C" void desnx_ray_asks(ppu_context*, int) {}
extern "C" void desnx_ray_cast_post(ppu_context*) {}
#endif

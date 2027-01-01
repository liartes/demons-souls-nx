/* ppu_native_model.inc : what HighGraphics sets up for each model before its meshes (func_000F2FD8 and what it calls):
 * the camera's matrices, the shadow cascade the model's box is in, the lights, the fog, the point lights near it. */

#if defined(__aarch64__)
/* A record of the game's (lights, fog) decoded: the same bytes give the same vectors, and the game decodes the few
 * records of an area again for every model. Kept a thread by the record's address, with the bytes they were made from,
 * looked at each time. The lift makes them the first time (its sines); desnx_nat_post keeps what it wrote. */
enum { MEMO_ROWS = 256, MEMO_IN = 0xA0, MEMO_OUT = 0xC0 };
struct nat_memo_row { uint32_t fn, a, pad[2]; uint8_t in[MEMO_IN], out[MEMO_OUT]; };
static __thread nat_memo_row* t_memo_rows;
static __thread struct { nat_memo_row* row; uint32_t fn, a, na, b, nb, out, n; } t_memo;   /* what the lift is making */
static inline nat_memo_row* nat_memo_at(uint32_t fn, uint32_t a)
{
    if (__builtin_expect(!t_memo_rows, 0) && !(t_memo_rows = (nat_memo_row*)calloc(MEMO_ROWS, sizeof *t_memo_rows))) return NULL;
    return &t_memo_rows[((a >> 2) * 2654435761u ^ fn * 0x9E3779B9u) >> 24];
}
/* fn's vectors for na bytes at a and nb at b, or NULL. */
static inline const uint8_t* nat_memo_find(uint32_t fn, uint32_t a, uint32_t na, uint32_t b, uint32_t nb)
{
    const nat_memo_row* const r = nat_memo_at(fn, a);
    return r && r->fn == fn && r->a == a && !memcmp(r->in, vm_base + a, na) && (!nb || !memcmp(r->in + na, vm_base + b, nb)) ? r->out : NULL;
}
/* In fn's native version: n bytes at out from what was kept (1), or the lift is to make them (0). */
static inline int nat_memo(uint32_t fn, uint32_t a, uint32_t na, uint32_t b, uint32_t nb, uint32_t out, uint32_t n)
{
    const uint8_t* const v = nat_memo_find(fn, a, na, b, nb);
    if (v) {
        if (t_chk) { for (uint32_t i = 0; i < n; i += 16u) nat_j(out + i, v + i, 16); }
        else { memcpy(vm_base + out, v, n); vm_card_mark_range(out, n); }
        return 1;
    }
    nat_memo_row* const r = nat_memo_at(fn, a);
    if (!r) return 0;
    r->fn = 0; r->a = a; memcpy(r->in, vm_base + a, na); if (nb) memcpy(r->in + na, vm_base + b, nb);
    t_memo.row = r; t_memo.fn = fn; t_memo.a = a; t_memo.na = na; t_memo.b = b; t_memo.nb = nb; t_memo.out = out; t_memo.n = n;
    t_memo_addr = fn;
    return 0;
}
static __attribute__((noinline, cold)) void nat_memo_keep(void)
{
    nat_memo_row* const r = t_memo.row;
    t_memo_addr = 0;
    if (memcmp(r->in, vm_base + t_memo.a, t_memo.na) || (t_memo.nb && memcmp(r->in + t_memo.na, vm_base + t_memo.b, t_memo.nb))) return;
    memcpy(r->out, vm_base + t_memo.out, t_memo.n);
    r->fn = t_memo.fn;
}
/* A case left to the lift, nothing written: checking, what the lift calls is then compared for itself. */
#define NAT_LEAVE() do { t_chk = 0; return 0; } while (0)

static inline float32x4_t nat_hv(const uint8_t* b) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(b))); }
/* The record i of a bank (obj +0x10; how many at +0xA, 12 bytes an entry from +0x30, the record's offset at +4), or 0. */
static inline uint32_t nat_record(uint32_t bank, uint32_t i)
{
    if (g16(bank + 0xAu) <= i) return 0;
    const uint32_t at = bank + 0x30u + 12u * i + 4u;
    return bank + g32(at);
}
/* func_005EDF08: a colour, four integers r g b a: r a/100 / 255.., and w. */
static inline float32x4_t nat_colour(uint32_t rec, float hundredth, float full, float w)
{
    const int32x4_t v = vreinterpretq_s32_u8(vrev32q_u8(vld1q_u8(vm_base + rec)));
    const float32x4_t f = vcvtq_f32_s32(v);
    const float s = nofuse(vgetq_lane_f32(f, 3) * hundredth);
    return vsetq_lane_f32(w, vdivq_f32(vmulq_n_f32(f, s), vdupq_n_f32(full)), 3);
}

/* func_005EE350 (obj, out, i): the twelve vectors of lights i. */
static inline int nat_light_set(uint32_t toc, uint32_t obj, uint32_t i, float32x4_t* L)
{
    const uint32_t bank = g32(obj + 0x10u), type = g16(bank + 8u);
    const uint32_t rec = type == 2u || type == 3u ? nat_record(bank, i) : 0;
    if (rec) {
        const uint8_t* const v = nat_memo_find(0x005EE350u, rec, 0xA0u, 0, 0);
        if (!v) return 0;
        for (uint32_t k = 0; k < 12u; k++) L[k] = nat_hv(v + 16u * k);
        return 1;
    }
    const uint32_t base = g32(toc - 0x7540u);
    const float32x4_t dir = gv(g32(base - 0x7F88u)), col = gv(g32(base - 0x7F84u));
    for (uint32_t k = 0; k < 12u; k++) L[k] = k < 3u || k == 10u ? dir : col;
    return 1;
}
NATIVE(005EE350)
{
    NAT_GATE(005EE350);
    const uint32_t bank = g32((uint32_t)ctx->gpr[3] + 0x10u), out = (uint32_t)ctx->gpr[4], type = g16(bank + 8u);
    const uint32_t rec = type == 2u || type == 3u ? nat_record(bank, (uint32_t)ctx->gpr[5]) : 0;
    if (!rec || (out & 15u)) return 0;
    if (!nat_memo(0x005EE350u, rec, 0xA0u, 0, 0, out, 0xC0u)) return 0;
    NAT_DONE();
}

/* func_005EEC20 (obj, out, i, j, w): four more colours, two of record i and two of record j (a bank of type 3). */
static inline void nat_light_more(uint32_t toc, uint32_t obj, uint32_t i, uint32_t j, float w, float32x4_t* C)
{
    const uint32_t base = g32(toc - 0x7540u), bank = g32(obj + 0x10u);
    if (g16(bank + 8u) == 3u) {
        const uint32_t a = nat_record(bank, i), b = i == j ? a : nat_record(bank, j);
        if (a && b) {
            const float h = gf(base - 0x8000u), f = gf(base - 0x7FF8u), one = gf(base - 0x7F80u);
            C[0] = nat_colour(a + 0xA0u, h, f, one); C[1] = nat_colour(a + 0xB0u, h, f, one);
            if (i == j) { C[2] = C[0]; C[3] = C[1]; }
            else { C[2] = nat_colour(b + 0xA0u, h, f, w); C[3] = nat_colour(b + 0xB0u, h, f, w); }
            return;
        }
    }
    C[0] = C[1] = C[2] = C[3] = gv(g32(base - 0x7F50u));
}
NATIVE(005EEC20)
{
    NAT_GATE(005EEC20);
    float32x4_t C[4];
    const uint32_t out = (uint32_t)ctx->gpr[4];
    nat_light_more((uint32_t)ctx->gpr[2], (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[5], (uint32_t)ctx->gpr[6], (float)ctx->fpr[1], C);
    for (uint32_t k = 0; k < 4u; k++) pv(out + 16u * k, C[k]);
    NAT_DONE();
}

/* func_005E8AE0 (obj, out, record): the fog's eight vectors, from the record and four of obj's. */
NATIVE(005E8AE0)
{
    NAT_GATE(005E8AE0);
    const uint32_t obj = (uint32_t)ctx->gpr[3], out = (uint32_t)ctx->gpr[4], rec = (uint32_t)ctx->gpr[5];
    if ((out | obj) & 15u) return 0;
    if (!nat_memo(0x005E8AE0u, rec, 0x40u, obj + 0x20u, 0x40u, out, 0x80u)) return 0;
    NAT_DONE();
}

/* The set S takes the bank of handle h when it has another: its object, and the record it last took (-1 with a new one). */
struct nat_set { uint32_t S, h, obj, last; int fresh; };
static inline nat_set nat_set_open(uint32_t S, uint32_t h)
{
    nat_set s; s.S = S; s.h = h; s.fresh = g32(S + 0x60u) != h;
    s.obj = s.fresh ? nat_handle(g32(S + 4u), h) : g32(S + 0x64u);
    s.last = s.fresh ? 0xFFFFFFFFu : g32(S + 0x68u);
    return s;
}
static inline void nat_set_end(const nat_set* s, uint32_t last)
{
    if (s->fresh) { p32(s->S + 0x60u, s->h); p32(s->S + 0x64u, s->obj); }
    if (s->fresh || last != s->last) p32(s->S + 0x68u, last);
}

/* func_0007AA60 (S, h, p, strength): the lights p names (+4, +6 the two it is between, the same one here). 0: left. */
static inline int nat_set_lights(uint32_t toc, uint32_t S, uint32_t h, uint32_t p, float strength)
{
    static const struct { uint16_t from[2], to[2]; uint8_t l[2]; } pair[6] = {
        { { 0x70, 0xA0 }, { 0x600, 0x630 }, { 0, 3 } }, { { 0x80, 0xB0 }, { 0x610, 0x640 }, { 1, 4 } },
        { { 0x90, 0xC0 }, { 0x620, 0x650 }, { 2, 5 } }, { { 0xD0, 0xE0 }, { 0x660, 0x670 }, { 6, 7 } },
        { { 0xF0, 0x100 }, { 0x5E0, 0x5F0 }, { 8, 9 } }, { { 0x110, 0x120 }, { 0x5C0, 0x5D0 }, { 10, 11 } } };
    static const uint16_t more[4] = { 0x5A0, 0x5B0, 0x580, 0x590 };
    const uint32_t i = (uint32_t)(int32_t)(int16_t)g16(p + 4u), base = g32(toc - 0x7EA8u);
    if (i != (uint32_t)(int32_t)(int16_t)g16(p + 6u)) return 0;
    const nat_set s = nat_set_open(S, h);
    if (s.last == i && gf(S + 0x6Cu) == strength) { nat_set_end(&s, s.last); return 1; }
    float32x4_t L[12], C[4];
    if (!(strength == gf(base - 0x7F98u)) || !nat_light_set(toc, s.obj, i, L)) return 0;
    nat_light_more(toc, s.obj, i, i, gf(base - 0x7F90u), C);
    nat_mark f = nat_mark_open(S, 0x11F0u);
    for (uint32_t k = 0; k < 6u; k++) {
        const float32x4_t a = L[pair[k].l[0]], b = L[pair[k].l[1]];
        if (!nat_differs(gv(S + pair[k].from[0]), a) && !nat_differs(gv(S + pair[k].from[1]), b)) continue;
        nat_mark_put(&f, pair[k].from[0], pair[k].to[0], a); nat_mark_put(&f, pair[k].from[1], pair[k].to[1], b);
    }
    for (uint32_t k = 0; k < 4u; k++)
        if (nat_differs(gv(S + 0x130u + 16u * k), C[k])) nat_mark_put(&f, 0x130u + 16u * k, more[k], C[k]);
    nat_mark_end(&f);
    pf(S + 0x6Cu, strength);
    nat_set_end(&s, i);
    return 1;
}
NATIVE(0007AA60)
{
    NAT_GATE(0007AA60);
    if (!nat_set_lights((uint32_t)ctx->gpr[2], (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5], (float)ctx->fpr[1])) NAT_LEAVE();
    NAT_DONE();
}

/* func_00080068 (S, h, p): the distance fog's range and colour (p +0x14, +0x16). 0: left. */
static inline int nat_set_range(uint32_t toc, uint32_t S, uint32_t h, uint32_t p)
{
    const uint32_t i = (uint32_t)(int32_t)(int16_t)g16(p + 0x14u);
    if (i != (uint32_t)(int32_t)(int16_t)g16(p + 0x16u)) return 0;
    const nat_set s = nat_set_open(S, h);
    if (s.last == i) { nat_set_end(&s, i); return 1; }
    const uint32_t base = g32(toc - 0x7534u), rec = nat_record(g32(s.obj + 0x10u), i);
    float32x4_t a, b;
    if (rec) {   /* (func_005F1C20) */
        const float hundredth = gf(base - 0x8000u), w = nofuse((float)(int32_t)g32(rec + 0xCu) * hundredth);
        const float from = (float)(int32_t)g32(rec), to = (float)(int32_t)g32(rec + 4u);
        a = nat_f4(from, to - from, 0, w);
        b = nat_colour(rec + 0x10u, hundredth, gf(base - 0x7FF8u), w);
    } else { a = gv(g32(base - 0x7FF0u)); b = vdupq_n_f32(0.0f); }
    if (nat_differs(gv(S + 0x70u), a)) {   /* (func_0007F848: the vertex program has 1 / the range) */
        const uint32_t kb = g32(toc - 0x7E98u), P = g32(S + 0x10u);
        pv(S + 0x70u, a);
        if (P) {
            const float y = vgetq_lane_f32(a, 1), none = gf(kb - 0x7F98u);
            p32(P + 0x1Cu, g32(P + 0x1Cu) | 0x01000000u);
            pv(P + 0x6C0u, vsetq_lane_f32(y == none ? none : gf(kb - 0x7FA0u) / y, a, 1));
        }
    }
    if (nat_differs(gv(S + 0x80u), b)) {
        nat_mark f = nat_mark_open(S, 0x11F0u);
        nat_mark_put(&f, 0x80u, 0x6B0u, b);
        nat_mark_end(&f);
    }
    nat_set_end(&s, i);
    return 1;
}
NATIVE(00080068)
{
    NAT_GATE(00080068);
    if (!nat_set_range((uint32_t)ctx->gpr[2], (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5])) NAT_LEAVE();
    NAT_DONE();
}

/* func_00083A90 (S, h, p): the scattering fog's eight vectors (p +0x24, +0x26), all of them when one differs, for the vertex
 * program and the fragment program. 0: left. */
static inline int nat_set_fog(uint32_t toc, uint32_t S, uint32_t h, uint32_t p)
{
    const uint32_t i = (uint32_t)(int32_t)(int16_t)g16(p + 0x24u);
    if (i != (uint32_t)(int32_t)(int16_t)g16(p + 0x26u)) return 0;
    const nat_set s = nat_set_open(S, h);
    if (s.last == i) { nat_set_end(&s, i); return 1; }
    const uint32_t rec = nat_record(g32(s.obj + 0x10u), i);
    float32x4_t V[8];
    if (rec) {
        const uint8_t* const v = nat_memo_find(0x005E8AE0u, rec, 0x40u, s.obj + 0x20u, 0x40u);
        if (!v) return 0;
        for (uint32_t k = 0; k < 8u; k++) V[k] = nat_hv(v + 16u * k);
    } else {   /* (func_005E8E80's own) */
        const uint32_t base = g32(toc - 0x755Cu);
        V[0] = gv(g32(base - 0x7F88u)); V[2] = gv(g32(base - 0x7F84u)); V[3] = gv(g32(base - 0x7F80u));
        V[4] = gv(g32(base - 0x7F7Cu)); V[5] = gv(g32(base - 0x7F78u)); V[7] = gv(g32(base - 0x7F74u));
        V[1] = V[6] = vdupq_n_f32(0.0f);
    }
    int other = 0;
    for (uint32_t k = 0; k < 8u; k++) other |= nat_differs(gv(S + 0x70u + 16u * k), V[k]);
    if (other) {
        /* (func_00082FB0: for both programs. The vertex one's were forgotten up to 0.1.1: every model kept the fog of the
         * last record met for the first time, so a far sky was lost in the scenery's, issue 11) */
        for (uint32_t block = 0x10u; block <= 0x11F0u; block += 0x11E0u) {
            nat_mark f = nat_mark_open(S, block);
            for (uint32_t k = 0; k < 8u; k++) nat_mark_put(&f, 0x70u + 16u * k, 0x6C0u + 16u * k, V[k]);
            nat_mark_end(&f);
        }
    }
    nat_set_end(&s, i);
    return 1;
}
NATIVE(00083A90)
{
    NAT_GATE(00083A90);
    if (!nat_set_fog((uint32_t)ctx->gpr[2], (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5])) NAT_LEAVE();
    NAT_DONE();
}

/* The matrices: four vectors of the set S at from, number (to - 0x40) / 16 on of its block. */
static inline void nat_matrix(uint32_t S, uint32_t from, uint32_t block, uint32_t to, const float32x4_t* m)
{
    if (!(nat_differs(gv(S + from), m[0]) | nat_differs(gv(S + from + 0x10u), m[1]) |
          nat_differs(gv(S + from + 0x20u), m[2]) | nat_differs(gv(S + from + 0x30u), m[3]))) return;
    nat_mark f = nat_mark_open(S, block);
    for (uint32_t k = 0; k < 4u; k++) nat_mark_put(&f, from + 16u * k, to + 16u * k, m[k]);
    nat_mark_end(&f);
}
static inline void nat_matrix_at(uint32_t S, uint32_t from, uint32_t block, uint32_t to, uint32_t ea)
{
    const float32x4_t m[4] = { gv(ea), gv(ea + 0x10u), gv(ea + 0x20u), gv(ea + 0x30u) };
    nat_matrix(S, from, block, to, m);
}
NATIVE(0006D768) { NAT_GATE(0006D768); nat_matrix_at(g32((uint32_t)ctx->gpr[3] + 0x24u), 0x60u, 0x10u, 0x40u, (uint32_t)ctx->gpr[4]); NAT_DONE(); }
NATIVE(0006DE30) { NAT_GATE(0006DE30); nat_matrix_at(g32((uint32_t)ctx->gpr[3] + 0x28u), 0x60u, 0x10u, 0x80u, (uint32_t)ctx->gpr[4]); NAT_DONE(); }
NATIVE(0006DCC0) { NAT_GATE(0006DCC0); nat_matrix_at(g32((uint32_t)ctx->gpr[3] + 0x30u), 0x1E0u, 0x10u, 0x740u, (uint32_t)ctx->gpr[4]); NAT_DONE(); }
NATIVE(0006DB40)
{
    NAT_GATE(0006DB40);
    const uint32_t i = (uint32_t)ctx->gpr[4];
    if (i >= 4u) return 0;
    nat_matrix_at(g32((uint32_t)ctx->gpr[3] + 0x30u), 0x220u + 64u * i, 0x11F0u, 0x900u + 64u * i, (uint32_t)ctx->gpr[5]);
    NAT_DONE();
}
NATIVE(0006D428)
{
    NAT_GATE(0006D428);
    const uint32_t i = (uint32_t)ctx->gpr[4];
    if (i >= 4u) return 0;
    nat_one((uint32_t)ctx->gpr[3], 0x350u + 16u * i, 0xA10u + 16u * i, nat_v2(ctx));
    NAT_DONE();
}
NATIVE(0006D498) { NAT_GATE(0006D498); nat_one((uint32_t)ctx->gpr[3], 0x340u, 0x7F0u, nat_v2(ctx)); NAT_DONE(); }
NATIVE(0006D568) { NAT_GATE(0006D568); nat_one((uint32_t)ctx->gpr[3], 0x320u, 0x7D0u, nat_v2(ctx)); NAT_DONE(); }

/* func_000F0390 (model o): its bones in the world, when they are to be made again (bit 63 of +0x90): each of the list
 * at +0x34 (3x4) through the world's matrix of the same bone ([o+0x2C] +0x90), into the list at +0x44. */
static inline void nat_model_bones(uint32_t toc, uint32_t o)
{
    const uint32_t high = g32(o + 0x90u);
    if (!(high >> 31)) return;
    p32(o + 0x48u, 2);
    const int32_t n = (int32_t)g32(o + 0x3Cu);
    if (n > 0) {
        const uint32_t from = g32(o + 0x40u), world = g32(g32(o + 0x2Cu) + 0x90u), to = g32(o + 0x50u);
        const float32x4_t w = gv(g32(g32(toc - 0x7D58u) - 0x7FA0u)), z = vreinterpretq_f32_u32(vdupq_n_u32(0x80000000u));
        for (uint32_t i = 0; i < (uint32_t)n * 0x30u; i += 0x30u) {
            const float32x4_t b0 = gv(world + i), b1 = gv(world + i + 0x10u), b2 = gv(world + i + 0x20u);
            float32x4_t r[3];
            for (uint32_t k = 0; k < 3u; k++) {
                const float32x4_t a = gv(from + i + 16u * k);
                r[k] = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(z, b0, a, 0), b1, a, 1), b2, a, 2), w, a, 3);
            }
            for (uint32_t k = 0; k < 3u; k++) pv(to + i + 16u * k, r[k]);
        }
    }
    p32(o + 0x90u, high & 0x7FFFFFFFu);
}
NATIVE(000F0390) { NAT_GATE(000F0390); nat_model_bones((uint32_t)ctx->gpr[2], (uint32_t)ctx->gpr[3]); NAT_DONE(); }

/* func_00024540: the models are drawn about the camera (a byte of the game's). */
static inline int nat_about(uint32_t toc) { return vm_base[g32(g32(g32(toc - 0x7F78u) - 0x8000u)) + 0x6F0u] != 0; }

/* The point light h (its own getter writes its place and colour), or none. sets: the shaders' sets of parameters. */
static inline void nat_point(ppu_context* ctx, uint32_t toc, uint32_t sets, uint32_t h, int about, float32x4_t* at, float32x4_t* colour)
{
    if (!h) { *at = vdupq_n_f32(0.0f); *colour = gv(g32(g32(toc - 0x7EE0u) - 0x7F98u)); return; }
    const uint64_t r1 = ctx->gpr[1];
    const uint32_t two = (uint32_t)r1 - 0x40u;
    vm_write64_stk(r1 - 0xC0, r1); ctx->gpr[1] = r1 - 0xC0;
    nat_vcall<6>(ctx, nat_handle(g32(sets + 4u), h), 0x34u, two);
    ctx->gpr[1] = r1;
    *at = gv(two); *colour = gv(two + 0x10u);
    if (about && nat_about(toc)) *at = vaddq_f32(*at, gv(g32(sets + 0x1Cu) + 0x1B0u));
}
/* func_0006E808 (o, handles, about): the four point lights near the model, their place and colour, or none. */
static inline int nat_points(ppu_context* ctx, uint32_t toc, uint32_t o, uint32_t handles, int about)
{
    const uint32_t S = g32(o + 0x3Cu);
    nat_mark f = nat_mark_open(S, 0x11F0u);
    for (uint32_t i = 0; i < 4u; i++) {
        const uint32_t h = g32(handles + 4u * i);
        float32x4_t at, colour;
        if (h && t_chk) return 0;
        nat_point(ctx, toc, o, h, about, &at, &colour);
        if (!nat_differs(gv(S + 0x60u + 16u * i), at) && !nat_differs(gv(S + 0xA0u + 16u * i), colour)) continue;
        nat_mark_put(&f, 0x60u + 16u * i, 0x740u + 16u * i, at); nat_mark_put(&f, 0xA0u + 16u * i, 0x780u + 16u * i, colour);
    }
    nat_mark_end(&f);
    return 1;
}
NATIVE(0006E808)
{
    const uint32_t handles = (uint32_t)ctx->gpr[4];
    if (nat_check() && (g32(handles) | g32(handles + 4u) | g32(handles + 8u) | g32(handles + 0xCu))) return 0;
    NAT_GATE(0006E808);
    nat_points(ctx, (uint32_t)ctx->gpr[2], (uint32_t)ctx->gpr[3], handles, ((uint32_t)ctx->gpr[5] & 0xFFu) != 0);
    NAT_DONE();
}

/* The one shadow cascade the box lo hi is all in, by its depths in the view (rows m) against the cascades' ends z; -1:
 * across two of them, past the last or an empty box. (In func_000F2FD8; k its constants.) */
static inline int nat_cascade(uint32_t k, uint32_t view, uint32_t box, float32x4_t z)
{
    const float32x4_t lo = gv(box), hi = gv(box + 0x10u);
    if (vmaxvq_u32(vsetq_lane_u32(0, vcgtq_f32(lo, hi), 3))) return -1;
    const float32x4_t m0 = gv(view + 0x50u), m1 = gv(view + 0x60u), m2 = gv(view + 0x70u), m3 = gv(view + 0x80u);
    const float32x4_t unit = gv(g32(k - 0x7FA8u)), zero = gv(g32(k - 0x7F80u));
    const uint32x4_t xyz = vreinterpretq_u32_f32(gv(g32(k - 0x7F38u))), last = vreinterpretq_u32_f32(gv(g32(k - 0x7FA4u)));
    const float32x4_t d = vsubq_f32(hi, lo), p = vbslq_f32(xyz, lo, unit);
    const float32x4_t neg = vreinterpretq_f32_u32(vdupq_n_u32(0x80000000u));
    const float32x4_t at = vaddq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(neg, m0, p, 0), m2, p, 2),
                                     vfmaq_laneq_f32(vfmaq_laneq_f32(neg, m1, p, 1), m3, p, 3));
    const float32x4_t x = vfmaq_laneq_f32(neg, m0, d, 0), y = vfmaq_laneq_f32(neg, m1, d, 1), q = vfmaq_laneq_f32(neg, m2, d, 2);
    const uint32x4_t cx = vcgtq_f32(zero, x), cy = vcgtq_f32(zero, y), cq = vcgtq_f32(zero, q);
    const float32x4_t up = vaddq_f32(vaddq_f32(vbslq_f32(cx, zero, x), vbslq_f32(cy, zero, y)), vbslq_f32(cq, zero, q));
    const float32x4_t down = vaddq_f32(vaddq_f32(vbslq_f32(cx, x, zero), vbslq_f32(cy, y, zero)), vbslq_f32(cq, q, zero));
    const float32x4_t first = vbslq_f32(last, unit, at);
    const float far_ = vgetq_lane_f32(vbslq_f32(last, unit, nat_vmax(first, vaddq_f32(at, up))), 2);
    const float near_ = vgetq_lane_f32(vbslq_f32(last, unit, nat_vmin(first, vaddq_f32(at, down))), 2);
    const float e[4] = { vgetq_lane_f32(z, 0), vgetq_lane_f32(z, 1), vgetq_lane_f32(z, 2), vgetq_lane_f32(z, 3) };
    if (!(e[0] <= near_)) return e[1] > far_ ? 0 : -1;
    for (int i = 0; i < 3; i++) {
        if (e[i + 1] > far_) return i;
        if (!(e[i + 1] <= near_)) return -1;
    }
    return 3;
}

/* The model's parameters in its frame, P (0x90 bytes, func_000F98C8's), and the four point lights' handles under them. */
enum { MODEL_FRAME = 0x180, MODEL_LIGHTS = 0x80, MODEL_P = 0xC0 };
static inline void h32(uint8_t* to, uint32_t v) { v = __builtin_bswap32(v); memcpy(to, &v, 4); }
static inline void hv(uint8_t* to, float32x4_t v) { vst1q_u8(to, vrev32q_u8(vreinterpretq_u8_f32(v))); }
#define NAT_SUB(fn, ...) do { nat_frame f_(ctx); __VA_ARGS__; fn(ctx); DRAIN_TRAMPOLINE(ctx); } while (0)
static __attribute__((noinline)) void nat_model_draw(ppu_context* ctx, uint32_t o, uint32_t P)
{
    nat_frame f(ctx);
    const uint32_t what = g32(o + 0x2Cu), d = g32(g32(what) + 0xCu);
    ctx->gpr[3] = what; ctx->gpr[4] = P; ctx->gpr[5] = o + 0x34u; ctx->gpr[6] = o + 0x44u;
    ctx->ctr = g32(d); ctx->gpr[2] = g32(d + 4u);
    PS3_ICALL_SITE(ctx); DRAIN_TRAMPOLINE(ctx);
}
static void nat_model_params(uint32_t o, uint32_t dev, uint32_t k, uint32_t lights, uint8_t* p)
{
    const uint32_t m = g32(o + 0x18u), bits = vm_base[o + 0x30u];
    memset(p, 0, 0x90);
    h32(p, dev); h32(p + 8, g32(o + 0x94u)); h32(p + 0xC, g16(o + 0x98u)); h32(p + 0x10, g32(m + 0x50u));
    p[0x14] = bits >> 5 & 1u;
    p[0x15] = !g32(lights) ? 0 : !g32(lights + 4u) ? 1 : !g32(lights + 8u) ? 2 : !g32(lights + 0xCu) ? 3 : 4;
    hv(p + 0x20, gv(o + 0xF0u));
    h32(p + 0x30, g32(m + 0x1A0u)); h32(p + 0x34, g32(m + 0x1A4u));
    h32(p + 0x38, (uint32_t)(int32_t)(int16_t)g16(o + 0xA4u)); h32(p + 0x3C, (uint32_t)(int32_t)(int16_t)g16(o + 0xA6u));
    h32(p + 0x40, g32(o + 0xA8u));
    hv(p + 0x50, gv(g32(k - 0x7F80u))); hv(p + 0x60, gv(g32(k - 0x7FA8u))); hv(p + 0x70, gv(m + 0x180u));
    p[0x81] = bits >> 2 & 1u;
    h32(p + 0x84, vm_base[o + 0x32u]);
}
/* The world to the screen (func_000F2FD8): the rows b through the view's at view +0x90. */
static inline void nat_model_view(uint32_t view, uint32_t b, float32x4_t* both)
{
    const float32x4_t a0 = gv(view + 0x90u), a1 = gv(view + 0xA0u), a2 = gv(view + 0xB0u), a3 = gv(view + 0xC0u);
    const float32x4_t neg = vreinterpretq_f32_u32(vdupq_n_u32(0x80000000u));
    for (uint32_t i = 0; i < 4u; i++) {
        const float32x4_t r = gv(b + 16u * i);
        both[i] = vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(vfmaq_laneq_f32(neg, a0, r, 0), a1, r, 1), a2, r, 2), a3, r, 3);
    }
}
/* The states of sampler 7, the sky's texture. */
static const struct { uint8_t k; int8_t v; } nat_sky[10] = { { 5, 2 }, { 4, 2 }, { 6, 2 }, { 8, 0 }, { 9, 0 }, { 0, 3 }, { 1, 3 }, { 2, 3 }, { 3, -1 }, { 0x14, 1 } };
/* Checking, func_000F2FD8 is the lift's, and what it leaves when it calls func_000F98C8 is compared there with what the
 * native one makes of the same model: its parameters (P is at +0x600 in the lift's frame of 0x7A0, the lights' handles at
 * +0x80), the shadow cascade, the view, the point lights, the sky's sampler. What it calls is compared a function at a time. */
static __thread struct { uint32_t o, dev, p; } t_model;
static int nat_rows_differ(uint32_t ea, const float32x4_t* m, uint32_t n)
{
    int d = 0;
    for (uint32_t i = 0; i < n; i++) d |= nat_differs(gv(ea + 16u * i), m[i]);
    return d;
}
static int nat_rows_other(uint32_t ea, uint32_t from, uint32_t n)
{
    int d = 0;
    for (uint32_t i = 0; i < n; i++) d |= nat_differs(gv(ea + 16u * i), gv(from + 16u * i));
    return d;
}
static __attribute__((noinline)) void nat_model_seen(ppu_context* ctx, uint32_t P)
{
    const uint32_t o = t_model.o, dev = t_model.dev, toc = (uint32_t)ctx->gpr[2];
    if (!o || t_model.p != P) return;       /* (a model drawn another way) */
    t_model.o = 0;
    const uint32_t k = g32(toc - 0x7D58u), kd = g32(toc - 0x660Cu), m = g32(o + 0x18u), bits = vm_base[o + 0x30u], view = g32(dev + 0x84u);
    const uint32_t sets = g32(dev + 0x238Cu), S = g32(sets + 0x30u), shadows = g32(g32(g32(toc - 0x7E48u) - 0x7FF0u)), near4 = P - 0x580u;
    const int about = bits & 4u && nat_about(toc);
    uint8_t p[0x90];
    nat_model_params(o, dev, k, near4, p);
    int in = nat_cascade(k, view, o + 0x70u, gv(m + 0x190u));
    if (g32(shadows + 0x48u) == 1u) in = 0;
    p[0x80] = in < 0;
    static const uint8_t part[][2] = { { 0, 0x16 }, { 0x20, 0x24 }, { 0x50, 0x32 }, { 0x84, 8 } };
    uint32_t bad = 0;
    for (uint32_t i = 0; i < 4u; i++) if (memcmp(vm_base + P + part[i][0], p + part[i][0], part[i][1])) bad |= 1u << i;
    const uint32_t c = in < 0 ? 0 : (uint32_t)in;
    if (nat_rows_other(S + 0x1E0u, m + 0x60u + 64u * c, 4)) bad |= 0x10u;
    if (nat_rows_other(S + 0x350u, shadows + 0x50u + 16u * c, in < 0 ? 4 : 1)) bad |= 0x20u;
    if (in < 0 && (nat_rows_other(S + 0x220u, m + 0x60u, 16) || nat_rows_other(S + 0x340u, m + 0x190u, 1))) bad |= 0x40u;
    float32x4_t both[4];
    nat_model_view(view, about ? dev + 0x23C0u : view + 0x50u, both);
    if (nat_rows_differ(g32(sets + 0x24u) + 0x60u, both, 4)) bad |= 0x80u;
    if (nat_rows_other(g32(sets + 0x28u) + 0x60u, about ? dev + 0x2400u : view + 0x10u, 4)) bad |= 0x100u;
    if (about && (!vm_base[dev + 0x23BAu] || g32(dev + 0x2440u) != g32(dev + 0x2Cu))) bad |= 0x200u;
    if (nat_rows_other(S + 0x320u, m + 0x170u, 1) || nat_rows_other(S + 0x1A0u, o + 0xF0u, 1)) bad |= 0x400u;
    uint32_t lights = 0;
    {
        const ppu_context was = *ctx;       /* (the lights' getter is the lift's; below its caller's frame) */
        float32x4_t at, colour;
        for (uint32_t i = 0; i < 4u; i++) {
            const uint32_t h = g32(near4 + 4u * i), Q = g32(sets + 0x3Cu);
            lights += h != 0;
            nat_point(ctx, toc, sets, h, (int)(bits >> 2 & 1u), &at, &colour);
            if (nat_differs(gv(Q + 0x60u + 16u * i), at) || nat_differs(gv(Q + 0xA0u + 16u * i), colour)) bad |= 0x800u;
        }
        *ctx = was;
    }
    const uint32_t st = g32(dev + 8u), sky = g32(m + 0x160u);
    if (g32(dev + 4u * 7u + 0x40u) != sky) bad |= 0x1000u;
    for (uint32_t i = 0; i < 10u; i++) if (g32(st + 7u * 0x60u + 0x170u + 4u * nat_sky[i].k) != (uint32_t)(int32_t)nat_sky[i].v) bad |= 0x2000u;
    if ((ctx->gpr[1] & 15u) || g32(kd - 0x8000u) != g32(k - 0x7F64u)) bad |= 0x4000u;     /* (the native one would leave it) */
    static uint32_t seen, differ, many, each[4], by[15], lit, abouts, ghosts;
    const uint32_t n = __atomic_add_fetch(&seen, 1, __ATOMIC_RELAXED);
    if (bad && __atomic_add_fetch(&differ, 1, __ATOMIC_RELAXED) <= 40)
        fprintf(stderr, "[native] differs: model %08X, parts %X, cascade %d, about %d, %u lights, call %u\n", o, bad, in, about, lights, n);
    for (uint32_t i = 0; i < 15u; i++) by[i] += bad >> i & 1u;
    many += in < 0; if (in >= 0) each[in]++;
    lit += lights != 0; abouts += about != 0; ghosts += g16(o + 0x9Au) != 0;
    if (!(n & (n - 1u)) && n >= 256u) {
        fprintf(stderr, "[native] same: the models, %u calls, %u differ; cascades %u %u %u %u, all four %u; %u about the camera, %u with lights, %u ghosts\n",
                n, differ, each[0], each[1], each[2], each[3], many, abouts, lit, ghosts);
        if (differ) for (uint32_t i = 0; i < 15u; i++) if (by[i]) fprintf(stderr, "[native] same: the models' part %X differs %u times\n", 1u << i, by[i]);
    }
}

/* func_000F2FD8 (model o, device dev). dev +0x84 the view (+0x10 its projection's rows, +0x50 the world to it, +0x90 it to
 * the screen), +0x238C the shaders' sets of parameters, +0x2390 the point lights, +0x2394 the lights' banks (three, and
 * three more from +0x23A4 for the models without bit 3 of their +0x30). o +0x18 the area's light (+0x60 the cascades' four
 * matrices, +0x160 the sky's texture, +0x190 the cascades' ends), +0x2C what draws it, +0x70 its box, +0xA0 the lights it
 * is between. Models drawn about the camera (all of an area's): the rows at dev +0x23C0 and +0x2400 instead of the view's,
 * made again by func_000B92B8 when the picture's number (dev +0x2C) is another. */
NATIVE(000F2FD8)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) on = nat_on(0x000F2FD8u) && !nat_check();
    if (!on) {
        if (nat_check()) { t_model.o = (uint32_t)ctx->gpr[3]; t_model.dev = (uint32_t)ctx->gpr[4]; t_model.p = (uint32_t)ctx->gpr[1] - 0x1A0u; }
        return 0;
    }
    const uint32_t toc = (uint32_t)ctx->gpr[2], o = (uint32_t)ctx->gpr[3], dev = (uint32_t)ctx->gpr[4], bits = vm_base[o + 0x30u];
    const uint32_t k = g32(toc - 0x7D58u), kd = g32(toc - 0x660Cu), c = g32(k - 0x7F64u);
    if ((ctx->gpr[1] & 15u) || g32(kd - 0x8000u) != c) return 0;
    const uint64_t r1 = ctx->gpr[1];
    const uint32_t sp = (uint32_t)r1 - MODEL_FRAME, P = sp + MODEL_P, near4 = sp + MODEL_LIGHTS;
    vm_write64_stk(r1 - MODEL_FRAME, r1); ctx->gpr[1] = r1 - MODEL_FRAME;
    const uint32_t view = g32(dev + 0x84u), sets = g32(dev + 0x238Cu), points = g32(dev + 0x2390u);
    memset(vm_base + near4, 0, 16);
    if (points) {
        if (g32(o + 0x90u) >> 30 & 1u) NAT_SUB(func_000F0288, ctx->gpr[3] = o);   /* (its box to be made again) */
        NAT_SUB(func_005E5BE8, ctx->gpr[3] = points; ctx->gpr[4] = near4; ctx->gpr[5] = 4; ctx->gpr[6] = o + 0x70u; ctx->gpr[7] = vm_base[o + 0x31u]);
    }
    nat_model_params(o, dev, k, near4, vm_base + P);
    const uint32_t m = g32(o + 0x18u);
    {
        const int about = bits & 4u && nat_about(toc);
        if (about && view && (!vm_base[dev + 0x23BAu] || g32(dev + 0x2440u) != g32(dev + 0x2Cu))) NAT_SUB(func_000B92B8, ctx->gpr[3] = dev);
        float32x4_t both[4];
        nat_model_view(view, about ? dev + 0x23C0u : view + 0x50u, both);
        nat_matrix(g32(sets + 0x24u), 0x60u, 0x10u, 0x40u, both);
        nat_matrix_at(g32(sets + 0x28u), 0x60u, 0x10u, 0x80u, about ? dev + 0x2400u : view + 0x10u);
    }
    if (g32(o + 0x90u) >> 30 & 1u) NAT_SUB(func_000F0288, ctx->gpr[3] = o);
    const uint32_t shadows = g32(g32(g32(toc - 0x7E48u) - 0x7FF0u)), S = g32(sets + 0x30u);
    int in = nat_cascade(k, view, o + 0x70u, gv(m + 0x190u));
    if (g32(shadows + 0x48u) == 1u) in = 0;
    if (in >= 0) {
        nat_matrix_at(S, 0x1E0u, 0x10u, 0x740u, m + 0x60u + 64u * (uint32_t)in);
        nat_one(sets, 0x350u, 0xA10u, gv(shadows + 0x50u + 16u * (uint32_t)in));
    } else {
        nat_matrix_at(S, 0x1E0u, 0x10u, 0x740u, m + 0x60u);
        for (uint32_t i = 0; i < 4u; i++) nat_matrix_at(S, 0x220u + 64u * i, 0x11F0u, 0x900u + 64u * i, m + 0x60u + 64u * i);
        for (uint32_t i = 0; i < 4u; i++) nat_one(sets, 0x350u + 16u * i, 0xA10u + 16u * i, gv(shadows + 0x50u + 16u * i));
        nat_one(sets, 0x340u, 0x7F0u, gv(m + 0x190u));
        vm_base[P + 0x80u] = 1;
    }
    nat_one(sets, 0x320u, 0x7D0u, gv(m + 0x170u));
    {
        nat_ring r = ring_open(ctx, c);
        const uint32_t st = g32(dev + 8u);
        for (uint32_t i = 0; i < 10u; i++) ring_sampler(&r, st, 7, nat_sky[i].k, (uint32_t)(int32_t)nat_sky[i].v);
        nat_texture(ctx, &r, kd, dev, 7, g32(m + 0x160u));
        ring_publish(&r);
    }
    const uint32_t banks = dev + (bits & 8u ? 0x2394u : 0x23A4u), p = o + 0xA0u;
    const float strength = gf(o + 0xE0u);
    if (!nat_set_lights(toc, S, g32(banks), p, strength))
        NAT_SUB(func_0007AA60, ctx->gpr[3] = S; ctx->gpr[4] = g32(banks); ctx->gpr[5] = p; ctx->fpr[1] = (double)strength);
    if (!nat_set_range(toc, g32(sets + 0x34u), g32(banks + 4u), p))
        NAT_SUB(func_00080068, ctx->gpr[3] = g32(sets + 0x34u); ctx->gpr[4] = g32(banks + 4u); ctx->gpr[5] = p);
    if (!nat_set_fog(toc, g32(sets + 0x38u), g32(banks + 8u), p))
        NAT_SUB(func_00083A90, ctx->gpr[3] = g32(sets + 0x38u); ctx->gpr[4] = g32(banks + 8u); ctx->gpr[5] = p);
    nat_points(ctx, toc, sets, near4, (int)(bits >> 2 & 1u));
    const uint32_t ghost = g16(o + 0x9Au);
    if (ghost) {
        NAT_SUB(func_0006D638, ctx->gpr[3] = sets; ctx->gpr[5] = ghost; ctx->gpr[7] = 0;
                ctx->fpr[1] = (double)gf(m + 0x50u); ctx->fpr[2] = (double)gf(o + 0x9Cu));
        NAT_SUB(func_0006F1D8, ctx->gpr[3] = sets; ctx->gpr[4] = dev; ctx->gpr[5] = ghost);
    }
    nat_one(sets, 0x1A0u, 0x8F0u, gv(o + 0xF0u));
    nat_model_bones(toc, o);
    nat_model_draw(ctx, o, P);
    ctx->gpr[1] = r1; ctx->gpr[2] = toc;
    return 1;
}
#else
#define NAT_NONE(a) extern "C" int desnx_nat_##a(ppu_context*) { return 0; }
NAT_NONE(005EE350) NAT_NONE(005EEC20) NAT_NONE(005E8AE0) NAT_NONE(0007AA60) NAT_NONE(00080068) NAT_NONE(00083A90) NAT_NONE(0006D768)
NAT_NONE(0006DE30) NAT_NONE(0006DCC0) NAT_NONE(0006DB40) NAT_NONE(0006D428) NAT_NONE(0006D498) NAT_NONE(0006D568) NAT_NONE(000F0390)
NAT_NONE(0006E808) NAT_NONE(000F2FD8)
#endif

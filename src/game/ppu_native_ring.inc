/* ppu_native_ring.inc -- included by ppu_native.cpp: the functions through which HighGraphics hands SPU image 2 its work
 * (2026-12-22): shaders, textures, sampler states, vertex streams, shader constants.
 *
 * They all write 16-byte commands into one ring, a control block c: +0x00 get (image 2 moves it), +0x10 the first entry,
 * +0x14 the end, +0x80 put. The lift, a command: put == end -> once get allows, an entry 1 (jump), put = first; wait while
 * put + 16 == get (func_00B5F350: usleep(30)); the entry; a full barrier; put += 16. Up to nine in a row for one sampler,
 * each with its barrier and its store into put's line, which image 2 reads (the store then takes the slow path when that
 * line is reserved) while the entries' lines go back and forth.
 *
 * Here a function writes all its entries, then one full barrier and one store of put, through the lift's own store (the
 * reservation test: image 2 may sleep on that line). Before any wait what is written is published, so image 2 can always
 * move on. The ring's bytes, put, and the shadow copies the game keeps of each state are the lift's once it returns.
 *
 * Checking (DESNX_NATIVE_CHECK=1): nothing is published; a call that would have to wait, turn back to the start or make a
 * call with effects of its own is left out of the check (t_j_skip, "left out" in the log). */
#include "ps3emu/ppu_icall_site.h"
/* The lift's tail calls, run after each call into it (as in the lifted files' own preamble). */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#define DRAIN_TRAMPOLINE(ctx) do { while (g_trampoline_fn) { void (*tf_)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf_((void*)(ctx)); } } while (0)

/* Image 2 keeps the state each command sets, and at a draw compares it with what the RSX has: a command that sets what is
 * already there does nothing there but cost its fetch and mark its group to be compared again. Three commands in five are
 * sampler states (8: sampler, state, value), one in six a render state (7: state, value), and the game sends them all,
 * changed or not. Here is what the last command of each left (g_known: the render states, then 24 a sampler, as they lie
 * one after the other in image 2's block at +0x2850), and one that is already so is not sent: put stays where it is and the next command takes the same entry.
 * Every command goes by here: the native functions' (ring_state_word), and the lift's through desnx_ring_put and
 * desnx_ring_seen, which tools/ppu_locals.py puts at each store of put. What is known is forgotten at each command that is
 * not one of RING_PLAIN (those of once an image or rarer: none of them is known to leave the states alone), when the ring
 * is another one, and when image 2 starts (desnx_ring_forget, spu_workload.c).
 *
 * DESNX_RING_SKIP: 1 (default) as above; 0 all sent; 2 sent with bit 31 of the entry's first word, and image 2 compares
 * with its own state ([ring-skip] lines, spu_ring_hook.c). Always 0 with DESNX_NATIVE_CHECK=1. */
enum { RING_SAMPLERS = 88, RING_KNOWN = RING_SAMPLERS + 24 * 20 };
static const uint64_t RING_PLAIN = 1ull << 1 | 1ull << 7 | 1ull << 8 | 1ull << 9 | 1ull << 10 | 1ull << 11 | 1ull << 12 | 1ull << 13
    | 1ull << 14 | 1ull << 15 | 1ull << 16 | 1ull << 17 | 1ull << 18 | 1ull << 19 | 1ull << 20 | 1ull << 21 | 1ull << 31 | 1ull << 32
    | 1ull << 33 | 1ull << 34 | 1ull << 37;
static struct { uint32_t gen, v; } g_known[RING_KNOWN];
static uint32_t g_ring_gen = 1, g_ring_c;
extern "C" void desnx_ring_forget(void) { __atomic_add_fetch(&g_ring_gen, 1, __ATOMIC_SEQ_CST); }
static int ring_skip_mode(void)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) {
        const char* e = getenv("DESNX_RING_SKIP"); const char* c = getenv("DESNX_NATIVE_CHECK");
        on = c && *c == '1' ? 0 : e && *e ? atoi(e) : 1;
        fprintf(stderr, "[ring-skip] DESNX_RING_SKIP=%d\n", on);
    }
    return on;
}
static __attribute__((noinline, cold)) void ring_skip_count(uint32_t type, int same)
{
    static uint32_t n, by[2], eq[2];   /* (HighGraphics alone comes here) */
    by[type == 8u]++; eq[type == 8u] += same;
    if (++n & 0xFFFFFu) return;
    fprintf(stderr, "[ring-skip] 7: %u of %u already so; 8: %u of %u; forgotten %u times\n", eq[0], by[0], eq[1], by[1], g_ring_gen);
}
/* State i is set to v. 1: it was already so. */
static inline int ring_known(uint32_t i, uint32_t v)
{
    if (i >= RING_KNOWN) return 0;
    const uint32_t gen = __atomic_load_n(&g_ring_gen, __ATOMIC_RELAXED);
    if (g_known[i].v == v && g_known[i].gen == gen) return 1;
    g_known[i].v = v; g_known[i].gen = gen;
    return 0;
}
/* The first word of a state command, or 0: not to be sent. */
static inline uint32_t ring_state_word(uint32_t type, uint32_t i, uint32_t v)
{
    const int mode = ring_skip_mode();
    if (mode == 0 || t_chk) return type;
    const int same = ring_known(i, v);
    if (__builtin_expect(mode == 2, 0)) { ring_skip_count(type, same); return same ? type | 0x80000000u : type; }
    return same ? 0 : type;
}
/* The entry at e is about to go out. 1: it only sets what is already so. */
static inline int ring_entry_known(uint32_t e, uint32_t* type)
{
    const uint32_t w0 = *type = g32(e);
    if (w0 == 8u) {
        const uint32_t s = g32(e + 4u), k = g32(e + 8u);
        if (s < 20u && k < 24u) return ring_known(RING_SAMPLERS + 24u * s + k, g32(e + 12u));
    } else if (w0 == 7u) {
        return ring_known(g32(e + 4u), g32(e + 8u));
    } else if ((w0 & 0xC0u) || !(RING_PLAIN >> (w0 & 63u) & 1u)) {
        desnx_ring_forget();
    }
    return 0;
}
/* put = put + 16 in the lift: the entry behind it goes out, or not. */
extern "C" void desnx_ring_put(uint32_t c, uint32_t put)
{
    const int mode = ring_skip_mode();
    if (mode) {
        uint32_t type;
        if (__builtin_expect(c != g_ring_c, 0)) { g_ring_c = c; desnx_ring_forget(); }
        const int same = ring_entry_known(put - 16u, &type);
        if (mode == 1) { if (same) return; }
        else if (type == 7u || type == 8u) { ring_skip_count(type, same); if (same) p32(put - 16u, type | 0x80000000u); }
    }
    PPU_FENCE(seq_cst);
    vm_write32(c + 0x80u, put);
}
/* Any other store of put to come, in the lift: the entry it lets out is only looked at. */
extern "C" void desnx_ring_seen(uint32_t entry) { uint32_t type; if (ring_skip_mode()) (void)ring_entry_known(entry, &type); }

struct nat_ring { ppu_context* ctx; uint32_t c, put, end, room, from; };

/* A call into the lift from a native function, on a frame of its own (the callee saves its link register and TOC into
 * its caller's frame). r3 is its result. Checking, the volatile registers come back as they were: the lift of the
 * function under check runs after the native one, with the same arguments. */
static __thread ppu_context* t_nat_vol;
static __attribute__((noinline, cold)) void nat_vol_keep(const ppu_context* c)
{
    if (!t_nat_vol) t_nat_vol = (ppu_context*)malloc(sizeof *t_nat_vol);
    memcpy(t_nat_vol, c, sizeof *t_nat_vol);
}
static __attribute__((noinline, cold)) void nat_vol_back(ppu_context* c)
{
    const ppu_context* const s = t_nat_vol;
    c->gpr[0] = s->gpr[0]; for (int i = 3; i < 13; i++) c->gpr[i] = s->gpr[i];
    for (int i = 0; i < 14; i++) c->fpr[i] = s->fpr[i];
    for (int i = 0; i < 20; i++) c->vr[i] = s->vr[i];
    memcpy(c->crf, s->crf, sizeof c->crf); c->ctr = s->ctr; c->lr = s->lr; c->xer = s->xer;
}
struct nat_frame {
    ppu_context* ctx; uint64_t r1, r2;
    explicit nat_frame(ppu_context* c) : ctx(c), r1(c->gpr[1]), r2(c->gpr[2])
    {
        if (__builtin_expect(t_chk, 0)) nat_vol_keep(c);
        vm_write64_stk(r1 - 0x80, r1); ctx->gpr[1] = r1 - 0x80;
    }
    ~nat_frame() { ctx->gpr[1] = r1; ctx->gpr[2] = r2; if (__builtin_expect(t_chk, 0)) nat_vol_back(ctx); }
};
static void ring_sleep(ppu_context* ctx)
{
    nat_frame f(ctx);
    ctx->gpr[3] = 0x1E; func_00B5F350(ctx); DRAIN_TRAMPOLINE(ctx);
}
/* obj->vtable[slot](obj, a4); a SITE each, for the call's own cache (ppu_icall_site.h) */
template <int SITE> static __attribute__((noinline)) uint32_t nat_vcall(ppu_context* ctx, uint32_t obj, uint32_t slot, uint64_t a4)
{
    nat_frame f(ctx);
    const uint32_t d = g32(g32(obj) + slot);
    ctx->gpr[3] = obj; ctx->gpr[4] = a4; ctx->ctr = g32(d); ctx->gpr[2] = g32(d + 4);
    PS3_ICALL_SITE(ctx); DRAIN_TRAMPOLINE(ctx);
    return (uint32_t)ctx->gpr[3];
}

/* How many entries fit in a row from put: up to the end, and never put up to get (the lift waits there). */
static inline uint32_t ring_room(const nat_ring* r)
{
    const uint32_t get = g32(r->c);
    uint32_t n = (r->end - r->put) >> 4;
    if (get > r->put) { const uint32_t m = ((get - r->put) >> 4) - 1u; if (m < n) n = m; }
    return n;
}
static inline nat_ring ring_open(ppu_context* ctx, uint32_t c)
{
    nat_ring r; r.ctx = ctx; r.c = c; r.put = r.from = g32(c + 0x80u); r.end = g32(c + 0x14u); r.room = ring_room(&r);
    return r;
}
static inline void ring_publish(nat_ring* r)
{
    if (r->put == r->from) return;
    r->from = r->put;
    if (__builtin_expect(t_chk, 0)) { p32(r->c + 0x80u, r->put); return; }
    PPU_FENCE(seq_cst);
    vm_write32(r->c + 0x80u, r->put);
}
/* Back to the first entry, once image 2 is not between put and the end nor at the first entry. */
static void ring_turn(nat_ring* r)
{
    for (;;) {
        const uint32_t get = g32(r->c);
        if (r->put >= get && g32(r->c + 0x10u) != get) break;
        ring_sleep(r->ctx);
    }
    p32(r->put, 1);
    r->put = g32(r->c + 0x10u);
    ring_publish(r);
}
static __attribute__((noinline, cold)) void ring_more(nat_ring* r)
{
    if (t_chk) { t_j_skip = 1; r->room = 0x10000u; return; }
    ring_publish(r);
    if (r->put == r->end) ring_turn(r);
    while (g32(r->c) == r->put + 16u) ring_sleep(r->ctx);
    r->room = ring_room(r);
}
static inline uint32_t ring_slot(nat_ring* r)
{
    if (__builtin_expect(r->room == 0, 0)) ring_more(r);
    const uint32_t ea = r->put;
    r->put = ea + 16u; r->room--;
    return ea;
}
static inline void ring_w2(uint32_t ea, uint32_t a, uint32_t b)
{
    if (__builtin_expect(t_chk, 0)) { p32(ea, a); p32(ea + 4u, b); return; }
    const uint64_t v = (uint64_t)__builtin_bswap32(b) << 32 | __builtin_bswap32(a);
    memcpy(vm_base + ea, &v, 8); vm_card_mark(ea);
}
/* The words an entry does not use keep what they held, as the lift leaves them. */
static inline void ring_cmd2(nat_ring* r, uint32_t a, uint32_t b) { ring_w2(ring_slot(r), a, b); }
static inline void ring_cmd3(nat_ring* r, uint32_t a, uint32_t b, uint32_t c)
{
    const uint32_t ea = ring_slot(r); ring_w2(ea, a, b); p32(ea + 8u, c);
}
static inline void ring_cmd4(nat_ring* r, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const uint32_t ea = ring_slot(r); ring_w2(ea, a, b); ring_w2(ea + 8u, c, d);
}
/* A command with n vectors after it, in a row: the lift turns back when they would reach the end (not only pass it), and
 * waits while get lies ahead of put at or before the new put. */
static __attribute__((noinline, cold)) void ring_more_block(nat_ring* r, uint32_t bytes)
{
    if (t_chk) { t_j_skip = 1; r->room = 0x10000u; return; }
    ring_publish(r);
    if (r->end <= r->put + bytes) ring_turn(r);
    for (;;) {
        const uint32_t get = g32(r->c);
        if (r->put >= get || r->put + bytes < get) break;
        ring_sleep(r->ctx);
    }
    r->room = ring_room(r);
}
static inline void ring_block(nat_ring* r, uint32_t type, uint32_t start, uint32_t n, uint32_t src, uint32_t next)
{
    const uint32_t bytes = n * 16u + 16u;
    if (__builtin_expect(n + 1u > r->room || r->end <= r->put + bytes, 0)) ring_more_block(r, bytes);
    const uint32_t ea = r->put;
    r->put = ea + bytes; r->room -= n + 1u;
    p32(next, r->put);   /* (the game's own "next put" word) */
    ring_w2(ea, (n * 16u) << 8 | type, start);
    if (__builtin_expect(t_chk, 0)) {
        for (uint32_t k = 0; k < n * 16u; k += 16u) nat_j(ea + 16u + k, vm_base + src + k, 16);
    } else {
        memcpy(vm_base + ea + 16u, vm_base + src, n * 16u);
        vm_card_mark_range(ea + 16u, n * 16u);
    }
}

/* func_00CF4FC8: the object of handle h (bit 31 set, then an index) in table tab; a handle without bit 31: the entry
 * 128 bytes before the first. */
static inline uint32_t nat_handle(uint32_t tab, uint32_t h)
{
    const uint32_t off = (int32_t)h < 0 ? h << 7 & 0x7FFFFF80u : (uint32_t)-128;
    return g32(g32(g32(tab + 0x18u) + 4u) + off);
}
/* One of an object's getters: the four of the shader sets (func_00D06680, 00D06688, 00D066A0, 00D066B8) and the
 * textures' plain one (func_000D1610) read a word; another is called. *ok 0: checking, and not one of these. */
static inline uint32_t nat_getter(ppu_context* ctx, nat_ring* r, uint32_t obj, uint32_t slot, int64_t i, int* ok)
{
    const uint32_t code = g32(g32(g32(obj) + slot)), at = obj + ((uint32_t)i << 4) + 0x10u;
    switch (code) {
    case 0x00D06680u: case 0x000D1610u: return g32(obj + 0x10u);
    case 0x00D06688u: return g32(at + 4u);
    case 0x00D066A0u: return g32(at + 8u);
    case 0x00D066B8u: return g32(at + 12u);
    case 0x0061BC38u: { const uint32_t v = g32(obj + 0x10u); if (v) return v; break; }   /* (no texture of its own: a call) */
    }
    if (t_chk) { t_j_skip = 1; *ok = 0; return 0; }
    if (r) ring_publish(r);   /* (it might write into the ring itself) */
    const uint32_t v = nat_vcall<0>(ctx, obj, slot, (uint64_t)i);
    if (r) *r = ring_open(ctx, r->c);
    return v;
}

/* A render state i (command 7), and the game's copy of it in the state block st. */
static inline void ring_render(nat_ring* r, uint32_t st, uint32_t i, uint32_t v)
{
    const uint32_t w = ring_state_word(7, i, v);
    if (w) ring_cmd3(r, w, i, v);
    p32(st + 0x10u + 4u * i, v);
}
/* A sampler's state k (command 8), and the game's copy of it in the state block st. */
static inline void ring_sampler(nat_ring* r, uint32_t st, uint32_t s, uint32_t k, uint32_t v)
{
    const uint32_t w = ring_state_word(8, RING_SAMPLERS + s * 24u + k, v);
    if (w) ring_cmd4(r, w, s, k, v);
    p32(st + s * 0x60u + 0x170u + 4u * k, v);
}

/* func_00CFBB08 (dev, sampler s, texture handle h): nothing when dev already has h there. Else the texture's own sampler
 * states (a bit each in its state object's word at +0x60, values from +8) and command 10 with the texture. The lift takes
 * a reference on that object around the loop: the count ends as it began, and an object at zero is destroyed there.
 * k the module's constants (the TOC's word at -0x660C). 0: checking, and left out. */
static inline int nat_texture(ppu_context* ctx, nat_ring* r, uint32_t k, uint32_t dev, uint32_t s, uint32_t h)
{
    const uint32_t slot = dev + 4u * s + 0x40u;
    if (g32(slot) == h) return 1;
    const uint32_t st = g32(dev + 8u);
    if (!h) {
        p32(slot, h);
        ring_cmd3(r, 10, s, g32(k - 0x7F88u));
        p32(st + 4u * s + 0x998u, 0);
        return 1;
    }
    int ok = 1;
    const uint32_t t = nat_handle(g32(dev + 4u), h);
    const uint32_t tex = nat_getter(ctx, r, t, 0x24u, 0, &ok);
    if (!ok) return 0;
    p32(slot, h);
    if (tex) {
        const uint32_t p = g32(tex + 0x20u);
        if (p) {
            for (uint32_t m = g32(p + 0x60u) & 0x3FFFFFu; m; m &= m - 1u) {
                const uint32_t i = (uint32_t)__builtin_ctz(m);
                ring_sampler(r, st, s, i, g32(p + 8u + 4u * i));
            }
            if (__builtin_expect((int32_t)g32(p + 4u) <= 0, 0)) {
                if (t_chk) { t_j_skip = 1; return 0; }
                ring_publish(r); nat_vcall<1>(ctx, p, 0, 0); *r = ring_open(ctx, r->c);
            }
        }
    }
    ring_cmd3(r, 10, s, tex ? tex + 0x30u : g32(k - 0x7F88u));
    p32(st + 4u * s + 0x998u, tex);
    return 1;
}

NATIVE(00CFBB08)
{
    NAT_GATE(00CFBB08);
    const uint32_t dev = (uint32_t)ctx->gpr[3], s = (uint32_t)ctx->gpr[4], h = (uint32_t)ctx->gpr[5];
    if (g32(dev + 4u * s + 0x40u) != h) {
        const uint32_t k = g32((uint32_t)ctx->gpr[2] - 0x660Cu);
        nat_ring r = ring_open(ctx, g32(k - 0x8000u));
        nat_texture(ctx, &r, k, dev, s, h);
        ring_publish(&r);
    }
    NAT_DONE();
}

/* func_000B9ED8 (dev, sampler s): seven fixed states. */
static inline void nat_seven(nat_ring* r, uint32_t st, uint32_t s)
{
    ring_sampler(r, st, s, 5, 2); ring_sampler(r, st, s, 4, 2); ring_sampler(r, st, s, 6, 2); ring_sampler(r, st, s, 8, 0);
    ring_sampler(r, st, s, 9, 13); ring_sampler(r, st, s, 0, 1); ring_sampler(r, st, s, 1, 1);
}
NATIVE(000B9ED8)
{
    NAT_GATE(000B9ED8);
    nat_ring r = ring_open(ctx, g32(g32((uint32_t)ctx->gpr[2] - 0x7DE8u) - 0x7FA8u));
    nat_seven(&r, g32((uint32_t)ctx->gpr[3] + 8u), (uint32_t)ctx->gpr[4]);
    ring_publish(&r);
    NAT_DONE();
}

/* func_00104840 (a material's textures): r3 the lists (+8: 16 bytes each), r5 which, r4 dev, r6 the material (+8: 8 bytes a
 * texture: its sampler, 16 bits; flag 0x8000; the texture's object or, with the flag, what holds it), r7 the parameters
 * searched for sampler 6's texture, r8 the row of the table state 10 comes from. For each texture whose sampler is below
 * 16: eight states, then func_00CFBB08. */
static int nat_textures(ppu_context* ctx, nat_ring* r, uint32_t k, uint32_t k2, uint32_t list, uint32_t dev, uint32_t mat, uint32_t params, uint32_t row)
{
    const int32_t which6 = (int32_t)g32(g32(k - 0x7F90u));
    const int32_t n = (int32_t)g32(list + 8u);
    for (int32_t i = 0; i < n; i++) {
        const uint32_t e = g32(mat + 8u) + ((g32(list + 4u) + (uint32_t)i) << 3), w = g32(e), s = w >> 16;
        if (s > 15u) continue;
        const uint32_t st = g32(dev + 8u);
        ring_sampler(r, st, s, 5, 2); ring_sampler(r, st, s, 4, 2); ring_sampler(r, st, s, 6, 2); ring_sampler(r, st, s, 8, 0);
        ring_sampler(r, st, s, 9, 13); ring_sampler(r, st, s, 0, 0); ring_sampler(r, st, s, 1, 0);
        ring_sampler(r, st, s, 10, g32(g32(k - 0x7FA8u) + 4u * (16u * row + s)));
        uint32_t h = g32(e + 4u);
        if (w & 0x8000u) h = g32(h + 0x18u);
        if (s == 6u && which6 >= 0) {
            uint32_t x;
            {
                nat_frame f(ctx);
                ctx->gpr[3] = params; ctx->gpr[4] = g32(k - (which6 ? 0x7F84u : 0x7F88u));
                func_00625E88(ctx); DRAIN_TRAMPOLINE(ctx);   /* a search by name, reads alone */
                x = (uint32_t)ctx->gpr[3];
            }
            if (x && (x = g32(x + 0x18u)) != 0) h = g32(x + 8u);
        }
        if (!nat_texture(ctx, r, k2, dev, s, h)) return 0;
    }
    return 1;
}
NATIVE(00104840)
{
    NAT_GATE(00104840);
    const uint32_t toc = (uint32_t)ctx->gpr[2], k = g32(toc - 0x7D3Cu);
    nat_ring r = ring_open(ctx, g32(k - 0x7F8Cu));
    if (!nat_textures(ctx, &r, k, g32(toc - 0x660Cu), g32((uint32_t)ctx->gpr[3] + 8u) + ((uint32_t)ctx->gpr[5] << 4), (uint32_t)ctx->gpr[4],
                      (uint32_t)ctx->gpr[6], (uint32_t)ctx->gpr[7], (uint32_t)ctx->gpr[8])) return 0;
    ring_publish(&r);
    NAT_DONE();
}

/* func_000B8E88: command 7, two words. */
NATIVE(000B8E88)
{
    NAT_GATE(000B8E88);
    nat_ring r = ring_open(ctx, g32(g32((uint32_t)ctx->gpr[2] - 0x7DE8u) - 0x7FA8u));
    const uint32_t w = ring_state_word(7, (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4]);
    if (w) ring_cmd3(&r, w, (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4]);
    ring_publish(&r);
    NAT_DONE();
}

/* func_00CF8A00 (dev, handle h): the vertex streams. None: commands 12 for the sixteen, 13 with the default; else stream 0
 * (its buffer +0x10, its offset +0x14) and the vertex format (+0x18). */
static inline void nat_streams(nat_ring* r, uint32_t k, uint32_t dev, uint32_t h)
{
    if (g32(dev + 0x80u) == h) return;
    const uint32_t st = g32(dev + 8u);
    p32(dev + 0x80u, h);
    if (!h) {
        for (uint32_t i = 0; i < 16; i++) {
            ring_cmd4(r, 12, i << 24, 0, 0);
            p32(st + 4u * i + 0xA68u, 0); p32(st + 4u * i + 0x9E8u, 0); p32(st + 4u * i + 0xA28u, 0);
        }
        ring_cmd2(r, 13, g32(k - 0x7F94u));
        p32(st + 0xAA8u, 0);
        return;
    }
    const uint32_t t = nat_handle(g32(dev + 4u), h), b = g32(t + 0x10u);
    if (b) {
        const uint32_t at = g32(t + 0x14u);
        ring_cmd4(r, 12, at | (uint32_t)vm_base[b + 0x24u] << 16, g32(b + 0x20u), 0);
        p32(st + 0xA68u, at); p32(st + 0x9E8u, b); p32(st + 0xA28u, 0);
    }
    const uint32_t v = g32(t + 0x18u);
    ring_cmd2(r, 13, v ? v + 0x30u : g32(k - 0x7F94u));
    p32(st + 0xAA8u, v);
}
NATIVE(00CF8A00)
{
    NAT_GATE(00CF8A00);
    const uint32_t dev = (uint32_t)ctx->gpr[3], h = (uint32_t)ctx->gpr[4];
    if (g32(dev + 0x80u) != h) {
        const uint32_t k = g32((uint32_t)ctx->gpr[2] - 0x660Cu);
        nat_ring r = ring_open(ctx, g32(k - 0x8000u));
        nat_streams(&r, k, dev, h);
        ring_publish(&r);
    }
    NAT_DONE();
}

/* func_00CF8E70 (dev, technique handle h): the shaders of technique h's pass [dev+0xC]. The parameter set (+0x30, its object
 * +0x88) is let go and taken again when it changes, through the objects' own methods; then the vertex program (command
 * 17), the fragment program (18) and the state block (11) that changed, each let go first. h = 0 is left to the lift. */
static int nat_technique(ppu_context* ctx, nat_ring* r, uint32_t k, uint32_t dev, uint32_t h)   /* (h not 0) */
{
    const uint32_t tab = g32(dev + 4u);
    const uint32_t t = nat_handle(tab, h);
    const int64_t pass = (int32_t)g32(dev + 0xCu);
    int ok = 1;
    const uint32_t set = nat_getter(ctx, r, t, 0x24u, 0, &ok);      if (!ok) return 0;
    const uint32_t vp = nat_getter(ctx, r, t, 0x2Cu, pass, &ok);    if (!ok) return 0;
    const uint32_t fp = nat_getter(ctx, r, t, 0x30u, pass, &ok);    if (!ok) return 0;
    const uint32_t state = nat_getter(ctx, r, t, 0x28u, pass, &ok); if (!ok) return 0;
    if (g32(dev + 0x30u) != set) {
        if (t_chk) { t_j_skip = 1; return 0; }   /* the methods below have effects */
        ring_publish(r);
        const uint32_t old = g32(dev + 0x88u);
        if (old) {
            nat_vcall<2>(ctx, old, 0x28u, 0);
            p32(old + 0x18u, 0); p32(old + 0x10u, 0); p32(old + 0x14u, 0);
            p32(dev + 0x88u, 0); p32(dev + 0x30u, 0);
        }
        if (set) {
            p32(dev + 0x30u, set);
            const uint32_t m = nat_handle(g32(dev + 4u), set), own = dev + 0x100u;
            p32(dev + 0x88u, m); p32(m + 0x10u, dev);
            /* func_00CFFDF8: the set's masks */
            for (uint32_t i = 0; i < 8; i++) { p32(own + 0x30u + 4u * i, 0); p32(own + 0x1210u + 4u * i, 0); }
            p32(own + 0x1054u, 0); p32(own + 0x1164u, 0);
            nat_vcall<3>(ctx, m, 0x24u, own);
        }
        *r = ring_open(ctx, r->c);
    }
    const uint32_t m = g32(dev + 0x88u);
    if (m) {
        uint32_t cur[2];
        for (int f = 0; f < 2; f++) {   /* the vertex program, then the fragment program */
            const uint32_t want = f ? fp : vp, had = dev + (f ? 0x3Cu : 0x38u), obj = dev + (f ? 0x90u : 0x8Cu);
            const uint32_t type = f ? 18u : 17u, none = k - (f ? 0x7F8Cu : 0x7F90u), copy = f ? 0xAC0u : 0xABCu;
            cur[f] = g32(obj);
            if (g32(had) == want) continue;
            if (cur[f]) {
                ring_cmd2(r, type, g32(none));
                p32(g32(g32(cur[f] + 4u) + 0x14u) + copy, 0);
                cur[f] = 0;
                if (!want) { p32(obj, 0); p32(had, 0); }
            }
            if (want) {
                cur[f] = nat_handle(g32(dev + 4u), want);
                const uint32_t p = g32(cur[f] + 0x10u);
                ring_cmd2(r, type, p ? p + 0x30u : g32(none));
                p32(g32(g32(cur[f] + 4u) + 0x14u) + copy, p);
                p32(had, want); p32(obj, cur[f]);
            }
        }
        p32(m + 0x18u, cur[1]); p32(m + 0x14u, cur[0]);
        p32(dev + 0x10Cu, cur[1]); p32(dev + 0x108u, cur[0]);
    }
    if (g32(dev + 0x34u) != state) {
        p32(dev + 0x34u, state);
        const uint32_t p = state ? g32(nat_handle(g32(dev + 4u), state) + 0x10u) : g32(dev + 0xA8u);
        ring_cmd2(r, 11, p ? p + 0x20u : g32(k - 0x7F98u));
        p32(g32(dev + 8u) + 0x914u, p);
    }
    return 1;
}
NATIVE(00CF8E70)
{
    if (!(uint32_t)ctx->gpr[4]) return 0;
    NAT_GATE(00CF8E70);
    const uint32_t k = g32((uint32_t)ctx->gpr[2] - 0x660Cu);
    nat_ring r = ring_open(ctx, g32(k - 0x8000u));
    if (!nat_technique(ctx, &r, k, (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4])) return 0;
    ring_publish(&r);
    NAT_DONE();
}

/* func_00102758 (list r3, dev r4, which r5, then r6..r10): the technique of a material T for a pass a, a level b, a variant c
 * and d (the two lights differ), as func_001A8CB8 picks it, with two numbers of the game's that force the level or the pass. */
static inline uint32_t nat_pick(uint32_t kq, uint32_t T, uint32_t a, uint32_t b, uint32_t c, int d)
{
    const int32_t level = (int32_t)g32(g32(kq - 0x7FFCu)), pass = (int32_t)g32(g32(kq - 0x8000u));
    if (level >= 0 && level <= (int32_t)b) b = (uint32_t)level;
    uint32_t p = pass < 0 ? a : (uint32_t)pass;
    if (p == 3u && d) p = 4;
    if ((int32_t)p > 4) return p == 6u ? g32(T + 0x150u) : p == 7u ? g32(T + 4u * b + 0x154u) : 0;
    return g32(T + 4u * (3u * b + 15u * p + c) + 0x24u);
}

/* The runs of set bits, most significant first, in `words` words of (dirty & kept) at b (dirty) and b + step (kept): flush
 * (first, count) for each, a run going on into the next word; dirty &= ~kept. */
template <class F> static inline void nat_runs(uint32_t b, uint32_t step, uint32_t words, F flush)
{
    uint32_t start = 0, n = 0;
    for (uint32_t w = 0; w < words; w++) {
        const uint32_t dirty = g32(b + 4u * w), kept = g32(b + step + 4u * w);
        uint32_t run = dirty & kept, bit = 0;
        if (run) {
            p32(b + 4u * w, dirty & ~kept);
            do {
                if ((int32_t)run >= 0) {
                    if (n) { flush(start, n); n = 0; }
                    if (!run) break;
                    const uint32_t z = (uint32_t)__builtin_clz(run);
                    bit += z; run <<= z;
                } else {
                    const uint32_t o = ~run ? (uint32_t)__builtin_clz(~run) : 32u;
                    if (!n) start = 32u * w + bit;
                    n += o; bit += o; run = o < 32u ? run << o : 0u;
                }
            } while (bit < 32u);
        } else if (n) { flush(start, n); n = 0; }
    }
    if (n) flush(start, n);
}

/* func_00D006E8 (a parameter set): the shader constants that changed. Vertex constants (+0x10: dirty words, kept words, then
 * the vectors), command 19 with the vectors after it; the integer ones (+0x1050) are only marked clean; the booleans
 * (+0x1160, values from +8), command 20 with all 32; fragment constants (+0x11F0), command 21. */
static inline void nat_constants(nat_ring* r, uint32_t o, uint32_t next)
{
    const uint32_t vp = g32(o + 8u), fp = g32(o + 0xCu);
    if (vp && g32(vp + 0x10u)) {
        nat_runs(o + 0x10u, 0x20u, 8, [&](uint32_t start, uint32_t n) { ring_block(r, 19, start, n, o + 0x50u + 16u * start, next); });
        const uint32_t di = g32(o + 0x1050u), ki = g32(o + 0x1054u);
        if (di & ki) p32(o + 0x1050u, di & ~ki);
        const uint32_t copy = g32(g32(o) + 0x14u) + 0xAC4u, b = o + 0x1160u;
        uint32_t v = 0; int have = 0;
        nat_runs(b, 4u, 1, [&](uint32_t start, uint32_t n) {
            if (!have) { v = g32(copy); have = 1; }
            for (uint32_t i = start; i < start + n; i++) v = (v & ~(1u << i)) | (uint32_t)(g32(b + 8u + 4u * i) != 0) << i;
            ring_cmd2(r, 20, v);
        });
        if (have) p32(copy, v);
    }
    if (fp && g32(fp + 0x10u))
        nat_runs(o + 0x11F0u, 0x20u, 8, [&](uint32_t start, uint32_t n) { ring_block(r, 21, start, n, o + 0x1230u + 16u * start, next); });
}
NATIVE(00D006E8)
{
    NAT_GATE(00D006E8);
    const uint32_t k = g32((uint32_t)ctx->gpr[2] - 0x6600u);
    nat_ring r = ring_open(ctx, g32(k - 0x7FD0u));
    nat_constants(&r, (uint32_t)ctx->gpr[3], g32(k - 0x7FCCu));
    ring_publish(&r);
    NAT_DONE();
}

#if defined(__aarch64__)
/* One 3x4 matrix into the vertex constants, as func_0006EA30 then func_00084EB0 do: S keeps a copy of the palette (+0x60,
 * 48 bytes a bone); when a row differs from the copy (vcmpeqfp: a NaN differs, -0 equals +0) the copy is written, and in
 * the parameter set P = [S+0x10], if there is one, the vectors 8 + 3 i ... (from +0x50) and their dirty bits (from +0x10,
 * most significant first). The bits are gathered in dirty[] and written once by nat_bones_end. */
struct nat_bones { uint32_t S, P, add; float32x4_t w[3]; uint32_t dirty[8]; int any; };
static inline nat_bones nat_bones_open(ppu_context* ctx, uint32_t o, uint32_t flag)
{
    nat_bones b; b.S = g32(o + 0x2Cu); b.P = g32(b.S + 0x10u); b.add = 0; b.any = 0;
    memset(b.dirty, 0, sizeof b.dirty);
    if (flag && vm_base[g32(g32(g32((uint32_t)ctx->gpr[2] - 0x7F78u) - 0x8000u)) + 0x6F0u]) {   /* func_00024540 */
        const uint32_t at = g32(o + 0x1Cu) + 0x1C0u;
        b.add = 1; b.w[0] = gv(at); b.w[1] = gv(at + 0x10u); b.w[2] = gv(at + 0x20u);
    }
    return b;
}
static inline void nat_bone(nat_bones* b, uint32_t i, float32x4_t r0, float32x4_t r1, float32x4_t r2)
{
    if (b->add) { r0 = vaddq_f32(r0, b->w[0]); r1 = vaddq_f32(r1, b->w[1]); r2 = vaddq_f32(r2, b->w[2]); }
    const uint32_t at = b->S + 0x60u + 0x30u * i;
    const uint32x4_t same = vandq_u32(vandq_u32(vceqq_f32(gv(at), r0), vceqq_f32(gv(at + 0x10u), r1)), vceqq_f32(gv(at + 0x20u), r2));
    if (vminvq_u32(same)) return;
    pv(at, r0); pv(at + 0x10u, r1); pv(at + 0x20u, r2);
    if (!b->P) return;
    const uint32_t first = 3u * i + 8u, to = b->P + 0x50u + 16u * first;
    for (uint32_t k = first; k < first + 3u; k++) b->dirty[k >> 5] |= 0x80000000u >> (k & 31u);
    b->any = 1;
    pv(to, r0); pv(to + 0x10u, r1); pv(to + 0x20u, r2);
}
static inline void nat_bones_end(nat_bones* b)
{
    if (!b->any) return;
    for (uint32_t w = 0; w < 8u; w++)
        if (b->dirty[w]) p32(b->P + 0x10u + 4u * w, g32(b->P + 0x10u + 4u * w) | b->dirty[w]);
}
#endif

/* func_0006EA30 (o, bone i, a matrix, flag): one bone. */
NATIVE(0006EA30)
{
#if defined(__aarch64__)
    const uint32_t i = (uint32_t)ctx->gpr[4], m = (uint32_t)ctx->gpr[5];
    if (i > 79u) return 0;   /* (its three vectors past the eight dirty words) */
    NAT_GATE(0006EA30);
    nat_bones b = nat_bones_open(ctx, (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[6]);
    nat_bone(&b, i, gv(m), gv(m + 0x10u), gv(m + 0x20u));
    nat_bones_end(&b);
    NAT_DONE();
#else
    return 0;
#endif
}

/* func_0006ED48 (a mesh's bones, 28 at most): r3 o, r4 the skeleton (+0xC: its matrices, 48 bytes each), r5 the meshes
 * (+8: 0x6C bytes each), r6 which, r7 a table from the mesh's bone numbers to the skeleton's (+4 how many, +8 16 bits
 * each) or 0, r8 the flag, r9 a matrix X before each or 0. The mesh's bone numbers are 16 bits from +0x34; the first
 * negative one ends the list. With X, row r of a bone M becomes X0 M[r][0] + X1 M[r][1] + X2 M[r][2] + K M[r][3], fused
 * in that order as the lift's vmaddfp, K a constant of the game's. */
#if defined(__aarch64__)
static inline void nat_mesh_bones(ppu_context* ctx, uint32_t o, uint32_t bones, uint32_t ids, uint32_t map, uint32_t flag, uint32_t x)
{
    nat_bones b = nat_bones_open(ctx, o, flag);
    float32x4_t X0 = vdupq_n_f32(0), X1 = X0, X2 = X0, K = X0;
    const float32x4_t z = vreinterpretq_f32_u32(vdupq_n_u32(0x80000000u));   /* -0.0: vmaddfp's "multiply" */
    if (x) { X0 = gv(x); X1 = gv(x + 0x10u); X2 = gv(x + 0x20u); K = gv(g32(g32((uint32_t)ctx->gpr[2] - 0x7EE0u) - 0x7F94u)); }
    const uint32_t from = g32(bones + 0xCu);
    for (uint32_t i = 0; i < 28u; i++) {
        int32_t id = (int16_t)g16(ids + 2u * i);
        if (id < 0) break;
        if (map) {
            if (id >= (int32_t)g32(map + 4u)) break;
            id = (int16_t)g16(g32(map + 8u) + 2u * (uint32_t)id);
            if (id < 0) break;
        }
        const uint32_t m = from + 0x30u * (uint32_t)id;
        float32x4_t r[3] = { gv(m), gv(m + 0x10u), gv(m + 0x20u) };
        if (x)
            for (int k = 0; k < 3; k++) {
                float32x4_t t = vfmaq_laneq_f32(z, X0, r[k], 0);
                t = vfmaq_laneq_f32(t, X1, r[k], 1); t = vfmaq_laneq_f32(t, X2, r[k], 2);
                r[k] = vfmaq_laneq_f32(t, K, r[k], 3);
            }
        nat_bone(&b, i, r[0], r[1], r[2]);
    }
    nat_bones_end(&b);
}
#endif
NATIVE(0006ED48)
{
#if defined(__aarch64__)
    NAT_GATE(0006ED48);
    nat_mesh_bones(ctx, (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], g32((uint32_t)ctx->gpr[5] + 8u) + (uint32_t)ctx->gpr[6] * 0x6Cu + 0x34u,
                   (uint32_t)ctx->gpr[7], (uint32_t)ctx->gpr[8] & 0xFFu, (uint32_t)ctx->gpr[9]);
    NAT_DONE();
#else
    return 0;
#endif
}

#if defined(__aarch64__)
/* A mesh's material into the parameters of its shader: S keeps a copy of each vector; where the new value differs
 * (vcmpeqfp / fcmpu: a NaN differs) the copy is written and, when S has a parameter set P = [S+0x10], the vector goes in
 * one of its blocks q (P + 0x10: the vertex program's, P + 0x11F0: the fragment program's): number n at q + 0x40 + 16 n,
 * its dirty bit n in q + 0, most significant first. The bits are gathered and written once by nat_mark_end. */
struct nat_mark { uint32_t S, q, bits[8]; int any; };
static inline nat_mark nat_mark_open(uint32_t S, uint32_t block)
{
    nat_mark m; memset(&m, 0, sizeof m); m.S = S;
    const uint32_t P = g32(S + 0x10u); m.q = P ? P + block : 0; return m;
}
static inline void nat_mark_put(nat_mark* m, uint32_t from, uint32_t to, float32x4_t v)   /* S + from, q + to */
{
    pv(m->S + from, v);
    if (!m->q) return;
    const uint32_t n = (to - 0x40u) >> 4;
    m->bits[n >> 5] |= 0x80000000u >> (n & 31u); m->any = 1; pv(m->q + to, v);
}
static inline void nat_mark_end(const nat_mark* m)
{
    if (!m->any) return;
    for (uint32_t w = 0; w < 8u; w++) if (m->bits[w]) p32(m->q + 4u * w, g32(m->q + 4u * w) | m->bits[w]);
}
static inline int nat_differs(float32x4_t a, float32x4_t b) { return !vminvq_u32(vceqq_f32(a, b)); }
static inline float32x4_t nat_f4(float x, float y, float z, float w) { const float v[4] = { x, y, z, w }; return vld1q_f32(v); }
static inline float32x4_t gvun(uint32_t ea) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(vm_base + ea))); }   /* any address */
static inline uint32_t nat_material(uint32_t model, uint32_t which) { return g32(g32(model + 8u) + (which << 4)); }
#endif

/* func_0006CC38 (o, model, which): twelve of the fragment program's vectors, three of the vertex program's. */
#if defined(__aarch64__)
static inline void nat_material_a(ppu_context* ctx, uint32_t S, uint32_t M)
{
    nat_mark f = nat_mark_open(S, 0x11F0u);
    for (uint32_t k = 0; k < 3u; k++) {
        const float a = gf(M + 0x24Cu + 4u * k);
        if (gf(S + 0x60u + 16u * k) != a) nat_mark_put(&f, 0x60u + 16u * k, 0x800u + 16u * k, nat_f4(a, 0, 0, 0));
    }
    float32x4_t v = gvun(M + 0x258u);
    if (nat_differs(gv(S + 0x90u), v)) nat_mark_put(&f, 0x90u, 0x830u, v);
    const float d = gf(M + 0x280u);
    if (gf(S + 0xA0u) != d)
        nat_mark_put(&f, 0xA0u, 0x840u, nat_f4(d, gf(g32((uint32_t)ctx->gpr[2] - 0x7EE0u) - 0x7FB0u) / d, 0, 0));
    const float b0 = gf(M + 0x268u), b1 = gf(M + 0x26Cu), b2 = gf(M + 0x270u);
    if (gf(S + 0xB0u) != b0 || gf(S + 0xC0u) != b1 || gf(S + 0xD0u) != b2) {
        nat_mark_put(&f, 0xB0u, 0x850u, nat_f4(b0, 0, 0, 0)); nat_mark_put(&f, 0xC0u, 0x860u, nat_f4(b1, 0, 0, 0));
        nat_mark_put(&f, 0xD0u, 0x870u, nat_f4(b2, 0, 0, 0));
    }
    v = vsetq_lane_f32(0.0f, gvun(M + 0x274u), 3);
    if (nat_differs(gv(S + 0xE0u), v)) nat_mark_put(&f, 0xE0u, 0x880u, v);
    float32x4_t t[3]; int other = 0;
    for (uint32_t k = 0; k < 3u; k++) {
        t[k] = nat_f4(gf(M + 0x284u + 8u * k), gf(M + 0x288u + 8u * k), 0, 0);
        other |= nat_differs(gv(S + 0xF0u + 16u * k), t[k]);
    }
    if (other) {
        nat_mark g = nat_mark_open(S, 0x10u);
        for (uint32_t k = 0; k < 3u; k++) nat_mark_put(&g, 0xF0u + 16u * k, 0x840u + 16u * k, t[k]);
        nat_mark_end(&g);
    }
    const float e0 = gf(M + 0x29Cu), e1 = gf(M + 0x2A0u), e2 = gf(M + 0x2A4u);
    if (gf(S + 0x120u) != e0 || gf(S + 0x124u) != e1 || gf(S + 0x128u) != e2)
        nat_mark_put(&f, 0x120u, 0x8A0u, nat_f4(e0, e1, e2, 0));
    nat_mark_end(&f);
}
#endif
NATIVE(0006CC38)
{
#if defined(__aarch64__)
    NAT_GATE(0006CC38);
    nat_material_a(ctx, g32((uint32_t)ctx->gpr[3] + 0x40u), nat_material((uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5]));
    NAT_DONE();
#else
    return 0;
#endif
}

/* func_0006D250 (o, model, which): two colours, each times its fourth number, and one number four times over. */
#if defined(__aarch64__)
static inline void nat_material_b(ppu_context* ctx, uint32_t S, uint32_t M)
{
    const float w = gf(g32((uint32_t)ctx->gpr[2] - 0x7D3Cu) - 0x7FC8u);
    nat_mark f = nat_mark_open(S, 0x11F0u);
    for (uint32_t k = 0; k < 2u; k++) {
        const float32x4_t c = gvun(M + 0x1FCu + 16u * k), v = vsetq_lane_f32(w, vmulq_laneq_f32(c, c, 3), 3);
        if (nat_differs(gv(S + 0x170u + 16u * k), v)) nat_mark_put(&f, 0x170u + 16u * k, 0x680u + 16u * k, v);
    }
    const float a = gf(M + 0x21Cu);
    if (gf(S + 0x190u) != a)
        nat_mark_put(&f, 0x190u, 0x6A0u, nat_f4(a, a, a, gf(g32((uint32_t)ctx->gpr[2] - 0x7EE0u) - 0x7FB0u)));
    nat_mark_end(&f);
}
#endif
NATIVE(0006D250)
{
#if defined(__aarch64__)
    NAT_GATE(0006D250);
    nat_material_b(ctx, g32((uint32_t)ctx->gpr[3] + 0x30u), nat_material((uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5]));
    NAT_DONE();
#else
    return 0;
#endif
}

/* func_0006E600 (o, model, which, f1): three pairs of numbers, each times f1. */
#if defined(__aarch64__)
static inline void nat_material_c(uint32_t S, uint32_t M, float by)
{
    nat_mark g = nat_mark_open(S, 0x10u);
    for (uint32_t k = 0; k < 3u; k++) {
        const float32x4_t v = vmulq_n_f32(nat_f4(gf(M + 0x224u + 8u * k), gf(M + 0x228u + 8u * k), 0, 0), by);
        if (nat_differs(gv(S + 0x1B0u + 16u * k), v)) nat_mark_put(&g, 0x1B0u + 16u * k, 0x7C0u + 16u * k, v);
    }
    nat_mark_end(&g);
}
#endif
NATIVE(0006E600)
{
#if defined(__aarch64__)
    NAT_GATE(0006E600);
    nat_material_c(g32((uint32_t)ctx->gpr[3] + 0x30u), nat_material((uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5]), (float)ctx->fpr[1]);
    NAT_DONE();
#else
    return 0;
#endif
}

/* func_00CFEED8 (set, volume): the set's items still to be tested (+0xC, a bit each; the items at +0x10) against a volume,
 * item->vtable[0x3C](volume): 1 (across), it stays; 2 (in), its bit goes from +0xC and turns in +8; else (out) it goes
 * from +0xC. The items are nearly all six planes and the volume a box, which the game finds out in four virtual calls
 * (item, volume, item again, then func_00A45190): followed here through the same tables, the last one called directly. */
static inline uint32_t nat_volume(ppu_context* ctx, const nat_box_k* k, uint32_t item, uint32_t vol)
{
    const uint32_t toc = (uint32_t)ctx->gpr[2], a = g32(g32(item) + 0x3Cu);
    if (__builtin_expect(t_chk, 0)) { nat_saw(item, 0x80u); nat_saw(vol, 0x40u); }
    if (g32(a) == 0x00D01E70u && g32(a + 4u) == toc) {
        const uint32_t b = g32(g32(vol) + 0x38u);
        if (g32(b) == 0x00D01298u && g32(b + 4u) == toc) {
            const uint32_t c = g32(g32(item) + 0x28u);
            if (g32(c) == 0x00D03AC0u && g32(c + 4u) == toc) return nat_box_planes(k, item + 0x10u, vol + 0x10u);
        }
    }
    return nat_vcall<4>(ctx, item, 0x3Cu, vol);
}
NATIVE(00CFEED8)
{
    NAT_GATE(00CFEED8);
    const uint32_t set = (uint32_t)ctx->gpr[3], vol = (uint32_t)ctx->gpr[4], todo = g32(set + 0xCu);
    if (todo) {
        const nat_box_k k = nat_box_open(ctx);
        uint32_t left = todo, in = g32(set + 8u); const uint32_t in0 = in;
        for (uint32_t m = todo; m; m &= m - 1u) {
            const uint32_t bit = m & (0u - m), r = nat_volume(ctx, &k, g32(set + 0x10u + 4u * (uint32_t)__builtin_ctz(m)), vol);
            if (r == 1u) continue;
            left ^= bit;
            if (r == 2u) in ^= bit;
        }
        if (left != todo) p32(set + 0xCu, left);
        if (in != in0) p32(set + 8u, in);
    }
    NAT_DONE();
}

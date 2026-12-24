/* Point lights past the game's 512, with mods (docs/184 stage 6c, docs/185 8.11).
 *
 * The scene's light pool (made by func_005E3D70 or func_005E41D8) is one object: 512 lights of 0x30 bytes at +0x10,
 * the count in use at +0x6010 and 512 16-bit handles at +0x6014 (the ones in use first, then the free ones). A light
 * is known by its handle, its index in the pool. Eight functions of the game use the pool:
 *   func_005E3CA0, func_005E3E88, func_005E40B0  make a light of one of three kinds: with the count at 512 they
 *                  return -1 and no light is made (and none drawn); else the next free handle's light is set up
 *                  (func_005E3518, func_005E3670 or func_005E3400), the drawing side is told (func_005E52E8 with the
 *                  pool's +4) and the handle is returned;
 *   func_005E3F58  a light's drawing object (+0x24), 0 for a handle past 511;
 *   func_005E3C58  updates a light (func_005E3100), nothing for a handle past 511;
 *   func_005E3F90  takes a light out: its handle goes back among the free ones, the drawing side is told
 *                  (func_005E4F18), and the light is cleared (func_005E3170);
 *   func_005E3D70, func_005E41D8 make the pool; func_005E42F0, func_005E43E0, func_005E44D0 take it down.
 * func_005E45D8 counts the lights by kind for a debug print only; it doesn't see the ones here.
 *
 * Here, with mods on (and the game's heaps at their mods sizes, des_vram.cpp), a pool that is full gets a second one,
 * a shadow: a block of the game's heap laid out as a pool, with 512 more lights for handles 513 to 1024. Its +4 is a
 * copy of the pool's, so the drawing side is told about its lights as about the game's. The game's own code makes,
 * reads and takes out the lights there: each of its functions above, at its test of the count or the handle, gets the
 * shadow in place of the pool (r3, and r31 where it keeps it), with the shadow's count and first handle set so that
 * its next step lands on the light wanted. Its count and handles (+0x6010, +0x6014) are scratch the hook sets each
 * time (handle 512's place, never a light), and the lights in use are kept here. Hooks:
 *   0x005E3CCC, 0x005E3EB4, 0x005E40DC  the three makers' cmpwi r0,511 (r0 the count, r31 and r3 the pool), through
 *               des_limits.cpp's des_limit_hook (des_point_lights_add): with the 512 in use, a free light here;
 *   0x005E3F60  func_005E3F58's cmplwi r4,511 (r3 the pool, r4 the handle);
 *   0x005E3C6C  func_005E3C58's the same;
 *   0x005E3F90  func_005E3F90's the same: a light here is taken out by the game's code, then its handle is free;
 *   0x005E3DD4, 0x005E423C  the two constructors' stw r0,0x6414(r27): a new pool (maybe at an old one's address)
 *               has no shadow;
 *   0x005E431C, 0x005E440C, 0x005E4500  the three destructors' lwz r3,0x6414(r3) (r28, r28 and r27 the pool): the
 *               shadow's lights are destroyed as the game destroys its own (each one's virtual function 0), and the
 *               block is kept for the next pool.
 * With the 512 here full too, the game does what it did: -1, and des_limits.cpp's line.
 *
 * Knob (tests): DES_POINT_LIGHTS_FILL=<1-511> makes the pool count as full with that many fewer lights (at 512 - n),
 * so the lights here are used in an area with fewer. It works with them off too (no mods): then the lights past
 * 512 - n aren't made, to see what a full pool does. */
#include "ps3emu/ppu_lift.h"
#include "des_region.h"   /* DES_AT: the running disc's addresses */
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#ifndef PS3_GAME_SPLIT   /* DES_SPLIT: the game DLL's (ps3emu/game_split.h) */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
extern "C" void ps3_indirect_call(ppu_context* ctx);   /* ppu_loader.cpp: a call to the guest address in CTR */
extern "C" void ds_memalign(ppu_context* ctx);          /* des_heap.cpp: (align, size) -> the guest heap's block */
extern "C" int des_mods_heaps(void);                    /* des_vram.cpp: the game's heaps at their mods sizes */

namespace {

constexpr uint32_t kLightMake = 0x005E31F0u;   /* (light): a pool's light as its constructor makes it. A leaf */

constexpr int kPool = 512;          /* the game's */
constexpr int kMore = 512;          /* here, per pool */
constexpr uint32_t kLightSize = 0x30u;
constexpr uint32_t kCount = 0x6010u;    /* the pool's count */
constexpr uint32_t kHandles = 0x6014u;  /* its handles (16 bits each) */
constexpr int kFirst = kPool + 1;       /* the first handle here (kPool's place is the shadow's count and handles) */
constexpr uint32_t kShadowSize = 0x10u + uint32_t(kFirst + kMore) * kLightSize;

struct Shadow {
    uint32_t pool = 0;    /* the game's pool it belongs to; 0: a block kept for the next */
    uint32_t block = 0;   /* the shadow (guest address) */
    bool made = false;    /* its lights constructed */
    bool used[kMore] = {};
    int n = 0;            /* lights in use */
};

std::mutex s_mtx;                 /* the shadows; never held across a call into the game */
std::atomic<bool> s_no_room{false};   /* the heap had no room for a shadow: not tried again until a new pool */
std::vector<Shadow*> s_shadows;   /* (few: one per pool that ever filled) */
int s_most = 0;                   /* the most lights here in use at once, this run */
unsigned s_made = 0;              /* lights made here, this run (for the log's pace) */

bool on()
{
    static const bool v = des_mods_heaps() != 0;
    return v;
}

/* DES_POINT_LIGHTS_FILL: how many fewer lights the pool takes. */
int fill()
{
    static const int n = [] {
        const char* v = std::getenv("DES_POINT_LIGHTS_FILL");
        int k = v ? std::atoi(v) : 0;
        k = k < 0 ? 0 : k > kPool - 1 ? kPool - 1 : k;
        if (k)
            std::fprintf(stderr, "[lights] DES_POINT_LIGHTS_FILL: the point light pool counts as full at %d lights\n",
                         kPool - k);
        return k;
    }();
    return n;
}

/* The game's function at `code` with r3, its TOC in r2; r3 after. The caller keeps the registers (Regs). */
uint32_t call(ppu_context* ctx, uint32_t code, uint32_t toc, uint32_t a)
{
    ctx->gpr[2] = toc;
    ctx->gpr[3] = a;
    ctx->ctr = code;
    ps3_indirect_call(ctx);
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
    return uint32_t(ctx->gpr[3]);
}

/* All of the thread's registers, put back when it goes. */
struct Regs {
    ppu_context* ctx;
    uint64_t g[32];
    double f[32];
    uint8_t v[32][16];
    uint64_t lr, ctr;
    uint32_t cr, xer;
    explicit Regs(ppu_context* c) : ctx(c)
    {
        std::memcpy(g, c->gpr, sizeof g);
        std::memcpy(f, c->fpr, sizeof f);
        std::memcpy(v, c->vr, sizeof v);
        lr = c->lr;
        ctr = c->ctr;
        cr = ppu_cr_pack(c);
        xer = c->xer;
    }
    ~Regs()
    {
        std::memcpy(ctx->gpr, g, sizeof g);
        std::memcpy(ctx->fpr, f, sizeof f);
        std::memcpy(ctx->vr, v, sizeof v);
        ctx->lr = lr;
        ctx->ctr = ctr;
        ppu_cr_unpack(ctx, cr);
        ctx->xer = xer;
    }
};

uint32_t light_at(uint32_t block, int h) { return block + 0x10u + uint32_t(h) * kLightSize; }

/* (s_mtx held) The pool's shadow, or none. */
Shadow* find(uint32_t pool)
{
    for (Shadow* s : s_shadows)
        if (s->pool == pool) return s;
    return nullptr;
}

/* The pool's shadow, made (or a kept block taken) if it has none; none if the heap has no room. Calls into the game:
 * the caller keeps the registers. */
Shadow* get(ppu_context* ctx, uint32_t pool)
{
    Shadow* s = nullptr;
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        if ((s = find(pool))) return s;
        for (Shadow* k : s_shadows)
            if (!k->pool) {
                s = k;
                break;
            }
        if (s) s->pool = pool;   /* (taken now, so no other thread takes it) */
    }
    if (!s) {
        if (s_no_room.load()) return nullptr;   /* (an adder runs for each light, each frame: no retry, no log flood) */
        ctx->gpr[3] = 16;
        ctx->gpr[4] = kShadowSize;
        ds_memalign(ctx);
        const uint32_t b = uint32_t(ctx->gpr[3]);
        if (!b) {
            s_no_room = true;
            std::fprintf(stderr, "[lights] no room in the heap for %u more point lights' pool\n", unsigned(kMore));
            return nullptr;
        }
        for (uint32_t o = 0; o < kShadowSize; o += 4) vm_write32(b + o, 0);
        s = new Shadow;
        s->pool = pool;
        s->block = b;
        std::lock_guard<std::mutex> lock(s_mtx);
        s_shadows.push_back(s);
    }
    if (!s->made) {
        const uint32_t toc = uint32_t(ctx->gpr[2]);
        ctx->lr = DES_AT(0x005E3CCCu);   /* (an address in a maker: the callee returns to here anyway) */
        for (int i = 0; i < kMore; i++) call(ctx, DES_AT(kLightMake), toc, light_at(s->block, kFirst + i));
        s->made = true;
    }
    return s;
}

/* The game's code at a test of `pool` goes on with the shadow: r3 (and r31) the shadow, its count `count` and its
 * first handle `h`, with its +4 the pool's. */
void point_at(ppu_context* ctx, const Shadow* s, uint32_t pool, int h, uint32_t count)
{
    vm_write32(s->block + 4u, vm_read32(pool + 4u));
    vm_write32(s->block + kCount, count);
    vm_write16(s->block + kHandles, uint16_t(h));
    ctx->gpr[3] = s->block;
}

/* (s_mtx held) A handle in the shadow's range, of the pool at r3: the shadow, else none. */
Shadow* handle_here(ppu_context* ctx, int* h)
{
    const uint32_t pool = uint32_t(ctx->gpr[3]);
    *h = int(uint32_t(ctx->gpr[4]));
    if (*h < kFirst || *h >= kFirst + kMore) return nullptr;
    return find(pool);
}

/* A destructor of the pool: the shadow's lights go as the game's do, and its block is kept. */
void pool_gone(ppu_context* ctx, uint32_t pool)
{
    Shadow* s;
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        if (!(s = find(pool))) return;
        if (s->n)
            std::fprintf(stderr, "[lights] the point light pool goes, with %d light%s past the game's 512\n", s->n,
                         s->n == 1 ? "" : "s");
        std::memset(s->used, 0, sizeof s->used);
        s->n = 0;
    }
    if (s->made) {
        Regs keep(ctx);
        ctx->lr = DES_AT(0x005E431Cu);   /* (an address in a destructor: the callee returns to here anyway) */
        for (int i = 0; i < kMore; i++) {
            const uint32_t light = light_at(s->block, kFirst + i);
            const uint32_t desc = vm_read32(vm_read32(light));   /* its virtual function 0, as the game calls it */
            ctx->gpr[2] = vm_read32(desc + 4u);
            ctx->gpr[3] = light;
            ctx->ctr = vm_read32(desc);
            ps3_indirect_call(ctx);
            while (g_trampoline_fn) {
                void (*tf)(void*) = g_trampoline_fn;
                g_trampoline_fn = nullptr;
                tf(ctx);
            }
        }
        s->made = false;
    }
    std::lock_guard<std::mutex> lock(s_mtx);
    s->pool = 0;
}

}  // namespace

/* From des_limit_hook, at a maker's cmpwi r0,511 (r0 the count, r3 and r31 the pool, r9 twice the count):
 * 1 when the light is made in the shadow, -1 when the pool is full and it isn't (the game returns -1), 0 when the
 * pool has room. */
extern "C" int des_point_lights_add(ppu_context* ctx)
{
    const int count = int(int32_t(uint32_t(ctx->gpr[0])));
    if (count < kPool - fill()) return 0;
    if (!on()) {
        ctx->crf[7] = 4;   /* "greater": full (with DES_POINT_LIGHTS_FILL, before the game's 512) */
        return -1;
    }
    const uint32_t pool = uint32_t(ctx->gpr[31]);
    Shadow* s;
    {
        Regs keep(ctx);
        s = get(ctx, pool);
    }
    if (!s) {
        ctx->crf[7] = 4;
        return -1;
    }
    int h = -1, used;
    unsigned made;
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        for (int i = 0; i < kMore; i++)
            if (!s->used[i]) {
                h = i;
                break;
            }
        if (h < 0) {
            ctx->crf[7] = 4;
            return -1;
        }
        s->used[h] = true;
        used = ++s->n;
        if (used > s_most) s_most = used;
        made = ++s_made;
    }
    point_at(ctx, s, pool, kFirst + h, 0);
    ctx->gpr[31] = s->block;
    ctx->gpr[9] = 0;   /* twice the shadow's count: its first handle's place */
    ctx->crf[7] = 8;   /* "less": room */
    if (made <= 4 || made % 100 == 0)
        std::fprintf(stderr, "[lights] the point light pool is full (%d%s), so light %d is made past it (%d there now)\n",
                     kPool - fill(), fill() ? " with DES_POINT_LIGHTS_FILL" : "", kFirst + h, used);
    return 1;
}

/* For des_limit_hook's count: the lights in use past the game's pool now (in all pools). */
extern "C" int des_point_lights_extra(void)
{
    std::lock_guard<std::mutex> lock(s_mtx);
    int n = 0;
    for (const Shadow* s : s_shadows) n += s->n;
    return n;
}

/* des_limits.cpp (the Mods screens' meter): how many lights there can be, the game's 512 or 1024 with mods. */
extern "C" int des_point_lights_limit(void)
{
    return on() ? kPool + kMore : kPool;
}

/* For des_limits' report line: the most lights past the game's pool at once this run (0: none). */
extern "C" int des_point_lights_most(void)
{
    std::lock_guard<std::mutex> lock(s_mtx);
    return s_most;
}

/* Instruction hooks (port/insn_hooks.txt), with the US disc's addresses as keys. */
extern "C" void des_point_lights_hook(ppu_context* ctx, uint32_t addr)
{
    switch (addr) {
    case 0x005E3F60u:   /* func_005E3F58 (a light's drawing object), cmplwi r4,511 (r3 the pool, r4 the handle) */
    case 0x005E3C6Cu: { /* func_005E3C58 (update a light), the same */
        int h;
        std::lock_guard<std::mutex> lock(s_mtx);
        if (const Shadow* s = handle_here(ctx, &h)) {
            ctx->gpr[3] = s->block;
            ctx->crf[7] = 8;   /* "less": a handle of the pool's */
            static int told;
            if (fill() && told < 4) {   /* (tests: a light past the pool has a drawing object, 0x8....... when made) */
                told++;
                std::fprintf(stderr, "[lights] light %d: its drawing object is 0x%08X\n", h,
                             unsigned(vm_read32(light_at(s->block, h) + 0x24u)));
            }
        }
        break;
    }
    case 0x005E3F90u: { /* func_005E3F90 (take a light out), cmplwi r4,511 (r3 the pool, r4 the handle) */
        int h;
        const uint32_t pool = uint32_t(ctx->gpr[3]);
        std::lock_guard<std::mutex> lock(s_mtx);
        Shadow* s = handle_here(ctx, &h);
        if (!s || !s->used[h - kFirst]) return;   /* (not in use: the game's test says "greater", and nothing is done) */
        s->used[h - kFirst] = false;
        s->n--;
        point_at(ctx, s, pool, h, 1);   /* (the game's walk finds it first, and its count goes to 0) */
        ctx->crf[7] = 8;
        break;
    }
    case 0x005E3DD4u:   /* func_005E3D70, stw r0,0x6414(r27): a new pool (r27) */
    case 0x005E423Cu: { /* func_005E41D8, the same */
        std::lock_guard<std::mutex> lock(s_mtx);
        s_no_room = false;   /* (a new area: the heap may have room again) */
        if (Shadow* s = find(uint32_t(ctx->gpr[27]))) {   /* (an old pool's, never taken down: its lights are gone) */
            std::memset(s->used, 0, sizeof s->used);
            s->n = 0;
            s->made = false;
            s->pool = 0;
        }
        break;
    }
    case 0x005E431Cu:   /* func_005E42F0, lwz r3,0x6414(r3): the pool (r28) goes */
    case 0x005E440Cu:   /* func_005E43E0, the same */
        pool_gone(ctx, uint32_t(ctx->gpr[28]));
        break;
    case 0x005E4500u:   /* func_005E44D0, the same (r27 the pool) */
        pool_gone(ctx, uint32_t(ctx->gpr[27]));
        break;
    default:
        return;
    }
}

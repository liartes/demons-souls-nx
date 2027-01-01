/* nx_des_area.cpp -- DES_AREA=w,b[,point]: load the area mWW_BB once, from a level, as the level scripts'
 * WarpNextStage does. Soulbrandt's des_dev.cpp has it, with the cheats, which this port leaves out; a test that has
 * to load the Nexus (1,0) needs only this. The game saves on the way: back the console's save up first. */
#include "ps3emu/ppu_lift.h"
#include "../../third_party/soulbrandt/port/des_guest.h"
#include "../../third_party/soulbrandt/port/des_region.h"
#include "../../third_party/soulbrandt/port/des_game_calls.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef g_trampoline_fn     /* (a split build's header has it as a macro) */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
extern "C" void ps3_indirect_call(ppu_context* ctx);

constexpr uint32_t kChrMan = 0x01B3D6E0u;

/* (the five below: des_dev.cpp's) */
static bool guest_ptr_ok(uint32_t a)   /* as in des_options.cpp: the stack area too */
{
    return des_guest_word(a);   /* des_guest.h */
}

static float vm_readf(uint32_t ea)
{
    const uint32_t bits = vm_read32(ea);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

uint32_t nx_level_pgd()   /* (also nx_des_cheats.cpp) */
{
    const uint32_t man = vm_read32(DES_AT(kChrMan)), base = vm_read32(DES_AT(0x019AD7BCu));
    uint32_t slot_p = 0, gm = 0, pgd = 0;
    if (!guest_ptr_ok(man) || !guest_ptr_ok(vm_read32(man + 0x1BC)) || !guest_ptr_ok(base) ||
        !guest_ptr_ok(slot_p = vm_read32(base - 0x8000u)) || !guest_ptr_ok(gm = vm_read32(slot_p)) ||
        !guest_ptr_ok(pgd = vm_read32(gm + 8)))
        return 0;   /* not in a level yet */
    const uint32_t stats = vm_read32(pgd + 0x128 + 0x1A8), remo = vm_read32(DES_AT(0x01B3A28Cu));
    const bool cut = guest_ptr_ok(remo) && (vm_read32(remo + 0x28) || vm_read32(remo + 0x40) ||
                                            vm_read32(remo + 0x58) || vm_read32(remo + 0x70));
    if (!guest_ptr_ok(stats) || !(vm_readf(stats + 0x498) > 0.0f) || cut) return 0;
    return pgd;
}

uint32_t nx_call_game(ppu_context* ctx, void (*fn)(ppu_context*), const uint32_t* a, int na)
{
    uint64_t g[32]; double f[32]; uint8_t v[32][16];
    memcpy(g, ctx->gpr, sizeof g); memcpy(f, ctx->fpr, sizeof f); memcpy(v, ctx->vr, sizeof v);
    const uint64_t lr = ctx->lr, ctr = ctx->ctr;
    const uint32_t cr = ppu_cr_pack(ctx), xer = ctx->xer;
    ctx->gpr[1] -= 0x1000; ctx->gpr[2] = DES_AT(0x019B5040u);
    for (int i = 0; i < na && i < 8; i++) ctx->gpr[3 + i] = a[i];
    ctx->lr = DES_AT(0x00724E40u);
    fn(ctx);
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
    const uint32_t r3 = (uint32_t)ctx->gpr[3];
    memcpy(ctx->gpr, g, sizeof g); memcpy(ctx->fpr, f, sizeof f); memcpy(ctx->vr, v, sizeof v);
    ctx->lr = lr; ctx->ctr = ctr; ppu_cr_unpack(ctx, cr); ctx->xer = xer;
    return r3;
}

static uint32_t call_addr(ppu_context* ctx, uint32_t code, const uint32_t* a, int na)
{
    const uint64_t ctr = ctx->ctr;
    ctx->ctr = code;
    const uint32_t r3 = nx_call_game(ctx, ps3_indirect_call, a, na);
    ctx->ctr = ctr;
    return r3;
}

#ifdef DESNX_TOUR
/* A test build only (-DDESNX_TOUR=ON): DES_TOUR=<file> takes the player through areas that the save has not opened, so that
 * the renderer meets their shaders (assets/shader_list.txt). The file, one a line: "A w b [point]" loads mWW_BB, "S x y z"
 * puts the player there for DES_TOUR_HOLD frames (100), "H n" changes that number, "C owner object behaviour" is the
 * scripts' CastPointSpell (235 1147 10190 in m02_00 sets off an explosive barrel) then as many frames. The player's health is put back at each
 * frame. An area that does not come in a minute: every thread's stack to SD_LOG/freeze.txt. */
extern "C" void nx_game_threads_dump(const char* why);
static bool tour_tick(ppu_context* ctx)
{
    struct Step { char k; int a[3]; float p[3]; };
    static Step* step;
    static int n = -1, at, hold = 100, held, ready, gone, hp, waited;
    static bool loading;
    if (n < 0) {
        n = 0;
        const char* e = getenv("DES_TOUR");
        FILE* f = e && *e ? fopen(e, "r") : nullptr;
        if (!f) return false;
        if (const char* h = getenv("DES_TOUR_HOLD")) hold = atoi(h);
        step = static_cast<Step*>(calloc(8192, sizeof *step));
        char l[128];
        while (step && n < 8192 && fgets(l, sizeof l, f)) {
            Step s{};
            s.k = l[0];
            if (s.k == 'A') {
                const int c = sscanf(l + 1, "%d %d %d", &s.a[0], &s.a[1], &s.a[2]);
                if (c < 2) continue;
                if (c < 3) s.a[2] = s.a[0] == 1 ? -1 : s.a[1] == 0 ? 999 : 998 - s.a[1];
            } else if (s.k == 'C') {
                if (sscanf(l + 1, "%d %d %d", &s.a[0], &s.a[1], &s.a[2]) != 3) continue;
            } else if (s.k == 'H') {
                if (sscanf(l + 1, "%d", &s.a[0]) != 1) continue;
            } else if (s.k != 'S' || sscanf(l + 1, "%f %f %f", &s.p[0], &s.p[1], &s.p[2]) != 3) continue;
            step[n++] = s;
        }
        fclose(f);
        fprintf(stderr, "[tour] %d steps, %d frames each\n", n, hold);
    }
    if (at >= n) return n > 0;
    if (!nx_level_pgd()) {   /* loading, dead or in a cutscene */
        ready = 0;
        if (loading) gone = 1;
        if (++waited == 2700 || waited == 3300) {
            fprintf(stderr, "[tour] step %d: no level for %d frames\n", at, waited);
            nx_game_threads_dump("no level (DES_TOUR)");
        }
        return true;
    }
    waited = 0;
    const uint32_t me = vm_read32(vm_read32(DES_AT(kChrMan)) + 0x1BC);
    const int now = (int)vm_read32(me + 0x3C4);
    if (now > hp) hp = now;
    else if (now > 0 && now < hp) vm_write32(me + 0x3C4, (uint32_t)hp);
    if (++ready < 90) return true;
    if (loading && !gone && ready < 900) return true;   /* (the area it leaves: up to 30 s) */
    if (loading) { loading = false; gone = 0; held = 0; fprintf(stderr, "[tour] step %d/%d: in the area\n", at, n); }
    const Step& s = step[at];
    if (s.k == 'A') {
        fprintf(stderr, "[tour] step %d/%d: loading m%02d_%02d, point %d\n", at, n, s.a[0], s.a[1], s.a[2]);
        const uint32_t a[6] = {0, (uint32_t)s.a[0], (uint32_t)s.a[1], 0, 0, (uint32_t)s.a[2]};
        call_addr(ctx, DES_AT(0x00451430u), a, 6);
        loading = true; gone = 0; ready = 0; at++;
        return true;
    }
    if (s.k == 'H') { hold = s.a[0]; at++; return true; }
    if (s.k == 'C') {
        if (held == 0) {
            const uint32_t a[7] = {0, (uint32_t)s.a[0], (uint32_t)s.a[1], (uint32_t)s.a[2], 0, 0, 0};
            fprintf(stderr, "[tour] step %d/%d: CastPointSpell(%d, %d, %d)\n", at, n, s.a[0], s.a[1], s.a[2]);
            call_addr(ctx, 0x00447048u, a, 7);   /* (BLES00932's own address) */
        }
        if (++held >= hold) { held = 0; if (++at == n) fprintf(stderr, "[tour] done\n"); }
        return true;
    }
    uint32_t q = vm_read32(me + 0x20);
    const bool placed = guest_ptr_ok(q) && guest_ptr_ok(q = vm_read32(q + 0x10));
    if (held == 0 || (placed && vm_readf(q + 0x14) < s.p[1] - 4.0f)) {   /* (again when the player falls) */
        uint8_t v2[16], be[16] = {};
        memcpy(v2, &ctx->vr[2], 16);
        for (int i = 0; i < 3; i++) {
            const float c = s.p[i] + (i == 1 ? 0.3f : 0.0f);
            uint32_t b;
            memcpy(&b, &c, 4);
            for (int k = 0; k < 4; k++) be[4 * i + k] = (uint8_t)(b >> (24 - 8 * k));
        }
        memcpy(&ctx->vr[2], be, 16);
        const uint32_t a[1] = {me};
        call_addr(ctx, DES_AT(0x00273BE0u), a, 1);   /* the scripts' LoadChrPos (des_dev.cpp, warp_chr) */
        memcpy(&ctx->vr[2], v2, 16);
    }
    if (++held >= hold) {
        held = 0;
        if (++at % (hold < 10 ? 100 : 10) == 0 || at == n) fprintf(stderr, "[tour] step %d/%d\n", at, n);
        if (at == n) fprintf(stderr, "[tour] done\n");
    }
    return true;
}
#endif

/* Once a frame on the main thread (des_menu_tick). */
void nx_cheats_tick(ppu_context* ctx);   /* nx_des_cheats.cpp */

extern "C" void desnx_area_tick(ppu_context* ctx)
{
    nx_cheats_tick(ctx);
#ifdef DESNX_TOUR
    if (tour_tick(ctx)) return;
#endif
    static int state = -1, frames, w, b, point;     /* state: 0 nothing to do, 1 waits for a level */
    if (state < 0) {
        const char* e = getenv("DES_AREA");
        const int n = e ? sscanf(e, "%d,%d,%d", &w, &b, &point) : 0;
        state = n >= 2 && w >= 1 && w <= 99 && b >= 0 && b <= 99;
        if (n < 3) point = w == 1 ? -1 : b == 0 ? 999 : 998 - b;
    }
    if (!state) return;
    frames = nx_level_pgd() ? frames + 1 : 0;
    if (frames < 90) return;
    state = 0;
    fprintf(stderr, "[area] DES_AREA: loading m%02d_%02d, arriving at point %d\n", w, b, point);
    const uint32_t a[6] = {0, (uint32_t)w, (uint32_t)b, 0, 0, (uint32_t)point};
    call_addr(ctx, DES_AT(0x00451430u), a, 6);
}

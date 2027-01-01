/* nx_des_cheats.cpp -- three settings that make the game easier (settings.txt), all off without their line:
 *   DES_GOD=1     the player's health, magic and stamina no longer go down. What kills outright still does (a fall into the
 *                 void, a grab that kills, the level scripts' own deaths), so that no event of the game waits for ever.
 *   DES_ATK=<x>   the damage of the player's hits on others, times x (0 to 1000).
 *   DES_SOULS=<n> once a start, in the first level: the souls held made up to n (999999999 at most, the game's own limit);
 *                 never taken away, and not added again at the next start if they are still there.
 * The first two are Soulbrandt's des_dev.cpp (its sites, checks and registers: docs/55 there) without its developer
 * tools: the lift calls des_dev_hook after each instruction of the dev block of port/insn_hooks.txt, for every character,
 * hence the test for the player at each. The addresses are the American disc's, as everywhere in the port. */
#include "ps3emu/ppu_lift.h"
#include "../../third_party/soulbrandt/port/des_guest.h"
#include "../../third_party/soulbrandt/port/des_region.h"
#include "../../third_party/soulbrandt/port/des_game_calls.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

uint32_t nx_level_pgd();   /* nx_des_area.cpp: the player's data, 0 out of a level */
uint32_t nx_call_game(ppu_context* ctx, void (*fn)(ppu_context*), const uint32_t* a, int na);

namespace {

constexpr uint32_t kChrMan = 0x01B3D6E0u;                       /* *(*kChrMan + 0x1BC) = the player */
constexpr uint32_t kChrMp = 0x3CCu, kChrStamina = 0x3D4u;       /* ints */
constexpr uint32_t kRecHpDamage = 0x14Cu, kRecType = 0x28u;     /* a damage record: the final damage and its type, ints */
constexpr uint32_t kPgdSouls = 0x78u;
constexpr long     kSoulsCap = 999999999;                       /* the game's own (AddSoul) */

/* Read once: the settings are in the environment before the game starts, and nothing changes them after. */
struct Knobs {
    bool god; float atk; long souls;
    Knobs()
    {
        const char* e = getenv("DES_GOD");
        god = e && atoi(e) != 0;
        e = getenv("DES_ATK");
        char* end = nullptr;
        atk = e ? strtof(e, &end) : 1.0f;
        if (!e || end == e || !std::isfinite(atk)) atk = 1.0f;
        atk = atk < 0.0f ? 0.0f : atk > 1000.0f ? 1000.0f : atk;
        e = getenv("DES_SOULS");
        souls = e ? strtol(e, nullptr, 10) : 0;
        souls = souls < 0 ? 0 : souls > kSoulsCap ? kSoulsCap : souls;
        if (god || atk != 1.0f || souls)
            fprintf(stderr, "[cheats] on, from settings.txt: DES_GOD=%d DES_ATK=%g DES_SOULS=%ld\n", (int)god, atk, souls);
    }
};
const Knobs& knobs() { static const Knobs k; return k; }

uint32_t player()
{
    uint32_t p = vm_read32(DES_AT(kChrMan));
    return des_guest_word(p) && des_guest_word(p = vm_read32(p + 0x1BC)) ? p : 0;
}

/* cr7 as the lifter's cmpwi leaves it */
void set_cr7(ppu_context* ctx, int32_t a, int32_t b) { ppu_cr_set(ctx, 7, (uint8_t)(a < b ? 8u : a > b ? 4u : 2u)); }

} // namespace

extern "C" int des_dev_cheats_used(void) { return 0; }   /* (no network to keep out of: this port has none) */

extern "C" void des_dev_hook(ppu_context* ctx, uint32_t addr)
{
    const Knobs& k = knobs();
    if (__builtin_expect(!k.god && k.atk == 1.0f, 1)) return;
    const uint32_t me = player();
    if (!me) return;
    const auto u = [&](int r) { return (uint32_t)ctx->gpr[r]; };
    const auto s = [&](int r) { return (int32_t)(uint32_t)ctx->gpr[r]; };
    if (addr == 0x0028B224u) {   /* a hit's damage just worked out: attacker r29, record r28 */
        const uint32_t rec = u(28);
        if (k.atk == 1.0f || u(29) != me || !des_guest_word(rec)) return;
        const int32_t d = (int32_t)vm_read32(rec + kRecHpDamage);
        /* a record of type 0x40 keeps the damage it held, maybe one already multiplied here (des_dev.cpp, H3) */
        if (d <= 0 || vm_read32(rec + kRecType) == 0x40u) return;
        const double x = std::nearbyint((double)d * k.atk);
        const int32_t now = (int32_t)(x > 1e7 ? 1e7 : x);
        vm_write32(rec + kRecHpDamage, (uint32_t)now);
        static int said;
        if (said < 8) { said++; fprintf(stderr, "[cheats] DES_ATK: a hit of %d made %d\n", d, now); }
        return;
    }
    if (!k.god) return;
    switch (addr) {
    case 0x00280E64u: if (u(27) == me && s(0) > 0) ctx->gpr[0] = 0; break;                              /* a hit's damage */
    case 0x00280F88u: if (u(27) == me && s(9) > 0) ctx->gpr[9] = 0; break;                              /* its stamina, guarding */
    case 0x002818D0u: if (u(31) == me && s(0) > 0) ctx->gpr[0] = 0; break;                              /* a part of the health (falls) */
    case 0x00280724u: if (u(31) == me && s(3) < 0) { ctx->gpr[3] = 0; set_cr7(ctx, 0, 0); } break;      /* poison and the like */
    case 0x00280C78u: if (u(31) == me && s(9) < 0) ctx->gpr[9] = 0; break;                              /* the same on the magic */
    case 0x0026FB20u: if (u(3) == me && s(4) < 0) { ctx->gpr[4] = 0; set_cr7(ctx, 0, 0); } break;       /* AddHP */
    case 0x0026FC48u: {                                                                                 /* SetMP */
        const int32_t mp = u(3) == me ? (int32_t)vm_read32(me + kChrMp) : 0;
        if (u(3) == me && s(4) < mp) { ctx->gpr[4] = (uint32_t)mp; set_cr7(ctx, mp, 0); }
        break;
    }
    case 0x0026FC98u: {                                                                                 /* SetStamina */
        const int32_t st = u(3) == me ? (int32_t)vm_read32(me + kChrStamina) : 0;
        if (u(3) == me && s(4) < st) { ctx->gpr[4] = (uint32_t)st; set_cr7(ctx, st, -50); }
        break;
    }
    case 0x00286614u: if (u(31) == me) ctx->gpr[9] = vm_read32(me + kChrStamina); break;                /* running */
    case 0x0027882Cu: if (u(28) == me && s(0) > 0) ctx->gpr[0] = 0; break;                              /* a weapon's stamina */
    default: break;   /* 0x002EDEB0, the speed of the steps: not offered */
    }
}

/* From desnx_area_tick, once a frame on the game's main thread. */
void nx_cheats_tick(ppu_context* ctx)
{
    static int frames = knobs().souls ? 0 : -1;
    if (frames < 0) return;
    const uint32_t pgd = nx_level_pgd(), me = pgd ? player() : 0;
    frames = me ? frames + 1 : 0;
    if (frames < 90) return;   /* (as DES_AREA: the level has settled) */
    frames = -1;
    const long held = (int32_t)vm_read32(pgd + kPgdSouls), more = knobs().souls - held;
    if (held < 0 || more <= 0) {
        fprintf(stderr, "[cheats] DES_SOULS: %ld held already\n", held);
        return;
    }
    const uint32_t a[4] = {me, (uint32_t)more, 0, 0};
    nx_call_game(ctx, func_002D8978, a, 4);   /* the character's own gain, with the counter on the screen */
    fprintf(stderr, "[cheats] DES_SOULS: %ld held, now %d\n", held, (int32_t)vm_read32(pgd + kPgdSouls));
}

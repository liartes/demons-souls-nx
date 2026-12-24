/* The game's fixed limits, named when a mod reaches one (docs/184 stage 1a).
 *
 * The game has a few fixed counts that big mods can fill (docs/183 section 2.3). When one is full the game goes on
 * without the thing that didn't fit, often with no sign: a character with no sound, a light that isn't drawn, an
 * enemy that doesn't appear. Each full condition below gets one log line naming the limit, and the problem report's
 * system lines list the limits reached this run, so a player's report says which one a mod hit:
 * - 64 character types loaded at once (func_002BE008 scans 64 slots; the 65th gets slot -1 and the game's error
 *   report, EneDatMan.cpp line 117), 128 with mods (des_chr_types.cpp adds 64 slots when the heaps grow);
 * - 16 character sound banks at once (func_003DF118: a 17th character has no sound effects), 46 with mods
 *   (des_sound_banks.cpp adds 30 slots when the sound engine has 60 bank sets);
 * - character sound banks only for IDs 1 to 8999 (the same function's first test), to 9999 with mods when the bank
 *   is there (des_sound_banks.cpp);
 * - 512 point lights (func_005E3CA0, func_005E3E88 and func_005E40B0: the 513th is not made), 1024 with mods
 *   (des_point_lights.cpp adds a second pool of 512 when the heaps grow);
 * - a file bigger than the file loader's heap can be (des_vram.cpp: the loading screen may never end);
 * - a heap all but full when the game reports an error (des_memstat_full: with mods, the heaps are bigger, but a mod
 *   can still fill one).
 *
 * With mods on, the first time each limit is reached the player is told too (des_ui_limit_reached: a toast and a
 * line on the Mods screens, naming the mod with the largest share of the area, mods_limits.cpp). The lights in use
 * are counted for the Mods screens' memory meter (des_limits_lights), the most since the area began.
 *
 * The game's own error reports (des_game_error in des_options.cpp, the game's "stop now" call that the port lets go
 * on from) are counted here too, with the last one, for the same report line.
 *
 * Nothing here changes what the game does: it only says so (des_sound_banks.cpp, called from the sound bank hooks
 * first, does, and so do des_point_lights.cpp, called from the light hooks first, and des_chr_types.cpp, with hooks of
 * its own). The lines are on with or without mods. Each
 * limit's line comes the first 4 times and then every 100th, with the count. */
#include "ps3emu/ppu_lift.h"   /* ppu_context */
#include "des_meter.h"         /* des_limits_lights */

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

extern "C" void des_ui_limit_reached(int kind, const char* limit, const char* what, const char* detail); /* des_ui.h */
extern "C" bool des_memstat_full(char* out, unsigned n);   /* des_memstat.cpp: the heap all but full now */

namespace {

/* (des_ui.h numbers them as here: des_ui_limit_reached's kind) */
enum Limit { kChrTypes, kSoundBanks, kSoundBankId, kLights, kLoaderHeap, kHeapFull, kLimits };

struct LimitInfo {
    const char* name;   /* in the log line and the report */
    const char* what;   /* what the game does then */
};
const LimitInfo kInfo[kLimits] = {
    {"64 character types loaded at once (128 with mods)", "the character is not made"},
    {"16 character sound banks at once (46 with mods)", "the character has no sound effects"},
    {"character sound banks only for IDs 1 to 8999 (9999 with mods)", "the character has no sound effects"},
    {"512 point lights (1024 with mods)", "the light is not drawn"},
    {"the file loader's heap", "the loading screen may never end"},
    {"a full heap of the game's memory", "the game may stop, or the loading screen may never end"},
};

std::atomic<unsigned> s_hits[kLimits];
std::mutex s_mtx;
std::string s_last[kLimits];   /* the last one's detail, for the report */
std::atomic<unsigned> s_errors{0};
std::string s_last_error;
std::atomic<unsigned> s_lights{0}, s_lights_most{0};   /* in use now, the most in this area (des_limits_area) */

bool modded()
{
    const char* m = std::getenv("PS3_VFS_MODS");
    const char* on = std::getenv("DES_MODS_ON");   /* (a mod with only patch files: mods.cpp) */
    return (m && *m) || (on && *on);
}

void hit(Limit k, const char* detail)
{
    const unsigned n = ++s_hits[k];
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        s_last[k] = detail;
    }
    if (n == 1 && modded()) des_ui_limit_reached(int(k), kInfo[k].name, kInfo[k].what, detail);
    if (n > 4 && n % 100) return;
    std::fprintf(stderr, "[limits] full: %s (%s): %s (%u time%s)\n", kInfo[k].name, detail, kInfo[k].what, n,
                 n == 1 ? "" : "s");
}

}  // namespace

/* For des_vram.cpp: a file that the file loader's heap can't hold. */
extern "C" void des_limit_loader_heap(const char* file, double mb, unsigned heap_mb)
{
    char d[640];
    std::snprintf(d, sizeof d, "%s, %.1f MB, the heap at most %u MB", file, mb, heap_mb);
    hit(kLoaderHeap, d);
}

/* For des_game_error (des_options.cpp): each of the game's error reports. */
extern "C" void des_limit_game_error(const char* file, int line, const char* msg)
{
    ++s_errors;
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        s_last_error = std::string(file) + ":" + std::to_string(line) + " " + msg;
    }
    char heap[32];
    if (modded() && des_memstat_full(heap, sizeof heap)) hit(kHeapFull, heap);
}

/* For des_memstat.cpp: a new area began (another world's map files): the lights' most starts again. */
extern "C" void des_limits_area(void)
{
    s_lights_most = s_lights.load();
}


/* Instruction hooks (port/insn_hooks.txt), with the US disc's addresses as keys. */
extern "C" bool des_sound_banks_entry(ppu_context* ctx);   /* des_sound_banks.cpp: the slots past the game's 16 */
extern "C" bool des_sound_banks_full(ppu_context* ctx);
extern "C" bool des_sound_banks_id(ppu_context* ctx);
extern "C" int des_sound_banks_most(void);
extern "C" int des_chr_types_most(void);   /* des_chr_types.cpp: the slots past the game's 64 */
extern "C" void des_chr_types_name(uint32_t key, char* out, unsigned n);
extern "C" int des_point_lights_add(ppu_context* ctx);   /* des_point_lights.cpp: the lights past the game's 512 */
extern "C" int des_point_lights_extra(void);
extern "C" int des_point_lights_most(void);
extern "C" int des_point_lights_limit(void);   /* 512, or 1024 with the second pool */

/* des_meter.h: the lights in use now, the most in this area, and how many there can be (the one count, so the Mods
 * screens' meter reads the same limit the hooks keep). */
extern "C" void des_limits_lights(unsigned* now, unsigned* area_most, unsigned* limit)
{
    if (now) *now = s_lights.load();
    if (area_most) *area_most = s_lights_most.load();
    if (limit) *limit = unsigned(des_point_lights_limit());
}

extern "C" void des_limit_hook(ppu_context* ctx, uint32_t addr)
{
    char d[64];
    switch (addr) {
    case 0x002BE174u:   /* func_002BE008, li r31,-1: no free slot among the 64 (r28 the character type's name) */
        des_chr_types_name(uint32_t(ctx->gpr[28]), d, sizeof d);
        hit(kChrTypes, d);
        break;
    case 0x003DF134u: {   /* func_003DF118, cmplwi r0,8998 with r0 = ID - 1 (r3 the ID; 0 is "no bank") */
        const uint32_t id = uint32_t(ctx->gpr[3]);
        if (id <= 8999u || des_sound_banks_id(ctx)) {
            des_sound_banks_entry(ctx);
            return;
        }
        std::snprintf(d, sizeof d, "ds_se_c%u", unsigned(id));
        hit(kSoundBankId, d);
        break;
    }
    case 0x003DF2DCu:   /* func_003DF118, cmpwi r27,0 after the 16 slots: r27 < 0 when none is free (r31 the ID) */
        if (int32_t(ctx->gpr[27]) >= 0 || des_sound_banks_full(ctx)) return;
        std::snprintf(d, sizeof d, "ds_se_c%04u", unsigned(uint32_t(ctx->gpr[31])));
        hit(kSoundBanks, d);
        break;
    case 0x005E3CCCu:   /* func_005E3CA0, cmpwi r0,511: r0 the lights in use */
    case 0x005E3EB4u:   /* func_005E3E88, the same */
    case 0x005E40DCu: { /* func_005E40B0, the same */
        const int took = des_point_lights_add(ctx);   /* 1: made past the 512; -1: full, not made; 0: room */
        const unsigned used = unsigned(uint32_t(ctx->gpr[0])) + unsigned(des_point_lights_extra());
        s_lights = used;
        for (unsigned most = s_lights_most.load(); used > most && !s_lights_most.compare_exchange_weak(most, used);) {}
        // DES_LIMITS_TEST_LIGHTS=<n> (a test of the player's notice): reached past n lights, though the game goes on
        // as before
        static const int at = [] {
            const char* v = std::getenv("DES_LIMITS_TEST_LIGHTS");
            return v && *v ? std::atoi(v) : 0x7FFFFFFF;
        }();
        if (took != -1 && int(used) <= at) return;
        std::snprintf(d, sizeof d, "%u in use", used);
        hit(kLights, d);
        break;
    }
    default:
        return;
    }
}

/* The report's line (report.cpp, "Limits reached"): "none", or each limit reached with its count and last detail,
 * then the game's error reports. */
extern "C" unsigned des_limits_summary(char* out, unsigned n)
{
    std::string s;
    std::lock_guard<std::mutex> lock(s_mtx);
    for (int k = 0; k < kLimits; k++) {
        const unsigned c = s_hits[k].load();
        if (!c) continue;
        if (!s.empty()) s += "; ";
        s += std::string(kInfo[k].name) + " (" + std::to_string(c) + "x, last " + s_last[k] + ")";
    }
    if (const int m = des_chr_types_most()) {
        if (!s.empty()) s += "; ";
        s += "character types past the game's 64: up to " + std::to_string(m) + " at once";
    }
    if (const int m = des_point_lights_most()) {
        if (!s.empty()) s += "; ";
        s += "point lights past the game's 512: up to " + std::to_string(m) + " at once";
    }
    if (const int m = des_sound_banks_most()) {
        if (!s.empty()) s += "; ";
        s += "character sound banks past the game's 16: up to " + std::to_string(m) + " at once";
    }
    if (const unsigned e = s_errors.load()) {
        if (!s.empty()) s += "; ";
        s += "game error reports: " + std::to_string(e) + " (last " + s_last_error + ")";
    }
    if (s.empty()) s = "none";
    if (n) std::snprintf(out, n, "%s", s.c_str());
    return unsigned(s.size());
}

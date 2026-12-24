/* New areas from mods (docs/184 stage 6d, docs/185 8.8).
 *
 * An area's number is mWW_BB: WW its world (the map files' number, not the world's number in the game's menus: m02
 * is Boletarian Palace) and BB the block. A mod can add both:
 * - A new block of a world: worlds 1 to 7 load all their blocks together, from one load list (func_00179018 builds
 *   map:/mWW_00_00_00/mWW_00_00_00.arealoadlist from the world alone, block 1 for world 3), and that list names each
 *   block's MSB and navmesh. So a mod adds a block by adding its lines to that load list; the port needs nothing.
 *   A warp to a block the list doesn't name loads the list's blocks instead.
 * - A new world, numbered 9 to 99: the game loads its map, textures, drawparam, music and scripts by its number with
 *   no change. Three per-world files it loads only for the disc's worlds, by fixed tests:
 *   - its effects bank sfx/ds_sfxbnd_mWW.ffxbnd.dcx (func_00515728: world <= 8 and the bit mask 0x17E, worlds 1-6
 *     and 8);
 *   - its collision archive map/mWW_BB_CC_DD/mWW_BB_CC_DD.hkxfilebnd.dcx (func_00145DF0: the same tests);
 *   - its NPC talk scripts script/talk/mWW.talkesdbnd.dcx.sdat (func_0034E338: worlds 1 to 6).
 *   des_area_hook lets each test pass when the file is there for the game to open, by the name the game opens
 *   (docs/185 8.8; a talk script's plain .dcx is given only beside its .sdat, ps3recomp edat_mod_plain_copy): the
 *   path through the game's own file layers, with the mods in use (ps3_vfs_ps3game_fallback). A file only the disc has is not changed: the
 *   disc has none of these for the worlds the tests leave out (world 7 has no effects bank or talk scripts).
 *
 * A mod's soulbrandt/areas.toml (port/des_areas_file.hpp) can instead give a new world the banks of another world:
 * its effects bank, its sound effects bank (sound/ds_se_mWW) and its music bank (sound/ds_bgm_mWW). des_area_hook
 * changes the world number where the game puts it into those names (func_00515728 for the effects;
 * func_003DDF38 loads the two sound banks and func_003DDD28 releases them, each by name), so the game loads, plays
 * and releases that world's bank. The world's other files keep its own number.
 *
 * A save in a world no mod in use gives (docs/185 8.15): the title's Load Game takes the saved area's world (the
 * slot's summary, +0x30) and loads it only for worlds 1 to 8; any other world starts at the Tutorial's beginning
 * (func_0018CC88), so a character saved in a mod's new world lost its place even with the mod on. des_area_hook lets
 * a world 9 to 99 through when its load list is there (a mod gives it), and sends a save in a world that no mod in
 * use gives to the Nexus instead, with its default arrival (the statue): worlds 9 to 99 without a load list, and
 * world 7, whose disc files stop the load with a game error unless a mod gives its map (the overhaul's restored
 * Northern Limit). A toast says why (des_ui_area_moved). Nothing is written to the save: the game's next own save
 * records the Nexus.
 *
 * A world past 99 doesn't fit the file names' two digits. The area name in the game's menus and the HUD comes from
 * the message files, which a mod edits as for any area. */
#include "ps3emu/ppu_lift.h"   /* ppu_context */

#include "des_areas_file.hpp"

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>

extern "C" const char* ppu_vfs_root;                                /* ps3recomp ppu_fs.cpp: the game folder */
extern "C" void ps3_vfs_ps3game_fallback(char* path, size_t cap);   /* ps3recomp sys_fs.c: the disc layout, mods */
extern "C" void des_ui_area_moved(unsigned area);                  /* des_ui.h: the toast, why the Nexus */

namespace {

/* Whether the game would find this disc file (a path under USRDIR, as the game's own opens spell it): the disc's,
 * or a mod's in its place. Each answer is kept (the game asks again at each area load). */
bool game_has(const char* rel)
{
    static std::mutex mtx;
    static std::unordered_map<std::string, bool> known;
    std::lock_guard<std::mutex> lock(mtx);
    if (auto it = known.find(rel); it != known.end()) return it->second;
    char path[1200];
    std::snprintf(path, sizeof path, "%s/PS3_GAME/USRDIR/%s", ppu_vfs_root, rel);
    for (char* p = path; *p; p++)
        if (*p == '\\') *p = '/';
    ps3_vfs_ps3game_fallback(path, sizeof path);
    std::error_code ec;
    const bool has = std::filesystem::is_regular_file(std::filesystem::u8path(path), ec);
    known.emplace(rel, has);
    if (has) std::fprintf(stderr, "[des] new area: %s is there, so the game loads it\n", rel);
    return has;
}

bool has_effects(unsigned world)
{
    char rel[96];
    std::snprintf(rel, sizeof rel, "sfx/ds_sfxbnd_m%02u.ffxbnd.dcx", world);
    return game_has(rel);
}

bool has_collision(uint32_t area)
{
    char rel[128];
    const unsigned w = area >> 24, b = (area >> 16) & 0xFF, c = (area >> 8) & 0xFF, d = area & 0xFF;
    std::snprintf(rel, sizeof rel, "map/m%02u_%02u_%02u_%02u/m%02u_%02u_%02u_%02u.hkxfilebnd.dcx", w, b, c, d, w, b, c,
                  d);
    return game_has(rel);
}

bool has_talk(unsigned world)
{
    char rel[96];
    std::snprintf(rel, sizeof rel, "script/talk/m%02u.talkesdbnd.dcx.sdat", world);
    return game_has(rel);
}

/* The entry of `dir` named `name` in any case (the Mods window takes the file's name in any case; Linux's names
 * have one), or an empty path */
std::filesystem::path named(const std::filesystem::path& dir, const char* name)
{
    std::error_code ec;
    if (std::filesystem::exists(dir / name, ec)) return dir / name;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto u8 = it->path().filename().u8string();
        const std::string got(u8.begin(), u8.end());
        std::string a = got, b = name;
        for (char& c : a) c = char(std::tolower(static_cast<unsigned char>(c)));
        for (char& c : b) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (a == b) return it->path();
    }
    return {};
}

/* Whether the bank a field names is there for the game to open (the disc's, or a mod's) */
bool bank_there(int world, int des_areas_file::Area::*pick)
{
    char rel[96];
    if (pick == &des_areas_file::Area::effects)
        return has_effects(unsigned(world));
    std::snprintf(rel, sizeof rel, "sound/ds_%s_m%02d.mowb", pick == &des_areas_file::Area::sounds ? "se" : "bgm",
                  world);
    return game_has(rel);
}

/* The areas the mods in use give in soulbrandt/areas.toml, by world: read once, at the first area load (the mods
 * don't change while the game runs). The mods are in PS3_VFS_MODS, the first one first (ps3recomp sys_fs.c); where
 * two give the same world, the first one's is used, as with files. A bank that isn't there (no file by that number,
 * on the disc or in a mod) is not used: the world loads its own, as without the file. */
const std::map<int, des_areas_file::Area>& registered()
{
    static std::map<int, des_areas_file::Area> areas;
    static std::once_flag once;
    std::call_once(once, [] {
        const char* env = std::getenv("PS3_VFS_MODS");
        std::string list = env ? env : "";
        for (std::size_t at = 0; at <= list.size();) {
            std::size_t bar = list.find('|', at);
            if (bar == std::string::npos) bar = list.size();
            const std::string root = list.substr(at, bar - at);
            at = bar + 1;
            if (root.empty()) continue;
            const std::filesystem::path dir = named(std::filesystem::u8path(root), "soulbrandt");
            const std::filesystem::path file = dir.empty() ? dir : named(dir, "areas.toml");
            if (file.empty()) continue;
            const auto u8 = std::filesystem::u8path(root).filename().u8string();
            const std::string mod(u8.begin(), u8.end());   /* (its name, no path) */
            std::ifstream in(file, std::ios::binary);
            if (!in) continue;
            std::stringstream text;
            text << in.rdbuf();
            std::vector<des_areas_file::Area> got;
            std::string why;
            if (!des_areas_file::parse(text.str(), got, why)) {
                std::fprintf(stderr, "[des] areas.toml of %s not used: %s\n", mod.c_str(), why.c_str());
                continue;
            }
            for (des_areas_file::Area a : got) {
                if (areas.count(a.world)) {
                    std::fprintf(stderr, "[des] areas.toml of %s: world %d is given by a mod above it\n", mod.c_str(),
                                 a.world);
                    continue;
                }
                const std::pair<int des_areas_file::Area::*, const char*> fields[] = {
                    {&des_areas_file::Area::effects, "effects"}, {&des_areas_file::Area::sounds, "sounds"},
                    {&des_areas_file::Area::music, "music"}};
                for (const auto& [pick, key] : fields) {
                    if (!(a.*pick) || bank_there(a.*pick, pick)) continue;
                    std::fprintf(stderr, "[des] areas.toml of %s: world %d's %s = %d is not used: world %d has no "
                                 "such bank\n", mod.c_str(), a.world, key, a.*pick, a.*pick);
                    a.*pick = 0;
                }
                areas.emplace(a.world, a);
                std::fprintf(stderr, "[des] areas.toml: world %d's effects bank m%02d, sound effects m%02d, music "
                             "m%02d\n", a.world, a.effects ? a.effects : a.world, a.sounds ? a.sounds : a.world,
                             a.music ? a.music : a.world);
            }
        }
    });
    return areas;
}

/* The world whose bank a world loads: what areas.toml gives (`pick` an Area's field), else the world itself */
uint32_t bank_world(uint32_t world, int des_areas_file::Area::*pick)
{
    const auto& areas = registered();
    if (areas.empty() || world < uint32_t(des_areas_file::kFirst) || world > uint32_t(des_areas_file::kLast))
        return world;
    const auto it = areas.find(int(world));
    return it != areas.end() && it->second.*pick ? uint32_t(it->second.*pick) : world;
}

/* Whether a mod in use has this file (below USRDIR, '/' between the names, any case): the mods' folders in
 * PS3_VFS_MODS. For a file the disc has too, where game_has can't tell. */
bool mod_has(const char* rel)
{
    const char* env = std::getenv("PS3_VFS_MODS");
    const std::string list = env ? env : "", file = rel;
    for (std::size_t at = 0; at <= list.size();) {
        std::size_t bar = list.find('|', at);
        if (bar == std::string::npos) bar = list.size();
        const std::string root = list.substr(at, bar - at);
        at = bar + 1;
        if (root.empty()) continue;
        std::filesystem::path p = std::filesystem::u8path(root);
        for (std::size_t from = 0; !p.empty() && from < file.size();) {
            std::size_t slash = file.find('/', from);
            if (slash == std::string::npos) slash = file.size();
            p = named(p, file.substr(from, slash - from).c_str());
            from = slash + 1;
        }
        std::error_code ec;
        if (!p.empty() && std::filesystem::is_regular_file(p, ec)) return true;
    }
    return false;
}

/* Whether a save in this world can be loaded where it is: the disc's worlds 1 to 6 and 8; world 7 when a mod in use
 * gives its map (the disc's own files stop the load with a game error, tested 12-01: BinderFileCap.cpp:80); a new
 * world 9 to 99 when its load list is there (func_00179018 builds its name from the world alone). Other numbers are
 * left to the game. Kept per world (the mods don't change while the game runs). */
bool world_loads(unsigned world)
{
    if (world != 7 && (world < 9 || world > 99)) return true;
    static std::mutex mtx;
    static std::map<unsigned, bool> known;
    std::lock_guard<std::mutex> lock(mtx);
    if (auto it = known.find(world); it != known.end()) return it->second;
    char rel[96];
    bool loads;
    if (world == 7) {
        loads = mod_has("map/MapStudio/m07_00_00_00.msb");
    } else {
        std::snprintf(rel, sizeof rel, "map/m%02u_00_00_00/m%02u_00_00_00.arealoadlist", world, world);
        loads = game_has(rel);
    }
    known.emplace(world, loads);
    return loads;
}

/* The save's area can't load: the Nexus instead (its point -1, the default arrival, is what the game passes next) */
constexpr uint32_t kNexusArea = 1u << 24;   /* m01_00 */
uint32_t to_nexus(uint32_t area)
{
    std::fprintf(stderr, "[des] the save is in m%02u_%02u, which no mod in use gives: the character starts in the Nexus "
                 "(the save keeps the area until the game saves)\n", area >> 24, (area >> 16) & 0xFF);
    des_ui_area_moved(area);
    return kNexusArea;
}

/* The area the title's load step (func_0018CC88) found past its world test, for its fallback store (0x0018CE50) */
std::atomic<uint32_t> s_title_area{0};

constexpr uint8_t kLess = 8;      /* a compare's "less than" in a condition field (crf) */
constexpr uint8_t kGreater = 4;   /* its "greater than" */

}  // namespace

/* Instruction hooks (port/insn_hooks.txt), with the US disc's addresses as keys. Each runs after the instruction
 * and only when the game's test fails, so the disc's worlds are untouched. */
extern "C" void des_area_hook(ppu_context* ctx, uint32_t addr)
{
    using des_areas_file::Area;
    switch (addr) {
    case 0x0051574Cu:   /* func_00515728, mr r31,r3: r31 the world whose effects bank loads (its tests and name) */
        ctx->gpr[31] = bank_world(uint32_t(ctx->gpr[31]), &Area::effects);
        ctx->gpr[3] = ctx->gpr[31];   /* (the next test, "this bank is loaded already", reads r3) */
        break;
    case 0x003DDFF4u:   /* func_003DDF38, extsw r29,r28: r29 the world in ds_se_m%02d (r28 the world) */
        ctx->gpr[29] = bank_world(uint32_t(ctx->gpr[28]), &Area::sounds);
        break;
    case 0x003DE04Cu:   /* func_003DDF38, mr r5,r29: r5 the world in ds_bgm_m%02d */
        ctx->gpr[5] = bank_world(uint32_t(ctx->gpr[28]), &Area::music);
        break;
    case 0x003DDE08u:   /* func_003DDD28, extsw r5,r5: the world in ds_se_m%02d, the bank released */
        ctx->gpr[5] = bank_world(uint32_t(ctx->gpr[5]), &Area::sounds);
        break;
    case 0x003DDE5Cu:   /* func_003DDD28, extsw r5,r5: the world in ds_bgm_m%02d, the bank released */
        ctx->gpr[5] = bank_world(uint32_t(ctx->gpr[5]), &Area::music);
        break;
    case 0x005157F8u:   /* func_00515728, cmplwi r31,8 (bgt: no effects bank): r31 the world */
        if ((ctx->crf[7] & kGreater) && uint32_t(ctx->gpr[31]) <= 99u && has_effects(unsigned(ctx->gpr[31])))
            ctx->crf[7] = kLess;
        break;
    case 0x00515810u:   /* func_00515728, and r9,r0,r9 (r9 0: none): the world's bit of 0x17E */
        if (!ctx->gpr[9] && uint32_t(ctx->gpr[31]) <= 99u && has_effects(unsigned(ctx->gpr[31]))) ctx->gpr[9] = 1;
        break;
    case 0x00145E78u:   /* func_00145DF0, cmplwi r0,8 (bgt: no collision archive): r27 the area */
        if ((ctx->crf[7] & kGreater) && (uint32_t(ctx->gpr[27]) >> 24) <= 99u &&
            has_collision(uint32_t(ctx->gpr[27])))
            ctx->crf[7] = kLess;
        break;
    case 0x00145E8Cu:   /* func_00145DF0, and r9,r0,r9: the world's bit of 0x17E */
        if (!ctx->gpr[9] && (uint32_t(ctx->gpr[27]) >> 24) <= 99u && has_collision(uint32_t(ctx->gpr[27])))
            ctx->gpr[9] = 1;
        break;
    case 0x0034E588u: {   /* func_0034E338, cmplwi r11,5 with r11 = world - 1 (bgt: no talk scripts) */
        const uint32_t world = uint32_t(ctx->gpr[11]) + 1u;
        if ((ctx->crf[7] & kGreater) && world >= 1u && world <= 99u && has_talk(world)) ctx->crf[7] = kLess;
        break;
    }
    case 0x001427D4u: {   /* func_001425D8, lwz r29,0x30(r9): r29 the save's area, which the next lines load */
        const uint32_t area = uint32_t(ctx->gpr[29]);
        if (!world_loads(area >> 24)) ctx->gpr[29] = to_nexus(area);
        break;
    }
    case 0x0018CE48u: {   /* func_0018CC88, cmplwi r0,8 (ble: load r9, the save's area; else the Tutorial): r0 its world */
        const unsigned world = unsigned(ctx->gpr[0]);
        if (!world_loads(world)) {
            s_title_area = uint32_t(ctx->gpr[9]);
            ctx->crf[7] = kGreater;   /* (to the fallback store below, for world 7 too) */
        } else if (world >= 9 && world <= 99) {
            ctx->crf[7] = kLess;      /* a mod's world that is there: loaded where it was saved */
        }
        break;
    }
    case 0x0018CE50u:   /* func_0018CC88, lis r0,0x800: r0 the fallback area (the Tutorial's), stored next */
        if (const uint32_t area = s_title_area.exchange(0)) ctx->gpr[0] = to_nexus(area);
        break;
    default:
        break;
    }
}

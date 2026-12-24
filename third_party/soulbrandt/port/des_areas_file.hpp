// A mod's soulbrandt/areas.toml: the banks of the new worlds it adds (docs/143 section 4f, docs/184 stage 6d).
//
//   [[area]]
//   world = 9        # the new world's number: 9 to 97
//   effects = 1      # the effects bank it loads: world 1's (sfx/ds_sfxbnd_m01)
//   sounds = 1       # its sound effects bank: world 1's (sound/ds_se_m01)
//   music = 1        # its music bank: world 1's (sound/ds_bgm_m01)
//
// A key left out means the world's own file, by its own number (port/des_areas.cpp loads it when a mod has it).
// Read by port/des_areas.cpp in the game, and by port/ui/tests/mods_check.cpp. The TOML reader is the mod profile's
// (port/ui/src/mods_profile.hpp). Header-only; nothing here throws.
#pragma once

#include "ui/src/mods_profile.hpp"

#include <string>
#include <vector>

namespace des_areas_file {

inline constexpr const char* kFile = "soulbrandt/areas.toml";
inline constexpr int kFirst = 9;    // worlds 1 to 8 are the disc's (7 unused, with no files)
inline constexpr int kLast = 97;    // 98 and 99 are special cases in the game's script loader (func_0034E338)

struct Area {
    int world = 0;
    int effects = 0;   // 0: the world's own, by its number
    int sounds = 0;
    int music = 0;
};

// The file's areas into `out`. False, with `why`, when the file can't be used: then none of its areas is.
inline bool parse(const std::string& textIn, std::vector<Area>& out, std::string& why) {
    namespace d = ui::mods_profile::detail;
    out.clear();
    // (a UTF-8 mark at the start, as Windows PowerShell writes, is not text)
    const std::string text = textIn.compare(0, 3, "\xEF\xBB\xBF") == 0 ? textIn.substr(3) : textIn;
    if (!d::is_utf8(text)) return why = "not UTF-8 text", false;
    d::Value root;
    if (!d::Reader(text).document(root, why)) return false;
    for (const d::Value& k : root.keys)
        if (k.name != "area") return why = "\"" + k.name + "\" is not a key of this file (only [[area]])", false;
    const d::Value* areas = root.get("area");
    if (!areas) return true;   // (no areas: nothing to do)
    if (areas->kind != d::Value::Array || !areas->tables) return why = "\"area\" must be written [[area]]", false;
    for (const d::Value& a : areas->items) {
        Area got;
        const std::string at = "area " + std::to_string(out.size() + 1);
        for (const d::Value& k : a.keys) {
            int* to = k.name == "world" ? &got.world : k.name == "effects" ? &got.effects
                    : k.name == "sounds" ? &got.sounds : k.name == "music" ? &got.music : nullptr;
            if (!to) return why = at + ": \"" + k.name + "\" is not a key of an area (world, effects, sounds, music)", false;
            if (k.kind != d::Value::Int) return why = at + ": " + k.name + " must be a number", false;
            const long long lo = k.name == "world" ? kFirst : 1;
            if (k.i < lo || k.i > kLast)
                return why = at + ": " + k.name + " " + std::to_string(k.i) + " is not " + std::to_string(lo) +
                             " to " + std::to_string(kLast), false;
            *to = int(k.i);
        }
        if (!got.world) return why = at + ": it has no world", false;
        for (const Area& o : out)
            if (o.world == got.world) return why = at + ": world " + std::to_string(got.world) + " is given twice", false;
        out.push_back(got);
    }
    return true;
}

}  // namespace des_areas_file

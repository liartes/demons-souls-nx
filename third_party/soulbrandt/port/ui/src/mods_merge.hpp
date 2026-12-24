#pragma once
// Gameplay mods that change the same param file (mods_merge.cpp, docs/184 stage 7): each mod's changes against the
// disc's file, merged value by value, so two mods that change different weapons, or different values of one weapon,
// both work. Where two change the same value, the one higher in the order gives it, as it gives a whole file today.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ui::mods_merge {

using Bytes = std::vector<std::uint8_t>;

// The merged files' folder: DES_MODS_MERGE_DIR, else <data folder>\mod_merged; empty when nothing is kept.
std::filesystem::path folder();

// For the mods in use (mods::in_use): each param file that two or more of them have and the disc has too, merged
// into folder()\files, which goes first in PS3_VFS_MODS. Logs what was merged and each value two mods change.
// Nothing with DES_MODS_MERGE=0 (the first mod's file, whole, as before).
void run();

// A param's layout, from the disc's PARAMDEFs: each field's place in a row, by the param's type
// ("EQUIP_PARAM_WEAPON_ST").
struct Field {
    std::string name;
    std::uint32_t at = 0, size = 0;
};
using Layouts = std::map<std::string, std::vector<Field>>;
// From the disc's paramdef archive (paramdef/paramdef.paramdefbnd.dcx, or a BND3 of PARAMDEFs, or one PARAMDEF).
bool read_layouts(const Bytes& file, Layouts& out);

// The version of the NPC param (NpcParam.param) in a param archive (a BND3, or a DCX of one), as the game reads it:
// the 16 bits at 0x08. The disc's is 3, and the game stops on 2 or less (func_005A0770, DL_PANIC "the NPC parameter
// version is old", docs/185 8.10). -1 when the file isn't a param archive or has no NpcParam.
int npc_param_version(const Bytes& file);

// A value that two mods change, and which one's is kept.
struct Clash {
    std::size_t kept = 0, lost = 0;   // the mods' places in the list given to merge()
    std::string file;                 // the entry in the archive ("EquipParamWeapon.param"), or "" for a loose file
    std::uint32_t row = 0;            // the row's ID
    std::string what;                 // the field ("attackBasePhysics"), "the row" or "the whole file" (a row's name,
                                      // which the game doesn't read, is the first mod's that changes it, no clash)
};
struct Result {
    Bytes out;                      // the merged file, packed as a DFLT DCX when the disc's is a DCX
    std::vector<std::size_t> used;  // per mod: how many of its changes the merged file has
    std::vector<Clash> clashes;
    std::vector<bool> copies;       // per mod: its file is the disc's, as it is or once unpacked (it changes nothing;
                                    // with an error, those found before it)
    std::vector<std::pair<std::size_t, std::string>> leftOut;   // entries a mod adds to a param archive that the
                                    // merged one leaves out, as their IDs are another entry's: the mod, the entry
    std::vector<std::pair<std::size_t, std::string>> twice;   // entries a mod's archive has twice (by name): the
                                    // mod, the entry. The first one is merged.
    std::string error;              // why nothing was merged ("" when out is the merged file)
    std::size_t whole = std::size_t(-1);   // not merged but this mod's file taken whole (out is it): the others'
    std::string why;                       // are the disc's, or merging it isn't safe (why says which)
};
// One file: the disc's and each mod's (in the mods' order, the first highest), as they are on disk (DCX or not). A
// param archive or param is merged by value; any other archive (text, equipment) by entry and text by ID, as far as
// that is safe: when a mod adds or removes entries, or two change the same entry that isn't text, the first mod that
// changes the file gives it whole. A mod whose file is the disc's doesn't count. In a param archive, entries are
// found by name, and a mod's entry under another name with the ID of one of the disc's it lacks is that one, renamed.
bool merge(const Bytes& disc, const std::vector<Bytes>& mods, const Layouts& layouts, Result& r);

// The disc's own spelling of a path below USRDIR ('/', a mod's spelling, any case), or "" when the disc has no such
// file. listed: the disc's folders read so far (one for a whole start, so each is listed once).
using Listed = std::map<std::string, std::map<std::string, std::string>>;
std::string disc_spelling(const std::filesystem::path& usr, const std::string& rel, Listed& listed);

// The pairs of mods whose values clashed at the last start (from folder()\clashes.txt): the mod that lost some,
// the one that kept them, how many. For the Mods window's "replaced by" note.
struct Pair {
    std::string lost, kept;
    std::size_t values = 0;
};
std::vector<Pair> last_clashes();

}  // namespace ui::mods_merge

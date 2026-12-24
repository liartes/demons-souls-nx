// plugin_load_check's stand-in for the one mods_merge.cpp function mods.cpp calls (the NPC param version, a Mods
// window check). The real one needs the archive reader and stb's zlib; this test reads no param archives, so "not a
// param archive" (-1) is all it needs.
#include "mods_merge.hpp"

namespace ui::mods_merge {
int npc_param_version(const Bytes&) { return -1; }
}  // namespace ui::mods_merge

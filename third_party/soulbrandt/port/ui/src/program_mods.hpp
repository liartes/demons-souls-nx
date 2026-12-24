// Written for Demon's Souls. Mods that change the program's code (docs/184 stage 5b). A mod's patch file (RPCS3's
// format) can change the program's data at start (ps3recomp ppu_patch.h) or its code: code does not run from memory
// here, so setup builds the game again with those patches (tools/setup/des_setup/program_mods.py: one module for each
// set of patches, kept). This file is the host's side: it asks the engine (`run_setup.py program-mods --check`) which
// patches change code and whether their set is built, and tells the screens. The build itself runs on setup's screen
// (setup_window.hpp), with build_args(). The check's text is parsed in program_mods.cpp (nothing else needed), the
// process that asks in program_mods_run.cpp.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ui::program_mods {

// The engine's answer to the check, as the engine prints it (one `key=value` a line):
//   code=1  set=de4774b983926f50  id=22ba80752c2b1b76  built=0|1  module=<path>  list=<path>  minutes=5 8
//   patch=<file>TAB<patch name>              one for each patch that changes code, built in
//   refused=<file>TAB<patch name>TAB<why>    one for each patch left out
//   error=<what went wrong>                  alone, when the check itself failed
struct Result {
    bool ran = false;        // the engine answered (an answer, or its error)
    std::string error;       // the check failed: the engine's words, or why it could not run
    int code = 0;            // patches that change the program's code; 0: nothing to build
    std::string set;         // the patches' set (its name is a hash of them); empty with no code
    std::string id;          // the patches' id: a hash of the program and their writes alone, the same on every PC
    bool built = false;      // that set's module is built and current
    std::filesystem::path module;  // its des_game.dll (PS3_GAME_MODULE)
    std::filesystem::path list;    // its patches.txt (PS3_PATCHES_BUILT)
    int low = 0, high = 0;   // minutes the build takes on this PC
    std::vector<std::pair<std::string, std::string>> patches;  // the patch files and names built in
    struct Refused {
        std::string file, patch, why;
    };
    std::vector<Refused> refused;  // patches left out, and why
};

// The engine's text as a Result (what check() reads; a test's input).
Result parse(const std::string& text);

// Asks the engine, which waits for it (a second or two, with no build). `patchFiles` are the mods' patch files, the
// lowest mod's first; they go to <data>/setup/program_mods.txt, one a line, UTF-8. The answer is last() from then on.
// Logs what it found, "[mods] ..." lines. Not on a thread that draws: only at start.
Result check(const std::filesystem::path& data, const std::vector<std::string>& patchFiles);

// The engine's arguments that build the set (SetupWindow::Props::command): `program-mods --data <data> --patches
// <data>/setup/program_mods.txt`, the file check() wrote.
std::vector<std::string> build_args(const std::filesystem::path& data);

// This start's check, as check() found it: empty (code 0, not ran) before it ran or when it was not needed.
const Result& last();
// For check(): keeps the answer as last().
void remember(const Result& result);
// A patch file (as the mods list it) is built into the program: last() lists a code patch from it. Paths are compared
// without regard to the slash and, on Windows, to the case.
bool changes_program(const std::string& patchFile);

// The sets kept under <data>/program_mods/ (about 1 GB each; nothing removes them on its own). A set's folder is named
// by 16 lowercase hex digits, as setup names it; anything else there (a file, a folder of another name) is not a set
// and is never listed or removed.
struct OldSet {
    std::string name;            // the folder's name
    std::uintmax_t bytes = 0;    // what is in it (a link is counted as nothing: it is never followed)
};
// The name is that of a set's folder.
bool is_set_name(const std::string& name);
// The sets under `data` other than `inUse` (last().set; empty: none is in use, so all are old), by name.
std::vector<OldSet> old_sets(const std::filesystem::path& data, const std::string& inUse);
struct Deleted {
    std::vector<std::string> removed;  // the sets that went
    std::uintmax_t bytes = 0;          // what they held
    std::vector<std::string> errors;   // "<set>: why", for each one that stayed (or stayed in part)
};
// Removes old_sets(data, inUse), each with what is in it. A link (symlink or junction) is removed itself and never
// followed. Nothing else is touched, and nothing throws.
Deleted delete_old_sets(const std::filesystem::path& data, const std::string& inUse);
// "2.9 GB", "340 MB", "12 KB": a size for the player.
std::string size_text(std::uintmax_t bytes);

// "about 5 to 8 minutes" (an estimate's `low` and `high`: last()'s), for the middle of a sentence.
std::string minutes_text(int low, int high);

}  // namespace ui::program_mods

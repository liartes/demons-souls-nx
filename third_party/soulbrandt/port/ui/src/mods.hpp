#pragma once
// Mods (docs/143). A mod is a folder in the mods folder (<data folder>\mods) that holds files laid out as the game's
// USRDIR holds them (menu\, param\, ...), or a folder that holds such a folder (a USRDIR or PS3_GAME\USRDIR in it, or
// wrapper folders, as mod archives often unpack; a copy of the game's own files kept to undo the mod is passed over).
// The runtime reads an enabled mod's file in place of the game's: settings.cpp's load_and_apply_env calls apply(),
// which sets PS3_VFS_MODS (ps3recomp's runtime/syscalls/sys_fs.c). The Mods window (mods_window.cpp) shows them.
//
// The order and which mods are on: the mods folder's order file (load_order.txt, read_order). When two enabled mods
// have the same file, the one higher in it gives it. Folders it does not name come after, A to Z, off.
//
// Online play: a mod that changes how the game plays (gameplay_file) keeps the whole session offline; mods that only
// change how it looks or sounds do not. This file decides which; settings.cpp and des_ui.cpp act on it.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ui::mods {

enum class Kind { Look, Gameplay };

// Why a mod can't be turned on. The Mods window shows problem_label on its row and problem_advice in its help, after
// Mod::problem (what is wrong, in this mod's words).
enum class Problem {
    None,
    Name,         // its folder's name has a '|'
    TwoCopies,    // the game's folders in two places: usually two versions of the mod in one download
    NoGameFiles,  // none of the game's folders, and its files can't be put in place
    NotInPlace,   // loose files that plan() found a place for: "Put its files in place" fixes it
    Program,      // a changed program (an EBOOT.BIN, or an xdelta or bsdiff of it) that setup hasn't turned into a
                  // patch file (program_file); "Fix it" asks setup to (eboot-mods, docs/184 stage 5d)
    TooManyFiles,
    Empty,
    Locked,       // files locked as on the PS3 (NPD .sdat/.edat)
};
const char* problem_label(Problem p);   // a row's value: "Locked files", "Two versions"...
const char* problem_advice(Problem p);  // what the player can do

// A loose file of a mod and where in its folder it goes (below the mod's folder, '/' separators).
struct Move {
    std::string from, to;
};

struct Mod {
    std::string name;              // its folder's name (UTF-8)
    std::filesystem::path folder;  // <mods folder>\<name>
    std::filesystem::path root;    // the folder in it that holds what USRDIR holds; empty when none was found
    Problem why = Problem::None;   // why it can't be turned on
    std::string problem;           // what is wrong, in a sentence or two ("" when it can be used)
    Kind kind = Kind::Look;
    std::size_t files = 0;              // files below root (not counting unused ones)
    std::size_t unusedFiles = 0;        // files below root that the game never opens (game_opens): they change nothing
    std::vector<std::string> unused;    // the first few of them (below root, '/'): "backup/facegen/facegen.fgbnd"
    std::vector<std::string> areas;     // the game's folders it has files in ("menu", "param"), A to Z
    std::vector<int> worlds;            // the worlds it gives that only mods give: 7 (the disc's can't load), by its
                                        // map/MapStudio/m07_00_00_00.msb, and 9 to 99 (new), by their load list
                                        // map/mWW_00_00_00/mWW_00_00_00.arealoadlist; lowest first
    std::vector<std::string> gameplay;  // the first few of its files that make it a gameplay mod (below root, '/')
    std::vector<std::string> locked;    // the first few of its files that are locked as on the PS3 (NPD), unusable
    std::uint64_t largestLoad = 0;      // the most room one of its files takes in the game's file loader, which
                                        // holds a whole file at once: a .dcx file's unpacked size, another's own
    std::string largestLoadFile;        // that file (below root, '/')
    bool loose = false;                 // it has no game folders (problem says so); plan() may find where its files go
    std::vector<std::string> patches;   // its patch files (patch_file), UTF-8 paths: changes to the program's data,
                                        // made at start (ps3recomp ppu_patch.h, PS3_PATCHES)
    std::vector<Move> moves;            // plan(): where each loose file goes, from the game's own files; place()
                                        // moves them
    bool enabled = false;               // "on" in the order file (or named in a test's DES_MODS)
    std::string programFile;            // Problem::Program: its changed program or the difference (below its folder,
                                        // '/'); setup can try again, also after it refused (problem says why)
    bool program = false;               // a patch of it changes the program's code, so the game is built again with it
                                        // (program_mods.hpp, docs/184 stage 5b); known once this start's check ran. It
                                        // stays a gameplay mod.
    std::vector<std::string> warnings;  // what may go wrong once it's on, a sentence each (an NPC param older than the
                                        // game takes, a file name too long for the game): said on its card, and it
                                        // can still be turned on

    bool usable() const { return why == Problem::None; }
    // "Fix it" does something: loose files to put in place, or a changed program for setup to read (again)
    bool fixable() const {
        return why == Problem::NotInPlace || (why == Problem::Program && !programFile.empty());
    }
};

// DES_MODS's names, in its order ('|' between them).
std::vector<std::string> split_list(const std::string& list);

// The mods folder: DES_MODS_DIR, else <data folder>\mods; empty when nothing is kept (a test run's empty data folder).
std::filesystem::path folder(const std::filesystem::path& dataDir);

// The order file: <mods folder>\load_order.txt, UTF-8, one line per mod, the first one first:
//   on <folder name>
//   off <folder name>
// '#' starts a comment line; other lines, and names with no folder, are passed over. It belongs to the mods folder,
// so a mod manager installs, updates, orders and turns mods on or off by changing that folder alone (issue #404).
// The game reads it at start; the Mods window writes it.
inline constexpr const char* kOrderFile = "load_order.txt";
struct Entry {
    std::string name;
    bool on = false;
};
// The file's entries, in its order (each name once, its first line). Empty when there is no file; *found says so.
std::vector<Entry> read_order(const std::filesystem::path& modsFolder, bool* found = nullptr);
// Writes the file (through a temporary file, so a reader never sees half of it). False when it could not be written.
bool write_order(const std::filesystem::path& modsFolder, const std::vector<Entry>& order);
// The entries for these mods, in their order.
std::vector<Entry> entries(const std::vector<Mod>& mods);
// The mods that were on in settings.ini's DES_MODS (before the order file) go into a new order file, the folders A to
// Z as before. Nothing when the folder has an order file already, or none of its folders. True when it wrote the file.
bool adopt_setting(const std::filesystem::path& modsFolder, const std::string& enabledList);

// One mod folder as it is now. `name` is its folder's name.
Mod read(const std::filesystem::path& modFolder);

// The mods in the mods folder, in their order: the order file's, then the folders it does not name, A to Z. Each is
// enabled as the file says (a folder it does not name: off), or, with `enabledList` (a test's DES_MODS: names
// separated by '|'), when that names it.
std::vector<Mod> scan(const std::filesystem::path& modsFolder);
std::vector<Mod> scan(const std::filesystem::path& modsFolder, const std::string& enabledList);

// Whether a mod's file, given below its root with '/' separators ("param/gameparam/gameparamna.parambnd.dcx"), changes
// how the game plays. Textures, models, text, sound, movies, effects, menus and lighting do not; the game's parameters,
// maps' layouts and collision, characters, objects, scripts and anything the list does not know do.
bool gameplay_file(const std::string& rel);

// A patch file for the program, in RPCS3's format (docs/143 section 4c): "patch.yml", or a name ending in
// "_patch.yml", at the top of the mod's folder or beside its game folders. True for such a file's name, any case.
bool patch_file(const std::string& name);

// A changed program a mod brings (docs/184 stage 5d): EBOOT.BIN, EBOOT.ELF or EBOOT.SELF, or a difference of it
// (.xdelta, .xdelta3, .vcdiff, .bsdiff, .bsdiff4, .bsdiff40, .bsdiff43), at the top of its folder or one folder down.
// The game can't use it; setup (`eboot-mods`) turns it into kEbootPatch at the top of the mod's folder, whose first
// lines name the file and its SHA-256's first 16 digits ("# made-from: <name> <sha> <program's sha>"), or into
// kEbootProblem, the same line then why it couldn't. True for such a file's name, any case.
bool program_file(const std::string& name);
constexpr const char* kEbootPatch = "soulbrandt_eboot_patch.yml";
constexpr const char* kEbootProblem = "soulbrandt_eboot_problem.txt";

// Whether the game could ever open a mod's file (below its root, '/'). The runtime gives the game a mod's file only
// when the game opens that path, so a file at a path the game never opens changes nothing, whatever it holds. No: a
// file in a folder at the top that the game doesn't have ("backup/facegen/facegen.fgbnd": a copy of the game's own
// file, kept to undo the mod), and, when the game's own files are known (PS3_VFS_ROOT), a file at a path the game
// doesn't have whose name ends in a way none of the game's files does ("param/x.parambnd.dcx.bak"). Yes: everything
// else, files beside the game's folders included (not known), music in an open format for a bank the game has
// (music_file), and a movie in an open format for a movie the game has (movie_file). No folder names are listed: the
// game's own files decide.
bool game_opens(const std::string& rel);

// Whether two mods' copies of a file (below USRDIR, '/', any case) are merged at start (mods_merge.cpp) rather than
// the first one's used whole: a file the game has (when its files are known: PS3_VFS_ROOT) that is a param file
// (param/.../*.parambnd, *.parambnd.dcx, *.param), a text archive (msg/.../*.msgbnd, *.msgbnd.dcx) or an equipment
// piece (parts/*.partsbnd, *.partsbnd.dcx). None with DES_MODS_MERGE=0 (then the first one's is used whole).
bool merged_file(const std::string& rel);

// A mod's music in an open format (mods_sound.cpp, docs/184 stage 4a): sound/<bank>/<entry>.wav (or .flac, .ogg,
// .opus), with an optional sound/<bank>/<entry>.loop, plays in place of that entry of sound/<bank>.mowb. The file may
// be named by a cue instead ("v111400100.wav": one letter and nine digits, as in the bank's .mosb): it plays in place
// of the entry that cue plays. True for such a path (below the mod's root, '/', any case), with the bank's name
// ("ds_bgm_m01") and the entry (1 and up); for a cue's name the entry is 0 and cue is its name, lowercase (empty for
// a number).
bool music_file(const std::string& rel, std::string* bank = nullptr, unsigned* entry = nullptr,
                std::string* cue = nullptr);

// A mod's movie in an open format (ps3recomp cellSail.c, docs/184 stage 4d): movie/<name>.webm plays in place of
// movie/<name>.pam. True for such a path (below the mod's root, '/', any case), with the movie it replaces.
bool movie_file(const std::string& rel, std::string* original = nullptr);

// Whether the runtime finds a mod's movie in an open format (rel: below the mod's root, its own case, '/'). It looks
// for the game's movie's name with ".webm" through the mods' folders, and finds a mod's file whatever its case on
// every system (on Linux too, since the 12-01 review's D5), so: always. Kept for the callers that ask.
bool movie_found(const std::string& rel);
// The Mods window's note on a mod's files that the game never opens (Mod::unused); "" when it has none.
std::string unused_note(const Mod& mod);
// The Mods window's note on what may go wrong with a mod (Mod::warnings); "" when nothing.
std::string warning_note(const Mod& mod);

// For a loose mod (files with no game folders, as some mods ship: "c0000.anibnd.dcx", "mapstudio\m01_00_00_00.msb"):
// where each file goes, from the game's own files (PS3_VFS_ROOT's USRDIR). Each file's name, and the folders it is in,
// must point to one of the game's files; otherwise moves stays empty and the problem names the file. With moves, the
// mod is Problem::NotInPlace.
void plan(Mod& mod);
// Moves a mod's loose files where the game reads them (Mod::moves), inside its own folder, and removes the folders
// that are left empty. "" when all moved, else what went wrong (the files moved so far stay moved).
std::string place(const Mod& mod);

// "file" lines for the files that two or more of these mods have, each with the mods that have it, the first
// (the one that gives the file) first, and " (merged)" after a file whose copies are merged (merged_file). At most
// `max` lines.
std::vector<std::string> conflicts(const std::vector<Mod>& mods, std::size_t max = 20);

// The same, by mod: each mod some of whose files an earlier mod also has ("covered" by it, since the earlier one
// gives them), with the earlier mod and how many files. In the mods' order. Merged files don't count: the Mods window
// adds the values that clashed in them at the last start (mods_merge::last_clashes).
struct Overlap {
    std::string covered, by;
    std::size_t files = 0;
};
std::vector<Overlap> overlaps(const std::vector<Mod>& mods);

// At start, before the network knobs: the enabled mods become PS3_VFS_MODS, in their order, unless the environment
// set it (a test run: its folders are then read as mods are). The order file says which are on, or `enabledList` (a
// DES_MODS given in the environment) when there is one. Their patch files become PS3_PATCHES, the lowest mod's first
// (the runtime applies them in order, so the higher mod's patch wins), unless it was set by hand. Logs what is on.
void apply(const std::filesystem::path& dataDir, const std::optional<std::string>& enabledList = std::nullopt);

// This session's mods, as apply found them, in their order.
const std::vector<Mod>& in_use();
// Marks this session's mods whose patches change the program (Mod::program), from the check that has just run
// (program_mods::last()): apply runs before it. At start only, before anything draws.
void note_program_changes();
// A gameplay mod is in use, or PS3_PATCHES was set by hand (its patches can change anything): this session stays
// offline.
bool gameplay_in_use();
// PS3_VFS_MODS was set when the game started (a test run), so the order file was not read.
bool from_environment();
// A mod profile in me3's format (mods_profile.hpp, docs/143 section 2c): the mods folder's soulbrandt.me3, or
// DES_MODS_PROFILE; empty when there is none. When this start's apply() took it, scan() of that folder takes its
// order and which mods are on in place of the order file's, and the Mods window can't change them (a mod manager owns
// the profile).
std::filesystem::path profile_file(const std::filesystem::path& modsFolder);
// There is a profile for the mods folder, and it can be used.
bool profile_usable(const std::filesystem::path& modsFolder);
// The profile apply() used at this start; empty when none.
const std::filesystem::path& profile_in_use();
// The native plugins the profile in use lists and has on ([[natives]]), in its order; empty with no profile. The
// plugin loader (des_plugins.cpp) loads those the player allowed.
std::vector<std::filesystem::path> natives_in_use();

// A plugin and the player's word on it (docs/143 section 8). The allowed list is <data folder>\plugins_allowed.txt, a
// line a file: "<SHA-256> <file name>"; the sum decides, the name is for the reader (and tells a changed file).
enum class Consent {
    NotAllowed,  // no line has its sum
    Allowed,
    Changed,     // no line has its sum, but one names a file of its name: it changed since it was allowed
};
struct Plugin {
    std::filesystem::path path;
    std::string name;  // its file name
    std::string sum;   // its SHA-256 now, "" when it isn't there
    bool there = false;
    Consent consent = Consent::NotAllowed;
    bool loaded = false;    // this session loaded it (apply set DES_PLUGINS with it, and the loader took it)
    std::string notLoaded;  // apply set it, and the loader didn't take it: why, in the player's words
};
std::filesystem::path plugins_allowed_file(const std::filesystem::path& dataDir);
// What the allowed list says of a file with that sum and file name.
Consent consent(const std::filesystem::path& allowedFile, const std::string& sum, const std::string& name);
// The profile's plugins (natives_in_use), each as it is now: there, its sum, what the allowed list says, loaded.
std::vector<Plugin> plugins(const std::filesystem::path& dataDir);
// Its line in the allowed list, in place of any line for a file of its name: "" when done, else why not.
std::string allow_plugin(const std::filesystem::path& dataDir, const Plugin& plugin);
// The allowed list without its sum's lines: "" when done (or none was there), else why not.
std::string disallow_plugin(const std::filesystem::path& dataDir, const Plugin& plugin);

// The gameplay mods in use, by name, separated by ", ", then "PS3_PATCHES" when it was set by hand, "program changes
// <set>" when patches change the program's code (program_mods.hpp: the set's name is a hash of them, so two players
// compare it), "the plugin <file name>" for each plugin that loads, and "DES_PLUGINS" when that was set by hand.
std::string gameplay_names();
// One line for reports: "none", or "2: Texture Pack (look, 120 files), Rebalance (gameplay, 3 files)".
std::string summary();
// The most room one file of the mods in use takes in the game's file loader (Mod::largestLoad), 0 with none; and
// which, as "<mod>: <file>", when `which` is given. For the loader's heap (des_vram.cpp).
std::uint64_t largest_load(std::string* which = nullptr);

// Text and names for the screens.
const char* kind_label(Kind kind);  // "Look only" / "Gameplay"
const char* kind_label(const Mod& mod);  // the same, and "Changes the program" for a mod with Mod::program
std::string join(const std::vector<std::string>& items, const char* sep);
std::string utf8(const std::filesystem::path& path);
std::filesystem::path from_utf8(const std::string& s);

}  // namespace ui::mods

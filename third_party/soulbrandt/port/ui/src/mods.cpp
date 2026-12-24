// Mods (mods.hpp, docs/143): the mods folder, each mod's files and kind, and PS3_VFS_MODS at start.
#include "mods.hpp"
#include "mods_merge.hpp"
#include "mods_profile.hpp"
#include "path_utf8.hpp"
#include "program_mods.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <system_error>

extern "C" void ps3_setenv(const char* name, const char* value);  // boot_main.cpp: through the getenv cache

namespace ui::mods {

namespace fs = std::filesystem;

namespace {

std::vector<Mod> sInUse;
bool sGameplay = false;
bool sFromEnv = false;
bool sPatchesGiven = false;   // PS3_PATCHES was set by hand, not by apply()
std::string sPatchesSet;      // what apply() set PS3_PATCHES to
bool sPluginsGiven = false;   // DES_PLUGINS was set by hand, not by apply()
std::string sPluginsSet;      // what apply() set DES_PLUGINS to
std::vector<std::string> sPluginNames;   // the plugins apply() set, by file name
std::vector<fs::path> sPluginPaths;      // and by path
// What the plugin loader made of each (des_ui_plugin_result): its DES_PLUGINS path -> "" (loaded) or why not
std::mutex sPluginResultsMtx;
std::map<std::string, std::string> sPluginResults;
fs::path sProfile;   // the mod profile apply used, if any
fs::path sProfileDir;   // the mods folder it was for
std::optional<mods_profile::Profile> sProfileData;   // what it said, read once at the start

// The plugins the player allowed: <data folder>\plugins_allowed.txt, a line per file, "<SHA-256> <file name>" (the
// name is for the reader; the sum decides), '#' starts a comment. A changed file has another sum, so it must be
// allowed again. The Mods screens write it too (allow_plugin, disallow_plugin).
constexpr const char* kPluginsAllowed = "plugins_allowed.txt";
// A plugin whose path has a '|' (Linux and macOS names can): DES_PLUGINS has '|' between paths, so it isn't loaded.
constexpr const char* kPluginBar = "its path has a '|' in it, which the list of plugins uses between paths. Rename the "
                                   "folder or file without it";

// A line of the allowed list: its sum (lower case) and the file name after it; false for a comment or a blank line.
bool allowed_line(const std::string& line, std::string* sum, std::string* name) {
    const std::size_t at = line.find_first_not_of(" \t");
    if (at == std::string::npos || line[at] == '#' || line[at] == '\r') return false;
    const std::size_t end = std::min(line.find_first_of(" \t\r", at), line.size());
    *sum = line.substr(at, end - at);
    for (char& c : *sum) c = char(std::tolower(static_cast<unsigned char>(c)));
    const std::size_t from = line.find_first_not_of(" \t", end);
    std::string rest = from == std::string::npos ? std::string() : line.substr(from);
    while (!rest.empty() && (rest.back() == '\r' || rest.back() == ' ' || rest.back() == '\t')) rest.pop_back();
    *name = rest;
    return true;
}

bool same_name(std::string a, std::string b) {   // (file names: Windows' don't tell case apart)
    for (char& c : a) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (char& c : b) c = char(std::tolower(static_cast<unsigned char>(c)));
    return a == b;
}

bool plugin_allowed(const fs::path& list, const std::string& sum) {
    return !sum.empty() && consent(list, sum, "") == Consent::Allowed;
}

// The allowed list's lines, all of them (none when it isn't there yet).
std::vector<std::string> allowed_lines(const fs::path& list) {
    std::vector<std::string> lines;
    std::ifstream in(list, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

// The allowed list as `lines`, through a file beside it, so a half-written list never stays.
std::string write_allowed(const fs::path& list, const std::vector<std::string>& lines) {
    std::error_code ec;
    fs::create_directories(list.parent_path(), ec);
    fs::path tmp = list;
    tmp += ".new";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return "the data folder can't be written to (" + utf8(list.parent_path()) + ")";
        for (const std::string& l : lines) out << l << "\n";
        if (!out.flush()) return "it couldn't be written (" + utf8(tmp) + ")";
    }
    fs::rename(tmp, list, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return "it couldn't be saved (" + utf8(list) + ")";
    }
    return "";
}

// The game's top folders (a disc's USRDIR): a folder holding one of them holds what USRDIR holds.
constexpr const char* kGameFolders[] = {"chr", "facegen", "font", "item", "map", "menu", "movie", "msg", "mtd", "obj",
    "other", "param", "paramdef", "parts", "remo", "script", "sfx", "shader", "sound", "testdata", "tropdir"};

// Folders whose files only change how the game looks or sounds: menus and fonts, text, faces, effects, materials and
// shaders, sound, movies, equipment and item models, cutscenes.
constexpr const char* kLookFolders[] = {
    "facegen", "font", "item", "menu", "movie", "msg", "mtd", "parts", "remo", "sfx", "shader", "sound"};

// A mod archive's own files, never the game's: its notes and pictures, a mod manager's or tool's settings, the
// archive it came in, and what file managers leave. (The disc has no file of these kinds: a picture beside a
// patch-only mod doesn't make it "No game files", and a stray .ini doesn't make a look-only mod a gameplay one.)
constexpr const char* kNoteExtensions[] = {".txt", ".md", ".pdf", ".rtf", ".nfo", ".html", ".htm", ".url", ".jpg",
    ".jpeg", ".png", ".gif", ".webp", ".bmp", ".doc", ".docx", ".json", ".ini", ".zip", ".7z", ".rar"};
constexpr const char* kJunkNames[] = {".ds_store", "desktop.ini", "thumbs.db"};

constexpr std::size_t kMaxFiles = 200000;   // a folder this big is not a mod (or not one to read at every start)
constexpr std::size_t kGameplayShown = 5;
constexpr std::size_t kLoadListLine = 63;   // (check_load_list)

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower((unsigned char)c));
    return s;
}

bool ends_with(const std::string& s, const char* tail) {
    const std::size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

bool starts_with(const std::string& s, const char* head) {
    return s.rfind(head, 0) == 0;
}

template <std::size_t N>
bool one_of(const std::string& s, const char* const (&list)[N]) {
    for (const char* x : list)
        if (s == x) return true;
    return false;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::size_t a = 0;
    while (a <= s.size()) {
        const std::size_t b = s.find(sep, a);
        const std::string part = s.substr(a, b == std::string::npos ? std::string::npos : b - a);
        if (!part.empty()) out.push_back(part);
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// The subfolders of a folder, A to Z by name.
std::vector<fs::path> subfolders(const fs::path& dir) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool holds_game_folder(const fs::path& dir) {
    for (const fs::path& sub : subfolders(dir))
        if (one_of(lower(utf8(sub.filename())), kGameFolders)) return true;
    return false;
}

// A copy of the game's own files that a mod ships beside its own, to undo it ("Original\PS3_GAME\USRDIR"): never the
// mod.
bool backup_folder(const fs::path& dir) {
    const std::string name = lower(utf8(dir.filename()));
    for (const char* word : {"original", "backup", "vanilla", "uninstall", "unmodded"})
        if (starts_with(name, word)) return true;
    return false;
}

constexpr const char* kNoGameFolders =
    "Nothing in it is laid out like the game's own files (folders such as menu or param), so the game wouldn't find "
    "it.";

// The folder in a mod folder that holds what USRDIR holds: a USRDIR within five levels (a PS3_GAME\USRDIR, or one
// in a wrapper folder or a version's folder), else the shallowest folder that holds one of the game's folders. Backup
// folders are passed over. Two candidates at the same depth: none (Problem::TwoCopies). No game folder at all: none,
// and the mod is loose (Problem::NoGameFiles until plan() finds where its files go).
fs::path find_root(const fs::path& modFolder, Mod& m) {
    std::vector<fs::path> level{modFolder};
    for (int depth = 0; depth <= 5 && !level.empty(); ++depth) {
        std::vector<fs::path> usr, game, next;
        for (const fs::path& d : level) {
            if (depth > 0 && lower(utf8(d.filename())) == "usrdir") usr.push_back(d);
            else if (holds_game_folder(d)) game.push_back(d);
            for (const fs::path& sub : subfolders(d))
                if (!backup_folder(sub)) next.push_back(sub);
        }
        if (usr.size() > 1 || (usr.empty() && game.size() > 1)) {
            const std::vector<fs::path>& two = usr.size() > 1 ? usr : game;
            m.why = Problem::TwoCopies;
            m.problem = "It holds two versions or options of the mod (" + utf8(two[0].lexically_relative(modFolder)) +
                        " and " + utf8(two[1].lexically_relative(modFolder)) +
                        "), and the game can only use one.";
            return {};
        }
        if (!usr.empty()) return usr.front();
        if (!game.empty()) return game.front();
        level = std::move(next);
    }
    m.why = Problem::NoGameFiles;
    m.problem = kNoGameFolders;
    m.loose = true;
    return {};
}

bool note_file(const std::string& low) {
    for (const char* ext : kNoteExtensions)
        if (ends_with(low, ext)) return true;
    return false;
}

bool junk_file(const std::string& lowRel, const std::string& lowName) {
    return one_of(lowName, kJunkNames) || lowRel.find("__macosx/") != std::string::npos;
}

// Whether the file starts as an NPD container does (the game's locked .sdat and .edat files).
bool npd_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    char magic[4] = {};
    return f.read(magic, 4) && std::memcmp(magic, "NPD", 4) == 0;
}

bool same_as_game(const fs::path& p, const std::string& low);

// A file locked as on the PS3 (an NPD container, as the game's .sdat files are), with no plain copy beside it. This
// version reads unlocked files only: setup unlocks the game's own, never a mod's. A mod's plain copy, "<name>" beside
// "<name>.sdat", counts when it is the size the locked file's header gives (the plaintext's, big-endian at 0x88) and
// isn't locked itself: the runtime then gives the game that copy (ps3recomp edat_mod_plain_copy, in its mods
// overlay), as the disc's own plain twins are its locked files' contents. So does a locked file that is one of the
// game's own, byte for byte (same_as_game).
bool locked_file(const fs::path& p, const std::string& low) {
    if (!ends_with(low, ".sdat") && !ends_with(low, ".edat")) return false;
    std::ifstream f(p, std::ios::binary);
    unsigned char hdr[0x90] = {};
    if (!f.read(reinterpret_cast<char*>(hdr), 4) || std::memcmp(hdr, "NPD", 4) != 0) return false;
    if (!f.read(reinterpret_cast<char*>(hdr) + 4, sizeof hdr - 4)) return true;
    std::uint64_t size = 0;
    for (int i = 0x88; i < 0x90; ++i) size = (size << 8) | hdr[i];
    fs::path plain = p;
    plain.replace_extension();
    std::error_code ec;
    const bool copy = fs::is_regular_file(plain, ec) && fs::file_size(plain, ec) == size && !ec && !npd_file(plain);
    return !copy && !same_as_game(p, low);
}

// The room a file takes in the game's file loader, which holds a whole file at once (docs/59 1.5): a DCX's unpacked
// size (its DCS part: "DCX\0" at 0, "DCS\0" at 0x18, the size big-endian at 0x1C), any other file's own size. Only
// a .dcx file of 512 KB or more is opened: a smaller one can't unpack to anything near the loader's 12.25 MB.
// (`size` is the file's size as its folder listed it: no second look at each file, walk)
std::uint64_t load_size(const fs::path& p, const std::string& low, std::uint64_t size) {
    if (!ends_with(low, ".dcx") || size < (512u << 10)) return size;
    std::ifstream f(p, std::ios::binary);
    unsigned char h[0x20] = {};
    if (!f.read(reinterpret_cast<char*>(h), sizeof h) || std::memcmp(h, "DCX", 4) != 0 ||
        std::memcmp(h + 0x18, "DCS", 4) != 0)
        return size;
    const std::uint64_t unpacked = (std::uint64_t(h[0x1C]) << 24) | (h[0x1D] << 16) | (h[0x1E] << 8) | h[0x1F];
    return unpacked > size ? unpacked : size;
}

// A param archive's NPC param older than the game takes (mods_merge::npc_param_version): the game stops on one of
// version 2 or less (docs/185 8.10). The PS3's DL_PANIC stops there; this version's goes on, but reads the NPCs'
// values with a layout they weren't written for.
void check_npc_param(Mod& m, const fs::path& p, const std::string& low, const std::string& rel) {
    if (!ends_with(low, ".parambnd") && !ends_with(low, ".parambnd.dcx")) return;
    std::error_code ec;
    const std::uint64_t size = fs::file_size(p, ec);
    if (ec || size > (64u << 20)) return;   // (the disc's is under 1 MB)
    mods_merge::Bytes b(static_cast<std::size_t>(size));
    std::ifstream f(p, std::ios::binary);
    if (!f.read(reinterpret_cast<char*>(b.data()), static_cast<std::streamsize>(b.size()))) return;
    const int v = mods_merge::npc_param_version(b);
    if (v < 0 || v >= 3) return;
    m.warnings.push_back("Its NPC parameters (NpcParam in " + rel + ") are version " + std::to_string(v) +
                         ", older than the game takes (3). On the PS3 the game stops when it loads them; here it goes "
                         "on, but enemies and NPCs may act wrongly. Most likely the mod was made with an old tool.");
}

// A load list's lines too long for the game: each line of a .arealoadlist names a file the game loads with an area
// ("map:/MapStudio/m02_00_00_00.msb"), and the load-list code (func_00178218, func_00178790) builds it in a buffer of
// 64 wide characters, so 63 at most (DL_PANIC "Expected buffer size too large", docs/183 2.3). The disc's longest
// is 36. Counted in characters, as the game does, not bytes (UTF-8 continuation bytes don't count).
void check_load_list(Mod& m, const fs::path& p, const std::string& low, const std::string& rel) {
    if (!ends_with(low, "loadlist")) return;
    std::error_code ec;
    if (fs::file_size(p, ec) > (1u << 20) || ec) return;
    std::ifstream f(p, std::ios::binary);
    std::string line;
    std::size_t n = 0, longest = 0, first = 0;
    for (std::size_t at = 1; std::getline(f, line); at++) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        std::size_t chars = 0;
        for (const char c : line) chars += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
        if (chars <= kLoadListLine) continue;
        if (n++ == 0) first = at;
        longest = std::max(longest, chars);
    }
    if (n == 0) return;
    m.warnings.push_back(std::string("Its load list ") + rel + " names " +
                         (n == 1 ? "a file" : std::to_string(n) + " files") + " with a path longer than the game takes (" +
                         (n == 1 ? "line " + std::to_string(first) + ", " : "the first on line " +
                          std::to_string(first) + ", the longest ") +
                         std::to_string(longest) + " characters; at most " + std::to_string(kLoadListLine) +
                         "). The game may stop or crash when it loads that area. Shorter folder or file names fix it.");
}

// The part of a file's name after its last dot, lowercase ("" when it has none): "dcx" for "x.parambnd.dcx".
std::string last_ending(const std::string& lowName) {
    const std::size_t dot = lowName.rfind('.');
    return dot == std::string::npos ? std::string() : lowName.substr(dot + 1);
}

// The game's own files (PS3_VFS_ROOT's USRDIR). Read once per game folder, under sGameLock.
struct GameFiles {
    fs::path usr;                    // the game's USRDIR
    std::map<std::string, std::vector<std::string>> byName;   // name (lowercase) -> its paths below USRDIR (the
                                                              // game's case, '/'): where a mod's loose file goes
    std::set<std::string> paths;     // every path below USRDIR, lowercase
    std::set<std::string> tops;      // the folders at the top, lowercase
    std::set<std::string> endings;   // each part after a dot in the names, lowercase ("parambnd", "dcx"; "" for none)
};
std::mutex sGameLock;
const GameFiles& game_files() {
    static std::string sFor = "\n";
    static GameFiles sFiles;
    const char* root = std::getenv("PS3_VFS_ROOT");
    const std::string key = root ? root : "";
    if (key == sFor) return sFiles;
    sFor = key;
    sFiles = GameFiles{};
    if (key.empty()) return sFiles;
    const fs::path r = from_utf8(key);
    for (const fs::path& usr : {r / "PS3_GAME" / "USRDIR", r / "USRDIR"}) {
        if (!is_dir(usr)) continue;
        sFiles.usr = usr;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(usr, fs::directory_options::skip_permission_denied, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            std::string rel = utf8(it->path().lexically_relative(usr));
            std::replace(rel.begin(), rel.end(), '\\', '/');
            const std::string low = lower(rel), name = lower(utf8(it->path().filename()));
            sFiles.byName[name].push_back(rel);
            sFiles.paths.insert(low);
            if (const std::size_t slash = low.find('/'); slash != std::string::npos)
                sFiles.tops.insert(low.substr(0, slash));
            sFiles.endings.insert(last_ending(name));
            const std::vector<std::string> parts = split(name, '.');
            for (std::size_t k = 1; k < parts.size(); ++k) sFiles.endings.insert(parts[k]);
        }
        break;
    }
    return sFiles;
}

// Whether a mod's file (p, at low below the mod's folder) is one of the game's files in that folder, byte for byte:
// the one at that place or another. Mods often carry a few of the game's locked files unchanged, or copy one under a
// new name for a new level; the runtime then gives the game the game's file, whose decrypted copy serves it (ps3recomp
// edat_mod_game_twin, in its mods overlay). False when the game's files aren't known.
bool same_as_game(const fs::path& p, const std::string& low) {
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(p, ec);
    if (ec) return false;
    const std::size_t slash = low.rfind('/');
    const std::string folder = slash == std::string::npos ? std::string() : low.substr(0, slash + 1);
    std::vector<fs::path> same;   // (the game's files in that folder of that size)
    {
        std::lock_guard<std::mutex> lock(sGameLock);
        const GameFiles& files = game_files();
        for (auto it = files.paths.lower_bound(folder); it != files.paths.end() && starts_with(*it, folder.c_str());
             ++it) {
            if (it->find('/', folder.size()) != std::string::npos) continue;   // (in a folder below)
            const auto named = files.byName.find(it->substr(folder.size()));
            if (named == files.byName.end()) continue;
            for (const std::string& rel : named->second) {
                const fs::path game = files.usr / from_utf8(rel);
                if (lower(rel) == *it && fs::file_size(game, ec) == size && !ec) same.push_back(game);
            }
        }
    }
    std::vector<char> x(1 << 16), y(1 << 16);
    for (const fs::path& game : same) {
        std::ifstream a(p, std::ios::binary), b(game, std::ios::binary);
        bool equal = a && b;
        while (equal && a && b) {
            a.read(x.data(), x.size());
            b.read(y.data(), y.size());
            equal = a.gcount() == b.gcount() && std::memcmp(x.data(), y.data(), std::size_t(a.gcount())) == 0;
        }
        if (equal && !a.bad() && !b.bad()) return true;
    }
    return false;
}

// Of the game's paths for a file's name, the one whose folders match most of the folders the mod's file is in, from
// the name up ("mapstudio/m01_00_00_00.msb" -> "map/mapstudio/m01_00_00_00.msb"). "" when two match as well.
std::string best_place(const std::string& lowRel, const std::vector<std::string>& paths) {
    const std::vector<std::string> mine = split(lowRel, '/');
    std::string best;
    std::size_t bestScore = 0;
    bool tie = false;
    for (const std::string& p : paths) {
        const std::vector<std::string> theirs = split(lower(p), '/');
        std::size_t score = 0;
        while (score < mine.size() && score < theirs.size() &&
               mine[mine.size() - 1 - score] == theirs[theirs.size() - 1 - score])
            ++score;
        if (score > bestScore) {
            best = p;
            bestScore = score;
            tie = false;
        } else if (score == bestScore) {
            tie = true;
        }
    }
    return tie ? std::string() : best;
}

// The note kinds the disc has a few files of too (other/icon01.png to pic3.png, sound/magicorchestra2.ini): a mod's
// file at one of those paths is one of the game's.
constexpr const char* kNoteKindsOnDisc[] = {".png", ".ini"};

// note_file, less the files at the game's own paths (kNoteKindsOnDisc). With the game's files not known, such a file
// in one of the game's folders counts as the game's. Not under sGameLock.
bool mod_note(const std::string& low) {
    if (!note_file(low)) return false;
    bool discKind = false;
    for (const char* ext : kNoteKindsOnDisc) discKind = discKind || ends_with(low, ext);
    if (!discKind) return true;
    std::lock_guard<std::mutex> lock(sGameLock);
    const GameFiles& game = game_files();
    if (!game.paths.empty()) return game.paths.count(low) == 0;
    const std::size_t slash = low.find('/');
    return slash == std::string::npos || !one_of(low.substr(0, slash), kGameFolders);
}

// The walks below a mod's folder follow links to folders (a mod's `menu` may be a link to a folder kept elsewhere, as
// the runtime reads it through the link), but not into a folder the walk is already in (a loop) nor twice into one.
constexpr auto kWalkLinks = fs::directory_options::skip_permission_denied |
                            fs::directory_options::follow_directory_symlink;
// Called at each entry: a link to a folder that would loop, or that this walk entered already, isn't entered.
void guard_link(fs::recursive_directory_iterator& it, std::set<std::string>& entered) {
    std::error_code ec;
    bool link = it->is_symlink(ec);
#if defined(_MSVC_STL_VERSION)
    link = link || it->symlink_status(ec).type() == fs::file_type::junction;   // (Windows' own kind of link)
#endif
    if (!link || !it->is_directory(ec)) return;
    const fs::path target = fs::canonical(it->path(), ec);
    if (ec) {
        it.disable_recursion_pending();
        return;
    }
    const fs::path here = fs::canonical(it->path().parent_path(), ec);
    const fs::path up = here.lexically_relative(target);   // (".", or no ".." first: here is in the target)
    const bool loop = !ec && !up.empty() && *up.begin() != "..";
    if (loop || !entered.insert(utf8(target)).second) it.disable_recursion_pending();
}

// A file of a mod (below its root, lowercase, '/') that the game never opens (game_opens). The game's own files are
// read only when it matters: for a file that would make the mod a gameplay mod, or one outside the game's folders.
bool unused_file(const std::string& low) {
    const std::size_t slash = low.find('/');
    if (slash == std::string::npos) return false;   // (beside the game's folders: not known, as gameplay_file says)
    if (low == "soulbrandt/areas.toml") return false;   // (read by the game: port/des_areas_file.hpp)
    if (one_of(low.substr(0, slash), kGameFolders) && !gameplay_file(low)) return false;
    return !game_opens(low);
}

// The mod's changed program (program_file), at the top of its folder or one folder down: the first by its path below
// the folder ('/'), which *rel gets. Empty when it has none.
fs::path find_program(const Mod& m, std::string* rel) {
    std::error_code ec;
    fs::path found;
    std::string best;
    for (fs::recursive_directory_iterator it(m.folder, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it.depth() >= 1) it.disable_recursion_pending();   // (the top, and one folder down)
        std::error_code e2;
        if (!it->is_regular_file(e2) || !program_file(utf8(it->path().filename()))) continue;
        std::string r = utf8(it->path().lexically_relative(m.folder));
        std::replace(r.begin(), r.end(), '\\', '/');
        if (found.empty() || r < best) {
            found = it->path();
            best = r;
        }
    }
    if (rel) *rel = best;
    return found;
}

// The first line of setup's kEbootPatch or kEbootProblem: "# made-from: <file's name> <its SHA-256, 16 digits> ..."
std::string made_from(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::string line;
    for (int i = 0; i < 4 && std::getline(f, line); ++i) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("# made-from: ", 0) == 0) return line.substr(13);
    }
    return {};
}

// Whether setup's made-from line is for this file as it is now
bool made_from_this(const std::string& stamp, const fs::path& file) {
    // (a program can be 20 MB and the list is read again at every refresh: its sum is kept while the file is as it was)
    struct Seen {
        std::uintmax_t size = 0;
        fs::file_time_type time;
        std::string sum;
    };
    static std::map<fs::path, Seen> sSums;
    static std::mutex sSumsLock;
    std::error_code ec;
    const std::uintmax_t size = fs::file_size(file, ec);
    const fs::file_time_type time = ec ? fs::file_time_type() : fs::last_write_time(file, ec);
    std::string sum;
    {
        std::lock_guard<std::mutex> lock(sSumsLock);
        const auto it = sSums.find(file);
        if (!ec && it != sSums.end() && it->second.size == size && it->second.time == time) sum = it->second.sum;
    }
    if (sum.empty()) {
        sum = ui::sha256_file(file).substr(0, 16);
        if (!ec && !sum.empty()) {
            std::lock_guard<std::mutex> lock(sSumsLock);
            sSums[file] = {size, time, sum};
        }
    }
    return stamp.rfind(utf8(file.filename()) + " " + sum + " ", 0) == 0;
}

// Whether the mod's kEbootPatch is for the program it has now. One that isn't (the program was deleted or changed
// since) is a leftover: not one of the mod's patch files.
bool eboot_patch_current(const Mod& m) {
    const fs::path found = find_program(m, nullptr);
    return !found.empty() && made_from_this(made_from(m.folder / kEbootPatch), found);
}

// Patch files into m.patches, sorted (a folder's listing has no set order on Linux), each once. Setup's kEbootPatch
// only while it is for the program the mod still has: a leftover is not applied.
void add_patches(Mod& m, std::vector<std::string> found) {
    std::sort(found.begin(), found.end());
    for (const std::string& f : found) {
        if (lower(utf8(from_utf8(f).filename())) == kEbootPatch && !eboot_patch_current(m)) continue;
        if (std::find(m.patches.begin(), m.patches.end(), f) == m.patches.end()) m.patches.push_back(f);
    }
}

// The patch files at the top of dir, into m.patches
void find_patches(Mod& m, const fs::path& dir) {
    std::error_code ec;
    std::vector<std::string> found;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code e2;
        if (it->is_regular_file(e2) && patch_file(utf8(it->path().filename()))) found.push_back(utf8(it->path()));
    }
    add_patches(m, std::move(found));
}

// Where a mod's changed program can be (below its folder, lowercase, '/'): at the top, or one folder down (a
// download's own folder)
bool program_place(const std::string& low) {
    const std::size_t slash = low.find('/');
    return slash == std::string::npos || low.find('/', slash + 1) == std::string::npos;
}

// Whether a folder with no game folders has files besides its patch files at the top, notes and leftovers: loose
// files, which plan() may put in place
bool loose_files(const fs::path& folder) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        std::string rel = utf8(it->path().lexically_relative(folder));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        const std::string low = lower(rel), name = lower(utf8(it->path().filename()));
        if (junk_file(low, name) || mod_note(low)) continue;
        if (low.find('/') == std::string::npos && patch_file(name)) continue;
        if (program_place(low) && program_file(name)) continue;   // (setup reads it: note_program)
        return true;
    }
    return false;
}

// Whether setup's kEbootPatch has rows. One with none (the port already does all its program changes) changes
// nothing; only that file's form is known here, so a mod's own patch files always count.
bool converted_without_rows(const std::string& f) {
    const fs::path p = from_utf8(f);
    if (lower(utf8(p.filename())) != kEbootPatch) return false;
    std::ifstream in(p);
    if (!in) return false;
    for (std::string line; std::getline(in, line);) {
        const std::size_t at = line.find_first_not_of(" 	");
        if (at != std::string::npos && line.compare(at, 3, "- [") == 0) return false;
    }
    return true;
}

// A mod with patch files changes the program, so it is a gameplay mod (its patches can change anything). Setup's
// converted file with no rows doesn't count.
void note_patches(Mod& m) {
    if (std::all_of(m.patches.begin(), m.patches.end(), converted_without_rows)) return;
    m.kind = Kind::Gameplay;
    // (this start's check, program_mods.hpp: known once des_ui_launch has asked, so for a scan after the start)
    for (const std::string& f : m.patches) m.program = m.program || program_mods::changes_program(f);
    for (const std::string& f : m.patches) {
        if (m.gameplay.size() >= kGameplayShown) break;
        if (converted_without_rows(f)) continue;
        if (converted_without_rows(f)) continue;
        std::string rel = utf8(from_utf8(f).lexically_relative(m.folder));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        if (std::find(m.gameplay.begin(), m.gameplay.end(), rel) == m.gameplay.end()) m.gameplay.push_back(rel);
    }
}

// A changed program the mod brings (program_file; docs/184 stage 5d): fine once setup has turned it into kEbootPatch
// (a patch file, found with the others), else Problem::Program, which "Fix it" asks setup to do; or what setup said
// it couldn't. Over a mod that would otherwise be fine or have no game files: its program comes first.
void note_program(Mod& m) {
    if (m.why != Problem::None && m.why != Problem::NoGameFiles && m.why != Problem::NotInPlace) return;
    std::string rel;
    const fs::path found = find_program(m, &rel);
    if (found.empty()) return;
    if (made_from_this(made_from(m.folder / kEbootPatch), found)) return;
    m.why = Problem::Program;
    m.loose = false;
    m.programFile = rel;
    m.problem = "It changes the game's program (" + rel + "), which this PC version can't use as it is. Select it to "
                "have setup turn it into changes this version can make.";
    // (a refusal can be temporary, such as RPCS3 being open: programFile stays, so Fix it asks setup again)
    if (const fs::path why = m.folder / kEbootProblem; made_from_this(made_from(why), found)) {
        std::ifstream f(why, std::ios::binary);
        std::string line, text;
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("#", 0) == 0 || line.empty()) continue;
            text += (text.empty() ? "" : " ") + line;
        }
        if (!text.empty() && std::strchr(".!?", text.back()) == nullptr) text += ".";
        m.problem = "It changes the game's program (" + rel + "), and setup couldn't turn that into changes this "
                    "version can make: " + (text.empty() ? std::string("it gave no reason.") : text) +
                    " Select it to try again.";
    }
}

// A file that gives a world only mods give (Mod::worlds), by the runtime's own test (des_areas.cpp world_loads): world
// 7's map layout, "map/mapstudio/m07_00_00_00.msb", or a new world's load list,
// "map/mWW_00_00_00/mWW_00_00_00.arealoadlist" with WW 9 to 99. `low` is the path below the root, lower case, '/'.
void note_world(Mod& m, const std::string& low) {
    int world = -1;
    if (low == "map/mapstudio/m07_00_00_00.msb") {
        world = 7;
    } else if (low.size() > 7 && low.compare(0, 5, "map/m") == 0 && std::isdigit(static_cast<unsigned char>(low[5])) &&
               std::isdigit(static_cast<unsigned char>(low[6]))) {
        const std::string ww = low.substr(5, 2);
        if (low == "map/m" + ww + "_00_00_00/m" + ww + "_00_00_00.arealoadlist") world = std::stoi(ww);
        if (world < 9) world = -1;
    }
    if (world < 0) return;
    if (std::find(m.worlds.begin(), m.worlds.end(), world) == m.worlds.end()) m.worlds.push_back(world);
}

// A mod's files below its root: the count, the game folders they are in, and the first few that make it a gameplay
// mod. Notes, pictures and file managers' leftovers beside the game's folders are not the mod's, nor are files the
// game never opens (unused_file). Patch files beside the game's folders go into m.patches.
void walk(Mod& m) {
    std::error_code ec;
    std::vector<std::string> beside;   // (patch files)
    std::set<std::string> entered, counted;   // (links followed; each path once, whatever its case: the runtime
                                              // finds a file in any case, docs/143, so two cases are one file)
    for (fs::recursive_directory_iterator it(m.root, kWalkLinks, ec), end; !ec && it != end; it.increment(ec)) {
        guard_link(it, entered);
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        std::string generic = utf8(it->path().lexically_relative(m.root));
        std::replace(generic.begin(), generic.end(), '\\', '/');
        const std::string low = lower(generic);
        const std::string name = lower(utf8(it->path().filename()));
        // (notes and pictures anywhere, but at the game's own paths: mod_note)
        if (junk_file(low, name) || mod_note(low) || !counted.insert(low).second) continue;
        const bool top = low.find('/') == std::string::npos;
        if (top && patch_file(name)) {   // (read by the runtime, not opened by the game)
            beside.push_back(utf8(it->path()));
            continue;
        }
        if (top && program_file(name)) continue;   // (setup reads it: note_program)
        if (m.files + m.unusedFiles >= kMaxFiles) {
            m.why = Problem::TooManyFiles;
            m.problem = "It has more than 200,000 files, far more than the game itself has.";
            return;
        }
        if (unused_file(low) || !movie_found(generic)) {
            if (m.unused.size() < kGameplayShown) m.unused.push_back(generic);
            ++m.unusedFiles;
            continue;
        }
        ++m.files;
        const std::string area = top ? std::string("(top)") : low.substr(0, low.find('/'));
        if (std::find(m.areas.begin(), m.areas.end(), area) == m.areas.end()) m.areas.push_back(area);
        note_world(m, low);
        if (gameplay_file(low)) {
            m.kind = Kind::Gameplay;
            if (m.gameplay.size() < kGameplayShown) m.gameplay.push_back(generic);
        }
        if (m.locked.size() < kGameplayShown && locked_file(it->path(), low)) m.locked.push_back(generic);
        check_npc_param(m, it->path(), low, generic);
        check_load_list(m, it->path(), low, generic);
        if (const std::uint64_t load = load_size(it->path(), low, it->file_size(e2)); !e2 && load > m.largestLoad) {
            m.largestLoad = load;
            m.largestLoadFile = generic;
        }
    }
    std::sort(m.areas.begin(), m.areas.end());
    std::sort(m.worlds.begin(), m.worlds.end());
    add_patches(m, std::move(beside));
    note_patches(m);
    if (!m.usable()) return;
    if (m.files == 0 && !m.patches.empty()) return;   // (only patch files: fine)
    if (m.files == 0 && m.unusedFiles > 0) {
        m.why = Problem::NoGameFiles;
        m.problem = "The game never opens any of its files (" + join(m.unused, ", ") +
                    (m.unusedFiles > m.unused.size() ? ", ..." : "") +
                    "): they aren't where the game's own files are.";
    } else if (m.files == 0) {
        m.why = Problem::Empty;
        m.problem = "There are no files in it.";
    } else if (!m.locked.empty()) {
        m.why = Problem::Locked;
        m.problem = "Some of its files are locked, like the files on the game disc. Setup unlocks the game's own "
                    "files, but not a mod's, so the game can't read these.";
    }
}

const char* kind_word(Kind kind) {
    return kind == Kind::Gameplay ? "gameplay" : "look";
}

const char* kind_word(const Mod& mod) {
    return mod.program ? "program" : kind_word(mod.kind);
}

}  // namespace

std::string utf8(const fs::path& path) {
    return path_utf8(path);  // (never throws: path_utf8.hpp)
}

fs::path from_utf8(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

std::string join(const std::vector<std::string>& items, const char* sep) {
    std::string out;
    for (const std::string& s : items) {
        if (!out.empty()) out += sep;
        out += s;
    }
    return out;
}

const char* kind_label(Kind kind) {
    return kind == Kind::Gameplay ? "Gameplay" : "Look only";
}

const char* kind_label(const Mod& mod) {
    return mod.program ? "Changes the program" : kind_label(mod.kind);
}

const char* problem_label(Problem p) {
    switch (p) {
    case Problem::None: return "";
    case Problem::Name: return "Rename its folder";
    case Problem::TwoCopies: return "Two versions";
    case Problem::NoGameFiles: return "No game files";
    case Problem::NotInPlace: return "Not in place";
    case Problem::Program: return "Changed program file";
    case Problem::TooManyFiles: return "Too many files";
    case Problem::Empty: return "Empty";
    case Problem::Locked: return "Locked files";
    }
    return "";
}

const char* problem_advice(Problem p) {
    switch (p) {
    case Problem::None: return "";
    case Problem::Name: return "Rename the folder without the '|', then refresh the list.";
    case Problem::TwoCopies:
        return "Keep the version you want in this folder. Move the other one out, or into a folder of its own next "
               "to this one, and it becomes a separate mod. Then refresh the list.";
    case Problem::NoGameFiles:
        return "The mod's notes should say where its files go. Lay them out that way in this folder (as below "
               "PS3_GAME\\USRDIR on the disc), then refresh the list.";
    case Problem::NotInPlace:
        return "Select it to move its files into the right folders (inside this mod's folder). Then you can turn it "
               "on.";
    case Problem::Program:
        return "Select it: setup compares it with your copy of the game and keeps what it changes as a patch file in "
               "the mod's folder (a few seconds). If setup can't, the reason shows here; a version of the mod "
               "without the program may work.";
    case Problem::TooManyFiles: return "Check that this folder holds one mod, not several or a copy of the game.";
    case Problem::Empty: return "Put the mod's files in it, or delete the folder.";
    case Problem::Locked:
        return "Use a version of the mod whose files aren't locked, if its download page has one.";
    }
    return "";
}

std::vector<std::string> split_list(const std::string& v) {
    return split(v, '|');
}

fs::path folder(const fs::path& dataDir) {
    if (const char* given = std::getenv("DES_MODS_DIR"); given && *given) return from_utf8(given);
    if (dataDir.empty()) return {};
    return dataDir / "mods";
}

bool gameplay_file(const std::string& relIn) {
    const std::string rel = lower(relIn);
    // Textures and pictures, wherever they are.
    if (ends_with(rel, ".tpf") || ends_with(rel, ".tpf.dcx") || ends_with(rel, ".dds") || ends_with(rel, ".png"))
        return false;
    const std::size_t slash = rel.find('/');
    if (slash == std::string::npos) return true;   // a file beside the game's folders: not known
    const std::string top = rel.substr(0, slash);
    if (one_of(top, kLookFolders)) return false;
    if (starts_with(rel, "param/drawparam/")) return false;   // lighting, fog and depth of field
    if (top == "map") {
        // The maps' models are looks; their layouts (mapstudio), collision (.hkx), navigation (.nvm, .mcp, .mcg)
        // and the rest are not.
        if (starts_with(rel, "map/mapstudio/")) return true;
        return rel.find(".flver") == std::string::npos;
    }
    return true;
}

bool patch_file(const std::string& name) {
    const std::string low = lower(name);
    return low == "patch.yml" || (ends_with(low, "_patch.yml") && low.find('/') == std::string::npos);
}

bool program_file(const std::string& name) {
    const std::string low = lower(name);
    if (low == "eboot.bin" || low == "eboot.elf" || low == "eboot.self") return true;
    for (const char* ext : {".xdelta", ".xdelta3", ".vcdiff", ".bsdiff", ".bsdiff4", ".bsdiff40", ".bsdiff43"})
        if (ends_with(low, ext)) return true;
    return false;
}

bool music_file(const std::string& relIn, std::string* bank, unsigned* entry, std::string* cue) {
    const std::string rel = lower(relIn);
    if (!starts_with(rel, "sound/")) return false;
    const std::size_t slash = rel.find('/', 6), dot = rel.rfind('.');
    if (slash == std::string::npos || slash == 6 || rel.find('/', slash + 1) != std::string::npos) return false;
    if (dot == std::string::npos || dot <= slash + 1) return false;
    const std::string ext = rel.substr(dot + 1), num = rel.substr(slash + 1, dot - slash - 1);
    if (!(ext == "wav" || ext == "flac" || ext == "ogg" || ext == "opus" || ext == "loop")) return false;
    // A number, or a cue's name: one letter and nine digits ("v111400100")
    const bool named = num.size() == 10 && num[0] >= 'a' && num[0] <= 'z' &&
                       num.find_first_not_of("0123456789", 1) == std::string::npos;
    unsigned n = 0;
    if (!named) {
        if (num.empty() || num.size() > 5 || num.find_first_not_of("0123456789") != std::string::npos) return false;
        n = unsigned(std::stoul(num));
        if (n == 0) return false;   // (entry 0 is the bank's index)
    }
    if (bank) *bank = rel.substr(6, slash - 6);
    if (entry) *entry = n;
    if (cue) *cue = named ? num : std::string();
    return true;
}

bool movie_file(const std::string& relIn, std::string* original) {
    const std::string rel = lower(relIn);
    if (!starts_with(rel, "movie/") || !ends_with(rel, ".webm") || rel.size() <= 11) return false;
    if (rel.find('/', 6) != std::string::npos) return false;
    if (original) *original = rel.substr(0, rel.size() - 5) + ".pam";
    return true;
}

bool movie_found(const std::string& rel) {
    (void)rel;   // (the runtime finds a mod's file whatever its case, on every system: docs/143)
    return true;
}

bool game_opens(const std::string& relIn) {
    const std::string rel = lower(relIn);
    const std::size_t slash = rel.find('/');
    if (slash == std::string::npos) return true;
    const std::string top = rel.substr(0, slash);
    std::lock_guard<std::mutex> lock(sGameLock);
    const GameFiles& game = game_files();
    if (std::string bank; music_file(rel, &bank))   // (played through the bank: mods_sound.cpp)
        return game.paths.empty() || game.paths.count("sound/" + bank + ".mowb") != 0;
    if (std::string original; movie_file(rel, &original))   // (played in the movie's place: ps3recomp cellSail.c)
        return game.paths.empty() || game.paths.count(original) != 0;
    // (the folders a disc may lack, the game may still look in: kGameFolders counts too)
    if (!one_of(top, kGameFolders) && !game.tops.count(top)) return false;
    if (game.paths.empty() || game.paths.count(rel)) return true;
    return game.endings.count(last_ending(rel.substr(rel.rfind('/') + 1))) != 0;
}

bool merged_file(const std::string& relIn) {
    if (const char* v = std::getenv("DES_MODS_MERGE"); v && std::strcmp(v, "0") == 0) return false;   // (none is)
    const std::string rel = lower(relIn);
    const bool params = starts_with(rel, "param/") &&
                        (ends_with(rel, ".parambnd") || ends_with(rel, ".parambnd.dcx") || ends_with(rel, ".param"));
    const bool text = starts_with(rel, "msg/") && (ends_with(rel, ".msgbnd") || ends_with(rel, ".msgbnd.dcx"));
    const bool parts = starts_with(rel, "parts/") && (ends_with(rel, ".partsbnd") || ends_with(rel, ".partsbnd.dcx"));
    if (!params && !text && !parts) return false;
    std::lock_guard<std::mutex> lock(sGameLock);
    return game_files().paths.count(rel) != 0;   // (merged against the game's file: a new file isn't)
}

std::string unused_note(const Mod& m) {
    if (m.unusedFiles == 0) return {};
    const bool one = m.unusedFiles == 1;
    return "The game never opens " + (one ? std::string("one of its files") : std::to_string(m.unusedFiles) +
           " of its files") + " (" + join(m.unused, ", ") + (m.unusedFiles > m.unused.size() ? ", ..." : "") +
           "), so " + (one ? "it changes" : "they change") + " nothing. Most likely " + (one ? "it's" : "they're") +
           " a copy of the game's own files, kept to undo the mod.";
}

std::string warning_note(const Mod& m) {
    return join(m.warnings, " ");
}

namespace {

// A '|' in the paths the runtime is handed for a mod (its root, its patch files) splits the list they go in
// (PS3_VFS_MODS, PS3_PATCHES), as one in its folder's name does: a folder in between ("Mod/v1|v2/USRDIR"), a patch
// file's name, or the mods folder's own path. Windows' names can't have one; Linux's and macOS's can. True when one
// does (the mod then has Problem::Name, and the card says "Rename its folder").
bool bar_in_paths(Mod& m) {
    std::string bad;
    if (utf8(m.root).find('|') != std::string::npos) bad = utf8(m.root);
    for (const std::string& p : m.patches)
        if (bad.empty() && p.find('|') != std::string::npos) bad = p;
    if (bad.empty()) return false;
    const std::string folder = utf8(m.folder);
    const bool below = bad.size() > folder.size() && bad.compare(0, folder.size(), folder) == 0 &&
                       utf8(m.folder.parent_path()).find('|') == std::string::npos;
    m.why = Problem::Name;
    m.problem = "A folder or file in its path has a '|' in it (" +
                (below ? m.name + bad.substr(folder.size()) : bad) +
                "). The lists of mods and patch files the game is handed use '|' between them.";
    return true;
}

// A mod folder's stamp: each entry below it (links followed, as the walks do) with each file's size and time. The
// read of a folder is kept (sReads) and used again while its stamp is the same: reading a mod opens its big .dcx and
// param files, and the start and every refresh of the Mods window read each mod.
std::uint64_t folder_stamp(const fs::path& dir) {
    std::uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](const void* p, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) h = (h ^ static_cast<const unsigned char*>(p)[i]) * 1099511628211ull;
    };
    std::error_code ec;
    std::set<std::string> entered;
    std::size_t seen = 0;
    for (fs::recursive_directory_iterator it(dir, kWalkLinks, ec), end; !ec && it != end; it.increment(ec)) {
        if (++seen > kMaxFiles) break;   // (walk stops there too: TooManyFiles)
        guard_link(it, entered);
        const std::string rel = utf8(it->path().lexically_relative(dir));
        mix(rel.data(), rel.size() + 1);
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        const std::uint64_t size = it->file_size(e2);
        const auto time = it->last_write_time(e2).time_since_epoch().count();
        mix(&size, sizeof size);
        mix(&time, sizeof time);
    }
    return h;
}

struct KeptRead {
    std::uint64_t stamp = 0;
    std::string gameRoot;   // (PS3_VFS_ROOT then: which of its files the game opens depends on the game's files)
    Mod mod;
};
std::mutex sReadsLock;
std::map<std::string, KeptRead> sReads;   // by the folder's path

// A kept read's Mod::program, from this start's check of the program's patches (note_patches: known once it ran).
void refresh_program(Mod& m) {
    if (m.patches.empty() || std::all_of(m.patches.begin(), m.patches.end(), converted_without_rows)) return;
    bool program = false;
    for (const std::string& f : m.patches) program = program || program_mods::changes_program(f);
    m.program = program;
}

Mod read_folder(const fs::path& modFolder);

}  // namespace

Mod read(const fs::path& modFolder) {
    const std::string key = utf8(modFolder);
    const char* root = std::getenv("PS3_VFS_ROOT");
    const std::string game = root ? root : "";
    const std::uint64_t stamp = folder_stamp(modFolder);
    {
        std::lock_guard<std::mutex> lock(sReadsLock);
        if (const auto it = sReads.find(key); it != sReads.end() && it->second.stamp == stamp &&
                                              it->second.gameRoot == game) {
            Mod m = it->second.mod;
            refresh_program(m);
            return m;
        }
    }
    Mod m = read_folder(modFolder);
    std::lock_guard<std::mutex> lock(sReadsLock);
    sReads[key] = KeptRead{stamp, game, m};
    return m;
}

namespace {

Mod read_folder(const fs::path& modFolder) {
    Mod m;
    m.name = utf8(modFolder.filename());
    m.folder = modFolder;
    if (m.name.find('|') != std::string::npos) {
        m.why = Problem::Name;
        m.problem = "Its folder's name has a '|' in it. The list of mods that are on uses '|' between names.";
        return m;
    }
    m.root = find_root(modFolder, m);
    find_patches(m, modFolder);
    if (bar_in_paths(m)) return m;
    if (m.root.empty()) {
        // Only patch files (and notes): nothing to put in place. With loose files too, it stays loose: plan() puts
        // them in place and leaves the patch files where they are.
        if (!m.patches.empty() && m.why == Problem::NoGameFiles && !loose_files(modFolder)) {
            m.why = Problem::None;
            m.problem.clear();
            m.loose = false;
        }
        note_patches(m);
        note_program(m);
        return m;
    }
    walk(m);
    if (bar_in_paths(m)) return m;   // (the patch files beside the game's folders, which walk adds)
    note_program(m);
    return m;
}

}  // namespace

void plan(Mod& m) {
    m.moves.clear();
    if (!m.loose) return;
    m.why = Problem::NoGameFiles;   // (until a place is found for every file)
    m.problem = kNoGameFolders;
    std::lock_guard<std::mutex> lock(sGameLock);
    const auto& game = game_files().byName;
    if (game.empty()) return;   // (no game folder known)
    std::vector<Move> moves;
    std::map<std::string, std::string> targets;   // where a file goes (lowercase) -> that file
    std::string why;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(m.folder, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end && why.empty(); it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        std::string rel = utf8(it->path().lexically_relative(m.folder));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        const std::string low = lower(rel), name = lower(utf8(it->path().filename()));
        // (a note, unless it is named as one of the game's few files of those kinds: mod_note, under the lock here)
        if (junk_file(low, name) || (note_file(low) && !game.count(name))) continue;
        if (low.find('/') == std::string::npos && patch_file(name)) continue;   // (the runtime reads it where it is)
        if (moves.size() == 1000) {
            why = "it has more than 1,000 files";
            break;
        }
        const auto f = game.find(name);
        const std::string to = f == game.end() ? std::string() : best_place(low, f->second);
        if (f == game.end()) why = rel + " is not one of the game's files";
        else if (to.empty()) why = rel + " could go in more than one place";
        else if (const auto [at, added] = targets.emplace(lower(to), rel); !added)
            why = "two of its files go to " + to + " (" + at->second + " and " + rel +
                  "). Most likely one of them is a copy of the game's own file, kept to undo the mod: move that one "
                  "out of the mod's folder";
        else moves.push_back({rel, to});
    }
    if (!why.empty() || moves.empty()) {
        if (!why.empty()) m.problem = std::string(kNoGameFolders) + " Its files can't be put in place: " + why + ".";
        return;
    }
    m.moves = std::move(moves);
    m.why = Problem::NotInPlace;
    m.problem = "Its files aren't in the right folders yet, but the game's own files show where each one goes.";
}

std::string place(const Mod& m) {
    for (const Move& mv : m.moves) {
        const fs::path from = m.folder / from_utf8(mv.from), to = m.folder / from_utf8(mv.to);
        std::error_code ec;
        if (fs::exists(to, ec)) return mv.to + " is there already";
        fs::create_directories(to.parent_path(), ec);
        fs::rename(from, to, ec);
        if (ec) return "could not move " + mv.from + " (" + ec.message() + ")";
        // The folders it leaves empty, up to the mod's folder.
        for (fs::path d = from.parent_path(); d.has_relative_path() && d != d.parent_path(); d = d.parent_path()) {
            const std::string rel = utf8(d.lexically_relative(m.folder));
            if (rel.empty() || rel == "." || starts_with(rel, "..")) break;
            std::error_code e2;
            if (!fs::is_empty(d, e2) || e2) break;
            fs::remove(d, e2);
        }
    }
    std::fprintf(stderr, "[mods] %s: %zu files put in place\n", m.name.c_str(), m.moves.size());
    return {};
}

namespace {

// The order file's text as UTF-8: as it is (less a UTF-8 byte order mark, as Notepad may write), or from UTF-16 with
// its byte order mark (as PowerShell's Out-File and some editors write). Other text with NUL bytes (UTF-16 without
// a mark, UTF-32) can't be read: "" and *problem says so.
std::string order_text(std::string raw, std::string* problem) {
    if (starts_with(raw, "\xEF\xBB\xBF")) return raw.substr(3);
    const bool utf32 = raw.compare(0, 4, std::string("\xFF\xFE\0\0", 4)) == 0;   // (UTF-32's mark starts as UTF-16's)
    const bool le = !utf32 && starts_with(raw, "\xFF\xFE"), be = starts_with(raw, "\xFE\xFF");
    if (!le && !be) {
        if (raw.find('\0') == std::string::npos) return raw;
        *problem = "it isn't UTF-8 text (UTF-16 without a byte order mark, or UTF-32?), so its order isn't used. Save "
                   "it as UTF-8, or turn a mod on or off in the Mods screen to write it again";
        return {};
    }
    std::string out;
    const auto unit = [&](std::size_t i) -> unsigned {
        const unsigned a = static_cast<unsigned char>(raw[i]), b = static_cast<unsigned char>(raw[i + 1]);
        return le ? (a | (b << 8)) : ((a << 8) | b);
    };
    for (std::size_t i = 2; i + 1 < raw.size(); i += 2) {
        unsigned c = unit(i);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < raw.size()) {   // (a pair: a character past U+FFFF)
            const unsigned lo = unit(i + 2);
            if (lo >= 0xDC00 && lo < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;   // (half a pair: not a character)
        if (c < 0x80) {
            out += char(c);
        } else if (c < 0x800) {
            out += char(0xC0 | (c >> 6));
            out += char(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += char(0xE0 | (c >> 12));
            out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        } else {
            out += char(0xF0 | (c >> 18));
            out += char(0x80 | ((c >> 12) & 0x3F));
            out += char(0x80 | ((c >> 6) & 0x3F));
            out += char(0x80 | (c & 0x3F));
        }
    }
    return out;
}

}  // namespace

std::vector<Entry> read_order(const fs::path& modsFolder, bool* found) {
    std::vector<Entry> out;
    if (found) *found = false;
    if (modsFolder.empty()) return out;
    std::ifstream in(modsFolder / kOrderFile, std::ios::binary);
    if (!in) return out;
    if (found) *found = true;
    std::string problem;
    std::istringstream text(order_text(std::string(std::istreambuf_iterator<char>(in), {}), &problem));
    if (!problem.empty())
        std::fprintf(stderr, "[mods] %s: %s\n", utf8(modsFolder / kOrderFile).c_str(), problem.c_str());
    std::set<std::string> seen;
    std::string line;
    while (std::getline(text, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::size_t a = line.find_first_not_of(" \t");
        if (a == std::string::npos || line[a] == '#') continue;
        const std::size_t b = line.find_first_of(" \t", a);
        if (b == std::string::npos) continue;
        const std::string word = lower(line.substr(a, b - a));
        if (word != "on" && word != "off") continue;
        // The name as written, after one space: a folder's name may start or end with one (on Linux). Matching a
        // folder takes it without them too (order_match), and says so.
        std::string name = line.substr(b + 1);
        if (name.find_first_not_of(" \t") == std::string::npos) continue;
        if (!seen.insert(name).second) continue;
        out.push_back({std::move(name), word == "on"});
    }
    return out;
}

bool write_order(const fs::path& modsFolder, const std::vector<Entry>& order) {
    if (modsFolder.empty()) return false;
    std::error_code ec;
    fs::create_directories(modsFolder, ec);
    const fs::path file = modsFolder / kOrderFile, part = modsFolder / (std::string(kOrderFile) + ".new");
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << "# The mods, the first one first. When two mods that are on change the same file, the higher one wins.\n"
               "# One line per mod: \"on\" or \"off\", a space, then the mod's folder name. Folders not listed here\n"
               "# come after them, off. The game reads this file when it starts; its Mods window writes it.\n";
        for (const Entry& e : order) out << (e.on ? "on " : "off ") << e.name << '\n';
        out.flush();
        if (!out) {
            out.close();
            fs::remove(part, ec);
            return false;
        }
    }
    fs::rename(part, file, ec);   // (replaces the old file)
    if (ec) {
        fs::remove(part, ec);
        return false;
    }
    return true;
}

std::vector<Entry> entries(const std::vector<Mod>& mods) {
    std::vector<Entry> out;
    for (const Mod& m : mods) out.push_back({m.name, m.enabled});
    return out;
}

namespace {

std::string trimmed(const std::string& s) {
    const std::size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// Whether a name the order file (or settings.ini's DES_MODS) gives is for the folder of that name, other than exactly:
// without spaces at its ends, in any case. Windows' and macOS' folder names have no case, and the runtime finds a
// mod's files whatever their case on every system (docs/143), so a name a tool or a hand wrote in another case is
// the folder's.
bool loose_name_match(const std::string& folder, const std::string& listed) {
    return lower(trimmed(listed)) == lower(folder);
}

// The folder an order file's name is for: its index in subs, subs.size() for none. The name exactly first, then
// loose_name_match (logged, so a name taken other than as written is never silent).
std::size_t order_match(const std::vector<fs::path>& subs, const std::vector<bool>& taken, const std::string& name) {
    for (std::size_t i = 0; i < subs.size(); ++i)
        if (!taken[i] && utf8(subs[i].filename()) == name) return i;
    for (std::size_t i = 0; i < subs.size(); ++i) {
        const std::string folder = utf8(subs[i].filename());
        if (taken[i] || !loose_name_match(folder, name)) continue;
        std::fprintf(stderr, "[mods] %s: \"%s\" is taken as the folder \"%s\"\n", kOrderFile, name.c_str(),
                     folder.c_str());
        return i;
    }
    return subs.size();
}

// A mod that is off, at the start: its name and folder only (scan_order's offShallow).
Mod shallow(const fs::path& modFolder) {
    Mod m;
    m.name = utf8(modFolder.filename());
    m.folder = modFolder;
    return m;
}

}  // namespace

// The mods with a mod profile's order (mods_profile.hpp): its packages in its order, each a folder of the mods
// folder or one anywhere else, then the mods folder's folders it doesn't name, off. Names tell mods apart in the
// Mods window, so a folder elsewhere takes the profile's id for it, and two mods called the same get (2), (3), ...
static std::vector<Mod> scan_profile(const fs::path& modsFolder, const mods_profile::Profile& p,
                                     bool offShallow = false) {   // (as scan_order's)
    std::vector<Mod> out;
    std::vector<fs::path> subs = subfolders(modsFolder);   // (A to Z)
    std::vector<bool> taken(subs.size(), false);
    std::set<std::string> seen;
    for (const mods_profile::Package& pkg : p.packages) {
        fs::path dir = pkg.path.lexically_normal();
        if (!dir.has_filename() && dir.has_parent_path()) dir = dir.parent_path();   // (a path ending in a '/')
        if (!is_dir(dir)) continue;   // (a file, not a folder)
        std::error_code ec;
        const fs::path canon = fs::weakly_canonical(dir, ec);
        std::string key = utf8(ec ? dir : canon);
#ifdef _WIN32
        key = lower(key);   // (Windows names aren't case-sensitive)
#endif
        if (!seen.insert(key).second) continue;
        std::size_t hit = subs.size();
        for (std::size_t i = 0; i < subs.size() && hit == subs.size(); ++i)
            if (!taken[i] && fs::equivalent(subs[i], dir, ec)) hit = i;
        const fs::path& at = hit < subs.size() ? subs[hit] : dir;
        Mod m = offShallow && !pkg.enabled ? shallow(at) : read(at);
        if (hit < subs.size()) taken[hit] = true;
        else if (pkg.named && !pkg.id.empty()) m.name = pkg.id;
        m.enabled = pkg.enabled;
        out.push_back(std::move(m));
    }
    for (std::size_t i = 0; i < subs.size(); ++i)
        if (!taken[i]) out.push_back(offShallow ? shallow(subs[i]) : read(subs[i]));
    std::set<std::string> names;
    for (Mod& m : out) {
        const std::string base = m.name.empty() ? std::string("mod") : m.name;
        std::string name = base;
        for (int k = 2; !names.insert(name).second; ++k) name = base + " (" + std::to_string(k) + ")";
        m.name = name;
    }
    return out;
}

// The mods with the order file's order. With `offShallow` (the start), a mod that is off isn't read: only its name
// and folder (the start uses only the mods that are on; the Mods window reads them all).
static std::vector<Mod> scan_order(const fs::path& modsFolder, bool offShallow = false) {
    std::vector<Mod> out;
    if (modsFolder.empty() || !is_dir(modsFolder)) return out;
    std::vector<fs::path> subs = subfolders(modsFolder);   // (A to Z)
    std::vector<bool> taken(subs.size(), false);
    for (const Entry& e : read_order(modsFolder)) {
        const std::size_t i = order_match(subs, taken, e.name);
        if (i == subs.size()) continue;
        taken[i] = true;
        Mod m = offShallow && !e.on ? shallow(subs[i]) : read(subs[i]);
        m.enabled = e.on;
        out.push_back(std::move(m));
    }
    for (std::size_t i = 0; i < subs.size(); ++i)   // (not in the file: new, off)
        if (!taken[i]) out.push_back(offShallow ? shallow(subs[i]) : read(subs[i]));
    return out;
}

std::vector<Mod> scan(const fs::path& modsFolder) {
    if (modsFolder.empty() || !is_dir(modsFolder)) return {};
    // The profile only when this start's apply() took it, for this folder: a profile written while the game runs
    // waits for the next start, so the Mods window (which writes the order file) never shows its order.
    std::error_code ec;
    if (sProfileData && fs::equivalent(sProfileDir, modsFolder, ec)) return scan_profile(modsFolder, *sProfileData);
    return scan_order(modsFolder);
}

// scan() at the start (apply): the mods that are off aren't read, only named.
static std::vector<Mod> scan_at_start(const fs::path& modsFolder) {
    if (modsFolder.empty() || !is_dir(modsFolder)) return {};
    std::error_code ec;
    if (sProfileData && fs::equivalent(sProfileDir, modsFolder, ec))
        return scan_profile(modsFolder, *sProfileData, true);
    return scan_order(modsFolder, true);
}

std::vector<Mod> scan(const fs::path& modsFolder, const std::string& enabledList) {
    std::vector<Mod> out = scan_order(modsFolder);   // (a list given: the order file's order, not a profile's)
    const std::vector<std::string> on = split(enabledList, '|');
    for (Mod& m : out) m.enabled = std::find(on.begin(), on.end(), m.name) != on.end();
    return out;
}

bool adopt_setting(const fs::path& modsFolder, const std::string& enabledList) {
    bool found = false;
    read_order(modsFolder, &found);
    if (found || modsFolder.empty() || !is_dir(modsFolder)) return false;
    const std::vector<std::string> on = split(enabledList, '|');
    std::vector<Entry> order;
    for (const fs::path& sub : subfolders(modsFolder)) {
        const std::string name = utf8(sub.filename());
        order.push_back({name, std::any_of(on.begin(), on.end(), [&](const std::string& n) {
                             return n == name || loose_name_match(name, n);   // (as the order file's names)
                         })});
    }
    if (order.empty() || !write_order(modsFolder, order)) return false;
    std::fprintf(stderr, "[mods] the mods that were on in settings.ini (DES_MODS) are now in %s\n",
                 utf8(modsFolder / kOrderFile).c_str());
    return true;
}

namespace {

// Each game file the mods have (lowercase, below their roots), with the mods that have it, in the mods' order.
std::map<std::string, std::vector<std::string>> owners_of(const std::vector<Mod>& mods) {
    std::map<std::string, std::vector<std::string>> owners;
    for (const Mod& m : mods) {
        if (m.root.empty()) continue;
        std::error_code ec;
        std::set<std::string> entered;   // (links followed, as walk does)
        for (fs::recursive_directory_iterator it(m.root, kWalkLinks, ec), end; !ec && it != end; it.increment(ec)) {
            guard_link(it, entered);
            std::error_code e2;
            if (!it->is_regular_file(e2)) continue;
            std::string rel = utf8(it->path().lexically_relative(m.root));
            std::replace(rel.begin(), rel.end(), '\\', '/');
            const std::string low = lower(rel);
            // (notes and such beside the folders or anywhere, and files the game never opens)
            if (low.find('/') == std::string::npos || mod_note(low) ||
                junk_file(low, lower(utf8(it->path().filename()))) || unused_file(low))
                continue;
            std::vector<std::string>& by = owners[low];
            if (by.empty() || by.back() != m.name) by.push_back(m.name);   // (two cases of one path: one file)
        }
    }
    return owners;
}

}  // namespace

std::vector<std::string> conflicts(const std::vector<Mod>& mods, std::size_t max) {
    std::vector<std::string> out;
    for (const auto& [file, names] : owners_of(mods)) {
        if (names.size() < 2) continue;
        if (out.size() == max) {
            out.push_back("...");
            break;
        }
        out.push_back(file + ": " + join(names, ", ") + (merged_file(file) ? " (merged)" : ""));
    }
    return out;
}

std::vector<Overlap> overlaps(const std::vector<Mod>& mods) {
    std::map<std::pair<std::string, std::string>, std::size_t> count;   // (covered, by) -> files
    for (const auto& [file, names] : owners_of(mods))
        if (!merged_file(file))   // (merged: each mod's changes are used, where they don't clash)
            for (std::size_t k = 1; k < names.size(); ++k) ++count[{names[k], names[0]}];
    std::vector<Overlap> out;
    for (const Mod& m : mods)   // (in the mods' order)
        for (const auto& [pair, files] : count)
            if (pair.first == m.name) out.push_back({pair.first, pair.second, files});
    return out;
}

fs::path profile_file(const fs::path& modsFolder) {
    return mods_profile::file_for(modsFolder);
}

bool profile_usable(const fs::path& modsFolder) {
    const fs::path pf = profile_file(modsFolder);
    return !pf.empty() && mods_profile::read(pf).problem.empty();
}

const fs::path& profile_in_use() {
    return sProfile;
}

void apply(const fs::path& dataDir, const std::optional<std::string>& enabledList) {
    sInUse.clear();
    sFromEnv = false;
    sProfile.clear();
    sProfileDir.clear();
    sProfileData.reset();
    // Patch files given by hand change the program as a mod's do: a gameplay mod's rule (docs/143 section 4c)
    const char* givenPatches = std::getenv("PS3_PATCHES");
    sPatchesGiven = givenPatches && *givenPatches && sPatchesSet != givenPatches;
    sGameplay = sPatchesGiven;
    if (!sPatchesGiven && !sPatchesSet.empty()) {   // (a test's second apply: not the last one's files)
        ps3_setenv("PS3_PATCHES", "");
        sPatchesSet.clear();
    }
    if (sPatchesGiven)
        std::fprintf(stderr, "[mods] PS3_PATCHES is set: its patches can change anything, so this session stays "
                     "offline (not in seamless co-op)\n");
    // Plugins likewise: native code can change anything, so a plugin that loads keeps the session offline, whether
    // the profile's (below) or given by hand (docs/143 section 8)
    const char* givenPlugins = std::getenv("DES_PLUGINS");
    sPluginsGiven = givenPlugins && *givenPlugins && sPluginsSet != givenPlugins;
    sPluginNames.clear();
    sPluginPaths.clear();
    if (!sPluginsGiven && !sPluginsSet.empty()) {   // (a test's second apply: not the last one's plugins)
        ps3_setenv("DES_PLUGINS", "");
        sPluginsSet.clear();
    }
    if (sPluginsGiven) {
        sGameplay = true;
        std::fprintf(stderr, "[mods] DES_PLUGINS is set: a plugin can change anything, so this session stays offline "
                     "(not in seamless co-op)\n");
    }
    if (const char* given = std::getenv("PS3_VFS_MODS"); given && *given) {
        // From the environment (a test run): those folders, each read as a mod's root.
        sFromEnv = true;
        for (const std::string& part : split(given, '|')) {
            Mod m;
            m.root = m.folder = from_utf8(part);
            m.name = utf8(m.folder.filename());
            m.enabled = true;
            walk(m);
            sInUse.push_back(std::move(m));
        }
    } else {
        const fs::path dir = folder(dataDir);
        if (dir.empty()) return;   // (no data folder kept: no mods folder)
        // A mod profile, when there is one and no list is given: what it says, and what of it isn't used here.
        bool fromProfile = false;
        if (!enabledList) {
            std::error_code ec;
            if (const fs::path g = mods_profile::given_file(); !g.empty() && !fs::is_regular_file(g, ec))
                std::fprintf(stderr, "[mods] DES_MODS_PROFILE %s: no such file (the mods folder's %s is used if "
                             "there is one)\n", utf8(g).c_str(), mods_profile::kFile);
        }
        if (const fs::path pf = enabledList ? fs::path() : profile_file(dir); !pf.empty()) {   // (a list given wins)
            mods_profile::Profile p = mods_profile::read(pf);
            if (!p.problem.empty()) {
                std::fprintf(stderr, "[mods] the mod profile %s is not used: %s. The order file's order is.\n",
                             utf8(pf).c_str(), p.problem.c_str());
            } else {
                fromProfile = true;
                sProfile = pf;
                sProfileDir = dir;
                std::fprintf(stderr, "[mods] the order and the mods that are on: the mod profile %s (%zu package%s)\n",
                             utf8(pf).c_str(), p.packages.size(), p.packages.size() == 1 ? "" : "s");
                for (const mods_profile::Package& pkg : p.missing)
                    std::fprintf(stderr, "[mods]   package %s: %s isn't there, passed over\n", pkg.id.c_str(),
                                 utf8(pkg.path).c_str());
                for (const mods_profile::Native& n : p.natives)
                    if (n.enabled)
                        std::fprintf(stderr, "[mods]   native %s: a plugin (the plugin loader says whether it loads)\n",
                                     utf8(n.path).c_str());
                for (const std::string& note : p.notes)
                    std::fprintf(stderr, "[mods]   not used here: %s\n", note.c_str());
                sProfileData = std::move(p);
            }
        }
        const std::vector<Mod> all = enabledList ? scan(dir, *enabledList) : scan_at_start(dir);
        std::vector<std::string> named;   // (the mods said to be on)
        if (enabledList) named = split(*enabledList, '|');
        else if (!fromProfile)
            for (const Entry& e : read_order(dir))
                if (e.on) named.push_back(e.name);
        std::vector<std::string> roots;
        for (const Mod& m : all) {
            if (!m.enabled) continue;
            if (!m.usable()) {
                std::fprintf(stderr, "[mods] %s: not used (%s): %s\n", m.name.c_str(), problem_label(m.why),
                             m.problem.c_str());
                continue;
            }
            if (!m.root.empty()) roots.push_back(utf8(m.root));
            sInUse.push_back(m);
        }
        for (const std::string& name : named) {
            const bool there = std::any_of(all.begin(), all.end(), [&](const Mod& m) {
                return m.name == name || loose_name_match(m.name, name);   // (scan_order's order_match)
            });
            if (!there) std::fprintf(stderr, "[mods] %s is on, but the mods folder has no such folder\n", name.c_str());
        }
        if (!roots.empty()) ps3_setenv("PS3_VFS_MODS", join(roots, "|").c_str());
        /* A mod is on even with no files of its own (only patch files, such as a changed program's rows, docs/143
         * 4g): the port's sizes for mods (des_vram.cpp) and the meter go by this as well as PS3_VFS_MODS. */
        if (!sInUse.empty()) ps3_setenv("DES_MODS_ON", "1");
        /* The profile's plugins that the player allowed, for the plugin loader (des_plugins.cpp), unless a test named
         * its own. A plugin is native code: it loads only when this exact file (its SHA-256) is in the allowed list. */
        if (const char* given = std::getenv("DES_PLUGINS"); !given || !*given) {
            const fs::path list = dataDir / kPluginsAllowed;
            std::vector<std::string> natives;
            for (const fs::path& n : natives_in_use()) {
                std::error_code ec;
                if (!fs::is_regular_file(n, ec)) {
                    std::fprintf(stderr, "[mods]   plugin %s: not there\n", utf8(n).c_str());
                    continue;
                }
                if (utf8(n).find('|') != std::string::npos) {   // (DES_PLUGINS has '|' between paths)
                    std::fprintf(stderr, "[mods]   plugin %s: not loaded: %s\n", utf8(n).c_str(), kPluginBar);
                    continue;
                }
                const std::string sum = ui::sha256_file(n);
                if (sum.empty() || !plugin_allowed(list, sum)) {
                    std::fprintf(stderr, "[mods]   plugin %s: not loaded, not allowed yet. It is native code that runs "
                                 "with your rights, like any program. To allow this file, select it under Plugins in "
                                 "the Mods screen, or add the line \"%s %s\" to %s\n", utf8(n).c_str(), sum.c_str(),
                                 utf8(n.filename()).c_str(), utf8(list).c_str());
                    continue;
                }
                natives.push_back(utf8(n));
                sPluginNames.push_back(utf8(n.filename()));
                sPluginPaths.push_back(n);
            }
            if (!natives.empty()) {
                sPluginsSet = join(natives, "|");
                ps3_setenv("DES_PLUGINS", sPluginsSet.c_str());
                sGameplay = true;
                std::fprintf(stderr, "[mods] a plugin is on (%s): it can change anything, so this session stays "
                             "offline (not in seamless co-op)\n", join(sPluginNames, ", ").c_str());
            }
        }
        if (sInUse.empty()) {
            if (!all.empty())
                std::fprintf(stderr, "[mods] %zu in the mods folder, none on\n", all.size());
            return;
        }
    }
    for (const Mod& m : sInUse) sGameplay = sGameplay || m.kind == Kind::Gameplay;
    // The lowest mod's patch files first: the runtime applies them in order and a later file wins (its writes stay,
    // it has a group's patch), so the higher mod wins, as with files
    std::vector<std::string> patches;
    for (auto m = sInUse.rbegin(); m != sInUse.rend(); ++m)
        patches.insert(patches.end(), m->patches.begin(), m->patches.end());
    if (sPatchesGiven) {
        if (!patches.empty())
            std::fprintf(stderr, "[mods] PS3_PATCHES is set, so the mods' %zu patch file(s) aren't read\n",
                         patches.size());
    } else if (!patches.empty()) {
        sPatchesSet = join(patches, "|");
        ps3_setenv("PS3_PATCHES", sPatchesSet.c_str());
    }
    std::fprintf(stderr, "[mods] on, the first one first: %s\n", summary().c_str());
    for (const Mod& m : sInUse)
        if (m.kind == Kind::Gameplay)
            std::fprintf(stderr, "[mods]   %s changes how the game plays (%s)\n", m.name.c_str(),
                         join(m.gameplay, ", ").c_str());
    for (const Mod& m : sInUse)
        if (m.unusedFiles > 0)
            std::fprintf(stderr, "[mods]   %s: the game never opens %zu of its files, so they change nothing (%s%s)\n",
                         m.name.c_str(), m.unusedFiles, join(m.unused, ", ").c_str(),
                         m.unusedFiles > m.unused.size() ? ", ..." : "");
    for (const Mod& m : sInUse)
        for (const std::string& w : m.warnings) std::fprintf(stderr, "[mods]   %s: %s\n", m.name.c_str(), w.c_str());
    if (sGameplay)
        std::fprintf(stderr, "[mods] a gameplay mod is on: this session stays offline (not in seamless co-op)\n");
}

const std::vector<Mod>& in_use() {
    return sInUse;
}

void note_program_changes() {
    for (Mod& m : sInUse)
        for (const std::string& f : m.patches) m.program = m.program || program_mods::changes_program(f);
}

bool gameplay_in_use() {
    return sGameplay;
}

bool from_environment() {
    return sFromEnv;
}

std::vector<fs::path> natives_in_use() {
    std::vector<fs::path> out;
    if (sProfileData)
        for (const mods_profile::Native& n : sProfileData->natives)
            if (n.enabled) out.push_back(n.path);
    return out;
}

fs::path plugins_allowed_file(const fs::path& dataDir) {
    return dataDir / kPluginsAllowed;
}

Consent consent(const fs::path& allowedFile, const std::string& sum, const std::string& name) {
    bool named = false;
    for (const std::string& line : allowed_lines(allowedFile)) {
        std::string s, n;
        if (!allowed_line(line, &s, &n)) continue;
        if (!sum.empty() && s == sum) return Consent::Allowed;
        if (!name.empty() && same_name(n, name)) named = true;
    }
    return named ? Consent::Changed : Consent::NotAllowed;
}

std::vector<Plugin> plugins(const fs::path& dataDir) {
    std::vector<Plugin> out;
    const fs::path list = plugins_allowed_file(dataDir);
    for (const fs::path& n : natives_in_use()) {
        Plugin p;
        p.path = n;
        p.name = utf8(n.filename());
        std::error_code ec;
        p.there = fs::is_regular_file(n, ec);
        if (p.there) p.sum = ui::sha256_file(n);
        if (p.sum.empty()) p.there = false;   // (there, but it can't be read)
        p.consent = p.there ? consent(list, p.sum, p.name) : Consent::NotAllowed;
        const bool handed =
            std::any_of(sPluginPaths.begin(), sPluginPaths.end(), [&](const fs::path& l) { return l == n; });
        if (handed) {   // (the loader's word on it, once it has run: before that, as if loaded)
            std::lock_guard<std::mutex> lk(sPluginResultsMtx);
            if (const auto r = sPluginResults.find(utf8(n)); r != sPluginResults.end()) p.notLoaded = r->second;
        }
        if (utf8(n).find('|') != std::string::npos) p.notLoaded = kPluginBar;   // (apply passed it over)
        p.loaded = handed && p.notLoaded.empty();
        out.push_back(std::move(p));
    }
    return out;
}

std::string allow_plugin(const fs::path& dataDir, const Plugin& plugin) {
    if (!plugin.there || plugin.sum.empty()) return "the file isn't there (" + utf8(plugin.path) + ")";
    const fs::path list = plugins_allowed_file(dataDir);
    std::vector<std::string> kept;
    for (const std::string& line : allowed_lines(list)) {
        std::string s, n;
        if (allowed_line(line, &s, &n) && (s == plugin.sum || same_name(n, plugin.name))) continue;   // (its old line)
        kept.push_back(line);
    }
    if (kept.empty())
        kept.push_back("# The plugins you allowed (docs/143 section 8): \"<SHA-256> <file name>\", a line a file.");
    kept.push_back(plugin.sum + " " + plugin.name);
    return write_allowed(list, kept);
}

std::string disallow_plugin(const fs::path& dataDir, const Plugin& plugin) {
    const fs::path list = plugins_allowed_file(dataDir);
    std::vector<std::string> kept;
    bool found = false;
    for (const std::string& line : allowed_lines(list)) {
        std::string s, n;
        if (allowed_line(line, &s, &n) && !plugin.sum.empty() && s == plugin.sum) {
            found = true;
            continue;
        }
        kept.push_back(line);
    }
    return found ? write_allowed(list, kept) : "";
}

std::string gameplay_names() {
    std::vector<std::string> names;
    for (const Mod& m : sInUse)
        if (m.kind == Kind::Gameplay) names.push_back(m.name);
    if (sPatchesGiven) names.push_back("PS3_PATCHES");
    // The patches that change the program's code: their id is a hash of them, the same on every PC, so two players
    // compare it
    if (const program_mods::Result& p = program_mods::last(); p.code > 0 && !p.id.empty())
        names.push_back("program changes " + p.id);
    for (const std::string& n : sPluginNames) names.push_back("the plugin " + n);
    if (sPluginsGiven) names.push_back("DES_PLUGINS");
    return join(names, ", ");
}

std::string summary() {
    if (sInUse.empty()) return "none";
    std::vector<std::string> parts;
    for (const Mod& m : sInUse)
        parts.push_back(m.name + " (" + kind_word(m) + ", " + std::to_string(m.files) + " files" +
                        (m.patches.empty() ? std::string() : ", " + std::to_string(m.patches.size()) + " patch files") +
                        ")");
    return std::to_string(sInUse.size()) + ": " + join(parts, ", ");
}

std::uint64_t largest_load(std::string* which) {
    const Mod* most = nullptr;
    for (const Mod& m : sInUse)
        if (!most || m.largestLoad > most->largestLoad) most = &m;
    if (!most) return 0;
    if (which) *which = most->name + ": " + most->largestLoadFile;
    return most->largestLoad;
}

}  // namespace ui::mods

// des_ui.h: from the plugin loader (des_plugins.cpp), for the Mods screens' rows.
extern "C" void des_ui_plugin_result(const char* path, const char* why) {
    if (!path) return;
    std::lock_guard<std::mutex> lk(ui::mods::sPluginResultsMtx);
    ui::mods::sPluginResults[path] = why ? why : "";
}

// des_ui.h: for des_vram.cpp, the file loader's heap.
extern "C" unsigned long long des_ui_mods_largest_load(char* which, unsigned n) {
    std::string w;
    const std::uint64_t size = ui::mods::largest_load(&w);
    if (which && n) std::snprintf(which, n, "%s", w.c_str());
    return size;
}

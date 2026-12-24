// The native plugin loader on its own (docs/143 section 8): des_plugins.cpp with Dobby, and the real Allow step
// (ui/src/mods.cpp) in front of it, on made-up game functions. Starts the way the game does: apply() reads a mod
// profile with [[natives]] and sets DES_PLUGINS to the files the player allowed, then des_plugins_init loads them.
//
// Checks: a plugin that isn't allowed is not loaded and one that is, is; its hook fires with the original still
// called; the table's version, size, disc, guest, find, gpr, fpr and on_frame; unhook; a file that isn't a library, a
// library with no des_plugin_init and a plugin whose init fails are not used, and why reaches the Mods screens.
// Prints "PASS name" or "FAIL name: why" a line; exit 1 on a failure.
//
//   plugin_load_check <sample plugin> <probe plugin> <library without des_plugin_init> <game module>
//
// Built on demand: cmake --build <build> --target plugin_load_check_run (host.yml runs it on Linux).
#include "des_region.h"
#include "mods.hpp"
#include "plugin/des_plugin.h"
#include "ps3emu/ppu_lift.h"
#include "sha256.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#define getpid _getpid
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace ui::mods;

extern "C" void des_plugins_init(void);   // des_plugins.cpp
extern "C" void des_plugins_frame(void);

// What des_plugins.cpp takes from the rest of the game: the region, the PS3's memory, the lift's function table.
extern "C" uint8_t g_des_region = 0;
extern "C" uint8_t* vm_base = nullptr;

extern "C" void ps3_setenv(const char* name, const char* value) {   // boot_main.cpp's, for mods.cpp
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value && *value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

namespace {

// The made-up game functions' table (game_module.c's, found by name in main).
std::vector<func_entry> g_table;

int g_passed = 0, g_failed = 0;
std::string g_log;   // the loader writes its lines to stderr: it goes to this file
fs::path g_root;

void report(const char* name, const std::string& problem) {
    if (problem.empty()) {
        ++g_passed;
        std::printf("PASS %s\n", name);
    } else {
        ++g_failed;
        std::printf("FAIL %s: %s\n", name, problem.c_str());
    }
}
std::string expect(bool ok, const std::string& what) { return ok ? std::string() : what; }
std::string join(std::initializer_list<std::string> problems) {
    std::string out;
    for (const std::string& p : problems)
        if (!p.empty()) out += (out.empty() ? "" : "; ") + p;
    return out;
}

std::string read_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
void write(const fs::path& file, const std::string& text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}
std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

// A copy of a plugin with other bytes at its end, so it has its own SHA-256 (the Allow step goes by the sum). An
// ELF or PE file ignores what follows its sections.
void copy_plugin(const fs::path& from, const fs::path& to, const std::string& tag) {
    write(to, read_text(from) + tag);
}

bool logged(const std::string& text) { return read_text(g_log).find(text) != std::string::npos; }

#ifdef _WIN32
// The library as the loader opened it, without opening it: null when it isn't loaded.
void* find_loaded(const fs::path& p) {
    fs::path w = p;
    return GetModuleHandleW(w.make_preferred().c_str());
}
void* symbol(const fs::path& p, const char* name) {
    HMODULE m = static_cast<HMODULE>(find_loaded(p));
    return m ? reinterpret_cast<void*>(GetProcAddress(m, name)) : nullptr;
}
#else
void* find_loaded(const fs::path& p) {   // (RTLD_NOLOAD: only if it is open already)
    void* h = dlopen(p.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (h) dlclose(h);
    return h;
}
void* symbol(const fs::path& p, const char* name) {
    void* h = dlopen(p.c_str(), RTLD_NOW | RTLD_NOLOAD);
    void* s = h ? dlsym(h, name) : nullptr;
    if (h) dlclose(h);
    return s;
}
#endif

// What probe_plugin.c keeps (the same layout).
struct ProbeState {
    uint32_t version, size;
    char disc[16];
    int guest_ok, find_none_ok, bad_hook_rc, hook_rc, on_frame_rc;
    unsigned fired, frames;
};

// The game's function at a PS3 address, found as the loader does (through the table) and called by pointer.
void call_game(uint32_t addr, ppu_context* c) {
    void (*volatile fn)(ppu_context*) = nullptr;
    for (const func_entry& e : g_table)
        if (e.addr == addr) fn = e.func;
    if (!fn) return;
    fn(c);
}

// A fresh data folder with a mod profile in the mods folder: [[natives]] of the given paths, as a profile writes them.
fs::path make_folder(const char* name, const std::vector<std::string>& natives) {
    const fs::path dir = g_root / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    write(dir / "mods" / "A" / "menu" / "m.tpf", "x");
    std::string profile = "profileVersion = \"v1\"\n[[packages]]\npath = 'A'\n";
    for (const std::string& n : natives) profile += "[[natives]]\npath = '" + n + "'\n";
    write(dir / "mods" / "soulbrandt.me3", profile);
    return dir;
}

// A start of the game: apply() reads the profile and sets DES_PLUGINS, then the loader runs.
void start(const fs::path& dir) {
    ps3_setenv("PS3_VFS_MODS", "");
    ps3_setenv("DES_MODS_DIR", "");
    ps3_setenv("PS3_VFS_ROOT", "");
    ps3_setenv("DES_MODS_PROFILE", "");
    ps3_setenv("DES_PLUGINS", "");
    apply(dir);
    des_plugins_init();
}

void check_sample(const fs::path& sample) {
    const fs::path dir = make_folder("sample", {"plugins/sample.so"});
    const fs::path file = dir / "mods" / "plugins" / "sample.so";
    copy_plugin(sample, file, "");

    // Not allowed yet: the profile lists it, the loader never sees it.
    start(dir);
    ppu_context c{};
    c.gpr[3] = 7;
    call_game(0x003DF118, &c);
    std::vector<Plugin> p = plugins(dir);
    report("not allowed: not loaded",
           join({expect(env("DES_PLUGINS").empty(), "DES_PLUGINS " + env("DES_PLUGINS")),
                 expect(!find_loaded(file), "the library was opened"),
                 expect(c.gpr[3] == 1007 && !logged("character sound bank"), "the game function was hooked"),
                 expect(p.size() == 1 && p[0].consent == Consent::NotAllowed && !p[0].loaded, "the Mods screens' row"),
                 expect(logged("not loaded, not allowed yet"), "the log doesn't say why")}));

    // The Allow step, then the next start.
    const std::string allowed = p.size() == 1 ? allow_plugin(dir, p[0]) : "no plugin row";
    start(dir);
    p = plugins(dir);
    const std::string listed = env("DES_PLUGINS");
    std::error_code ec;
    report("allowed: found and loaded",
           join({expect(allowed.empty(), "Allow: " + allowed),
                 expect(!listed.empty() && fs::equivalent(listed, file, ec), "DES_PLUGINS " + listed),
                 expect(find_loaded(file) != nullptr, "the library isn't open"),
                 expect(logged("[plugin] " + listed + ": loaded"), "no 'loaded' line"),
                 expect(logged("[plugin] 1 plugin loaded, for BLUS30443"), "no count line"),
                 expect(p.size() == 1 && p[0].loaded && p[0].notLoaded.empty(), "the Mods screens' row")}));

    // Its hook fires and the original runs after it; its frame call comes through des_plugins_frame.
    c = ppu_context{};
    c.gpr[3] = 7;
    call_game(0x003DF118, &c);
    for (int i = 0; i < 600; i++) des_plugins_frame();
    report("allowed: its hook fires",
           join({expect(logged("[plugin] sample: the game loads character sound bank 7"), "no hook line"),
                 expect(c.gpr[3] == 1007 && c.gpr[5] == 7, "the original didn't run (r3 " + std::to_string(c.gpr[3]) + ")"),
                 expect(logged("[plugin] sample: hooked the sound bank load at 0x003DF118"), "no init line"),
                 expect(logged("[plugin] sample: 600 frames"), "no frame line")}));

    // The same plugin on a disc whose address the table lacks: its init says 1, the loader reports it.
    g_des_region = static_cast<uint8_t>(DesRegion::EU);
    const fs::path eu = make_folder("sample_eu", {"plugins/sample_eu.so"});
    const fs::path eu_file = eu / "mods" / "plugins" / "sample_eu.so";
    copy_plugin(sample, eu_file, "eu");
    write(eu / "plugins_allowed.txt", ui::sha256_file(eu_file) + " sample_eu.so\n");
    start(eu);
    p = plugins(eu);
    g_des_region = static_cast<uint8_t>(DesRegion::US);
    report("init fails: not used, and why",
           join({expect(p.size() == 1 && !p[0].loaded && p[0].notLoaded == "it stopped at its start (1)",
                        "row: " + (p.size() == 1 ? p[0].notLoaded : std::string("none"))),
                 expect(logged("no sound bank load for BLES00932"), "the plugin didn't see the other disc"),
                 expect(logged("its init returned 1, so it is not used"), "no loader line"),
                 expect(logged("[plugin] 0 plugins loaded, for BLES00932"), "no count line")}));
}

void check_probe(const fs::path& probe, const fs::path& noinit) {
    const fs::path dir =
        make_folder("probe", {"plugins/probe.so", "plugins/noinit.so", "plugins/text.so", "plugins/probe_na.so"});
    const fs::path pdir = dir / "mods" / "plugins";
    copy_plugin(probe, pdir / "probe.so", "");
    copy_plugin(noinit, pdir / "noinit.so", "");
    write(pdir / "text.so", "this is not a library");
    copy_plugin(probe, pdir / "probe_na.so", "not allowed");
    std::string list = "# made up\n";
    for (const char* n : {"probe.so", "noinit.so", "text.so"}) list += ui::sha256_file(pdir / n) + " " + n + "\n";
    write(dir / "plugins_allowed.txt", list);
    start(dir);
    const std::vector<Plugin> p = plugins(dir);
    const std::string listed = env("DES_PLUGINS");
    const bool rows = p.size() == 4;
    report("several plugins: only the allowed ones are handed over",
           join({expect(std::count(listed.begin(), listed.end(), '|') == 2, "DES_PLUGINS " + listed),
                 expect(listed.find("probe_na.so") == std::string::npos, "the one not allowed is in the list"),
                 expect(!find_loaded(pdir / "probe_na.so"), "the one not allowed was opened"),
                 expect(rows && p[3].consent == Consent::NotAllowed && !p[3].loaded, "its row")}));
    report("a library without des_plugin_init is not used",
           join({expect(rows && !p[1].loaded && p[1].notLoaded == "it isn't a plugin for this game",
                        "row: " + (rows ? p[1].notLoaded : std::string("none"))),
                 expect(!find_loaded(pdir / "noinit.so"), "it stayed open"),
                 expect(logged("has no des_plugin_init"), "no loader line")}));
    report("a file that isn't a library is not used",
           join({expect(rows && !p[2].loaded && !p[2].notLoaded.empty(), "row: " + (rows ? p[2].notLoaded : std::string("none"))),
                 expect(logged("text.so: can't be loaded"), "no loader line")}));

    // The table, as the plugin saw it.
    auto get = reinterpret_cast<const ProbeState* (*)()>(symbol(pdir / "probe.so", "probe_get"));
    const ProbeState* s = get ? get() : nullptr;
    report("plugin loaded from the mod folder, sees the table",
           join({expect(rows && p[0].loaded && p[0].notLoaded.empty(), "row: " + (rows ? p[0].notLoaded : std::string("none"))),
                 expect(s != nullptr, "no probe_get (the library isn't open, or its exports are hidden)"),
                 expect(s && s->version == DES_PLUGIN_API_VERSION, "version"),
                 expect(s && s->size == sizeof(des_plugin_api), "size"),
                 expect(s && std::strcmp(s->disc, "BLUS30443") == 0, "disc"),
                 expect(s && s->guest_ok, "guest"),
                 expect(s && s->find_none_ok, "find of an unknown address"),
                 expect(s && s->bad_hook_rc == -1, "hook without a target"),
                 expect(s && s->on_frame_rc == 0, "on_frame")}));
    if (!s) return;

    ppu_context c{};
    c.gpr[3] = 21;
    call_game(0x00100000, &c);
    des_plugins_frame();
    report("hook fires: registers, original, frame",
           join({expect(s->hook_rc == 0, "hook rc " + std::to_string(s->hook_rc)),
                 expect(s->fired == 1, "fired " + std::to_string(s->fired)),
                 expect(c.gpr[4] == 42, "gpr write (r4 " + std::to_string(c.gpr[4]) + ")"),
                 expect(c.fpr[1] == 2.5, "fpr write"),
                 expect(c.gpr[3] == 22 && c.gpr[8] == (21 ^ 0xAA), "the original didn't run"),
                 expect(s->frames == 1, "frames " + std::to_string(s->frames))}));

    // Unhook: the original alone again.
    auto unhook = reinterpret_cast<int (*)()>(symbol(pdir / "probe.so", "probe_unhook"));
    const int rc = unhook ? unhook() : -99;
    c = ppu_context{};
    c.gpr[3] = 5;
    call_game(0x00100000, &c);
    report("unhook: the hook no longer fires",
           join({expect(rc == 0, "unhook rc " + std::to_string(rc)),
                 expect(s->fired == 1, "fired " + std::to_string(s->fired)),
                 expect(c.gpr[4] == 0 && c.gpr[3] == 6, "r3 " + std::to_string(c.gpr[3]))}));
}

}  // namespace

extern "C" const void* des_game_function_table(uint64_t* count) {   // des_game_host.cpp's, in the split build
    *count = g_table.size();
    return g_table.data();
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: plugin_load_check <sample plugin> <probe plugin> <library without des_plugin_init> "
                             "<game module>\n");
        return 2;
    }
    std::error_code ec;
    g_root = fs::temp_directory_path(ec) / ("plugin_load_check_" + std::to_string(getpid()));
    fs::remove_all(g_root, ec);
    fs::create_directories(g_root, ec);
    g_log = utf8(g_root / "log.txt");
    std::freopen(g_log.c_str(), "w", stderr);   // (the loader and mods.cpp write their lines to stderr)
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    // The game's functions live in a library of their own, as in the split build (des_game); the table points there.
    const fs::path game = fs::absolute(argv[4]);
    const struct { uint64_t addr; const char* name; } rows[] = {{0x003DF118, "bank_load"}, {0x00100000, "probe_target"}};
    for (const auto& r : rows) {
#ifdef _WIN32
        static HMODULE m = LoadLibraryW(game.c_str());
        void* f = m ? reinterpret_cast<void*>(GetProcAddress(m, r.name)) : nullptr;
#else
        static void* m = dlopen(game.c_str(), RTLD_NOW | RTLD_LOCAL);
        void* f = m ? dlsym(m, r.name) : nullptr;
#endif
        if (!f) {
            std::printf("FAIL game module: %s isn't in %s\n", r.name, game.generic_string().c_str());
            return 1;
        }
        g_table.push_back({r.addr, reinterpret_cast<void (*)(ppu_context*)>(f), r.name});
    }

    static uint8_t memory[0x1000];
    vm_base = memory;
    memory[0x20] = 0xDE; memory[0x21] = 0xAD; memory[0x22] = 0xBE; memory[0x23] = 0xEF;

    check_sample(fs::absolute(argv[1]));
    check_probe(fs::absolute(argv[2]), fs::absolute(argv[3]));

    std::printf("plugin_load_check: %d passed, %d failed\n", g_passed, g_failed);
    if (g_failed) std::printf("--- the log ---\n%s", read_text(g_log).c_str());
    fs::remove_all(g_root, ec);
    return g_failed ? 1 : 0;
}

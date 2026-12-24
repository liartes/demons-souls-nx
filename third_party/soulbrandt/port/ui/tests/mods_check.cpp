// mods.cpp on its own (docs/143): which of a mod's files change how the game plays, where in a mod folder the game's
// files are (laid out flat, in a wrapper folder, or in PS3_GAME\USRDIR), what makes a mod unusable, the order and the
// files two mods share, and the PS3_VFS_MODS that apply() sets from the mods that are on.
//
// Each case runs in made-up folders under the system's temporary folder, removed at the end. Prints one line a case
// and "mods_check: N passed, M failed"; exit 1 on a failure. The same on every platform (CI runs it on Windows and
// Linux, host.yml). Built on demand: cmake --build <build> --target mods_check.
#include "mods.hpp"
#include "mods_check_stubs.hpp"
#include "mods_limits.hpp"
#include "mods_profile.hpp"
#include "mods_state.hpp"
#include "program_mods.hpp"
#include "sha256.hpp"
#include "../../des_areas_file.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace ui::mods;

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len,
                                             int quality);   // stb_image_write.h (stb_impl.cpp)

extern "C" void des_ui_plugin_result(const char* path, const char* why);   // mods.cpp, for the plugin loader

// boot_main.cpp's, for mods.cpp: the process's environment here.
extern "C" void ps3_setenv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value && *value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

namespace {

int g_passed = 0, g_failed = 0;
fs::path g_root;

void write(const fs::path& file, const std::string& text = "x") {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string read_text(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// apply() as at the next start: PS3_VFS_MODS is the last apply's, which apply would take as given by hand (a test
// run's), and not read the profile.
void next_start(const fs::path& dataDir) {
    ps3_setenv("PS3_VFS_MODS", "");
    apply(dataDir);
}

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

// A case: its own folder under the root, made empty first, and no mods in the environment.
void run(const char* name, const std::function<std::string(const fs::path&)>& body) {
    std::error_code ec;
    const fs::path dir = g_root / name;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    ps3_setenv("PS3_VFS_MODS", "");
    ps3_setenv("DES_MODS_DIR", "");
    ps3_setenv("PS3_VFS_ROOT", "");
    ps3_setenv("DES_MODS_PROFILE", "");
    ps3_setenv("DES_PLUGINS", "");
    std::string problem;
    try {
        problem = body(dir);
    } catch (const std::exception& e) {
        problem = std::string("threw: ") + e.what();
    }
    if (problem.empty()) {
        ++g_passed;
        std::printf("ok    %s\n", name);
    } else {
        ++g_failed;
        std::printf("FAIL  %s: %s\n", name, problem.c_str());
    }
}

std::string expect(bool ok, const std::string& what) {
    return ok ? std::string() : what;
}

// A made-up param archive (BND3, as the game's) with one NpcParam.param whose version (16 bits at 0x08) is `version`,
// and with `dcx` packed as a DFLT DCX.
std::string be(std::uint32_t v) {
    return {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
}
std::string npc_archive(int version, bool dcx) {
    std::string param(0x40, '\0');
    param[0x08] = char(version >> 8), param[0x09] = char(version);
    const std::string name = "N:\\DemonsSoul\\data\\Param\\NpcParam.param";
    const std::size_t noff = 0x20 + 0x18, off = (noff + name.size() + 1 + 15) & ~std::size_t(15);
    std::string bnd = std::string("BND3") + std::string(8, '\0') + std::string("\x2E\0\0\0", 4) + be(1) +
                      be(std::uint32_t(noff + name.size() + 1)) + std::string(8, '\0');
    bnd += be(0x40) + be(std::uint32_t(param.size())) + be(std::uint32_t(off)) + be(1) + be(std::uint32_t(noff)) +
           be(std::uint32_t(param.size()));
    bnd += name + '\0';
    bnd.resize(off, '\0');
    bnd += param;
    if (!dcx) return bnd;
    int packed = 0;
    unsigned char* z = stbi_zlib_compress(reinterpret_cast<unsigned char*>(bnd.data()), int(bnd.size()), &packed, 6);
    std::string out = std::string("DCX\0", 4) + std::string(0x14, '\0') + std::string("DCS\0", 4) +
                      be(std::uint32_t(bnd.size())) + be(std::uint32_t(packed)) + std::string("DCP\0DFLT", 8) +
                      std::string(0x18, '\0') + std::string("DCA\0", 4) + be(8);
    out.append(reinterpret_cast<const char*>(z), std::size_t(packed));
    std::free(z);
    return out;
}

std::string all(std::initializer_list<std::string> problems) {
    for (const std::string& p : problems)
        if (!p.empty()) return p;
    return {};
}

}  // namespace

// `mods_check --bench <mods folder>`: how long the start's apply() and two reads of the Mods window's list take with
// that folder (its order file says which are on). Prints the times; changes nothing in the folder.
int bench(const char* modsFolder) {
    using clock = std::chrono::steady_clock;
    const auto ms = [](clock::time_point a) {
        return std::chrono::duration<double, std::milli>(clock::now() - a).count();
    };
    ps3_setenv("DES_MODS_DIR", modsFolder);
    ps3_setenv("PS3_VFS_MODS", "");
    auto t = clock::now();
    game_opens("menu/menu.tpf.dcx");   // (the disc's file list, read once a session, on its own)
    const double disc = ms(t);
    t = clock::now();
    apply(fs::path(modsFolder).parent_path());
    const double start = ms(t);
    const std::size_t on = in_use().size();
    t = clock::now();
    const std::size_t n = scan(from_utf8(modsFolder)).size();
    const double first = ms(t);
    t = clock::now();
    scan(from_utf8(modsFolder));
    const double again = ms(t);
    std::printf("bench: %zu mods, %zu on: disc list %.1f ms, start %.1f ms, Mods window %.1f ms, again %.1f ms\n", n,
                on, disc, start, first, again);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::strcmp(argv[1], "--bench") == 0) return bench(argv[2]);
    std::error_code ec;
    g_root = fs::temp_directory_path(ec) / ("mods_check-" + std::to_string(getpid()));
    fs::remove_all(g_root, ec);
    fs::create_directories(g_root, ec);

    // ---- Look or gameplay, a file at a time ----
    run("kinds", [](const fs::path&) {
        struct Case {
            const char* rel;
            bool gameplay;
        };
        const Case cases[] = {
            {"menu/menu.tpf.dcx", false},
            {"chr/c2400/c2400.tpf", false},          // a texture, even among the characters
            {"other/systex_tex.tpf.dcx", false},
            {"parts/pc_a_1000.partsbnd.dcx", false},
            {"msg/naenglish/menu.msgbnd.dcx", false},
            {"font/naenglish/font.ccm", false},
            {"sfx/frpg_sfxbnd_m01.ffxbnd.dcx", false},
            {"sound/frpg_main.fsb", false},
            {"param/drawparam/m01_drawparam.parambnd.dcx", false},
            {"PARAM/DrawParam/M01.parambnd", false},   // any case
            {"map/m01_00_00_00/m0100b0a01.flver.dcx", false},
            {"map/mapstudio/m01_00_00_00.msb", true},
            {"map/m01_00_00_00/h0100b0a01.hkxbhd", true},
            {"param/gameparam/gameparamna.parambnd.dcx", true},
            {"chr/c0000.anibnd.dcx", true},
            {"script/talk/m01_00_00_00.talkesdbnd", true},
            {"obj/o0100.objbnd", true},
            {"loose.bin", true},                       // beside the game's folders: not known
            {"dds/x.dds", false},
        };
        for (const Case& c : cases)
            if (gameplay_file(c.rel) != c.gameplay)
                return std::string(c.rel) + (c.gameplay ? " should be gameplay" : " should be look only");
        return std::string();
    });

    // ---- Worlds only mods give ----
    run("worlds", [](const fs::path& t) {
        const fs::path usr = t / "A" / "PS3_GAME" / "USRDIR";
        write(usr / "map" / "m09_00_00_00" / "m09_00_00_00.arealoadlist");
        write(usr / "map" / "mapstudio" / "M07_00_00_00.msb");
        write(usr / "map" / "MapStudio" / "m07_01_00_00.msb");          // (not world 7's layout)
        write(usr / "map" / "MapStudio" / "m10_00_00_00.msb");          // (a new world's layout, no load list)
        write(usr / "map" / "m02_00_00_00" / "m02_00_00_00.arealoadlist");  // (a disc world)
        write(usr / "map" / "m11_01_00_00" / "m11_01_00_00.arealoadlist");  // (a block's list, not the world's)
        const Mod m = read(t / "A");
        return all({expect(m.usable(), "problem: " + m.problem),
            expect(m.worlds == std::vector<int>{7, 9}, "worlds " + std::to_string(m.worlds.size()))});
    });

    // ---- Where the game's files are ----
    run("flat", [](const fs::path& t) {
        write(t / "A" / "menu" / "menu.tpf.dcx");
        write(t / "A" / "msg" / "naenglish" / "menu.msgbnd.dcx");
        write(t / "A" / "readme.txt");    // the mod's notes: not its files
        write(t / "A" / "preview.jpg");
        write(t / "A" / "desktop.ini");
        const Mod m = read(t / "A");
        return all({expect(m.usable(), "problem: " + m.problem), expect(m.root == t / "A", "root " + utf8(m.root)),
            expect(m.files == 2, "files " + std::to_string(m.files)), expect(m.kind == Kind::Look, "not look only"),
            expect(m.areas == std::vector<std::string>{"menu", "msg"}, "areas " + join(m.areas, ","))});
    });
    run("wrapper", [](const fs::path& t) {
        write(t / "A" / "Some Mod v1.2" / "parts" / "x.partsbnd.dcx");
        write(t / "A" / "Some Mod v1.2" / "map" / "m01_00_00_00" / "m.flver");
        write(t / "A" / "Install.txt");
        const Mod m = read(t / "A");
        return all({expect(m.usable(), "problem: " + m.problem),
            expect(m.root == t / "A" / "Some Mod v1.2", "root " + utf8(m.root)),
            expect(m.files == 2, "files " + std::to_string(m.files)), expect(m.kind == Kind::Look, "not look only")});
    });
    run("usrdir", [](const fs::path& t) {
        write(t / "A" / "PS3_GAME" / "USRDIR" / "param" / "gameparam" / "gameparamna.parambnd.dcx");
        write(t / "A" / "PS3_GAME" / "USRDIR" / "menu" / "m.tpf");
        const Mod m = read(t / "A");
        return all({expect(m.usable(), "problem: " + m.problem),
            expect(m.root == t / "A" / "PS3_GAME" / "USRDIR", "root " + utf8(m.root)),
            expect(m.kind == Kind::Gameplay, "not gameplay"),
            expect(m.gameplay == std::vector<std::string>{"param/gameparam/gameparamna.parambnd.dcx"},
                "gameplay files " + join(m.gameplay, ","))});
    });
    run("usrdir_any_case", [](const fs::path& t) {
        write(t / "A" / "BLUS30443" / "usrdir" / "sfx" / "x.ffxbnd");
        const Mod m = read(t / "A");
        return all({expect(m.usable(), "problem: " + m.problem),
            expect(m.root == t / "A" / "BLUS30443" / "usrdir", "root " + utf8(m.root))});
    });
    run("deep_with_backup", [](const fs::path& t) {   // (a version's folder, and the game's files to undo it)
        write(t / "A" / "Other Mod 1.0" / "Modded" / "PS3_GAME" / "USRDIR" / "font" / "eu" / "f.tpf.dcx");
        write(t / "A" / "Other Mod 1.0" / "Original" / "PS3_GAME" / "USRDIR" / "font" / "eu" / "f.tpf.dcx");
        write(t / "A" / "Other Mod 1.0" / "Backup files" / "menu" / "m.tpf");
        const Mod m = read(t / "A");
        return all({expect(m.usable(), "problem: " + m.problem),
            expect(m.root == t / "A" / "Other Mod 1.0" / "Modded" / "PS3_GAME" / "USRDIR", "root " + utf8(m.root)),
            expect(m.files == 1, "files " + std::to_string(m.files))});
    });
    // A look mod that keeps the game's own file in a folder of its own, inside the folder with the game's folders (as
    // a published face texture mod does): the game never opens that copy, so it is not a gameplay mod.
    run("copy_inside_root", [](const fs::path& t) {
        write(t / "A" / "Face Mod" / "facegen" / "facegen.fgbnd");
        write(t / "A" / "Face Mod" / "backup" / "facegen" / "facegen.fgbnd");
        write(t / "B" / "Face Mod" / "facegen" / "facegen.fgbnd");
        write(t / "B" / "Face Mod" / "backup" / "facegen" / "facegen.fgbnd");
        const Mod m = read(t / "A");
        Mod b = read(t / "B");
        b.enabled = true;
        Mod a2 = m;
        a2.enabled = true;
        const std::string note = unused_note(m);
        return all({expect(m.usable(), "problem: " + m.problem),
            expect(m.root == t / "A" / "Face Mod", "root " + utf8(m.root)),
            expect(m.kind == Kind::Look, "gameplay: " + join(m.gameplay, ",")),
            expect(m.files == 1 && m.unusedFiles == 1, "files " + std::to_string(m.files) + ", unused " +
                std::to_string(m.unusedFiles)),
            expect(m.unused == std::vector<std::string>{"backup/facegen/facegen.fgbnd"}, "unused " + join(m.unused, ",")),
            expect(m.areas == std::vector<std::string>{"facegen"}, "areas " + join(m.areas, ",")),
            expect(note.find("backup/facegen/facegen.fgbnd") != std::string::npos &&
                       note.find("one of its files") != std::string::npos,
                "note: " + note),
            expect(unused_note(Mod{}).empty(), "a note with nothing unused"),
            // (both have the copy: not a file they share, as the game never opens it)
            expect(conflicts({a2, b}) == std::vector<std::string>{"facegen/facegen.fgbnd: A, B"},
                "conflicts " + join(conflicts({a2, b}), " / "))});
    });
    run("unicode_name", [](const fs::path& t) {
        const fs::path dir = t / from_utf8("Texturas \xc3\xa9picas \xe6\x97\xa5\xe6\x9c\xac");
        write(dir / "menu" / "m.tpf");
        const Mod m = read(dir);
        return all({expect(m.usable(), "problem: " + m.problem),
            expect(m.name == "Texturas \xc3\xa9picas \xe6\x97\xa5\xe6\x9c\xac", "name " + m.name),
            expect(m.files == 1, "files " + std::to_string(m.files))});
    });

    // ---- Mods that can't be used ----
    run("eboot", [](const fs::path& t) {
        write(t / "A" / "EBOOT.BIN");
        write(t / "A" / "menu" / "m.tpf");
        const Mod m = read(t / "A");
        return expect(m.why == Problem::Program && m.problem.find("EBOOT.BIN") != std::string::npos,
            "no EBOOT.BIN problem: " + m.problem);
    });
    // A difference of the program (docs/184 stage 5d): "Fix it" until setup's patch file names it as it is now, then a
    // mod with a patch file; setup's reason when it couldn't, with "Fix it" to try again (a refusal can be
    // temporary); a patch file made from a program that is gone or changed is a leftover, not one of the mod's
    // patch files; one with no rows (the port already does all its changes) doesn't make the mod a gameplay mod
    run("program_difference", [](const fs::path& t) {
        write(t / "A" / "dl" / "mod.xdelta", "made-up difference");
        const Mod before = read(t / "A");
        const std::string sum = ui::sha256_file(t / "A" / "dl" / "mod.xdelta").substr(0, 16);
        write(t / "A" / kEbootProblem, "# made-from: mod.xdelta " + sum + " 0123456789abcdef\r\n# by setup\r\nIt is "
                                       "for another version.\r\n");
        const Mod refused = read(t / "A");
        write(t / "A" / kEbootPatch, "# made-from: mod.xdelta " + sum + " 0123456789abcdef\nVersion: 1.2\n# Nothing "
                                     "left to change: the port already does all of it.\n");
        const Mod empty = read(t / "A");
        write(t / "A" / kEbootPatch, "# made-from: mod.xdelta " + sum + " 0123456789abcdef\nVersion: 1.2\nPPU-x:\n"
                                     "  \"A: program data\":\n    Patch:\n      - [ be32, 0x00010000, 0x60000000 ]\n");
        const Mod after = read(t / "A");
        write(t / "A" / "dl" / "mod.xdelta", "a new version of the difference");
        const Mod changed = read(t / "A");
        write(t / "B" / "menu" / "m.tpf");
        write(t / "B" / kEbootPatch, "# made-from: gone.xdelta 0123456789abcdef 0123456789abcdef\nVersion: 1.2\n");
        const Mod leftover = read(t / "B");
        return all({expect(before.why == Problem::Program && before.fixable() && before.programFile == "dl/mod.xdelta",
                           "before: " + before.problem),
                    expect(refused.why == Problem::Program && refused.fixable() &&
                               refused.programFile == "dl/mod.xdelta" &&
                               refused.problem.find("It is for another version.") != std::string::npos,
                           "refused: " + refused.problem),
                    expect(empty.usable() && empty.patches.size() == 1 && empty.kind == Kind::Look,
                           "empty: " + empty.problem),
                    expect(after.usable() && after.patches.size() == 1 && after.kind == Kind::Gameplay,
                           "after: " + after.problem),
                    expect(changed.why == Problem::Program && changed.fixable() && changed.patches.empty(),
                           "changed: " + changed.problem + " patches " + std::to_string(changed.patches.size())),
                    expect(leftover.usable() && leftover.patches.empty() && leftover.kind == Kind::Look,
                           "leftover: " + leftover.problem + " patches " + std::to_string(leftover.patches.size()))});
    });
    run("two_copies", [](const fs::path& t) {
        write(t / "A" / "v1" / "menu" / "m.tpf");
        write(t / "A" / "v2" / "menu" / "m.tpf");
        const Mod m = read(t / "A");
        return all({expect(m.why == Problem::TwoCopies && m.problem.find("v1") != std::string::npos &&
                            m.problem.find("v2") != std::string::npos,
                        "the copies not named: " + m.problem),
            expect(m.root.empty(), "a root: " + utf8(m.root))});
    });
    run("no_game_files", [](const fs::path& t) {
        write(t / "A" / "textures" / "x.dds");
        const Mod m = read(t / "A");
        return all({expect(m.why == Problem::NoGameFiles && m.loose, "problem: " + m.problem),
            expect(m.root.empty(), "a root: " + utf8(m.root))});
    });
    run("empty_folders", [](const fs::path& t) {
        fs::create_directories(t / "A" / "menu");
        const Mod m = read(t / "A");
        return expect(m.why == Problem::Empty, "problem: " + m.problem);
    });
    run("locked", [](const fs::path& t) {   // (an NPD container, as the game's .sdat files are; a plain one is fine)
        write(t / "A" / "script" / "m01.luabnd.dcx.sdat", std::string("NPD\0\0\0\0\3", 8));
        write(t / "B" / "script" / "m01.luabnd.dcx.sdat", std::string("DCX\0\0\1\0\0", 8));
        // C and D: a whole NPD header (the plaintext's size, 5, big-endian at 0x88) and a plain copy beside it, of
        // that size (C: the runtime gives the game the copy) or another (D: still locked).
        std::string npd(0x90, '\0');
        npd[0] = 'N', npd[1] = 'P', npd[2] = 'D', npd[0x8F] = 5;
        write(t / "C" / "script" / "m01.luabnd.dcx.sdat", npd);
        write(t / "C" / "script" / "m01.luabnd.dcx", std::string("DCX\0a", 5));
        write(t / "D" / "script" / "m01.luabnd.dcx.sdat", npd);
        write(t / "D" / "script" / "m01.luabnd.dcx", std::string("DCX\0ab", 6));
        const Mod a = read(t / "A"), b = read(t / "B"), c = read(t / "C"), d = read(t / "D");
        // E: the game's own locked file, byte for byte (the runtime leaves it to the game, which reads it); F: one
        // byte off, still locked; G: a copy of it under a new name in that folder (the game's file serves it); H: in
        // another folder, still locked (the runtime looks in that folder only).
        write(t / "game" / "PS3_GAME" / "USRDIR" / "script" / "m02.luabnd.dcx.sdat", npd);
        ps3_setenv("PS3_VFS_ROOT", utf8(t / "game").c_str());
        write(t / "E" / "script" / "m02.luabnd.dcx.sdat", npd);
        std::string off = npd;
        off[0x40] = 1;
        write(t / "F" / "script" / "m02.luabnd.dcx.sdat", off);
        write(t / "G" / "script" / "m07.luabnd.dcx.sdat", npd);
        write(t / "H" / "chr" / "m07.luabnd.dcx.sdat", npd);
        const Mod e = read(t / "E"), f = read(t / "F"), g = read(t / "G"), h = read(t / "H");
        ps3_setenv("PS3_VFS_ROOT", "");
        return all({expect(a.why == Problem::Locked && a.problem.find("locked") != std::string::npos,
                        "A: " + a.problem),
            expect(a.locked == std::vector<std::string>{"script/m01.luabnd.dcx.sdat"}, "A locked " + join(a.locked, ",")),
            expect(b.usable() && b.locked.empty(), "B: " + b.problem),
            expect(c.usable() && c.locked.empty(), "C: " + c.problem),
            expect(d.why == Problem::Locked, "D: " + d.problem),
            expect(e.usable() && e.locked.empty(), "E: " + e.problem),
            expect(f.why == Problem::Locked, "F: " + f.problem),
            expect(g.usable() && g.locked.empty(), "G: " + g.problem),
            expect(h.why == Problem::Locked, "H: " + h.problem)});
    });

    // ---- What may go wrong once it's on (Mod::warnings: it can still be turned on) ----
    run("npc_param_version", [](const fs::path& t) {   // (the game stops on 2 or less: docs/185 8.10)
        write(t / "A" / "param" / "gameparam" / "gameparam.parambnd", npc_archive(2, false));
        write(t / "B" / "param" / "gameparam" / "gameparam.parambnd.dcx", npc_archive(3, true));
        write(t / "C" / "param" / "gameparam" / "gameparam.parambnd.dcx", npc_archive(1, true));
        write(t / "D" / "param" / "gameparam" / "gameparam.parambnd.dcx", "DCX\0 not really");   // (unreadable: no word)
        const Mod a = read(t / "A"), b = read(t / "B"), c = read(t / "C"), d = read(t / "D");
        return all({expect(a.usable() && a.warnings.size() == 1 && a.warnings[0].find("version 2") != std::string::npos &&
                               a.warnings[0].find("param/gameparam/gameparam.parambnd") != std::string::npos,
                        "A: " + warning_note(a)),
            expect(b.usable() && b.warnings.empty(), "B: " + warning_note(b)),
            expect(c.usable() && c.warnings.size() == 1 && c.warnings[0].find("version 1") != std::string::npos,
                "C: " + warning_note(c)),
            expect(d.usable() && d.warnings.empty(), "D: " + warning_note(d))});
    });
    run("load_list_lines", [](const fs::path& t) {   // (63 characters at most: the load-list code's buffer)
        const std::string ok63 = "map:/MapStudio/" + std::string(44, 'a') + ".msb";   // 63
        const std::string long64 = "map:/MapStudio/" + std::string(45, 'a') + ".msb";  // 64
        // 63 characters in more bytes (each "\xC3\xA9" one character): fine
        std::string wide = "map:/MapStudio/";
        for (int i = 0; i < 22; i++) wide += "\xC3\xA9";
        wide += std::string(22, 'a') + ".msb";
        const fs::path list = fs::path("map") / "m01_00_00_00" / "m01_00_00_00.arealoadlist";
        write(t / "A" / list, ok63 + "\r\n" + wide + "\r\n\r\n");
        write(t / "B" / list, "map:/MapStudio/m01_00_00_00.msb\r\n" + long64 + "\r\n");
        write(t / "C" / list, long64 + "\r\n" + ok63 + "\r\n" + long64 + "x\r\n");
        const Mod a = read(t / "A"), b = read(t / "B"), c = read(t / "C");
        return all({expect(a.usable() && a.warnings.empty(), "A: " + warning_note(a)),
            expect(b.usable() && b.warnings.size() == 1 && b.warnings[0].find("line 2, 64 characters") != std::string::npos,
                "B: " + warning_note(b)),
            expect(c.warnings.size() == 1 && c.warnings[0].find("2 files") != std::string::npos &&
                       c.warnings[0].find("the first on line 1, the longest 65") != std::string::npos,
                "C: " + warning_note(c))});
    });

    run("problem_words", [](const fs::path&) {
        std::string bad;
        for (Problem p : {Problem::Name, Problem::TwoCopies, Problem::NoGameFiles, Problem::NotInPlace, Problem::Program,
                 Problem::TooManyFiles, Problem::Empty, Problem::Locked})
            if (!*problem_label(p) || !*problem_advice(p)) bad += std::to_string(int(p)) + " ";
        return all({expect(bad.empty(), "no label or advice: " + bad),
            expect(!*problem_label(Problem::None) && Mod{}.usable(), "a new Mod is not usable"),
            expect(std::string(problem_label(Problem::Program)) == "Changed program file",
                   "the EBOOT.BIN refusal's label")});
    });

    // ---- Loose files: where the game's own files say they go ----
    const auto game = [](const fs::path& t) {
        const fs::path usr = t / "game" / "PS3_GAME" / "USRDIR";
        write(usr / "chr" / "c0000" / "c0000.anibnd.dcx");
        write(usr / "map" / "mapstudio" / "m01_00_00_00.msb");
        write(usr / "param" / "drawparam" / "a01_drawparam.parambnd.dcx");
        write(usr / "font" / "dsfont24.tpf.dcx");
        write(usr / "font" / "na_english" / "dsfont24.tpf.dcx");
        ps3_setenv("PS3_VFS_ROOT", utf8(t / "game").c_str());
    };
    run("plan_loose", [&game](const fs::path& t) {
        game(t);
        write(t / "A" / "Wrap 1.0" / "c0000.anibnd.dcx");
        write(t / "A" / "Wrap 1.0" / "readme.txt");
        write(t / "B" / "mapstudio" / "m01_00_00_00.msb");
        write(t / "C" / "Fix" / "a01_drawparam.parambnd.dcx");
        Mod a = read(t / "A"), b = read(t / "B"), c = read(t / "C");
        plan(a);
        plan(b);
        plan(c);
        const auto one = [](const Mod& m, const char* from, const char* to) {
            return m.moves.size() == 1 && m.moves[0].from == from && m.moves[0].to == to;
        };
        return all({expect(a.loose && a.why == Problem::NotInPlace &&
                               one(a, "Wrap 1.0/c0000.anibnd.dcx", "chr/c0000/c0000.anibnd.dcx"),
                        "A: " + a.problem),
            expect(one(b, "mapstudio/m01_00_00_00.msb", "map/mapstudio/m01_00_00_00.msb"), "B: " + b.problem),
            expect(one(c, "Fix/a01_drawparam.parambnd.dcx", "param/drawparam/a01_drawparam.parambnd.dcx"), "C: " + c.problem)});
    });
    run("plan_unclear", [&game](const fs::path& t) {
        game(t);
        write(t / "A" / "dsfont24.tpf.dcx");                    // font/ or font/na_english/
        write(t / "B" / "na_english" / "dsfont24.tpf.dcx");     // its folder says which
        write(t / "C" / "unknown.bin");
        Mod a = read(t / "A"), b = read(t / "B"), c = read(t / "C");
        plan(a);
        plan(b);
        plan(c);
        Mod d = read(t / "C");
        ps3_setenv("PS3_VFS_ROOT", "");
        plan(d);   // (no game folder known)
        return all({expect(a.moves.empty() && a.why == Problem::NoGameFiles &&
                               a.problem.find("more than one place") != std::string::npos,
                        "A: " + a.problem),
            expect(b.moves.size() == 1 && b.why == Problem::NotInPlace &&
                       b.moves[0].to == "font/na_english/dsfont24.tpf.dcx",
                "B: " + b.problem),
            expect(c.moves.empty() && c.problem.find("not one of the game's files") != std::string::npos, "C: " + c.problem),
            expect(d.moves.empty() && d.why == Problem::NoGameFiles && d.problem.find("Nothing in it") == 0,
                "D: " + d.problem)});
    });
    run("place", [&game](const fs::path& t) {
        game(t);
        write(t / "A" / "Wrap 1.0" / "c0000.anibnd.dcx");
        write(t / "A" / "Wrap 1.0" / "readme.txt");
        write(t / "B" / "mapstudio" / "m01_00_00_00.msb");
        Mod a = read(t / "A"), b = read(t / "B");
        plan(a);
        plan(b);
        const std::string ea = place(a), eb = place(b);
        const Mod a2 = read(t / "A"), b2 = read(t / "B");
        return all({expect(ea.empty() && eb.empty(), "place: " + ea + " / " + eb),
            expect(fs::exists(t / "A" / "chr" / "c0000" / "c0000.anibnd.dcx"), "A's file not moved"),
            expect(fs::exists(t / "A" / "Wrap 1.0" / "readme.txt"), "A's notes went"),
            expect(!fs::exists(t / "B" / "mapstudio"), "B's emptied folder stayed"),
            expect(a2.usable() && a2.root == t / "A" && a2.kind == Kind::Gameplay && a2.files == 1,
                "A after: " + a2.problem + ", " + std::to_string(a2.files) + " files"),
            expect(b2.usable() && b2.files == 1, "B after: " + b2.problem)});
    });
    run("patch_with_loose_files", [&game](const fs::path& t) {   // (docs/143 section 4c: its loose files are kept)
        game(t);
        write(t / "L" / "patch.yml", "Version: 1.2\n");
        write(t / "L" / "Fix" / "c0000.anibnd.dcx");
        Mod l = read(t / "L");
        const bool loose = !l.usable() && l.loose && l.patches.size() == 1 && l.kind == Kind::Gameplay;
        plan(l);
        const bool planned = l.why == Problem::NotInPlace && l.moves.size() == 1 &&
                             l.moves[0].to == "chr/c0000/c0000.anibnd.dcx";
        const std::string e = place(l);
        const Mod l2 = read(t / "L");
        return all({expect(loose, "not loose: " + l.problem),
            expect(planned, "plan: " + l.problem + ", " + std::to_string(l.moves.size()) + " moves"),
            expect(e.empty() && fs::exists(t / "L" / "patch.yml"), "place: " + e),
            expect(l2.usable() && l2.root == t / "L" && l2.files == 1 && l2.patches.size() == 1,
                "after: " + l2.problem + ", " + std::to_string(l2.files) + " files, " +
                    std::to_string(l2.patches.size()) + " patch files")});
    });
    run("plan_two_to_one", [&game](const fs::path& t) {   // (a copy kept beside the mod's own file, any folder name)
        game(t);
        write(t / "game" / "PS3_GAME" / "USRDIR" / "facegen" / "facegen.fgbnd");
        write(t / "A" / "facegen.fgbnd");
        write(t / "A" / "Keep" / "facegen.fgbnd");
        Mod a = read(t / "A");
        plan(a);
        const auto has = [&a](const char* s) { return a.problem.find(s) != std::string::npos; };
        return expect(a.moves.empty() && a.why == Problem::NoGameFiles &&
                          has("two of its files go to facegen/facegen.fgbnd (") && has("Keep/facegen.fgbnd") &&
                          has("copy of the game's own file"),
            "A: " + a.problem);
    });

    // ---- Files the game never opens: its own files decide, not folder names ----
    run("game_decides", [&game](const fs::path& t) {
        game(t);
        const fs::path usr = t / "game" / "PS3_GAME" / "USRDIR";
        write(usr / "param" / "gameparam" / "gameparamna.parambnd.dcx");
        write(usr / "facegen" / "facegen.fgbnd");
        write(t / "A" / "facegen" / "facegen.fgbnd");
        write(t / "A" / "Untouched" / "param" / "gameparam" / "gameparamna.parambnd.dcx");   // (no such top folder)
        write(t / "A" / "param" / "gameparam" / "gameparamna.parambnd.dcx.bak");   // (no game file ends in .bak)
        write(t / "B" / "param" / "gameparam" / "gameparamna.parambnd.dcx");   // the game's own path
        write(t / "C" / "param" / "gameparam" / "gameparamna.parambnd");   // a new path, but named as the game's are
        fs::create_directories(t / "D" / "menu");
        write(t / "D" / "Old" / "param" / "x.parambnd.dcx");
        write(t / "E" / "data.bin");   // (beside the game's folders: not known, as before)
        write(t / "E" / "facegen" / "facegen.fgbnd");
        const Mod a = read(t / "A"), b = read(t / "B"), c = read(t / "C"), d = read(t / "D"), e = read(t / "E");
        const bool knownNo = !game_opens("Untouched/param/x.parambnd.dcx") && !game_opens("param/x.parambnd.dcx.bak");
        const bool knownYes = game_opens("param/gameparam/gameparamna.parambnd.dcx") && game_opens("data.json") &&
                              game_opens("script/new.parambnd");
        ps3_setenv("PS3_VFS_ROOT", "");   // (no game folder known: only the folders at the top decide)
        const bool unknown = game_opens("param/x.parambnd.dcx.bak") && !game_opens("backup/facegen/facegen.fgbnd") &&
                             game_opens("testdata/x.bin");
        return all({expect(a.usable() && a.kind == Kind::Look && a.files == 1 && a.unusedFiles == 2,
                        "A: " + a.problem + ", gameplay " + join(a.gameplay, ",") + ", unused " + join(a.unused, ",")),
            expect(b.kind == Kind::Gameplay && b.unusedFiles == 0, "B not gameplay"),
            expect(c.kind == Kind::Gameplay && c.unusedFiles == 0, "C not gameplay"),
            expect(d.why == Problem::NoGameFiles && d.problem.find("never opens") != std::string::npos &&
                       d.problem.find("Old/param/x.parambnd.dcx") != std::string::npos,
                "D: " + d.problem),
            expect(e.kind == Kind::Gameplay && e.gameplay == std::vector<std::string>{"data.bin"},
                "E: " + join(e.gameplay, ",")),
            expect(knownNo && knownYes, "game_opens with the game's files"),
            expect(unknown, "game_opens without them")});
    });
#ifndef _WIN32
    run("bar_in_name", [](const fs::path& t) {   // (Windows names can't have one)
        write(t / "A|B" / "menu" / "m.tpf");
        const Mod m = read(t / "A|B");
        return expect(m.why == Problem::Name && m.problem.find('|') != std::string::npos, "no problem with the '|': " + m.problem);
    });
#endif

    // ---- The mods folder ----
    run("scan_order", [](const fs::path& t) {
        write(t / "mods" / "b mod" / "menu" / "m.tpf");
        write(t / "mods" / "a mod" / "param" / "p.parambnd");
        write(t / "mods" / "notes.txt");   // (a file, not a mod)
        const std::vector<Mod> all_ = scan(t / "mods", "b mod|gone");
        return all({expect(all_.size() == 2, std::to_string(all_.size()) + " mods"),
            expect(all_.size() == 2 && all_[0].name == "a mod" && all_[1].name == "b mod", "not A to Z"),
            expect(all_.size() == 2 && !all_[0].enabled && all_[1].enabled, "enabled marks wrong")});
    });
    run("scan_missing_folder", [](const fs::path& t) {
        return all({expect(scan(t / "nothing", "x").empty(), "mods from nowhere"), expect(scan({}, "x").empty(), "mods from \"\"")});
    });
    run("folder", [](const fs::path& t) {
        const std::string a = utf8(folder(t)), b = utf8(t / "mods");
        ps3_setenv("DES_MODS_DIR", utf8(t / "elsewhere").c_str());
        const std::string c = utf8(folder(t));
        ps3_setenv("DES_MODS_DIR", "");
        return all({expect(a == b, "folder " + a), expect(c == utf8(t / "elsewhere"), "DES_MODS_DIR ignored: " + c),
            expect(folder({}).empty(), "a folder without a data folder")});
    });
    run("conflicts", [](const fs::path& t) {
        write(t / "mods" / "A" / "menu" / "same.tpf");
        write(t / "mods" / "A" / "menu" / "a_only.tpf");
        write(t / "mods" / "B" / "Menu" / "Same.tpf");   // the same file, another case
        write(t / "mods" / "B" / "readme.txt");
        write(t / "mods" / "A" / "readme.txt");          // (notes beside the folders: not a conflict)
        write(t / "mods" / "C" / "menu" / "same.tpf");
        write(t / "mods" / "C" / "menu" / "a_only.tpf");
        const std::vector<Mod> all_ = scan(t / "mods", "");
        const std::vector<std::string> c = conflicts({all_[0], all_[1]});
        const std::vector<Overlap> o = overlaps(all_);   // B and C: covered by A (C's 2 files, B's 1)
        return all({expect(c == std::vector<std::string>{"menu/same.tpf: A, B"}, "conflicts: " + join(c, " / ")),
            expect(o.size() == 2 && o[0].covered == "B" && o[0].by == "A" && o[0].files == 1 && o[1].covered == "C" &&
                       o[1].by == "A" && o[1].files == 2,
                "overlaps: " + std::to_string(o.size()))});
    });

    // ---- The order file ----
    run("order_file", [](const fs::path& t) {
        write(t / "mods" / "a" / "menu" / "m.tpf");
        write(t / "mods" / "b" / "menu" / "m.tpf");
        write(t / "mods" / "c" / "menu" / "m.tpf");
        // (a byte order mark and CRLF, as Notepad may save it; a comment, a line it does not know, a mod named twice,
        // one with no folder)
        write(t / "mods" / kOrderFile,
              "\xEF\xBB\xBFon c\r\n# a note\r\nlater a\r\noff a\r\non a\r\non gone\r\n\r\nON  name with  spaces\r\n");
        write(t / "mods" / "name with  spaces" / "menu" / "m.tpf");
        bool found = false;
        const std::vector<Entry> e = read_order(t / "mods", &found);
        const std::vector<Mod> all_ = scan(t / "mods");
        std::vector<std::string> got;
        for (const Mod& m : all_) got.push_back(m.name + (m.enabled ? "+" : "-"));
        return all({expect(found, "no file found"),
            // (the name as written, after one space: the folder is found without the extra one, order_case)
            expect(e.size() == 4 && e[0].name == "c" && e[0].on && e[1].name == "a" && !e[1].on && e[2].name == "gone" &&
                       e[3].name == " name with  spaces" && e[3].on,
                std::to_string(e.size()) + " entries"),
            // the file's order (its folders), then the rest A to Z, off
            expect(join(got, " ") == "c+ a- name with  spaces+ b-", "scan: " + join(got, " "))});
    });
    run("order_write", [](const fs::path& t) {
        bool found = true;
        const bool none = read_order(t / "mods", &found).empty() && !found;
        const bool w1 = write_order(t / "mods", {{"x", true}, {"y", false}});
        const bool w2 = write_order(t / "mods", {{"y", true}, {"x", false}});   // (over the first)
        const std::vector<Entry> e = read_order(t / "mods");
        std::error_code ec;
        const bool leftover = fs::exists(t / "mods" / (std::string(kOrderFile) + ".new"), ec);
        return all({expect(none, "an order file from nowhere"), expect(w1 && w2, "not written"),
            expect(e.size() == 2 && e[0].name == "y" && e[0].on && e[1].name == "x" && !e[1].on, "read back wrong"),
            expect(!leftover, "the temporary file stayed"),
            expect(!write_order({}, {{"x", true}}), "written without a folder")});
    });
    run("order_adopt_setting", [](const fs::path& t) {
        write(t / "mods" / "b" / "menu" / "m.tpf");
        write(t / "mods" / "a" / "menu" / "m.tpf");
        const bool first = adopt_setting(t / "mods", "b|gone");
        const std::vector<Entry> e = read_order(t / "mods");
        const bool again = adopt_setting(t / "mods", "a");   // (the file is there: left as it is)
        const std::vector<Entry> e2 = read_order(t / "mods");
        const bool nowhere = adopt_setting(t / "nothing", "a");
        return all({expect(first, "not adopted"),
            expect(e.size() == 2 && e[0].name == "a" && !e[0].on && e[1].name == "b" && e[1].on, "adopted wrong"),
            expect(!again && e2.size() == 2 && e2[1].on && !e2[0].on, "adopted twice"),
            expect(!nowhere, "adopted without a mods folder")});
    });

    // ---- At start ----
    run("apply_order_file", [](const fs::path& t) {
        write(t / "mods" / "A" / "menu" / "m.tpf");
        write(t / "mods" / "B" / "menu" / "m.tpf");
        write(t / "mods" / "C" / "menu" / "m.tpf");
        write_order(t / "mods", {{"B", true}, {"C", false}, {"A", true}});
        apply(t);   // (no DES_MODS given: the file says)
        const std::string want = utf8(t / "mods" / "B") + "|" + utf8(t / "mods" / "A");
        return all({expect(env("PS3_VFS_MODS") == want, "PS3_VFS_MODS " + env("PS3_VFS_MODS")),
            expect(summary() == "2: B (look, 1 files), A (look, 1 files)", summary())});
    });
    run("apply_on", [](const fs::path& t) {
        write(t / "mods" / "B gameplay" / "param" / "gameparam" / "g.parambnd.dcx");
        write(t / "mods" / "A look" / "x" / "PS3_GAME" / "USRDIR" / "menu" / "m.tpf");
        write(t / "mods" / "C off" / "menu" / "m.tpf");
        apply(t, "B gameplay|A look|Gone");
        const std::string want = utf8(t / "mods" / "A look" / "x" / "PS3_GAME" / "USRDIR") + "|" +
                                 utf8(t / "mods" / "B gameplay");
        return all({expect(env("PS3_VFS_MODS") == want, "PS3_VFS_MODS " + env("PS3_VFS_MODS")),
            expect(in_use().size() == 2, std::to_string(in_use().size()) + " in use"),
            expect(gameplay_in_use(), "no gameplay mod"), expect(gameplay_names() == "B gameplay", gameplay_names()),
            expect(!from_environment(), "from the environment"),
            expect(summary() == "2: A look (look, 1 files), B gameplay (gameplay, 1 files)", summary())});
    });
    run("apply_look_only", [](const fs::path& t) {
        write(t / "mods" / "A" / "menu" / "m.tpf");
        write(t / "mods" / "B" / "param" / "p.parambnd");   // a gameplay mod, but off
        apply(t, "A");
        return all({expect(!gameplay_in_use(), "gameplay"), expect(in_use().size() == 1, "in use")});
    });
    run("apply_unusable_left_out", [](const fs::path& t) {
        write(t / "mods" / "A" / "EBOOT.BIN");
        write(t / "mods" / "A" / "param" / "p.parambnd");
        apply(t, "A");
        return all({expect(env("PS3_VFS_MODS").empty(), "PS3_VFS_MODS " + env("PS3_VFS_MODS")),
            expect(in_use().empty(), "in use"), expect(!gameplay_in_use(), "gameplay"),
            expect(summary() == "none", summary())});
    });
    run("apply_none", [](const fs::path& t) {
        write(t / "mods" / "A" / "menu" / "m.tpf");
        apply(t, "");
        apply({}, "A");   // (no data folder: no mods folder)
        return all({expect(env("PS3_VFS_MODS").empty(), "PS3_VFS_MODS " + env("PS3_VFS_MODS")),
            expect(in_use().empty(), "in use")});
    });
    run("apply_from_environment", [](const fs::path& t) {
        write(t / "x" / "param" / "p.parambnd");
        write(t / "mods" / "A" / "menu" / "m.tpf");
        ps3_setenv("PS3_VFS_MODS", utf8(t / "x").c_str());
        apply(t, "A");   // (DES_MODS is not read then)
        return all({expect(from_environment(), "not from the environment"),
            expect(env("PS3_VFS_MODS") == utf8(t / "x"), "PS3_VFS_MODS changed: " + env("PS3_VFS_MODS")),
            expect(in_use().size() == 1 && in_use()[0].name == "x", "in use"),
            expect(gameplay_in_use(), "not gameplay")});
    });

    // ---- Patch files for the program (docs/143 section 4c) ----
    run("patch_names", [](const fs::path&) {
        return all({expect(patch_file("patch.yml") && patch_file("PATCH.YML") && patch_file("imported_patch.yml") &&
                               patch_file("BLUS30443_patch.yml"),
                           "a patch file's name not known"),
            expect(!patch_file("patch.yaml") && !patch_file("patch.yml.bak") && !patch_file("mypatch.yml") &&
                       !patch_file("x/patch.yml"),
                "another name taken for a patch file")});
    });
    run("patch_only", [](const fs::path& t) {
        write(t / "P" / "patch.yml", "Version: 1.2\n");
        write(t / "P" / "readme.txt");
        const Mod m = read(t / "P");
        return all({expect(m.usable(), "not usable: " + m.problem), expect(m.kind == Kind::Gameplay, "not gameplay"),
            expect(m.patches.size() == 1 && m.patches[0] == utf8(t / "P" / "patch.yml"), "patches"),
            expect(m.gameplay.size() == 1 && m.gameplay[0] == "patch.yml", "gameplay list"),
            expect(m.root.empty() && !m.loose, "root or loose")});
    });
    run("patch_beside_game_folders", [](const fs::path& t) {
        write(t / "Q" / "PS3_GAME" / "USRDIR" / "menu" / "m.tpf");
        write(t / "Q" / "PS3_GAME" / "USRDIR" / "patch.yml");
        write(t / "Q" / "BLUS30443_patch.yml");
        const Mod m = read(t / "Q");
        return all({expect(m.usable(), "not usable: " + m.problem), expect(m.kind == Kind::Gameplay, "not gameplay"),
            expect(m.patches.size() == 2, "patches: " + std::to_string(m.patches.size())),
            expect(m.files == 1 && m.unusedFiles == 0, "the patch file counted as a game file")});
    });
    run("patch_files_sorted", [](const fs::path& t) {   // (a folder's listing has no set order on Linux)
        const fs::path usr = t / "S" / "PS3_GAME" / "USRDIR";
        write(usr / "menu" / "m.tpf");
        for (const char* name : {"c_patch.yml", "a_patch.yml", "patch.yml", "b_patch.yml"}) write(usr / name);
        const Mod m = read(t / "S");
        std::vector<std::string> want;
        for (const char* name : {"a_patch.yml", "b_patch.yml", "c_patch.yml", "patch.yml"}) want.push_back(utf8(usr / name));
        return expect(m.patches == want, "patches: " + join(m.patches, ", "));
    });
    run("apply_patches", [](const fs::path& t) {
        ps3_setenv("PS3_PATCHES", "");
        write(t / "mods" / "P" / "patch.yml");
        write(t / "mods" / "Q" / "menu" / "m.tpf");
        write(t / "mods" / "Q" / "imported_patch.yml");
        apply(t, "P|Q");
        const std::string patches = env("PS3_PATCHES"), roots = env("PS3_VFS_MODS");
        const bool used = in_use().size() == 2 && gameplay_in_use();
        apply(t, "Q");   // (a second apply: the first one's files go)
        const std::string again = env("PS3_PATCHES");
        ps3_setenv("PS3_PATCHES", "");
        // (P is the higher mod: its file last, as the runtime applies them in order and a later file wins)
        return all({expect(used, "in use, or not gameplay"),
            expect(patches == utf8(t / "mods" / "Q" / "imported_patch.yml") + "|" + utf8(t / "mods" / "P" / "patch.yml"),
                "PS3_PATCHES " + patches),
            expect(roots == utf8(t / "mods" / "Q"), "PS3_VFS_MODS " + roots),
            expect(again == utf8(t / "mods" / "Q" / "imported_patch.yml"), "PS3_PATCHES again " + again)});
    });
    run("apply_patches_given", [](const fs::path& t) {
        ps3_setenv("PS3_PATCHES", "given.yml");
        write(t / "mods" / "P" / "patch.yml");
        apply(t, "P");
        const std::string patches = env("PS3_PATCHES");
        const bool gameplay = gameplay_in_use();
        apply(t / "nothing");   // (no mods at all: given by hand, still a gameplay mod's rule)
        const bool alone = gameplay_in_use() && gameplay_names() == "PS3_PATCHES";
        ps3_setenv("PS3_PATCHES", "");
        apply(t / "nothing");
        return all({expect(patches == "given.yml", "PS3_PATCHES " + patches), expect(gameplay, "not gameplay"),
            expect(alone, "given alone: " + gameplay_names()), expect(!gameplay_in_use(), "gameplay after")});
    });

    // ---- A mod profile (mods_profile.hpp, docs/143 section 2c) ----
    run("profile_parse", [](const fs::path& t) {
        namespace mp = ui::mods_profile;
        write(t / "A" / "x");
        write(t / "sub" / "B" / "x");
        write(t / "C" / "x");
        const mp::Profile p = mp::parse(R"(# a profile a mod manager wrote
profileVersion = "v1"
savefile = "x.sl2"
[[supports]]
game = "DemonsSouls"
since = "0.2.1"

[[packages]]
id = "a"
path = 'A'
[[packages]]
id = "b"
path = "sub/B"   # (a basic string)
enabled = false
load_after = [ { id = "a", optional = false },
               { id = "c", optional = false }, ]
[[packages]]
id = "c"
path = 'C'
load_before = [{ id = "a", optional = false }, { id = "gone", optional = true }]
[[packages]]
id = "x"
path = 'Not there'

[[natives]]
path = 'n/plugin.dll'
[[natives]]
path = 'n/off.dll'
enabled = false
)", t);
        // me3's load order: c (before a), a, b (after both); the port's is that reversed. x isn't there.
        const bool order = p.packages.size() == 3 && p.packages[0].id == "b" && p.packages[1].id == "a" &&
                           p.packages[2].id == "c";
        return all({expect(p.problem.empty(), "problem: " + p.problem), expect(order, "order wrong"),
            expect(order && p.packages[1].path == t / "A", "a's path " + (order ? utf8(p.packages[1].path) : "")),
            expect(order && p.packages[0].path == t / "sub/B" && !p.packages[0].enabled, "b's path or enabled"),
            expect(order && p.packages[2].enabled && p.packages[2].named, "c not on, or not named"),
            expect(p.missing.size() == 1 && p.missing[0].id == "x", "x not passed over"),
            expect(p.natives.size() == 2 && p.natives[0].enabled && !p.natives[1].enabled &&
                       p.natives[0].path == t / "n/plugin.dll", "natives"),
            expect(p.notes.size() == 1 && p.notes[0].find("savefile") == 0, "notes")});
    });
    run("profile_me3_order", [](const fs::path& t) {
        // me3's own tests (crates/mod-protocol/src/dependency.rs), and other cases worked through its sort.
        namespace mp = ui::mods_profile;
        for (const char* d : {"pkg1", "pkg2", "pkg3", "pkg4", "pkg5", "A", "B", "C", "D"}) write(t / d / "x");
        auto order = [&](const std::string& body) {
            const mp::Profile p = mp::parse("profileVersion = \"v1\"\n" + body, t);
            if (!p.problem.empty()) return "problem: " + p.problem;
            std::string s;
            for (const mp::Package& pkg : p.packages) s += (s.empty() ? "" : ",") + pkg.id;
            return s;   // (the port's order: me3's reversed)
        };
        auto pkg = [](const char* id, const char* extra = "") {
            return std::string("[[packages]]\nid = \"") + id + "\"\npath = '" + id + "'\n" + extra;
        };
        const char* after2 = "load_after = [{ id = \"pkg2\", optional = false }]\n";
        const std::string beforeAfter =
            order(pkg("pkg1", after2) + pkg("pkg2") +
                  pkg("pkg3", "load_after = [{ id = \"pkg2\", optional = false }]\n"
                              "load_before = [{ id = \"pkg1\", optional = false }]\n"));
        const std::string loadsAfter = order(pkg("pkg1", after2) + pkg("pkg2") + pkg("pkg3"));
        const char* before2 = "load_before = [{ id = \"pkg2\", optional = false }]\n";
        const std::string keepsOrder =
            order(pkg("pkg1") + pkg("pkg2") + pkg("pkg3", before2) + pkg("pkg4", before2) + pkg("pkg5"));
        const std::string afterFirst =
            order(pkg("A") + pkg("B") + pkg("C", "load_after = [{ id = \"A\", optional = false }]\n"));
        const std::string beforeFirst = order(pkg("A") + pkg("B") + pkg("C") +
                                              pkg("D", "load_before = [{ id = \"A\", optional = false }]\n"));
        const std::string twoChains = order(pkg("A", "load_after = [{ id = \"B\", optional = false }]\n") + pkg("B") +
                                            pkg("C", "load_after = [{ id = \"D\", optional = false }]\n") + pkg("D"));
        const mp::Profile same = mp::parse("profileVersion = \"v1\"\n[[packages]]\nid = \"x\"\npath = 'A'\n"
                                           "[[packages]]\nid = \"x\"\npath = 'B'\n", t);
        return all({expect(beforeAfter == "pkg1,pkg3,pkg2", "before and after: " + beforeAfter),
            expect(loadsAfter == "pkg3,pkg1,pkg2", "loads after: " + loadsAfter),
            expect(keepsOrder == "pkg5,pkg2,pkg4,pkg3,pkg1", "keeps the order: " + keepsOrder),
            expect(afterFirst == "B,C,A", "C after A: " + afterFirst),
            expect(beforeFirst == "C,B,A,D", "D before A: " + beforeFirst),
            expect(twoChains == "C,D,A,B", "two chains: " + twoChains),
            expect(same.problem.empty() && same.packages.size() == 1 && same.packages[0].path == t / "B",
                   "the same id twice: the later package in the first one's place")});
    });
    run("profile_toml_forms", [](const fs::path& t) {
        // As me3's own TOML writer lays a profile out: a package's load_after as [[packages.load_after]].
        namespace mp = ui::mods_profile;
        write(t / "A" / "x");
        write(t / "B" / "x");
        const mp::Profile written = mp::parse(R"(profileVersion = "v1"

[[supports]]
game = "demonssouls"

[[packages]]
id = "b"
path = "B"
enabled = true

[[packages.load_before]]
id = "a"
optional = false

[[packages]]
id = "a"
path = "A"
enabled = true

[debug_properties]
"some.thing" = true
x.y = 1
)", t);
        const mp::Profile singular = mp::parse("profileVersion = \"v1\"\n[[package]]\nsource = 'A'\n"
                                               "[[native]]\npath = 'n.dll'\n", t);
        const bool order = written.packages.size() == 2 && written.packages[0].id == "a" &&
                           written.packages[1].id == "b";
        return all({expect(written.problem.empty(), "written: " + written.problem), expect(order, "written: order"),
            expect(written.notes.size() == 1 && written.notes[0].find("debug_properties") == 0, "written: notes"),
            expect(singular.problem.empty() && singular.packages.size() == 1 && singular.packages[0].path == t / "A" &&
                       singular.natives.size() == 1 && singular.notes.empty(),
                   "[[package]] and [[native]]: " + singular.problem)});
    });
    run("profile_problems", [](const fs::path& t) {
        namespace mp = ui::mods_profile;
        write(t / "A" / "x");
        write(t / "B" / "x");
        auto problem = [&](const std::string& text) { return mp::parse(text, t).problem; };
        const std::string v1 = "profileVersion = \"v1\"\n";
        const std::string none = problem(v1);
        const std::string noVersion = problem("[[packages]]\npath = 'A'\n");
        const std::string other = problem(v1 + "[[supports]]\ngame = \"eldenring\"\n");
        const std::string supportsText = problem(v1 + "supports = 'eldenring'\n");
        const std::string circle = problem(v1 + "[[packages]]\nid = \"a\"\npath = 'A'\nload_after = [\"b\"]\n"
                                                "[[packages]]\nid = \"b\"\npath = 'B'\nload_after = [\"a\"]\n");
        const std::string missing = problem(v1 + "[[packages]]\npath = 'A'\nload_after = [{ id = \"gone\" }]\n");
        const std::string missingFolder = problem(v1 + "[[packages]]\nid = \"g\"\npath = 'Gone'\n[[packages]]\n"
                                                       "path = 'A'\nload_after = [{ id = \"g\" }]\n");
        const std::string noPath = problem(v1 + "[[packages]]\nid = \"a\"\n");
        const std::string bad = problem(v1 + "[[packages]\n");
        const std::string unnamed = problem(v1 + "[[packages]]\npath = 'A'\n[[packages]]\npath = 'B'\n"
                                                 "load_before = ['A']\n");   // (an unnamed id is its whole path)
        const std::string unnamedWhole = problem(v1 + "[[packages]]\npath = 'A'\n[[packages]]\npath = 'B'\n"
                                                      "load_before = ['" + utf8(t / "A") + "']\n");
        const std::string notUtf8 = problem(v1 + "[[packages]]\npath = 'Arm\xE9'\n");
        const std::string surrogate = problem(v1 + "[[packages]]\npath = \"A\\uD800\"\n");
        const std::string tooBig = problem(v1 + "[[packages]]\npath = \"A\\UFFFFFFFF\"\n");
        const std::string notHex = problem(v1 + "x = \"\\uZZZZ\"\n");
        const std::string deep = problem(v1 + "x = " + std::string(200000, '['));
        const std::string twice = problem(v1 + "x = 1\nx = 2\n");
        const std::string tableTwice = problem(v1 + "[[packages]]\npath = 'A'\n[packages]\n");
        const std::string headerTwice = problem(v1 + "[a]\n[a]\n");
        const std::string minus = problem(v1 + "x = -\n");
        const std::string underscore = problem(v1 + "x = _\n");
        const std::string floatValue = problem(v1 + "x = 1.5\n");
        const std::string both = problem(v1 + "[[package]]\npath = 'A'\n[[packages]]\npath = 'B'\n");
        const std::string notTables = problem(v1 + "packages = ['A']\n");
        auto has = [](const std::string& s, const char* what) { return s.find(what) != std::string::npos; };
        return all({expect(none.empty(), "empty profile: " + none), expect(!noVersion.empty(), "no version taken"),
            expect(has(other, "other games"), "other game: " + other),
            expect(!supportsText.empty(), "supports as text taken"),
            expect(has(circle, "circle"), "circle: " + circle), expect(has(missing, "gone"), "missing: " + missing),
            expect(has(missingFolder, "must load after g"), "a folder that isn't there: " + missingFolder),
            expect(!noPath.empty(), "no path taken"), expect(has(bad, "can't be read"), "bad: " + bad),
            expect(!unnamed.empty(), "unnamed by its short path taken"),
            expect(unnamedWhole.empty(), "unnamed by its whole path: " + unnamedWhole),
            expect(has(notUtf8, "UTF-8"), "not UTF-8: " + notUtf8), expect(!surrogate.empty(), "\\uD800 taken"),
            expect(!tooBig.empty(), "\\UFFFFFFFF taken"), expect(!notHex.empty(), "\\uZZZZ taken"),
            expect(has(deep, "64 deep"), "deep: " + deep), expect(has(twice, "twice"), "a key twice: " + twice),
            expect(!tableTwice.empty(), "[packages] after [[packages]] taken"),
            expect(has(headerTwice, "twice"), "[a] twice: " + headerTwice), expect(!minus.empty(), "'-' taken"),
            expect(!underscore.empty(), "'_' taken"), expect(!floatValue.empty(), "a float taken"),
            expect(has(both, "both"), "packages and package: " + both),
            expect(!notTables.empty(), "packages as text taken")});
    });
    run("profile_apply", [](const fs::path& t) {
        write(t / "mods" / "A" / "menu" / "m.tpf");
        write(t / "mods" / "B" / "menu" / "m.tpf");
        write(t / "mods" / "C" / "menu" / "m.tpf");
        write(t / "other" / "D" / "menu" / "m.tpf");
        write_order(t / "mods", {{"B", true}});   // (the profile is used in its place)
        write(t / "mods" / "soulbrandt.me3",
              "profileVersion = \"v1\"\n[[packages]]\npath = 'C'\n[[packages]]\npath = 'Gone'\n[[packages]]\n"
              "path = '" + utf8(t / "other" / "D") + "'\n[[packages]]\npath = 'A'\n[[packages]]\npath = 'B'\n"
              "enabled = false\n");
        const std::vector<Mod> before = scan(t / "mods");   // (no start has taken the profile yet: the order file)
        apply(t);   // (no DES_MODS given)
        const std::vector<Mod> listed = scan(t / "mods");
        const std::string want = utf8(t / "mods" / "A") + "|" + utf8(t / "other" / "D") + "|" + utf8(t / "mods" / "C");
        const bool named = listed.size() == 4 && listed[0].name == "B" && !listed[0].enabled && listed[1].name == "A" &&
                           listed[2].name == "D" && listed[3].name == "C" && listed[3].enabled;
        return all({expect(before.size() == 3 && before[0].name == "B" && before[0].enabled,
                   "before the start: not the order file's"),
            expect(named, std::to_string(listed.size()) + " listed, or the order is wrong"),
            expect(env("PS3_VFS_MODS") == want, "PS3_VFS_MODS " + env("PS3_VFS_MODS")),
            expect(profile_in_use() == t / "mods" / "soulbrandt.me3", "profile " + utf8(profile_in_use()))});
    });
    run("profile_plugins", [](const fs::path& t) {
        // Three plugins: one the player allowed (its sum in plugins_allowed.txt), one not, one off in the profile.
        write(t / "mods" / "A" / "menu" / "m.tpf");
        write(t / "plugins" / "yes.dll", "plugin one");
        write(t / "plugins" / "no.dll", "plugin two");
        write(t / "plugins" / "off.dll", "plugin three");
        write(t / "plugins_allowed.txt", "# allowed\n" + ui::sha256_file(t / "plugins" / "yes.dll") + " yes.dll\n" +
                                             ui::sha256_file(t / "plugins" / "off.dll") + " off.dll\n");
        write(t / "mods" / "soulbrandt.me3",
              "profileVersion = \"v1\"\n[[packages]]\npath = 'A'\n[[natives]]\npath = '" + utf8(t / "plugins" / "no.dll") +
                  "'\n[[natives]]\npath = '" + utf8(t / "plugins" / "yes.dll") + "'\n[[natives]]\npath = '" +
                  utf8(t / "plugins" / "off.dll") + "'\nenabled = false\n");
        apply(t);
        const std::string first = env("DES_PLUGINS");
        // A plugin that loads keeps the session offline, as a gameplay mod (A alone is a look mod)
        const bool offline = gameplay_in_use() && gameplay_names() == "the plugin yes.dll";
        // The allowed file changed: its sum is another, so it must be allowed again. (No reset of DES_PLUGINS in
        // between: apply knows the last one's value is its own, not one given by hand.)
        write(t / "plugins" / "yes.dll", "plugin one, changed");
        next_start(t);
        const std::string second = env("DES_PLUGINS");
        const bool online = !gameplay_in_use();
        return all({expect(first == utf8(t / "plugins" / "yes.dll"), "DES_PLUGINS " + first),
                    expect(offline, "with the plugin: " + gameplay_names()),
                    expect(second.empty(), "after a change: DES_PLUGINS " + second),
                    expect(online, "after a change, still gameplay: " + gameplay_names())});
    });
    run("plugin_allow", [](const fs::path& t) {
        // The Mods screens' Allow and Stop allowing (allow_plugin, disallow_plugin) on the allowed list, and what
        // plugins() says of each plugin: not allowed, allowed, loaded, changed since it was allowed, not there.
        write(t / "mods" / "A" / "menu" / "m.tpf");
        write(t / "plugins" / "one.dll", "plugin one");
        write(t / "plugins" / "two.dll", "plugin two");
        write(t / "plugins_allowed.txt", "# mine\r\nffff other.dll\r\n");   // (a list written on Windows, by hand)
        write(t / "mods" / "soulbrandt.me3",
              "profileVersion = \"v1\"\n[[packages]]\npath = 'A'\n[[natives]]\npath = '" + utf8(t / "plugins" / "one.dll") +
                  "'\n[[natives]]\npath = '" + utf8(t / "plugins" / "two.dll") + "'\n[[natives]]\npath = '" +
                  utf8(t / "plugins" / "gone.dll") + "'\n");
        apply(t);
        std::vector<Plugin> p = plugins(t);
        const bool start = p.size() == 3 && p[0].there && p[0].consent == Consent::NotAllowed && !p[0].loaded &&
                           p[1].consent == Consent::NotAllowed && !p[2].there && env("DES_PLUGINS").empty();
        const std::string allowed = p.size() == 3 ? allow_plugin(t, p[0]) : "no plugins";
        const std::string gone = p.size() == 3 ? allow_plugin(t, p[2]) : "";
        p = plugins(t);
        const bool afterAllow = p.size() == 3 && p[0].consent == Consent::Allowed && !p[0].loaded &&
                                p[1].consent == Consent::NotAllowed;
        // The next start loads it; the list keeps the player's own lines
        next_start(t);
        p = plugins(t);
        const bool loaded = p.size() == 3 && p[0].loaded && env("DES_PLUGINS") == utf8(t / "plugins" / "one.dll");
        // The loader's word on it (des_ui_plugin_result): it didn't load, and why; then it did
        des_ui_plugin_result(utf8(t / "plugins" / "one.dll").c_str(), "it isn't a program for this PC");
        p = plugins(t);
        const bool failed = p.size() == 3 && !p[0].loaded && p[0].notLoaded == "it isn't a program for this PC";
        des_ui_plugin_result(utf8(t / "plugins" / "one.dll").c_str(), "");
        p = plugins(t);
        const bool loadedAfter = p.size() == 3 && p[0].loaded && p[0].notLoaded.empty();
        const std::string list = read_text(t / "plugins_allowed.txt");
        const bool kept = list.find("# mine") != std::string::npos && list.find("ffff other.dll") != std::string::npos;
        // Changed since it was allowed: Changed; allowing it again leaves one line for it
        write(t / "plugins" / "one.dll", "plugin one, updated");
        p = plugins(t);
        const bool changed = p.size() == 3 && p[0].consent == Consent::Changed;
        const std::string again = p.size() == 3 ? allow_plugin(t, p[0]) : "no plugins";
        const std::string list2 = read_text(t / "plugins_allowed.txt");
        const bool oneLine = list2.find(" one.dll") == list2.rfind(" one.dll");
        // Stop allowing: its line goes, the others stay; the next start doesn't load it
        p = plugins(t);
        const std::string stopped = p.size() == 3 ? disallow_plugin(t, p[0]) : "no plugins";
        p = plugins(t);
        const bool afterStop = p.size() == 3 && p[0].consent == Consent::NotAllowed;
        next_start(t);
        const bool notLoaded = env("DES_PLUGINS").empty();
        const bool kept2 = read_text(t / "plugins_allowed.txt").find("ffff other.dll") != std::string::npos;
        return all({expect(start, "at the start"), expect(allowed.empty(), "allow: " + allowed),
                    expect(!gone.empty(), "a plugin that isn't there was allowed"), expect(afterAllow, "after Allow"),
                    expect(loaded, "the next start: DES_PLUGINS " + env("DES_PLUGINS")),
                    expect(failed, "the loader said it didn't load"), expect(loadedAfter, "the loader said it loaded"),
                    expect(kept,"the player's lines: " + list), expect(changed, "changed"),
                    expect(again.empty(), "allow again: " + again), expect(oneLine, "two lines: " + list2),
                    expect(stopped.empty(), "stop: " + stopped), expect(afterStop, "after Stop allowing"),
                    expect(notLoaded, "after Stop allowing, DES_PLUGINS " + env("DES_PLUGINS")),
                    expect(kept2, "after Stop allowing, the player's lines")});
    });
    run("plugins_given", [](const fs::path& t) {
        // DES_PLUGINS set by hand (a test, a developer): loaded without the allowed list, so offline as well
        write(t / "mods" / "A" / "menu" / "m.tpf");
        ps3_setenv("DES_PLUGINS", "given.dll");
        apply(t, "A");
        const std::string plugins = env("DES_PLUGINS");
        const bool gameplay = gameplay_in_use() && gameplay_names() == "DES_PLUGINS";
        ps3_setenv("DES_PLUGINS", "");
        apply(t, "A");
        return all({expect(plugins == "given.dll", "DES_PLUGINS " + plugins),
                    expect(gameplay, "given: " + gameplay_names()), expect(!gameplay_in_use(), "gameplay after")});
    });
    run("profile_names", [](const fs::path& t) {
        // Folders elsewhere: two called the same, one given with a '/' at the end, one with the profile's id.
        write(t / "mods" / "keep.txt");
        for (const char* d : {"x1/mod", "x2/mod", "D", "x3/folder"}) write(t / d / "menu" / "m.tpf");
        const std::string s = std::string(1, '/');
        write(t / "mods" / "soulbrandt.me3",
              "profileVersion = \"v1\"\n[[packages]]\npath = '" + utf8(t / "x1" / "mod") + "'\n[[packages]]\npath = '" +
                  utf8(t / "x2" / "mod") + "'\n[[packages]]\npath = '" + utf8(t / "D") + s + "'\n[[packages]]\n"
                  "id = \"Tex\"\npath = '" + utf8(t / "x3" / "folder") + "'\n");
        apply(t);
        const std::vector<Mod> m = scan(t / "mods");
        std::string names;
        for (const Mod& x : m) names += (names.empty() ? "" : ",") + x.name;
        return expect(names == "Tex,D,mod,mod (2)", "names: " + names);
    });
    run("profile_and_a_list", [](const fs::path& t) {
        write(t / "mods" / "A" / "menu" / "m.tpf");
        write(t / "mods" / "B" / "menu" / "m.tpf");
        write_order(t / "mods", {{"A", true}, {"B", true}});
        write(t / "mods" / "soulbrandt.me3", "profileVersion = \"v1\"\n[[packages]]\npath = 'A'\n[[packages]]\n"
                                             "path = 'B'\n");   // (B loads later, so B gives shared files)
        apply(t, "A|B");   // (a list given: the order file's order, not the profile's)
        const std::string listed = env("PS3_VFS_MODS");
        const bool noProfile = profile_in_use().empty();
        const std::vector<Mod> scanned = scan(t / "mods", "A|B");
        ps3_setenv("PS3_VFS_MODS", "");
        apply(t);
        return all({expect(listed == utf8(t / "mods" / "A") + "|" + utf8(t / "mods" / "B") && noProfile,
                   "with a list: " + listed),
            expect(scanned.size() == 2 && scanned[0].name == "A", "scan with a list: not the order file's order"),
            expect(env("PS3_VFS_MODS") == utf8(t / "mods" / "B") + "|" + utf8(t / "mods" / "A"),
                   "with the profile: " + env("PS3_VFS_MODS"))});
    });
    run("profile_bad_text", [](const fs::path& t) {
        // A profile saved in another encoding, and one with a code point no path can hold: never a crash.
        write(t / "mods" / "A" / "menu" / "m.tpf");
        write_order(t / "mods", {{"A", true}});
        write(t / "mods" / "soulbrandt.me3", "profileVersion = \"v1\"\n[[packages]]\npath = 'Armure \xE9pique'\n");
        apply(t);
        const std::string ansi = env("PS3_VFS_MODS");
        const bool ansiNoProfile = profile_in_use().empty();
        write(t / "mods" / "soulbrandt.me3", "profileVersion = \"v1\"\n[[packages]]\npath = \"A\\uDFFF\"\n");
        ps3_setenv("PS3_VFS_MODS", "");
        apply(t);
        return all({expect(ansi == utf8(t / "mods" / "A") && ansiNoProfile, "not UTF-8: " + ansi),
            expect(env("PS3_VFS_MODS") == utf8(t / "mods" / "A") && profile_in_use().empty(),
                   "a surrogate: " + env("PS3_VFS_MODS"))});
    });
    run("profile_given_and_unusable", [](const fs::path& t) {
        write(t / "mods" / "A" / "menu" / "m.tpf");
        write(t / "mods" / "B" / "menu" / "m.tpf");
        write_order(t / "mods", {{"B", true}});
        write(t / "elsewhere.me3", "profileVersion = \"v1\"\n[[packages]]\npath = '" + utf8(t / "mods" / "A") + "'\n");
        ps3_setenv("DES_MODS_PROFILE", utf8(t / "elsewhere.me3").c_str());
        apply(t);
        const std::string given = env("PS3_VFS_MODS");
        ps3_setenv("PS3_VFS_MODS", "");
        apply(t, "B");   // (a list given: not the profile)
        const std::string listed = env("PS3_VFS_MODS");
        const bool listNoProfile = profile_in_use().empty();
        write(t / "elsewhere.me3", "profileVersion = \"v2\"\n");
        ps3_setenv("PS3_VFS_MODS", "");
        apply(t);   // (a profile that can't be used: the order file)
        const std::string unusable = env("PS3_VFS_MODS");
        const bool unusableNoProfile = profile_in_use().empty();
        // DES_MODS_PROFILE naming no file: the mods folder's own profile.
        write(t / "mods" / "soulbrandt.me3", "profileVersion = \"v1\"\n[[packages]]\npath = 'A'\n");
        ps3_setenv("DES_MODS_PROFILE", utf8(t / "nope.me3").c_str());
        ps3_setenv("PS3_VFS_MODS", "");
        apply(t);
        return all({expect(given == utf8(t / "mods" / "A"), "given profile: " + given),
            expect(listed == utf8(t / "mods" / "B") && listNoProfile, "with a list: " + listed),
            expect(unusable == utf8(t / "mods" / "B") && unusableNoProfile, "unusable profile: " + unusable),
            expect(env("PS3_VFS_MODS") == utf8(t / "mods" / "A") &&
                       profile_in_use() == t / "mods" / "soulbrandt.me3",
                   "DES_MODS_PROFILE with no file: " + env("PS3_VFS_MODS"))});
    });

    // ---- Param files two mods have: merged (mods_merge.cpp), so not "covered" ----
    run("merged_files", [](const fs::path& t) {
        const fs::path usr = t / "game" / "PS3_GAME" / "USRDIR";
        write(usr / "param" / "gameparam" / "gameparamna.parambnd.dcx");
        write(usr / "param" / "drawparam" / "m01_fogbank.param");
        ps3_setenv("PS3_VFS_ROOT", utf8(t / "game").c_str());
        write(t / "mods" / "A" / "param" / "gameparam" / "gameparamna.parambnd.dcx");
        write(t / "mods" / "B" / "Param" / "GameParam" / "GameParamNA.parambnd.dcx");
        write(t / "mods" / "B" / "menu" / "m.tpf");
        write(t / "mods" / "C" / "menu" / "m.tpf");
        const std::vector<Mod> all_ = scan(t / "mods", "");
        const std::vector<std::string> c = conflicts(all_);
        const std::vector<Overlap> o = overlaps(all_);   // C's menu file covered by B; the param file merged
        const bool known = merged_file("param/gameparam/gameparamna.parambnd.dcx") &&
                           merged_file("PARAM/DRAWPARAM/m01_fogbank.param");
        const bool notKnown = !merged_file("param/gameparam/new.parambnd.dcx") && !merged_file("menu/m.tpf") &&
                              !merged_file("param/gameparam/gameparamna.parambnd.dcx.bak");
        ps3_setenv("PS3_VFS_ROOT", "");
        const bool noGame = !merged_file("param/gameparam/gameparamna.parambnd.dcx");   // (no game folder known)
        return all({expect(known, "a game's param file not merged"), expect(notKnown, "another file merged"),
            expect(noGame, "merged with no game folder known"),
            expect(c == std::vector<std::string>{"menu/m.tpf: B, C",
                                                 "param/gameparam/gameparamna.parambnd.dcx: A, B (merged)"},
                "conflicts: " + join(c, " / ")),
            expect(o.size() == 1 && o[0].covered == "C" && o[0].by == "B" && o[0].files == 1,
                "overlaps: " + std::to_string(o.size()))});
    });

    // ---- Patches that change the program's code (docs/184 stage 5b): the engine's check, and the mod it marks ----
    run("program_mods", [](const fs::path& dir) {
        namespace pm = ui::program_mods;
        const pm::Result r = pm::parse("code=2\r\nset=de4774b983926f50\nid=22ba80752c2b1b76\nbuilt=0\n"
                                       "module=C:/d/set/game/des_game.dll\n"
                                       "list=C:/d/set/patches.txt\nminutes=5 8\npatch=C:/m/A/patch.yml\tFast\n"
                                       "patch=C:/m/B/b_patch.yml\tSlow\nrefused=C:/m/C/patch.yml\tBad\tnot code\n");
        const pm::Result none = pm::parse("code=0\nset=\nbuilt=0\nmodule=\nlist=\nminutes=10 30\n");
        const pm::Result bad = pm::parse("error=Python for setup is not there\n");
        const pm::Result nothing = pm::parse("");
        write(dir / "mods" / "P" / "patch.yml");
        write(dir / "mods" / "P" / "menu" / "menu.tpf.dcx");
        pm::remember(pm::parse("code=1\nset=abc\nbuilt=1\nminutes=1 2\npatch=" + ui::mods::utf8(dir / "mods" / "P" /
                                                                                              "patch.yml") +
                               "\tFast\n"));
        const std::vector<Mod> scanned = scan(dir / "mods", "P");
        const bool marked = scanned.size() == 1 && scanned[0].program && scanned[0].kind == Kind::Gameplay;
        const std::string label = scanned.empty() ? "" : kind_label(scanned[0]);
        const bool others = pm::changes_program(ui::mods::utf8(dir / "mods" / "P" / "patch.yml")) &&
                            !pm::changes_program(ui::mods::utf8(dir / "mods" / "Q" / "patch.yml")) &&
                            !pm::changes_program("");
        pm::remember(pm::Result{});
        return all({expect(r.ran && r.error.empty() && r.code == 2 && r.set == "de4774b983926f50" && !r.built &&
                               r.id == "22ba80752c2b1b76",
                           "the answer's numbers: " + std::to_string(r.code) + " " + r.set),
                    expect(r.module == fs::path("C:/d/set/game/des_game.dll") &&
                               r.list == fs::path("C:/d/set/patches.txt") && r.low == 5 && r.high == 8,
                           "the answer's paths and minutes"),
                    expect(r.patches.size() == 2 && r.patches[1].second == "Slow" && r.refused.size() == 1 &&
                               r.refused[0].patch == "Bad" && r.refused[0].why == "not code",
                           "the patch lines"),
                    expect(none.ran && none.code == 0 && none.set.empty() && none.patches.empty(), "no code patch"),
                    expect(bad.ran && bad.error == "Python for setup is not there" && bad.code == 0, "an error line"),
                    expect(!nothing.ran, "no answer at all"),
                    expect(marked, "the mod with a code patch is not marked"),
                    expect(label == "Changes the program", "kind label: " + label), expect(others, "changes_program"),
                    expect(pm::minutes_text(5, 8) == "about 5 to 8 minutes" &&
                               pm::minutes_text(1, 1) == "about 1 minute",
                           "minutes_text")});
    });

    // ---- The builds kept for them: which are old, and removing those alone ----
    run("program_mods_old_sets", [](const fs::path& dir) {
        namespace pm = ui::program_mods;
        const fs::path root = dir / "program_mods";
        const std::string current = "0123456789abcdef", other = "fedcba9876543210", linked = "1111111111111111";
        write(root / current / "game" / "des_game.dll", std::string(100, 'a'));
        write(root / other / "game" / "des_game.dll", std::string(300, 'b'));
        write(root / other / "built.json", std::string(40, 'c'));
        write(root / other / "work" / "recomp" / "a.cpp", std::string(60, 'd'));
        write(root / "notes" / "keep.txt", "k");                       // a folder that is not a set's name
        write(root / "ABCDEF0123456789" / "keep.txt", "k");            // 16 characters, but not lowercase hex
        write(root / "00000000000000ff", "k");                         // a file with a set's name
        write(root / "readme.txt", "k");
        // A link with a set's name, to a folder outside program_mods (when this PC lets a test make one).
        write(dir / "outside" / "keep.txt", "k");
        std::error_code ec;
        fs::create_directory_symlink(dir / "outside", root / linked, ec);
        const bool hasLink = !ec;
        const auto names = [](const std::vector<pm::OldSet>& v) {
            std::string out;
            for (const pm::OldSet& s : v) out += s.name + " ";
            return out;
        };
        const std::vector<pm::OldSet> before = pm::old_sets(dir, current);
        const std::string wantBefore = hasLink ? linked + " " + other + " " : other + " ";
        const std::vector<pm::OldSet> all_old = pm::old_sets(dir, "");
        const pm::Deleted gone = pm::delete_old_sets(dir, current);
        const std::vector<pm::OldSet> after = pm::old_sets(dir, current);
        const auto there = [&](const fs::path& p) { return fs::exists(fs::symlink_status(p)); };
        return all({expect(names(before) == wantBefore, "old sets: " + names(before)),
                    expect(before.size() == (hasLink ? 2u : 1u) && before.back().name == other &&
                               before.back().bytes == 400, "its size: " + std::to_string(before.back().bytes)),
                    expect(all_old.size() == before.size() + 1, "with no set in use, all are old"),
                    expect(gone.errors.empty() && gone.bytes == 400 && gone.removed.size() == before.size(),
                           "deleted: " + std::to_string(gone.removed.size()) + " " + std::to_string(gone.bytes) +
                               (gone.errors.empty() ? "" : " " + gone.errors[0])),
                    expect(after.empty() && !there(root / other) && !there(root / linked), "old sets left"),
                    expect(there(root / current / "game" / "des_game.dll"), "the set in use was removed"),
                    expect(there(root / "notes" / "keep.txt") && there(root / "ABCDEF0123456789" / "keep.txt") &&
                               there(root / "00000000000000ff") && there(root / "readme.txt"),
                           "something that is not a set was removed"),
                    expect(there(dir / "outside" / "keep.txt"), "a link was followed"),
                    expect(pm::delete_old_sets(dir / "none", "").removed.empty() && pm::old_sets({}, "").empty(),
                           "no program_mods folder"),
                    expect(pm::size_text(3ull * 1024 * 1024 * 1024) == "3.0 GB" &&
                               pm::size_text(340ull * 1024 * 1024) == "340 MB" && pm::size_text(12 * 1024) == "12 KB" &&
                               pm::size_text(1) == "1 KB",
                           "size_text")});
    });

    run("areas.toml: a new world's banks, and the files that can't be used", [](const fs::path&) {
        using des_areas_file::Area;
        std::vector<Area> a;
        std::string why;
        const bool ok = des_areas_file::parse("# world 9: the Nexus's banks\n[[area]]\nworld = 9\neffects = 1\n"
                                              "sounds = 1\nmusic = 1\n\n[[area]]\nworld = 10\nmusic = 9\n", a, why);
        const bool read = ok && a.size() == 2 && a[0].world == 9 && a[0].effects == 1 && a[0].sounds == 1 &&
                          a[0].music == 1 && a[1].world == 10 && a[1].effects == 0 && a[1].sounds == 0 &&
                          a[1].music == 9;
        std::vector<Area> none;
        const bool empty = des_areas_file::parse("# nothing yet\n", none, why) && none.empty();
        const bool marked = des_areas_file::parse("\xEF\xBB\xBF[[area]]\nworld = 9\n", none, why) &&
                            none.size() == 1 && none[0].world == 9;
        auto refused = [](const char* text) {
            std::vector<Area> got;
            std::string w;
            return !des_areas_file::parse(text, got, w) && !w.empty();
        };
        return all({expect(read, "not read: " + why), expect(empty, "an empty file refused"),
            expect(marked, "a file with a UTF-8 mark refused"),
            expect(refused("[[area]]\nworld = 8\n"), "a disc world taken"),
            expect(refused("[[area]]\nworld = 98\n"), "world 98 taken"),
            expect(refused("[[area]]\neffects = 1\n"), "an area with no world taken"),
            expect(refused("[[area]]\nworld = 9\neffect = 1\n"), "a misspelt key taken"),
            expect(refused("[[area]]\nworld = 9\nmusic = \"m01\"\n"), "a name for a number taken"),
            expect(refused("[[area]]\nworld = 9\n[[area]]\nworld = 9\n"), "a world given twice taken"),
            expect(refused("[area]\nworld = 9\n"), "[area] taken for [[area]]"),
            expect(refused("world = 9\n"), "a key outside [[area]] taken")});
    });

    // ---- Notes, pictures and a mod manager's files beside a mod (kNoteExtensions), but the game's own few ----
    run("notes_not_game_files", [](const fs::path& t) {
        write(t / "P" / "soulbrandt_patch.yml", "# patches\n");   // a patch-only mod with a picture and a readme
        write(t / "P" / "preview.png");
        write(t / "P" / "screens" / "shot.jpg");
        write(t / "L" / "menu" / "menu.tpf.dcx");   // a look-only mod with a tool's settings and its archive
        write(t / "L" / "settings.ini");
        write(t / "L" / "menu" / "meta.json");
        write(t / "L" / "L.zip");
        write(t / "L" / "old.7z");
        write(t / "L" / "older.rar");
        write(t / "G" / "other" / "icon01.png");   // the game's save icon (the disc has a few .png and .ini)
        write(t / "G" / "sound" / "magicorchestra2.ini");
        const Mod p = read(t / "P"), l = read(t / "L"), g = read(t / "G");
        return all({expect(p.usable() && p.files == 0 && p.patches.size() == 1, "P: " + p.problem),
            expect(l.usable() && l.kind == Kind::Look && l.files == 1, "L: " + join(l.gameplay, ",") + " " +
                   std::to_string(l.files) + " files"),
            expect(g.usable() && g.files == 2 && g.kind == Kind::Look, "G: " + g.problem + " " +
                   std::to_string(g.files) + " files")});
    });

    // ---- Links to folders: followed, as the runtime reads through them, and never in a loop ----
    run("symlinks", [](const fs::path& t) {
        write(t / "kept" / "menu" / "menu.tpf.dcx");
        write(t / "kept" / "menu" / "fe.tpf");
        fs::create_directories(t / "mods" / "A");
        std::error_code ec;
        fs::create_directory_symlink(t / "kept" / "menu", t / "mods" / "A" / "menu", ec);
        if (ec) return std::string();   // (this PC doesn't let a test make a link: Windows without developer mode)
        write(t / "mods" / "A" / "param" / "x.parambnd");
        fs::create_directory_symlink(t / "mods" / "A", t / "mods" / "A" / "param" / "loop", ec);   // (a loop)
        fs::create_directory_symlink(t / "kept" / "menu", t / "mods" / "A" / "param" / "again", ec);   // (twice)
        const Mod a = read(t / "mods" / "A");
        // (menu's two files once, under menu/ or param/again/: whichever link the folder's listing gives first)
        return expect(a.usable() && a.files == 3, "A: " + std::to_string(a.files) + " files: " + a.problem);
    });

    // ---- The order file: a folder's name in another case, UTF-16 ----
    run("order_case", [](const fs::path& t) {
        write(t / "mods" / "MyMod" / "menu" / "m.tpf");
        write(t / "mods" / "Other" / "menu" / "m.tpf");
        write(t / "mods" / kOrderFile, "on mymod\noff OTHER \n");
        std::vector<std::string> got;
        for (const Mod& m : scan(t / "mods")) got.push_back(m.name + (m.enabled ? "+" : "-"));
        const bool adopted = adopt_setting(t / "adopt", "mymod");   // (no folder: nothing)
        write(t / "adopt" / "MyMod" / "menu" / "m.tpf");
        const bool adopted2 = adopt_setting(t / "adopt", "mymod");
        const std::vector<Entry> e = read_order(t / "adopt");
        return all({expect(join(got, " ") == "MyMod+ Other-", "scan: " + join(got, " ")),
            expect(!adopted && adopted2 && e.size() == 1 && e[0].name == "MyMod" && e[0].on, "settings.ini's list")});
    });
    run("order_utf16", [](const fs::path& t) {
        write(t / "mods" / "a" / "menu" / "m.tpf");
        write(t / "mods" / "b\xC3\xA9" / "menu" / "m.tpf");   // ("bé")
        const auto utf16 = [](const std::string& ascii, bool le, bool mark) {
            std::string out = mark ? (le ? std::string("\xFF\xFE") : std::string("\xFE\xFF")) : std::string();
            for (const char c : ascii) {
                const char hi = c == '\x01' ? '\0' : '\0', lo = c == '\x01' ? '\xE9' : c;   // (\x01: é)
                out += le ? std::string{lo, hi} : std::string{hi, lo};
            }
            return out;
        };
        write(t / "mods" / kOrderFile, utf16("off a\r\non b\x01\r\n", true, true));
        const std::vector<Entry> le = read_order(t / "mods");
        write(t / "mods" / kOrderFile, utf16("on a\n", false, true));
        const std::vector<Entry> be = read_order(t / "mods");
        write(t / "mods" / kOrderFile, utf16("on a\n", true, false));   // (no mark: not read)
        bool found = false;
        const std::vector<Entry> none = read_order(t / "mods", &found);
        write(t / "mods" / kOrderFile, std::string("\xFF\xFE\0\0o\0\0\0n\0\0\0", 12));   // (UTF-32: not read)
        bool found32 = false;
        const std::vector<Entry> none32 = read_order(t / "mods", &found32);
        return all({expect(le.size() == 2 && le[0].name == "a" && !le[0].on && le[1].name == "b\xC3\xA9" && le[1].on,
                           "UTF-16 LE: " + std::to_string(le.size())),
            expect(be.size() == 1 && be[0].name == "a" && be[0].on, "UTF-16 BE"),
            expect(found && none.empty(), "UTF-16 without a mark read"),
            expect(found32 && none32.empty(), "UTF-32 read as UTF-16")});
    });

#ifndef _WIN32
    // ---- A '|' in a folder below the mod's, or in a patch file's name: the lists would split there ----
    run("bar_in_sub_paths", [](const fs::path& t) {   // (Windows names can't have one)
        write(t / "A" / "v1|v2" / "menu" / "m.tpf");
        write(t / "B" / "menu" / "m.tpf");
        write(t / "B" / "x|y_patch.yml", "# patches\n");
        const Mod a = read(t / "A"), b = read(t / "B");
        return all({expect(a.why == Problem::Name && a.problem.find("A/v1|v2") != std::string::npos, "A: " + a.problem),
            expect(b.why == Problem::Name && b.problem.find("x|y_patch.yml") != std::string::npos, "B: " + b.problem),
            expect(std::string(problem_label(a.why)) == "Rename its folder", "the card's label")});
    });
#endif

    // ---- A mod's read is kept while its files are the same ----
    run("read_kept", [](const fs::path& t) {
        write(t / "A" / "menu" / "m.tpf");
        const Mod first = read(t / "A");
        const Mod again = read(t / "A");
        write(t / "A" / "param" / "x.parambnd");   // (a new file: read again)
        const Mod changed = read(t / "A");
        return all({expect(first.files == 1 && again.files == 1 && again.kind == Kind::Look, "kept"),
            expect(changed.files == 2 && changed.kind == Kind::Gameplay, "not read again after a change")});
    });

    // ---- At the start, a mod that is off isn't read ----
    run("start_reads_only_on", [](const fs::path& t) {
        write(t / "mods" / "on" / "menu" / "m.tpf");
        write(t / "mods" / "off" / "menu" / "m.tpf");
        write(t / "mods" / kOrderFile, "on on\noff off\n");
        next_start(t);
        const std::vector<Mod>& used = in_use();
        return expect(used.size() == 1 && used[0].name == "on" && env("PS3_VFS_MODS").find("off") == std::string::npos,
                      "in use: " + std::to_string(used.size()));
    });

    // ---- The Mods screens' state: moving and turning mods on, a save that fails, a change from outside ----
    run("mods_state", [](const fs::path& t) {
        g_data_dir = t;
        g_toasts.clear();
        write(t / "mods" / "a" / "menu" / "m.tpf");
        write(t / "mods" / "b" / "menu" / "m.tpf");
        write(t / "mods" / "c" / "menu" / "m.tpf");
        write(t / "mods" / kOrderFile, "on a\noff b\non c\n");
        next_start(t);   // (this session runs with a and c)
        ui::ModsState s;
        s.load();
        const bool none = !s.restart_needed();
        const std::size_t to = s.move(2, -1);   // c above b
        const bool moved = to == 1 && s.all[1].name == "c" && read_order(t / "mods")[1].name == "c";
        const bool order = s.restart_needed() == false;   // (the same mods on, in the same order: a, c)
        const bool toggled = s.toggle(1) && !s.all[1].enabled && read_order(t / "mods")[1].on == false;
        const bool restart = s.restart_needed() && s.pending(1);
        s.toggle(1);   // (c on again)
        // A save that fails: a folder where the new order file is written first (the order file can still be read)
        const fs::path part = t / "mods" / (std::string(kOrderFile) + ".new");
        fs::create_directories(part / "x");
        g_toasts.clear();
        const bool refused = !s.toggle(0) && s.all[0].enabled && s.move(1, -1) == s.all.size() && s.all[0].name == "a";
        const bool told = g_toasts.size() == 2 && g_toasts[0].title == "Your change wasn't saved";
        std::error_code ec;
        fs::remove_all(part, ec);
        // Another program changes the order file: nothing is written over it, and the list is read again
        g_toasts.clear();
        write(t / "mods" / kOrderFile, "on b\non a\non c\n");
        const bool kept = !s.toggle(0) && s.lookAgain && read_order(t / "mods")[0].name == "b" && g_toasts.size() == 1;
        s.lookAgain = false;
        s.load();
        const bool reread = s.all[0].name == "b" && s.all[0].enabled && s.toggle(0) && !s.all[0].enabled;
        g_data_dir.clear();
        return all({expect(none, "a restart asked for at once"), expect(moved, "not moved"),
            expect(order, "a restart for an order with the same mods"), expect(toggled, "not turned off"),
            expect(restart, "no restart asked for"), expect(refused, "the list changed on a failed save"),
            expect(told, "the failed save not said"), expect(kept, "the other program's change written over"),
            expect(reread, "not read again")});
    });
    run("toast_names_escaped", [](const fs::path& t) {
        g_data_dir = t;
        g_toasts.clear();
        write(t / "R&D" / "mods" / "a" / "menu" / "m.tpf");   // (Windows names can't have a '<'; '&' starts RML's too)
        g_data_dir = t / "R&D";
        ui::ModsState s;
        s.load();
        fs::create_directories(t / "R&D" / "mods" / (std::string(kOrderFile) + ".new") / "x");   // (the save fails)
        s.toggle(0);
        g_data_dir.clear();
        return expect(g_toasts.size() == 1 && g_toasts[0].content.rfind("<toast-message-text>", 0) == 0 &&
                          g_toasts[0].content.find("R&D") == std::string::npos &&
                          g_toasts[0].content.find("R&amp;D") != std::string::npos,
                      "toast: " + (g_toasts.empty() ? std::string("none") : g_toasts[0].content));
    });

    // ---- The memory meter: each heap's share of its size, the point lights' of the game side's limit ----
    run("mods_limits_meter", [](const fs::path&) {
        g_meter_rows = {{"MAIN", 100, 50, 40}, {"LOCAL", 200, 190, 100}};
        g_meter_lights_most = 600;
        g_meter_lights_limit = 1024;   // (with mods: the second pool)
        const std::vector<ui::mods_limits::Meter> m = ui::mods_limits::meter();
        g_meter_lights_limit = 512;
        g_meter_lights_most = 344;
        const std::vector<ui::mods_limits::Meter> m2 = ui::mods_limits::meter();
        g_meter_rows.clear();
        const bool none = ui::mods_limits::meter().empty();   // (no heaps measured: no mods)
        const auto find = [](const std::vector<ui::mods_limits::Meter>& v, const char* name) {
            for (const auto& r : v)
                if (r.name == name) return r;
            return ui::mods_limits::Meter{};
        };
        const auto lights = find(m, "Point lights"), lights2 = find(m2, "Point lights");
        return all({expect(m.size() == 3 && m[0].name == "Video memory" && m[0].value == "95%", "heaps: " + m[0].name),
            expect(lights.value == "600 of 1024" && lights.share > 0.58 && lights.share < 0.59,
                   "lights with mods: " + lights.value),
            expect(lights2.value == "344 of 512", "lights without: " + lights2.value),
            expect(none, "a meter with nothing measured")});
    });

    fs::remove_all(g_root, ec);
    std::printf("mods_check: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}

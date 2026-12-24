// mods_merge.cpp on its own (docs/184 stage 7): made-up param files, as the PS3's are laid out, merged from made-up
// mods. Values two mods change in different places must both be used; the same value changed by both, the first
// mod's; rows added, removed and renamed; an entry that isn't a PARAM taken whole; a PARAM in another layout taken
// whole; a DCX (EDGE, as the disc's) written back as a DFLT DCX; a loose PARAM; rows with the same ID. The merged
// PARAM is compared byte for byte with one this test writes, in the disc's layout. Also: a param archive's entry a
// mod renamed, and one whose ID is taken; copies of the disc's file (as they are, packed another way); made-up files
// that would make a start copy the same bytes again and again, or loop.
//
// Most cases are in memory. The start's own (run(): the merged folder, list.txt, clashes.txt) run in made-up folders
// under the system's temporary folder, removed at the end. Prints one line a case and "mods_merge_check: N passed,
// M failed"; exit 1 on a failure. The same on every platform (CI runs it on Windows and Linux, host.yml). Built on
// demand: cmake --build <build> --target mods_merge_check.
#include "mods.hpp"
#include "mods_merge.hpp"
#include "report.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <stb_image.h>

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

using namespace ui::mods_merge;
namespace fs = std::filesystem;

// The process's environment, for the cases that run a start.
static void set_env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

// boot_main.cpp's and report.cpp's, for mods_merge.cpp and mods.cpp. The runtime's PS3_VFS_MODS: what run() gave.
static std::string g_vfsMods;
extern "C" void ps3_setenv(const char* name, const char* value) {
    if (std::strcmp(name, "PS3_VFS_MODS") == 0) g_vfsMods = value ? value : "";
}
namespace ui::report {
const std::filesystem::path& data_dir() {
    static const std::filesystem::path none;
    return none;
}
}  // namespace ui::report

namespace {

int g_passed = 0, g_failed = 0;

void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    (ok ? g_passed : g_failed)++;
}

void add32(Bytes& b, std::uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) b.push_back(std::uint8_t(v >> s));
}
void add16(Bytes& b, std::uint16_t v) {
    b.push_back(std::uint8_t(v >> 8));
    b.push_back(std::uint8_t(v));
}
void put32(Bytes& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; i++) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
}
std::uint32_t be32(const Bytes& b, std::size_t at) {
    return std::uint32_t(b[at]) << 24 | std::uint32_t(b[at + 1]) << 16 | std::uint32_t(b[at + 2]) << 8 | b[at + 3];
}
void add_str(Bytes& b, const std::string& s, std::size_t size, char fill) {
    std::size_t at = b.size();
    b.resize(at + size, std::uint8_t(fill));
    std::memcpy(&b[at], s.data(), s.size());
    if (s.size() < size) b[at + s.size()] = 0;
}

// The made-up param: TEST_ST rows of 12 bytes: a (4), b (2), c (1), pad (1), d (4).
const char* kType = "TEST_ST";
struct F {
    const char* name;
    std::uint32_t size;
};
const std::vector<F> kFields = {{"a", 4}, {"b", 2}, {"c", 1}, {"pad", 1}, {"d", 4}};
constexpr std::uint32_t kRow = 12;

Bytes paramdef(const char* type, const std::vector<F>& fields) {
    Bytes d;
    add32(d, 0);   // (the size, filled below)
    add16(d, 0x30);
    add16(d, 1);
    add16(d, std::uint16_t(fields.size()));
    add16(d, 0xAC);
    add_str(d, type, 0x20, ' ');
    d.insert(d.end(), {0xFF, 0, 0, 0x66});
    for (const F& f : fields) {
        const std::size_t at = d.size();
        d.resize(at + 0xAC, 0);
        std::memcpy(&d[at + 0x40], "u8", 2);
        put32(d, at + 0x64, f.size);
        std::memcpy(&d[at + 0x8C], f.name, std::strlen(f.name));
    }
    put32(d, 0, std::uint32_t(d.size()));
    return d;
}

struct R {
    std::uint32_t id, a;
    std::uint16_t b;
    std::uint8_t c;
    std::uint32_t d;
    std::string name;
};

// A PARAM as the disc's are laid out (mods_merge.cpp's notes), written here on its own.
Bytes param(const std::vector<R>& rows, const char* type = kType, std::uint32_t rowSize = kRow) {
    const std::size_t n = rows.size(), start = 0x30 + n * 12 + 0x20, end = start + n * rowSize;
    const std::size_t rounded = (end + 15) & ~std::size_t(15);
    Bytes p;
    add32(p, std::uint32_t(rounded));
    add16(p, std::uint16_t(start));
    add16(p, 1);
    add16(p, 1);
    add16(p, std::uint16_t(n));
    add_str(p, type, 0x20, ' ');
    p.insert(p.end(), {0xFF, 1, 0, 0});
    std::size_t name = end;
    for (std::size_t i = 0; i < n; i++) {
        add32(p, rows[i].id);
        add32(p, std::uint32_t(start + i * rowSize));
        add32(p, rows[i].name.empty() ? 0 : std::uint32_t(name));
        if (!rows[i].name.empty()) name += rows[i].name.size() + 1;
    }
    p.resize(start, 0);
    for (const R& r : rows) {
        add32(p, r.a);
        add16(p, r.b);
        p.push_back(r.c);
        p.push_back(0);
        add32(p, r.d);
        p.resize(p.size() + (rowSize - kRow), 0);
    }
    for (const R& r : rows)
        if (!r.name.empty()) {
            p.insert(p.end(), r.name.begin(), r.name.end());
            p.push_back(0);
        }
    p.resize(p.size() + (rounded - end), 0);
    return p;
}

struct E {
    std::string name;
    Bytes data;
    std::uint32_t id = std::uint32_t(-1);   // (none: its place)
};
Bytes bnd(const std::vector<E>& files) {
    std::size_t names = 0;
    for (const E& f : files) names += f.name.size() + 1;
    const std::size_t n = files.size(), hend = 0x20 + n * 0x18 + names;
    auto up = [](std::size_t v) { return (v + 15) & ~std::size_t(15); };
    Bytes b = {'B', 'N', 'D', '3', '0', '7', 'D', '7', 'R', '6', 0, 0, 0x2E, 1, 0, 0};
    add32(b, std::uint32_t(n));
    add32(b, std::uint32_t(hend));
    add32(b, 0);
    add32(b, 0);
    std::size_t noff = 0x20 + n * 0x18, at = up(hend);
    for (std::size_t i = 0; i < n; i++) {
        const std::uint32_t id = files[i].id == std::uint32_t(-1) ? std::uint32_t(i) : files[i].id;
        for (std::uint32_t v : {0x40u, std::uint32_t(files[i].data.size()), std::uint32_t(at), id,
                                std::uint32_t(noff), std::uint32_t(files[i].data.size())})
            add32(b, v);
        noff += files[i].name.size() + 1;
        at = up(at + files[i].data.size());
    }
    for (const E& f : files) {
        b.insert(b.end(), f.name.begin(), f.name.end());
        b.push_back(0);
    }
    for (const E& f : files) {
        b.resize(up(b.size()), 0);
        b.insert(b.end(), f.data.begin(), f.data.end());
    }
    return b;
}

// An EDGE DCX, as the disc's: one stored chunk.
Bytes edge(const Bytes& plain) {
    Bytes d = {'D', 'C', 'X', 0};
    for (std::uint32_t v : {0x10000u, 0x18u, 0x24u, 0x24u, 0x50u}) add32(d, v);
    d.insert(d.end(), {'D', 'C', 'S', 0});
    add32(d, std::uint32_t(plain.size()));
    add32(d, std::uint32_t(plain.size()));
    d.insert(d.end(), {'D', 'C', 'P', 0, 'E', 'D', 'G', 'E'});
    for (std::uint32_t v : {0x20u, 0x09000000u, 0x10000u, 0u, 0u, 0x00100100u}) add32(d, v);
    d.insert(d.end(), {'D', 'C', 'A', 0});
    add32(d, 0x70 + 16 - 0x44);   // (the data, after the one-chunk table)
    d.insert(d.end(), {'E', 'g', 'd', 'T'});
    for (std::uint32_t v :
         {0x00010100u, 0x24u, 0x10u, 0x10000u, std::uint32_t(plain.size()), 0x24u + 16u, 1u, 0x100000u})
        add32(d, v);
    for (std::uint32_t v : {0u, 0u, std::uint32_t(plain.size()), 0u}) add32(d, v);
    d.insert(d.end(), plain.begin(), plain.end());
    return d;
}

// A DFLT DCX's contents; empty when it isn't one.
Bytes undflt(const Bytes& d) {
    if (d.size() < 0x4C || std::memcmp(d.data(), "DCX\0", 4) != 0 || std::memcmp(&d[0x28], "DFLT", 4) != 0) return {};
    const std::uint32_t usize = be32(d, 0x1C), csize = be32(d, 0x20);
    Bytes out(usize);
    const int got = stbi_zlib_decode_buffer(reinterpret_cast<char*>(out.data()), int(usize),
                                            reinterpret_cast<const char*>(&d[0x4C]), int(csize));
    return got == int(usize) ? out : Bytes{};
}

Layouts layouts() {
    Layouts L;
    read_layouts(bnd({{"N:\\paramdef\\test.paramdef", paramdef(kType, kFields)}}), L);
    return L;
}

const std::vector<R> kDisc = {
    {10, 1, 2, 3, 4, "ten"},
    {20, 5, 6, 7, 8, "twenty"},
    {30, 9, 10, 11, 12, ""},
};

// A copy of the disc's rows with one change.
std::vector<R> with(std::vector<R> rows, std::uint32_t id, void (*change)(R&)) {
    for (R& r : rows)
        if (r.id == id) change(r);
    return rows;
}

Result run_merge(const Bytes& disc, const std::vector<Bytes>& mods) {
    Result r;
    if (!merge(disc, mods, layouts(), r) && r.error.empty()) r.error = "false";
    return r;
}

std::string clashes(const Result& r) {
    std::string s;
    for (const Clash& c : r.clashes)
        s += (s.empty() ? "" : "; ") + c.file + " " + std::to_string(c.row) + " " + c.what + " kept " +
             std::to_string(c.kept) + " lost " + std::to_string(c.lost);
    return s;
}

// ---- For the starts (run()) ----

void write_bytes(const fs::path& p, const Bytes& b) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}
Bytes read_bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
// The names in a folder as the file system has them, ", " between.
std::string names_in(const fs::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        names.push_back(ui::mods::utf8(it->path().filename()));
    std::sort(names.begin(), names.end());
    std::string s;
    for (const std::string& n : names) s += (s.empty() ? "" : ", ") + n;
    return s;
}

constexpr const char* kRel = "param/gameparam/gameparamna.parambnd";   // (the made-up game's spelling)

// The made-up game's folder below `dir`: its param archive and, with `defs`, its param layouts.
fs::path make_game(const fs::path& dir, const Bytes& archive, bool defs) {
    const fs::path usr = dir / "game" / "PS3_GAME" / "USRDIR";
    write_bytes(usr / kRel, archive);
    if (defs) write_bytes(usr / "paramdef" / "paramdef.paramdefbnd", bnd({{"N:\\paramdef\\test.paramdef",
                                                                           paramdef(kType, kFields)}}));
    return dir / "game";
}

// A start, as des_vram.cpp's: the mods from PS3_VFS_MODS (a test run's), in that order, then the merge. g_vfsMods:
// the PS3_VFS_MODS it gave the runtime ("" for none).
void start(const fs::path& game, const std::vector<fs::path>& mods, const fs::path& merged) {
    std::string list;
    for (const fs::path& m : mods) list += (list.empty() ? "" : "|") + ui::mods::utf8(m);
    set_env("PS3_VFS_ROOT", ui::mods::utf8(game).c_str());
    set_env("PS3_VFS_MODS", list.c_str());
    set_env("DES_MODS_MERGE_DIR", ui::mods::utf8(merged).c_str());
    g_vfsMods.clear();
    ui::mods::apply(ui::report::data_dir());
    run();
}

// Whether the runtime was given `files` first.
bool given_first(const fs::path& files) {
    std::error_code ec;
    const std::size_t bar = g_vfsMods.find('|');
    return !g_vfsMods.empty() && fs::equivalent(ui::mods::from_utf8(g_vfsMods.substr(0, bar)), files, ec);
}

}  // namespace

int main() {
    const Layouts L = layouts();
    check(L.size() == 1 && L.count(kType) && L.at(kType).size() == 5 && L.at(kType)[4].at == 8 &&
              L.at(kType)[4].size == 4 && L.at(kType)[4].name == "d",
          "layouts: read from a BND3 of PARAMDEFs");

    const Bytes discParam = param(kDisc);
    const Bytes other = {'x', 'y', 'z'};
    auto archive = [&](const Bytes& p, const Bytes& o = {'x', 'y', 'z'}) {
        return bnd({{"N:\\DemonsSoul\\param\\Test.param", p}, {"N:\\DemonsSoul\\param\\other.bin", o}});
    };
    const Bytes disc = archive(discParam);
    (void)other;

    {   // two mods, different values of one row: both used
        const Bytes a = archive(param(with(kDisc, 20, [](R& r) { r.a = 500; })));
        const Bytes b = archive(param(with(kDisc, 20, [](R& r) { r.d = 800; })));
        const Result r = run_merge(disc, {a, b});
        const Bytes want = archive(param(with(with(kDisc, 20, [](R& r) { r.a = 500; }), 20, [](R& r) { r.d = 800; })));
        check(r.error.empty() && r.out == want && r.clashes.empty() && r.used == std::vector<std::size_t>{1, 1},
              "two mods, two values of one row: both, byte for byte " + r.error + clashes(r));
    }
    {   // the same value: the first mod's; the same value changed alike: no clash
        const Bytes a = archive(param(with(kDisc, 10, [](R& r) { r.b = 111; })));
        const Bytes b = archive(param(with(with(kDisc, 10, [](R& r) { r.b = 222; }), 30, [](R& r) { r.c = 99; })));
        const Bytes c = archive(param(with(kDisc, 10, [](R& r) { r.b = 111; })));
        const Result r = run_merge(disc, {a, b, c});
        const Bytes want = archive(param(with(with(kDisc, 10, [](R& r) { r.b = 111; }), 30, [](R& r) { r.c = 99; })));
        check(r.error.empty() && r.out == want && r.clashes.size() == 1 && r.clashes[0].what == "b" &&
                  r.clashes[0].row == 10 && r.clashes[0].kept == 0 && r.clashes[0].lost == 1 &&
                  r.clashes[0].file == "Test.param" && r.used == std::vector<std::size_t>{1, 1, 0},
              "the same value: the first mod's, the clash named " + clashes(r));
    }
    {   // rows added (in ID order, the disc's being sorted), one removed, one renamed
        std::vector<R> a = kDisc;
        a.push_back({25, 7, 7, 7, 7, "new25"});
        std::vector<R> b = kDisc;
        b.erase(b.begin());   // (row 10 removed)
        b.push_back({5, 1, 1, 1, 1, "new5"});
        b.push_back({25, 8, 8, 8, 8, "other25"});
        b[1].name = "thirty";
        const Result r = run_merge(disc, {archive(param(a)), archive(param(b))});
        const std::vector<R> want = {{5, 1, 1, 1, 1, "new5"}, {20, 5, 6, 7, 8, "twenty"}, {25, 7, 7, 7, 7, "new25"},
                                     {30, 9, 10, 11, 12, "thirty"}};
        check(r.error.empty() && r.out == archive(param(want)) && r.clashes.size() == 1 &&
                  r.clashes[0].what == "the row" && r.clashes[0].row == 25,
              "rows added in ID order, removed, renamed; the same new ID twice a clash " + clashes(r));
    }
    {   // a row's name changed by two: the first's, no clash (the game doesn't read names)
        const Result r = run_merge(disc, {archive(param(with(kDisc, 20, [](R& r) { r.name = "A"; }))),
                                          archive(param(with(kDisc, 20, [](R& r) { r.name = "B"; })))});
        check(r.error.empty() && r.out == archive(param(with(kDisc, 20, [](R& r) { r.name = "A"; }))) &&
                  r.clashes.empty(),
              "a row's name changed by two: the first's, no clash " + clashes(r));
    }
    {   // a row the first mod changes and the second removes: kept, a clash
        std::vector<R> b = kDisc;
        b.erase(b.begin() + 1);
        const Result r = run_merge(disc, {archive(param(with(kDisc, 20, [](R& r) { r.c = 50; }))), archive(param(b))});
        check(r.error.empty() && r.out == archive(param(with(kDisc, 20, [](R& r) { r.c = 50; }))) &&
                  r.clashes.size() == 1 && r.clashes[0].what == "the row" && r.clashes[0].lost == 1,
              "a row changed by the first, removed by the second: kept " + clashes(r));
    }
    {   // an entry that isn't a PARAM: whole, the first mod's that changes it
        const Bytes a = archive(discParam, {'a', 'a'});
        const Bytes b = archive(param(with(kDisc, 30, [](R& r) { r.a = 3; })), {'b', 'b', 'b'});
        const Result r = run_merge(disc, {a, b});
        check(r.error.empty() && r.out == archive(param(with(kDisc, 30, [](R& r) { r.a = 3; })), {'a', 'a'}) &&
                  r.clashes.size() == 1 && r.clashes[0].what == "the whole file" && r.clashes[0].file == "other.bin",
              "another entry: whole, the first mod's " + clashes(r));
    }
    {   // a PARAM in another layout (rows of 16 bytes): that entry whole
        std::vector<R> rows = kDisc;
        rows[0].a = 77;
        const Bytes a = archive(param(rows, kType, 16));
        const Bytes b = archive(param(with(kDisc, 20, [](R& r) { r.a = 1; })));
        const Result r = run_merge(disc, {a, b});
        check(r.error.empty() && r.out == a && r.clashes.size() == 1 && r.clashes[0].what == "the whole file",
              "a PARAM in another layout: whole, the first mod's " + clashes(r));
    }
    {   // the disc's an EDGE DCX, the mods' a DFLT DCX and a plain BND3: the merged file a DFLT DCX
        int zlen = 0;
        const Bytes a0 = archive(param(with(kDisc, 10, [](R& r) { r.d = 41; })));
        unsigned char* z = stbi_zlib_compress(const_cast<unsigned char*>(a0.data()), int(a0.size()), &zlen, 8);
        Bytes a = {'D', 'C', 'X', 0};
        for (std::uint32_t v : {0x10000u, 0x18u, 0x24u, 0x24u, 0x2Cu}) add32(a, v);
        a.insert(a.end(), {'D', 'C', 'S', 0});
        add32(a, std::uint32_t(a0.size()));
        add32(a, std::uint32_t(zlen));
        a.insert(a.end(), {'D', 'C', 'P', 0, 'D', 'F', 'L', 'T'});
        for (std::uint32_t v : {0x20u, 0x09000000u, 0u, 0u, 0u, 0x00010100u}) add32(a, v);
        a.insert(a.end(), {'D', 'C', 'A', 0});
        add32(a, 8);
        a.insert(a.end(), z, z + zlen);
        std::free(z);
        const Bytes b = archive(param(with(kDisc, 30, [](R& r) { r.d = 42; })));
        const Result r = run_merge(edge(disc), {a, b});
        const Bytes want =
            archive(param(with(with(kDisc, 10, [](R& r) { r.d = 41; }), 30, [](R& r) { r.d = 42; })));
        check(r.error.empty() && undflt(r.out) == want,
              "an EDGE DCX from the disc, written back as a DFLT DCX " + r.error);
    }
    {   // a loose PARAM, and rows with the same ID (each found by which one it is)
        const std::vector<R> dup = {{1, 1, 1, 1, 1, "x"}, {1, 2, 2, 2, 2, "y"}, {2, 3, 3, 3, 3, "z"}};
        std::vector<R> a = dup, b = dup;
        a[1].a = 20;
        b[0].b = 10;
        const Result r = run_merge(param(dup), {param(a), param(b)});
        std::vector<R> want = dup;
        want[1].a = 20;
        want[0].b = 10;
        check(r.error.empty() && r.out == param(want) && r.clashes.empty(),
              "a loose PARAM; rows with the same ID " + r.error + clashes(r));
    }
    {   // an entry only a mod has: added
        const Bytes a = bnd({{"N:\\DemonsSoul\\param\\Test.param", discParam},
                             {"N:\\DemonsSoul\\param\\other.bin", {'x', 'y', 'z'}},
                             {"N:\\DemonsSoul\\param\\new.bin", {'n'}}});
        const Bytes b = archive(param(with(kDisc, 10, [](R& r) { r.c = 1; })));
        const Result r = run_merge(disc, {a, b});
        const Bytes want = bnd({{"N:\\DemonsSoul\\param\\Test.param", param(with(kDisc, 10, [](R& r) { r.c = 1; }))},
                                {"N:\\DemonsSoul\\param\\other.bin", {'x', 'y', 'z'}},
                                {"N:\\DemonsSoul\\param\\new.bin", {'n'}}});
        // (the entries' IDs: the disc's for its entries, the mod's for the new one, 2 in both)
        check(r.error.empty() && r.out == want, "an entry only a mod has: added " + r.error);
    }
    {   // a mod's file that isn't an archive: nothing merged, and why
        const Result r = run_merge(disc, {archive(param(with(kDisc, 10, [](R& r) { r.c = 1; }))), Bytes{'n', 'o'}});
        check(!r.error.empty() && r.out.empty(), "a mod's file that isn't an archive: not merged (" + r.error + ")");
    }
    {   // nothing changed: the first mod's, whole
        const Result r = run_merge(disc, {disc, disc});
        check(r.error.empty() && r.whole == 0 && r.out == disc, "mods with the disc's own file: the first's, whole");
    }
    {   // a copy of the disc's file above a mod that changes it: the one that changes it, whole, as it is
        const Bytes b = edge(archive(param(with(kDisc, 10, [](R& r) { r.c = 9; }))));
        const Result r = run_merge(disc, {disc, b});
        check(r.error.empty() && r.whole == 1 && r.out == b && !r.why.empty(),
              "a copy of the disc's file doesn't hide another mod's (" + r.why + ")");
    }

    // ---- Other archives: text by ID, other entries whole when no two change the same ----
    const auto u16 = [](const std::string& s) {
        Bytes b;
        for (const char c : s) b.insert(b.end(), {0, std::uint8_t(c)});
        return b;
    };
    // An FMG as the disc's: texts by ID (an empty string: no text), in groups of IDs one after the other.
    const auto fmg = [&](const std::vector<std::pair<std::uint32_t, std::string>>& texts) {
        std::vector<std::array<std::uint32_t, 3>> groups;
        for (std::size_t k = 0; k < texts.size(); k++)
            if (!groups.empty() && groups.back()[2] + 1 == texts[k].first) groups.back()[2] = texts[k].first;
            else groups.push_back({std::uint32_t(k), texts[k].first, texts[k].first});
        Bytes f = {0, 1, 0, 0};
        add32(f, 0);
        f.insert(f.end(), {1, 0xFF, 0, 0});
        const std::size_t offs = 0x1C + groups.size() * 12;
        add32(f, std::uint32_t(groups.size()));
        add32(f, std::uint32_t(texts.size()));
        add32(f, std::uint32_t(offs));
        add32(f, 0);
        for (const auto& g : groups)
            for (std::uint32_t v : g) add32(f, v);
        std::size_t at = offs + texts.size() * 4;
        for (const auto& [id, s] : texts) {
            add32(f, s.empty() ? 0u : std::uint32_t(at));
            if (!s.empty()) at += s.size() * 2 + 2;
        }
        for (const auto& [id, s] : texts)
            if (!s.empty()) {
                const Bytes w = u16(s);
                f.insert(f.end(), w.begin(), w.end());
                f.insert(f.end(), {0, 0});
            }
        f.resize((f.size() + 3) & ~std::size_t(3), 0);
        put32(f, 4, std::uint32_t(f.size()));
        return f;
    };
    const std::vector<std::pair<std::uint32_t, std::string>> kTexts = {{1, "Club"}, {2, "Axe"}, {3, ""}, {10, "Ring"}};
    const auto texts = [&](std::vector<std::pair<std::uint32_t, std::string>> t) {
        return bnd({{"N:\\DemonsSoul\\data\\Msg\\item.fmg", fmg(t)},
                    {"N:\\DemonsSoul\\data\\Msg\\menu.fmg", fmg(kTexts)}});
    };
    {   // texts: different IDs from two mods, the same ID (a clash), one removed, one added
        auto a = kTexts, b = kTexts;
        a[0].second = "Big club";
        a[1].second = "Axe A";
        b[1].second = "Axe B";
        b[3].second = "Ring B";
        b.erase(b.begin() + 2);              // (ID 3 removed)
        b.push_back({11, "New"});
        const Result r = run_merge(texts(kTexts), {texts(a), texts(b)});
        const Bytes want = texts({{1, "Big club"}, {2, "Axe A"}, {10, "Ring B"}, {11, "New"}});
        check(r.error.empty() && r.whole == std::size_t(-1) && r.out == want && r.clashes.size() == 1 &&
                  r.clashes[0].what == "its text" && r.clashes[0].row == 2 && r.clashes[0].kept == 0,
              "texts by ID: both mods', the same ID the first's " + r.error + r.why + clashes(r));
    }
    const auto piece = [&](const Bytes& model, const Bytes& tex, const char* extra = nullptr) {
        std::vector<E> e = {{"N:\\parts\\bd_m_1000.flver", model}, {"N:\\parts\\bd_m_1000.tpf", tex}};
        if (extra) e.push_back({extra, {'e'}});
        return bnd(e);
    };
    const Bytes m0 = {'m', '0'}, t0 = {'t', '0'};
    {   // an equipment piece: one mod's model, another's textures: both
        const Result r = run_merge(piece(m0, t0), {piece({'m', 'A'}, t0), piece(m0, {'t', 'B'})});
        check(r.error.empty() && r.whole == std::size_t(-1) && r.out == piece({'m', 'A'}, {'t', 'B'}),
              "an archive: one mod's model, another's textures " + r.error + r.why);
    }
    {   // the same entry changed by two: the first's whole file
        const Bytes a = piece({'m', 'A'}, {'t', 'A'});
        const Result r = run_merge(piece(m0, t0), {a, piece(m0, {'t', 'B'})});
        check(r.error.empty() && r.whole == 0 && r.out == a,
              "an archive: one entry changed by two: whole (" + r.why + ")");
    }
    {   // a mod that adds (or swaps) an entry: the first that changes the file, whole
        const Bytes b = piece(m0, t0, "N:\\parts\\bd_f_1000.flver");
        const Result r = run_merge(piece(m0, t0), {piece(m0, {'t', 'A'}), b});
        check(r.error.empty() && r.whole == 0, "an archive a mod adds an entry to: whole (" + r.why + ")");
    }

    // ---- A param archive's entries by ID ----
    const std::string dir = "N:\\DemonsSoul\\param\\";
    {   // an entry a mod has under another name, with the ID of one of the disc's it lacks by name: that one,
        // renamed (a kit mod's NA archive made from the disc's other one), merged as it, under the disc's name
        const std::vector<R> talk = {{1, 1, 1, 1, 1, "t1"}, {2, 2, 2, 2, 2, "t2"}};
        const auto three = [&](const Bytes& p, const char* talkName, const Bytes& t) {
            return bnd({{dir + "Test.param", p}, {dir + "other.bin", {'x', 'y', 'z'}}, {dir + talkName, t}});
        };
        const Bytes a = three(param(with(kDisc, 10, [](R& r) { r.a = 6; })), "TalkNA.param", param(talk));
        const Bytes b = three(discParam, "Talk.param", param(with(talk, 2, [](R& r) { r.d = 9; })));
        const Result r = run_merge(three(discParam, "TalkNA.param", param(talk)), {a, b});
        const Bytes want = three(param(with(kDisc, 10, [](R& r) { r.a = 6; })), "TalkNA.param",
                                 param(with(talk, 2, [](R& r) { r.d = 9; })));
        check(r.error.empty() && r.out == want && r.leftOut.empty() && r.used == std::vector<std::size_t>{1, 1},
              "a param archive: an entry renamed, merged as the disc's, under its name " + r.error + clashes(r));
    }
    {   // an entry a mod adds with another entry's ID: left out, and said (which one the game would get isn't known);
        // one with an ID no entry has: added
        const Bytes a = bnd({{dir + "Test.param", discParam}, {dir + "other.bin", {'x', 'y', 'z'}},
                             {dir + "new.bin", {'n'}, 1}, {dir + "more.bin", {'m'}, 7}});
        const Bytes b = archive(param(with(kDisc, 10, [](R& r) { r.c = 1; })));
        const Result r = run_merge(disc, {a, b});
        const Bytes want = bnd({{dir + "Test.param", param(with(kDisc, 10, [](R& r) { r.c = 1; }))},
                                {dir + "other.bin", {'x', 'y', 'z'}}, {dir + "more.bin", {'m'}, 7}});
        check(r.error.empty() && r.out == want && r.leftOut.size() == 1 && r.leftOut[0].first == 0 &&
                  r.leftOut[0].second == "new.bin, ID 1",
              "a param archive: an added entry whose ID is taken, left out; a new ID, added " + r.error);
    }

    {   // an entry name twice in one mod's archive: merged all the same (the first one), and said
        const Bytes dup = bnd({{dir + "Test.param", param(with(kDisc, 10, [](R& r) { r.a = 70; }))},
                               {dir + "other.bin", {'x', 'y', 'z'}},
                               {dir + "Test.param", param(with(kDisc, 30, [](R& r) { r.c = 99; }))}});
        const Bytes b = archive(param(with(kDisc, 20, [](R& r) { r.d = 80; })));
        const Result r = run_merge(disc, {dup, b});
        check(r.error.empty() && r.out == archive(param(with(with(kDisc, 10, [](R& r) { r.a = 70; }), 20,
                                                             [](R& r) { r.d = 80; }))),
              "an entry twice in a mod's archive: the first one is merged " + r.error);
        check(r.twice.size() == 1 && r.twice[0].first == 0 && r.twice[0].second == dir + "Test.param",
              "an entry twice in a mod's archive: the mod and the entry are named");
    }

    // ---- Row names: the game doesn't read them ----
    std::vector<R> no20 = kDisc;
    no20.erase(no20.begin() + 1);
    {   // a row the higher mod only renames: one it doesn't change, so the lower mod's removal holds, no clash
        const Result r = run_merge(disc, {archive(param(with(kDisc, 20, [](R& r) { r.name = "renamed"; }))),
                                          archive(param(no20))});
        check(r.error.empty() && r.out == archive(param(no20)) && r.clashes.empty(),
              "a row renamed by the first, removed by the second: removed, no clash " + clashes(r));
    }
    {   // the other way round: removed, no clash
        const Result r = run_merge(disc, {archive(param(no20)),
                                          archive(param(with(kDisc, 20, [](R& r) { r.name = "renamed"; })))});
        check(r.error.empty() && r.out == archive(param(no20)) && r.clashes.empty(),
              "a row removed by the first, renamed by the second: removed, no clash " + clashes(r));
    }
    {   // the same row added by two, the same values under other names: one row, the first's name, no clash
        std::vector<R> a = kDisc, b = kDisc;
        a.push_back({40, 4, 4, 4, 4, "forty"});
        b.push_back({40, 4, 4, 4, 4, "forty, another tool's name"});
        const Result r = run_merge(disc, {archive(param(a)), archive(param(b))});
        check(r.error.empty() && r.out == archive(param(a)) && r.clashes.empty(),
              "the same row added by two under other names: the first's, no clash " + clashes(r));
    }

    // ---- Copies of the disc's file ----
    {   // packed another way (so not the same bytes): a copy all the same, and the mod below it gives the file
        const Bytes b = archive(param(with(kDisc, 30, [](R& r) { r.d = 5; })));
        const Result r = run_merge(disc, {edge(disc), b});
        check(r.error.empty() && r.whole == 1 && r.out == b && r.copies == std::vector<bool>{true, false},
              "a copy of the disc's file packed another way: a copy (" + r.why + ")");
    }
    {   // as it is, above a mod's file this can't unpack (a kind of DCX it doesn't read): that one, whole
        Bytes b = edge(archive(param(with(kDisc, 30, [](R& r) { r.d = 5; }))));
        std::memcpy(&b[0x28], "KRAK", 4);
        const Result r = run_merge(disc, {disc, b});
        check(r.error.empty() && r.whole == 1 && r.out == b && r.copies == std::vector<bool>{true, false},
              "a copy above a file that can't be unpacked: that one, whole " + r.error + "(" + r.why + ")");
    }

    // ---- Made-up files: read no further, and soon ----
    {   // an EDGE table whose entries are 0 bytes apart, 2^32 of them, each of 0 bytes: one entry read for ever
        Bytes loop = edge(archive(param(with(kDisc, 10, [](R& r) { r.d = 3; }))));
        put32(loop, 0x58, 0);            // (the entries' size)
        put32(loop, 0x68, 0xFFFFFFFFu);  // (how many)
        put32(loop, 0x78, 0);            // (the one entry's packed size)
        const Result r = run_merge(disc, {archive(param(with(kDisc, 20, [](R& r) { r.a = 1; }))), loop});
        check(r.out.empty() && r.error == "mod 2's file can't be unpacked",
              "an EDGE table that would loop: not read (" + r.error + ")");
    }
    {   // the other EDGE tables a made-up file can have: entries of fewer than 16 bytes, a chunk of 0 bytes or of 32 MB,
        // each with 2^32 - 1 entries; and the same in the disc's file
        struct V {
            const char* what;
            std::size_t at;
            std::uint32_t value;
        };
        const Bytes other20 = archive(param(with(kDisc, 20, [](R& r) { r.a = 1; })));
        for (const V& v : {V{"entries of 8 bytes", 0x58, 8}, V{"a chunk of 0 bytes", 0x5C, 0},
                           V{"a chunk of 32 MB", 0x5C, 0x2000000}}) {
            Bytes bad = edge(archive(param(with(kDisc, 10, [](R& r) { r.d = 3; }))));
            put32(bad, v.at, v.value);
            put32(bad, 0x68, 0xFFFFFFFFu);
            const auto t0 = std::chrono::steady_clock::now();
            const Result r = run_merge(disc, {other20, bad});
            const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            check(r.out.empty() && r.error == "mod 2's file can't be unpacked" && secs < 5.0,
                  std::string("an EDGE table with ") + v.what + ": refused at once (" + r.error + ")");
        }
        Bytes bad = edge(disc);
        put32(bad, 0x58, 0);
        put32(bad, 0x68, 0xFFFFFFFFu);
        const Result r = run_merge(bad, {other20, archive(param(with(kDisc, 30, [](R& r) { r.a = 2; })))});
        check(r.out.empty() && r.error == "the disc's file can't be unpacked",
              "an EDGE table that would loop, in the disc's file: not read (" + r.error + ")");
    }
    {   // an archive whose 300 entries each hold all of it: not read as an archive
        Bytes span = bnd(std::vector<E>(300, E{dir + "x.bin", Bytes(64, 'x')}));
        for (std::size_t i = 0; i < 300; i++) {
            put32(span, 0x20 + i * 0x18 + 4, std::uint32_t(span.size()));
            put32(span, 0x20 + i * 0x18 + 8, 0);
        }
        const Result r = run_merge(disc, {archive(param(with(kDisc, 20, [](R& r) { r.a = 1; }))), span});
        check(r.out.empty() && r.error == "mod 2's file isn't an archive like the disc's",
              "an archive whose entries all hold all of it: not read (" + r.error + ")");
    }
    {   // a text file whose 100 groups all use its one string: not read as text, so taken whole; the other text
        // file is still merged
        const std::uint32_t groups = 100;
        Bytes same = {0, 1, 0, 0};
        add32(same, 0);
        same.insert(same.end(), {1, 0xFF, 0, 0});
        for (std::uint32_t v : {groups, 1u, 0x1Cu + groups * 12, 0u}) add32(same, v);
        for (std::uint32_t g = 0; g < groups; g++)
            for (std::uint32_t v : {0u, g + 1, g + 1}) add32(same, v);
        add32(same, 0x1C + groups * 12 + 4);
        same.insert(same.end(), {0, 'A', 0, 0});
        put32(same, 4, std::uint32_t(same.size()));
        auto menu = kTexts;
        menu[0].second = "Menu B";
        const Bytes a = bnd({{"N:\\DemonsSoul\\data\\Msg\\item.fmg", same},
                             {"N:\\DemonsSoul\\data\\Msg\\menu.fmg", fmg(kTexts)}});
        const Bytes b = bnd({{"N:\\DemonsSoul\\data\\Msg\\item.fmg", fmg(kTexts)},
                             {"N:\\DemonsSoul\\data\\Msg\\menu.fmg", fmg(menu)}});
        const Result r = run_merge(texts(kTexts), {a, b});
        const Bytes want = bnd({{"N:\\DemonsSoul\\data\\Msg\\item.fmg", same},
                                {"N:\\DemonsSoul\\data\\Msg\\menu.fmg", fmg(menu)}});
        check(r.error.empty() && r.whole == std::size_t(-1) && r.out == want,
              "a text file whose groups share its strings: taken whole " + r.error + r.why);
    }

    // ---- Starts: the merged folder, list.txt and clashes.txt (made-up folders) ----
    const fs::path tmp = fs::temp_directory_path() / ("mods_merge_check-" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    const Bytes a10 = archive(param(with(kDisc, 10, [](R& r) { r.a = 70; })));
    const Bytes b20 = archive(param(with(kDisc, 20, [](R& r) { r.d = 80; })));
    const Bytes both = archive(param(with(with(kDisc, 10, [](R& r) { r.a = 70; }), 20, [](R& r) { r.d = 80; })));
    {   // the higher mod's folders and file named in another case than the disc's (which Linux tells apart): the
        // disc's file found, and the merged one named as the disc's
        const fs::path t = tmp / "spelling", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / "Param" / "GameParam" / "GameParamNA.parambnd", a10);
        write_bytes(t / "B" / kRel, b20);
        start(game, {t / "A", t / "B"}, t / "merged");
        const std::string names = names_in(files) + " / " + names_in(files / "param") + " / " +
                                  names_in(files / "param" / "gameparam");
        check(names == "param / gameparam / gameparamna.parambnd" && read_bytes(files / kRel) == both &&
                  given_first(files),
              "a start: a mod's names in another case, merged under the disc's (" + names + ")");
    }
    {   // the merged file can't be written (a file where its folder goes): not kept in list.txt, so the next start,
        // the file gone, writes it
        const fs::path t = tmp / "blocked", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / kRel, a10);
        write_bytes(t / "B" / kRel, b20);
        write_bytes(files, {'x'});
        start(game, {t / "A", t / "B"}, t / "merged");
        const Bytes list = read_bytes(t / "merged" / "list.txt");
        const bool first = g_vfsMods.empty() && std::string(list.begin(), list.end()).find(kRel) == std::string::npos;
        fs::remove(files, ec);
        start(game, {t / "A", t / "B"}, t / "merged");
        check(first && read_bytes(files / kRel) == both && given_first(files),
              "a start: a file that couldn't be written is tried again at the next");
    }
    {   // the merged file's place is a folder that holds a file (the rename into place fails): not kept in list.txt either,
        // so the next start writes it
        const fs::path t = tmp / "blocked_dir", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / kRel, a10);
        write_bytes(t / "B" / kRel, b20);
        write_bytes(files / kRel / "in_the_way", {'x'});
        start(game, {t / "A", t / "B"}, t / "merged");
        const Bytes list = read_bytes(t / "merged" / "list.txt");
        const bool first = g_vfsMods.empty() && std::string(list.begin(), list.end()).find(kRel) == std::string::npos;
        start(game, {t / "A", t / "B"}, t / "merged");
        check(first && read_bytes(files / kRel) == both && given_first(files),
              "a start: a merged file whose place is a folder is not given, and is tried again at the next");
    }
    {   // the param layouts can't be read: the archive isn't merged by value, and that isn't kept either
        const fs::path t = tmp / "no_layouts", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, false);
        write_bytes(t / "A" / kRel, a10);
        write_bytes(t / "B" / kRel, b20);
        start(game, {t / "A", t / "B"}, t / "merged");
        const bool first = !fs::exists(files / kRel);
        write_bytes(game / "PS3_GAME" / "USRDIR" / "paramdef" / "paramdef.paramdefbnd",
                    bnd({{"N:\\paramdef\\test.paramdef", paramdef(kType, kFields)}}));
        start(game, {t / "A", t / "B"}, t / "merged");
        check(first && read_bytes(files / kRel) == both, "a start: merged once the param layouts can be read");
    }
    {   // DES_MODS_MERGE=0: nothing merged, and the Mods window doesn't say "(merged)" (merged_file)
        const fs::path t = tmp / "knob", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / kRel, a10);
        write_bytes(t / "B" / kRel, b20);
        set_env("DES_MODS_MERGE", "0");
        start(game, {t / "A", t / "B"}, t / "merged");
        const bool off = !ui::mods::merged_file(kRel) && !fs::exists(files / kRel) && g_vfsMods.empty();
        set_env("DES_MODS_MERGE", "");
        check(off && ui::mods::merged_file(kRel), "a start with DES_MODS_MERGE=0: no file merged, none said to be");
    }
    {   // a file that can't be merged (a lower mod's can't be unpacked): the first mod's whole, and the Mods window
        // says the lower one's is replaced by it, once for the file
        const fs::path t = tmp / "not_merged", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / kRel, a10);
        Bytes bad = edge(b20);
        std::memcpy(&bad[0x28], "KRAK", 4);
        write_bytes(t / "B" / kRel, bad);
        start(game, {t / "A", t / "B"}, t / "merged");
        const std::vector<Pair> p = last_clashes();
        check(p.size() == 1 && p[0].lost == "B" && p[0].kept == "A" && p[0].values == 1 && !fs::exists(files / kRel),
              "a start: a file not merged, the lower mod's said to be replaced");
    }
    {   // a copy of the disc's file packed another way, above a mod that changes it: that mod's, and nothing lost
        const fs::path t = tmp / "repacked", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / kRel, edge(disc));
        write_bytes(t / "B" / kRel, b20);
        start(game, {t / "A", t / "B"}, t / "merged");
        const std::vector<Pair> p = last_clashes();
        check(p.empty() && read_bytes(files / kRel) == b20 && given_first(files),
              "a start: a repacked copy of the disc's file loses nothing (" + std::to_string(p.size()) + " pairs)");
    }
    {   // the merged file cut short (a start that was stopped, a full disk): merged again; the same size, trusted; and a
        // list.txt of the version before (without the file's size) isn't read at all
        const fs::path t = tmp / "cut_short", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / kRel, a10);
        write_bytes(t / "B" / kRel, b20);
        start(game, {t / "A", t / "B"}, t / "merged");
        const bool first = read_bytes(files / kRel) == both;
        fs::resize_file(files / kRel, both.size() / 2, ec);
        const bool cut = read_bytes(files / kRel).size() == both.size() / 2;
        start(game, {t / "A", t / "B"}, t / "merged");
        check(first && cut && read_bytes(files / kRel) == both && given_first(files),
              "a start: a merged file cut short is merged again");
        const Bytes junk(both.size(), 0xEE);
        write_bytes(files / kRel, junk);
        start(game, {t / "A", t / "B"}, t / "merged");
        const bool trusted = read_bytes(files / kRel) == junk;
        const Bytes raw = read_bytes(t / "merged" / "list.txt");
        std::string old7;   // (each line without its last field, the size)
        for (std::size_t at = 0; at < raw.size();) {
            std::size_t end = at;
            while (end < raw.size() && raw[end] != '\n') end++;
            std::size_t tab = end;
            while (tab > at && raw[tab - 1] != '\t') tab--;
            if (tab > at) old7 += std::string(raw.begin() + std::ptrdiff_t(at), raw.begin() + std::ptrdiff_t(tab - 1)) + "\n";
            at = end + 1;
        }
        write_bytes(t / "merged" / "list.txt", Bytes(old7.begin(), old7.end()));
        start(game, {t / "A", t / "B"}, t / "merged");
        check(!raw.empty() && !old7.empty() && trusted && read_bytes(files / kRel) == both && given_first(files),
              "a start: a file at the size list.txt has is kept; an old 7-field list.txt is ignored");
    }
    {   // a file that can't be merged (a lower mod's can't be unpacked) under a copy of the disc's: the first mod
        // whose file isn't the disc's, whole, not the first mod's copy
        const fs::path t = tmp / "fallback", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / kRel, disc);
        write_bytes(t / "B" / kRel, b20);
        Bytes bad = edge(a10);
        std::memcpy(&bad[0x28], "KRAK", 4);
        write_bytes(t / "C" / kRel, bad);
        start(game, {t / "A", t / "B", t / "C"}, t / "merged");
        check(read_bytes(files / kRel) == b20 && given_first(files),
              "a start: a file not merged, under a copy of the disc's: the next mod's, whole");
    }
    {   // an entry twice in a mod's archive: merged, and said in list.txt (the lines of the file)
        const fs::path t = tmp / "twice", files = t / "merged" / "files";
        const fs::path game = make_game(t, disc, true);
        write_bytes(t / "A" / kRel, bnd({{dir + "Test.param", param(with(kDisc, 10, [](R& r) { r.a = 70; }))},
                                         {dir + "other.bin", {'x', 'y', 'z'}},
                                         {dir + "Test.param", discParam}}));
        write_bytes(t / "B" / kRel, b20);
        start(game, {t / "A", t / "B"}, t / "merged");
        const Bytes list = read_bytes(t / "merged" / "list.txt");
        const std::string text(list.begin(), list.end());
        check(read_bytes(files / kRel) == both && text.find("Test.param twice") != std::string::npos,
              "a start: an entry twice in a mod's archive is merged, and said");
    }
    for (const char* name : {"PS3_VFS_ROOT", "PS3_VFS_MODS", "DES_MODS_MERGE_DIR"}) set_env(name, "");
    fs::remove_all(tmp, ec);

    std::printf("mods_merge_check: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}

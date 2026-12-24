// Written for Demon's Souls. Mods that change the same file (docs/184 stage 7): until now the first mod in the order
// gave the whole file, so a second mod's weapon changes were lost when the first changed armour in the same param
// archive, and its item names when the first changed other items' text. Now each mod's file is compared with the
// disc's, and the changes of all of them go into one merged file.
//
// At each start, for the mods in use (mods.cpp's in_use), each file mods::merged_file names (param files, text
// archives and equipment pieces the disc has) that two or more of them have:
//   - the disc's file and each mod's are read (a DCX unpacked, DFLT or EDGE). A mod whose file is the disc's (as it
//     is, or once unpacked) doesn't count: it can't hide another mod's file any more;
//   - in a param archive (a BND3), each entry the mods change is merged on its own. A PARAM is merged by row and by
//     value, with the layouts of the disc's PARAMDEFs (paramdef/paramdef.paramdefbnd.dcx): a row is found by its ID
//     (and, for an ID the file has twice, which one), and a value is one field of the row. Rows a mod adds are added,
//     rows it removes removed. Any other entry, or a PARAM whose layout isn't the disc's, is taken whole. An entry is
//     found by its name, or as one a mod renamed (the ID of one of the disc's it lacks); an entry a mod adds with an
//     ID another one has is left out;
//   - in a text archive, each FMG is merged by text ID; in an equipment piece (a model and its textures), each entry
//     is taken from the mod that changes it. Only as far as that is safe: when a mod adds or removes entries (one that
//     swaps a model for another), or two change the same entry that isn't text, the first mod that changes the file
//     gives it whole;
//   - where two mods change the same value or text differently, the one higher in the order gives it (as it gives a
//     whole file when files aren't merged), and the log names it;
//   - rows stay in the disc's order, and new rows go where their ID sorts when the disc's rows are sorted;
//   - the merged file is written to <data folder>\mod_merged\files (laid out and named as USRDIR is), packed as a DFLT
//     DCX when the disc's is a DCX (the game reads DFLT, docs/185 8.5), and that folder goes first in PS3_VFS_MODS.
//     This runs before mods_split.cpp, which splits the big textures of a merged equipment piece like a mod's, so its
//     stand-ins' folder goes ahead of this one.
// A file that can't be merged is left to the first mod, whole, as before, with a log line. Files of the folder that
// this start doesn't write are removed. list.txt keeps what each file came to, but not when a file couldn't be read
// or written, so the next start tries again.
//
// Knobs: DES_MODS_MERGE=0 leaves every file to the first mod, whole; DES_MODS_MERGE_DIR=<folder> keeps the merged
// files elsewhere (a test's).
#include "mods_merge.hpp"

#include "mods.hpp"
#include "path_utf8.hpp"
#include "report.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <set>
#include <system_error>
#include <utility>

#include <stb_image.h>   // stbi_zlib_decode_* (stb_impl.cpp)

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len,
                                             int quality);   // stb_image_write.h (stb_impl.cpp)
extern "C" void ps3_setenv(const char* name, const char* value);   // ps3recomp: the runtime's environment

namespace fs = std::filesystem;

namespace ui::mods_merge {
namespace {

// ---- Bytes ----

std::uint32_t be32(const Bytes& b, std::size_t at) {
    return std::uint32_t(b[at]) << 24 | std::uint32_t(b[at + 1]) << 16 | std::uint32_t(b[at + 2]) << 8 | b[at + 3];
}
std::uint16_t be16(const Bytes& b, std::size_t at) {
    return std::uint16_t(b[at] << 8 | b[at + 1]);
}
void put32(Bytes& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; i++) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
}
void put16(Bytes& b, std::size_t at, std::uint16_t v) {
    b[at] = std::uint8_t(v >> 8);
    b[at + 1] = std::uint8_t(v);
}
void add32(Bytes& b, std::uint32_t v) {
    b.resize(b.size() + 4);
    put32(b, b.size() - 4, v);
}
// A NUL-ended string at `at`, at most `max` bytes.
std::string cstr(const Bytes& b, std::size_t at, std::size_t max) {
    std::string s;
    for (std::size_t i = at; i < b.size() && i < at + max && b[i]; i++) s.push_back(char(b[i]));
    return s;
}
std::string trim(std::string s) {
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}
std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}
bool same(const Bytes& a, std::size_t at, const Bytes& b, std::size_t bt, std::size_t n) {
    return std::memcmp(&a[at], &b[bt], n) == 0;
}

std::string utf8(const fs::path& p) {
    std::string s = path_utf8(p);   // (never throws: path_utf8.hpp)
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}
fs::path from_utf8(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}

bool read_file(const fs::path& p, Bytes& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0 || n > (std::streamoff(1) << 31)) return false;
    out.resize(std::size_t(n));
    f.seekg(0);
    return f.read(reinterpret_cast<char*>(out.data()), n).good() || n == 0;
}

bool write_file(const fs::path& p, const Bytes& data) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += ".part";
    // (Renamed into place only when every byte got there: a full disk or a failed write leaves the old file, or none.)
    bool good;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
        f.flush();
        f.close();
        good = !f.fail();
    }
    if (!good) {
        fs::remove(tmp, ec);
        return false;
    }
    fs::rename(tmp, p, ec);
    if (!ec) return true;
    std::error_code gone;   // (not ec: a .part removed would clear the rename's error)
    fs::remove(tmp, gone);
    return false;
}

// ---- DCX: the game's compressed files ----
// "DCX\0" at 0, "DCS\0" at 0x18 with the unpacked and packed sizes, "DCP\0" at 0x24 with the kind at 0x28, "DCA\0"
// at 0x44 with the data's offset from it. DFLT: one zlib stream. EDGE: a table ("EgdT" at 0x4C) of 64 KB chunks,
// each raw deflate or stored.
//
// The readers below take mods' files, which anyone can make: past the bounds checks, what a file's parts add up to
// (an archive's entries, a text file's strings, an EDGE file's chunks) is held to kMost times its size, so a made-up
// file can't make a start copy the same bytes over and over (the disc's and the tested mods' files: at most once).
// A name (an entry's, a row's) is read up to kName bytes (theirs: 159 at most).
constexpr std::size_t kMost = 2, kName = 0x400;

bool is_dcx(const Bytes& b) {
    return b.size() >= 4 && std::memcmp(b.data(), "DCX\0", 4) == 0;
}

bool undcx(const Bytes& b, Bytes& out) {
    if (b.size() < 0x50 || !is_dcx(b) || std::memcmp(&b[0x44], "DCA\0", 4) != 0) return false;
    const std::uint32_t usize = be32(b, 0x1C), csize = be32(b, 0x20);
    const std::size_t data = 0x44 + std::size_t(be32(b, 0x48));
    if (usize > (1u << 30) || data > b.size()) return false;
    // (deflate packs at most 1032 to 1: a larger size is made up, not memory to set aside)
    if (usize > std::uint64_t(b.size() - data) * 1032 + 0x10000) return false;
    if (std::memcmp(&b[0x28], "DFLT", 4) == 0) {
        if (csize > b.size() - data || usize > std::uint64_t(csize) * 1032 + 0x10000) return false;
        out.assign(usize, 0);
        const int got = stbi_zlib_decode_buffer(reinterpret_cast<char*>(out.data()), int(usize),
                                                reinterpret_cast<const char*>(&b[data]), int(csize));
        return got == int(usize);
    }
    if (std::memcmp(&b[0x28], "EDGE", 4) != 0 || std::memcmp(&b[0x4C], "EgdT", 4) != 0 || b.size() < 0x6C)
        return false;
    // (Each chunk into a buffer of its own: mods' packers often fill the last chunk out to the full 64 KB, past the
    // file's size, and the game takes that.)
    // (A chunk's entry is 16 bytes: a smaller size would read the same one again and again.)
    const std::uint32_t hsize = be32(b, 0x54), esize = be32(b, 0x58), chunk = be32(b, 0x5C), n = be32(b, 0x68);
    if (chunk == 0 || chunk > (1u << 24) || esize < 16) return false;
    // (The table first: all of it in the file, and what its chunks can hold (n of them, deflate's 1032 to 1) no less
    // than the unpacked size, so a made-up size sets no memory aside.)
    if (0x4C + std::uint64_t(hsize) + std::uint64_t(n) * esize > b.size()) return false;
    std::uint64_t held = 0;
    for (std::uint32_t i = 0; i < n; i++) held += be32(b, 0x4C + std::size_t(hsize) + std::size_t(i) * esize + 8);
    if (usize > std::uint64_t(n) * chunk || usize > held * 1032 + 0x10000) return false;
    out.assign(usize, 0);
    Bytes one(chunk);
    std::size_t at = 0, total = 0;
    for (std::uint32_t i = 0; i < n && at < usize; i++) {
        const std::size_t e = 0x4C + std::size_t(hsize) + std::size_t(i) * esize;
        if (e + 16 > b.size()) return false;
        const std::size_t off = data + be32(b, e + 4), sz = be32(b, e + 8);
        const bool packed = be32(b, e + 12) != 0;
        total += sz;
        if (off + sz > b.size() || total > kMost * b.size()) return false;
        std::size_t got = sz;
        const std::uint8_t* from = &b[off];
        if (packed) {
            const int n2 = stbi_zlib_decode_noheader_buffer(reinterpret_cast<char*>(one.data()), int(chunk),
                                                            reinterpret_cast<const char*>(&b[off]), int(sz));
            if (n2 < 0) return false;
            got = std::size_t(n2);
            from = one.data();
        }
        got = std::min(got, usize - at);
        std::memcpy(&out[at], from, got);
        at += got;
    }
    return at == usize;
}

// A DFLT DCX, as the game's own (docs/185 8.5).
bool dflt(const Bytes& plain, Bytes& out) {
    int zlen = 0;
    unsigned char* z = stbi_zlib_compress(const_cast<unsigned char*>(plain.data()), int(plain.size()), &zlen, 8);
    if (!z) return false;
    out.clear();
    out.insert(out.end(), {'D', 'C', 'X', 0});
    for (std::uint32_t v : {0x10000u, 0x18u, 0x24u, 0x24u, 0x2Cu}) add32(out, v);
    out.insert(out.end(), {'D', 'C', 'S', 0});
    add32(out, std::uint32_t(plain.size()));
    add32(out, std::uint32_t(zlen));
    out.insert(out.end(), {'D', 'C', 'P', 0, 'D', 'F', 'L', 'T'});
    for (std::uint32_t v : {0x20u, 0x09000000u, 0u, 0u, 0u, 0x00010100u}) add32(out, v);
    out.insert(out.end(), {'D', 'C', 'A', 0});
    add32(out, 8);
    out.insert(out.end(), z, z + zlen);
    std::free(z);
    return true;
}

// ---- BND3 (format 0x2E, the game's: big-endian, 0x18-byte entries with IDs, names and unpacked sizes) ----

struct BndFile {
    std::uint32_t flags = 0, id = 0;
    std::string name;
    Bytes data;
};

bool bnd_read(const Bytes& b, Bytes& head, std::vector<BndFile>& files) {
    if (b.size() < 0x20 || std::memcmp(b.data(), "BND3", 4) != 0 || b[0xC] != 0x2E) return false;
    const std::uint32_t n = be32(b, 0x10);
    if (n > 100000 || 0x20 + std::size_t(n) * 0x18 > b.size()) return false;
    head.assign(b.begin(), b.begin() + 0x10);
    files.clear();
    std::size_t total = 0;
    for (std::uint32_t i = 0; i < n; i++) {
        const std::size_t e = 0x20 + std::size_t(i) * 0x18;
        BndFile f;
        f.flags = be32(b, e);
        const std::size_t size = be32(b, e + 4), off = be32(b, e + 8), noff = be32(b, e + 16);
        f.id = be32(b, e + 12);
        if (off + size > b.size() || noff >= b.size()) return false;
        f.name = cstr(b, noff, kName);
        total += size + f.name.size();
        if (total > kMost * b.size()) return false;
        f.data.assign(b.begin() + off, b.begin() + off + size);
        files.push_back(std::move(f));
    }
    return true;
}

// As the disc's: the header's end at 0x14 (the names' end), each entry's data at a 16-byte boundary.
Bytes bnd_write(const Bytes& head, const std::vector<BndFile>& files) {
    const std::size_t n = files.size();
    std::size_t names = 0;
    for (const BndFile& f : files) names += f.name.size() + 1;
    const std::size_t hend = 0x20 + n * 0x18 + names;
    auto up = [](std::size_t v) { return (v + 0xF) & ~std::size_t(0xF); };
    Bytes out(head.begin(), head.end());
    add32(out, std::uint32_t(n));
    add32(out, std::uint32_t(hend));
    add32(out, 0);
    add32(out, 0);
    std::size_t noff = 0x20 + n * 0x18, at = up(hend);
    for (const BndFile& f : files) {
        for (std::uint32_t v : {f.flags, std::uint32_t(f.data.size()), std::uint32_t(at), f.id, std::uint32_t(noff),
                                std::uint32_t(f.data.size())})
            add32(out, v);
        noff += f.name.size() + 1;
        at = up(at + f.data.size());
    }
    for (const BndFile& f : files) {
        out.insert(out.end(), f.name.begin(), f.name.end());
        out.push_back(0);
    }
    for (const BndFile& f : files) {
        out.resize(up(out.size()), 0);
        out.insert(out.end(), f.data.begin(), f.data.end());
    }
    return out;
}

// The entry's name without its folders ("N:\...\EquipParamWeapon.param" -> "EquipParamWeapon.param").
std::string base_name(const std::string& name) {
    const std::size_t at = name.find_last_of("\\/");
    return at == std::string::npos ? name : name.substr(at + 1);
}

// ---- PARAM (the PS3's: big-endian) ----
// 0x00 the end of the rows' data, rounded up to 16 (in all but one of the disc's: not rounded); 0x04 (16 bits)
// where the data starts; 0x06, 0x08 (16 bits each, kept); 0x0A (16 bits) the row count; 0x0C the type (32 bytes);
// 0x2C 0xFF (big-endian) and three bytes kept. Then per row its ID, its data's offset and its name's offset (0:
// none), 32 zero bytes, the rows' data one after the other, the names (NUL-ended, in the rows' order) and zeros as
// many as the rounding at 0x00 adds. A merged file is written as the disc's (rounded or not), and the disc's own
// PARAMs come out byte for byte.

struct Row {
    std::uint32_t id = 0;
    Bytes data;
    std::string name;
    bool named = false;
};
struct Param {
    Bytes head;   // the first 0x30 bytes
    std::string type;
    std::uint32_t rowSize = 0;
    bool rounded = true;   // 0x00 rounded up to 16
    const std::vector<Field>* fields = nullptr;
    std::vector<Row> rows;
};

bool param_read(const Bytes& p, const Layouts& layouts, Param& out) {
    if (p.size() < 0x30 || p[0x2C] != 0xFF) return false;
    const std::size_t n = be16(p, 0x0A);
    if (0x30 + n * 12 > p.size()) return false;
    out.head.assign(p.begin(), p.begin() + 0x30);
    out.type = trim(cstr(p, 0x0C, 0x20));
    const auto lay = layouts.find(out.type);
    if (lay == layouts.end()) return false;
    out.fields = &lay->second;
    out.rowSize = 0;
    for (const Field& f : lay->second) out.rowSize = std::max(out.rowSize, f.at + f.size);
    if (!out.rowSize) return false;
    out.rows.clear();
    out.rows.reserve(n);
    std::size_t names = 0;
    for (std::size_t i = 0; i < n; i++) {
        const std::size_t e = 0x30 + i * 12;
        Row r;
        r.id = be32(p, e);
        const std::size_t data = be32(p, e + 4), name = be32(p, e + 8);
        if (data + out.rowSize > p.size() || name >= p.size()) return false;
        // (each row's data right after the one before: otherwise this isn't the layout the disc's PARAMDEF gives)
        if (i > 0 && data != be32(p, e - 12 + 4) + out.rowSize) return false;
        r.data.assign(p.begin() + data, p.begin() + data + out.rowSize);
        r.named = name != 0;
        if (r.named) r.name = cstr(p, name, kName);
        names += r.name.size();
        if (names > kMost * p.size()) return false;   // (rows may share a name: some tools write each once)
        out.rows.push_back(std::move(r));
    }
    const std::size_t end = n ? be32(p, 0x30 + 4) + n * std::size_t(out.rowSize) : std::size_t(be16(p, 4));
    out.rounded = be32(p, 0) != end || end % 16 == 0;
    return true;
}

// False when the rows don't fit the format's 16-bit fields.
bool param_write(const Param& p, Bytes& out) {
    const std::size_t n = p.rows.size(), start = 0x30 + n * 12 + 0x20;
    if (n > 0xFFFF || start > 0xFFFF) return false;
    const std::size_t end = start + n * p.rowSize, rounded = p.rounded ? (end + 0xF) & ~std::size_t(0xF) : end;
    out = p.head;
    put32(out, 0, std::uint32_t(rounded));
    put16(out, 4, std::uint16_t(start));
    put16(out, 0x0A, std::uint16_t(n));
    std::size_t name = end;
    for (std::size_t i = 0; i < n; i++) {
        const Row& r = p.rows[i];
        add32(out, r.id);
        add32(out, std::uint32_t(start + i * p.rowSize));
        add32(out, r.named ? std::uint32_t(name) : 0u);
        if (r.named) name += r.name.size() + 1;
    }
    out.resize(start, 0);
    for (const Row& r : p.rows) out.insert(out.end(), r.data.begin(), r.data.end());
    for (const Row& r : p.rows)
        if (r.named) {
            out.insert(out.end(), r.name.begin(), r.name.end());
            out.push_back(0);
        }
    out.resize(out.size() + (rounded - end), 0);
    return true;
}

// ---- PARAMDEF (the PS3's, version 102: big-endian, 0xAC bytes a field) ----
// 0x04 (16 bits) the header's size; 0x08 the field count; 0x0A a field's size; 0x0C the param's type (32 bytes); 0x2C
// 0xFF (big-endian). Per field: its display name (0x40), type (8), format (8), default, min, max and step (floats),
// edit flags, its size in bytes at 0x64, the description's offset, the internal type (32) and its name at 0x8C (32).

bool paramdef_read(const Bytes& d, Layouts& out) {
    if (d.size() < 0x30 || d[0x2C] != 0xFF) return false;
    const std::size_t hs = be16(d, 4), n = be16(d, 8), fs_ = be16(d, 0x0A);
    if (fs_ < 0xAC || hs + n * fs_ > d.size()) return false;
    const std::string type = trim(cstr(d, 0x0C, 0x20));
    std::vector<Field> fields;
    std::uint32_t at = 0;
    for (std::size_t i = 0; i < n; i++) {
        const std::size_t f = hs + i * fs_;
        Field x;
        x.size = be32(d, f + 0x64);
        x.name = trim(cstr(d, f + 0x8C, 0x20));
        x.at = at;
        if (x.size == 0 || x.size > 0x10000) return false;
        at += x.size;
        fields.push_back(std::move(x));
    }
    if (type.empty() || fields.empty()) return false;
    out[type] = std::move(fields);
    return true;
}

// ---- FMG (the PS3's text, version 0: big-endian, UTF-16) ----
// 0x00 0, 1 (big-endian), 0 (version), 0; 0x04 the file's size; 0x08 1, 0xFF, 0, 0; 0x0C the group count; 0x10 the
// string count; 0x14 where the string offsets are; 0x18 (kept). Then per group (a run of IDs one after the other) the
// index of its first string, its first ID and its last; the strings' offsets (0: none); the strings, each ending in a
// 16-bit 0, in the IDs' order; zeros to a 4-byte boundary. The disc's come out byte for byte.

struct Text {
    std::uint32_t id = 0;
    bool none = false;   // an ID with no string
    Bytes s;             // without its ending
};

bool is_fmg(const Bytes& f) {
    return f.size() >= 0x1C && f[0] == 0 && f[1] == 1 && f[2] == 0 && f[8] == 1 && f[9] == 0xFF &&
           be32(f, 4) == f.size();
}

bool fmg_read(const Bytes& f, std::vector<Text>& out) {
    if (!is_fmg(f)) return false;
    const std::size_t groups = be32(f, 0x0C), strings = be32(f, 0x10), offs = be32(f, 0x14);
    if (0x1C + groups * 12 > f.size() || offs + strings * 4 > f.size()) return false;
    out.clear();
    std::size_t bytes = 0;   // (a text per string at most, and their bytes kMost times the file's: groups that share
                             // strings would copy them again and again)
    for (std::size_t g = 0; g < groups; g++) {
        const std::size_t at = 0x1C + g * 12, first = be32(f, at), lo = be32(f, at + 4), hi = be32(f, at + 8);
        if (hi < lo || first + (hi - lo) >= strings || out.size() + (hi - lo) >= strings) return false;
        for (std::size_t k = 0; k <= hi - lo; k++) {
            Text t;
            t.id = std::uint32_t(lo + k);
            const std::size_t s = be32(f, offs + (first + k) * 4);
            t.none = s == 0;
            if (!t.none) {
                std::size_t e = s;
                while (e + 1 < f.size() && (f[e] || f[e + 1])) e += 2;
                bytes += e - s;
                if (e + 1 >= f.size() || bytes > kMost * f.size()) return false;
                t.s.assign(f.begin() + s, f.begin() + e);
            }
            out.push_back(std::move(t));
        }
    }
    return true;
}

// The texts in ID order; `like` the file whose header bytes are kept.
Bytes fmg_write(const std::vector<Text>& texts, const Bytes& like) {
    std::vector<std::array<std::uint32_t, 3>> groups;
    for (std::size_t k = 0; k < texts.size(); k++)
        if (!groups.empty() && groups.back()[2] + 1 == texts[k].id) groups.back()[2] = texts[k].id;
        else groups.push_back({std::uint32_t(k), texts[k].id, texts[k].id});
    const std::size_t offs = 0x1C + groups.size() * 12, data = offs + texts.size() * 4;
    Bytes out(like.begin(), like.begin() + 0x1C);
    put32(out, 0x0C, std::uint32_t(groups.size()));
    put32(out, 0x10, std::uint32_t(texts.size()));
    put32(out, 0x14, std::uint32_t(offs));
    for (const auto& g : groups)
        for (std::uint32_t v : g) add32(out, v);
    std::size_t at = data;
    for (const Text& t : texts) {
        add32(out, t.none ? 0u : std::uint32_t(at));
        if (!t.none) at += t.s.size() + 2;
    }
    for (const Text& t : texts)
        if (!t.none) {
            out.insert(out.end(), t.s.begin(), t.s.end());
            out.insert(out.end(), {0, 0});
        }
    out.resize((out.size() + 3) & ~std::size_t(3), 0);
    put32(out, 4, std::uint32_t(out.size()));
    return out;
}

// ---- Merging ----

constexpr const char* kCopies = "the others' copies are the disc's";

struct Merger {
    const Layouts& layouts;
    Result& r;
    std::string file;   // the entry being merged, for the clashes

    void clash(std::size_t kept, std::size_t lost, std::uint32_t row, std::string what) {
        r.clashes.push_back({kept, lost, file, row, std::move(what)});
    }

    // One entry taken whole: the first mod whose bytes differ from the disc's gives it.
    Bytes whole(const Bytes& disc, const std::vector<std::pair<std::size_t, const Bytes*>>& mods) {
        const Bytes* winner = nullptr;
        std::size_t by = 0;
        for (const auto& [m, data] : mods) {
            if (*data == disc) continue;
            if (!winner) {
                winner = data;
                by = m;
                r.used[m]++;
            } else if (*data != *winner) {
                clash(by, m, 0, "the whole file");
            }
        }
        return winner ? *winner : disc;
    }

    // One PARAM: false when one of the mods' isn't the disc's layout (then it is taken whole).
    bool param(const Bytes& discBytes, const std::vector<std::pair<std::size_t, const Bytes*>>& mods, Bytes& out) {
        Param disc;
        if (!param_read(discBytes, layouts, disc)) return false;
        std::vector<std::pair<std::size_t, Param>> theirs;
        for (const auto& [m, data] : mods) {
            if (*data == discBytes) continue;
            Param p;
            if (!param_read(*data, layouts, p) || p.type != disc.type || p.rowSize != disc.rowSize) return false;
            theirs.emplace_back(m, std::move(p));
        }
        if (theirs.empty()) {
            out = discBytes;
            return true;
        }
        const std::vector<Field>& fields = *disc.fields;
        const std::size_t nf = fields.size(), none = std::size_t(-1);

        // A row's key: its ID and which one of the rows with that ID it is.
        using Key = std::pair<std::uint32_t, std::uint32_t>;
        auto keys = [](const Param& p) {
            std::map<Key, std::size_t> k;
            std::map<std::uint32_t, std::uint32_t> seen;
            for (std::size_t i = 0; i < p.rows.size(); i++) k[{p.rows[i].id, seen[p.rows[i].id]++}] = i;
            return k;
        };
        const std::map<Key, std::size_t> discKeys = keys(disc);

        Param merged = disc;
        // Per row: each field's mod, then its name's.
        std::vector<std::size_t> owner(disc.rows.size() * (nf + 1), none);
        std::vector<std::size_t> removedBy(disc.rows.size(), none);
        std::map<Key, std::pair<std::size_t, Row>> added;   // rows the disc doesn't have: the mod that gave each
        std::vector<Key> addedOrder;

        // The mod that changed one of the row's values first (its name doesn't count: see below).
        auto row_owner = [&](std::size_t i) {
            for (std::size_t f = 0; f < nf; f++)
                if (owner[i * (nf + 1) + f] != none) return owner[i * (nf + 1) + f];
            return none;
        };

        for (const auto& [m, p] : theirs) {
            const std::map<Key, std::size_t> mine = keys(p);
            for (const auto& [key, at] : mine) {
                const Row& row = p.rows[at];
                const auto d = discKeys.find(key);
                if (d == discKeys.end()) {
                    const auto [it, isNew] = added.try_emplace(key, m, row);
                    if (isNew) {
                        addedOrder.push_back(key);
                        r.used[m]++;
                    } else if (it->second.second.data != row.data) {
                        clash(it->second.first, m, key.first, "the row");
                    }
                    continue;
                }
                const std::size_t i = d->second;
                const Row& base = disc.rows[i];
                Row& to = merged.rows[i];
                if (removedBy[i] != none) {
                    if (row.data != base.data) clash(removedBy[i], m, key.first, "the row");
                    continue;
                }
                for (std::size_t f = 0; f < nf; f++) {
                    const Field& fd = fields[f];
                    if (same(row.data, fd.at, base.data, fd.at, fd.size)) continue;
                    std::size_t& o = owner[i * (nf + 1) + f];
                    if (o == none) {
                        std::memcpy(&to.data[fd.at], &row.data[fd.at], fd.size);
                        o = m;
                        r.used[m]++;
                    } else if (!same(row.data, fd.at, to.data, fd.at, fd.size)) {
                        clash(o, m, key.first, fd.name);
                    }
                }
                // (A row's name is for editors: the game doesn't read it. The first mod's that changes it, and no
                // clash: mods made with other tools often name every row their own way. So a row a mod only renames
                // is one it doesn't change: a lower mod may still remove it, and rows two mods add with the same
                // values are the same row, the first one's name kept.)
                if (row.name != base.name || row.named != base.named) {
                    std::size_t& o = owner[i * (nf + 1) + nf];
                    if (o == none) {
                        to.name = row.name;
                        to.named = row.named;
                        o = m;
                    }
                }
            }
            // The disc's rows this mod doesn't have: removed, unless a mod higher up changed them.
            for (const auto& [key, i] : discKeys) {
                if (mine.count(key) || removedBy[i] != none) continue;
                if (const std::size_t o = row_owner(i); o != none) {
                    clash(o, m, key.first, "the row");
                } else {
                    removedBy[i] = m;
                    r.used[m]++;
                }
            }
        }

        // The rows: the disc's in its order, less the removed ones; the added ones where their IDs sort, when the
        // disc's rows are sorted (the game may look a row up by halving), else after them.
        std::vector<Row> rows;
        for (std::size_t i = 0; i < merged.rows.size(); i++)
            if (removedBy[i] == none) rows.push_back(std::move(merged.rows[i]));
        if (!addedOrder.empty()) {
            const bool sorted = std::is_sorted(disc.rows.begin(), disc.rows.end(),
                                               [](const Row& a, const Row& b) { return a.id < b.id; });
            std::vector<Row> extra;
            for (const Key& k : addedOrder) extra.push_back(added[k].second);
            if (sorted) {
                std::stable_sort(extra.begin(), extra.end(), [](const Row& a, const Row& b) { return a.id < b.id; });
                std::vector<Row> both;
                std::size_t e = 0;
                for (Row& row : rows) {
                    while (e < extra.size() && extra[e].id < row.id) both.push_back(std::move(extra[e++]));
                    both.push_back(std::move(row));
                }
                while (e < extra.size()) both.push_back(std::move(extra[e++]));
                rows = std::move(both);
            } else {
                for (Row& row : extra) rows.push_back(std::move(row));
            }
        }
        merged.rows = std::move(rows);
        return param_write(merged, out);
    }

    // One FMG: by ID, a text the first mod's that changes it, added or removed as the mods do. False when one of the
    // mods' isn't an FMG.
    bool text(const Bytes& discBytes, const std::vector<std::pair<std::size_t, const Bytes*>>& mods, Bytes& out) {
        std::vector<Text> disc;
        if (!fmg_read(discBytes, disc)) return false;
        std::map<std::uint32_t, Text> merged;
        std::map<std::uint32_t, std::size_t> owner;   // the mod that gave each ID's text (or removed it)
        for (const Text& t : disc) merged.emplace(t.id, t);
        const std::map<std::uint32_t, Text> base = merged;
        std::set<std::uint32_t> removed;
        for (const auto& [m, data] : mods) {
            if (*data == discBytes) continue;
            std::vector<Text> theirs;
            if (!fmg_read(*data, theirs)) return false;
            std::set<std::uint32_t> has;
            for (const Text& t : theirs) {
                has.insert(t.id);
                const auto b = base.find(t.id);
                if (b != base.end() && b->second.none == t.none && b->second.s == t.s) continue;   // (unchanged)
                const auto o = owner.find(t.id);
                if (o == owner.end()) {
                    merged[t.id] = t;
                    owner[t.id] = m;
                    r.used[m]++;
                } else if (removed.count(t.id) || merged[t.id].none != t.none || merged[t.id].s != t.s) {
                    clash(o->second, m, t.id, "its text");
                }
            }
            for (const auto& [id, t] : base) {
                if (has.count(id)) continue;
                if (const auto o = owner.find(id); o == owner.end()) {
                    owner[id] = m;
                    removed.insert(id);
                    r.used[m]++;
                } else if (!removed.count(id)) {
                    clash(o->second, m, id, "its text");
                }
            }
        }
        std::vector<Text> texts;
        for (auto& [id, t] : merged)
            if (!removed.count(id)) texts.push_back(std::move(t));
        out = fmg_write(texts, discBytes);
        return true;
    }

    // One entry or loose file: a PARAM merged by value, an FMG by text, anything else taken whole.
    Bytes entry(const Bytes& disc, const std::vector<std::pair<std::size_t, const Bytes*>>& mods) {
        bool changed = false;
        for (const auto& [m, data] : mods) changed = changed || *data != disc;
        if (!changed) return disc;
        Bytes out;
        const std::vector<std::size_t> usedBefore = r.used;
        const std::size_t clashesBefore = r.clashes.size();
        if (is_fmg(disc) ? text(disc, mods, out) : param(disc, mods, out)) return out;
        r.used = usedBefore;   // (another layout: the counts and clashes of the try are dropped)
        r.clashes.resize(clashesBefore);
        return whole(disc, mods);
    }
};

// A name for the log: the entry's, when it is plain ASCII (the text archives' are in Japanese), else its place.
std::string entry_label(const std::string& name, std::size_t index) {
    const std::string b = base_name(name);
    for (const char c : b)
        if (static_cast<unsigned char>(c) >= 0x80) return "entry " + std::to_string(index + 1);
    return b;
}

}  // namespace

int npc_param_version(const Bytes& file) {
    Bytes plain;
    const Bytes& b = is_dcx(file) && undcx(file, plain) ? plain : file;
    Bytes head;
    std::vector<BndFile> files;
    if (!bnd_read(b, head, files)) return -1;
    for (const BndFile& f : files)
        if (lower(base_name(f.name)) == "npcparam.param" && f.data.size() >= 0x0A) return be16(f.data, 0x08);
    return -1;
}

bool read_layouts(const Bytes& file, Layouts& out) {
    Bytes plain;
    const Bytes& b = is_dcx(file) && undcx(file, plain) ? plain : file;
    Bytes head;
    std::vector<BndFile> files;
    if (!bnd_read(b, head, files)) return paramdef_read(b, out);
    bool any = false;
    for (const BndFile& f : files) any = paramdef_read(f.data, out) || any;
    return any;
}

bool merge(const Bytes& discFile, const std::vector<Bytes>& modFiles, const Layouts& layouts, Result& r) {
    r = Result{};
    r.used.assign(modFiles.size(), 0);
    // A mod whose file is the disc's changes nothing (a copy kept beside its other files): it doesn't count, so it
    // can't hide another mod's file either. Found as the files are first (so a copy hides nothing even when another
    // mod's file can't be unpacked), then once unpacked (a copy packed another way).
    r.copies.assign(modFiles.size(), false);
    std::vector<std::size_t> changing;
    for (std::size_t m = 0; m < modFiles.size(); m++)
        if (modFiles[m] == discFile) r.copies[m] = true;
        else changing.push_back(m);
    const auto take_whole = [&](std::size_t m, std::string why) {
        std::vector<bool> copies = std::move(r.copies);
        auto twice = std::move(r.twice);
        r = Result{};
        r.used.assign(modFiles.size(), 0);
        r.copies = std::move(copies);
        r.twice = std::move(twice);
        r.used[m] = 1;
        r.whole = m;
        r.why = std::move(why);
        r.out = modFiles[m];
        return true;
    };
    if (changing.empty()) return take_whole(0, "every copy is the disc's");
    if (changing.size() == 1) return take_whole(changing[0], kCopies);

    const bool dcx = is_dcx(discFile);
    Bytes disc;
    if (dcx ? !undcx(discFile, disc) : (disc = discFile, false)) {
        r.error = "the disc's file can't be unpacked";
        return false;
    }
    std::vector<Bytes> mods(modFiles.size());
    for (std::size_t m = 0; m < modFiles.size(); m++)
        if (r.copies[m]) mods[m] = disc;
        else if (is_dcx(modFiles[m]) ? !undcx(modFiles[m], mods[m]) : (mods[m] = modFiles[m], false)) {
            r.error = "mod " + std::to_string(m + 1) + "'s file can't be unpacked";
            return false;
        }
    changing.clear();
    for (std::size_t m = 0; m < mods.size(); m++)
        if (mods[m] == disc) r.copies[m] = true;
        else changing.push_back(m);
    if (changing.empty()) return take_whole(0, "every copy is the disc's");
    if (changing.size() == 1) return take_whole(changing[0], kCopies);

    Merger mg{layouts, r, ""};
    Bytes plain;
    Bytes head;
    std::vector<BndFile> discFiles;
    if (bnd_read(disc, head, discFiles)) {
        // Each entry on its own, found by its file name (any case): mods' tools often write another folder in
        // the names ("Msg/Data/" for the disc's "Msg/Data_NA_ENGLISH/"). By the whole name when the disc's archive
        // has a file name twice.
        std::set<std::string> seenNames;
        bool byFile = true;
        for (const BndFile& d : discFiles) byFile = seenNames.insert(lower(base_name(d.name))).second && byFile;
        const auto key_of = [byFile](const std::string& name) { return lower(byFile ? base_name(name) : name); };
        std::vector<std::map<std::string, BndFile>> theirs(mods.size());
        for (std::size_t m = 0; m < mods.size(); m++) {
            Bytes h;
            std::vector<BndFile> files;
            if (!bnd_read(mods[m], h, files)) {
                r.error = "mod " + std::to_string(m + 1) + "'s file isn't an archive like the disc's";
                return false;
            }
            for (BndFile& f : files) {
                std::string key = key_of(f.name), name = f.name;
                if (!theirs[m].emplace(std::move(key), std::move(f)).second) r.twice.emplace_back(m, std::move(name));
            }
        }
        // A param archive: its params merged by value, an entry a mod adds added. Any other archive (text, an
        // equipment piece) is merged only as far as it is safe: no mod adds or removes entries (a mod that swaps a
        // model for another does), and no two change the same entry, unless it is text (merged by ID). Otherwise the
        // first mod that changes it gives the whole file.
        Param probe;
        const bool params = std::any_of(discFiles.begin(), discFiles.end(),
                                        [&](const BndFile& f) { return param_read(f.data, layouts, probe); });
        std::set<std::string> discNames;
        for (const BndFile& d : discFiles) discNames.insert(key_of(d.name));
        // In a param archive, an entry of a mod's that the disc's doesn't have by name, with the ID of one of the
        // disc's that the mod lacks by name, is that one renamed (a kit mod made its NA archive from the disc's
        // other one: its entry 0x13 is TalkParam.param, the disc's TalkParamNA.param). The game finds an entry by
        // its ID or place, not its name, so it is merged as that one, under the disc's name.
        if (params)
            for (std::size_t m = 0; m < mods.size(); m++) {
                std::vector<std::pair<std::string, std::string>> renamed;   // its name -> the disc's
                for (const auto& [key, f] : theirs[m]) {
                    if (discNames.count(key)) continue;
                    std::vector<std::string> to;
                    for (const BndFile& d : discFiles)
                        if (d.id == f.id && !theirs[m].count(key_of(d.name))) to.push_back(key_of(d.name));
                    if (to.size() == 1) renamed.emplace_back(key, to[0]);
                }
                for (const auto& [from, to] : renamed) {
                    if (theirs[m].count(to)) continue;   // (two of its entries with that ID: the first one)
                    auto node = theirs[m].extract(from);
                    node.key() = to;
                    theirs[m].insert(std::move(node));
                }
            }
        if (!params)
            for (const std::size_t m : changing) {
                std::set<std::string> names;
                for (const auto& [key, f] : theirs[m]) names.insert(key);
                if (names != discNames) return take_whole(changing[0], "a mod adds or removes files in it");
            }
        std::vector<BndFile> out;
        std::set<std::string> known;
        for (std::size_t i = 0; i < discFiles.size(); i++) {
            const BndFile& d = discFiles[i];
            const std::string key = key_of(d.name);
            known.insert(key);
            std::vector<std::pair<std::size_t, const Bytes*>> versions;
            for (std::size_t m = 0; m < mods.size(); m++)
                if (const auto it = theirs[m].find(key); it != theirs[m].end())
                    versions.emplace_back(m, &it->second.data);
            if (!params && !is_fmg(d.data)) {
                const Bytes* one = nullptr;
                for (const auto& [m, data] : versions) {
                    if (*data == d.data) continue;
                    if (one && *one != *data)
                        return take_whole(changing[0], "two mods change " + entry_label(d.name, i) + " in it");
                    one = data;
                }
            }
            mg.file = entry_label(d.name, i);
            BndFile f = d;
            f.data = mg.entry(d.data, versions);
            out.push_back(std::move(f));
        }
        // Entries the disc's archive doesn't have: the first mod's that has one gives it, unless its ID is another
        // entry's (two entries with one ID: which one the game would get isn't known). That one is left out.
        std::set<std::uint32_t> ids;
        for (const BndFile& f : out) ids.insert(f.id);
        for (std::size_t m = 0; m < mods.size(); m++)
            for (const auto& [key, f] : theirs[m]) {
                if (known.count(key)) continue;
                if (!ids.insert(f.id).second) {
                    r.leftOut.emplace_back(m, base_name(f.name) + ", ID " + std::to_string(f.id));
                    continue;
                }
                known.insert(key);
                out.push_back(f);
                r.used[m]++;
                for (std::size_t later = m + 1; later < mods.size(); later++)
                    if (const auto it = theirs[later].find(key); it != theirs[later].end() && it->second.data != f.data)
                        r.clashes.push_back({m, later, base_name(f.name), 0, "the whole file"});
            }
        plain = bnd_write(head, out);
    } else {
        Param probe;
        if (!param_read(disc, layouts, probe)) {
            r.error = "the disc's file isn't a param file this knows";
            return false;
        }
        std::vector<std::pair<std::size_t, const Bytes*>> versions;
        for (std::size_t m = 0; m < mods.size(); m++) versions.emplace_back(m, &mods[m]);
        plain = mg.entry(disc, versions);
    }
    if (dcx ? !dflt(plain, r.out) : (r.out = std::move(plain), false)) {
        r.error = "the merged file can't be packed";
        return false;
    }
    return true;
}

namespace {

fs::path disc_usrdir() {
    const char* root = std::getenv("PS3_VFS_ROOT");
    if (!root || !*root) return {};
    std::error_code ec;
    for (const fs::path& p : {from_utf8(root) / "PS3_GAME" / "USRDIR", from_utf8(root) / "USRDIR"})
        if (fs::is_directory(p, ec)) return p;
    return {};
}

// Removes the folder's files that `keep` doesn't name (below the folder, '/', lowercase), and the folders left empty.
void prune(const fs::path& dir, const std::set<std::string>& keep) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    std::vector<fs::path> gone;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
        if (it->is_regular_file(ec) && !keep.count(lower(utf8(fs::relative(it->path(), dir, ec)))))
            gone.push_back(it->path());
    for (const fs::path& p : gone) fs::remove(p, ec);
    for (int pass = 0; pass < 8; pass++) {
        std::vector<fs::path> empty;
        for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec))
            if (it->is_directory(ec) && fs::is_empty(it->path(), ec)) empty.push_back(it->path());
        if (empty.empty()) break;
        for (const fs::path& p : empty) fs::remove(p, ec);
    }
}

std::string join_names(const std::vector<std::string>& names) {
    std::string s;
    for (std::size_t i = 0; i < names.size(); i++) s += (i ? ", " : "") + names[i];
    return s;
}

// A mod's copy of a shared file.
struct Have {
    std::size_t mod;   // its place in mods::in_use
    fs::path path;
    std::string rel;   // below its root, '/'
};

// What one shared file came to at a start: whether a file was written for it, the log's lines, the clashes by pair
// of mods, the line for "the first mod's, as before" (the summary's), and the mod whose file is used because the
// copies above it are the disc's (another summary's). `retry`: it came from a file that couldn't be read or written
// (a full disk, a file another program holds) or without the param layouts, so it isn't kept in list.txt and the
// next start tries again.
struct Outcome {
    std::string key;
    bool file = false, retry = false;
    std::uint64_t size = 0;   // the file written (file): a start trusts it only at this size
    std::string before, under;
    std::vector<std::string> lines;
    std::vector<std::pair<std::pair<std::string, std::string>, std::size_t>> pairs;
};

// list.txt: per file, "<rel lowercase>\t<key>\t<0 or 1>\t<before>\t<lines, kSep2 between>\t<pairs: lost kSep kept
// kSep n, kSep2 between>\t<under>\t<the written file's size>". The key: kListVersion (a new one when what a file
// comes to changes, so each file is merged again), the disc file's size and time, and each mod's name, file and its
// size and time.
constexpr const char* kListVersion = "merge 4";
constexpr char kSep = '\x1E', kSep2 = '\x1F';

std::string stamp(const fs::path& p) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec) return {};
    const auto t = fs::last_write_time(p, ec);
    if (ec) return {};
    return std::to_string(size) + " " + std::to_string(static_cast<long long>(t.time_since_epoch().count()));
}

std::vector<std::string> split_on(const std::string& s, char c) {
    std::vector<std::string> out;
    if (s.empty()) return out;
    std::size_t at = 0;
    for (;;) {
        const std::size_t e = s.find(c, at);
        out.push_back(s.substr(at, e == std::string::npos ? std::string::npos : e - at));
        if (e == std::string::npos) return out;
        at = e + 1;
    }
}

}  // namespace

// The disc's own spelling of a path below USRDIR ('/'): a mod's may differ in case, which Linux tells apart. The
// disc's file and the merged one are named so (and mods_split.cpp's derived ones). Each folder is listed once a start
// (`listed`: the disc's folder, '/', -> its names by their lowercase). "" when the disc has no such file.
std::string disc_spelling(const fs::path& usr, const std::string& rel, Listed& listed) {
    std::string at;
    for (const std::string& part : split_on(rel, '/')) {
        const auto [names, isNew] = listed.try_emplace(at);
        if (isNew) {
            std::error_code ec;
            for (auto it = fs::directory_iterator(at.empty() ? usr : usr / from_utf8(at), ec);
                 !ec && it != fs::directory_iterator(); it.increment(ec)) {
                const std::string name = utf8(it->path().filename());
                names->second.emplace(lower(name), name);
            }
        }
        const auto name = names->second.find(lower(part));
        if (name == names->second.end()) return {};
        at += (at.empty() ? "" : "/") + name->second;
    }
    return at;
}

namespace {

std::map<std::string, Outcome> read_list(const fs::path& p) {
    std::map<std::string, Outcome> out;
    std::ifstream f(p, std::ios::binary);
    std::string line;
    while (std::getline(f, line)) {
        const std::vector<std::string> parts = split_on(line, '\t');
        if (parts.size() != 8) continue;
        Outcome o;
        o.key = parts[1];
        o.file = parts[2] == "1";
        o.before = parts[3];
        o.lines = split_on(parts[4], kSep2);
        for (const std::string& pair : split_on(parts[5], kSep2)) {
            const std::vector<std::string> v = split_on(pair, kSep);
            if (v.size() == 3) o.pairs.push_back({{v[0], v[1]}, std::size_t(std::strtoull(v[2].c_str(), nullptr, 10))});
        }
        o.under = parts[6];
        o.size = std::strtoull(parts[7].c_str(), nullptr, 10);
        out[parts[0]] = std::move(o);
    }
    return out;
}

void write_list(const fs::path& p, const std::map<std::string, Outcome>& list) {
    std::string s;
    for (const auto& [rel, o] : list) {
        s += rel + "\t" + o.key + "\t" + (o.file ? "1" : "0") + "\t" + o.before + "\t";
        for (std::size_t i = 0; i < o.lines.size(); i++) s += (i ? std::string(1, kSep2) : "") + o.lines[i];
        s += "\t";
        for (std::size_t i = 0; i < o.pairs.size(); i++)
            s += (i ? std::string(1, kSep2) : "") + o.pairs[i].first.first + kSep + o.pairs[i].first.second + kSep +
                 std::to_string(o.pairs[i].second);
        s += "\t" + o.under + "\t" + std::to_string(o.size) + "\n";
    }
    write_file(p, Bytes(s.begin(), s.end()));
}

// One shared file, merged (or one mod's taken whole) into outFile when the game should read that and not the first
// mod's.
Outcome merge_one(const std::string& rel, const fs::path& discFile, const std::vector<Have>& have,
                  const std::vector<std::string>& names, const Layouts& layouts, const fs::path& outFile) {
    Outcome o;
    Bytes disc;
    std::vector<Bytes> theirs(have.size());
    std::vector<bool> got(have.size(), false);
    bool discRead = false, readAll = false;
    Result r;
    bool merged = false;
    std::string error = "a file can't be read";
    // (a made-up file can still ask for more memory than there is: then this file isn't merged, the others are)
    try {
        discRead = read_file(discFile, disc);
        readAll = discRead;
        for (std::size_t k = 0; k < have.size(); k++) {
            got[k] = read_file(have[k].path, theirs[k]);
            readAll = got[k] && readAll;
        }
        if (readAll) {
            merged = merge(disc, theirs, layouts, r);
            error = r.error;
        }
    } catch (const std::exception& e) {
        r = Result{};
        error = std::string(readAll ? "it can't be merged: " : "a file can't be read: ") + e.what();
        o.retry = true;
    }
    // (An entry's name is a mod's bytes: shown without control characters, which would break list.txt's lines.)
    const auto shown_name = [](std::string s) {
        for (char& c : s)
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = '?';
        return s;
    };
    for (std::size_t i = 0; i < r.twice.size() && i < 12; i++)
        o.lines.push_back("[mods] " + rel + ": " + names[r.twice[i].first] + "'s has " + shown_name(r.twice[i].second) +
                          " twice: the first one is merged");
    if (r.twice.size() > 12)
        o.lines.push_back("[mods]   ... and " + std::to_string(r.twice.size() - 12) + " more entries twice");
    // When the game gets the w-th mod's file whole: each other mod whose file changes something else lost to it,
    // once for the file (the Mods window's "replaced by" note).
    const auto lost_to = [&](std::size_t w) {
        std::map<std::pair<std::string, std::string>, std::size_t> pairs;
        for (std::size_t k = 0; k < have.size(); k++) {
            const bool copy = k < r.copies.size() ? r.copies[k] : discRead && theirs[k] == disc;
            if (k != w && !copy && theirs[k] != theirs[w]) pairs[{names[k], names[w]}]++;
        }
        o.pairs.assign(pairs.begin(), pairs.end());
    };
    if (!merged) {
        o.retry = o.retry || !readAll;
        // The first mod whose file isn't the disc's, whole (as merge's take_whole): a copy of the disc's above it
        // would hide its changes. Written here only when that isn't the first mod's, which the game gets anyway.
        std::size_t w = 0;
        if (discRead)
            for (std::size_t k = 0; k < have.size(); k++) {
                const bool copy = k < r.copies.size() ? r.copies[k] : theirs[k] == disc;
                if (got[k] && !copy) {
                    w = k;
                    break;
                }
            }
        if (w != 0) {
            o.file = write_file(outFile, theirs[w]);
            if (o.file) {
                o.size = theirs[w].size();
                o.lines.push_back("[mods] " + rel + ": not merged (" + error + "): " + names[w] + "'s is used whole");
                lost_to(w);
                return o;
            }
            o.retry = true;
        }
        o.lines.push_back("[mods] " + rel + ": not merged (" + error + "): " + names[0] + "'s is used whole");
        lost_to(0);
        return o;
    }
    if (r.whole != std::size_t(-1)) {
        // One mod's file, whole: written here only when a mod above it has a copy of the disc's, which the game
        // would get otherwise.
        lost_to(r.whole);
        if (r.whole == 0) {
            o.before = rel + " (" + r.why + ")";
            return o;
        }
        o.file = write_file(outFile, r.out);
        o.size = r.out.size();
        if (!o.file) {
            o.retry = true;
            o.lines.push_back("[mods] " + rel + ": " + names[r.whole] + "'s can't be written in the merged files' "
                              "folder: " + names[0] + "'s is used");
            lost_to(0);
        } else if (r.why == kCopies) {
            o.under = names[r.whole];
        } else {
            o.lines.push_back("[mods] " + rel + ": " + names[r.whole] + "'s, whole (" + r.why + ")");
        }
        return o;
    }
    if (!write_file(outFile, r.out)) {
        o.retry = true;
        o.lines.push_back("[mods] " + rel + ": the merged file can't be written: " + names[0] + "'s is used whole");
        lost_to(0);
        return o;
    }
    o.file = true;
    o.size = r.out.size();
    std::string counts;
    for (std::size_t k = 0; k < have.size(); k++)
        counts += (k ? ", " : "") + names[k] + " " + std::to_string(r.used[k]);
    o.lines.push_back("[mods] " + rel + ": merged from " + join_names(names) + " (changes used: " + counts + ")" +
                      (r.clashes.empty() ? std::string()
                                         : ", " + std::to_string(r.clashes.size()) +
                                               " values that two change: the higher one's kept"));
    const std::size_t shown = 12;
    for (std::size_t c = 0; c < r.clashes.size() && c < shown; c++) {
        const Clash& x = r.clashes[c];
        const std::string where = x.what == "the whole file" ? std::string("(whole)")
                                  : x.what == "its text"     ? "text " + std::to_string(x.row)
                                                             : "row " + std::to_string(x.row) + " " + x.what;
        o.lines.push_back("[mods]   " + shown_name(x.file) + (x.file.empty() ? "" : " ") + where + ": " + names[x.kept] +
                          "'s kept, " + names[x.lost] + "'s left out");
    }
    if (r.clashes.size() > shown)
        o.lines.push_back("[mods]   ... and " + std::to_string(r.clashes.size() - shown) + " more");
    for (std::size_t i = 0; i < r.leftOut.size() && i < shown; i++)
        o.lines.push_back("[mods]   " + shown_name(r.leftOut[i].second) + ": " + names[r.leftOut[i].first] +
                          "'s left out, as another entry has that ID");
    if (r.leftOut.size() > shown)
        o.lines.push_back("[mods]   ... and " + std::to_string(r.leftOut.size() - shown) + " more left out");
    std::map<std::pair<std::string, std::string>, std::size_t> pairs;
    for (const Clash& x : r.clashes) pairs[{names[x.lost], names[x.kept]}]++;
    o.pairs.assign(pairs.begin(), pairs.end());
    return o;
}

}  // namespace

fs::path folder() {
    if (const char* given = std::getenv("DES_MODS_MERGE_DIR"); given && *given) return from_utf8(given);
    const fs::path data = report::data_dir();
    return data.empty() ? fs::path() : data / "mod_merged";
}

void run() {
    const auto& inUse = mods::in_use();
    const fs::path dir = folder();
    if (dir.empty()) return;
    const fs::path files = dir / "files", clashFile = dir / "clashes.txt";
    std::error_code ec;
    if (inUse.size() < 2) {
        prune(files, {});
        fs::remove(clashFile, ec);
        fs::remove(dir / "list.txt", ec);
        return;
    }
    if (const char* v = std::getenv("DES_MODS_MERGE"); v && std::strcmp(v, "0") == 0) {
        std::fprintf(stderr, "[mods] shared files: not merged (DES_MODS_MERGE=0), the first mod's used whole\n");
        prune(files, {});
        fs::remove(clashFile, ec);
        return;
    }
    const fs::path usr = disc_usrdir();
    if (usr.empty()) return;
    const auto started = std::chrono::steady_clock::now();

    // The shared kinds of files each mod has (by their path below USRDIR, lowercase), in the mods' order.
    std::map<std::string, std::vector<Have>> owners;
    for (std::size_t m = 0; m < inUse.size(); m++) {
        const mods::Mod& mod = inUse[m];
        if (mod.root.empty()) continue;
        for (auto it = fs::recursive_directory_iterator(mod.root, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            const std::string rel = utf8(fs::relative(it->path(), mod.root, ec));
            if (!mods::merged_file(rel)) continue;
            std::vector<Have>& list = owners[lower(rel)];
            if (!list.empty() && list.back().mod == m) {
                // Two of its files whose paths differ only in case (Linux keeps both): the one that sorts first, byte
                // by byte, on every system, and the mod counted once.
                Have& was = list.back();
                const std::string other = rel < was.rel ? was.rel : rel;
                if (rel < was.rel) was = {m, it->path(), rel};
                std::fprintf(stderr, "[mods] %s: %s and %s differ only in case: %s is merged\n", mod.name.c_str(),
                             was.rel.c_str(), other.c_str(), was.rel.c_str());
                continue;
            }
            list.push_back({m, it->path(), rel});
        }
    }

    Layouts layouts;
    bool layoutsRead = false;
    // What one file came to, kept in list.txt with its inputs' sizes and times (key), so a later start with the same
    // files reads none of them again.
    std::map<std::string, Outcome> before = read_list(dir / "list.txt"), now;
    std::set<std::string> written;
    std::map<std::pair<std::string, std::string>, std::size_t> pairs;   // (lost, kept) -> values
    std::size_t merged = 0, read = 0;
    std::vector<std::string> asBefore;   // files the first mod gives whole, as without merging: one line for all
    std::map<std::string, std::vector<std::string>> under;   // a mod's files used under copies of the disc's
    Listed listed;   // (disc_spelling's)
    for (const auto& [low, have] : owners) {
        if (have.size() < 2) continue;
        const std::string rel = disc_spelling(usr, have[0].rel, listed);
        if (rel.empty()) continue;
        const fs::path discFile = usr / from_utf8(rel), outFile = files / from_utf8(rel);
        const std::string discStamp = stamp(discFile);
        if (discStamp.empty()) continue;
        std::vector<std::string> names;
        std::string key = std::string(kListVersion) + kSep + discStamp;
        for (const Have& h : have) {
            names.push_back(inUse[h.mod].name);
            key += kSep + names.back() + kSep + utf8(h.path) + kSep + stamp(h.path);
        }
        Outcome o;
        const auto old = before.find(low);
        // (A file written before is trusted at the size it had then: one cut short is merged again.)
        const auto written_ok = [&](const Outcome& was) {
            if (!was.file) return true;
            const std::uintmax_t size = fs::file_size(outFile, ec);
            return !ec && size == was.size;
        };
        if (old != before.end() && old->second.key == key && written_ok(old->second)) {
            o = old->second;
        } else {
            read++;
            o.key = key;
            if (!layoutsRead) {
                layoutsRead = true;
                Bytes defs;
                for (const char* name : {"paramdef/paramdef.paramdefbnd.dcx", "paramdef/paramdef.paramdefbnd"})
                    if (read_file(usr / name, defs) && read_layouts(defs, layouts)) break;
                if (layouts.empty())
                    std::fprintf(stderr, "[mods] params: the disc's param layouts (paramdef) can't be read: files "
                                         "that hold params are taken whole\n");
            }
            o = merge_one(rel, discFile, have, names, layouts, outFile);
            o.key = key;
            o.retry = o.retry || layouts.empty();
        }
        for (const std::string& line : o.lines) std::fprintf(stderr, "%s\n", line.c_str());
        if (!o.before.empty()) asBefore.push_back(o.before);
        if (!o.under.empty()) under[o.under].push_back(rel);
        for (const auto& [pair, n] : o.pairs) pairs[pair] += n;
        if (o.file) {
            written.insert(low);
            merged++;
        }
        if (!o.retry) now[low] = std::move(o);
    }
    prune(files, written);
    write_list(dir / "list.txt", now);
    if (!asBefore.empty()) {
        const std::string more = asBefore.size() > 1 ? ", " + asBefore[1] + (asBefore.size() > 2 ? ", ..." : "") : "";
        std::fprintf(stderr, "[mods] %zu shared file%s not merged, the first mod's used whole: %s%s\n",
                     asBefore.size(), asBefore.size() == 1 ? "" : "s", asBefore[0].c_str(), more.c_str());
    }

    for (const auto& [mod, rels] : under)
        std::fprintf(stderr, "[mods] %zu file%s of %s used, as the mods above it have the disc's own copies: %s%s\n",
                     rels.size(), rels.size() == 1 ? "" : "s", mod.c_str(), rels[0].c_str(),
                     rels.size() > 1 ? ", ..." : "");

    std::string s;
    for (const auto& [pair, n] : pairs) s += pair.first + "\t" + pair.second + "\t" + std::to_string(n) + "\n";
    if (s.empty()) fs::remove(clashFile, ec);
    else write_file(clashFile, Bytes(s.begin(), s.end()));

    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (!merged) {
        if (read) std::fprintf(stderr, "[mods] shared files: none to give (%zu read now, %.2f s)\n", read, secs);
        return;
    }
    const char* given = std::getenv("PS3_VFS_MODS");
    const std::string list = utf8(files) + (given && *given ? std::string("|") + given : std::string());
    ps3_setenv("PS3_VFS_MODS", list.c_str());
    std::fprintf(stderr, "[mods] shared files: %zu given ahead of the mods (%zu read now, %.2f s), from %s\n", merged,
                 read, secs, utf8(files).c_str());
}

std::vector<Pair> last_clashes() {
    std::vector<Pair> out;
    const fs::path dir = folder();
    if (dir.empty()) return out;
    std::ifstream f(dir / "clashes.txt", std::ios::binary);
    std::string line;
    while (std::getline(f, line)) {
        const std::size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
        if (b == std::string::npos) continue;
        out.push_back({line.substr(0, a), line.substr(a + 1, b - a - 1),
                       std::size_t(std::strtoull(line.c_str() + b + 1, nullptr, 10))});
    }
    return out;
}

}  // namespace ui::mods_merge

// des_ui.h: for des_vram.cpp, after the mods in use are known and before the game opens a file. Nothing thrown gets
// past this C hook: PS3_VFS_MODS is set last, so after a throw the first mod gives each file whole, as before.
extern "C" void des_ui_mods_merge(void) {
    if (const char* v = std::getenv("DES_UI"); v && !std::strcmp(v, "0")) return;
    try {
        ui::mods_merge::run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[mods] shared files: not merged (%s), the first mod's used whole\n", e.what());
    } catch (...) {
        std::fprintf(stderr, "[mods] shared files: not merged (an error), the first mod's used whole\n");
    }
}

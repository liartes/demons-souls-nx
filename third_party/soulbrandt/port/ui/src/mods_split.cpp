// Written for Demon's Souls. Mod textures past the game's memory (docs/184 stage 3a, docs/185 8.2): when a mod's
// texture is bigger than the disc's texture of the same name, the game gets a stand-in at the disc's size, and the
// renderer draws the mod's full texture in its place. So the game's video memory and file loader need only what the
// disc's textures need, whatever size the mod's are.
//
// At each start, for the mods in use (mods.cpp's in_use), each file that holds textures and that the game would get
// from a mod (the first mod that has it) is read, when the disc has the same file:
//   - a TPF (x.tpf.dcx, x.tpf), or a BND3 archive with TPFs in it (parts, characters, objects, cutscenes, effects:
//     x.partsbnd.dcx and the like);
//   - each DXT1, DXT3 or DXT5 texture in it (not cube maps) that is bigger than the disc's of the same name, in the
//     same file, gets its top mip levels dropped until it is no bigger. The bytes are the mod texture's own smaller
//     levels, copied; nothing is encoded again. A texture with no level that small is left as it is;
//   - the mod's full texture goes to the store as a DDS, named after the stand-in as the renderer's texture pack
//     names a texture (ps3recomp rsx_texture_pack.h: <w>x<h>_<class>_<hash of level 0>.dds);
//   - the file with its stand-ins is written to the derived folder, packed as a DFLT DCX when the mod's was a DCX.
// The files two mods both change (mods_merge.cpp) are merged first, and the merged files count here as the first
// mod's: an equipment piece the merge gave is split like any other, and the mods' own copies of it are left alone.
// The derived folder goes first in PS3_VFS_MODS, so the game opens the stand-ins; RSX_TEXTURE_PACK names the store,
// so the renderer draws the full textures. With the store off the game draws the stand-ins: the mod's own smaller
// levels. The legacy renderer has no texture pack: on that route (known once the settings are applied) undo() takes
// the derived folder out again, and the game loads the mods' textures whole, as before. Not when RSX_TEXTURE_PACK is
// set already (another pack): the store would not be drawn.
//
// Kept in <data folder>\mod_textures: files\ (laid out as USRDIR is), store\ and list.txt, one line per mod file
// read, so a later start reads only the files that changed. Files of the folder that no line names any more are
// removed (a mod turned off, or changed).
//
// Knobs: DES_MODS_SPLIT=0 gives the game the mods' textures as they are; DES_MODS_SPLIT_DIR=<folder> keeps the
// derived files elsewhere (a test's).
#include "mods_split.hpp"

#include "mods.hpp"
#include "mods_merge.hpp"
#include "path_utf8.hpp"
#include "report.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

#include <stb_image.h>   // stbi_zlib_decode_* (stb_impl.cpp)

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len,
                                             int quality);   // stb_image_write.h (stb_impl.cpp)
extern "C" void ps3_setenv(const char* name, const char* value);   // ps3recomp: the runtime's environment

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

namespace ui::mods_split {
namespace {

// ---- Bytes ----

std::uint32_t be32(const Bytes& b, std::size_t at) {
    return std::uint32_t(b[at]) << 24 | std::uint32_t(b[at + 1]) << 16 | std::uint32_t(b[at + 2]) << 8 | b[at + 3];
}
void put32(Bytes& b, std::size_t at, std::uint32_t v) {
    b[at] = std::uint8_t(v >> 24);
    b[at + 1] = std::uint8_t(v >> 16);
    b[at + 2] = std::uint8_t(v >> 8);
    b[at + 3] = std::uint8_t(v);
}
void add32(Bytes& b, std::uint32_t v) {
    b.resize(b.size() + 4);
    put32(b, b.size() - 4, v);
}
void add_le32(Bytes& b, std::uint32_t v) {
    for (int i = 0; i < 4; i++) b.push_back(std::uint8_t(v >> (8 * i)));
}
void pad_to(Bytes& b, std::size_t align) {
    while (b.size() % align) b.push_back(0);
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

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}
bool ends_with(const std::string& s, const char* tail) {
    const std::size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

// ---- DCX: the game's compressed files ----
// "DCX\0" at 0, "DCS\0" at 0x18 with the unpacked and packed sizes, "DCP\0" at 0x24 with the kind at 0x28, "DCA\0"
// at 0x44 with the data's offset from it. DFLT: one zlib stream. EDGE: a table ("EgdT" at 0x4C) of 64 KB chunks,
// each raw deflate or stored.

// The readers below take mods' files, which anyone can make (the same checks as mods_merge.cpp's): past the bounds
// checks, what a file's parts add up to (an archive's entries, a TPF's textures, an EDGE file's chunks) is held to
// kMost times its size, and a name is read up to kName bytes.
constexpr std::size_t kMost = 2, kName = 0x400;

std::string cstr(const Bytes& b, std::size_t at, std::size_t max) {
    std::string s;
    for (std::size_t i = at; i < b.size() && i < at + max && b[i]; i++) s.push_back(char(b[i]));
    return s;
}

bool undcx(const Bytes& b, Bytes& out) {
    if (b.size() < 0x50 || std::memcmp(b.data(), "DCX\0", 4) != 0 || std::memcmp(&b[0x44], "DCA\0", 4) != 0)
        return false;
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

// Laid out as the game's archives are (and mods_merge.cpp's): the header's size field is where the names end, and
// each entry starts at a 16-byte boundary, zeros between.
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

// ---- TPF (the PS3's: big-endian, 0x20-byte entries, data at 128-byte boundaries) ----

struct Texture {
    std::uint8_t fmt = 0, cube = 0, mips = 0, flags = 0;
    std::uint32_t w = 0, h = 0;
    std::uint32_t u1 = 0, u2 = 0, u3 = 0;
    std::string name;
    Bytes data;
};

bool tpf_read(const Bytes& t, std::uint32_t& flags, std::vector<Texture>& out) {
    if (t.size() < 0x10 || std::memcmp(t.data(), "TPF\0", 4) != 0) return false;
    const std::uint32_t n = be32(t, 8);
    if (n > 100000 || 0x10 + std::size_t(n) * 0x20 > t.size()) return false;
    flags = be32(t, 0xC);
    out.clear();
    std::size_t total = 0;
    for (std::uint32_t i = 0; i < n; i++) {
        const std::size_t e = 0x10 + std::size_t(i) * 0x20;
        Texture x;
        const std::size_t off = be32(t, e), size = be32(t, e + 4), noff = be32(t, e + 24);
        x.fmt = t[e + 8];
        x.cube = t[e + 9];
        x.mips = t[e + 10];
        x.flags = t[e + 11];
        x.w = be32(t, e + 12) >> 16;
        x.h = be32(t, e + 12) & 0xFFFF;
        x.u1 = be32(t, e + 16);
        x.u2 = be32(t, e + 20);
        x.u3 = be32(t, e + 28);
        if (off + size > t.size() || noff >= t.size()) return false;
        x.name = cstr(t, noff, kName);
        total += size + x.name.size();
        if (total > kMost * t.size()) return false;
        x.data.assign(t.begin() + off, t.begin() + off + size);
        out.push_back(std::move(x));
    }
    return true;
}

Bytes tpf_write(std::uint32_t flags, const std::vector<Texture>& tex) {
    const std::size_t n = tex.size();
    std::size_t names = 0, total = 0;
    for (const Texture& x : tex) {
        names += x.name.size() + 1;
        total += x.data.size();
    }
    std::size_t at = (0x10 + n * 0x20 + names + 0x7F) & ~std::size_t(0x7F);
    Bytes out = {'T', 'P', 'F', 0};
    add32(out, std::uint32_t(total));
    add32(out, std::uint32_t(n));
    add32(out, flags);
    std::size_t noff = 0x10 + n * 0x20;
    std::vector<std::size_t> where;
    for (const Texture& x : tex) {
        at = (at + 0x7F) & ~std::size_t(0x7F);
        where.push_back(at);
        add32(out, std::uint32_t(at));
        add32(out, std::uint32_t(x.data.size()));
        add32(out, std::uint32_t(x.fmt) << 24 | std::uint32_t(x.cube) << 16 | std::uint32_t(x.mips) << 8 | x.flags);
        add32(out, x.w << 16 | x.h);
        add32(out, x.u1);
        add32(out, x.u2);
        add32(out, std::uint32_t(noff));
        add32(out, x.u3);
        noff += x.name.size() + 1;
        at += x.data.size();
    }
    for (const Texture& x : tex) {
        out.insert(out.end(), x.name.begin(), x.name.end());
        out.push_back(0);
    }
    for (std::size_t i = 0; i < n; i++) {
        out.resize(where[i], 0);
        out.insert(out.end(), tex[i].data.begin(), tex[i].data.end());
    }
    pad_to(out, 0x10);
    return out;
}

// ---- Textures ----

// Bytes a 4x4 block: DXT1 8, DXT3 and DXT5 16; 0 for the other formats (not split).
unsigned block_bytes(std::uint8_t fmt) {
    return fmt == 0 || fmt == 1 ? 8u : fmt == 3 || fmt == 5 ? 16u : 0u;
}
// The format class the renderer sees (the RSX's: COMPRESSED_DXT1, DXT23, DXT45).
unsigned rsx_class(std::uint8_t fmt) {
    return fmt == 3 ? 0x87u : fmt == 5 ? 0x88u : 0x86u;
}
std::size_t level_bytes(std::uint32_t w, std::uint32_t h, unsigned block) {
    return std::size_t((std::max(w, 1u) + 3) / 4) * ((std::max(h, 1u) + 3) / 4) * block;
}
// The levels a texture's bytes hold: its mips count's, or a whole chain down to 1x1. 0 when neither fits.
unsigned levels_of(const Texture& x, unsigned block) {
    for (unsigned want : {unsigned(x.mips), 99u}) {
        std::size_t total = 0;
        unsigned l = 0;
        for (std::uint32_t w = x.w, h = x.h; l < want && l < 16; l++) {
            total += level_bytes(w, h, block);
            if (w == 1 && h == 1) {
                l++;
                break;
            }
            w = std::max(w / 2, 1u);
            h = std::max(h / 2, 1u);
        }
        if (total == x.data.size() && l > 0) return l;
    }
    return 0;
}

std::uint64_t mix(std::uint64_t x) {
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return x;
}

// A DDS of the texture as it is (DXT1, DXT3 or DXT5, its levels): the store's file.
Bytes dds(const Texture& x, unsigned levels, unsigned block) {
    Bytes o = {'D', 'D', 'S', ' '};
    add_le32(o, 124);
    add_le32(o, 0x1u | 0x2u | 0x4u | 0x1000u | 0x20000u | 0x80000u);   // caps, height, width, format, mips, size
    add_le32(o, x.h);
    add_le32(o, x.w);
    add_le32(o, std::uint32_t(level_bytes(x.w, x.h, block)));
    add_le32(o, 0);
    add_le32(o, levels);
    for (int i = 0; i < 11; i++) add_le32(o, 0);
    add_le32(o, 32);
    add_le32(o, 4);   // DDPF_FOURCC
    o.insert(o.end(), {'D', 'X', 'T', std::uint8_t(x.fmt == 3 ? '3' : x.fmt == 5 ? '5' : '1')});
    for (int i = 0; i < 5; i++) add_le32(o, 0);
    add_le32(o, 0x1000u | (levels > 1 ? 0x400008u : 0u));   // texture, mipmap, complex
    for (int i = 0; i < 4; i++) add_le32(o, 0);
    o.insert(o.end(), x.data.begin(), x.data.end());
    return o;
}

struct Made {
    std::size_t textures = 0;            // stand-ins made
    std::uint64_t saved = 0;             // bytes the game no longer holds
    std::vector<std::string> store;      // the store's file names written
    bool failed = false;                 // a store file couldn't be written (the next start tries again)
};

// The store's files this start writes or keeps, by name, with a hash of each one's bytes (0: kept from an earlier
// start, not read yet). A name is the stand-in's: two full textures with the same smaller levels get one name, and
// the renderer finds a texture by its stand-in, so the first one written is drawn for both.
std::map<std::string, std::uint64_t> sStore;

std::uint64_t file_hash(const fs::path& p);

// The textures of a TPF bigger than the disc's of the same name become stand-ins; the full ones go to the store.
// True when any did.
bool split_tpf(Bytes& tpf, const std::map<std::string, std::pair<std::uint32_t, std::uint32_t>>& disc,
               const fs::path& store, Made& made) {
    std::uint32_t flags = 0;
    std::vector<Texture> tex;
    if (!tpf_read(tpf, flags, tex)) return false;
    bool changed = false;
    for (Texture& x : tex) {
        const auto it = disc.find(x.name);
        const unsigned block = block_bytes(x.fmt);
        if (it == disc.end() || !block || x.cube) continue;
        const std::uint32_t dw = it->second.first, dh = it->second.second;
        if (x.w <= dw && x.h <= dh) continue;
        const unsigned levels = levels_of(x, block);
        if (!levels) continue;
        std::size_t drop = 0;
        unsigned dropped = 0;
        std::uint32_t w = x.w, h = x.h;
        while ((w > dw || h > dh) && dropped + 1 < levels) {
            drop += level_bytes(w, h, block);
            dropped++;
            w = std::max(w / 2, 1u);
            h = std::max(h / 2, 1u);
        }
        if (w > dw || h > dh) continue;   // (no level that small: left as it is)
        const std::size_t level0 = level_bytes(w, h, block);
        char name[96];
        std::snprintf(name, sizeof name, "%ux%u_%02x_%016llx.dds", w, h, rsx_class(x.fmt) & 0x9Fu,
                      static_cast<unsigned long long>(pack_hash(x.data.data() + drop, level0)));
        const fs::path file = store / name;
        const Bytes image = dds(x, levels, block);
        const std::uint64_t sum = pack_hash(image.data(), image.size()) | 1u;   // (never 0)
        auto [have, fresh] = sStore.emplace(name, sum);
        if (!fresh && have->second == 0) have->second = file_hash(file) | 1u;   // (a kept file, read once)
        if (fresh) {
            // Written each time (not only when missing): a mod that changed only its texture's top level keeps the
            // same name.
            if (!write_file(file, image)) {
                sStore.erase(have);
                made.failed = true;
                continue;
            }
        } else if (have->second != sum) {
            std::fprintf(stderr, "[mods] textures: %s: two full textures have the same smaller levels; the renderer "
                         "draws the first one's for both\n", name);
        }
        made.store.push_back(name);
        made.saved += drop;
        made.textures++;
        x.data.erase(x.data.begin(), x.data.begin() + std::ptrdiff_t(drop));
        x.w = w;
        x.h = h;
        x.mips = std::uint8_t(levels - dropped);
        changed = true;
    }
    if (changed) tpf = tpf_write(flags, tex);
    return changed;
}

// The textures' sizes in a file (a TPF or a BND3 of TPFs, a DCX or not), by name: the disc's, to compare with.
void disc_sizes(const Bytes& plain, std::map<std::string, std::pair<std::uint32_t, std::uint32_t>>& out) {
    auto one = [&](const Bytes& t) {
        std::uint32_t flags;
        std::vector<Texture> tex;
        if (tpf_read(t, flags, tex))
            for (const Texture& x : tex) out.emplace(x.name, std::make_pair(x.w, x.h));
    };
    Bytes head;
    std::vector<BndFile> files;
    if (bnd_read(plain, head, files)) {
        for (const BndFile& f : files) one(f.data);
    } else {
        one(plain);
    }
}

bool unpack(const Bytes& raw, Bytes& plain, bool& wasDcx) {
    wasDcx = raw.size() >= 4 && std::memcmp(raw.data(), "DCX\0", 4) == 0;
    if (!wasDcx) {
        plain = raw;
        return true;
    }
    return undcx(raw, plain);
}

// A mod's file -> its derived file (out): 1 when any texture in it was split, 0 when none was (or the file isn't one
// this reads), -1 when a file couldn't be read. made.failed: a store file couldn't be written.
int split_one(const fs::path& modFile, const fs::path& discFile, const fs::path& store, Bytes& out, Made& made) {
    Bytes raw, plain, draw, dplain;
    bool dcx = false, ddcx = false;
    if (!read_file(modFile, raw) || !read_file(discFile, draw)) return -1;
    if (!unpack(raw, plain, dcx) || !unpack(draw, dplain, ddcx)) return 0;
    std::map<std::string, std::pair<std::uint32_t, std::uint32_t>> disc;
    disc_sizes(dplain, disc);
    if (disc.empty()) return 0;
    bool changed = false;
    Bytes head;
    std::vector<BndFile> files;
    if (bnd_read(plain, head, files)) {
        for (BndFile& f : files)
            if (f.data.size() >= 4 && std::memcmp(f.data.data(), "TPF\0", 4) == 0)
                changed = split_tpf(f.data, disc, store, made) || changed;
        if (changed) plain = bnd_write(head, files);
    } else {
        changed = split_tpf(plain, disc, store, made);
    }
    if (!changed) return 0;
    if (dcx) return dflt(plain, out) ? 1 : 0;
    out = std::move(plain);
    return 1;
}

std::uint64_t file_hash(const fs::path& p) {
    Bytes b;
    return read_file(p, b) ? pack_hash(b.data(), b.size()) : 0;
}

fs::path sFiles;         // the derived folder this start put in PS3_VFS_MODS, until undo()
bool sPackSet = false;   // and RSX_TEXTURE_PACK, which run() set

// The files that hold textures: TPFs and the BND3 archives that hold them.
bool holds_textures(const std::string& relLower) {
    for (const char* e : {".tpf", ".tpf.dcx", ".partsbnd", ".partsbnd.dcx", ".chrbnd", ".chrbnd.dcx", ".objbnd",
                          ".objbnd.dcx", ".remobnd", ".remobnd.dcx", ".ffxbnd", ".ffxbnd.dcx"})
        if (ends_with(relLower, e)) return true;
    return false;
}

fs::path disc_usrdir() {
    const char* root = std::getenv("PS3_VFS_ROOT");
    if (!root || !*root) return {};
    std::error_code ec;
    for (const fs::path& p : {from_utf8(root) / "PS3_GAME" / "USRDIR", from_utf8(root) / "USRDIR"})
        if (fs::is_directory(p, ec)) return p;
    return {};
}

std::string stamp(const fs::path& p) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec) return {};
    const auto t = fs::last_write_time(p, ec);
    if (ec) return {};
    return std::to_string(size) + " " + std::to_string(static_cast<long long>(t.time_since_epoch().count()));
}

// list.txt: kListVersion on the first line (a new one when what a file comes to changes, so each file is read again),
// then per mod file read, "<file>\t<its stamp>\t<the disc file's stamp>\t<derived file, or ->\t<store names>"
constexpr const char* kListVersion = "split 2";
struct Line {
    std::string modStamp, discStamp, derived;
    std::vector<std::string> store;
};

std::vector<std::string> split_on(const std::string& s, char c) {
    std::vector<std::string> out;
    std::size_t at = 0;
    for (;;) {
        const std::size_t e = s.find(c, at);
        out.push_back(s.substr(at, e == std::string::npos ? std::string::npos : e - at));
        if (e == std::string::npos) return out;
        at = e + 1;
    }
}

std::map<std::string, Line> read_list(const fs::path& p) {
    std::map<std::string, Line> out;
    std::ifstream f(p, std::ios::binary);
    std::string s;
    if (!std::getline(f, s) || s != kListVersion) return out;
    while (std::getline(f, s)) {
        const auto parts = split_on(s, '\t');
        if (parts.size() < 5) continue;
        Line l{parts[1], parts[2], parts[3], {}};
        if (!parts[4].empty()) l.store = split_on(parts[4], ' ');
        out[parts[0]] = std::move(l);
    }
    return out;
}

void write_list(const fs::path& p, const std::map<std::string, Line>& list) {
    std::string s = std::string(kListVersion) + "\n";
    for (const auto& [file, l] : list) {
        s += file + "\t" + l.modStamp + "\t" + l.discStamp + "\t" + l.derived + "\t";
        for (std::size_t i = 0; i < l.store.size(); i++) s += (i ? " " : "") + l.store[i];
        s += "\n";
    }
    write_file(p, Bytes(s.begin(), s.end()));
}

// Removes the folder's files that no line names (and the folders left empty).
void prune(const fs::path& dir, const std::set<std::string>& keep) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    std::vector<fs::path> gone;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        if (!keep.count(utf8(fs::relative(it->path(), dir, ec)))) gone.push_back(it->path());
    }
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

}  // namespace

// rsx_texture_pack_hash (ps3recomp rsx_texture_pack.h), of a texture's level 0 as the game uploads it: each 64-bit
// word (little-endian, the last one padded with zeros) mixed with its place, summed, and mixed with the length.
std::uint64_t pack_hash(const std::uint8_t* p, std::size_t bytes) {
    constexpr std::uint64_t K = 0x9E3779B97F4A7C15ull;
    std::uint64_t h = std::uint64_t(bytes) * K, place = K;
    std::size_t i = 0;
    for (; i + 8 <= bytes; i += 8, place += K) {
        std::uint64_t w;
        std::memcpy(&w, p + i, 8);
        h += mix(w + place);
    }
    if (i < bytes) {
        std::uint64_t w = 0;
        std::memcpy(&w, p + i, bytes - i);
        h += mix(w + place);
    }
    return mix(h ^ std::uint64_t(bytes));
}

bool split_file(const fs::path& modFile, const fs::path& discFile, const fs::path& store, Bytes& out,
                std::vector<std::string>& storeNames) {
    Made made;
    sStore.clear();
    if (split_one(modFile, discFile, store, out, made) <= 0 || made.failed) return false;
    storeNames = made.store;
    return true;
}

fs::path folder() {
    if (const char* given = std::getenv("DES_MODS_SPLIT_DIR"); given && *given) return from_utf8(given);
    const fs::path data = report::data_dir();
    return data.empty() ? fs::path() : data / "mod_textures";
}

void run(const fs::path& merged) {
    const auto& mods = ui::mods::in_use();
    if (mods.empty()) return;
    if (const char* v = std::getenv("DES_MODS_SPLIT"); v && std::strcmp(v, "0") == 0) {
        std::fprintf(stderr, "[mods] textures: the mods' own, as they are (DES_MODS_SPLIT=0)\n");
        return;
    }
    if (const char* pack = std::getenv("RSX_TEXTURE_PACK"); pack && *pack) {
        std::fprintf(stderr, "[mods] textures: the mods' own, as they are (RSX_TEXTURE_PACK names another pack)\n");
        return;
    }
    const fs::path dir = folder(), usr = disc_usrdir();
    if (dir.empty() || usr.empty()) return;
    sStore.clear();
    const fs::path files = dir / "files", store = dir / "store", listFile = dir / "list.txt";
    const auto started = std::chrono::steady_clock::now();

    std::map<std::string, Line> before = read_list(listFile), now;
    std::set<std::string> seen;   // rel paths (lowercase) an earlier mod gives
    std::size_t read = 0, textures = 0, derivedFiles = 0, failed = 0;
    std::uint64_t saved = 0;
    std::error_code ec;
    ui::mods_merge::Listed listed;   // (disc_spelling's)
    // One file of a mod's folder, or of the merged files' (root): its rel path below root is its place below USRDIR.
    auto one_file = [&](const fs::path& root, const fs::path& path) {
        const std::string rel = utf8(fs::relative(path, root, ec));
        const std::string low = lower(rel);
        if (!seen.insert(low).second || !holds_textures(low)) return;
        // (By the disc's spelling, which may differ in case from the mod's: Linux tells them apart. The derived file
        // is named so too, as the merged files are.)
        const std::string discRel = ui::mods_merge::disc_spelling(usr, rel, listed);
        if (discRel.empty()) return;   // (a new file: no disc size to compare with)
        const fs::path disc = usr / from_utf8(discRel);
        if (!fs::is_regular_file(disc, ec)) return;
        const std::string key = utf8(path);
        Line l{stamp(path), stamp(disc), "-", {}};
        const auto old = before.find(key);
        bool reuse = old != before.end() && old->second.modStamp == l.modStamp && old->second.discStamp == l.discStamp;
        if (reuse && old->second.derived != "-" && !fs::is_regular_file(files / from_utf8(old->second.derived), ec))
            reuse = false;
        for (const std::string& s : reuse ? old->second.store : std::vector<std::string>())
            if (!fs::is_regular_file(store / s, ec)) reuse = false;
        if (reuse) {
            l = old->second;
            for (const std::string& s : l.store) sStore.emplace(s, 0);
        } else {
            read++;
            Made made;
            Bytes out;
            int r;
            // (A made-up file can still ask for more memory than there is: then it is left whole, the others split.)
            try {
                r = split_one(path, disc, store, out, made);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "[mods] textures: %s can't be read (%s): the game gets it whole\n",
                             utf8(path).c_str(), e.what());
                r = -1;
            }
            if (r < 0 || made.failed || (r > 0 && !write_file(files / from_utf8(discRel), out))) {
                failed++;   // (no line: the next start reads it again; this one gives the mod's file whole)
                return;
            }
            if (r > 0) {
                l.derived = discRel;
                l.store = made.store;
                saved += made.saved;
            }
        }
        if (l.derived != "-") {
            derivedFiles++;
            textures += l.store.size();
        }
        now[key] = std::move(l);
    };
    // (Byte-wise by path: of two files whose paths differ only in case (Linux keeps both), the same one is split on
    // every system, the one the merge takes.)
    auto each_file = [&](const fs::path& root) {
        std::vector<std::pair<std::string, fs::path>> found;
        for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec))
            if (it->is_regular_file(ec)) found.emplace_back(utf8(fs::relative(it->path(), root, ec)), it->path());
        std::sort(found.begin(), found.end());
        for (const auto& [rel, path] : found) one_file(root, path);
    };
    // The merged files first (mods_merge.cpp, docs/184 stage 7): the game gets those ahead of the mods' own copies,
    // so the mods' copies of the same files are left alone below, and a merged file's textures are split like a mod's.
    if (!merged.empty()) each_file(merged);
    for (const ui::mods::Mod& m : mods)
        if (!m.root.empty()) each_file(m.root);

    std::set<std::string> keepFiles, keepStore;
    for (const auto& [file, l] : now) {
        if (l.derived != "-") keepFiles.insert(l.derived);
        for (const std::string& s : l.store) keepStore.insert(s);
    }
    prune(files, keepFiles);
    prune(store, keepStore);
    write_list(listFile, now);

    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (failed)
        std::fprintf(stderr, "[mods] textures: %zu file%s couldn't be read or written; the game gets %s whole, and "
                     "the next start tries again\n", failed, failed == 1 ? "" : "s", failed == 1 ? "it" : "them");
    if (!derivedFiles) {
        if (read) std::fprintf(stderr, "[mods] textures: none bigger than the disc's (%zu files read, %.1f s)\n", read, secs);
        return;
    }
    // The stand-ins first, ahead of the mods; the renderer draws the full textures from the store.
    const char* given = std::getenv("PS3_VFS_MODS");
    const std::string list = utf8(files) + (given && *given ? std::string("|") + given : std::string());
    ps3_setenv("PS3_VFS_MODS", list.c_str());
    ps3_setenv("RSX_TEXTURE_PACK", utf8(store).c_str());
    sFiles = files;
    sPackSet = true;
    std::fprintf(stderr,
                 "[mods] textures: %zu bigger than the disc's, in %zu files: the game holds them at the disc's size, "
                 "the renderer draws them full size (%zu files read now, %.1f MB less for the game, %.1f s)\n",
                 textures, derivedFiles, read, double(saved) / (1024.0 * 1024.0), secs);
}

void undo(const char* why) {
    if (sFiles.empty()) return;
    const std::string mine = utf8(sFiles);
    std::string rest;
    if (const char* list = std::getenv("PS3_VFS_MODS"); list && *list)
        for (const std::string& part : split_on(list, '|'))
            if (!part.empty() && part != mine) rest += (rest.empty() ? "" : "|") + part;
    ps3_setenv("PS3_VFS_MODS", rest.c_str());
    if (sPackSet) ps3_setenv("RSX_TEXTURE_PACK", "");
    sFiles.clear();
    sPackSet = false;
    std::fprintf(stderr, "[mods] textures: the mods' own, full size (%s)\n", why);
}

}  // namespace ui::mods_split

// des_ui.h: for des_vram.cpp, after the mods in use are known and before the game opens a file.
// The merge has run already (des_vram.cpp): when it gave a folder of merged files (the first in PS3_VFS_MODS: not
// with DES_MODS_MERGE=0, or nothing merged), those are split too.
extern "C" void des_ui_mods_split(void) {
    if (const char* v = std::getenv("DES_UI"); v && !std::strcmp(v, "0")) return;
    namespace fs = std::filesystem;
    fs::path merged = ui::mods_merge::folder();
    if (!merged.empty()) merged /= "files";
    const char* given = std::getenv("PS3_VFS_MODS");
    const std::string first = given ? std::string(given, std::strcspn(given, "|")) : std::string();
    std::error_code ec;
    if (merged.empty() || first.empty() || !fs::equivalent(ui::mods_split::from_utf8(first), merged, ec) || ec)
        merged.clear();
    // Nothing thrown gets past this C hook: PS3_VFS_MODS and RSX_TEXTURE_PACK are set last, so after a throw the game
    // gets the mods' textures as they are.
    try {
        ui::mods_split::run(merged);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[mods] textures: the mods' own, as they are (%s)\n", e.what());
    } catch (...) {
        std::fprintf(stderr, "[mods] textures: the mods' own, as they are (an error)\n");
    }
}

// des_ui.h: for des_vram.cpp, once the renderer's route is known, when it draws no texture pack.
extern "C" void des_ui_mods_split_undo(const char* why) {
    ui::mods_split::undo(why ? why : "this renderer has no texture pack");
}

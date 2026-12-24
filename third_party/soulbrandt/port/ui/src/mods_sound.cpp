// Written for Demon's Souls. A mod's music and voices in an open format (docs/184 stage 4a, docs/185 8.6): a mod ships
// sound/<bank>/<entry>.wav (or .flac, .ogg, .opus), and it plays in place of that entry of sound/<bank>.mowb, the
// game's ATRAC3plus music. The game's voice lines are mono entries of the same banks. A file may be named by its cue
// instead of the entry's number (sound/<bank>/v111400100.wav): the cues are named in the bank's companion
// sound/<bank>.mosb, read from the same place as the .mowb, and a cue gives the entry it plays. Two files for one
// entry: the first mod's, and within one mod the number's, then the first by name (5.ogg before 5.wav).
//
// At each start, for the mods in use (mods.cpp's in_use; the first mod that has a file gives it): each bank with such
// files is written again with a stand-in for each one, in <data folder>\mod_sound\files-<process id>, first in
// PS3_VFS_MODS. The bank is the first mod's that has it, else the game update's, else the disc's. A stand-in is the
// entry's own ATRAC3plus header (its fmt chunk: rate and channels) with the new track's length and loop, an "SBst"
// chunk naming the file, and a data chunk of zero bytes that is never decoded: the runtime's ATRAC decoder (ps3recomp
// cellAtrac.c) reads the file instead, at the entry's rate. The data chunk is as long as the track's frames; a track
// that loops has at least kStreamMin, because the game sets a loop count only on a track bigger than its first read
// (100 KB), one it streams in as it plays. One that doesn't loop (a voice line) has only its frames, as the game's
// own lines do: a 1 s line is 4 KB, not 512 (751 lines in one bank would be 400 MB written at each start). The bank's
// index (its entry 0) gets each stand-in's size.
//
// The loop: sound/<bank>/<entry>.loop (or <cue>.loop; any case), one line, "none" or "<start> <end>" (the file's own samples, the end
// included). Without one, a track loops whole when the game's did.
//
// The length is read from the file's header: WAV, FLAC, Ogg Vorbis, Opus. The runtime reads a WAV itself (16-, 24- or
// 32-bit PCM, or 32-bit float), and FLAC, Ogg and Opus through FFmpeg's readers (libavformat and libswresample beside
// the game). A file the runtime wouldn't play (another kind of WAV; FLAC, Ogg or Opus without the readers) gets no
// stand-in: the game's track plays, and the log says why.
//
// The folder: each running game writes its own files-<process id>, so two games started from one data folder (a local
// co-op test) don't write over or remove each other's banks. At each start the folders of games no longer running are
// removed: only the files this writes (sound/*.mowb, and the .part files it writes them through), never anything else.
// A folder given with DES_MODS_MUSIC_DIR is used only when it is empty or was made here (it holds mod_sound.txt).
//
// DES_MODS_MUSIC=0 gives the game the mods' banks as they are.
#include "mods_sound.hpp"

#include "mods.hpp"
#include "path_utf8.hpp"
#include "report.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

extern "C" void ps3_setenv(const char* name, const char* value);   // ps3recomp: the runtime's environment
extern "C" int ps3_ffmpeg_readers(void);   // ps3recomp ffmpeg_runtime.h: 1 when FLAC, Ogg and Opus files are read

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

namespace ui::mods_sound {
namespace {

constexpr std::uint32_t kFrame = 2048;   // ATRAC3plus samples a frame
constexpr std::uint32_t kDelay = 0x170;  // its decoder's delay (cellAtrac.c)
constexpr std::uint32_t kStreamMin = 512 * 1024;   // a looping stand-in's data chunk at least (see the top)
constexpr const char* kMarker = "mod_sound.txt";   // in the folder: it is this code's (see the top)

// The files here are mods', which anyone can make. A header may only claim what the file can hold: no frame or packet
// of FLAC, Vorbis or Opus holds more than 8192 samples a byte of the file (a FLAC frame of 65535 silent samples is
// about 10 bytes; Vorbis's and Opus's packets are at least 2), and no track is longer than kLongest seconds (a
// stand-in's data chunk is as long as the track's frames). A bank's parts add up to at most kMost times its size
// (the game's own: once), and a cue's name is read up to kName bytes (the game's: 12 at most).
constexpr std::uint64_t kPerByte = 8192, kLongest = 4 * 3600;
constexpr std::size_t kMost = 2, kName = 0x400;
constexpr std::uint32_t kRateMin = 1000, kRateMax = 768000;   // (the game's: 8 to 48 kHz; FLAC may say 1 MHz)

std::uint32_t be32(const Bytes& b, std::size_t at) {
    return std::uint32_t(b[at]) << 24 | std::uint32_t(b[at + 1]) << 16 | std::uint32_t(b[at + 2]) << 8 | b[at + 3];
}
void put_be32(Bytes& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; i++) b[at + i] = std::uint8_t(v >> (24 - 8 * i));
}
std::uint32_t le16(const std::uint8_t* p) {
    return p[0] | std::uint32_t(p[1]) << 8;
}
std::uint32_t le32(const std::uint8_t* p) {
    return p[0] | p[1] << 8 | p[2] << 16 | std::uint32_t(p[3]) << 24;
}
std::uint64_t le64(const std::uint8_t* p) {
    return le32(p) | std::uint64_t(le32(p + 4)) << 32;
}
void add_le32(Bytes& b, std::uint32_t v) {
    for (int i = 0; i < 4; i++) b.push_back(std::uint8_t(v >> (8 * i)));
}
void add_tag(Bytes& b, const char* t) {
    b.insert(b.end(), t, t + 4);
}

std::string utf8(const fs::path& p) {
    std::string s = path_utf8(p);   // (never throws: path_utf8.hpp)
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}
fs::path from_utf8(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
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

unsigned long this_process() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

// Whether a process of that id is running (another user's counts).
bool running(unsigned long pid) {
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    const bool on = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return on;
#else
    return pid > 0 && (kill(pid_t(pid), 0) == 0 || errno == EPERM);
#endif
}

bool read_file(const fs::path& p, Bytes& out, std::size_t most = std::size_t(1) << 31) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0 || std::size_t(n) > most) return false;
    out.resize(std::size_t(n));
    f.seekg(0);
    return n == 0 || bool(f.read(reinterpret_cast<char*>(out.data()), n));
}

// Through <file>.<process id>.part, then renamed into place.
bool write_file(const fs::path& p, const Bytes& data) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += "." + std::to_string(this_process()) + ".part";
    bool good;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;   // (nothing made: nothing to remove)
        f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
        f.flush();
        f.close();
        good = !f.fail();   // (a full disk fails at the flush or the close, not the write)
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

// The start and end of a file, for the length readers (an Ogg's last page is at its end).
struct Ends {
    Bytes head, tail;
    std::uint64_t size = 0;
};
bool read_ends(const fs::path& p, Ends& e) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n <= 0) return false;
    e.size = std::uint64_t(n);
    const std::streamoff h = std::min<std::streamoff>(n, 1 << 16), t = std::min<std::streamoff>(n, 1 << 16);
    e.head.resize(std::size_t(h));
    e.tail.resize(std::size_t(t));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(e.head.data()), h)) return false;
    f.seekg(n - t);
    return bool(f.read(reinterpret_cast<char*>(e.tail.data()), t));
}

// A WAV's length in samples and its rate, as the runtime reads it (ps3recomp atrac_host.c wav_open): 16-, 24- or 32-bit
// PCM or 32-bit float (EXTENSIBLE: its subformat), 1 to 8 channels, 8 to 384 kHz; each chunk from the last one's end
// (the pad byte after an odd one), none past the file's end but the data, read as far as the file goes. False, with
// why, for one it doesn't play.
bool wav_length(const Ends& e, std::uint64_t& samples, std::uint32_t& rate, std::string& why) {
    const std::uint8_t* h = e.head.data();
    std::uint32_t bytesPerFrame = 0;
    for (std::uint64_t o = 12; o + 8 <= e.head.size();) {
        const std::uint32_t cs = le32(h + o + 4);
        const std::uint64_t body = o + 8;
        if (!std::memcmp(h + o, "data", 4)) {
            if (!bytesPerFrame) {
                why = "a WAV with its data before its fmt chunk";
                return false;
            }
            samples = std::min<std::uint64_t>(cs, e.size - body) / bytesPerFrame;
            if (!samples) why = "a WAV with no samples";
            return samples != 0;
        }
        if (body + cs > e.size) {
            why = "a WAV with a chunk that goes past its end";
            return false;
        }
        if (!std::memcmp(h + o, "fmt ", 4)) {
            if (cs < 16 || body + 16 > e.head.size()) {
                why = "a WAV whose fmt chunk can't be read";
                return false;
            }
            const std::uint8_t* f = h + body;
            std::uint32_t tag = le16(f);
            if (tag == 0xFFFE && cs >= 40 && body + 26 <= e.head.size()) tag = le16(f + 24);
            const std::uint32_t channels = le16(f + 2), bits = le16(f + 14);
            rate = le32(f + 4);
            if (!((tag == 1 && (bits == 16 || bits == 24 || bits == 32)) || (tag == 3 && bits == 32))) {
                why = "a WAV of a kind the game can't play (format " + std::to_string(tag) + ", " +
                      std::to_string(bits) + "-bit; it plays 16-, 24- or 32-bit PCM and 32-bit float)";
                return false;
            }
            if (channels < 1 || channels > 8 || rate < 8000 || rate > 384000) {
                why = "a WAV of " + std::to_string(channels) + " channels at " + std::to_string(rate) +
                      " Hz (the game plays 1 to 8 channels, at 8 to 384 kHz)";
                return false;
            }
            bytesPerFrame = channels * bits / 8;
        }
        o = body + cs + (cs & 1);
    }
    why = "a WAV whose data doesn't start in its first 64 KB";
    return false;
}

// Whether a header's length and rate are ones the file can have (see kPerByte at the top).
bool believable(std::uint64_t samples, std::uint32_t rate, std::uint64_t bytes, std::string& why) {
    if (rate < kRateMin || rate > kRateMax) {
        why = "a file that says " + std::to_string(rate) + " Hz (the game plays 1 to 768 kHz)";
        return false;
    }
    if (samples > bytes * kPerByte || samples / rate > kLongest) {
        why = "a file whose header says " + std::to_string(samples) + " samples, more than its " +
              std::to_string(bytes) + " bytes can hold (or past " + std::to_string(kLongest / 3600) + " hours)";
        return false;
    }
    return true;
}

bool header_length(const Ends& e, std::uint64_t& samples, std::uint32_t& rate, std::string& kind, std::string& why) {
    if (e.head.size() < 12) return false;
    const std::uint8_t* h = e.head.data();
    if (!std::memcmp(h, "RIFF", 4) && !std::memcmp(h + 8, "WAVE", 4)) {
        kind = "WAV";
        return wav_length(e, samples, rate, why);
    }
    if (!std::memcmp(h, "fLaC", 4) && e.head.size() >= 42 && (h[4] & 0x7F) == 0) {   // STREAMINFO first
        kind = "FLAC";
        const std::uint8_t* si = h + 8;
        rate = std::uint32_t(si[10]) << 12 | std::uint32_t(si[11]) << 4 | si[12] >> 4;
        samples = std::uint64_t(si[13] & 0x0F) << 32 | std::uint64_t(si[14]) << 24 | std::uint64_t(si[15]) << 16 |
                  std::uint64_t(si[16]) << 8 | si[17];
        if (!rate || !samples) {
            why = "a FLAC that doesn't say its rate or length";
            return false;
        }
        return true;
    }
    if (!std::memcmp(h, "OggS", 4) && e.head.size() >= 28) {
        // The first packet: Vorbis's identification header or OpusHead; the length is the last page's granule.
        const std::size_t segs = h[26], body = 27 + segs;
        if (body + 19 > e.head.size()) return false;
        const std::uint8_t* pk = h + body;
        std::uint64_t skip = 0;
        if (!std::memcmp(pk, "\x01vorbis", 7)) {
            kind = "Ogg Vorbis";
            rate = le32(pk + 12);
            if (!pk[11]) return false;   // (no channels)
        } else if (!std::memcmp(pk, "OpusHead", 8)) {
            kind = "Opus";
            rate = 48000;   // (Opus decodes at 48 kHz, whatever its input was)
            skip = pk[10] | pk[11] << 8;
            if (!pk[9]) return false;
        } else {
            return false;
        }
        for (std::size_t i = e.tail.size() >= 14 ? e.tail.size() - 14 : 0;; i--) {
            if (!std::memcmp(e.tail.data() + i, "OggS", 4)) {
                const std::uint64_t g = le64(e.tail.data() + i + 6);
                if (g == ~std::uint64_t(0) || g <= skip) return false;
                samples = g - skip;
                return rate != 0;
            }
            if (i == 0) return false;
        }
    }
    return false;
}

// A sound file's length in samples and its rate, from its header. False for a file this doesn't know, or one the
// runtime doesn't play (why says which, when it's known), or one whose header claims more than the file holds.
bool sound_length(const fs::path& p, std::uint64_t& samples, std::uint32_t& rate, std::string& kind,
                  std::string& why) {
    Ends e;
    if (!read_ends(p, e) || !header_length(e, samples, rate, kind, why)) return false;
    return believable(samples, rate, e.size, why);
}

// ---- The bank: BND3 format 0 (big-endian, 12-byte entries: flags, size, offset), entry 0 its wave index ----

struct Bank {
    Bytes head;                      // its header, up to its first file (the entries are written again)
    std::size_t first = 0;           // where its first file was (the header and its padding before it)
    std::vector<std::uint32_t> flags;
    std::vector<Bytes> files;
};

bool bank_read(const Bytes& b, Bank& out) {
    if (b.size() < 0x20 || std::memcmp(b.data(), "BND3", 4) || b[0xC] != 0) return false;
    const std::uint32_t n = be32(b, 0x10);
    if (n < 2 || n > 100000 || 0x20 + std::size_t(n) * 12 > b.size()) return false;
    const std::size_t hend = be32(b, 0x14);
    if (hend < 0x20 + std::size_t(n) * 12 || hend > b.size()) return false;
    out.head.assign(b.begin(), b.begin() + std::ptrdiff_t(hend));
    std::size_t total = hend;   // (the entries may not add up to more than kMost times the file: they'd overlap)
    for (std::uint32_t i = 0; i < n; i++) {
        const std::size_t e = 0x20 + std::size_t(i) * 12;
        const std::size_t size = be32(b, e + 4), off = be32(b, e + 8);
        if (off + size > b.size()) return false;
        total += size;
        if (total > kMost * b.size()) return false;
        out.flags.push_back(be32(b, e));
        out.files.emplace_back(b.begin() + off, b.begin() + off + size);
        if (i == 0) out.first = off;
    }
    return true;
}

// Every file at a 16-byte boundary, the first (the index) too, as on the disc: the header is padded with zeros to it
// (to where the bank had its first file, when that is further). Nothing after the last file, as on the disc. False
// when the bank would pass 4 GB: its sizes and offsets are 32 bits, and wrapping would give the game a broken bank.
bool bank_write(const Bank& k, Bytes& out) {
    const std::uint32_t n = std::uint32_t(k.files.size());
    const std::uint64_t first = std::max<std::uint64_t>((k.head.size() + 0xF) & ~std::size_t(0xF),
                                                         (k.first + 0xF) & ~std::size_t(0xF));
    std::uint64_t end = first;
    for (const Bytes& f : k.files) end = (end + f.size() + 0xF) & ~std::uint64_t(0xF);
    if (end > 0xFFFFFFFFull) return false;
    out.assign(k.head.begin(), k.head.end());
    std::size_t at = std::size_t(first);
    for (std::uint32_t i = 0; i < n; i++) {
        const std::size_t e = 0x20 + std::size_t(i) * 12;
        put_be32(out, e, k.flags[i]);
        put_be32(out, e + 4, std::uint32_t(k.files[i].size()));
        put_be32(out, e + 8, std::uint32_t(at));
        at += k.files[i].size();
        at = (at + 0xF) & ~std::size_t(0xF);
    }
    out.resize(std::size_t(first), 0);
    for (std::uint32_t i = 0; i < n; i++) {
        if (i) out.resize((out.size() + 0xF) & ~std::size_t(0xF), 0);
        out.insert(out.end(), k.files[i].begin(), k.files[i].end());
    }
    return true;
}

// An entry's RIFF chunks (id -> body).
std::map<std::string, Bytes> riff_chunks(const Bytes& r) {
    std::map<std::string, Bytes> out;
    if (r.size() < 12 || std::memcmp(r.data(), "RIFF", 4) || std::memcmp(r.data() + 8, "WAVE", 4)) return out;
    for (std::size_t o = 12; o + 8 <= r.size();) {
        const std::uint32_t cs = le32(r.data() + o + 4);
        const std::string id(reinterpret_cast<const char*>(r.data() + o), 4);
        if (o + 8 + cs > r.size()) break;
        out.emplace(id, Bytes(r.begin() + std::ptrdiff_t(o + 8), r.begin() + std::ptrdiff_t(o + 8 + cs)));
        if (id == "data") break;
        o += 8 + cs + (cs & 1);
    }
    return out;
}

struct Loop {
    bool on = false;
    std::uint64_t start = 0, end = 0;   // the track's samples, the end included
};

// A stand-in for an entry: its fmt chunk, the new length and loop, SBst naming the file. Empty when the entry isn't
// an ATRAC3plus track.
Bytes standin(const Bytes& entry, std::uint64_t samples, const Loop& loop, const std::string& guest) {
    const auto c = riff_chunks(entry);
    const auto fmt = c.find("fmt "), fact = c.find("fact");
    if (fmt == c.end() || fmt->second.size() < 40 || (fmt->second[0] | fmt->second[1] << 8) != 0xFFFE) return {};
    std::uint32_t off1 = 0, off2 = 0;
    if (fact != c.end() && fact->second.size() >= 8) {
        off1 = le32(fact->second.data() + 4);
        off2 = fact->second.size() >= 12 ? le32(fact->second.data() + 8) : off1;
    }
    if (samples > 0x7FFFFFFFull - off1 - kDelay - kFrame) return {};
    const std::uint32_t total = std::uint32_t(samples);
    const std::uint32_t frames = (off1 + kDelay + total + kFrame - 1) / kFrame;
    const std::uint32_t align = std::uint32_t(fmt->second[12] | fmt->second[13] << 8);
    if (!align) return {};
    const std::uint64_t least = loop.on ? (kStreamMin + align - 1) / align * std::uint64_t(align) : 0;
    const std::uint64_t silent = std::max<std::uint64_t>(std::uint64_t(frames) * align, least);
    if (silent > 0x7FFFFFFFull) return {};
    Bytes body;
    add_tag(body, "WAVE");
    add_tag(body, "fmt ");
    add_le32(body, std::uint32_t(fmt->second.size()));
    body.insert(body.end(), fmt->second.begin(), fmt->second.end());
    if (fmt->second.size() & 1) body.push_back(0);
    add_tag(body, "fact");
    add_le32(body, 12);
    add_le32(body, total);
    add_le32(body, off1);
    add_le32(body, off2);
    if (loop.on) {
        add_tag(body, "smpl");
        add_le32(body, 60);
        for (int i = 0; i < 7; i++) add_le32(body, 0);
        add_le32(body, 1);   // one loop
        add_le32(body, 0);
        for (std::uint32_t v : {0u, 0u, off2 + std::uint32_t(loop.start), off2 + std::uint32_t(loop.end), 0u, 0u})
            add_le32(body, v);
    }
    const std::uint32_t plen = std::uint32_t(guest.size()) + 1, clen = 8 + ((plen + 3) & ~3u);
    add_tag(body, "SBst");
    add_le32(body, clen);
    add_le32(body, 1);   // version
    add_le32(body, frames);
    const std::size_t at = body.size();
    body.resize(at + clen - 8, 0);
    std::memcpy(body.data() + at, guest.data(), guest.size());
    add_tag(body, "data");
    add_le32(body, std::uint32_t(silent));
    body.resize(body.size() + std::size_t(silent), 0);
    Bytes out;
    add_tag(out, "RIFF");
    add_le32(out, std::uint32_t(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

// A track's .loop file beside it, in any case (1.loop, 1.LOOP): this reads it, so Linux's case doesn't matter.
fs::path loop_file(const fs::path& track) {
    fs::path p = track;
    p.replace_extension(".loop");
    std::error_code ec;
    if (fs::is_regular_file(p, ec)) return p;
    const std::string want = lower(utf8(p.filename()));
    for (auto it = fs::directory_iterator(track.parent_path(), ec); !ec && it != fs::directory_iterator();
         it.increment(ec))
        if (lower(utf8(it->path().filename())) == want && it->is_regular_file(ec)) return it->path();
    return p;
}

// sound/<bank>/<entry>.loop: "none", or "<start> <end>" in the file's samples. False when there is none (or it can't
// be read: logged).
bool read_loop(const fs::path& p, Loop& loop, std::uint32_t srcRate, std::uint32_t rate, std::uint64_t length) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return false;
    Bytes b;
    if (!read_file(p, b, 4096)) return false;
    const std::string s(b.begin(), b.end());
    if (lower(s).find("none") != std::string::npos) {
        loop.on = false;
        return true;
    }
    unsigned long long a = 0, z = 0;
    if (std::sscanf(s.c_str(), "%llu %llu", &a, &z) != 2 || z < a) {
        std::fprintf(stderr, "[mods] music: %s isn't \"none\" or \"<start> <end>\"; the track loops whole\n",
                     utf8(p).c_str());
        return false;
    }
    loop.on = true;
    loop.start = a * rate / srcRate;
    loop.end = std::min<std::uint64_t>(z * rate / srcRate, length ? length - 1 : 0);
    if (loop.start > loop.end) loop.start = loop.end;
    return true;
}

fs::path disc_usrdir() {
    const char* root = std::getenv("PS3_VFS_ROOT");
    if (!root || !*root) return {};
    std::error_code ec;
    for (const fs::path& p : {from_utf8(root) / "PS3_GAME" / "USRDIR", from_utf8(root) / "USRDIR"})
        if (fs::is_directory(p, ec)) return p;
    return {};
}

// Whether the folder is this code's (it holds kMarker), making it so when it is new or empty, or is the data folder's
// own (DES_MODS_MUSIC_DIR not given). A given folder that holds anything else is not used: nothing is written there
// or removed from it.
bool own_folder(const fs::path& dir, bool given, bool make) {
    std::error_code ec;
    if (fs::is_regular_file(dir / kMarker, ec)) return true;
    const bool fresh = !fs::exists(dir, ec) || (fs::is_directory(dir, ec) && fs::is_empty(dir, ec));
    if (given && !fresh) {
        if (make)
            std::fprintf(stderr, "[mods] music: %s (DES_MODS_MUSIC_DIR) has other files in it, so it isn't used: the "
                         "game's tracks play. Give an empty folder.\n", utf8(dir).c_str());
        return false;
    }
    if (!make) return false;
    fs::create_directories(dir, ec);
    std::ofstream f(dir / kMarker, std::ios::binary | std::ios::trunc);
    f << "The game's music banks with mods' tracks in place, written again at each start (docs/143 section 4a).\n"
         "Each running game has its own files-<process id>; a folder of a game no longer running is removed.\n";
    return bool(f);
}

// A game's folder (files-<process id>, or "files" from before they had one): its process id, 0 for "files". False for
// any other name.
bool game_folder(const std::string& name, unsigned long& pid) {
    pid = 0;
    if (name == "files") return true;
    if (name.size() < 7 || name.size() > 6 + 10 || name.compare(0, 6, "files-") ||
        name.find_first_not_of("0123456789", 6) != std::string::npos)
        return false;
    pid = std::strtoul(name.c_str() + 6, nullptr, 10);
    return pid != 0;
}

// The files this code wrote in a game's folder: sound/*.mowb that `keep` doesn't name, and every sound/*.part; then
// the sound folder and the game's folder when they are left empty. Nothing else is touched.
void clear(const fs::path& game, const std::set<std::string>& keep) {
    std::error_code ec;
    const fs::path sound = game / "sound";
    std::vector<fs::path> gone;
    for (auto it = fs::directory_iterator(sound, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string name = utf8(it->path().filename()), low = lower(name);
        if (!it->is_regular_file(ec)) continue;
        const bool bank = ends_with(low, ".mowb") && !keep.count(name);
        const bool part = ends_with(low, ".part") && low.find(".mowb.") != std::string::npos;
        if (bank || part) gone.push_back(it->path());
    }
    for (const fs::path& p : gone) fs::remove(p, ec);
    if (fs::is_empty(sound, ec)) fs::remove(sound, ec);
    if (fs::is_empty(game, ec)) fs::remove(game, ec);
}

// The games' folders in dir: this game's keeps `keep`; another game's is cleared when that game isn't running.
void prune(const fs::path& dir, const fs::path& mine, const std::set<std::string>& keep) {
    std::error_code ec;
    std::vector<std::pair<fs::path, unsigned long>> games;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        unsigned long pid = 0;
        if (it->is_directory(ec) && game_folder(utf8(it->path().filename()), pid)) games.push_back({it->path(), pid});
    }
    for (const auto& [game, pid] : games) {
        if (game == mine) clear(game, keep);
        else if (pid == 0 || !running(pid)) clear(game, {});
    }
}

}  // namespace

fs::path folder() {
    if (const char* given = std::getenv("DES_MODS_MUSIC_DIR"); given && *given) return from_utf8(given);
    const fs::path data = report::data_dir();
    return data.empty() ? fs::path() : data / "mod_sound";
}

bool cue_entries(const Bytes& mosb, std::map<std::string, unsigned>& out) {
    out.clear();
    const std::uint64_t size = mosb.size();
    if (size < 0x60 || std::memcmp(mosb.data(), "MOSB", 4)) return false;
    const std::uint32_t count = be32(mosb, 0x0C);
    if (count > 100000) return false;
    std::uint64_t t[12];
    for (int i = 0; i < 12; i++) {
        t[i] = be32(mosb, 0x30 + 4 * std::size_t(i));
        if (t[i] > size) return false;
    }
    if (t[1] + 0x1C * std::uint64_t(count) > size) return false;
    // A read at an offset; ok goes false when it passes the end
    bool ok = true;
    auto u32 = [&](std::uint64_t at) -> std::uint64_t {
        if (at + 4 > size) return ok = false, 0;
        return be32(mosb, std::size_t(at));
    };
    auto u16 = [&](std::uint64_t at) -> std::uint64_t {
        if (at + 2 > size) return ok = false, 0;
        return std::uint64_t(mosb[std::size_t(at)]) << 8 | mosb[std::size_t(at) + 1];
    };
    std::map<std::string, unsigned> found;
    std::uint64_t taken = 0;   // (the names read: at most kMost times the file, or cues sharing one name copy it again)
    for (std::uint32_t i = 0; i < count; i++) {
        ok = true;
        const std::uint64_t row = t[1] + 0x1C * std::uint64_t(i);
        const std::uint64_t nameAt = t[11] + u32(row);
        const std::uint64_t sound = u16(t[9] + u32(row + 0x18));
        const std::uint64_t soundRow = t[0] + 0x14 * sound;
        const std::uint64_t t3 = t[3] + u32(soundRow + 0x10);
        const std::uint64_t t4 = t[4] + u32(t3 + 8);
        const std::uint64_t t5 = t[5] + u32(t4 + 0x14);
        const std::uint64_t wave = u16(t5 + 4);
        if (!ok || nameAt >= size) continue;   // (a cue whose chain goes past the file: not one to name)
        std::string name;
        std::uint64_t at = nameAt;
        for (; at < size && mosb[std::size_t(at)] && name.size() <= kName; at++) name += char(mosb[std::size_t(at)]);
        if (at >= size || name.empty() || name.size() > kName) continue;   // (a name with no end, or too long)
        taken += name.size() + 1;
        if (taken > kMost * size) return false;
        found.emplace(lower(name), unsigned(wave + 1));
    }
    out = std::move(found);
    return true;
}

std::size_t make_bank(const fs::path& bankFile, const std::map<unsigned, std::pair<fs::path, std::string>>& tracks,
                      const fs::path& out, std::vector<std::string>& lines) {
    Bytes raw;
    Bank bank;
    if (!read_file(bankFile, raw) || !bank_read(raw, bank)) {
        lines.push_back(utf8(bankFile) + ": not a sound bank this reads");
        return 0;
    }
    std::size_t made = 0;
    Bytes& index = bank.files[0];
    for (const auto& [entry, file] : tracks) {
        const auto& [path, rel] = file;
        const std::string name = rel.substr(rel.rfind('/') + 1);
        if (entry >= bank.files.size()) {
            lines.push_back(name + ": the bank has no entry " + std::to_string(entry));
            continue;
        }
        const std::size_t at = 0x38 + 0x20 * std::size_t(entry - 1);
        if (at + 4 > index.size() || be32(index, at) != bank.files[entry].size()) {
            lines.push_back(name + ": the bank's index doesn't match its entry " + std::to_string(entry));
            continue;
        }
        const auto c = riff_chunks(bank.files[entry]);
        const auto fmt = c.find("fmt ");
        if (fmt == c.end() || fmt->second.size() < 8) {
            lines.push_back(name + ": entry " + std::to_string(entry) + " isn't a track");
            continue;
        }
        const std::uint32_t rate = le32(fmt->second.data() + 4);
        if (rate > kRateMax) {   // (the game's own are 48 kHz at most)
            lines.push_back(name + ": the bank's entry " + std::to_string(entry) + " says " + std::to_string(rate) +
                            " Hz; the game's track plays");
            continue;
        }
        const std::string voice = fmt->second.size() >= 4 && le16(fmt->second.data() + 2) == 1 ? "voice: " : "";
        std::uint64_t srcSamples = 0;
        std::uint32_t srcRate = 0;
        std::string kind, why;
        if (!sound_length(path, srcSamples, srcRate, kind, why) || !rate || !srcRate) {
            lines.push_back(voice + name + ": " +
                            (why.empty() ? "not a WAV, FLAC, Ogg Vorbis or Opus file this reads" : why) +
                            "; the game's track plays");
            continue;
        }
        if (kind != "WAV" && !ps3_ffmpeg_readers()) {
            lines.push_back(voice + name + ": " + kind + " plays through FFmpeg's readers (libavformat and "
                            "libswresample beside the game), which aren't there; the game's track plays");
            continue;
        }
        const std::uint64_t length = srcSamples * rate / srcRate;
        Loop loop;
        if (!read_loop(loop_file(path), loop, srcRate, rate, length)) {
            loop.on = c.count("smpl") != 0;   // (the game's track looped: so does this one, whole)
            loop.start = 0;
            loop.end = length ? length - 1 : 0;
        }
        const Bytes s = standin(bank.files[entry], length, loop, "/dev_bdvd/PS3_GAME/USRDIR/" + rel);
        if (s.empty()) {
            lines.push_back(voice + name + ": entry " + std::to_string(entry) + " isn't an ATRAC3plus track");
            continue;
        }
        bank.files[entry] = s;
        put_be32(index, at, std::uint32_t(s.size()));
        made++;
        char d[200];
        std::snprintf(d, sizeof d, "%s%s, %s, %.1f s%s", voice.c_str(), name.c_str(), kind.c_str(),
                      double(srcSamples) / srcRate, loop.on ? ", loops" : "");
        lines.push_back(d);
    }
    if (made) {
        Bytes written;
        if (!bank_write(bank, written)) {
            lines.push_back(utf8(out) + ": the bank would pass 4 GB; the game's tracks play");
            return 0;
        }
        if (!write_file(out, written)) {
            lines.push_back(utf8(out) + ": can't be written");
            return 0;
        }
    }
    return made;
}

void run() {
    const fs::path dir = folder();
    if (dir.empty()) return;
    const char* givenDir = std::getenv("DES_MODS_MUSIC_DIR");
    const bool given = givenDir && *givenDir;
    const fs::path mine = dir / ("files-" + std::to_string(this_process()));
    const auto& mods = ui::mods::in_use();
    const char* off = std::getenv("DES_MODS_MUSIC");
    std::error_code ec;
    if (mods.empty() || (off && std::strcmp(off, "0") == 0)) {
        if (fs::is_directory(dir, ec) && own_folder(dir, given, false)) prune(dir, mine, {});   // (no banks now)
        return;
    }
    const fs::path usr = disc_usrdir();
    if (usr.empty()) return;

    // The bank the game would open, or its .mosb: the first mod's, else the update's (its USRDIR), else the disc's
    const char* update = std::getenv("PS3_VFS_UPDATE");
    auto source = [&](const std::string& rel) {
        for (const ui::mods::Mod& m : mods)
            if (!m.root.empty() && fs::is_regular_file(m.root / from_utf8(rel), ec)) return m.root / from_utf8(rel);
        if (update && *update && fs::is_regular_file(from_utf8(update) / "USRDIR" / from_utf8(rel), ec))
            return from_utf8(update) / "USRDIR" / from_utf8(rel);
        return usr / from_utf8(rel);
    };

    // The files by bank ("ds_bgm_m01"), in the mods' order: the file, its path below USRDIR, its entry (0 for one
    // named by a cue) or its cue, and its mod's place in the list
    struct Found {
        fs::path path;
        std::string rel, cue;
        unsigned entry = 0;
        std::size_t mod = 0;
    };
    std::map<std::string, std::vector<Found>> banks;
    std::size_t place = 0;
    for (const ui::mods::Mod& m : mods) {
        place++;
        if (m.root.empty()) continue;
        const fs::path sound = m.root / "sound";
        if (!fs::is_directory(sound, ec)) continue;
        for (auto it = fs::recursive_directory_iterator(sound, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (!it->is_regular_file(ec)) continue;
            const std::string rel = utf8(fs::relative(it->path(), m.root, ec));
            std::string bank, cue;
            unsigned entry = 0;
            if (!ui::mods::music_file(rel, &bank, &entry, &cue) || ends_with(lower(rel), ".loop")) continue;
            banks[bank].push_back({it->path(), rel, cue, entry, place});
        }
    }
    const bool ours = own_folder(dir, given, !banks.empty());
    if (!ours) return;
    std::set<std::string> keep;   // (bank files' names in mine/sound)
    std::size_t tracks = 0;
    std::vector<std::string> lines;
    // One bank: a bad one is left out (and said), the others still apply
    auto one = [&](const std::string& bank, const std::vector<Found>& files) {
        // A cue's entry is the .mosb's say
        std::map<std::string, unsigned> cues;
        const bool named = std::any_of(files.begin(), files.end(), [](const Found& f) { return !f.cue.empty(); });
        bool cuesRead = false;
        if (named) {
            Bytes mosb;
            cuesRead = read_file(source("sound/" + bank + ".mosb"), mosb, std::size_t(1) << 26) &&
                       cue_entries(mosb, cues);
            if (!cuesRead)
                lines.push_back("sound/" + bank + ".mosb: not a cue file this reads; the files named by a cue are "
                                "skipped");
        }
        // The file for each entry: the first mod's, and in one mod the number's, else the first by name (byte-wise, so
        // it is the same on every system, whatever order the folder lists its files in)
        std::vector<std::pair<unsigned, const Found*>> picks;
        for (const Found& f : files) {
            unsigned entry = f.entry;
            if (!f.cue.empty()) {
                if (!cuesRead) continue;
                const auto c = cues.find(f.cue);
                if (c == cues.end()) {
                    lines.push_back("sound/" + bank + "/" + f.cue + ": the bank has no cue " + f.cue);
                    continue;
                }
                entry = c->second;
            }
            picks.push_back({entry, &f});
        }
        std::sort(picks.begin(), picks.end(), [](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first < b.first;
            if (a.second->mod != b.second->mod) return a.second->mod < b.second->mod;
            if (a.second->cue.empty() != b.second->cue.empty()) return a.second->cue.empty();
            return a.second->rel < b.second->rel;
        });
        std::map<unsigned, std::pair<fs::path, std::string>> entries;
        const Found* first = nullptr;
        unsigned firstEntry = 0;
        for (const auto& [entry, f] : picks) {
            if (!first || entry != firstEntry) {
                first = f;
                firstEntry = entry;
                entries[entry] = {f->path, f->rel};
            } else if (f->mod == first->mod) {   // (a later mod's is left out without a word, as it always was)
                lines.push_back(first->rel + " is used for entry " + std::to_string(entry) + ", not " + f->rel);
            }
        }
        if (entries.empty()) return;
        const std::string rel = "sound/" + bank + ".mowb";
        const fs::path src = source(rel);
        if (!fs::is_regular_file(src, ec)) {
            lines.push_back(rel + ": the game has no such bank");
            return;
        }
        if (const std::size_t n = make_bank(src, entries, mine / from_utf8(rel), lines)) {
            tracks += n;
            keep.insert(bank + ".mowb");
        }
    };
    for (const auto& [bank, files] : banks) {
        try {
            one(bank, files);
        } catch (const std::exception& x) {
            lines.push_back("sound/" + bank + ": left out (" + x.what() + "); the game's tracks play");
        } catch (...) {
            lines.push_back("sound/" + bank + ": left out (an error); the game's tracks play");
        }
    }
    prune(dir, mine, keep);
    for (const std::string& l : lines) {   // (make_bank starts a voice's line with "voice: ")
        const bool voice = l.compare(0, 7, "voice: ") == 0;
        std::fprintf(stderr, "[mods] %s: %s\n", voice ? "voice" : "music", l.c_str() + (voice ? 7 : 0));
    }
    if (!tracks) return;
    const char* given2 = std::getenv("PS3_VFS_MODS");
    const std::string list = utf8(mine) + (given2 && *given2 ? std::string("|") + given2 : std::string());
    ps3_setenv("PS3_VFS_MODS", list.c_str());
    std::fprintf(stderr, "[mods] music: %zu track%s in place of the game's, in %zu bank%s\n", tracks,
                 tracks == 1 ? "" : "s", keep.size(), keep.size() == 1 ? "" : "s");
}

}  // namespace ui::mods_sound

// des_ui.h: for des_vram.cpp, after the mods in use are known and before the game opens a file.
extern "C" void des_ui_mods_sound(void) {
    if (const char* v = std::getenv("DES_UI"); v && !std::strcmp(v, "0")) return;
    try {
        ui::mods_sound::run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[mods] music: not set up (%s); the game's own tracks play\n", e.what());
    } catch (...) {
        std::fprintf(stderr, "[mods] music: not set up (an error); the game's own tracks play\n");
    }
}

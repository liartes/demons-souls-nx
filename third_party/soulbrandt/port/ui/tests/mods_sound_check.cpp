// mods_sound.cpp on its own (docs/184 stage 4a): which mod paths are music (mods.cpp's music_file), and a made-up
// bank with a made-up WAV for one entry written again by make_bank: the stand-in (its fmt chunk, the new length at
// the entry's rate, the loop, SBst naming the file, no audio), the bank's index, and the other entries as they were,
// every file at a 16-byte boundary. No stand-in for a WAV the runtime doesn't play, or a FLAC without FFmpeg's readers.
// A .loop file in another case. A file named by a cue (sound/<bank>/v111400100.wav), through a made-up .mosb: the
// entry each cue plays, a bad .mosb, a mono entry (a voice line), and run() end to end with cues. run() end to end: its own folder per process, a given folder that holds other files
// left alone, another game's banks kept while it runs and removed when it doesn't, nothing else removed. A movie's
// name in a case the runtime won't find, on Linux.
// Hostile files (made-up bytes): a FLAC or Ogg whose header claims more samples than the file can hold, a bank cut
// short or whose entries overlap, cue names that run long or are shared, a bank that can't be written (no .part left),
// and two files for one entry in one mod (the first by name is used).
//
// Runs in a made-up folder under the system's temporary folder, removed at the end. Prints one line a case and
// "mods_sound_check: N passed, M failed"; exit 1 on a failure. The same on every platform (CI runs it on Windows and
// Linux, host.yml). Built on demand: cmake --build <build> --target mods_sound_check.
#include "mods.hpp"
#include "mods_sound.hpp"
#include "report.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

#include <optional>

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

// boot_main.cpp's, report.cpp's and ps3recomp ffmpeg_runtime.c's, for mods.cpp and mods_sound.cpp.
extern "C" void ps3_setenv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}
static int g_readers = 1;   // (whether FFmpeg's readers are there, as a case says)
extern "C" int ps3_ffmpeg_readers(void) {
    return g_readers;
}
namespace ui::report {
const std::filesystem::path& data_dir() {
    static const std::filesystem::path none;
    return none;
}
}  // namespace ui::report

namespace {

int g_passed = 0, g_failed = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    (ok ? g_passed : g_failed)++;
}

void be(Bytes& b, std::uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) b.push_back(std::uint8_t(v >> s));
}
void le(Bytes& b, std::uint32_t v) {
    for (int s = 0; s < 32; s += 8) b.push_back(std::uint8_t(v >> s));
}
void le16(Bytes& b, std::uint32_t v) {
    b.push_back(std::uint8_t(v));
    b.push_back(std::uint8_t(v >> 8));
}
void tag(Bytes& b, const char* t) {
    b.insert(b.end(), t, t + 4);
}
std::uint32_t rbe(const Bytes& b, std::size_t at) {
    return std::uint32_t(b[at]) << 24 | std::uint32_t(b[at + 1]) << 16 | std::uint32_t(b[at + 2]) << 8 | b[at + 3];
}
std::uint32_t rle(const Bytes& b, std::size_t at) {
    return b[at] | b[at + 1] << 8 | b[at + 2] << 16 | std::uint32_t(b[at + 3]) << 24;
}

// An ATRAC3plus track as the disc's: fmt (EXTENSIBLE, 48 kHz stereo, or mono), fact, smpl (one loop), data.
Bytes track(std::uint32_t dataBytes, std::uint8_t fill, std::uint32_t channels = 2) {
    Bytes body;
    tag(body, "WAVE");
    tag(body, "fmt ");
    le(body, 52);
    le16(body, 0xFFFE); le16(body, channels); le(body, 48000); le(body, 48000 * 4); le16(body, 0x230); le16(body, 0);
    le16(body, 34); le16(body, 0); le(body, 3);
    const std::uint8_t guid[16] = {0xBF, 0xAA, 0x23, 0xE9, 0x58, 0xCB, 0x71, 0x44,
                                   0xA1, 0x19, 0xFF, 0xFA, 0x01, 0xE4, 0xCE, 0x62};
    body.insert(body.end(), guid, guid + 16);
    body.resize(body.size() + 12, 0);
    tag(body, "fact");
    le(body, 12); le(body, 100000); le(body, 1024); le(body, 2048);
    tag(body, "smpl");
    le(body, 60);
    for (int i = 0; i < 7; i++) le(body, 0);
    le(body, 1); le(body, 0);
    for (std::uint32_t v : {0u, 0u, 2048u, 102047u, 0u, 0u}) le(body, v);
    tag(body, "data");
    le(body, dataBytes);
    body.resize(body.size() + dataBytes, fill);
    Bytes r;
    tag(r, "RIFF");
    le(r, std::uint32_t(body.size()));
    r.insert(r.end(), body.begin(), body.end());
    return r;
}

// A bank: BND3 format 0, entry 0 the index (a 32-byte record per wave, its size at 0x38 + 0x20 * (wave - 1)).
Bytes bank(const std::vector<Bytes>& waves) {
    const std::uint32_t n = std::uint32_t(waves.size()) + 1;
    Bytes index(0x38 + 0x20 * waves.size(), 0);
    std::memcpy(index.data(), "MOWV", 4);
    for (std::size_t i = 0; i < waves.size(); i++) {
        const std::size_t at = 0x38 + 0x20 * i;
        for (int s = 0; s < 4; s++) index[at + s] = std::uint8_t(waves[i].size() >> (24 - 8 * s));
    }
    std::vector<const Bytes*> files = {&index};
    for (const Bytes& w : waves) files.push_back(&w);
    const std::uint32_t hend = 0x20 + n * 12;
    Bytes out = {'B', 'N', 'D', '3', '0', '6', 'H', '8', 'V', '3', '6', 0, 0, 1, 1, 0};
    be(out, n);
    be(out, hend);
    be(out, 0);
    be(out, 0);
    std::uint32_t at = hend;
    for (const Bytes* f : files) {
        be(out, 0x02000000);
        be(out, std::uint32_t(f->size()));
        be(out, at);
        at += std::uint32_t(f->size());
    }
    for (const Bytes* f : files) out.insert(out.end(), f->begin(), f->end());
    return out;
}

Bytes wav(std::uint32_t rate, std::uint32_t samples, std::uint32_t channels = 2) {
    Bytes w;
    const std::uint32_t align = channels * 2;
    tag(w, "RIFF");
    le(w, 36 + samples * align);
    tag(w, "WAVE");
    tag(w, "fmt ");
    le(w, 16); le16(w, 1); le16(w, channels); le(w, rate); le(w, rate * align); le16(w, align); le16(w, 16);
    tag(w, "data");
    le(w, samples * align);
    w.resize(w.size() + samples * align, 0x11);
    return w;
}

// A .mosb as the game's, made up: a header ("MOSB", the cue count at 0x0C, the twelve table offsets at 0x30), then the
// tables. Cue i is named names[i], plays sound i, which plays wave waves[i] (the waves needn't be in cue order).
Bytes mosb(const std::vector<std::string>& names, const std::vector<std::uint32_t>& waves) {
    const std::uint32_t n = std::uint32_t(names.size());
    Bytes nm;
    std::vector<std::uint32_t> at;
    for (const std::string& s : names) {
        at.push_back(std::uint32_t(nm.size()));
        nm.insert(nm.end(), s.begin(), s.end());
        nm.push_back(0);
    }
    const std::uint32_t t0 = 0x60, t1 = t0 + 0x14 * n, t3 = t1 + 0x1C * n, t4 = t3 + 0x10 * n, t5 = t4 + 0x18 * n,
                        t9 = t5 + 8 * n, t11 = t9 + 4 * n, end = t11 + std::uint32_t(nm.size());
    Bytes b(end, 0);
    std::memcpy(b.data(), "MOSB", 4);
    auto put = [&](std::size_t o, std::uint32_t v) {
        for (int i = 0; i < 4; i++) b[o + i] = std::uint8_t(v >> (24 - 8 * i));
    };
    put(0x0C, n);
    const std::uint32_t t[12] = {t0, t1, end, t3, t4, t5, end, end, end, t9, end, t11};
    for (int i = 0; i < 12; i++) put(0x30 + 4 * i, t[i]);
    for (std::uint32_t i = 0; i < n; i++) {
        put(t1 + 0x1C * i, at[i]);              // the name
        put(t1 + 0x1C * i + 0x18, 4 * i);       // its tab9 row (the sound's number in its first two bytes)
        b[t9 + 4 * i + 1] = std::uint8_t(i);
        put(t0 + 0x14 * i + 0x10, 0x10 * i);    // the sound's t3 row
        put(t3 + 0x10 * i + 8, 0x18 * i);       // its t4 row
        put(t4 + 0x18 * i + 0x14, 8 * i);       // its t5 row
        b[t5 + 8 * i + 5] = std::uint8_t(waves[i]);
    }
    std::copy(nm.begin(), nm.end(), b.begin() + t11);
    return b;
}

// A WAV header and data of another kind: format tag, bits
Bytes wav_kind(std::uint32_t formatTag, std::uint32_t bits, std::uint32_t samples) {
    Bytes w;
    const std::uint32_t align = 2 * bits / 8;
    tag(w, "RIFF");
    le(w, 36 + samples * align);
    tag(w, "WAVE");
    tag(w, "fmt ");
    le(w, 16); le16(w, formatTag); le16(w, 2); le(w, 44100); le(w, 44100 * align); le16(w, align); le16(w, bits);
    tag(w, "data");
    le(w, samples * align);
    w.resize(w.size() + samples * align, 0x11);
    return w;
}

// A FLAC's first block (STREAMINFO) and nothing else: what the length reader looks at
Bytes flac(std::uint32_t rate, std::uint64_t samples) {
    Bytes f = {'f', 'L', 'a', 'C', 0x80, 0, 0, 34};
    Bytes si(34, 0);
    const std::uint64_t v = std::uint64_t(rate) << 44 | std::uint64_t(1) << 41 | std::uint64_t(15) << 36 | samples;
    for (int i = 0; i < 8; i++) si[10 + i] = std::uint8_t(v >> (56 - 8 * i));
    f.insert(f.end(), si.begin(), si.end());
    return f;
}

// An Ogg Vorbis of two pages and no audio: the identification header, and a last page with this granule
void le64(Bytes& b, std::uint64_t v) {
    le(b, std::uint32_t(v));
    le(b, std::uint32_t(v >> 32));
}
Bytes ogg(std::uint32_t rate, std::uint64_t granule) {
    Bytes o;
    tag(o, "OggS");
    o.push_back(0); o.push_back(2);   // (version, first page)
    le64(o, 0); le(o, 1); le(o, 0); le(o, 0);
    o.push_back(1); o.push_back(30);   // (one segment, 30 bytes)
    o.insert(o.end(), {1, 'v', 'o', 'r', 'b', 'i', 's'});
    le(o, 0); o.push_back(2); le(o, rate);
    o.resize(o.size() + 14, 0);
    tag(o, "OggS");
    o.push_back(0); o.push_back(4);   // (last page)
    le64(o, granule); le(o, 1); le(o, 1); le(o, 0);
    o.push_back(0);
    return o;
}

bool write(const fs::path& p, const Bytes& b) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary);
    return bool(f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size())));
}
Bytes read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

// A bank's entry i.
Bytes entry(const Bytes& b, std::uint32_t i) {
    const std::size_t e = 0x20 + std::size_t(i) * 12;
    return Bytes(b.begin() + rbe(b, e + 8), b.begin() + rbe(b, e + 8) + rbe(b, e + 4));
}

// A RIFF's chunk body ("" when it has none).
Bytes chunk(const Bytes& r, const char* id) {
    for (std::size_t o = 12; o + 8 <= r.size();) {
        const std::uint32_t cs = rle(r, o + 4);
        if (!std::memcmp(&r[o], id, 4)) return Bytes(r.begin() + o + 8, r.begin() + o + 8 + cs);
        o += 8 + cs + (cs & 1);
    }
    return {};
}

}  // namespace

int main() {
    using ui::mods::music_file;
    using ui::mods::movie_file;
    {
        std::string o;
        check(movie_file("Movie/DS_Title.WebM", &o) && o == "movie/ds_title.pam", "movie/<name>.webm replaces <name>.pam");
        check(!movie_file("movie/.webm") && !movie_file("movie/x/y.webm") && !movie_file("movie/x.mp4") &&
                  !movie_file("sound/x.webm"),
              "nothing else is a movie in an open format");
    }
    std::string b;
    unsigned e = 0;
    check(music_file("sound/ds_bgm_m01/1.wav", &b, &e) && b == "ds_bgm_m01" && e == 1, "sound/<bank>/1.wav is music");
    check(music_file("Sound/DS_BGM_M01/12.FLAC", &b, &e) && b == "ds_bgm_m01" && e == 12, "any case, .flac");
    check(music_file("sound/x/3.ogg") && music_file("sound/x/3.opus") && music_file("sound/x/3.loop"),
          ".ogg, .opus and .loop");
    {
        std::string c = "x";
        check(music_file("sound/ds_bgm_m01/v111400100.wav", &b, &e, &c) && b == "ds_bgm_m01" && e == 0 &&
                  c == "v111400100",
              "sound/<bank>/<cue>.wav is music: entry 0, the cue's name");
        check(music_file("Sound/DS_BGM_M01/V111400100.LOOP", &b, &e, &c) && e == 0 && c == "v111400100" &&
                  music_file("sound/b/m010000000.opus", &b, &e, &c) && c == "m010000000",
              "a cue in any case (lowercased), .loop and .opus too");
        check(music_file("sound/b/12.wav", &b, &e, &c) && e == 12 && c.empty(), "a number clears the cue");
        check(!music_file("sound/b/v12345678.wav") && !music_file("sound/b/vv111400100.wav") &&
                  !music_file("sound/b/1x11400100.wav") && !music_file("sound/b/v1114001000.wav") &&
                  !music_file("sound/b/v11140010x.wav") && !music_file("sound/b/v111400100.mp3") &&
                  !music_file("sound/b/x/v111400100.wav") && !music_file("sound/b/.wav"),
              "8 digits, two letters, a digit first, 10 digits, a letter among the digits, other formats and folders are not");
    }
    check(!music_file("sound/x/0.wav") && !music_file("sound/x/a.wav") && !music_file("sound/x/1.mp3") &&
              !music_file("sound/1.wav") && !music_file("sound/x/y/1.wav") && !music_file("menu/x/1.wav"),
          "entry 0, names, other formats and other folders are not");

    const fs::path root = fs::temp_directory_path() / ("mods_sound_check_" + std::to_string(getpid()));
    std::error_code ec;
    fs::remove_all(root, ec);
    const Bytes t1 = track(4000, 0xA1), t2 = track(3000, 0xB2);
    write(root / "disc/sound/b.mowb", bank({t1, t2}));
    write(root / "mod/sound/b/1.wav", wav(44100, 44100 * 3));   // 3 s at 44.1 kHz
    write(root / "mod/sound/b/1.loop", Bytes{'4', '4', '1', '0', '0', ' ', '8', '8', '1', '9', '9'});

    std::vector<std::string> lines;
    const std::map<unsigned, std::pair<fs::path, std::string>> tracks = {
        {1, {root / "mod/sound/b/1.wav", "sound/b/1.wav"}}};
    const std::size_t made = ui::mods_sound::make_bank(root / "disc/sound/b.mowb", tracks, root / "out/b.mowb", lines);
    for (const std::string& l : lines) std::printf("     (%s)\n", l.c_str());
    check(made == 1, "one stand-in made");
    const Bytes out = read(root / "out/b.mowb");
    check(out.size() > 0x20 && !std::memcmp(out.data(), "BND3", 4) && rbe(out, 0x10) == 3, "the bank is written");
    const Bytes s = entry(out, 1);
    const Bytes fact = chunk(s, "fact"), smpl = chunk(s, "smpl"), sb = chunk(s, "SBst"), data = chunk(s, "data");
    check(chunk(s, "fmt ") == chunk(t1, "fmt "), "the stand-in keeps the track's fmt chunk");
    check(fact.size() == 12 && rle(fact, 0) == 144000 && rle(fact, 4) == 1024 && rle(fact, 8) == 2048,
          "its length is the WAV's at the track's rate (3 s at 48 kHz), its offsets the track's");
    check(smpl.size() == 60 && rle(smpl, 28) == 1 && rle(smpl, 44) == 2048 + 48000 && rle(smpl, 48) == 2048 + 95998,
          "its loop is the .loop file's (1 s to 2 s of the WAV), at the track's rate");
    const std::uint32_t frames = (1024 + 0x170 + 144000 + 2047) / 2048;
    check(sb.size() >= 8 + 33 && rle(sb, 0) == 1 && rle(sb, 4) == frames &&
              !std::strcmp(reinterpret_cast<const char*>(sb.data() + 8), "/dev_bdvd/PS3_GAME/USRDIR/sound/b/1.wav"),
          "SBst: version 1, the frames, the file's guest path");
    check(data.size() == std::max<std::uint32_t>(frames, (512 * 1024 + 0x22F) / 0x230) * 0x230 &&
              std::all_of(data.begin(), data.end(), [](std::uint8_t b) { return b == 0; }),
          "no audio: zero bytes, as long as the frames and at least 512 KB (so the game streams it and loops it)");
    const Bytes index = entry(out, 0);
    check(rbe(index, 0x38) == s.size() && rbe(index, 0x58) == t2.size(), "the index has the stand-in's size");
    check(entry(out, 2) == t2, "the other track is as it was");
    check(rbe(out, 0x20 + 8) % 16 == 0 && rbe(out, 0x20 + 8) >= 0x44 && rbe(out, 0x20 + 12 + 8) % 16 == 0 &&
              rbe(out, 0x20 + 24 + 8) % 16 == 0 && std::all_of(out.begin() + 0x44, out.begin() + rbe(out, 0x28),
                                                                [](std::uint8_t b) { return b == 0; }),
          "every entry at a 16-byte boundary, the index too (its header ends at 0x44; zeros to 0x50)");

    // No .loop: the track's loop (the game's looped) covers the whole new one
    fs::remove(root / "mod/sound/b/1.loop", ec);
    lines.clear();
    ui::mods_sound::make_bank(root / "disc/sound/b.mowb", tracks, root / "out/b2.mowb", lines);
    const Bytes smpl2 = chunk(entry(read(root / "out/b2.mowb"), 1), "smpl");
    check(smpl2.size() == 60 && rle(smpl2, 44) == 2048 && rle(smpl2, 48) == 2048 + 143999,
          "without a .loop file, the whole track loops, as the game's did");

    // The .loop file in another case (Linux's names have one)
    write(root / "mod/sound/b/1.LOOP", Bytes{'n', 'o', 'n', 'e'});
    lines.clear();
    ui::mods_sound::make_bank(root / "disc/sound/b.mowb", tracks, root / "out/b4.mowb", lines);
    check(chunk(entry(read(root / "out/b4.mowb"), 1), "smpl").empty(), "1.LOOP is the track's .loop file too");
    check(chunk(entry(read(root / "out/b4.mowb"), 1), "data").size() == frames * 0x230,
          "a stand-in that doesn't loop (a voice line) has only its frames' bytes, not 512 KB");
    fs::remove(root / "mod/sound/b/1.LOOP", ec);

    // WAVs the runtime doesn't play, and a FLAC with and without FFmpeg's readers: a line each, the game's track
    write(root / "mod/sound/b/3.wav", wav_kind(1, 8, 1000));
    write(root / "mod/sound/b/4.wav", wav_kind(2, 4, 1000));   // (ADPCM)
    write(root / "mod/sound/b/5.flac", flac(44100, 44100 * 2));
    for (const char* f : {"3.wav", "4.wav"}) {
        lines.clear();
        const std::map<unsigned, std::pair<fs::path, std::string>> one = {
            {1, {root / "mod/sound/b" / f, std::string("sound/b/") + f}}};
        const bool none = ui::mods_sound::make_bank(root / "disc/sound/b.mowb", one, root / "out/b5.mowb", lines) == 0;
        check(none && lines.size() == 1 && lines[0].find("can't play") != std::string::npos &&
                  !fs::exists(root / "out/b5.mowb"),
              (std::string(f) + ": a WAV the runtime doesn't play gets no stand-in, and a line why").c_str());
        for (const std::string& l : lines) std::printf("     (%s)\n", l.c_str());
    }
    const std::map<unsigned, std::pair<fs::path, std::string>> fl = {
        {1, {root / "mod/sound/b/5.flac", "sound/b/5.flac"}}};
    g_readers = 0;
    lines.clear();
    check(ui::mods_sound::make_bank(root / "disc/sound/b.mowb", fl, root / "out/b6.mowb", lines) == 0 &&
              lines.size() == 1 && lines[0].find("FFmpeg's readers") != std::string::npos,
          "a FLAC without FFmpeg's readers: no stand-in, a line why");
    g_readers = 1;
    lines.clear();
    check(ui::mods_sound::make_bank(root / "disc/sound/b.mowb", fl, root / "out/b6.mowb", lines) == 1 &&
              rle(chunk(entry(read(root / "out/b6.mowb"), 1), "fact"), 0) == 96000,
          "with them, its stand-in (2 s at 48 kHz)");

    // Not a sound file
    write(root / "mod/sound/b/2.wav", Bytes(100, 7));
    lines.clear();
    const std::map<unsigned, std::pair<fs::path, std::string>> bad = {
        {2, {root / "mod/sound/b/2.wav", "sound/b/2.wav"}}, {9, {root / "mod/sound/b/1.wav", "sound/b/9.wav"}}};
    check(ui::mods_sound::make_bank(root / "disc/sound/b.mowb", bad, root / "out/b3.mowb", lines) == 0 &&
              lines.size() == 2 && !fs::exists(root / "out/b3.mowb"),
          "a file that isn't sound, or an entry the bank hasn't: a line each, no bank");

    // A .mosb: the entry each cue plays (the waves are not in cue order), and files that aren't one
    {
        const Bytes m = mosb({"v111400100", "m010000000", "v111400200"}, {2, 0, 1});
        std::map<std::string, unsigned> cues;
        check(ui::mods_sound::cue_entries(m, cues) && cues.size() == 3 && cues["v111400100"] == 3 &&
                  cues["m010000000"] == 1 && cues["v111400200"] == 2,
              "cue_entries: each cue's wave and one, whatever the order");
        const Bytes dup = mosb({"v111400100", "v111400100"}, {1, 0});
        check(ui::mods_sound::cue_entries(dup, cues) && cues.size() == 1 && cues["v111400100"] == 2,
              "a name twice: the first");
        Bytes cut(m.begin(), m.begin() + 0x70);
        cues["x"] = 1;
        check(!ui::mods_sound::cue_entries(cut, cues) && cues.empty(), "a truncated file: no map");
        cut = m;
        cut.back() = 'x';   // (the last name has no end)
        std::map<std::string, unsigned> some;
        check(ui::mods_sound::cue_entries(cut, some) && some.size() == 2 && !some.count("v111400200"),
              "a name that runs to the end of the file is not a cue");
        Bytes bad = m;
        bad[0] = 'X';
        Bytes tall = m;
        tall[0x0F] = 0xFF;   // (more cues than the file holds)
        check(!ui::mods_sound::cue_entries(bad, cues) && !ui::mods_sound::cue_entries(tall, cues) &&
                  !ui::mods_sound::cue_entries(Bytes(), cues) && !ui::mods_sound::cue_entries(Bytes(0x60, 0), cues),
              "no MOSB magic, too many cues, an empty file: no map");
        Bytes loose = m;
        loose[0x30 + 1] = 0xFF;   // (table 0 past the end)
        check(!ui::mods_sound::cue_entries(loose, cues) && cues.empty(), "a table past the end: no map");
    }

    // A mono entry is a voice line: its stand-in keeps one channel, its line says voice
    {
        const Bytes tm = track(3500, 0xC3, 1);
        write(root / "disc/sound/v.mowb", bank({t1, tm}));
        write(root / "mod/sound/v/2.wav", wav(44100, 44100 * 2, 1));
        std::map<unsigned, std::pair<fs::path, std::string>> mono = {
            {2, {root / "mod/sound/v/2.wav", "sound/v/v111400100.wav"}}};
        lines.clear();
        const std::size_t one = ui::mods_sound::make_bank(root / "disc/sound/v.mowb", mono, root / "out/v.mowb", lines);
        for (const std::string& l : lines) std::printf("     (%s)\n", l.c_str());
        const Bytes vs = entry(read(root / "out/v.mowb"), 2);
        check(one == 1 && lines.size() == 1 && lines[0].compare(0, 7, "voice: ") == 0 &&
                  lines[0].find("v111400100.wav") != std::string::npos,
              "a mono entry: a line that says voice, and the file's name (the cue)");
        const Bytes vf = chunk(vs, "fmt ");
        check(vf == chunk(tm, "fmt ") && vf.size() > 3 && vf[2] == 1 && rle(chunk(vs, "fact"), 0) == 96000,
              "its stand-in's fmt says one channel, the length is the WAV's at 48 kHz");
        mono = {{1, {root / "mod/sound/v/2.wav", "sound/v/1.wav"}}};
        lines.clear();
        ui::mods_sound::make_bank(root / "disc/sound/v.mowb", mono, root / "out/v2.mowb", lines);
        check(lines.size() == 1 && lines[0].compare(0, 7, "voice: ") != 0, "a stereo entry's line is not a voice's");
    }

    // Files made up to be hostile (made-up bytes only): a header that claims more than the file holds
    {
        write(root / "mod/sound/b/huge.flac", flac(44100, (std::uint64_t(1) << 36) - 1));   // (hours in 42 bytes)
        write(root / "mod/sound/b/small.flac", flac(44100, 44100 * 2));
        write(root / "mod/sound/b/huge.ogg", ogg(48000, std::uint64_t(1) << 40));
        write(root / "mod/sound/b/huge2.ogg", ogg(48000, std::uint64_t(1) << 62));
        write(root / "mod/sound/b/good.ogg", ogg(48000, 96000));
        write(root / "mod/sound/b/slow.flac", flac(0, 5000));
        auto one = [&](const char* name, std::vector<std::string>& ls) {
            const std::map<unsigned, std::pair<fs::path, std::string>> t = {
                {1, {root / "mod/sound/b" / name, std::string("sound/b/") + name}}};
            fs::remove(root / "out/h.mowb", ec);
            return ui::mods_sound::make_bank(root / "disc/sound/b.mowb", t, root / "out/h.mowb", ls);
        };
        lines.clear();
        check(one("huge.flac", lines) == 0 && lines.size() == 1 && lines[0].find("can hold") != std::string::npos &&
                  !fs::exists(root / "out/h.mowb"),
              "a FLAC that claims 68 billion samples in 42 bytes: refused, a line why, no bank");
        lines.clear();
        check(one("huge.ogg", lines) == 0 && lines.size() == 1 && lines[0].find("can hold") != std::string::npos,
              "an Ogg whose last granule is 2^40: refused");
        lines.clear();
        check(one("huge2.ogg", lines) == 0 && lines.size() == 1 && lines[0].find("can hold") != std::string::npos,
              "an Ogg whose last granule is 2^62: refused (no overflow in its length)");
        lines.clear();
        check(one("slow.flac", lines) == 0 && lines.size() == 1 && lines[0].find("rate") != std::string::npos,
              "a FLAC with rate 0: refused");
        lines.clear();
        check(one("small.flac", lines) == 1 && one("good.ogg", lines) == 1 &&
                  rle(chunk(entry(read(root / "out/h.mowb"), 1), "fact"), 0) == 96000,
              "a FLAC and an Ogg that say what they can hold: still made (2 s at 48 kHz)");
    }

    // A truncated bank, and a bank whose entries overlap
    {
        const Bytes whole = bank({t1, t2});
        write(root / "mod/sound/b/7.wav", wav(44100, 44100));
        const std::map<unsigned, std::pair<fs::path, std::string>> t = {
            {1, {root / "mod/sound/b/7.wav", "sound/b/7.wav"}}};
        bool all = true;
        for (std::size_t cut : {std::size_t(0), std::size_t(0x1F), std::size_t(0x40), whole.size() / 2, whole.size() - 1}) {
            write(root / "disc/sound/cut.mowb", Bytes(whole.begin(), whole.begin() + std::ptrdiff_t(cut)));
            lines.clear();
            all = all && ui::mods_sound::make_bank(root / "disc/sound/cut.mowb", t, root / "out/cut.mowb", lines) == 0 &&
                  !fs::exists(root / "out/cut.mowb") && lines.size() == 1;
        }
        check(all, "a bank cut short (at 0, 31, 64 bytes, half, one byte less): no bank, a line, no crash");
        Bytes over = bank({t1, t2, t2});   // every entry says it is the whole body
        const std::uint32_t hend = rbe(over, 0x14);
        for (int i = 0; i < 4; i++) {
            const std::size_t e = 0x20 + std::size_t(i) * 12;
            for (int s = 0; s < 4; s++) {
                over[e + 4 + s] = std::uint8_t((over.size() - hend) >> (24 - 8 * s));
                over[e + 8 + s] = std::uint8_t(hend >> (24 - 8 * s));
            }
        }
        write(root / "disc/sound/over.mowb", over);
        lines.clear();
        check(ui::mods_sound::make_bank(root / "disc/sound/over.mowb", t, root / "out/over.mowb", lines) == 0 &&
                  !fs::exists(root / "out/over.mowb") && lines.size() == 1 &&
                  lines[0].find("not a sound bank") != std::string::npos,
              "a bank whose 4 entries are each the whole body (sizes add up to 4 times the file): refused");
    }

    // A .mosb whose names are made up: one that runs long, and cues that share one long name
    {
        std::map<std::string, unsigned> cues;
        const Bytes longName = mosb({std::string(5000, 'a'), "v111400100"}, {0, 1});
        check(ui::mods_sound::cue_entries(longName, cues) && cues.size() == 1 && cues.count("v111400100"),
              "a cue name of 5000 bytes is not read (past 1 KB): the other cues are");
        std::vector<std::string> names(20, "b");
        names[0] = std::string(1000, 'a');
        Bytes shared = mosb(names, std::vector<std::uint32_t>(20, 0));
        const std::size_t t1At = 0x60 + 0x14 * 20;
        for (int i = 1; i < 20; i++)
            for (int s = 0; s < 4; s++) shared[t1At + 0x1C * std::size_t(i) + s] = 0;   // (all say the 1000-byte name)
        cues["x"] = 1;
        check(!ui::mods_sound::cue_entries(shared, cues) && cues.empty(),
              "20 cues that all point at one 1000-byte name (20 times the file's size read): no map");
        check(ui::mods_sound::cue_entries(mosb(names, std::vector<std::uint32_t>(20, 0)), cues) && cues.size() == 2,
              "the same names each its own: read");
    }

    // A write that fails: the temporary file's name is a folder, so it can't be opened. No bank, a line, the folder
    // (not ours) left as it was, and no other .part file left
    {
        const fs::path blocked = root / ("out/blocked.mowb." + std::to_string(getpid()) + ".part");
        fs::create_directories(blocked);
        write(blocked / "keep.txt", Bytes{'k'});
        lines.clear();
        const std::size_t wrote = ui::mods_sound::make_bank(root / "disc/sound/b.mowb", tracks, root / "out/blocked.mowb", lines);
        for (const std::string& l : lines) std::printf("     (%s)\n", l.c_str());
        check(wrote == 0 && !lines.empty() && lines.back().find("can't be written") != std::string::npos &&
                  !fs::exists(root / "out/blocked.mowb") && fs::is_regular_file(blocked / "keep.txt"),
              "a bank that can't be written: none made, a line, nothing of ours left, the folder in the way kept");
        // The path is a folder: whatever the system does with the rename, no .part file is left
        fs::create_directories(root / "out/adir");
        write(root / "out/adir/keep.txt", Bytes{'k'});
        lines.clear();
        ui::mods_sound::make_bank(root / "disc/sound/b.mowb", tracks, root / "out/adir", lines);
        bool part = false;
        for (const auto& f : fs::directory_iterator(root / "out"))
            if (f.path().extension() == ".part" && f.path() != blocked) part = true;
        check(!part, "a bank whose path is a folder: no .part file is left");
    }

    // run(): the mods in use from PS3_VFS_MODS, the disc in PS3_VFS_ROOT, the folder DES_MODS_MUSIC_DIR
    {
        write(root / "game/USRDIR/sound/b.mowb", bank({t1, t2}));
        write(root / "game/USRDIR/movie/ds_title.pam", Bytes(16, 0));
        const Bytes tv = track(3500, 0xC3, 1);
        write(root / "game/USRDIR/sound/c.mowb", bank({t1, tv, t2}));   // (entry 2 is a voice)
        write(root / "game/USRDIR/sound/c.mosb", mosb({"m010000000", "v111400100", "v111400300"}, {0, 1, 2}));
        ps3_setenv("PS3_VFS_ROOT", (root / "game").generic_string().c_str());
        const std::string modList = (root / "mod").generic_string();
        const fs::path music = root / "music";
        const std::string mine = "files-" + std::to_string(getpid());
#ifdef _WIN32
        const std::string alive = "files-4";   // (System: always there, and not this user's)
#else
        const std::string alive = "files-1";   // (init)
#endif
        auto start = [&](const fs::path& dir) {
            ps3_setenv("PS3_VFS_MODS", modList.c_str());
            ps3_setenv("DES_MODS_MUSIC_DIR", dir.generic_string().c_str());
            ui::mods::apply(fs::path());
            ui::mods_sound::run();
            return std::string(std::getenv("PS3_VFS_MODS"));
        };
        // A folder that holds the user's own files: not used, nothing in it removed
        write(root / "user/files/notes.txt", Bytes{'x'});
        write(root / "user/files/sound/b.mowb", Bytes{'y'});
        write(root / "user/files-12/sound/b.mowb", Bytes{'z'});
        const std::string l1 = start(root / "user");
        check(l1 == modList && fs::exists(root / "user/files/notes.txt") && fs::exists(root / "user/files/sound/b.mowb") &&
                  fs::exists(root / "user/files-12/sound/b.mowb") && !fs::exists(root / "user/mod_sound.txt"),
              "a given folder with other files in it: not used, nothing written or removed");
        // An empty one: this game's folder, first in PS3_VFS_MODS
        const std::string l2 = start(music);
        check(fs::is_regular_file(music / "mod_sound.txt") && fs::is_regular_file(music / mine / "sound/b.mowb") &&
                  l2 == (music / mine).generic_string() + "|" + modList,
              "an empty folder: made the port's, the bank in this game's own folder, first in PS3_VFS_MODS");
        // Another game's folder: kept while that game runs; a stopped game's and the old shared one removed, but only
        // the files this writes
        write(music / alive / "sound/b.mowb", Bytes{'a'});
        write(music / "files-2147483600/sound/b.mowb", Bytes{'d'});
        write(music / "files-2147483600/sound/b.mowb.2147483600.part", Bytes{'d'});
        write(music / "files-2147483600/sound/keep.txt", Bytes{'k'});
        write(music / "files/sound/c.mowb", Bytes{'o'});
        write(music / "other/sound/b.mowb", Bytes{'u'});
        start(music);
        check(fs::exists(music / alive / "sound/b.mowb"), "a running game's banks are kept");
        check(!fs::exists(music / "files-2147483600/sound/b.mowb") &&
                  !fs::exists(music / "files-2147483600/sound/b.mowb.2147483600.part") &&
                  fs::exists(music / "files-2147483600/sound/keep.txt") && !fs::exists(music / "files"),
              "a stopped game's banks and .part files are removed (and the old shared folder), nothing else");
        check(fs::exists(music / "other/sound/b.mowb") && fs::is_regular_file(music / mine / "sound/b.mowb"),
              "folders of other names are left alone; this game's bank is there");
        // Music off: this game's banks go too
        ps3_setenv("DES_MODS_MUSIC", "0");
        const std::string l3 = start(music);
        ps3_setenv("DES_MODS_MUSIC", "");
        check(l3 == modList && !fs::exists(music / mine), "DES_MODS_MUSIC=0: the mods' banks as they are, none written");
        // Files named by a cue: through the bank's .mosb, the number wins in one mod, a cue the bank hasn't is skipped
        write(root / "cues/sound/c/V111400100.WAV", wav(44100, 44100 * 2, 1));
        write(root / "cues/sound/c/v111400100.loop", Bytes{'n', 'o', 'n', 'e'});
        write(root / "cues/sound/c/v111400300.wav", wav(44100, 44100));
        write(root / "cues/sound/c/3.wav", wav(44100, 44100 * 4));
        write(root / "cues/sound/c/v999999999.wav", wav(44100, 44100));
        ps3_setenv("PS3_VFS_MODS", (root / "cues").generic_string().c_str());
        ps3_setenv("DES_MODS_MUSIC_DIR", music.generic_string().c_str());
        ui::mods::apply(fs::path());
        ui::mods_sound::run();
        const Bytes cb = read(music / mine / "sound/c.mowb");
        check(cb.size() > 0x20 && rbe(cb, 0x10) == 4 && entry(cb, 1) == t1 && entry(cb, 3) != t2,
              "cues: the bank is written; entry 1 is as it was, entry 3 is a stand-in");
        const Bytes cs = entry(cb, 2), cn = entry(cb, 3);
        const Bytes csb = chunk(cs, "SBst"), cnb = chunk(cn, "SBst");
        check(chunk(cs, "fmt ").size() > 3 && chunk(cs, "fmt ")[2] == 1 && csb.size() > 8 &&
                  std::string(reinterpret_cast<const char*>(csb.data() + 8)).find("sound/c/V111400100.WAV") !=
                      std::string::npos &&
                  chunk(cs, "smpl").empty(),
              "cues: V111400100.WAV is entry 2, a voice, named as the file is, with its .loop file (none)");
        check(rle(chunk(cn, "fact"), 0) == 4 * 48000 &&
                  std::string(reinterpret_cast<const char*>(cnb.data() + 8)).find("sound/c/3.wav") != std::string::npos,
              "cues: 3.wav and v111400300.wav are both entry 3: the number's is used");
        // A bank with no .mosb of its own for the cue: the file is skipped, nothing else is lost
        write(root / "cues2/sound/b/v111400100.wav", wav(44100, 44100));
        write(root / "cues2/sound/b/1.wav", wav(44100, 44100));
        ps3_setenv("PS3_VFS_MODS", (root / "cues2").generic_string().c_str());
        ui::mods::apply(fs::path());
        ui::mods_sound::run();
        check(rbe(read(music / mine / "sound/b.mowb"), 0x10) == 3 &&
                  entry(read(music / mine / "sound/b.mowb"), 1) != t1 && !fs::exists(music / mine / "sound/c.mowb"),
              "cues: a bank with no .mosb: its cue file is skipped, its numbered file is made");
        // Two files for one entry in one mod: the first by name (2.ogg before 2.wav) whichever was written first
        bool sorted = true;
        for (int order = 0; order < 2; order++) {
            fs::remove_all(root / "dup", ec);
            if (order == 0) {
                write(root / "dup/sound/b/2.ogg", ogg(48000, 96000));
                write(root / "dup/sound/b/2.wav", wav(44100, 44100 * 5));
            } else {
                write(root / "dup/sound/b/2.wav", wav(44100, 44100 * 5));
                write(root / "dup/sound/b/2.ogg", ogg(48000, 96000));
            }
            ps3_setenv("PS3_VFS_MODS", (root / "dup").generic_string().c_str());
            ui::mods::apply(fs::path());
            ui::mods_sound::run();
            const Bytes sb2 = chunk(entry(read(music / mine / "sound/b.mowb"), 2), "SBst");
            sorted = sorted && sb2.size() > 8 &&
                     std::string(reinterpret_cast<const char*>(sb2.data() + 8)).find("sound/b/2.ogg") != std::string::npos;
        }
        check(sorted, "2.ogg and 2.wav in one mod, written in either order: the first by name (2.ogg) is used every time");
        ps3_setenv("PS3_VFS_MODS", modList.c_str());

        // A movie's name in another case than the game's: the runtime finds it on every system (docs/143)
        check(ui::mods::movie_found("movie/ds_title.webm") && ui::mods::movie_found("movie/DS_TITLE.webm") &&
                  ui::mods::movie_found("movie/ds_title.WEBM") && ui::mods::movie_found("menu/x.webm"),
              "a movie's name in any case is found");
        ps3_setenv("PS3_VFS_MODS", "");
        ps3_setenv("DES_MODS_MUSIC_DIR", "");
        ps3_setenv("PS3_VFS_ROOT", "");
    }

    fs::remove_all(root, ec);
    std::printf("mods_sound_check: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}

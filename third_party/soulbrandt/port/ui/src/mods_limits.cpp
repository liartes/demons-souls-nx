// Written for Demon's Souls (docs/187 section 5). See mods_limits.hpp.
#include "mods_limits.hpp"

#include "../../des_meter.h"
#include "mods.hpp"
#include "ui.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>

namespace ui::mods_limits {
namespace {

constexpr auto kToastDuration = std::chrono::seconds(10);   // (more to read than a co-op notice)
constexpr int kLoaderHeap = 4, kHeapFull = 5;               // des_ui.h's kinds

std::mutex sMtx;
std::vector<Reached> sReached;
std::vector<std::string> sToasts;   // the texts still to show
std::atomic<bool> sPending{false};
std::atomic<int> sWorld{-1};   // the last area's world, -1 before the first
// This area's files from mods: each one once (the hook hears of a file at each open and stat), and the bytes by mod
std::set<std::string> sSeen;
std::map<std::string, std::uint64_t> sBytes;
// The files from mods before the first area: the menus' and the start's, which stay loaded in every area
std::map<std::string, std::uint64_t> sAlways;
bool sInArea = false;

// A path with '/' separators and lower case, to compare a served file with a mod's folder
std::string folded(std::string s) {
    for (char& c : s) c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The mod in use whose folder holds host ("" when none does: a folder of merged files, say)
std::string owner(const char* host) {
    const std::string h = folded(host);
    for (const mods::Mod& m : mods::in_use()) {
        if (m.root.empty()) continue;
        std::string r = folded(mods::utf8(m.root));
        while (!r.empty() && r.back() == '/') r.pop_back();
        if (h.size() > r.size() && h.compare(0, r.size(), r) == 0 && h[r.size()] == '/') return m.name;
    }
    return "";
}

std::string largest_locked() {
    std::map<std::string, std::uint64_t> all = sAlways;
    for (const auto& [mod, b] : sBytes) all[mod] += b;
    std::string most;
    std::uint64_t bytes = 0;
    for (const auto& [mod, b] : all)
        if (b > bytes) most = mod, bytes = b;
    return most;
}

// A heap's name for the player (des_memstat.cpp's names, docs/59's)
std::string heap_name(const std::string& h) {
    static const std::map<std::string, std::string> kNames = {
        {"MAIN", "Main heap"},     {"HAVOK", "Physics heap"}, {"HGSYS", "Graphics heap"},
        {"CORERES", "File loader"}, {"FFX", "Effects heap"},  {"MO", "Sound heap"},
        {"LUA", "Script heap"},    {"MENU", "Menu heap"},     {"TEMP", "Scratch heap"}, {"DEBUG", "Debug heap"},
        {"LOCAL", "Video memory"}};
    const auto it = kNames.find(h);
    return it != kNames.end() ? it->second : h;
}

std::string capital(std::string s) {
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

std::string in_quotes(const std::string& s) { return "\"" + s + "\""; }   // (as the Mods screens name a mod)

}  // namespace

std::vector<Reached> reached() {
    std::lock_guard<std::mutex> lk(sMtx);
    return sReached;
}

std::string largest_share() {
    std::lock_guard<std::mutex> lk(sMtx);
    return largest_locked();
}

std::vector<Meter> meter() {
    DesMeterRow rows[16];
    const unsigned n = des_memstat_meter(rows, 16);
    std::vector<Meter> out;
    if (!n) return out;   // (nothing measured: no mods)
    for (unsigned i = 0; i < n; i++) {
        if (!rows[i].size) continue;
        const double share = static_cast<double>(rows[i].peak) / rows[i].size;
        char v[16];
        std::snprintf(v, sizeof v, "%.0f%%", share * 100.0);
        out.push_back({heap_name(rows[i].name), share, v});
    }
    unsigned now = 0, most = 0, limit = 0;
    des_limits_lights(&now, &most, &limit);   // (the limit from the game side: 512, or 1024 with mods)
    if (limit) {
        char v[32];
        std::snprintf(v, sizeof v, "%u of %u", most, limit);
        out.push_back({"Point lights", static_cast<double>(most) / limit, v});
    }
    std::stable_sort(out.begin(), out.end(), [](const Meter& a, const Meter& b) { return a.share > b.share; });
    return out;
}

std::string meter_rml() {
    const std::vector<Meter> rows = meter();
    if (rows.empty()) return "";
    constexpr std::size_t kShown = 4;
    std::string rml = "<mods-meter><meter-head>Memory in this area</meter-head>";
    for (std::size_t i = 0; i < rows.size() && i < kShown; i++) {
        char width[32];
        std::snprintf(width, sizeof width, "%.1f%%", std::clamp(rows[i].share, 0.0, 1.0) * 100.0);
        rml += "<meter-row><meter-name>" + escape(rows[i].name) + "</meter-name><meter-gauge><menu-fill style=\"width: " +
               width + "\"/></meter-gauge><meter-value>" + escape(rows[i].value) + "</meter-value></meter-row>";
    }
    if (rows.size() > kShown) {
        char rest[64];
        std::snprintf(rest, sizeof rest, "The rest: %.0f%% or less.", rows[kShown].share * 100.0);
        rml += std::string("<meter-rest>") + rest + "</meter-rest>";
    }
    return rml + "</mods-meter>";
}

std::string reached_rml() {
    std::string rml;
    for (const Reached& r : reached())
        rml += "<summary-note class=\"warning\"><icon class=\"warning\"/>" + escape(r.text) + "</summary-note>";
    return rml;
}

int current_world() { return sWorld.load(std::memory_order_acquire); }

bool pending() { return sPending.load(std::memory_order_acquire); }

void drain() {
    std::vector<std::string> texts;
    {
        std::lock_guard<std::mutex> lk(sMtx);
        texts.swap(sToasts);
        sPending = false;
    }
    for (const std::string& t : texts) {
        std::fprintf(stderr, "[ui] limit notice shown: %s\n", t.c_str());
        push_toast({
            .type = "warning",
            .title = "A mod reached one of the game's limits",
            .content = "<toast-message-text>" + escape(t) + "</toast-message-text>",
            .duration = kToastDuration,
        });
    }
}

void discard() {
    std::lock_guard<std::mutex> lk(sMtx);
    sToasts.clear();
    sPending = false;
}

void add_for_tests(const std::string& text, const std::string& mod) {
    std::lock_guard<std::mutex> lk(sMtx);
    sReached.push_back({text, mod});
}

}  // namespace ui::mods_limits

using namespace ui::mods_limits;

// des_ui.h: a limit reached with mods on, the first time this session (des_limits.cpp).
extern "C" void des_ui_limit_reached(int kind, const char* limit, const char* what, const char* detail) {
    const std::string d = detail ? detail : "";
    std::lock_guard<std::mutex> lk(sMtx);
    std::string text, mod;
    if (kind == kHeapFull) {
        text = heap_name(d) + " is full: " + (what ? what : "") + ".";
        mod = largest_locked();
    } else if (kind == kLoaderHeap) {
        // (the detail: "<mod>: <file>, <size> MB, the heap at most <n> MB", des_vram.cpp)
        const std::size_t colon = d.find(": ");
        mod = colon != std::string::npos ? d.substr(0, colon) : "";
        const std::size_t comma = d.find(", ", colon == std::string::npos ? 0 : colon);
        const std::string file = colon != std::string::npos && comma != std::string::npos
                                     ? d.substr(colon + 2, comma - colon - 2)
                                     : "";
        text = "A file is bigger than the file loader can hold" + (file.empty() ? "" : " (" + file + ")") + ": " +
               (what ? what : "") + ".";
    } else {
        text = capital(limit ? limit : "") + ": " + (what ? what : "") + ".";
        mod = largest_locked();
    }
    if (!mod.empty())
        text += kind == kLoaderHeap ? " The file is from " + in_quotes(mod) + "."
                                    : " Most of this area's mod files come from " + in_quotes(mod) + ".";
    std::fprintf(stderr, "%s%s\n", kToldMark, text.c_str());   // (the crash dialog reads it from the crash's log)
    sReached.push_back({text, mod});
    sToasts.push_back(text);
    sPending = true;
}

// des_ui.h: a new area began (des_memstat.cpp): the mods' share starts again.
extern "C" void des_ui_mods_area(int world) {
    sWorld.store(world, std::memory_order_release);
    std::lock_guard<std::mutex> lk(sMtx);
    if (!sInArea) {   // (what came before the first area stays loaded: it counts in every one)
        sInArea = true;
        sAlways.swap(sBytes);
    }
    sSeen.clear();
    sBytes.clear();
    std::fprintf(stderr, "[mods] a new area: world %d (the memory meter and the mods' share start again)\n", world);
}

// des_ui.h: a file a mod serves (des_memstat.cpp, from ps3recomp's mods hook).
extern "C" void des_ui_mods_file_seen(const char* rel, int, const char* host) {
    if (!rel || !host) return;
    {
        std::lock_guard<std::mutex> lk(sMtx);
        if (!sSeen.insert(rel).second) return;
    }
    const std::string mod = owner(host);
    if (mod.empty()) return;
    std::error_code ec;
    const auto size = std::filesystem::file_size(ui::mods::from_utf8(host), ec);
    if (ec) return;
    std::lock_guard<std::mutex> lk(sMtx);
    sBytes[mod] += size;
}

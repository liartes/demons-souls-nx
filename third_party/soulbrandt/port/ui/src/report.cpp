// Problem reports (see report.hpp). Adapted for Demon's Souls from FFCCEOT-Recomp's report.cpp (the zip writer, the
// redaction, the system facts, the issue link and the log tee); the data folder follows FFCCEOT-Recomp's main.cpp.
#include "report.hpp"

#include "crc32.hpp"
#include "host.hpp"
#include "host_pads.hpp"
#include "log_runs.hpp"
#include "mods_limits.hpp"
#include "mods.hpp"
#include "portable.hpp"
#include "report_addresses.hpp"
#include "settings.hpp"
#include "setup_engine.hpp"  // (setup::disc_summary: what setup found of the disc copy)
#include "setup_pc.hpp"  // (setup::hdr_on, for the displays' lines)
#include "version.hpp"
#if defined(PS3RECOMP_RSX_HAL)
#include "renderer.hpp"  // (ui::gpu::adapter_facts: the GPU the game draws with, for the Linux report)
#endif
#include "../../des_rsx_route.h"  // the renderer calls below: through rsx_out in a PS3RECOMP_RSX_HAL build

#include <stb_image_write.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// (after windows.h)
#include <d3d12.h>
#include <dxgi1_6.h>
#include <fcntl.h>
#include <intrin.h>
#include <psapi.h>
#include <setupapi.h>  // (the graphics card's PCI Express link, system_info)
#include <io.h>
#include <objbase.h>
#include <shellapi.h>
#include <share.h>
#include <shlobj.h>
#include <winevt.h>
#else
#include "platform.hpp"

#include <SDL3/SDL.h>  // (the displays, for system_info)
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>  // (_NSGetArgv: a Mac has no /proc)
#include <mach-o/dyld.h>  // (_NSGetExecutablePath, and the libraries loaded: other_modules)
#include <mach/mach.h>    // (the memory: system_info)
#include <sys/sysctl.h>   // (the CPU, the macOS version, the swap: system_info)
#endif

#include <cerrno>

extern char** environ;
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <map>
#include <initializer_list>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <thread>

extern "C" void ps3_setenv(const char* name, const char* value);  // boot_main.cpp: through the getenv cache
extern "C" void ps3_diag_report(FILE* out, unsigned sample_sec);   // boot_main.cpp: what every thread is doing
extern "C" void* rsx_d3d12_device(void);                           // the D3D12 backend's device, or null
extern "C" int cellPad_host_controller(int i, char* id, int idn, char* name, int namen);  // cellPad.h: the i-th pad
extern "C" unsigned ppu_boot_frames_presented(void);               // boot_main.cpp: the game's frames so far
extern "C" uint32_t vm_rsx_local_size(void);                        // ps3recomp vm.h: RSX local memory's size
extern "C" uint32_t vm_sysmem_size(void);                           // ps3recomp vm.h: the game's memory window
extern "C" uint32_t vm_sysmem_high_size(void);                      // ps3recomp vm.h: its second range
extern "C" unsigned des_limits_summary(char* out, unsigned n);      // des_limits.cpp: the game's limits reached

namespace ui::report {

namespace {

std::filesystem::path g_data_dir;
bool g_data_dir_resolved = false;
std::filesystem::path g_log_path;

// Replaces every occurrence of `what` in `text` (ignoring case) with `with`. With `whole_word`, only where it is not
// part of a longer word ("jon" in "JonathanDC64" stays).
void replace_all(std::string& text, const std::string& what, const std::string& with, bool whole_word = false) {
    if (what.size() < 3) return;
    std::string lower = text, needle = what;
    for (char& c : lower) c = char(std::tolower((unsigned char)c));
    for (char& c : needle) c = char(std::tolower((unsigned char)c));
    const auto word = [&](size_t i) { return i < lower.size() && (std::isalnum((unsigned char)lower[i]) || lower[i] == '_'); };
    std::string out;
    size_t at = 0;
    for (size_t f = lower.find(needle); f != std::string::npos; f = lower.find(needle, f + 1)) {
        if (f < at) continue;
        if (whole_word && ((f > 0 && word(f - 1)) || word(f + needle.size()))) continue;
        out.append(text, at, f - at);
        out += with;
        at = f + needle.size();
    }
    out.append(text, at, std::string::npos);
    text = std::move(out);
}

std::string env(const char* name) {
    const char* v = std::getenv(name);
    return v ? v : "";
}

// The controllers on the game's ports now, in port order: each one's PAD_CONTROLLER name and what it is, as
// Settings > Controls > Controller lists them ("controller1 (Steam Deck)"); "none" without one.
std::string controllers_now() {
    std::string s;
    char id[16], name[64];
    for (int i = 0; cellPad_host_controller(i, id, int(sizeof id), name, int(sizeof name)); ++i) {
        if (!s.empty()) s += ", ";
        s += id;
        if (*name) s += std::string(" (") + name + ")";
    }
    return s.empty() ? "none" : s;
}

bool env_on(const char* name) {
    const char* v = std::getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}

unsigned long long env_u64(const char* name) {
    const char* v = std::getenv(name);
    return v && *v ? std::strtoull(v, nullptr, 10) : 0;
}

#ifdef _WIN32
std::filesystem::path exe_path() {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return {};
    return std::filesystem::path(std::wstring(buf, n));
}

// A folder of the user's that Windows knows (%APPDATA%, %LOCALAPPDATA%), wherever it has been moved.
std::filesystem::path known_user_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::filesystem::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) out = std::filesystem::path(p);
    CoTaskMemFree(p);
    return out;
}

// %APPDATA% and %LOCALAPPDATA% (user_folders).
setup::UserFolders system_user_folders() {
    return {known_user_folder(FOLDERID_RoamingAppData), known_user_folder(FOLDERID_LocalAppData)};
}

// DES_USER_FOLDERS's (user_folders).
setup::UserFolders test_user_folders(const std::string& given) {
    const std::filesystem::path base(widen(given));
    return {base / L"Roaming", base / L"Local"};
}

// The command line's arguments (the program first), and the command line as the process got it.
std::vector<std::string> command_line_args() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    for (int i = 0; argv && i < argc; i++) args.push_back(narrow(argv[i]));
    if (argv) LocalFree(argv);
    return args;
}

std::string command_line_text() {
    return narrow(GetCommandLineW());
}

// The environment's NAME=value strings.
std::vector<std::string> environment_strings() {
    std::vector<std::string> out;
    if (LPWCH env = GetEnvironmentStringsW()) {
        for (const wchar_t* p = env; *p; p += std::wcslen(p) + 1) out.push_back(narrow(p));
        FreeEnvironmentStringsW(env);
    }
    return out;
}

unsigned long process_id() {
    return GetCurrentProcessId();
}

// Cuts the open file `f` to `size` bytes; positions and sizes past 2 GB.
void truncate_file(FILE* f, long long size) {
    _chsize_s(_fileno(f), __int64(size));
}

int seek_file(FILE* f, long long offset, int origin) {
    return _fseeki64(f, offset, origin);
}

long long tell_file(FILE* f) {
    return _ftelli64(f);
}

// COM on a report's thread (ShellExecute).
void begin_report_thread() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
}

void end_report_thread() {
    CoUninitialize();
}

// The user's account and the PC's name (reports leave them out).
std::string user_name() {
    return env("USERNAME");
}

std::string pc_name() {
    return env("COMPUTERNAME");
}

// Windows' id for this installation (a random GUID made when Windows was set up), or "".
std::string machine_id() {
    char id[64] = "";
    DWORD size = sizeof id;
    return RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", "MachineGuid",
                        RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, id, &size) == ERROR_SUCCESS
               ? std::string(id)
               : std::string();
}

#else
// The program's path as it was started. /proc/self/exe follows the running file wherever it goes: once an update
// has moved this version into .previous/ (updates.cpp), it names that copy, and a start from it would run the old
// version again. So it is read once, at the start, as GetModuleFileNameW keeps the path the exe was loaded from.
std::filesystem::path exe_path() {
    static const std::filesystem::path exe = [] {
        std::error_code ec;
#if defined(__APPLE__)
        // (a Mac: the path the program was started by, which the loader keeps; without its links and dots)
        char path[4096];
        uint32_t size = sizeof path;
        if (_NSGetExecutablePath(path, &size) != 0) return std::filesystem::path{};
        const auto p = std::filesystem::canonical(path, ec);
#else
        const auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
        return ec ? std::filesystem::path{} : p;
    }();
    return exe;
}
[[maybe_unused]] const std::filesystem::path g_exe_at_start = exe_path();  // (read before main, before any update)

// $XDG_DATA_HOME, else ~/.local/share, for both (user_folders); on a Mac ~/Library/Application Support, where its
// programs keep theirs.
setup::UserFolders system_user_folders() {
#if defined(__APPLE__)
    const std::string home = env("HOME");
    const std::filesystem::path base =
        home.empty() ? std::filesystem::path{} : std::filesystem::path(home) / "Library" / "Application Support";
#else
    const std::string xdg = env("XDG_DATA_HOME"), home = env("HOME");
    const std::filesystem::path base = !xdg.empty()    ? std::filesystem::path(xdg)
                                       : !home.empty() ? std::filesystem::path(home) / ".local" / "share"
                                                       : std::filesystem::path{};
#endif
    return {base, base};
}

// DES_USER_FOLDERS's (user_folders).
setup::UserFolders test_user_folders(const std::string& given) {
    return {std::filesystem::path(given), std::filesystem::path(given)};
}

// The command line's arguments (the program first), and the command line as the process got it (quoted where an
// argument holds a space).
std::vector<std::string> command_line_args() {
    std::vector<std::string> args;
#if defined(__APPLE__)
    char** const argv = *_NSGetArgv();
    for (int i = 0, n = *_NSGetArgc(); argv && i < n; i++) args.emplace_back(argv[i] ? argv[i] : "");
#else
    std::ifstream f("/proc/self/cmdline", std::ios::binary);
    for (std::string a; std::getline(f, a, '\0');) args.push_back(a);
#endif
    return args;
}

std::string command_line_text() {
    std::string out;
    for (const std::string& a : command_line_args()) {
        if (!out.empty()) out += ' ';
        out += a.find(' ') != std::string::npos ? "\"" + a + "\"" : a;
    }
    return out;
}

// The environment's NAME=value strings.
std::vector<std::string> environment_strings() {
    std::vector<std::string> out;
    for (char** e = environ; e && *e; e++) out.push_back(*e);
    return out;
}

unsigned long process_id() {
    return (unsigned long)getpid();
}

// Cuts the open file `f` to `size` bytes; positions and sizes past 2 GB.
void truncate_file(FILE* f, long long size) {
    if (ftruncate(fileno(f), off_t(size)) != 0) {}
}

int seek_file(FILE* f, long long offset, int origin) {
    return fseeko(f, off_t(offset), origin);
}

long long tell_file(FILE* f) {
    return (long long)ftello(f);
}

void begin_report_thread() {}
void end_report_thread() {}

// The user's account and the PC's name (reports leave them out).
std::string user_name() {
    return env("USER");
}

std::string pc_name() {
    char host[256] = {};
    return gethostname(host, sizeof host - 1) == 0 ? std::string(host) : std::string();
}

// The system's id for this installation (systemd's /etc/machine-id, or D-Bus's copy of it), or "".
std::string machine_id() {
    for (const char* path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
        std::ifstream f(path);
        std::string id;
        if (f && std::getline(f, id)) {
            while (!id.empty() && std::isspace((unsigned char)id.back())) id.pop_back();
            if (!id.empty()) return id;
        }
    }
    return {};
}

#endif

// The PSN name given on the command line (--username NAME or --username=NAME), if any.
std::string psn_name() {
    const std::vector<std::string> args = command_line_args();
    std::string name;
    for (size_t i = 1; i < args.size(); i++) {
        if (args[i].rfind("--username=", 0) == 0) name = args[i].substr(11);
        else if (args[i] == "--username" && i + 1 < args.size()) name = args[i + 1];
    }
    return name;
}

// The online name (Settings, Network), which the runtime's NP messages print: the environment's, else the setting,
// else settings.ini's line (the crash dialog's process has not read the file).
std::string online_name() {
    for (const char* var : {"PS3_NP_ONLINE_ID", "DES_NET_NAME"})
        if (std::string v = env(var); !v.empty()) return v;
    if (std::string v = settings::get("DES_NET_NAME"); !v.empty()) return v;
    if (const std::string& file = settings::path(); !file.empty()) {
        if (FILE* f = open_file(widen(file), "r")) {
            char line[512];
            std::string name;
            while (name.empty() && std::fgets(line, sizeof line, f)) {
                std::string l = line;
                if (l.rfind("DES_NET_NAME", 0) != 0) continue;
                const size_t eq = l.find('=');
                if (eq == std::string::npos) continue;
                l = l.substr(eq + 1);
                const size_t a = l.find_first_not_of(" \t"), b = l.find_last_not_of(" \t\r\n");
                if (a != std::string::npos && b >= a) name = l.substr(a, b - a + 1);
            }
            std::fclose(f);
            return name;
        }
    }
    return {};
}

void put16(std::string& s, uint32_t v) {
    s += char(v & 0xFF);
    s += char((v >> 8) & 0xFF);
}
void put32(std::string& s, uint32_t v) {
    put16(s, v & 0xFFFF);
    put16(s, v >> 16);
}

// A zip of stored (uncompressed) files: the screenshot is a PNG already, the text is small and a save a few MB.
bool write_zip(const std::filesystem::path& path, const std::vector<File>& files) {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    ui::local_time(t, tm);
    const uint32_t dos_time = uint32_t(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2);
    const uint32_t dos_date = uint32_t(std::max(0, tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday);
    FILE* out = open_file(path, "wb");
    if (!out) return false;
    std::string central;
    uint32_t offset = 0;
    bool ok = true;
    for (const File& f : files) {
        const uint32_t crc = crc32(f.data.data(), f.data.size());
        std::string head;
        put32(head, 0x04034B50);
        put16(head, 20);      // version needed
        put16(head, 0x0800);  // names are UTF-8
        put16(head, 0);       // stored
        put16(head, dos_time);
        put16(head, dos_date);
        put32(head, crc);
        put32(head, uint32_t(f.data.size()));
        put32(head, uint32_t(f.data.size()));
        put16(head, uint32_t(f.name.size()));
        put16(head, 0);
        head += f.name;
        ok &= std::fwrite(head.data(), 1, head.size(), out) == head.size();
        if (!f.data.empty()) ok &= std::fwrite(f.data.data(), 1, f.data.size(), out) == f.data.size();
        put32(central, 0x02014B50);
        put16(central, 20);
        put16(central, 20);
        put16(central, 0x0800);
        put16(central, 0);
        put16(central, dos_time);
        put16(central, dos_date);
        put32(central, crc);
        put32(central, uint32_t(f.data.size()));
        put32(central, uint32_t(f.data.size()));
        put16(central, uint32_t(f.name.size()));
        put16(central, 0);  // extra
        put16(central, 0);  // comment
        put16(central, 0);  // disk
        put16(central, 0);  // internal attributes
        put32(central, 0);  // external attributes
        put32(central, offset);
        central += f.name;
        offset += uint32_t(head.size() + f.data.size());
    }
    std::string end;
    put32(end, 0x06054B50);
    put16(end, 0);
    put16(end, 0);
    put16(end, uint32_t(files.size()));
    put16(end, uint32_t(files.size()));
    put32(end, uint32_t(central.size()));
    put32(end, offset);
    put16(end, 0);
    ok &= std::fwrite(central.data(), 1, central.size(), out) == central.size();
    ok &= std::fwrite(end.data(), 1, end.size(), out) == end.size();
    ok &= std::fclose(out) == 0;
    return ok;
}

std::string url_encode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

// "C:\dev\x\work\disc\PS3_GAME" -> "<path>\PS3_GAME": the folders of this PC are left out, the file's name kept.
std::string replace_paths(const std::string& text, const std::regex& re, const char* keep_prefix_group) {
    std::string out;
    size_t at = 0;
    for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
        const std::smatch& m = *it;
        out.append(text, at, size_t(m.position(0)) - at);
        std::string prefix = keep_prefix_group ? m.str(1) : std::string();
        std::string path = m.str(keep_prefix_group ? 2 : 0);
        while (!path.empty() && (path.back() == '\\' || path.back() == '/' || path.back() == '.' || path.back() == ','))
            path.pop_back();
        const size_t slash = path.find_last_of("\\/");
        const std::string base = slash == std::string::npos ? std::string() : path.substr(slash + 1);
        static const std::string sep(1, char(std::filesystem::path::preferred_separator));  // (the platform's)
        out += prefix + "<path>" + (base.empty() ? "" : sep + base);
        out.append(m.str(keep_prefix_group ? 2 : 0), path.size(), std::string::npos);  // what was trimmed
        at = size_t(m.position(0) + m.length(0));
    }
    out.append(text, at, std::string::npos);
    return out;
}

// ---- The log: standard output and error through pipes, to where they went and to des.log ----

constexpr uint64_t kLogCap = 128ull << 20;   // past this the log keeps its first kLogKeep and goes on from there
constexpr uint64_t kLogKeep = 2ull << 20;

std::mutex g_log_lock;
FILE* g_log_file = nullptr;
uint64_t g_log_bytes = 0;
int g_tees = 0;
std::atomic<int> g_tee_idle{0};  // tee threads waiting for output with everything before it in the log file

// ---- The runs kept: des.log and coop.log, and the four before each (log_runs.hpp) ----
// A report quotes those of the last day. A friend's Leave co-op starts the game again twice (on the normal characters,
// then back in co-op), so with one run kept, the run a report was about was often gone (11-21: both lost-progress
// reports).
constexpr int kOlderRuns = runs::kOlder;
std::filesystem::path older_run(const std::filesystem::path& log, int back) { return runs::older(log, back); }
void keep_older_runs(const std::filesystem::path& log) { runs::keep(log, replace_file); }
bool kept_log(const std::wstring& name) { return runs::kept(name); }

// ---- The co-op log: a session's lines from the log, each with its time, in logs/coop.log ----
// A co-op session's story (the room, who joined and left, the loads the friends followed, what each game kept for the
// others) is a few lines a minute among thousands, and a report keeps only des.log's start and end. coop.log keeps those
// lines whole, each with the time it was printed (UTC, so that a host's and a friend's line up). The tee threads pick
// them out of what they copy to des.log, so the game's own threads do nothing more. It is made at the first such line:
// a run without one leaves the last session's as it was. The ones before it are kept as coop.prev.log to
// coop.prev4.log.

constexpr uint64_t kCoopCap = 32ull << 20;  // past this the file stops, with a note (des.log goes on)
constexpr size_t kCoopLine = 4096;          // of a longer line, its start
// The lines it keeps: the port's co-op lines, the rooms (psnr, psnr_host), matching, the network, the router's port
// forwarding, and the reports made meanwhile
const char* const kCoopTags[] = {"[coop]", "[psnr", "[sceNpMatching2]", "[sceNp]", "[upnp]", "[sys_net]", "[report]"};

std::filesystem::path g_coop_path;  // (start_log) beside the log, named as it is: "coop" for its "des"
std::atomic<bool> g_coop_open{false};  // this run's is made (read without the lock: a crash's report may hold it)
FILE* g_coop_file = nullptr;           // (these four under g_log_lock)
bool g_coop_failed = false;
uint64_t g_coop_bytes = 0;
int g_coop_day = -1;

bool coop_tagged(const char* p, size_t n) {
    if (n == 0 || p[0] != '[') return false;
    for (const char* tag : kCoopTags) {
        const size_t k = std::strlen(tag);
        if (n >= k && std::memcmp(p, tag, k) == 0) return true;
    }
    return false;
}

// One line (with its end) into coop.log, after its time. Under g_log_lock.
void coop_write(const char* line, size_t n) {
    if (!g_coop_file) {
        if (g_coop_path.empty() || g_coop_failed) return;
        // The main one's last session becomes coop.prev.log (another copy's, coop.<process>.log, has none)
        if (g_coop_path.filename() == "coop.log") keep_older_runs(g_coop_path);
        g_coop_file = open_file(g_coop_path, "wb");
        if (!g_coop_file) {
            g_coop_failed = true;
            return;
        }
        std::setvbuf(g_coop_file, nullptr, _IOFBF, 1 << 14);
        g_coop_open.store(true);
    }
    if (g_coop_bytes >= kCoopCap) return;
    const auto now = std::chrono::system_clock::now();
    const std::time_t secs = std::chrono::system_clock::to_time_t(now);
    const int ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &secs);
#else
    gmtime_r(&secs, &tm);
#endif
    char stamp[64];
    int k = 0;
    if (tm.tm_yday != g_coop_day) {  // the date at the start, and again when it changes
        g_coop_day = tm.tm_yday;
        k = std::snprintf(stamp, sizeof stamp, "== %04d-%02d-%02d (UTC)\n", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    }
    k += std::snprintf(stamp + k, sizeof stamp - size_t(k), "%02d:%02d:%02d.%03d ", tm.tm_hour, tm.tm_min, tm.tm_sec, ms);
    std::fwrite(stamp, 1, size_t(k), g_coop_file);
    std::fwrite(line, 1, n, g_coop_file);
    g_coop_bytes += size_t(k) + n;
    if (g_coop_bytes >= kCoopCap) {
        static const char kNote[] = "[log] (coop.log passed 32 MB: it stops here; des.log goes on)\n";
        std::fwrite(kNote, 1, sizeof kNote - 1, g_coop_file);
    }
}

// What a tee thread read: its co-op lines into coop.log. A read can end inside a line; its start waits in `carry` for
// the rest (each tee thread reads a pipe of its own, so it has its own). Under g_log_lock.
void coop_pick(const char* data, size_t n) {
    thread_local std::string carry;
    for (const char *p = data, *end = data + n; p < end;) {
        const char* nl = static_cast<const char*>(std::memchr(p, '\n', size_t(end - p)));
        const size_t len = size_t((nl ? nl + 1 : end) - p);
        if (carry.empty() && nl) {
            if (coop_tagged(p, len)) coop_write(p, len);
        } else {
            if (carry.size() < kCoopLine) carry.append(p, std::min(len, kCoopLine - carry.size()));
            if (nl) {
                if (carry.back() != '\n') carry += '\n';  // (a long line's start)
                if (coop_tagged(carry.data(), carry.size())) coop_write(carry.data(), carry.size());
                carry.clear();
            }
        }
        p += len;
    }
}

void log_write(const char* data, size_t n) {
    std::lock_guard<std::mutex> lock(g_log_lock);
    if (g_log_file) {
        coop_pick(data, n);
        if (g_log_bytes + n > kLogCap) {
            static const char kNote[] =
                "\n[log] (the log passed 128 MB: what followed its first 2 MB was dropped; it goes on from here)\n";
            std::fflush(g_log_file);
            truncate_file(g_log_file, (long long)kLogKeep);
            seek_file(g_log_file, (long long)kLogKeep, SEEK_SET);
            std::fwrite(kNote, 1, sizeof kNote - 1, g_log_file);
            g_log_bytes = kLogKeep + sizeof kNote - 1;
        }
        std::fwrite(data, 1, n, g_log_file);
        g_log_bytes += n;
    }
}

void log_flush_now() {
    std::lock_guard<std::mutex> lock(g_log_lock);
    if (g_log_file) std::fflush(g_log_file);
    if (g_coop_file) std::fflush(g_coop_file);
}

#ifdef _WIN32
struct Tee {
    HANDLE read;
    HANDLE out;  // where the output was going (a copy of that handle), or null
};

// One per pipe: copies what the program prints to where it was going and into the log. The log file is buffered and
// flushed whenever the pipe has nothing more waiting, so a burst of messages costs one file write, not one per line.
DWORD WINAPI tee_thread(LPVOID arg) {
    Tee t = *static_cast<Tee*>(arg);
    delete static_cast<Tee*>(arg);
    std::vector<char> buf(1 << 16);
    bool idle = true;
    g_tee_idle.fetch_add(1);
    for (;;) {
        DWORD n = 0;
        const BOOL got = ReadFile(t.read, buf.data(), DWORD(buf.size()), &n, nullptr);
        if (idle) g_tee_idle.fetch_sub(1);
        idle = false;
        if (!got || n == 0) break;
        if (t.out) {
            const char* p = buf.data();
            for (DWORD left = n; left;) {
                DWORD w = 0;
                if (!WriteFile(t.out, p, left, &w, nullptr) || w == 0) {
                    t.out = nullptr;  // (that console or file is gone: the log goes on)
                    break;
                }
                p += w;
                left -= w;
            }
        }
        log_write(buf.data(), n);
        DWORD waiting = 0;
        if (PeekNamedPipe(t.read, nullptr, 0, nullptr, &waiting, nullptr) && waiting == 0) {
            log_flush_now();
            idle = true;  // (only this thread may look at the pipe: another's look waits for this thread's read)
            g_tee_idle.fetch_add(1);
        }
    }
    return 0;
}

bool valid(HANDLE h) {
    return h && h != INVALID_HANDLE_VALUE;
}

HANDLE dup_handle(HANDLE h) {
    HANDLE out = nullptr;
    if (!valid(h) ||
        !DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &out, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return nullptr;
    return out;
}

// A pipe whose writing end takes over the C runtime's descriptors `fds` (1, 2 or both) and the matching standard
// handles; a thread copies what comes out of it to `original` and the log.
bool tee(std::initializer_list<int> fds, HANDLE original, int slot) {
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, nullptr, 1 << 20)) return false;  // (a burst of messages fits without waiting)
    // A copy of its own: the _dup2 calls below close the C runtime's descriptors, and with them the handle that was
    // there, whose number the pipe's end could then take (the tee would then read its own output, without end).
    HANDLE out = dup_handle(original);
    // Text mode, as the descriptors were: "\n" is still written as "\r\n" (play.sh's play.txt is unchanged).
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(write), _O_TEXT);
    if (fd < 0) {
        CloseHandle(read);
        CloseHandle(write);
        if (out) CloseHandle(out);
        return false;
    }
    for (int target : fds) {
        FILE* stream = target == 1 ? stdout : stderr;
        std::fflush(stream);
        _dup2(fd, target);
        SetStdHandle(target == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE, write);
        // A program started without standard output has its streams closed (descriptor -2): printf would write
        // nothing even with the descriptor on the pipe. Open the stream (on NUL) so that it has a descriptor.
        if (_fileno(stream) < 0) std::freopen("NUL", "w", stream);
        if (_fileno(stream) >= 0 && _fileno(stream) != target) _dup2(fd, _fileno(stream));
        std::setvbuf(stream, nullptr, _IONBF, 0);
    }
    (void)slot;
    g_tees++;
    HANDLE thread = CreateThread(nullptr, 0, tee_thread, new Tee{read, out}, 0, nullptr);
    if (thread) CloseHandle(thread);
    return thread != nullptr;
}
#else
// Where standard output and error went before the tee took them over (a descriptor of their own, kept for start_again:
// crash_report_posix.cpp), -1 when they went nowhere that still reads, or -2 while the tee hasn't taken them over.
int g_original_out = -2;
int g_original_err = -2;

// Copies to `out`, never holding the game up for long: a terminal or a program reading the game's output that stops
// taking it would otherwise stop the game's every thread that prints, once the pipe behind them is full (#670: a
// game started by an older version's Play wrote to a pipe that nobody read). 4 KB at a time, each when `out` has
// room; when it has had none for 2 s, the copy to it stops for good (the log goes on). false then.
bool copy_out(int out, const char* p, size_t n) {
    while (n) {
        pollfd pf{out, POLLOUT, 0};
        int ready;
        do ready = poll(&pf, 1, 2000);
        while (ready < 0 && errno == EINTR);
        if (ready <= 0 || (pf.revents & (POLLERR | POLLHUP | POLLNVAL))) return false;
        const ssize_t w = ::write(out, p, n < 4096 ? n : 4096);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;  // (that terminal or file is gone: the log goes on)
        p += w;
        n -= size_t(w);
    }
    return true;
}

// One per pipe, as on Windows: what the program prints, to where it was going (a copy of that descriptor, or -1) and
// into the log, which is flushed whenever the pipe has nothing more waiting.
void tee_thread(int read_fd, int out) {
    // A reader that has gone is an error for the write, not SIGPIPE ending the game (the network ignores it for the
    // whole process later; this can come before).
    sigset_t pipe_signal;
    sigemptyset(&pipe_signal);
    sigaddset(&pipe_signal, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_signal, nullptr);
    std::vector<char> buf(1 << 16);
    bool idle = true;
    g_tee_idle.fetch_add(1);
    for (;;) {
        ssize_t n;
        do n = ::read(read_fd, buf.data(), buf.size());
        while (n < 0 && errno == EINTR);
        if (idle) g_tee_idle.fetch_sub(1);
        idle = false;
        if (n <= 0) break;
        if (out >= 0 && !copy_out(out, buf.data(), size_t(n))) {
            out = -1;
            static const char kNote[] = "[log] what the game prints stopped going where it went (nothing takes it "
                                        "there any more): it goes on in this log only\n";
            log_write(kNote, sizeof kNote - 1);
        }
        log_write(buf.data(), size_t(n));
        int waiting = 0;
        if (ioctl(read_fd, FIONREAD, &waiting) == 0 && waiting == 0) {
            log_flush_now();
            idle = true;
            g_tee_idle.fetch_add(1);
        }
    }
}

// A pipe that takes over descriptors `fds` (1, 2 or both); a thread copies what comes out of it to `original` (a
// descriptor of its own, or -1) and the log.
bool tee(std::initializer_list<int> fds, int original) {
    int p[2];
#if defined(__APPLE__)
    // (a Mac has no pipe2, and its pipes grow by themselves, to 64 KB)
    const bool made = pipe(p) == 0;
    if (made)
        for (int end : p) fcntl(end, F_SETFD, FD_CLOEXEC);
#else
    const bool made = pipe2(p, O_CLOEXEC) == 0;
#endif
    if (!made) {  // (its ends are this process's only: see start_again)
        if (original >= 0) close(original);
        return false;
    }
#if !defined(__APPLE__)
    fcntl(p[1], F_SETPIPE_SZ, 1 << 20);  // (a burst of messages fits without waiting)
#endif
    for (int target : fds) {
        FILE* stream = target == 1 ? stdout : stderr;
        std::fflush(stream);
        dup2(p[1], target);
        std::setvbuf(stream, nullptr, _IONBF, 0);
    }
    close(p[1]);  // (the descriptors above hold it)
    for (int target : fds) (target == 1 ? g_original_out : g_original_err) = original;  // (the thread never closes it)
    g_tees++;
    std::thread(tee_thread, p[0], original).detach();
    return true;
}

// What an older version's Play or update left this process (its start_again passed on all its descriptors): its log
// pipe as standard output and error, with the pipe's read end, which only this process holds (nobody reads it, so
// this one's every printing thread waited once 1 MB was in it: #670), and its log files, whose lock made this one
// write des.<pid>.log. Closes those (before this process opens anything in `logs`) and puts /dev/null in the pipe's
// place: what was printed there went nowhere anyway. Prints nothing (standard error may be that pipe): `note` says
// what it did, for the log.
void drop_inherited(const std::filesystem::path& logs, std::string& note) {
    struct stat out {}, err {};
    const bool out_pipe = fstat(1, &out) == 0 && S_ISFIFO(out.st_mode);
    const bool err_pipe = fstat(2, &err) == 0 && S_ISFIFO(err.st_mode);
    std::error_code ec;
    const std::string folder = std::filesystem::weakly_canonical(logs, ec).string() + "/";
    bool out_orphaned = false, err_orphaned = false;
#if defined(__APPLE__)
    DIR* d = opendir("/dev/fd");  // (a Mac's list of this process's descriptors: it has no /proc)
#else
    DIR* d = opendir("/proc/self/fd");
#endif
    if (!d) return;
    std::vector<int> drop;
    while (const dirent* e = readdir(d)) {
        const int fd = std::atoi(e->d_name);
        if (fd < 3 || fd == dirfd(d)) continue;
        struct stat st {};
        if (fstat(fd, &st) != 0) continue;
        const int mode = fcntl(fd, F_GETFL);
        const bool reads = S_ISFIFO(st.st_mode) && mode >= 0 && (mode & O_ACCMODE) == O_RDONLY;
        const bool of_out = reads && out_pipe && st.st_ino == out.st_ino && st.st_dev == out.st_dev;
        const bool of_err = reads && err_pipe && st.st_ino == err.st_ino && st.st_dev == err.st_dev;
        if (of_out || of_err) {
            drop.push_back(fd);
            out_orphaned = out_orphaned || of_out;
            err_orphaned = err_orphaned || of_err;
            continue;
        }
        char target[4096];
#if defined(__APPLE__)
        // (the file's path from the descriptor itself; F_GETPATH writes at most MAXPATHLEN bytes)
        const ssize_t k = fcntl(fd, F_GETPATH, target) != -1 ? ssize_t(strnlen(target, sizeof target)) : -1;
#else
        const ssize_t k = readlink(("/proc/self/fd/" + std::string(e->d_name)).c_str(), target, sizeof target - 1);
#endif
        if (S_ISREG(st.st_mode) && k > 0 && std::string(target, size_t(k)).rfind(folder, 0) == 0) drop.push_back(fd);
    }
    closedir(d);
    if (out_orphaned || err_orphaned) {
        const int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (null >= 0) {
            if (out_orphaned) dup2(null, 1);
            if (err_orphaned) dup2(null, 2);
            close(null);
        }
    }
    for (int fd : drop) close(fd);
    if (!drop.empty())
        note = "[log] closed " + std::to_string(drop.size()) + " file(s) an older version's restart handed down" +
               (out_orphaned || err_orphaned ? " (among them its log's pipe, which nothing read)" : "") + "\n";
}
#endif

void flush_at_exit() {
    flush_log();
}

// ---- Issue reports ----

std::atomic<bool> g_report_busy{false};

// no_desktop: a report saved with nothing to open it on, for the UI's toast (take_saved_notice).
std::mutex g_saved_lock;
std::string g_saved_notice;
std::atomic<bool> g_saved_pending{false};
// Off Windows: the desktop's opener could not run (desktop_open), so open_issue says where the report is instead.
std::atomic<bool> g_open_failed{false};

// The picture as a PNG, through stb_image_write. On the report's own thread.
std::vector<uint8_t> encode_png(const std::vector<uint8_t>& rgba, int width, int height) {
    std::vector<uint8_t> rgb(size_t(width) * height * 3), png;
    for (size_t i = 0, n = size_t(width) * height; i < n; i++) {
        rgb[i * 3 + 0] = rgba[i * 4 + 0];
        rgb[i * 3 + 1] = rgba[i * 4 + 1];
        rgb[i * 3 + 2] = rgba[i * 4 + 2];
    }
    stbi_write_png_to_func(
        [](void* out, void* data, int size) {
            const auto* b = static_cast<const uint8_t*>(data);
            static_cast<std::vector<uint8_t>*>(out)->insert(static_cast<std::vector<uint8_t>*>(out)->end(), b, b + size);
        },
        &png, width, height, 3, rgb.data(), width * 3);
    return png;
}

// The crash and hang reports of the last week in the crashes folder, by name, newest first.
std::string recent_reports() {
    std::error_code ec;
    const auto dir = data_dir() / L"crashes";
    const auto now = std::filesystem::file_time_type::clock::now();
    std::vector<std::pair<std::filesystem::file_time_type, std::string>> found;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (e.path().extension() != L".txt" || now - e.last_write_time(ec) > std::chrono::hours(24 * 7)) continue;
        found.emplace_back(e.last_write_time(ec), narrow(e.path().filename().wstring()));
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string out = "Crash and hang reports on this PC, the last 7 days: ";
    if (found.empty()) return out + "none\n";
    for (size_t i = 0; i < found.size() && i < 10; i++) out += (i ? ", " : "") + found[i].second;
    return out + (found.size() > 10 ? " and " + std::to_string(found.size() - 10) + " more\n" : "\n");
}

// The runtime's snapshot (ps3_diag_report) through a file of its own in the reports folder.
std::string runtime_snapshot() {
    std::error_code ec;
    const auto dir = data_dir() / L"reports";
    std::filesystem::create_directories(dir, ec);
    const auto path = dir / (L"runtime-" + std::to_wstring(process_id()) + L".tmp");
    FILE* f = open_file(path, "w+");
    if (!f) return "(could not be written)\n";
    ps3_diag_report(f, 2);
    std::fclose(f);
    const auto b = read_file(path);
    std::filesystem::remove(path, ec);
    std::string text(b.begin(), b.end());
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

void make_issue_report(std::vector<uint8_t> rgba, int width, int height, std::string session,
                       std::string settings_text) {
    begin_report_thread();
    const std::string stamp = timestamp();
    std::vector<File> files;
    if (!rgba.empty()) {
        if (auto png = encode_png(rgba, width, height); !png.empty()) files.push_back({"screenshot.png", std::move(png)});
    }
    const std::string system = redact(system_info());
    files.push_back({"system.txt", bytes(system)});
    std::string save_note;
    std::vector<File> save = save_files(save_note);
    const std::string game = redact(session + "Picture: " + std::to_string(width) + "x" + std::to_string(height) + "\n" +
                                    save_note + recent_reports());
    files.push_back({"game.txt", bytes(game)});
    files.push_back({"settings.ini", bytes(redact(settings_text))});
    files.push_back({"environment.txt", bytes(redact(environment_info()))});
    files.push_back({"runtime.txt", bytes(redact(runtime_snapshot()))});
    if (auto disc = read_file(setup::disc_record()); !disc.empty())
        files.push_back({"disc_check.txt", bytes(redact(std::string(disc.begin(), disc.end())))});
    if (!g_log_path.empty()) {
        flush_log();
        files.push_back({"des.log", bytes(redact_log(read_head_tail(g_log_path, 120, 512 << 10)))});
        const auto recent = [](const std::filesystem::path& p) {
            std::error_code ec;
            return !p.empty() && std::filesystem::exists(p, ec) &&
                   std::filesystem::file_time_type::clock::now() - std::filesystem::last_write_time(p, ec) <
                       std::chrono::hours(24);
        };
        // The runs before this one, of the last day: the end of each (the last one's longer)
        const auto main_log = g_log_path.parent_path() / L"des.log";
        for (int k = 1; k <= kOlderRuns; k++)
            if (const auto p = older_run(main_log, k); recent(p))
                files.push_back({narrow(p.filename().wstring()),
                                 bytes(redact_log(read_head_tail(p, 40, (k == 1 ? 192 : 128) << 10)))});
        // The co-op log whole (its last 4 MB at most), and the sessions before it of the last day. Until this run has a
        // co-op line, coop.log is still the last session's: it goes in as coop.prev.log, and each older one a place on.
        const bool started = g_coop_open.load();
        if (started) files.push_back({"coop.log", bytes(redact_log(read_head_tail(g_coop_path, 200, 4 << 20)))});
        const auto coop_main = g_coop_path.parent_path() / L"coop.log";
        for (int k = 1; k <= kOlderRuns; k++) {
            const auto p = started ? older_run(coop_main, k) : k == 1 ? g_coop_path : older_run(coop_main, k - 1);
            if (recent(p))
                files.push_back({narrow(older_run(coop_main, k).filename().wstring()),
                                 bytes(redact_log(read_head_tail(p, 100, (k == 1 ? 1024 : 512) << 10)))});
        }
    }
    for (File& f : save) files.push_back(std::move(f));
    const auto zip = write_bundle("issue-" + stamp, files);
    // (What happened is the player's to write; the form asks for it, and for the zip)
    std::string details = "## System\n```\n" + system_summary(system) + "```\n\n";
    details += zip.empty() ? "(The report file could not be saved.)\n"
                           : "Report file: `" + narrow(zip.filename().wstring()) + "` (" +
                                 (no_desktop() ? "beside the file this link came from" : "its folder is open") +
                                 "). It has a screenshot, your settings, what each part of the game was doing, the "
                                 "game's recent messages and your save.\n";
    std::fprintf(stderr, "[report] issue report: %s\n", zip.empty() ? "could not be saved" : narrow(zip.wstring()).c_str());
    open_issue(issue_url("", "", details), zip);
    end_report_thread();
    g_report_busy.store(false);
}

std::filesystem::path exe_dir() { return exe_path().parent_path(); }

// Where each part of the player's files is (docs/164), in words: the paths would hold the user's name.
std::string folders_words() {
    const auto place = [](setup::FolderSource p) -> std::string {
        if (p == setup::FolderSource::Portable) return "portable install";
        return p == setup::FolderSource::Old ? "earlier version's" : "one data folder";
    };
    const bool test = settings::harness_run();
    std::string out = "settings ";
    if (!env("DES_DATA_DIR").empty()) out += "given";
    else out += test ? "none (test run)" : place(settings_pick().source);
    out += "; setup's build ";
    if (!env("DES_SETUP_DATA").empty()) out += "given";
    else if (setup::data_dir_chosen()) out += "chosen on setup's screens";
    else if (portable()) out += "portable install";
    else if (setup::same_folder(setup::usual_data_dir(), setup::old_shared_folder(user_folders())))
        out += "earlier version's";
    else out += "one data folder";
    out += "; saves ";
    if (!env("PS3_SAVEDATA_ROOT").empty() || !env("PS3_HDD0_ROOT").empty()) out += "given";
    else out += test ? "beside the program (test run)" : place(saves_pick().source);
    out += "; shader cache ";
    const std::string cache = env("PS3_SHADER_CACHE");
    if (cache.empty()) out += "beside the program";
    else if (setup::same_folder(std::filesystem::path(widen(cache)), shader_cache_pick().dir))
        out += place(shader_cache_pick().source);
    else out += "given";
    return out;
}

}  // namespace

std::filesystem::path program_dir() { return exe_dir(); }
std::filesystem::path program_path() { return exe_path(); }

std::filesystem::path program_now() {
    const std::filesystem::path self = exe_path();
    std::error_code ec;
    if (self.empty() || std::filesystem::is_regular_file(self, ec)) return self;
    std::ifstream info(self.parent_path() / "setup" / "release-info.txt");
    for (std::string line; std::getline(info, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("exe=", 0) != 0) continue;
        const std::string name = line.substr(4);
        const std::filesystem::path file = std::filesystem::path(std::u8string(name.begin(), name.end()));
        if (!name.empty() && !file.has_parent_path()) return self.parent_path() / file;
    }
    return self;
}

std::string this_pc() {
    const std::string id = machine_id();
    return !id.empty() ? id : pc_name() + "\n" + user_name() + "\n" + narrow(data_dir().wstring());
}

#ifdef _WIN32
std::wstring widen(const std::string& s) {
    const int size = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring w(size_t(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), size);
    return w;
}

std::string narrow(const std::wstring& w) {
    const int size = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string s(size_t(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), size, nullptr, nullptr);
    return s;
}

FILE* open_file(const std::filesystem::path& path, const char* mode) {
    return _wfopen(path.c_str(), widen(mode).c_str());
}

bool replace_file(const std::filesystem::path& from, const std::filesystem::path& to) {
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}
#else
// UTF-8 and wchar_t's UTF-32.
std::wstring widen(const std::string& s) {
    std::wstring w;
    for (size_t i = 0; i < s.size();) {
        unsigned c = (unsigned char)s[i++];
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        c &= more == 3 ? 0x07u : more == 2 ? 0x0Fu : more == 1 ? 0x1Fu : 0x7Fu;
        while (more-- > 0 && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) c = (c << 6) | ((unsigned char)s[i++] & 0x3Fu);
        w += wchar_t(c);
    }
    return w;
}

std::string narrow(const std::wstring& w) {
    std::u16string u;
    for (wchar_t c : w) {
        if (unsigned(c) >= 0x10000) {
            u += char16_t(0xD800 + ((unsigned(c) - 0x10000) >> 10));
            u += char16_t(0xDC00 + ((unsigned(c) - 0x10000) & 0x3FF));
        } else {
            u += char16_t(c);
        }
    }
    return utf16_to_utf8(u);
}

FILE* open_file(const std::filesystem::path& path, const char* mode) {
    return std::fopen(path.c_str(), (std::string(mode) + "e").c_str());  // ("e": not handed to programs started)
}

bool replace_file(const std::filesystem::path& from, const std::filesystem::path& to) {
    return std::rename(from.c_str(), to.c_str()) == 0;
}
#endif

bool portable() {
    std::error_code ec;
    const auto dir = exe_dir();
    return !dir.empty() && std::filesystem::exists(dir / L"portable.txt", ec);
}

const std::filesystem::path& data_dir() {
    if (g_data_dir_resolved) return g_data_dir;
    g_data_dir_resolved = true;
    if (const char* given = std::getenv("DES_DATA_DIR"); given && *given) {
        g_data_dir = std::filesystem::path(widen(given));
        std::error_code ec;   // (absolute, against the folder the program started in: issue #667)
        if (g_data_dir.is_relative()) {
            if (auto abs = std::filesystem::absolute(g_data_dir, ec); !ec) g_data_dir = abs.lexically_normal();
        }
    } else if (settings::harness_run()) {
        g_data_dir.clear();  // test runs keep nothing
    } else {
        g_data_dir = settings_pick().dir;
    }
    return g_data_dir;
}

setup::UserFolders user_folders() {
    if (const std::string given = env("DES_USER_FOLDERS"); !given.empty()) return test_user_folders(given);
    return system_user_folders();
}

// (each found once, at its first call: the answer is what was on disk then, and later writes do not change it)
setup::Pick settings_pick() {
    static const setup::Pick pick =
        setup::settings_folder(user_folders(), portable() ? exe_dir() : std::filesystem::path{});
    return pick;
}

setup::Pick saves_pick() {
    static const setup::Pick pick = setup::saves_folder(user_folders(), exe_dir(), portable());
    return pick;
}

setup::Pick shader_cache_pick() {
    static const setup::Pick pick = setup::shader_cache_folder(user_folders(), exe_dir(), portable());
    return pick;
}

void set_data_dir(const std::filesystem::path& dir) {
    g_data_dir = dir;
    g_data_dir_resolved = true;
}

std::filesystem::path log_path() { return g_log_path; }
std::filesystem::path coop_log_path() { return g_coop_open.load() ? g_coop_path : std::filesystem::path(); }

std::string version() { return kVersion; }

std::string timestamp() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    ui::local_time(t, tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y%m%d-%H%M%S", &tm);
    return buf;
}

namespace {
#ifdef _WIN32
void redact_home(std::string& text) {
    const std::string home = env("USERPROFILE");
    if (!home.empty()) {
        std::string slashed = home;
        std::replace(slashed.begin(), slashed.end(), '\\', '/');
        replace_all(text, home, "%USERPROFILE%");
        replace_all(text, slashed, "%USERPROFILE%");
    }
}
#else
void redact_home(std::string& text) {
    if (const std::string home = env("HOME"); home.size() > 1) replace_all(text, home, "~");
}
#endif
}  // namespace

std::string redact(std::string text) {
    redact_home(text);
    static const std::regex email(R"([A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,})");
    text = std::regex_replace(text, email, "<e-mail>");
    // Folders of this PC: C:\... or C:/... and UNC \\server\..., and Git Bash's /c/... (only the last name is kept).
    // (not "https://": a drive letter is not preceded by a letter)
    static const std::regex win_path(R"((^|[^A-Za-z0-9])((?:[A-Za-z]:[\\/]|\\\\[A-Za-z0-9]|%USERPROFILE%[\\/])(?:[^\s"'<>|*?]|'(?=[A-Za-z]))*))");
    text = replace_paths(text, win_path, "1");
    static const std::regex msys_path(R"((^|[\s"'=(])(/[a-zA-Z]/(?:[^\s"'<>|*?]|'(?=[A-Za-z]))*))");
    text = replace_paths(text, msys_path, "1");
#ifndef _WIN32
    // The home folder (~) and the usual places of a Linux system's own folders.
    static const std::regex unix_path(
        R"((^|[\s"'=(])((?:~|/(?:home|root|mnt|media|tmp|run|var|opt|srv|usr))/(?:[^\s"'<>|*?]|'(?=[A-Za-z]))*))");
    text = replace_paths(text, unix_path, "1");
#endif
    // (after the folders: a name inside a path goes with its path)
    replace_all(text, psn_name(), "<psn name>", true);
    replace_all(text, online_name(), "<online name>", true);
    replace_all(text, user_name(), "<user>", true);
    replace_all(text, pc_name(), "<pc>", true);
    // Other players' internet addresses (signaling lines), and the server or co-op host reached: report_addresses.hpp
    return hide_addresses(std::move(text));
}

std::string redact_log(std::string text) {
    text = redact(std::move(text));
    replace_all(text, user_name(), "<user>");
    replace_all(text, pc_name(), "<pc>");
    return text;
}

namespace {

#ifdef _WIN32
// The software loaded into the game that is neither Windows' nor the game's: overlays, recorders, injectors (their
// file names; "beside the game" for one in the game's folder, such as a ReShade dxgi.dll).
std::string other_modules() {
    HMODULE mods[1024];
    DWORD bytes_needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &bytes_needed)) return {};
    wchar_t windir[MAX_PATH] = L"";
    GetWindowsDirectoryW(windir, MAX_PATH);
    const std::wstring win = std::filesystem::path(windir).wstring(), game = exe_dir().wstring();
    const HMODULE self = GetModuleHandleW(nullptr);
    const auto under = [](const std::wstring& path, const std::wstring& dir) {
        return !dir.empty() && path.size() > dir.size() && _wcsnicmp(path.c_str(), dir.c_str(), dir.size()) == 0 &&
               (path[dir.size()] == L'\\' || path[dir.size()] == L'/');
    };
    std::vector<std::string> names;
    for (DWORD i = 0; i < std::min<DWORD>(bytes_needed / sizeof(HMODULE), 1024); i++) {
        if (mods[i] == self) continue;
        wchar_t path[MAX_PATH * 2];
        const DWORD n = GetModuleFileNameW(mods[i], path, DWORD(std::size(path)));
        if (!n) continue;
        const std::wstring p(path, n);
        if (under(p, win)) continue;
        const std::wstring dir = std::filesystem::path(p).parent_path().wstring();
        const bool beside = _wcsicmp(dir.c_str(), game.c_str()) == 0;
        names.push_back(narrow(std::filesystem::path(p).filename().wstring()) + (beside ? " (beside the game)" : ""));
    }
    std::sort(names.begin(), names.end());
    std::string out = "Other software in the game (" + std::to_string(names.size()) + "):";
    for (const auto& name : names) out += " " + name + ";";
    if (!names.empty()) out.pop_back();
    return out + "\n";
}

// The PCI Express link of the graphics card with these PCI ids, as Windows reads it: ", PCIe 3.0 x16", or
// ", PCIe 1.1 x16 now (the card: 3.0 x16)" when the link runs below what the card can do. Empty when Windows does not
// say. The game sends a lot over this link each frame (the vertices it fetches, the constants of each draw, the
// pictures it reads back), so a card in a slot with fewer lanes than it has can hold the frame rate down while the
// card itself looks idle (issue #523). The speed is the one now: a card at rest slows its link and speeds it up
// again under load; the lanes are what a slot gives it.
std::string pci_link(UINT vendor, UINT device, UINT subsys) {
    // DEVPKEY_PciDevice_CurrentLinkSpeed (9), CurrentLinkWidth (10), MaxLinkSpeed (11) and MaxLinkWidth (12), in
    // pciprop.h; spelled out here.
    static const GUID pci_keys = {0x3ab22e31, 0x8264, 0x4b4e, {0x9a, 0xf5, 0xa8, 0xd2, 0xd8, 0xe3, 0x3e, 0x62}};
    static const GUID display_class = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    HDEVINFO set = SetupDiGetClassDevsW(&display_class, nullptr, nullptr, DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return {};
    wchar_t with_subsys[64], without[48];
    swprintf(with_subsys, std::size(with_subsys), L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%08X", vendor, device, subsys);
    swprintf(without, std::size(without), L"PCI\\VEN_%04X&DEV_%04X", vendor, device);
    std::string out;
    // Two passes: the card with these subsystem ids first, then any with the vendor and device ids.
    for (int pass = 0; pass < 2 && out.empty(); pass++) {
        const wchar_t* want = pass == 0 ? with_subsys : without;
        SP_DEVINFO_DATA dev{};
        dev.cbSize = sizeof dev;
        for (DWORD i = 0; out.empty() && SetupDiEnumDeviceInfo(set, i, &dev); i++) {
            wchar_t ids[1024] = L"";
            if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, nullptr, reinterpret_cast<PBYTE>(ids),
                                                   sizeof ids - sizeof(wchar_t), nullptr))
                continue;
            bool match = false;
            for (const wchar_t* id = ids; *id && !match; id += std::wcslen(id) + 1)
                match = _wcsnicmp(id, want, std::wcslen(want)) == 0;
            if (!match) continue;
            UINT32 v[4] = {};
            bool have[4] = {};
            for (int k = 0; k < 4; k++) {
                const DEVPROPKEY key{pci_keys, DEVPROPID(9 + k)};
                DEVPROPTYPE type = 0;
                have[k] = SetupDiGetDevicePropertyW(set, &dev, &key, &type, reinterpret_cast<PBYTE>(&v[k]), sizeof v[k],
                                                    nullptr, 0) &&
                          type == DEVPROP_TYPE_UINT32;
            }
            if (!have[0] || !have[1]) break;  // (not a PCI Express card, or Windows does not say)
            // Speed codes: 1 = 2.5 GT/s (PCIe 1.x), 2 = 5 (2.0), 3 = 8 (3.0), 4 = 16 (4.0), 5 = 32 (5.0), 6 = 64 (6.0).
            const auto gen = [](UINT32 s) -> std::string {
                return s == 1 ? "1.1" : s >= 2 && s <= 6 ? std::to_string(s) + ".0" : "?";
            };
            const std::string now = gen(v[0]) + " x" + std::to_string(v[1]);
            out = ", PCIe " + now;
            if (have[2] && have[3] && (v[2] > v[0] || v[3] > v[1]))
                out += " now (the card: " + gen(v[2]) + " x" + std::to_string(v[3]) + ")";
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

// Windows' own record of graphics driver resets in the last week: event 4101 from "Display" in the System log
// ("Display driver ... stopped responding and has successfully recovered"), which Windows writes when it resets a
// GPU that has not finished its work in about 2 s (a TDR). The game then has no device to draw with, and its picture
// stops while it runs on (issue #205). Empty if the log cannot be read.
std::string driver_resets() {
    EVT_HANDLE query = EvtQuery(nullptr, L"System",
                                L"*[System[Provider[@Name='Display'] and (EventID=4101) and "
                                L"TimeCreated[timediff(@SystemTime) <= 604800000]]]",
                                EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!query) return {};
    LPCWSTR paths[] = {L"Event/System/TimeCreated/@SystemTime"};
    EVT_HANDLE context = EvtCreateRenderContext(1, paths, EvtRenderContextValues);
    int count = 0;
    ULONGLONG newest = 0;  // (a FILETIME)
    EVT_HANDLE events[16];
    DWORD got = 0;
    while (EvtNext(query, 16, events, 0, 0, &got)) {
        for (DWORD i = 0; i < got; i++) {
            if (count == 0 && context) {
                EVT_VARIANT value{};
                DWORD used = 0, props = 0;
                if (EvtRender(context, events[i], EvtRenderEventValues, sizeof value, &value, &used, &props) &&
                    value.Type == EvtVarTypeFileTime)
                    newest = value.FileTimeVal;
            }
            count++;
            EvtClose(events[i]);
        }
    }
    if (context) EvtClose(context);
    EvtClose(query);
    std::string out = "Graphics driver resets (Windows' log), the last 7 days: ";
    if (!count) return out + "none\n";
    out += std::to_string(count);
    FILETIME utc{DWORD(newest), DWORD(newest >> 32)}, local{};
    SYSTEMTIME t{};
    if (newest && FileTimeToLocalFileTime(&utc, &local) && FileTimeToSystemTime(&local, &t)) {
        char when[64];
        std::snprintf(when, sizeof when, " (the last on %04u-%02u-%02u at %02u:%02u)", t.wYear, t.wMonth, t.wDay,
                      t.wHour, t.wMinute);
        out += when;
    }
    return out + "\n";
}

// The OS, the CPU, the memory and the displays; on Windows also the gamepads and the power, and in the game's
// own process the other software loaded into it.
void platform_facts(std::ostringstream& o, bool game_process) {
    {
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        OSVERSIONINFOW v{};
        v.dwOSVersionInfoSize = sizeof v;
        if (auto fn = reinterpret_cast<RtlGetVersionFn>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion")))
            fn(&v);
        // "Windows 11 Pro 24H2" (the registry's product name says Windows 10 on 11: the build tells them apart)
        const auto reg = [](const char* name) {
            char buf[128] = "";
            DWORD size = sizeof buf;
            RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name, RRF_RT_REG_SZ,
                         nullptr, buf, &size);
            return std::string(buf);
        };
        std::string product = reg("ProductName");
        if (v.dwBuildNumber >= 22000 && product.rfind("Windows 10", 0) == 0) product.replace(0, 10, "Windows 11");
        DWORD ubr = 0, size = sizeof ubr;
        RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "UBR", RRF_RT_REG_DWORD,
                     nullptr, &ubr, &size);
        o << "OS: " << (product.empty() ? "Windows" : product) << " " << reg("DisplayVersion") << ", "
          << v.dwMajorVersion << "." << v.dwMinorVersion << " build " << v.dwBuildNumber << "." << ubr << "\n";
        // Under Wine (the Mac app, docs/178, or Wine elsewhere) the lines above are Wine's own. Its ntdll names Wine's
        // version and the system under it (Darwin 25 is macOS 26).
        using WineVersionFn = const char*(__cdecl*)();
        using WineHostFn = void(__cdecl*)(const char**, const char**);
        const HMODULE nt = GetModuleHandleA("ntdll.dll");
        if (auto wine = reinterpret_cast<WineVersionFn>(GetProcAddress(nt, "wine_get_version"))) {
            const char* sys = nullptr;
            const char* rel = nullptr;
            if (auto host = reinterpret_cast<WineHostFn>(GetProcAddress(nt, "wine_get_host_version"))) host(&sys, &rel);
            const char* app = std::getenv("DES_MAC_APP");
            o << "Wine: " << wine() << " on " << (sys ? sys : "?") << " " << (rel ? rel : "?")
              << (app && *app && std::strcmp(app, "0") != 0 ? " (the Mac app)" : "") << "\n";
        }
    }
    {
        char cpu[128] = "?";
        DWORD size = sizeof cpu;
        RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString",
                     RRF_RT_REG_SZ, nullptr, cpu, &size);
        SYSTEM_INFO si;
        GetNativeSystemInfo(&si);
        // Cores, and on a hybrid processor how many of each kind (the highest efficiency class is the fast cores).
        int cores = 0, fast = 0, top = -1;
        DWORD len = 0;
        GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
        std::vector<uint8_t> buf(len);
        if (len && GetLogicalProcessorInformationEx(
                       RelationProcessorCore, reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data()), &len)) {
            for (DWORD at = 0; at < len;) {
                const auto* p = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + at);
                const int cls = p->Processor.EfficiencyClass;
                cores++;
                if (cls > top) top = cls, fast = 0;
                if (cls == top) fast++;
                at += p->Size;
            }
        }
        int r[4];
        __cpuid(r, 1);
        const bool sse42 = r[2] & (1 << 20), avx = r[2] & (1 << 28), fma = r[2] & (1 << 12);
        __cpuidex(r, 7, 0);
        const bool avx2 = r[1] & (1 << 5), avx512 = r[1] & (1 << 16), bmi2 = r[1] & (1 << 8);
        o << "CPU: " << cpu << " (" << cores << " cores";
        if (fast && fast < cores) o << ": " << fast << " fast, " << (cores - fast) << " efficient";
        o << ", " << si.dwNumberOfProcessors << " threads; " << (sse42 ? "SSE4.2" : "no SSE4.2") << (avx ? " AVX" : "")
          << (avx2 ? " AVX2" : "") << (fma ? " FMA" : "") << (bmi2 ? " BMI2" : "") << (avx512 ? " AVX-512" : "") << ")\n";
        MEMORYSTATUSEX ms{};
        ms.dwLength = sizeof ms;
        if (GlobalMemoryStatusEx(&ms))
            o << "Memory: " << (ms.ullTotalPhys >> 20) << " MB, " << (ms.ullAvailPhys >> 20) << " MB free now; commit limit "
              << (ms.ullTotalPageFile >> 20) << " MB, " << (ms.ullAvailPageFile >> 20) << " MB free\n";
        PROCESS_MEMORY_COUNTERS_EX pm{};
        pm.cb = sizeof pm;
        if (game_process &&
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pm), sizeof pm))
            o << "This process: " << (pm.WorkingSetSize >> 20) << " MB in memory (peak " << (pm.PeakWorkingSetSize >> 20)
              << " MB), " << (pm.PrivateUsage >> 20) << " MB committed\n";
    }
    {
        // The adapter the game draws with (the D3D12 device's), with its memory budget and this process's use.
        LUID used{};
        bool have_used = false;
        if (auto* device = static_cast<ID3D12Device*>(rsx_d3d12_device())) {
            used = device->GetAdapterLuid();
            have_used = true;
        }
        IDXGIFactory1* factory = nullptr;
        if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
            IDXGIAdapter1* adapter = nullptr;
            for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++) {
                DXGI_ADAPTER_DESC1 d{};
                adapter->GetDesc1(&d);
                if (!(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                    o << "GPU: " << narrow(d.Description) << ", " << (d.DedicatedVideoMemory >> 20) << " MB";
                    LARGE_INTEGER driver{};
                    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver)))
                        o << ", driver " << HIWORD(driver.HighPart) << "." << LOWORD(driver.HighPart) << "."
                          << HIWORD(driver.LowPart) << "." << LOWORD(driver.LowPart);
                    o << pci_link(d.VendorId, d.DeviceId, d.SubSysId);
                    if (have_used && d.AdapterLuid.LowPart == used.LowPart && d.AdapterLuid.HighPart == used.HighPart) {
                        o << " (in use";
                        IDXGIAdapter3* a3 = nullptr;
                        DXGI_QUERY_VIDEO_MEMORY_INFO mem{};
                        if (SUCCEEDED(adapter->QueryInterface(IID_PPV_ARGS(&a3)))) {
                            if (SUCCEEDED(a3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &mem)))
                                o << ": this process uses " << (mem.CurrentUsage >> 20) << " MB of a " << (mem.Budget >> 20)
                                  << " MB budget";
                            a3->Release();
                        }
                        o << ")";
                    }
                    o << "\n";
                }
                adapter->Release();
            }
            factory->Release();
        }
        o << driver_resets();
    }
    {
        struct Monitors {
            std::ostringstream* o;
            int n = 0;
        } m{&o};
        EnumDisplayMonitors(
            nullptr, nullptr,
            [](HMONITOR mon, HDC, LPRECT, LPARAM p) -> BOOL {
                auto& m = *reinterpret_cast<Monitors*>(p);
                MONITORINFOEXW info{};
                info.cbSize = sizeof info;
                if (!GetMonitorInfoW(mon, &info)) return TRUE;
                DEVMODEW mode{};
                mode.dmSize = sizeof mode;
                EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode);
                *m.o << "Display " << ++m.n << ": " << (info.rcMonitor.right - info.rcMonitor.left) << "x"
                     << (info.rcMonitor.bottom - info.rcMonitor.top) << " at " << mode.dmDisplayFrequency << " Hz"
                     << ((info.dwFlags & MONITORINFOF_PRIMARY) ? " (primary)" : "") << (setup::hdr_on(mon) ? ", HDR on" : "")
                     << "\n";
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&m));
    }
    {
        SYSTEM_POWER_STATUS power{};
        if (GetSystemPowerStatus(&power) && power.BatteryFlag != 128 && power.BatteryFlag != 255)
            o << "Power: " << (power.ACLineStatus == 1 ? "plugged in" : power.ACLineStatus == 0 ? "on battery" : "unknown")
              << ", battery " << int(power.BatteryLifePercent) << "%" << (power.SystemStatusFlag ? ", battery saver on" : "")
              << "\n";
        else
            o << "Power: no battery\n";
    }
    {
        const auto free_on = [](const std::filesystem::path& p) -> std::string {
            ULARGE_INTEGER avail{};
            if (p.empty() || !GetDiskFreeSpaceExW(p.root_path().c_str(), &avail, nullptr, nullptr)) return "?";
            return std::to_string(avail.QuadPart >> 30) + " GB";
        };
        o << "Free disk space: " << free_on(exe_dir()) << " where the game is, " << free_on(data_dir())
          << " where its data is\n";
    }
    {
        // Gamepads: every pad the game's input reads (XInput or SDL, and the DualSense / DualShock 4 reader).
        CellPadHostPad pads[8];
        const int n = cellPad_host_pads(pads, 8);
        std::string ids;
        for (int i = 0; i < n; i++) ids += std::string(i ? ", " : " (") + pads[i].id + (i + 1 == n ? ")" : "");
        char layout[KL_NAMELENGTH] = "";
        GetKeyboardLayoutNameA(layout);
        o << "Gamepads: " << n << ids << "; keyboard layout " << layout << "\n";
    }
    if (game_process) o << other_modules();
}
#else
#if !defined(__APPLE__)
// A file's text, or its first line ("" if it cannot be read): /proc and /sys.
std::string file_text(const std::string& path) {
    std::ifstream f(path);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
#endif
std::string first_line(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

#if defined(__APPLE__)
// A sysctl's text, or "" (the CPU's name, the macOS version).
std::string sysctl_text(const char* name) {
    char buf[256];
    size_t n = sizeof buf;
    if (sysctlbyname(name, buf, &n, nullptr, 0) != 0 || n == 0) return {};
    return std::string(buf, strnlen(buf, n));
}

// A sysctl's number, 4 or 8 bytes as the kernel gives it; 0 if there is none.
uint64_t sysctl_number(const char* name) {
    unsigned char buf[8] = {};
    size_t n = sizeof buf;
    if (sysctlbyname(name, buf, &n, nullptr, 0) != 0) return 0;
    if (n == sizeof(uint32_t)) {
        uint32_t v;
        std::memcpy(&v, buf, sizeof v);
        return v;
    }
    uint64_t v = 0;
    if (n == sizeof v) std::memcpy(&v, buf, sizeof v);
    return v;
}

// "macOS 15.1" (the system's own version, as About This Mac says it).
std::string os_name() {
    const std::string v = sysctl_text("kern.osproductversion");
    return v.empty() ? "macOS" : "macOS " + v;
}
#else
// /proc/meminfo's and /proc/self/status's "Key:   1234 kB" lines: the number, in MB. 0 if missing.
uint64_t kb_line_mb(const std::string& text, const char* key) {
    const std::string k = std::string(key) + ":";
    size_t at = text.rfind(k, 0) == 0 ? 0 : text.find("\n" + k);
    if (at == std::string::npos) return 0;
    if (at != 0) at++;
    return std::strtoull(text.c_str() + at + k.size(), nullptr, 10) >> 10;
}

// A kernel CPU list ("0-15", "0,2,8-11"): the CPUs in it.
std::vector<int> cpu_list(const std::string& text) {
    std::vector<int> out;
    for (const char* p = text.c_str(); *p;) {
        char* end = nullptr;
        const long a = std::strtol(p, &end, 10);
        if (end == p) break;
        long b = a;
        if (*end == '-') b = std::strtol(end + 1, &end, 10);
        for (long i = a; i <= b && i - a < 4096; i++) out.push_back(int(i));
        if (*end != ',') break;
        p = end + 1;
    }
    return out;
}

// "Ubuntu 24.04.1 LTS" from os-release; the host's, under Steam's runtime container (/run/host).
std::string os_name() {
    for (const char* path : {"/run/host/os-release", "/etc/os-release", "/usr/lib/os-release"}) {
        std::ifstream f(path);
        for (std::string line; std::getline(f, line);) {
            if (line.rfind("PRETTY_NAME=", 0) != 0) continue;
            std::string v = line.substr(12);
            if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'')) v = v.substr(1, v.size() - 2);
            if (!v.empty()) return v;
        }
    }
    return "Linux";
}
#endif

// The PCI Express link of a graphics card in sysfs, as pci_link says it on Windows: ", PCIe 4.0 x16", or ", PCIe 1.1
// x16 now (the card: 4.0 x16)" when the link runs below what the card can do (a card at rest slows its link).
std::string pcie_link(const std::string& dev) {
    const auto gen = [](const std::string& speed) -> std::string {
        const double gt = std::strtod(speed.c_str(), nullptr);  // "16.0 GT/s PCIe"
        return gt >= 60 ? "6.0" : gt >= 30 ? "5.0" : gt >= 15 ? "4.0" : gt >= 7 ? "3.0" : gt >= 4 ? "2.0" : gt > 0 ? "1.1" : "";
    };
    const std::string now = gen(first_line(dev + "/current_link_speed")), top = gen(first_line(dev + "/max_link_speed"));
    const std::string width = first_line(dev + "/current_link_width"), top_width = first_line(dev + "/max_link_width");
    if (now.empty() || width.empty()) return {};
    std::string out = ", PCIe " + now + " x" + width;
    if (!top.empty() && (top != now || (!top_width.empty() && top_width != width)))
        out += " now (the card: " + top + " x" + (top_width.empty() ? width : top_width) + ")";
    return out;
}

// The kernel's log of the last 7 days (journalctl), for the graphics driver's resets and hangs: amdgpu's GPU resets and
// ring timeouts, NVIDIA's Xid errors, i915's and xe's hangs and resets. The game then has no device to draw with, and
// its picture stops while it runs on (issue #205 on Windows). "can't be read here" when there is no journal to ask or
// this user may not read the kernel's lines (journalctl then gives none).
std::string driver_resets() {
    std::string out = "Graphics driver resets (the kernel's log), the last 7 days: ";
#if defined(__APPLE__)
    return out + "can't be read on a Mac\n";  // (macOS keeps them in its unified log, which takes seconds to ask)
#else
    FILE* p = popen("journalctl -k -q -o short-iso --no-pager --since=-7d 2>/dev/null", "r");
    if (!p) return out + "can't be read here\n";
    int lines = 0, count = 0;
    std::string newest;
    char buf[2048];
    const auto has = [](const std::string& s, const char* what) { return s.find(what) != std::string::npos; };
    while (std::fgets(buf, sizeof buf, p)) {
        lines++;
        std::string low(buf);
        for (char& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
        const bool amd = has(low, "amdgpu") && (has(low, "gpu reset") || has(low, "gpu recovery") ||
                                                (has(low, "ring ") && has(low, "timeout")));
        const bool intel = (has(low, "i915") || has(low, " xe ")) &&
                           (has(low, "gpu hang") || has(low, "resetting") || has(low, "gt reset"));
        if (!amd && !intel && !has(low, "nvrm: xid")) continue;
        count++;
        newest = low.substr(0, low.find(' '));  // "2026-11-18t10:23:45-05:00": the lines come oldest first
    }
    const int rc = pclose(p);
    if (lines == 0 || rc != 0) return out + "can't be read here\n";
    if (!count) return out + "none\n";
    out += std::to_string(count);
    if (newest.size() >= 16) out += " (the last on " + newest.substr(0, 10) + " at " + newest.substr(11, 5) + ")";
    return out + "\n";
#endif
}

// The libraries loaded into the game that are neither the system's nor the game's own: overlays, recorders, injectors,
// as other_modules on Windows. A library outside the system's folders, any LD_PRELOAD one, and a known overlay or
// Vulkan layer wherever it is (a distribution installs MangoHud or vkBasalt beside the system's libraries). "beside
// the game" for one in the program's folder (the libraries the download brings, such as vkd3d's).
#if defined(__APPLE__)
// On a Mac, from dyld's list of the loaded images: one outside the system's folders, any DYLD_INSERT_LIBRARIES one
// (a Mac's LD_PRELOAD), and a known overlay wherever it is. "beside the game" for one in the program's folder or, in
// an app, its bundle (Contents/Frameworks holds MoltenVK and the Vulkan loader).
std::string other_modules() {
    std::filesystem::path game = exe_dir();
    if (game.filename() == "MacOS" && game.parent_path().filename() == "Contents") game = game.parent_path();
    const std::string game_dir = game.string(), module_dir = setup::data_dir().string();
    const auto under = [](const std::string& path, const std::string& dir) {
        return !dir.empty() && path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/';
    };
    const std::string inserted = env("DYLD_INSERT_LIBRARIES");
    std::vector<std::string> names;
    for (uint32_t i = 1, n = _dyld_image_count(); i < n; i++) {  // (image 0 is the program)
        const char* image = _dyld_get_image_name(i);
        if (!image || !*image) continue;
        const std::string path = image, name = std::filesystem::path(path).filename().string();
        std::string low = name;
        for (char& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
        bool known = false;
        for (const char* k : {"gameoverlayrenderer", "reshade", "obs", "overlay", "fps", "inject", "vklayer", "vk_layer"})
            known = known || low.find(k) != std::string::npos;
        const bool system = path.rfind("/usr/lib/", 0) == 0 || path.rfind("/System/", 0) == 0 ||
                            path.rfind("/Library/Apple/", 0) == 0;
        const bool preloaded = !inserted.empty() && inserted.find(name) != std::string::npos;
        if (under(path, module_dir) || (system && !known && !preloaded)) continue;
        const std::string entry =
            name + (under(path, game_dir) ? " (beside the game)" : preloaded ? " (DYLD_INSERT_LIBRARIES)" : "");
        if (std::find(names.begin(), names.end(), entry) == names.end()) names.push_back(entry);
    }
    std::sort(names.begin(), names.end());
    std::string out = "Other software in the game (" + std::to_string(names.size()) + "):";
    for (const auto& name : names) out += " " + name + ";";
    if (!names.empty()) out.pop_back();
    return out + "\n";
}
#else
std::string other_modules() {
    const std::string game = exe_dir().string(), module_dir = setup::data_dir().string();
    std::error_code ec;
    const std::string self = std::filesystem::read_symlink("/proc/self/exe", ec).string();
    const auto under = [](const std::string& path, const std::string& dir) {
        return !dir.empty() && path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 && path[dir.size()] == '/';
    };
    const std::string preload = env("LD_PRELOAD");
    std::vector<std::string> names;
    std::istringstream maps(file_text("/proc/self/maps"));
    for (std::string line; std::getline(maps, line);) {
        const size_t slash = line.find('/');
        if (slash == std::string::npos) continue;
        std::string path = line.substr(slash);
        if (const size_t del = path.find(" (deleted)"); del != std::string::npos) path.erase(del);
        const std::string name = std::filesystem::path(path).filename().string();
        if (path == self || name.find(".so") == std::string::npos) continue;
        std::string low = name;
        for (char& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
        bool known = false;
        for (const char* k : {"mangohud", "vkbasalt", "gameoverlayrenderer", "reshade", "vkcapture", "obs", "strangle",
                              "gamemode", "vklayer", "vk_layer", "overlay", "fps"})
            known = known || low.find(k) != std::string::npos;
        const bool system = path.rfind("/usr/", 0) == 0 || path.rfind("/lib", 0) == 0 || path.rfind("/run/host/", 0) == 0 ||
                            path.rfind("/nix/store/", 0) == 0 || path.rfind("/app/", 0) == 0 || path.rfind("/snap/", 0) == 0;
        const bool preloaded = !preload.empty() && preload.find(name) != std::string::npos;
        if (under(path, module_dir) || (system && !known && !preloaded)) continue;
        const std::string entry = name + (under(path, game) ? " (beside the game)" : preloaded ? " (LD_PRELOAD)" : "");
        if (std::find(names.begin(), names.end(), entry) == names.end()) names.push_back(entry);
    }
    std::sort(names.begin(), names.end());
    std::string out = "Other software in the game (" + std::to_string(names.size()) + "):";
    for (const auto& name : names) out += " " + name + ";";
    if (!names.empty()) out.pop_back();
    return out + "\n";
}
#endif

void platform_facts(std::ostringstream& o, bool game_process) {
    {
        struct utsname u {};
        o << "OS: " << os_name();
        if (uname(&u) == 0) o << ", " << u.sysname << " " << u.release << " " << u.machine;
        o << "\n";
    }
#if defined(__APPLE__)
    {
        // The chip's name and cores: Apple's chips have performance and efficiency cores, in that order of levels.
        const std::string cpu = sysctl_text("machdep.cpu.brand_string");
        const uint64_t cores = sysctl_number("hw.physicalcpu"), threads = sysctl_number("hw.logicalcpu");
        const uint64_t fast = sysctl_number("hw.nperflevels") >= 2 ? sysctl_number("hw.perflevel0.physicalcpu") : 0;
        o << "CPU: " << (cpu.empty() ? "?" : cpu) << " (" << cores << " cores";
        if (fast && fast < cores) o << ": " << fast << " performance, " << (cores - fast) << " efficiency";
        o << ", " << threads << " threads" << (sysctl_number("sysctl.proc_translated") ? "; under Rosetta" : "") << ")\n";
        // Free now: the free and inactive pages, which macOS gives up first (as setup_pc.cpp counts them), and the
        // speculative ones (read ahead from files). The swap grows as macOS needs it: its size now.
        vm_statistics64_data_t vm{};
        mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
        vm_size_t page = 0;
        const mach_port_t host = mach_host_self();
        const bool known = host_page_size(host, &page) == KERN_SUCCESS &&
                           host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count) ==
                               KERN_SUCCESS;
        mach_port_deallocate(mach_task_self(), host);
        const uint64_t free_now =
            known ? (uint64_t(vm.free_count) + vm.inactive_count + vm.speculative_count) * uint64_t(page) : 0;
        xsw_usage swap{};
        size_t swap_size = sizeof swap;
        const bool swap_known = sysctlbyname("vm.swapusage", &swap, &swap_size, nullptr, 0) == 0;
        o << "Memory: " << (sysctl_number("hw.memsize") >> 20) << " MB, " << (free_now >> 20) << " MB free now; swap "
          << (swap_known ? std::to_string(swap.xsu_total >> 20) + " MB, " + std::to_string(swap.xsu_avail >> 20) +
                               " MB free"
                         : std::string("?"))
          << "\n";
        if (game_process) {
            // In memory: what Activity Monitor's Memory column shows (the footprint), and the resident pages' peak.
            task_vm_info_data_t vi{};
            mach_msg_type_number_t vi_count = TASK_VM_INFO_COUNT;
            mach_task_basic_info_data_t basic{};
            mach_msg_type_number_t basic_count = MACH_TASK_BASIC_INFO_COUNT;
            const bool have_vi = task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vi),
                                           &vi_count) == KERN_SUCCESS;
            const bool have_basic = task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                                              reinterpret_cast<task_info_t>(&basic), &basic_count) == KERN_SUCCESS;
            if (have_vi || have_basic)
                o << "This process: " << ((have_vi ? vi.phys_footprint : basic.resident_size) >> 20)
                  << " MB in memory (peak resident " << (have_basic ? basic.resident_size_max >> 20 : 0) << " MB)\n";
        }
    }
#else
    {
        // Cores (a processor's "physical id" and "core id" pairs), and on a hybrid Intel processor how many of each
        // kind: the kernel lists the fast cores' CPUs in /sys/devices/cpu_core and the efficient ones' in cpu_atom.
        std::istringstream info(file_text("/proc/cpuinfo"));
        std::string cpu = "?", flags;
        std::map<int, std::pair<int, int>> core_of;  // CPU number -> (physical id, core id)
        int processor = -1, physical = 0;
        for (std::string line; std::getline(info, line);) {
            const size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            const std::string value = colon + 2 <= line.size() ? line.substr(colon + 2) : "";
            if (line.rfind("processor", 0) == 0) processor = std::atoi(value.c_str());
            else if (line.rfind("physical id", 0) == 0) physical = std::atoi(value.c_str());
            else if (line.rfind("core id", 0) == 0 && processor >= 0) core_of[processor] = {physical, std::atoi(value.c_str())};
            else if (line.rfind("model name", 0) == 0 && cpu == "?") cpu = value;
            else if (line.rfind("flags", 0) == 0 && flags.empty()) flags = " " + value + " ";
        }
        std::set<std::pair<int, int>> cores, fast;
        for (const auto& [n, c] : core_of) cores.insert(c);
        for (int n : cpu_list(first_line("/sys/devices/cpu_core/cpus")))
            if (auto it = core_of.find(n); it != core_of.end()) fast.insert(it->second);
        const auto has = [&](const char* f) { return flags.find(std::string(" ") + f + " ") != std::string::npos; };
        const long threads = sysconf(_SC_NPROCESSORS_ONLN);
        o << "CPU: " << cpu << " (" << (cores.empty() ? threads : long(cores.size())) << " cores";
        if (!fast.empty() && fast.size() < cores.size())
            o << ": " << fast.size() << " fast, " << (cores.size() - fast.size()) << " efficient";
        o << ", " << threads << " threads; " << (has("sse4_2") ? "SSE4.2" : "no SSE4.2") << (has("avx") ? " AVX" : "")
          << (has("avx2") ? " AVX2" : "") << (has("fma") ? " FMA" : "") << (has("bmi2") ? " BMI2" : "")
          << (has("avx512f") ? " AVX-512" : "") << ")\n";
        const std::string mem = file_text("/proc/meminfo");
        o << "Memory: " << kb_line_mb(mem, "MemTotal") << " MB, " << kb_line_mb(mem, "MemAvailable") << " MB free now; swap "
          << kb_line_mb(mem, "SwapTotal") << " MB, " << kb_line_mb(mem, "SwapFree") << " MB free\n";
        if (game_process) {
            const std::string self = file_text("/proc/self/status");
            o << "This process: " << kb_line_mb(self, "VmRSS") << " MB in memory (peak " << kb_line_mb(self, "VmHWM")
              << " MB), " << kb_line_mb(self, "VmSwap") << " MB swapped out\n";
        }
    }
#endif
    {
        // The graphics cards (the kernel's DRM devices), the one the game draws with named by the renderer.
        struct {
            std::string name, driver;
            uint32_t vendor = 0, device = 0;
            uint64_t vram = 0;
            bool integrated = false;
        } used;
        bool have_used = false;
#if defined(PS3RECOMP_RSX_HAL)
        if (ui::gpu::AdapterFacts a; ui::gpu::adapter_facts(rsx_out_gpu_device(), a)) {
            used = {a.name, a.driver, a.vendor, a.device, a.vram, a.integrated};
            have_used = true;
        }
#endif
        int listed = 0;
        bool used_listed = false;
        std::error_code ec;
        std::vector<std::filesystem::path> cards;
        for (const auto& e : std::filesystem::directory_iterator("/sys/class/drm", ec)) {
            const std::string n = e.path().filename().string();
            if (n.rfind("card", 0) == 0 && n.size() > 4 && n.find('-') == std::string::npos) cards.push_back(e.path());
        }
        std::sort(cards.begin(), cards.end());
        for (const auto& card : cards) {
            const std::string dev = (card / "device").string();
            const uint32_t vendor = uint32_t(std::strtoul(first_line(dev + "/vendor").c_str(), nullptr, 16));
            const uint32_t device = uint32_t(std::strtoul(first_line(dev + "/device").c_str(), nullptr, 16));
            if (!vendor) continue;
            const std::string driver = std::filesystem::read_symlink(dev + "/driver", ec).filename().string();
            const bool in_use = have_used && used.vendor == vendor && used.device == device && !used_listed;
            char ids[32];
            std::snprintf(ids, sizeof ids, "PCI %04x:%04x", unsigned(vendor), unsigned(device));
            o << "GPU: " << (in_use ? used.name : std::string(ids)) << (driver.empty() ? "" : " (" + driver + ")");
            uint64_t vram = std::strtoull(first_line(dev + "/mem_info_vram_total").c_str(), nullptr, 10);  // (amdgpu)
            if (!vram && in_use && !used.integrated) vram = used.vram;
            if (vram) o << ", " << (vram >> 20) << " MB";
            if (in_use && !used.driver.empty()) o << ", driver " << used.driver;
            o << pcie_link(dev);
            if (in_use) o << " (in use" << (used.integrated ? ", integrated" : "") << ")";
            o << "\n";
            used_listed = used_listed || in_use;
            listed++;
        }
        if (have_used && !used_listed)  // (a GPU the kernel lists as no DRM card: WSL's, a VM's)
            o << "GPU: " << used.name << ", " << (used.vram >> 20) << " MB, driver " << used.driver << " (in use"
              << (used.integrated ? ", integrated" : "") << ")\n";
        else if (!listed)
            o << "GPU: not known here (the log's renderer lines name it)\n";
        o << driver_resets();
    }
#if defined(__APPLE__)
    o << "Session: desktop\n";  // (a Mac has the one)
#else
    o << "Session: " << (no_desktop() ? "gamescope, no desktop" : "desktop") << ", XDG_SESSION_TYPE=" << env("XDG_SESSION_TYPE")
      << ", XDG_CURRENT_DESKTOP=" << env("XDG_CURRENT_DESKTOP") << ", SteamDeck=" << env("SteamDeck") << "\n";
#endif
    if (const char* driver = SDL_GetCurrentVideoDriver()) o << "SDL video driver: " << driver << "\n";
    {
        int n = 0;
        SDL_DisplayID* ids = SDL_GetDisplays(&n);
        for (int i = 0; ids && i < n; i++)
            if (const SDL_DisplayMode* m = SDL_GetCurrentDisplayMode(ids[i]))
                o << "Display " << i + 1 << ": " << m->w << "x" << m->h << " at " << m->refresh_rate << " Hz\n";
        SDL_free(ids);
    }
#if defined(__APPLE__)
    {
        // The Mac's own battery (IOKit's power sources: setup_pc's power()); a desktop Mac has none.
        const setup::Power p = setup::power();
        if (!p.battery) o << "Power: no battery\n";
        else
            o << "Power: " << (p.onBattery ? "on battery" : "plugged in") << ", battery "
              << (p.percent >= 0 ? std::to_string(p.percent) + "%" : std::string("?")) << "\n";
    }
#else
    {
        // The batteries and the mains in sysfs (a Steam Deck, a laptop); a mouse's or a pad's battery is not one.
        int battery = -1;
        bool plugged = false, discharging = false;
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator("/sys/class/power_supply", ec)) {
            const std::string dir = e.path().string(), type = first_line(dir + "/type");
            if (type == "Battery" && first_line(dir + "/scope") != "Device") {
                if (battery < 0) battery = std::atoi(first_line(dir + "/capacity").c_str());
                discharging = discharging || first_line(dir + "/status") == "Discharging";
            } else if ((type == "Mains" || type == "USB") && first_line(dir + "/online") == "1") {
                plugged = true;
            }
        }
        if (battery < 0) o << "Power: no battery\n";
        else o << "Power: " << (plugged || !discharging ? "plugged in" : "on battery") << ", battery " << battery << "%\n";
    }
#endif
    {
        const auto free_on = [](const std::filesystem::path& p) -> std::string {
            if (p.empty()) return "?";
            std::error_code ec;
            const auto s = std::filesystem::space(p, ec);
            return ec ? "?" : std::to_string(s.available >> 30) + " GB";
        };
        o << "Free disk space: " << free_on(exe_dir()) << " where the game is, " << free_on(data_dir())
          << " where its data is\n";
    }
    if (SDL_WasInit(SDL_INIT_JOYSTICK)) {
        int pads = 0, sticks = 0;
        SDL_JoystickID* ids = SDL_GetJoysticks(&sticks);
        for (int i = 0; ids && i < sticks; i++) pads += SDL_IsGamepad(ids[i]) ? 1 : 0;
        SDL_free(ids);
        o << "Gamepads: " << pads << " SDL gamepads (" << sticks << " joysticks)\n";
    }
    if (game_process) o << other_modules();
}
#endif

}  // namespace

const char* renderer_name(const char** why) {
    if (why) *why = nullptr;
#if defined(PS3RECOMP_RSX_HAL)
    // Started, so its window is there. A process that only asked (the crash dialog: the menus' code asks which route
    // runs) has a route too, the default one, and no window.
    if (!rsx_d3d12_hwnd()) return nullptr;
    return rsx_out_renderer_info(why);
#else
    return nullptr;
#endif
}

bool renderer_crash_note(char* line, size_t cap) {
    if (line && cap) *line = 0;
#if defined(PS3RECOMP_RSX_HAL)
    return rsx_out_crash_note(line, cap) != 0;
#else
    return false;
#endif
}

std::string system_summary(const std::string& system) {
    static const char* const kKeep[] = {"ps3recomp:", "Mods:", "Renderer:", "OS:", "CPU:", "Memory:", "GPU:"};
    std::string out;
    for (size_t i = 0, n = 0; i < system.size(); n++) {
        size_t e = system.find('\n', i);
        if (e == std::string::npos) e = system.size();
        std::string line = system.substr(i, e - i);
        i = e + 1;
        bool keep = n == 0;  // (the version)
        for (const char* k : kKeep) keep = keep || line.compare(0, std::strlen(k), k) == 0;
        if (!keep) continue;
        if (line.size() > 160) line = line.substr(0, 157) + "...";
        out += line + "\n";
    }
    return out;
}

std::string system_info() {
    std::ostringstream o;
    // The game's own process (it has shown a frame of its own), not the crash dialog's or setup's: only then are this
    // process's memory and the other software loaded into it the game's. (It was "the D3D12 device is up", which
    // Vulkan's route never has: its reports lacked these lines.)
    const bool game_process = ppu_boot_frames_presented() > 0;
#if DES_DEV
    o << "Developer build (cheats compiled in)\n";
#endif
    o << "DemonsSoulsRecomp " << version() << "\n";
    o << "ps3recomp: " << kPs3recompVersion << "\n";
    o << "Game dump (EBOOT.ELF SHA-256): " << (*kDumpSha256 ? kDumpSha256 : "unknown") << "\n";
    o << "Disc copy: " << setup::disc_summary() << "\n";  // (setup/disc_check.txt: its files are in the zip)
    o << "Folders: " << folders_words() << "\n";
    // The mods in use (mods.hpp), as the game found them at start; the crash dialog's process reads none itself (its
    // environment's PS3_VFS_MODS, below, names them).
    if (game_process) o << "Mods: " << mods::summary() << "\n";
    // The video memory the game has: a PS3's 256 MB, or more with mods on (des_vram.cpp, PS3_LOCAL_MB).
    if (game_process) o << "Video memory: " << (vm_rsx_local_size() >> 20) << " MB\n";
    // The game's memory window, where its heaps come from: a PS3's 256 MB, or 511 MB with mods on (PS3_SYSMEM_MB),
    // and with mods its second range, 608 MB for a block too big for the first (PS3_SYSMEM_HIGH_MB).
    if (game_process) {
        o << "Game memory window: " << (vm_sysmem_size() >> 20) << " MB";
        if (const uint32_t high = vm_sysmem_high_size()) o << " + " << (high >> 20) << " MB";
        o << "\n";
    }
    // The game's fixed limits a mod filled this run, and its own error reports (des_limits.cpp), or "none".
    if (game_process) {
        char limits[1024];
        des_limits_summary(limits, sizeof limits);
        o << "Limits reached: " << limits << "\n";
        for (const mods_limits::Reached& r : mods_limits::reached()) o << "  " << r.text << "\n";
        // The Mods screens' memory meter: this area's most use of each limit, closest first (none without mods)
        if (const std::vector<mods_limits::Meter> m = mods_limits::meter(); !m.empty()) {
            o << "Memory in this area:";
            for (std::size_t i = 0; i < m.size(); i++) o << (i ? ", " : " ") << m[i].name << " " << m[i].value;
            if (const std::string mod = mods_limits::largest_share(); !mod.empty())
                o << " (most mod files: " << mod << ")";
            o << "\n";
        }
    }
    // The renderer that runs (the runtime's route switch, rsx_out.h), with why it is D3D12 when Vulkan was asked for.
    // None in a process that never started one (the crash dialog takes the game's from its report: renderer line).
    {
        const char* why = nullptr;
        if (const char* r = renderer_name(&why))
            o << "Renderer: " << r << (why ? std::string(" (") + why + ")" : std::string()) << "\n";
    }
    platform_facts(o, game_process);
    // The controllers the game's pad code has (cellPad.c), port 0's first: the crash dialog's process polls none.
    if (game_process) o << "Controllers: " << controllers_now() << "\n";
    return o.str();
}

std::string environment_info(const std::string& command_line) {
    std::string out = "Command line: " + (command_line.empty() ? command_line_text() : command_line) + "\n";
    static const char* kPrefixes[] = {"DES_", "PS3_", "RSX_", "SPU_", "SPURS_", "GCM_", "PAD_", "PPU_", "AUDIO_",
                                      "VBLANK", "FIFO_", "LIBSRE_", "SAIL_", "TROPHY_", "WATCHDOG_"};
    // (co-op's invite code holds the host's address and key; its public address is the host's own)
    static const char* kHidden[] = {"DES_NET_NAME", "DES_NET_PASSWORD", "DES_NET_CUSTOM", "PS3_NP_ONLINE_ID",
                                    "PS3_NET_PASSWORD", "DES_SEAMLESS_CODE", "DES_SEAMLESS_ADDRESS"};
    std::vector<std::string> lines;
    for (const std::string& kv : environment_strings()) {
        const size_t eq = kv.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string key = kv.substr(0, eq);
        bool ours = false;
        for (const char* prefix : kPrefixes) ours = ours || key.rfind(prefix, 0) == 0;
        if (!ours) continue;
        bool hide = false;
        for (const char* h : kHidden) hide = hide || key == h;
        lines.push_back(hide ? key + "=(set)" : kv);
    }
    std::sort(lines.begin(), lines.end());
    out += "Options set in the environment (" + std::to_string(lines.size()) + "):\n";
    for (const auto& l : lines) out += "  " + l + "\n";
    return out;
}

std::vector<uint8_t> read_file(const std::filesystem::path& path) {
    std::vector<uint8_t> out;
    FILE* f = open_file(path, "rb");
    if (!f) return out;
    uint8_t buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.insert(out.end(), buf, buf + n);
    std::fclose(f);
    return out;
}

std::string read_head_tail(const std::filesystem::path& path, size_t head, size_t tail_bytes) {
    FILE* f = open_file(path, "rb");  // (the game may still be writing it)
    if (!f) return {};
    seek_file(f, 0, SEEK_END);
    const long long size = tell_file(f);
    seek_file(f, 0, SEEK_SET);
    std::string text;
    // The first `head` lines (from the first 64 KB).
    {
        std::string start(size_t(std::min<long long>(size, 64 << 10)), '\0');
        start.resize(std::fread(start.data(), 1, start.size(), f));
        size_t at = 0;
        for (size_t i = 0; i < head && at < start.size(); i++) {
            const size_t e = start.find('\n', at);
            at = e == std::string::npos ? start.size() : e + 1;
        }
        text = start.substr(0, at);
    }
    const long long head_end = (long long)text.size();
    long long from = std::max(head_end, size - (long long)tail_bytes);
    if (from < size) {
        seek_file(f, from, SEEK_SET);
        std::string tail(size_t(size - from), '\0');
        tail.resize(std::fread(tail.data(), 1, tail.size(), f));
        if (from > head_end) {
            const size_t nl = tail.find('\n');  // (from the start of a line)
            tail.erase(0, nl == std::string::npos ? 0 : nl + 1);
            text += "[... " + std::to_string(size - head_end - (long long)tail.size()) + " bytes left out ...]\n";
        }
        text += tail;
    }
    std::fclose(f);
    text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
    return text;
}

namespace {
// A save folder's files as they were when looked at (name, size, time), to tell whether the game saved meanwhile.
struct SaveStamp {
    std::filesystem::path path;
    std::string name;
    uintmax_t size = 0;
    std::filesystem::file_time_type time;
    bool operator==(const SaveStamp& o) const { return name == o.name && size == o.size && time == o.time; }
    bool operator!=(const SaveStamp& o) const { return !(*this == o); }
};

std::vector<SaveStamp> save_stamp(const std::filesystem::path& folder) {
    std::vector<SaveStamp> out;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(folder, ec))
        if (e.is_regular_file(ec))
            out.push_back({e.path(), narrow(e.path().filename().wstring()), e.file_size(ec), e.last_write_time(ec)});
    std::sort(out.begin(), out.end(), [](const SaveStamp& a, const SaveStamp& b) { return a.name < b.name; });
    return out;
}

// A file of a save that a report takes: not the folder's pictures (ICON0.PNG, PIC1.PNG: the game's own art, which a
// save loads without) and not one the runtime is writing (".<name>.tmp", cellSaveData.c).
bool save_file_taken(const std::string& name) {
    std::string ext = std::filesystem::path(name).extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return !name.empty() && name[0] != '.' && ext != ".png";
}
}  // namespace

std::vector<File> save_files(std::string& note) {
    constexpr uintmax_t kMaxFile = 8u << 20, kMaxAll = 32u << 20;  // (a Demon's Souls save is about 2.6 MB)
    std::error_code ec;
    // (as cellSaveData.c finds it: PS3_SAVEDATA_ROOT, else this folder in the working folder, which a player's start of
    // the game makes saves_pick's (des_ui.cpp); the crash dialog has the game's environment and working folder. Before
    // the game has started, on setup's screens, saves_pick's, when it has a gamedata.)
    std::filesystem::path root = "gamedata/dev_hdd0/home/00000001/savedata";
    const auto home = saves_pick().dir;
    std::error_code home_ec;
    if (const char* given = std::getenv("PS3_SAVEDATA_ROOT"); given && *given) {
        root = std::filesystem::path(widen(given));
    } else if (!settings::harness_run() && !env_on("DES_KEEP_CWD") && !home.empty() &&
               std::filesystem::is_directory(home / "gamedata", home_ec)) {
        root = home / root;
    }
    std::vector<File> files;
    std::string what;
    uintmax_t total = 0;
    std::filesystem::file_time_type newest = std::filesystem::file_time_type::min();
    bool changing = false, too_big = false;
    for (const auto& dir : std::filesystem::directory_iterator(root, ec)) {
        if (!dir.is_directory(ec) || !std::filesystem::exists(dir.path() / L"PARAM.SFO", ec)) continue;  // (a save)
        const std::string folder = narrow(dir.path().filename().wstring());
        std::vector<File> taken;
        uintmax_t size = 0;
        std::vector<SaveStamp> before;
        // Read again (at most twice, half a second apart) when a file changed or one was being written meanwhile.
        for (int attempt = 0; attempt < 3; attempt++) {
            if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(500));
            before = save_stamp(dir.path());
            taken.clear();
            size = 0;
            bool writing = false;
            for (const SaveStamp& s : before) {
                writing |= s.name.size() > 4 && s.name[0] == '.' && s.name.compare(s.name.size() - 4, 4, ".tmp") == 0;
                if (!save_file_taken(s.name)) continue;
                if (s.size > kMaxFile || total + size + s.size > kMaxAll) {
                    too_big = true;
                    continue;
                }
                taken.push_back({"save/" + folder + "/" + s.name, read_file(s.path)});
                size += taken.back().data.size();
            }
            changing = writing || save_stamp(dir.path()) != before;
            if (!changing) break;
        }
        if (taken.empty()) continue;
        for (const SaveStamp& s : before)
            if (save_file_taken(s.name)) newest = std::max(newest, s.time);
        for (File& f : taken) files.push_back(std::move(f));
        total += size;
        what += (what.empty() ? "" : ", ") + folder;
    }
    if (files.empty()) {
        note = "Save: none found\n";
        return files;
    }
    const long long minutes =
        std::chrono::duration_cast<std::chrono::minutes>(std::filesystem::file_time_type::clock::now() - newest).count();
    note = "Save: " + what + ", " + std::to_string(files.size()) + " files (" + std::to_string((total + 1023) / 1024) +
           " KB), last saved " + std::to_string(std::max(0LL, minutes)) + " min before this report" +
           (changing ? "; the game was saving while it was copied" : "") +
           (too_big ? "; files over the size limit were left out" : "") + "\n";
    return files;
}

std::filesystem::path write_bundle(const std::string& stem, const std::vector<File>& files) {
    if (data_dir().empty()) return {};
    std::error_code ec;
    const auto dir = data_dir() / L"reports";
    std::filesystem::create_directories(dir, ec);
    const auto path = dir / widen(stem + ".zip");
    return write_zip(path, files) ? path : std::filesystem::path{};
}

std::string issue_url(const std::string& title, const std::string& what, const std::string& details) {
    // (A player who is not signed in goes through GitHub's sign-in with this link as its return_to. The sign-in page
    // fails with error 500 once the text is about 5000 bytes (measured 2026-12-01), and a tester with 3000 still had
    // the 500 right after signing in: the steps after the password (two-factor, a new device) keep return_to in the
    // session cookie, which a browser holds to 4 KB. So the encoded text stays under 1200 bytes, the link under
    // about 1.3 KB, and the report file has the rest.)
    constexpr size_t kMax = 1200;
    std::string w = what, d = details;
    const auto size = [&] { return url_encode(w).size() + url_encode(d).size(); };
    while (size() > kMax && d.size() > 200) {
        d.resize(d.size() * 9 / 10);
        d += "\n[...cut: the report file has the rest]";
    }
    while (size() > kMax && w.size() > 200) {
        w.resize(w.size() * 9 / 10);
        w += "\n[...cut]";
    }
    return std::string(kRepositoryUrl) + "/issues/new?template=report.yml&title=" + url_encode(title) +
           "&what=" + url_encode(w) + "&details=" + url_encode(d);
}

namespace {
// A web page: https://, with no space, quote or control character (nothing the shell could read as more).
bool web_link(const std::string& url) {
    if (url.size() <= 8 || url.compare(0, 8, "https://") != 0) return false;
    for (const unsigned char c : url)
        if (c <= 0x20 || c == 0x7f || c == '"') return false;
    return true;
}

// What open_local opens: a folder, or a log or text file. Never a program.
bool viewable(const std::filesystem::path& p) {
    std::error_code ec;
    if (std::filesystem::is_directory(p, ec)) return true;
    if (!std::filesystem::is_regular_file(p, ec)) return false;
    std::string ext = p.extension().string();
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".log" || ext == ".txt";
}
}  // namespace

#ifdef _WIN32
void open_url(const std::string& url) {
    if (!web_link(url)) {
        std::fprintf(stderr, "[report] a link that is not https:// was not opened\n");
        return;
    }
    ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void open_local(const std::filesystem::path& path) {
    if (!viewable(path)) {
        std::fprintf(stderr, "[report] not opened: only a folder or a .log or .txt file opens\n");
        return;
    }
    ShellExecuteW(nullptr, L"open", path.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void reveal(const std::filesystem::path& path) {
    const std::wstring args = L"/select,\"" + path.wstring() + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}
#else
// The desktop's "open this" (a browser for a link, the file manager for a folder): xdg-open on Linux, open on a
// Mac (which has no xdg-open). select: a Mac's Finder shows that file selected in its folder (open -R).
static bool desktop_open(const std::string& what, bool select = false) {
#ifdef __APPLE__
    char prog[] = "open";
#else
    char prog[] = "xdg-open";
    select = false;
#endif
    char flag[] = "-R";
    std::string arg = what;
    char* argv[] = {prog, select ? flag : arg.data(), select ? arg.data() : nullptr, nullptr};
    pid_t pid = 0;
    if (posix_spawnp(&pid, prog, nullptr, nullptr, argv, environ) == 0) return true;
    std::fprintf(stderr, "[report] could not run %s for %s\n", prog, what.c_str());
    g_open_failed.store(true);
    return false;
}

void open_url(const std::string& url) {
    if (!web_link(url)) {
        std::fprintf(stderr, "[report] a link that is not https:// was not opened\n");
        return;
    }
    desktop_open(url);
}

void open_local(const std::filesystem::path& path) {
    if (!viewable(path)) {
        std::fprintf(stderr, "[report] not opened: only a folder or a .log or .txt file opens\n");
        return;
    }
    desktop_open(path.string());
}

void reveal(const std::filesystem::path& path) {
#ifdef __APPLE__
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec)) {
        desktop_open(path.string(), true);
        return;
    }
#endif
    open_local(path.parent_path());  // (the folder: xdg-open cannot select a file in it)
}
#endif

bool no_desktop() {
#ifdef _WIN32
    return false;
#else
    return !env("GAMESCOPE_WAYLAND_DISPLAY").empty() || env("XDG_CURRENT_DESKTOP") == "gamescope";
#endif
}

bool saved_notice_pending() { return g_saved_pending.load(std::memory_order_acquire); }

std::string take_saved_notice() {
    std::lock_guard<std::mutex> lock(g_saved_lock);
    g_saved_pending.store(false);
    return std::move(g_saved_notice);
}

void open_issue(const std::string& url, const std::filesystem::path& zip) {
    const bool test = env_on("DES_REPORT_NO_OPEN");
    const bool desktop = !test && !no_desktop();
    if (desktop) {
        g_open_failed.store(false);
        open_url(url);
        if (!zip.empty()) reveal(zip);
        if (!g_open_failed.load()) return;
    }
    {   // (no desktop, a test, or the desktop's opener could not run: the link in a file, and where the zip is)
        auto where = zip.empty() ? data_dir() / L"reports" / L"last-issue.zip" : zip;
        where += L".url.txt";
        if (FILE* f = open_file(where, "wb")) {
            std::fwrite(url.data(), 1, url.size(), f);
            std::fclose(f);
        }
        std::fprintf(stderr, "[report] %s: the issue link is in %s\n",
                     test ? "DES_REPORT_NO_OPEN" : desktop ? "nothing opened it" : "no desktop here",
                     narrow(where.wstring()).c_str());
        if (!test) {
            std::lock_guard<std::mutex> lock(g_saved_lock);
            g_saved_notice = zip.empty() ? std::string("The report could not be saved.")
                                         : "Saved as " + narrow(zip.filename().wstring()) + " in " +
                                               narrow(zip.parent_path().wstring()) +
                                               (desktop ? ". The browser could not be opened: open the link in the "
                                                          ".url.txt file beside it and drag the zip into that page."
                                                        : ". Game Mode has no browser: in Desktop Mode, open the link "
                                                          "in the .url.txt file beside it and drag the zip into that "
                                                          "page.");
            g_saved_pending.store(true, std::memory_order_release);
        }
    }
}

#ifndef _WIN32
void start_log() {
    if (data_dir().empty()) return;
    std::error_code ec;
    const auto dir = data_dir() / "logs";
    std::filesystem::create_directories(dir, ec);
    std::string inherited;
    drop_inherited(dir, inherited);
    auto path = dir / "des.log";
    // Another copy of the game running at the same time holds a lock on des.log: this one then writes its own, which
    // its reports quote (those of finished copies are cleared away after a day). Otherwise des.log starts over and
    // the previous run's is kept as des.prev.log, the older ones behind it (keep_older_runs).
    const auto locked = [](const std::filesystem::path& p) {
        const int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        const bool busy = flock(fd, LOCK_SH | LOCK_NB) != 0;
        close(fd);
        return busy;
    };
    if (locked(path)) {
        const auto now = std::filesystem::file_time_type::clock::now();
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            const std::string name = e.path().filename().string();
            if ((name.rfind("des.", 0) == 0 || name.rfind("coop.", 0) == 0) && !kept_log(widen(name)) &&
                now - e.last_write_time(ec) > std::chrono::hours(24))
                std::filesystem::remove(e.path(), ec);
        }
        path = dir / ("des." + std::to_string(getpid()) + ".log");
    } else {
        keep_older_runs(path);
    }
    g_log_file = open_file(path, "wb");  // (its lock stays this process's: see start_again)
    if (!g_log_file) return;
    flock(fileno(g_log_file), LOCK_EX | LOCK_NB);
    std::setvbuf(g_log_file, nullptr, _IOFBF, 1 << 16);
    g_coop_path = dir / ("coop" + path.filename().string().substr(3));  // (before the tee threads read it)

    // The runtime's chatty per-event messages are on when standard error is not a terminal (ps3_log.h: "someone is
    // capturing a log"). Standard error is a pipe from here on: keep what it decided on the terminal (quiet).
    if (!std::getenv("PS3_VERBOSE") && isatty(2)) ps3_setenv("PS3_VERBOSE", "0");
    // One pipe for both when they went to the same place (a terminal, or play.sh's file): the log then keeps their
    // order. Otherwise one each, so that each still goes where it went.
    struct stat so {}, se {};
    const bool same = (fstat(1, &so) == 0 && fstat(2, &se) == 0 && so.st_dev == se.st_dev && so.st_ino == se.st_ino) ||
                      (isatty(1) && isatty(2));
    bool ok;
    if (same) ok = tee({1, 2}, fcntl(2, F_DUPFD_CLOEXEC, 3));
    else ok = tee({2}, fcntl(2, F_DUPFD_CLOEXEC, 3)) && tee({1}, fcntl(1, F_DUPFD_CLOEXEC, 3));
    if (!ok) return;
    g_log_path = path;
    std::atexit(flush_at_exit);
    if (!inherited.empty()) std::fputs(inherited.c_str(), stderr);
}

int original_output(int fd) {
    const int kept = fd == 1 ? g_original_out : fd == 2 ? g_original_err : -2;
    return kept == -2 ? fd : kept;
}

void flush_log() {
    if (!g_log_file) return;
    // As on Windows: a moment for the tee threads to wake up for what was just printed, then until they have written
    // it all, never forever.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    for (int i = 0; i < 50 && g_tee_idle.load() < g_tees; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    for (int i = 0; i < 20; i++) {
        if (g_log_lock.try_lock()) {
            std::fflush(g_log_file);
            if (g_coop_file) std::fflush(g_coop_file);
            g_log_lock.unlock();
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
#else
void start_log() {
    if (data_dir().empty()) return;
    std::error_code ec;
    const auto dir = data_dir() / L"logs";
    std::filesystem::create_directories(dir, ec);
    auto path = dir / L"des.log";
    keep_older_runs(path);   // (not while another copy has it open: then des.log can't be moved)
    g_log_file = _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
    if (!g_log_file) {
        // Another copy of the game running at the same time keeps des.log: this one writes its own, which its reports
        // quote. (Those of finished copies are cleared away after a day.)
        const auto now = std::filesystem::file_time_type::clock::now();
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            const std::wstring name = e.path().filename().wstring();
            if ((name.rfind(L"des.", 0) == 0 || name.rfind(L"coop.", 0) == 0) && !kept_log(name) &&
                now - e.last_write_time(ec) > std::chrono::hours(24))
                std::filesystem::remove(e.path(), ec);
        }
        path = dir / (L"des." + std::to_wstring(GetCurrentProcessId()) + L".log");
        g_log_file = _wfsopen(path.c_str(), L"wb", _SH_DENYWR);
    }
    if (!g_log_file) return;
    std::setvbuf(g_log_file, nullptr, _IOFBF, 1 << 16);
    g_coop_path = dir / (L"coop" + path.filename().wstring().substr(3));  // (before the tee threads read it)

    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    // The runtime's chatty per-event messages are on when standard error is not a console (ps3_log.h: "someone is
    // capturing a log"). Standard error is a pipe from here on: keep what it decided on the console (quiet).
    if (!std::getenv("PS3_VERBOSE") && (!valid(err) || _isatty(2))) ps3_setenv("PS3_VERBOSE", "0");
    // One pipe for both when they went to the same place (a console, or play.sh's file): the log then keeps their
    // order. Otherwise one each, so that each still goes where it went.
    using CompareFn = BOOL(WINAPI*)(HANDLE, HANDLE);  // (Windows 10 and later)
    const auto compare =
        reinterpret_cast<CompareFn>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "CompareObjectHandles"));
    const bool same = (valid(out) && valid(err) && (out == err || (compare && compare(out, err)))) ||
                      (GetFileType(out) == FILE_TYPE_CHAR && GetFileType(err) == FILE_TYPE_CHAR);
    bool ok;
    if (same) ok = tee({1, 2}, err, 0);
    else ok = tee({2}, err, 0) && tee({1}, out, 1);
    if (!ok) return;
    g_log_path = path;
    std::atexit(flush_at_exit);
}

void flush_log() {
    if (!g_log_file) return;
    // A moment for the tee threads to wake up for what was just printed, then until they have written it all (they
    // say so when their pipe is empty). Not forever: the game's other threads may go on printing.
    Sleep(30);
    for (int i = 0; i < 50 && g_tee_idle.load() < g_tees; i++) Sleep(10);
    for (int i = 0; i < 20; i++) {  // (not forever: the thread holding it may be the one that crashed)
        if (g_log_lock.try_lock()) {
            std::fflush(g_log_file);
            if (g_coop_file) std::fflush(g_coop_file);
            g_log_lock.unlock();
            return;
        }
        Sleep(10);
    }
}
#endif

namespace {
volatile uintptr_t g_nowhere = 0;  // (a null pointer the compiler cannot see)

// A test's stop: this thread sleeps for good.
[[noreturn]] void stop_here() {
    for (;;) std::this_thread::sleep_for(std::chrono::hours(24));
}
}  // namespace

// A frame count from the environment, read again every 64th call (the console's setenv can set it in a running game).
unsigned long long env_u64_live(const char* name, unsigned& calls, unsigned long long& value) {
    if ((calls++ & 63) == 0) value = env_u64(name);
    return value;
}

std::atomic<std::thread::id> g_render_thread{};  // frame_hook's thread: flip_hook leaves it alone

bool frame_hook(unsigned long long frame) {
    g_render_thread.store(std::this_thread::get_id(), std::memory_order_relaxed);
    static const unsigned long long crash_at = env_u64("DES_CRASH_AT_FRAME"), abort_at = env_u64("DES_ABORT_AT_FRAME");
    static unsigned calls = 0, report_calls = 0;
    static unsigned long long hang_at = 0, report_at = 0, reported_at = 0;
    if (const auto at = env_u64_live("DES_HANG_RENDER_AT_FRAME", calls, hang_at); at && frame >= at) {
        std::fprintf(stderr, "[des] DES_HANG_RENDER_AT_FRAME=%llu: the render thread stops here (test)\n", at);
        stop_here();
    }
    if (frame == crash_at && crash_at) {
        std::fprintf(stderr, "[des] DES_CRASH_AT_FRAME=%llu: crashing on purpose (test)\n", frame);
        *reinterpret_cast<volatile int*>(g_nowhere) = 1;
    }
    if (frame == abort_at && abort_at) {
        std::fprintf(stderr, "[des] DES_ABORT_AT_FRAME=%llu: aborting on purpose (test)\n", frame);
        std::abort();
    }
    // (once per value: the console's setenv DES_REPORT_AT_FRAME=1 asks for one report now)
    if (const auto at = env_u64_live("DES_REPORT_AT_FRAME", report_calls, report_at); at && frame >= at && at != reported_at) {
        reported_at = at;
        return true;
    }
    return false;
}

void flip_hook() {
    static unsigned calls = 0;
    static unsigned long long hang_at = 0;
    // (the render thread decodes some flips from the FIFO: stopping it would be DES_HANG_RENDER_AT_FRAME's case)
    if (const auto at = env_u64_live("DES_HANG_AT_FRAME", calls, hang_at);
        at && ppu_boot_frames_presented() >= at &&
        std::this_thread::get_id() != g_render_thread.load(std::memory_order_relaxed)) {
        std::fprintf(stderr, "[des] DES_HANG_AT_FRAME=%llu: the game stops here (test)\n", at);
        stop_here();
    }
}

void send_issue_report(void* back_buffer, unsigned index, int width, int height, std::string session) {
    if (data_dir().empty()) {
        std::fprintf(stderr, "[report] no data folder (a test run without DES_DATA_DIR): no issue report\n");
        return;
    }
    if (g_report_busy.exchange(true)) return;  // (one at a time)
    std::vector<uint8_t> rgba;
    if (!host::capture(back_buffer, index, width, height, rgba)) rgba.clear();
    std::thread(make_issue_report, std::move(rgba), width, height, std::move(session), settings::describe()).detach();
}

}  // namespace ui::report

extern "C" void des_report_flip_hook(void) { ui::report::flip_hook(); }

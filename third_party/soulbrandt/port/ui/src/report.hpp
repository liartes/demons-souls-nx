// Problem reports (docs/32): the data folder, the log, and what a bug report needs (version, system, settings, the
// recent log, a screenshot or a crash trace), zipped for attaching to a GitHub issue, with the issue form opened and
// its text filled in. Used by the crash dialog (crash_report.cpp) and the menu's "Report an issue". Adapted for
// Demon's Souls from FFCCEOT-Recomp's report.hpp.
#pragma once

#include "setup_folder.hpp"  // (UserFolders, Pick: the one data folder's rules)

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace ui::report {

constexpr const char* kRepositoryUrl = "https://github.com/JonathanDC64/Soulbrandt";

struct File {
    std::string name;  // in the zip
    std::vector<uint8_t> data;
};

// The folder of this player's data (settings.ini, the online key, mods, logs, crashes, reports): DES_DATA_DIR, else
// setup_folder.hpp's settings_folder (<exe dir>\data when portable.txt is next to the exe; else the earlier versions'
// %APPDATA%\DemonsSoulsRecomp\DemonsSouls when it holds anything; else the one data folder, docs/164). Empty for a
// test harness run (tools/des scripts other than play.sh) without DES_DATA_DIR: those keep no settings, log or
// reports. The game's saves are not here: they are in saves_pick's gamedata (the PS3 file system's dev_hdd0).
const std::filesystem::path& data_dir();
void set_data_dir(const std::filesystem::path& dir);  // (the crash dialog process: the crashed game's)
// A portable install: portable.txt next to the exe. The player's data (data_dir), setup's folder (setup::data_dir),
// the saves and the shader cache are then all in the exe's folder, so the whole install moves as one folder.
bool portable();
// The system's folders the player's files go under: %APPDATA% and %LOCALAPPDATA%; on Linux both $XDG_DATA_HOME, else
// ~/.local/share; on a Mac both ~/Library/Application Support. DES_USER_FOLDERS=<folder> (tests) puts them in a
// folder of the test's: <folder>\Roaming and <folder>\Local on Windows, <folder> itself elsewhere.
setup::UserFolders user_folders();
// Where this PC's player keeps each part (setup_folder.hpp), found once a process, from what is on disk: the settings
// folder (data_dir's, when nothing is given), the folder that holds the saves' gamedata (where a player's start of the
// game works, des_ui.cpp), and the shader cache. Empty dir when the system's folders cannot be told.
setup::Pick settings_pick();
setup::Pick saves_pick();
setup::Pick shader_cache_pick();
// The folder of the running exe, and the exe itself; empty if it cannot be told.
std::filesystem::path program_dir();
std::filesystem::path program_path();
// The program's file as it is now: program_path, unless an update has given the program another name (a new
// PRODUCT_NAME), when it is the name in setup/release-info.txt beside it.
std::filesystem::path program_now();
// What tells this PC from others, the same at every start: the system's id for this installation (Windows'
// MachineGuid, Linux's /etc/machine-id), else the PC's and the user's names and the data folder. Never shown or sent:
// settings.cpp hashes it into the Custom server's mark (custom_chosen_here).
std::string this_pc();

// The port's version (version.hpp): "0.1.0", or "0.1.0-dev.<commits>+g<commit>" between releases.
std::string version();
// The port's version, the ps3recomp and the game dump it was built with, then the operating system, processor,
// memory (the machine's and this process's), graphics adapters (the one in use, its memory budget), displays,
// power, free disk space, gamepads, the keyboard layout and the other software loaded into the game (overlays and
// the like), one fact per line.
std::string system_info();
// The lines of system_info() an issue link carries: the version (its first line), ps3recomp, mods, renderer, OS, CPU,
// memory and GPU, each cut to 160 bytes. The report file has the rest.
std::string system_summary(const std::string& system);
// The renderer this process runs ("vulkan", "d3d12", ...), with in `why` the reason it is not the one asked for (or
// nullptr); nullptr where none started (a second process such as the crash dialog, whose own route would be the
// default, not the game's) or in a build without the route switch. Allocates nothing: the crash handler calls it.
const char* renderer_name(const char** why);
// For the crash handler, on the crashing thread: when the game crashed inside the renderer's pipeline library (the
// driver's compiled shaders on disk, which D3D12 throws at when one is damaged), the renderer leaves a note so the next
// start makes a new library instead of crashing the same way, and `line` gets a sentence for the report. False, with
// `line` empty, for any other crash, and in a build without the route switch. Allocates nothing.
bool renderer_crash_note(char* line, size_t cap);
// The environment variables of the port's and the runtime's own options (DES_, PS3_, RSX_, SPU_ and the like) that
// are set, and the command line (this process's, or `command_line`): what a run was started with, beyond settings.ini.
// The online name and password show only as set.
std::string environment_info(const std::string& command_line = {});
// Hides the user's name, profile folder, computer name, PSN name, e-mail addresses and the folders of this PC from
// text that is going to be posted.
std::string redact(std::string text);
// redact for a log: also the user's and the computer's name inside longer words. Two threads' lines can interleave
// in a log, even inside a folder's name, and then no whole folder or word is left to find. (Not for an issue's own
// text: there "jon" in "JonathanDC64" is the project's link.)
std::string redact_log(std::string text);

// Sends this process's standard output and error to logs\des.log in the data folder as well as where they went (the
// four runs before it are kept as des.prev.log to des.prev4.log, newest first). Called once, before main()
// (crash_report.cpp). Nothing without a data folder.
void start_log();
#ifndef _WIN32
// Where descriptor 1 or 2 went before start_log took it over (a descriptor of its own, closed when a program is
// started), -1 when nowhere that still reads it, or `fd` itself when start_log hasn't taken it over.
int original_output(int fd);
#endif
std::filesystem::path log_path();
// The co-op log, logs\coop.log beside des.log: the session's lines of the log ([coop], the rooms, matching, the
// network, the router, reports), each with its time (UTC). Made at this run's first such line; the four before it are
// kept as coop.prev.log to coop.prev4.log. Its path once this run made it, else empty.
std::filesystem::path coop_log_path();
// Waits (briefly) until what was printed so far is in the log file (a crash, before reading the log).
void flush_log();
// The first `head` lines and the last `tail_bytes` of a text file, with a note where text was left out.
std::string read_head_tail(const std::filesystem::path& path, size_t head, size_t tail_bytes);
std::vector<uint8_t> read_file(const std::filesystem::path& path);
inline std::vector<uint8_t> bytes(const std::string& s) { return {s.begin(), s.end()}; }

// The player's save, so that a report's problem can be loaded and seen: every save folder in the game's save root
// (PS3_SAVEDATA_ROOT, else gamedata/dev_hdd0/home/00000001/savedata in the working folder, as cellSaveData.c), as
// save/<folder>/<file> in the zip. Not the folders' pictures (the game's art) or a file the runtime is still writing;
// read again when the game saved meanwhile. `note` is game.txt's line about it (what, how much, how long ago saved).
std::vector<File> save_files(std::string& note);

// Writes `files` to a new zip in the data folder's reports folder, named `<stem>.zip`; the path, or empty on failure.
std::filesystem::path write_bundle(const std::string& stem, const std::vector<File>& files);
std::string timestamp();  // "20261017-153012", for file names

// The repository's report form (.github/ISSUE_TEMPLATE/report.yml) with the title, its "What happened" and its
// "Details" filled in, cut to what a link can hold (Details first). Its "Report file (.zip)" box stays empty: GitHub
// cannot attach a file from a link, and the form does not send the issue until the player has put the zip there.
std::string issue_url(const std::string& title, const std::string& what, const std::string& details);
// Opens the issue form in the browser and shows `zip` in Explorer. With DES_REPORT_NO_OPEN=1 (tests) or no_desktop()
// neither is opened: the link is written to <zip>.url.txt instead.
void open_issue(const std::string& url, const std::filesystem::path& zip);
// A session with no desktop to open anything on, and where a browser started could take the screen: gamescope, as in a
// Steam Deck's Game Mode. A report is then only saved, and a toast says where (the frame hook: pending, then take).
bool no_desktop();
bool saved_notice_pending();
std::string take_saved_notice();
// A web page in the browser: https:// links only (anything else is not opened, and logged).
void open_url(const std::string& url);
// A folder, or a .log or .txt file, with the system's viewer; anything else (a program) is not opened.
void open_local(const std::filesystem::path& path);
void reveal(const std::filesystem::path& path);

std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);

// A file, as fopen (on Windows through _wfopen, so that any name opens), and a rename over an existing file.
FILE* open_file(const std::filesystem::path& path, const char* mode);
bool replace_file(const std::filesystem::path& from, const std::filesystem::path& to);

// The test knobs read at each presented frame (the overlay's frame hook): DES_CRASH_AT_FRAME=n crashes (an access
// violation) and DES_ABORT_AT_FRAME=n aborts at frame n, DES_HANG_RENDER_AT_FRAME=n stops the render thread for good
// there (the hang dialog's case); true at DES_REPORT_AT_FRAME=n (start an issue report). The last two are read again
// every 64 frames, so the debug console's setenv can set them in a running game (DES_HANG_RENDER_AT_FRAME=1: now).
bool frame_hook(unsigned long long frame);
// The test knob read at each of the game's flip requests (des_options.cpp, on the game's thread): with
// DES_HANG_AT_FRAME=n that thread stops for good once n frames were presented, as a hang of the game itself would
// (the render thread goes on, so F1 opens the menu over the last frame).
void flip_hook();

// "Report an issue", a few frames after the menu closed: takes the game's picture from the back buffer (render
// thread, inside the frame hook), then zips the report on a thread of its own and opens the issue form. `session` is
// what des_ui.cpp says about this run (uptime, frames, frame rate, window). The zip holds:
//   screenshot.png  the game's picture (the menu closed)
//   system.txt      system_info()
//   game.txt        `session`, the save's line (save_files), and the crash and hang reports of the last week on this
//                   PC (names only)
//   settings.ini    every setting, with its default where it differs, and those set in the environment
//   environment.txt environment_info()
//   runtime.txt     the runtime's snapshot: what every thread is doing (ps3_diag_report, 2 s of sampling)
//   des.log         the log's start and its last 512 KB; des.prev.log to des.prev4.log the ends of the four runs
//                   before it (a freeze or crash the player restarted after), those from the last day
//   coop.log        this run's co-op log whole (its last 4 MB at most); coop.prev.log to coop.prev4.log the four
//                   sessions before it, those from the last day
//   save/...        the player's save (save_files)
// Nothing of the game's files or memory: names, numbers, settings, the log and the save only.
void send_issue_report(void* back_buffer, unsigned index, int width, int height, std::string session);

}  // namespace ui::report

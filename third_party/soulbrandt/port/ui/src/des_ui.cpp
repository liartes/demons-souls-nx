// The wrapper UI's connection to the port (docs/32): installs the overlay on the ps3recomp D3D12 backend and runs the
// UI from its two hooks. Written for Demon's Souls; the shape follows FFCCEOT-Recomp's main loop (SDL events in, one
// ui::update and draw per frame), with the window procedure and the frame hook in place of SDL.
//
//   wndproc (the window's message thread): F1 is always the UI's (Esc is the game's Start in the keyboard layout,
//     settings.cpp). While a document is up, the keyboard (except F9-F12, the backend's capture keys) and the mouse
//     are queued and kept from the game window. Mouse look (mouse.cpp) sees each message first, holds the cursor in
//     the window while the game has the mouse, and passes the game the mouse's buttons and wheel meanwhile.
//   frame (the render thread, once per presented frame, before Present): drains the queue into RmlUi, reads the
//     gamepads (they drive RmlUi only while a document is up), updates and draws. When nothing is showing (no
//     document, no pop-up) it returns after a couple of loads: no RmlUi work, no pad reads, no GPU work. The
//     gamepad's menu chord is then seen in g_pad0_buttons, the game's own pad 0 read.
//
// The game does not see the pads or the keyboard while a document is up (cellPad_set_host_hold), and gets them back
// once every key and button is released, so the press that closed the menu does not reach the game, or a second after
// the menu closed with something still held.
#include "des_ui.h"

#include "app.hpp"
#include "button_icons.hpp"
#include "controls_model.hpp"
#include "coop_window.hpp"
#include "crash_report.hpp"
#include "discord_presence.hpp"
#include "game_menu.hpp"
#include "host.hpp"
#include "input.hpp"
#include "keys.hpp"
#include "menu_pages.hpp"
#include "menu_shell.hpp"
#include "mods.hpp"
#include "mouse.hpp"
#include "net_notices.hpp"
#include "coop_notices.hpp"
#include "mods_limits.hpp"
#include "osk_window.hpp"
#include "overlay.hpp"
#include "perf_overlay.hpp"
#include "platform.hpp"
#include "portable.hpp"
#include "prelaunch.hpp"
#include "program_mods.hpp"
#include "stick_preview.hpp"
#include "prework_modal.hpp"
#include "privacy.hpp"
#include "privacy_window.hpp"
#include "report.hpp"
#include "save_offer.hpp"
#include "settings.hpp"
#include "setup_engine.hpp"
#include "path_utf8.hpp"
#include "setup_folder.hpp"
#include "setup_screens.hpp"
#include "setup_window.hpp"
#include "players_window.hpp"
#include "host_pads.hpp"
#include "trophy_toasts.hpp"
#include "ui.hpp"
#include "updates.hpp"
#include "update_window.hpp"
#include "version.hpp"
#include "../../des_rsx_route.h"  // the renderer calls below: through rsx_out in a PS3RECOMP_RSX_HAL build
#include "../../des_seamless.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// ---- What the UI uses of the runtime (declared here: des_ui does not take ps3recomp's include paths) ----
extern "C" {
typedef struct rsx_d3d12_overlay {
    void* user;
    int (*wndproc)(void* user, void* hwnd, unsigned msg, unsigned long long wp, long long lp, long long* result);
    void (*frame)(void* user, void* back_buffer, unsigned index, unsigned width, unsigned height);
    void (*release)(void* user);
} rsx_d3d12_overlay;
void rsx_d3d12_set_overlay(const rsx_d3d12_overlay* overlay);
void rsx_d3d12_overlay_repaint(int on);
int rsx_d3d12_hdr(float* ui_scale, int* srgb);  // HDR output: the back buffers are scRGB, the menus' scale
void rsx_d3d12_overlay_wake(void);
long long ps3_ms_since_frame(void);  // boot_main.cpp: since the game's last frame, -1 before the first
unsigned ppu_boot_frames_presented(void);  // boot_main.cpp: the game's frames so far
void ps3_setenv(const char* name, const char* value);  // boot_main.cpp: the debug console's setenv
void ps3_net_lock_offline(void);  // ps3_net.h: the network stays off for the rest of the session, whatever is set
int rsx_d3d12_borderless(void);
void* rsx_d3d12_device(void);
long rsx_d3d12_device_lost(long long* qpc);  // 0, or why the device was lost (GetDeviceRemovedReason)
void* rsx_d3d12_queue(void);
void* rsx_d3d12_hwnd(void);
void rsx_d3d12_post_message(unsigned msg, unsigned long long wp, long long lp);
void rsx_d3d12_set_borderless(int on);
int rsx_d3d12_borderless(void);

void cellPad_set_host_hold(int hold);
extern volatile unsigned g_pad0_buttons;  // pad 0 as the game last read it (CELL_PAD_CTRL_* layout)

int cellPad_host_pads_on(void);  // cellPad.h: 0 while the game ignores the pads (PAD_FOCUS_ONLY in the background)
int cellPad_host_keys_out(void);  // cellPad.h: 1 while keys and the mouse stay out of port 0's pad (Steam's layout)
int cellPad_host_glyph_device(void);  // cellPad.h: what the game was last used with (PAD_GLYPH_*, pad_glyph.h)
int cellPad_host_controller(int i, char* id, int idn, char* name, int namen);  // cellPad.h: the i-th port's pad

typedef struct CellOskDialogHost {  // cellOskDialog.h: the game's on-screen keyboard, shown by the UI
    void (*open)(const unsigned short* prompt, const unsigned short* text, unsigned limit);
    void (*close)(void);
} CellOskDialogHost;
void cellOskDialog_set_host(const CellOskDialogHost* host);
void cellOskDialog_host_finish(int ok, const unsigned short* text, unsigned n);
}

namespace {

using clock_type = std::chrono::steady_clock;

// CELL_PAD_CTRL_*
constexpr unsigned kSelect = 1u << 0, kL3 = 1u << 1, kR3 = 1u << 2, kStart = 1u << 3;
constexpr unsigned kUp = 1u << 4, kRight = 1u << 5, kDown = 1u << 6, kLeft = 1u << 7;
constexpr unsigned kL2 = 1u << 8, kR2 = 1u << 9, kL1 = 1u << 10, kR1 = 1u << 11;
constexpr unsigned kTriangle = 1u << 12, kCircle = 1u << 13, kCross = 1u << 14, kSquare = 1u << 15;

// How long the UI keeps drawing after the last document hides: its closing transitions.
constexpr auto kGrace = std::chrono::milliseconds(600);

// The longest the game waits for its controls after the last document hides (frame's hold). A key or a pad that
// reads as held for good, as a driver can leave one until a restart, kept them from the game for the whole run
// (issue #298: a DualShock 3 on BthPS3, fine with the start screen off).
constexpr auto kHoldMax = std::chrono::seconds(1);

// The game has stopped (no new frame for this long): the watch thread then reads the gamepad's menu chord itself,
// since the game no longer reads the pad, and a menu key the render thread does not answer opens the hang dialog.
constexpr long long kStoppedMs = 2000;
// After this long without a new frame the overlay says how to report it.
constexpr long long kHangNoticeMs = 15000;
constexpr auto kHangNoticeDuration = std::chrono::seconds(30);
// "Playing offline": a Custom server that was not chosen on this PC (settings::custom_chosen_here).
constexpr auto kCustomServerNoticeDuration = std::chrono::seconds(15);
// "Report saved": where a report went with no desktop to open it on (report::no_desktop).
constexpr auto kReportSavedNoticeDuration = std::chrono::seconds(30);

struct InputEvent {
    enum Type { KeyDown, KeyUp, Char, MouseMove, MouseDown, MouseUp, Wheel, Leave } type;
    int a = 0;  // key (VK) / character / button / x
    int b = 0;  // y
    int mods = 0;
    float wheel = 0.0f;
};

std::mutex sQueueLock;
std::vector<InputEvent> sQueue;
std::atomic<bool> sQueued{false};
std::atomic<bool> sCapturing{false};  // a document is up: the wndproc takes the keyboard and the mouse
std::atomic<int> sBufferW{1280}, sBufferH{720};

bool sStartScreen = false;
bool sSetupOnly = false;  // setup's screens alone, no game (des_ui_launch)
bool sProgramModsRun = false;  // setup alone, to build the game with the mods that change its program (docs/184 5b)
bool sCrashDialog = false;  // off Windows, the crash dialog's process: setup's window alone, the dialog's window in it
std::atomic<bool> sStartUp{false};
// The window's close button (and Alt+F4) asks first, as Quit does; a test run's window closes at once.
bool sCloseAsks = false;
std::atomic<bool> sCloseRequested{false};  // set on the window thread, the question opened in frame
std::atomic<bool> sQuitConfirmed{false};   // Quit game was chosen: the next WM_CLOSE goes through  // the start screen is to show or showing (des_ui_start_screen_up, any thread)
bool sDocumentsPushed = false;
bool sActive = false;
bool sPadIdle = false;  // awake with no document up: the pads are not fed to RmlUi (frame)
bool sHold = false;
clock_type::time_point sHoldWait{};  // the hold is on with no document up since then (frame)
bool sChordWasDown = false;
clock_type::time_point sLastVisible{};
bool sRepaint = false;  // rsx_d3d12_overlay_repaint is on
unsigned long long sFrame = 0;
// For the watch thread (watch_thread): frame's calls, and the last menu key or chord (when, and frame's count then).
std::atomic<unsigned long long> sFramesRun{0};
std::atomic<unsigned long long> sWakeAt{0}, sWakeMark{0};
std::atomic<bool> sWakeByUser{false};       // that wake was the player's (not the hang notice's)
std::atomic<bool> sHangNotice{false};      // the watch thread asks frame for the hang notice
std::atomic<bool> sCustomServerNotice{false};  // "Playing offline" is due (des_ui_early_init); frame shows it
std::atomic<bool> sModsNotice{false};  // "Playing offline: gameplay mods are on" is due (des_ui_early_init)
std::atomic<unsigned> sAreaMoved{0};   // "Started in the Nexus" is due: the save's area (des_ui_area_moved), 0 none
clock_type::time_point sHangNoticeUntil{};  // repaints stay on while it shows (the game draws no frames)
int sReportCountdown = 0;     // "Report an issue": frames until the game's picture is taken (report.cpp)
bool sInitFailed = false;
bool sOpenPending = false;     // DES_UI_OPEN, until the documents exist
#if defined(PS3RECOMP_RSX_HAL)
// The menus on the renderer's own GPU device (rsx_out.h's overlay v2, render_gpu.cpp's create_core): on the new
// path's routes, vulkan and d3d12, but on d3d12 with DES_UI_RENDER=d3d12 or d3d11 (the legacy menu renderers on its
// native objects, as on legacy). Picked in des_ui_early_init.
bool sOnCore = false;
ui::gpu::CoreFrame sCore;  // frame_gpu's frame, for the renderer (begin_frame's and read_back's back_buffer)
bool on_core();
#endif
std::atomic<unsigned> sChordMask{kL3 | kR3};  // the menu chord, refreshed while the UI is awake
// The pad's own buttons that make the chord, for the watch thread, which reads the pads as they are: with Same buttons
// as the game on, the ones Change Buttons put the chord's buttons on (chord_pad_mask; refreshed with sChordMask).
std::atomic<unsigned> sChordPadMask{kL3 | kR3};
// Change Buttons left a button of the chord with no pad button (a box cleared, #747), so the game never sees the chord:
// the pad's own chord buttons make it instead (input.hpp's chord_on_own_buttons; refreshed with sChordMask).
std::atomic<bool> sChordOwn{false};

unsigned chord_pad_mask(unsigned mask) {
    if (!ui::input::menus_follow() || ui::input::chord_on_own_buttons()) return mask;
    const auto from = ui::controls::game_button_sources();
    unsigned out = 0;
    for (int g = 0; g < 16; g++)
        if (mask & (1u << g)) out |= from[g] >= 0 ? 1u << from[g] : 1u << 31;  // (nothing presses it: never made)
    return out;
}

// DES_UI_SHOT=path[,frame][;path[,frame]...]: write the back buffer after the UI draws, at that presented frame.
struct Shot {
    std::string path;
    unsigned long long frame;
};
std::vector<Shot> sShots;
// DES_UI_SHOT_NOW=path (a test, with the debug console's setenv): the next frame, likewise, then the variable is
// cleared. For a test that clicks first and looks after, and at the lock screen, where a capture of the window comes out
// blank. The watch thread takes it; the frame writes it.
std::mutex sShotNowLock;
std::string sShotNow;

// DES_UI_KEYS=frame:KEY[,frame:KEY...]: press a key at a presented frame (a test drives the menus with it). The key
// OSK opens the keyboard as the game would, and a digit types it (a number field). KEY+ holds the key down and KEY-
// lets it go (Compare and Hide act while a key is held: 300:C+,360:C-).
constexpr int kScriptOsk = -1;
constexpr int kScriptChar = 0x10000;  // + the character
struct ScriptKey {
    unsigned long long frame;
    int vk;
    char hold = 0;  // '+' down only, '-' up only, 0 down and up
};
std::vector<ScriptKey> sScriptKeys;
int vk_from_name(const std::string& name);
std::vector<std::string> split(const std::string& s, char sep);

// The game's on-screen keyboard (cellOskDialog_set_host). The game opens and closes it on its own threads; frame
// shows and closes the window. The port opens the same keyboard for texts of its own (des_ui_keyboard): those have
// done, which gets the answer in place of the game.
using KeyboardDone = void (*)(int ok, const unsigned short* text, unsigned n);
struct OskRequest {
    bool open = false;   // show it with these
    bool close = false;  // the game stopped it first
    std::u16string prompt, text;
    unsigned limit = 0;
    KeyboardDone done = nullptr;  // the port's own keyboard: its answer
};
std::mutex sOskLock;
OskRequest sOsk;
std::atomic<bool> sOskPending{false};
std::atomic<bool> sOskHost{false};  // the keyboard can show (des_ui_early_init installed it)
KeyboardDone sPortOskDone = nullptr;  // the port's keyboard that is up, owed an answer (render thread only)

std::u16string osk_string(const unsigned short* s) {
    std::u16string out;
    for (; s && *s; ++s) out.push_back(char16_t(*s));
    return out;
}

void osk_open(const unsigned short* prompt, const unsigned short* text, unsigned limit) {
    KeyboardDone replaced = nullptr;  // a port's request not shown yet: the game's comes first
    {
        std::lock_guard<std::mutex> lock(sOskLock);
        if (sOsk.open) replaced = sOsk.done;
        sOsk = {true, false, osk_string(prompt), osk_string(text), limit ? limit : 1};
        sOskPending.store(true, std::memory_order_release);
    }
    if (replaced) replaced(0, nullptr, 0);
}

void osk_close() {
    std::lock_guard<std::mutex> lock(sOskLock);
    sOsk.open = false;
    sOsk.close = true;
    sOskPending.store(true, std::memory_order_release);
}

std::string osk_utf8(const std::u16string& s) {
    return ui::utf16_to_utf8(s);
}

// The keyboard that is up closes without an answer; the port's gets Cancel.
void close_active_osk() {
    if (ui::OskWindow* osk = ui::active_osk()) osk->close_silently();
    if (KeyboardDone done = std::exchange(sPortOskDone, nullptr)) done(0, nullptr, 0);
}

// In frame: show or close the keyboard as the game (or the port) asked. Without the UI (it failed to start) the game
// gets its initial text back rather than waiting for good, and the port gets Cancel.
void apply_osk_request(bool ui_up) {
    OskRequest r;
    {
        std::lock_guard<std::mutex> lock(sOskLock);
        r = std::exchange(sOsk, {});
    }
    if (r.close) close_active_osk();
    if (!r.open) return;
    if (!ui_up) {
        if (r.done) r.done(0, nullptr, 0);
        else cellOskDialog_host_finish(1, reinterpret_cast<const unsigned short*>(r.text.c_str()), unsigned(r.text.size()));
        return;
    }
    close_active_osk();
    sPortOskDone = r.done;
    ui::push_document(std::make_unique<ui::OskWindow>(ui::OskWindow::Props{
        .prompt = osk_utf8(r.prompt),
        .text = r.text,
        .limit = r.limit,
        .onDone = [done = r.done](bool ok, const std::u16string& text) {
            std::fprintf(stderr, "[ui] keyboard: %s, %zu characters\n", ok ? "Done" : "Cancel", text.size());
            const auto* t = reinterpret_cast<const unsigned short*>(text.c_str());
            if (!done) {
                cellOskDialog_host_finish(ok ? 1 : 0, t, unsigned(text.size()));
            } else if (sPortOskDone == done) {
                sPortOskDone = nullptr;
                done(ok ? 1 : 0, t, unsigned(text.size()));
            }
        },
    }));
}

void push_event(const InputEvent& e) {
    std::lock_guard<std::mutex> lock(sQueueLock);
    sQueue.push_back(e);
    sQueued.store(true, std::memory_order_release);
}

// A menu key or the chord: frame runs soon even when the game has stopped presenting (the runtime draws it over the
// last frame shown), and the watch thread can tell whether the render thread answered.
void wake_overlay(bool user = true) {
    sWakeByUser.store(user);
    sWakeMark.store(sFramesRun.load());
    sWakeAt.store(ui::now_ms());
    rsx_d3d12_overlay_wake();
}

// Opens the menu over the game. Not Esc: in play it is the game's Start (the keyboard layout, settings.cpp), and it
// reaches the UI only while a document is up, where it goes back.
bool is_menu_key(WPARAM vk) {
    return vk == VK_F1;
}

// The back buffer is stretched over the client area: mouse positions are in back buffer pixels.
void map_mouse(HWND hwnd, LPARAM lp, int& x, int& y) {
    int w = 1, h = 1;
    ui::mouse::client_size(hwnd, w, h);
    const int cw = std::max(1, w), ch = std::max(1, h);
    x = GET_X_LPARAM(lp) * sBufferW.load() / cw;
    y = GET_Y_LPARAM(lp) * sBufferH.load() / ch;
}

int wndproc(void*, void* hwnd_, unsigned msg, unsigned long long wp, long long lp, long long* result) {
    HWND hwnd = static_cast<HWND>(hwnd_);
    if (ui::mouse::wndproc(hwnd_, msg, wp, lp, result)) return 1;
    const bool capturing = sCapturing.load(std::memory_order_acquire);
    switch (msg) {
    case WM_CLOSE:
        if (ui::updates::close_held()) {  // (the update is swapping the program files: a second)
            *result = 0;
            return 1;
        }
        if (!sCloseAsks || sQuitConfirmed.load()) return 0;
        sCloseRequested.store(true);
        *result = 0;
        return 1;
    case WM_KEYDOWN:
    case WM_KEYUP: {
        const bool down = msg == WM_KEYDOWN;
        if (is_menu_key(wp) || (capturing && !(wp >= VK_F9 && wp <= VK_F12))) {
            if (!(down && (lp & (1LL << 30)) && is_menu_key(wp) && !capturing)) {  // no auto-repeat opening
                push_event({down ? InputEvent::KeyDown : InputEvent::KeyUp, int(wp), 0, ui::keys::modifiers()});
                if (down && is_menu_key(wp) && !capturing) wake_overlay();
            }
            *result = 0;
            return 1;
        }
        if (down && ui::game_menu::active()) ui::game_menu::on_key();  // (the game's: the pointer hides)
        return 0;
    }
    case WM_CHAR:  // typing, for the on-screen keyboard
        if (!capturing) return 0;
        push_event({InputEvent::Char, int(wp)});
        *result = 0;
        return 1;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP: {
        if (!capturing && ui::game_menu::active()) {  // a menu of the game: the pointer and its clicks (docs/114)
            int x, y;
            map_mouse(hwnd, lp, x, y);
            if (msg == WM_MOUSEMOVE) {
                ui::game_menu::on_move(x, y);
                return 0;
            }
            const bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
            ui::game_menu::on_button((msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP)   ? 0
                                     : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? 1
                                                                                      : 2,
                                     down, x, y);
            *result = 0;
            return 1;
        }
        if (!capturing) return 0;
        int x, y;
        map_mouse(hwnd, lp, x, y);
        InputEvent e{InputEvent::MouseMove, x, y, ui::keys::modifiers()};
        push_event(e);
        if (msg != WM_MOUSEMOVE) {
            const bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
            const int button = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP)   ? 0
                               : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? 1
                                                                                : 2;
            push_event({down ? InputEvent::MouseDown : InputEvent::MouseUp, button, 0, e.mods});
            ui::mouse::hold_buttons(hwnd, down);
        }
        *result = 0;
        return 1;
    }
    case WM_MOUSEWHEEL: {
        if (!capturing && ui::game_menu::active()) {  // (its position is the screen's: the pointer's last one counts)
            ui::game_menu::on_wheel(GET_WHEEL_DELTA_WPARAM(wp));
            *result = 0;
            return 1;
        }
        if (!capturing) return 0;
        InputEvent e{InputEvent::Wheel, 0, 0, ui::keys::modifiers()};
        e.wheel = -float(GET_WHEEL_DELTA_WPARAM(wp)) / float(WHEEL_DELTA);
        push_event(e);
        *result = 0;
        return 1;
    }
    case WM_MOUSELEAVE:
    case WM_KILLFOCUS:
        if (capturing) push_event({InputEvent::Leave});
        else if (ui::game_menu::active()) ui::game_menu::on_leave();
        return 0;
    default:
        return 0;
    }
}

// ---- Gamepads: every pad the game's input reads (cellPad_host_pads: XInput or SDL, and the Sony HID reader),
// merged ----

float pick(float a, float b) {
    return std::abs(a) >= std::abs(b) ? a : b;
}

// The pad the menus read alone: the one Settings > Controls > Controller picks (PAD_CONTROLLER), while it is connected,
// as the game then reads it alone (cellPad.c puts it on port 0). Otherwise, Automatic or with the picked pad away, the
// menus read every pad (empty). So a second device that holds a button nobody presses can be left out of the menus too.
std::string pad_only() {
    const char* want = std::getenv("PAD_CONTROLLER");  // (the Controller row is live: settings.cpp sets it)
    if (!want || !*want || !std::strcmp(want, "auto")) return {};
    char id[16];
    if (!cellPad_host_controller(0, id, int(sizeof id), nullptr, 0) || std::strcmp(id, want) != 0) return {};
    return want;
}

// The pads, merged (or the one pad_only names).
ui::input::PadState read_pads(bool& neutral) {
    ui::input::PadState pad;
    neutral = true;
    if (ui::settings::no_user_input()) return pad;  // PS3_NO_USER_INPUT: no pad of the user's is read
    if (!cellPad_host_pads_on()) return pad;         // PAD_FOCUS_ONLY, with the window in the background
    pad.glyph = cellPad_host_glyph_device();          // (the menus' prompts: input.hpp's menu_device)
    const std::string only = pad_only();
    CellPadHostPad pads[8];
    const int n = cellPad_host_pads(pads, 8);
    for (int i = 0; i < n; i++) {
        const CellPadHostPad& p = pads[i];
        if (!only.empty() && only != p.id) continue;
        unsigned b = p.buttons;
        if (p.l2 > 100) b |= kL2;
        if (p.r2 > 100) b |= kR2;
        pad.buttons |= b;
        pad.extra |= p.extra;
        pad.lx = pick(pad.lx, (p.lx - 128) / 127.0f);
        pad.ly = pick(pad.ly, (p.ly - 128) / 127.0f);
        const auto off = [](unsigned char v) { return std::abs(int(v) - 128) > 32; };
        if (b || p.extra || p.l2 > 30 || p.r2 > 30 || off(p.lx) || off(p.ly) || off(p.rx) || off(p.ry)) neutral = false;
    }
    if (ui::stick_preview_takes_left()) pad.lx = pad.ly = 0.f;  // (being tried out in Settings: the D-pad moves the menu)
    return pad;
}

// The buttons the menu chord is looked for in over the game: the game's own pad 0 read (with Same buttons as the game,
// the chord's game buttons wherever Change Buttons put them), or the pad's own while the chord's game buttons have
// none (sChordOwn). The pads are read only then: otherwise the frame's fast path reads none.
unsigned chord_buttons() {
    if (!sChordOwn.load(std::memory_order_relaxed)) return g_pad0_buttons;
    bool neutral = true;
    return read_pads(neutral).buttons;
}

// No key or mouse button is held (the keyboard pad's keys can be any, PAD_KEYS): the game gets its input back only
// then.
bool keyboard_neutral() {
    if (ui::settings::no_user_input()) return true;  // PS3_NO_USER_INPUT: a key held is the user's
    for (int vk = 1; vk < 0xFF; vk++)
        if (ui::keys::key_down(vk)) return false;
    return true;
}

// For the log, when the hold gives up waiting: the keys and buttons held now, and every pad's state.
std::string held_inputs() {
    std::string s;
    char b[128];
    const auto add = [&](const char* text) {
        if (!s.empty()) s += "; ";
        s += text;
    };
    for (int vk = 1; vk < 0xFF; vk++)
        if (ui::keys::key_down(vk)) {
            const std::string name = ui::keys::key_name(vk);
            std::snprintf(b, sizeof b, "key 0x%02X%s%s", vk, name.empty() ? "" : " ", name.c_str());
            add(b);
        }
    CellPadHostPad pads[8];
    const int n = cellPad_host_pads(pads, 8);
    for (int i = 0; i < n; i++) {
        const CellPadHostPad& p = pads[i];
        std::snprintf(b, sizeof b, "%s: buttons 0x%04X, extra 0x%02X, triggers %u %u, sticks %u %u %u %u", p.id,
                      unsigned(p.buttons), unsigned(p.extra), unsigned(p.l2), unsigned(p.r2), unsigned(p.lx),
                      unsigned(p.ly), unsigned(p.rx), unsigned(p.ry));
        add(b);
    }
    return s.empty() ? "nothing now" : s;
}

ui::MenuShell* menu_bar() {
    return static_cast<ui::MenuShell*>(ui::find_document(ui::DocumentScope::MenuBar));
}

void open_menu_bar() {
    if (auto* bar = menu_bar(); bar && !bar->visible()) {
        ui::play_sound(ui::kSoundMenuOpen);
        bar->show();
    }
}

// The menu chord pressed over the game: the menus' prompts show the device that pressed it (a pad, or the keyboard
// standing in for one).
void open_menu_from_chord() {
    ui::input::note_device(cellPad_host_glyph_device());
    open_menu_bar();
}

// The keyboard as the game opens it (cellOskDialog_set_host), for DES_UI_OPEN=osk and the OSK test key.
void open_test_osk() {
    static const unsigned short kPrompt[] = {'T', 'e', 's', 't', 0}, kText[] = {'A', 'l', 'd', 'i', 'a', 0};
    osk_open(kPrompt, kText, 16);
}

// Play on setup alone: the game in a new process of this program (crash_report::start_again: with the environment
// this one started with, so the game reads what setup stored in settings.ini), then this one closes. Not past the
// start screen: it comes next, as at every later start.
void play_from_setup() {
    if (!ui::crash_report::start_again({}, false))
        std::fprintf(stderr, "[setup] play: the game could not be started\n");
    else
        std::fprintf(stderr, "[setup] play: the game starts in a new process\n");
    ui::app().quit();
}

// The build of the game with the mods that change its program (program_mods.hpp), on setup alone: Play starts the
// game in a new process, which finds the set built; if the build fails, "Play without them" starts it with
// DES_PROGRAM_MODS=0.
// The new process is told which set was built (DES_PROGRAM_MODS_BUILT), so a build that left no module opens no second
// one (program_mods_at_launch).
void push_program_mods() {
    const std::string set = ui::program_mods::last().set;
    ui::push_document(std::make_unique<ui::SetupWindow>(ui::SetupWindow::Props{
        .onPlay = [set] {
            if (!ui::crash_report::start_again({"DES_PROGRAM_MODS_BUILT=" + set}, false))
                std::fprintf(stderr, "[setup] play: the game could not be started\n");
            else
                std::fprintf(stderr, "[setup] play: the game starts in a new process, with the mods' program\n");
            ui::app().quit();
        },
        .command = ui::program_mods::build_args(ui::setup::data_dir()),
        .onSkip = [] {
            if (!ui::crash_report::start_again({"DES_PROGRAM_MODS=0"}, false))
                std::fprintf(stderr, "[setup] play: the game could not be started\n");
            else
                std::fprintf(stderr, "[setup] play: the game starts in a new process, without the mods' program\n");
            ui::app().quit();
        }}));
}

// Setup's screens: the start screen, or setup-run's build at once. On setup alone their Play starts the game; over a
// running game (a runtime without the launch hook) it only closes them.
void push_setup(const char* open) {
    if (sProgramModsRun) {
        push_program_mods();
        return;
    }
    const std::function<void()> onPlay = sSetupOnly ? std::function<void()>(play_from_setup) : nullptr;
    if (open && !std::strcmp(open, "setup-run")) {
        ui::push_document(std::make_unique<ui::SetupWindow>(
            ui::SetupWindow::Props{.request = ui::setup::request_from_env(), .onPlay = onPlay}));
        return;
    }
    ui::push_document(std::make_unique<ui::SetupStartWindow>(
        ui::SetupStartWindow::Props{.request = ui::setup::request_from_env(), .onPlay = onPlay}));
    // The update, or going back, that the game's start screen asked for (updates.hpp's restart_into), over setup's
    // start screen, which shows once it closes.
    const bool update = open && !std::strcmp(open, "update-run"), back = open && !std::strcmp(open, "update-back");
    if (update || back) {
        const char* to = std::getenv("DES_UPDATE_TO");
        ui::updates::Release release;
        release.version = to ? to : "";
        ui::push_document(std::make_unique<ui::UpdateWindow>(ui::UpdateWindow::Props{
            .open = back ? ui::UpdateWindow::Open::Back : ui::UpdateWindow::Open::Update, .release = release}));
    }
}

// Off Windows, the crash dialog's process (crash_report.hpp's dialog_process: DES_UI_OPEN=crash-dialog, started by
// crash_report_posix.cpp): setup's window-only start, with the dialog's window in place of setup's screens. Windows'
// dialog has a window of its own (crash_dialog.cpp).
bool crash_dialog_process() {
#ifdef _WIN32
    return false;
#else
    return ui::crash_report::dialog_process();
#endif
}

// DES_UI_OPEN's values that open setup's screens alone (des_ui_launch): no game below them.
bool setup_only_open(const char* open) {
    return open && (!std::strcmp(open, "setup") || !std::strcmp(open, "setup-run") ||
                    !std::strcmp(open, "update-run") || !std::strcmp(open, "update-back"));
}

void push_documents() {
    if (sDocumentsPushed) return;
    sDocumentsPushed = true;
    ui::push_document(std::make_unique<ui::Overlay>(), true, true);
#ifndef _WIN32
    if (sCrashDialog) {  // (no update check either: the dialog has nothing to show it on)
        ui::crash_report::push_dialog();
        return;
    }
#endif
    // The update check (updates.hpp), off this thread: what it finds shows on the start screens and in Settings, About.
    ui::updates::set_over_game(!sSetupOnly);
    if (const char* open = std::getenv("DES_UI_OPEN");
        ui::updates::wanted() && !(open && !std::strncmp(open, "update-", 7)))
        ui::updates::start_check();
    if (sSetupOnly) {  // (no game: no menu and none of the game's screens)
        push_setup(std::getenv("DES_UI_OPEN"));
        return;
    }
    ui::push_document(std::make_unique<ui::MenuShell>(), false);
    if (sStartScreen) ui::push_document(std::make_unique<ui::Prelaunch>());

    // DES_UI_OPEN=menu | settings | trophies | mods | players | coop | coop-host | coop-join | coop-join-code |
    // coop-settings | privacy | osk | setup | setup-run: open one at startup
    // (for screenshots and tests; privacy is the note as Settings > Network shows it; coop-host and coop-join are
    // Seamless co-op with Host's or Join's first question over it, as a press opens it: the notice, the mods warning;
    // coop-join-code is Join with DES_UI_JOIN_CODE's code, as Join's window takes it, with no question first: the
    // check, then the restart; coop-settings is co-op's settings alone, as the Co-op window's Settings opens them).
    // setup is setup's start screen over the game (docs/88: its own window comes with the split host), with
    // DES_SETUP_GAME's folders to begin with; setup-run runs the setup engine at once, on those folders.
    if (const char* open = std::getenv("DES_UI_OPEN"); open && *open) {
        if (!std::strcmp(open, "menu")) open_menu_bar();
        else if (!std::strcmp(open, "settings")) {
            open_menu_bar();
            if (auto* bar = menu_bar()) bar->open_settings();
        }
        else if (!std::strcmp(open, "trophies")) ui::push_document(ui::menu::screen_alone("Trophies"));
        else if (!std::strcmp(open, "mods")) ui::push_document(ui::menu::screen_alone("Mods"));
        else if (!std::strcmp(open, "players")) ui::push_document(std::make_unique<ui::PlayersWindow>());
        else if (!std::strcmp(open, "coop")) ui::push_document(ui::menu::screen_alone("Seamless co-op"));
        else if (!std::strcmp(open, "coop-settings")) ui::push_document(ui::menu::screen_alone("Co-op settings"));
        else if (!std::strcmp(open, "coop-host") || !std::strcmp(open, "coop-join")) {
            ui::push_document(ui::menu::screen_alone("Seamless co-op"));
            if (!std::strcmp(open, "coop-host")) ui::coop::open_host();
            else ui::coop::open_join();
        }
        else if (!std::strcmp(open, "coop-join-code")) {
            ui::push_document(ui::menu::screen_alone("Seamless co-op"));
            const char* code = std::getenv("DES_UI_JOIN_CODE");
            ui::coop::join_code(code ? code : "");
        }
        else if (!std::strcmp(open, "privacy"))
            ui::push_document(std::make_unique<ui::PrivacyWindow>(ui::PrivacyWindow::Mode::Read));
        else if (!std::strcmp(open, "osk")) open_test_osk();
        else if (!std::strcmp(open, "setup") || !std::strcmp(open, "setup-run")) push_setup(open);
    }
}

bool ensure_init(int width, int height) {
    if (ui::host::is_initialized()) return true;
    if (sInitFailed) return false;
    bool started = false;
#if defined(PS3RECOMP_RSX_HAL)
    sOnCore = sOnCore && on_core();  // (a route that fell back to legacy since: its native objects)
    if (sOnCore) {
        const auto make = [](ui::ImageSource images) {
            std::unique_ptr<ui::Renderer> r = ui::gpu::create_core(rsx_out_gpu_device(), std::move(images));
            if (r) std::fprintf(stderr, "[ui] the menus draw on the renderer's own GPU device (%s)\n", rsx_out_renderer());
            return r;
        };
        started = ui::host::init(make, rsx_d3d12_hwnd(), width, height);
    } else
#endif
        started = ui::host::init(rsx_d3d12_device(), rsx_d3d12_queue(), rsx_d3d12_hwnd(), width, height);
    if (!started || !ui::initialize()) {
        std::fprintf(stderr, "[ui] the UI could not start; it stays off for this run\n");
        sInitFailed = true;
        return false;
    }
    push_documents();
    return true;
}

// A key Steam's desktop layout pressed for the pad's controls, which the menus drop. While cellPad keeps the keys out
// of port 0's pad (cellPad_host_keys_out: a Steam Deck, or a Valve controller with Steam in the background), that
// layout also presses keys for the controls: the D-pad is the arrow keys too, A Enter, B Escape. The pad already
// moves the menus (input.cpp), so the key would count a second time (a tester: D-pad right moved two places in the
// L3+R3 menu). Kept: F1, keys with Ctrl or Alt (pasting), and Backspace, Delete, Home and End while typing (a text
// field or the on-screen keyboard). Typed characters (Char) always come in.
bool steam_layout_key(const InputEvent& e, Rml::Context* ctx) {
    if (e.type != InputEvent::KeyDown && e.type != InputEvent::KeyUp) return false;
    if (!cellPad_host_keys_out() || is_menu_key(WPARAM(e.a))) return false;
    if (e.mods & (Rml::Input::KM_CTRL | Rml::Input::KM_ALT)) return false;
    if (e.a == VK_BACK || e.a == VK_DELETE || e.a == VK_HOME || e.a == VK_END) {
        if (ui::active_osk()) return false;
        const Rml::Element* f = ctx ? ctx->GetFocusElement() : nullptr;
        if (f && (f->GetTagName() == "input" || f->GetTagName() == "textarea")) return false;
    }
    static bool said = false;
    if (!said) {
        said = true;
        std::fprintf(stderr, "[ui] the menus leave out the window's keys: Steam's desktop layout presses them for the pad\n");
    }
    return true;
}

// Same buttons as the game (input.hpp's menu_key): the key a key going down stands for in the menus (E for Enter, Space
// for Esc in the Souls layout), kept until it comes up so its key up matches (sKeyAs, 0: as it is). Not while typing
// (a text field, the on-screen keyboard), nor with Shift, Ctrl or Alt held. The character the key also types is
// dropped (sDropChar): E is Enter then, and must not type an e into a text field that Enter just opened.
int sKeyAs[256];
bool sDropChar = false;

int menu_key_down(const InputEvent& e, Rml::Context* ctx) {
    const int vk = e.a;
    if (vk <= 0 || vk >= 256) return vk;
    sKeyAs[vk] = 0;
    if (e.mods & (Rml::Input::KM_SHIFT | Rml::Input::KM_CTRL | Rml::Input::KM_ALT)) return vk;
    if (ui::active_osk()) return vk;
    const Rml::Element* f = ctx ? ctx->GetFocusElement() : nullptr;
    if (f && (f->GetTagName() == "input" || f->GetTagName() == "textarea")) return vk;
    const int as = ui::input::menu_key(vk);
    if (as == vk) return vk;
    sKeyAs[vk] = as;
    sDropChar = true;
    return as;
}

int menu_key_up(int vk) {
    if (vk <= 0 || vk >= 256 || sKeyAs[vk] == 0) return vk;
    const int as = sKeyAs[vk];
    sKeyAs[vk] = 0;
    return as;
}

void process_queue() {
    std::vector<InputEvent> events;
    {
        std::lock_guard<std::mutex> lock(sQueueLock);
        events.swap(sQueue);
        sQueued.store(false, std::memory_order_relaxed);
    }
    Rml::Context* ctx = ui::host::context();
    for (const InputEvent& e : events) {
        if (e.type == InputEvent::Char && sDropChar) {  // (the character of a key the menus took as Enter or Esc)
            sDropChar = false;
            continue;
        }
        if (e.type == InputEvent::KeyDown) sDropChar = false;
        if (steam_layout_key(e, ctx)) continue;
        if (ui::OskWindow* osk = ui::active_osk()) {  // the on-screen keyboard is up: typing goes into it
            if (e.type == InputEvent::Char) {
                osk->on_char(unsigned(e.a));
                continue;
            }
            if (e.type == InputEvent::KeyDown && osk->on_key(e.a)) continue;
        }
        switch (e.type) {
        case InputEvent::KeyDown:
            if (ui::input::binding_capture()) {  // a key for a binding (controls_window.cpp)
                ui::input::capture_key(e.a);
                break;
            }
            ui::input::note_device(1);  // (the keyboard: the menus' prompts)
            if (is_menu_key(WPARAM(e.a)) && !ui::any_document_visible()) {
                open_menu_bar();
                break;
            }
            ctx->ProcessMouseLeave();
            ctx->ProcessKeyDown(ui::keys::to_rml(menu_key_down(e, ctx)), e.mods);
            break;
        case InputEvent::KeyUp:
            if (ui::input::binding_capture()) break;
            ctx->ProcessKeyUp(ui::keys::to_rml(menu_key_up(e.a)), e.mods);
            break;
        case InputEvent::Char:
            // Typing into a text field (Custom frame rate's): printable characters only, as RmlUi's own Win32
            // backend passes them; Enter, Backspace and Escape arrive as key presses.
            if (e.a >= 0x20 && e.a != 0x7F && !(e.a >= 0xD800 && e.a <= 0xDFFF)) {
                ctx->ProcessTextInput(Rml::Character(e.a));
            }
            break;
        case InputEvent::MouseMove:
            ui::input::begin_pointer_move(e.a, e.b);  // (a page's hover selects only on a real move: input.hpp)
            ctx->ProcessMouseMove(e.a, e.b, e.mods);
            ui::input::end_pointer_move();
            ui::host::set_pointer(e.a, e.b, true);  // (the sword cursor's place)
            break;
        case InputEvent::MouseDown:
            if (ui::input::binding_capture()) break;  // a mouse button for a binding (controls_window.cpp reads it)
            ui::input::note_device(1);
            ctx->ProcessMouseButtonDown(e.a, e.mods);
            break;
        case InputEvent::MouseUp:
            if (ui::input::binding_capture()) break;
            ctx->ProcessMouseButtonUp(e.a, e.mods);
            break;
        case InputEvent::Wheel:
            if (ui::input::binding_capture()) {  // a wheel notch for a binding
                ui::input::capture_wheel(e.wheel < 0.0f ? 1 : -1);
                break;
            }
            ui::input::note_device(1);
            ctx->ProcessMouseWheel(Rml::Vector2f(0.0f, e.wheel), e.mods);
            break;
        case InputEvent::Leave:
            ctx->ProcessMouseLeave();
            ui::input::reset_input_state();
            ui::host::set_pointer(0, 0, false);
            break;
        }
    }
}

const char* shot_for_frame(unsigned long long frame) {
    for (const Shot& s : sShots)
        if (s.frame == frame) return s.path.c_str();
    return nullptr;
}

void script_keys_for_frame(unsigned long long frame) {
    for (const ScriptKey& k : sScriptKeys) {
        if (k.frame != frame) continue;
        if (k.vk == kScriptOsk) {
            open_test_osk();
            continue;
        }
        if (k.vk >= kScriptChar) {
            push_event({InputEvent::Char, k.vk - kScriptChar});
            continue;
        }
        if (k.hold != '-') push_event({InputEvent::KeyDown, k.vk, 0, 0});
        if (k.hold != '+') push_event({InputEvent::KeyUp, k.vk, 0, 0});
    }
}

// "The game is not responding" (the watch thread asks for it): a toast, with repaints on while it shows, since the
// game draws no frames to show it on.
void push_hang_notice() {
    const long long ms = std::max(0LL, ps3_ms_since_frame());
    ui::push_toast({
        .type = "warning",
        .title = "The game is not responding",
        .content = "No new frame for " + std::to_string(ms / 1000) + " s. Press F1 or " +
                   ui::input::chord_label(ui::settings::get_int("pad_menu_chord")) +
                   " to open the menu, then choose Report an issue.",
        .duration = kHangNoticeDuration,
    });
    sHangNoticeUntil = clock_type::now() + kHangNoticeDuration + std::chrono::seconds(1);
    std::fprintf(stderr, "[ui] no new frame for %lld s: the hang notice is up\n", ms / 1000);
}

// "Playing offline": the settings name a Custom server that was not chosen on this PC (settings::custom_chosen_here).
void push_custom_server_notice() {
    ui::push_toast({
        .type = "warning",
        .title = "Playing offline",
        .content = "To play on " + ui::settings::get("DES_NET_CUSTOM") +
                   ", choose Custom again in Settings > Network > Server, then restart.",
        .duration = kCustomServerNoticeDuration,
    });
    std::fprintf(stderr, "[ui] the custom server notice is up\n");
}

// "Playing offline": online play is on in the settings, and a mod that changes how the game plays is on (mods.hpp).
void push_mods_notice() {
    ui::push_toast({
        .type = "warning",
        .title = "Playing offline: gameplay mods are on",
        .content = "To play online, turn off " + ui::mods::gameplay_names() + " in Mods (F1 or " +
                   ui::input::chord_label(ui::settings::get_int("pad_menu_chord")) + "), then restart.",
        .duration = kCustomServerNoticeDuration,
    });
    std::fprintf(stderr, "[ui] the gameplay mods notice is up\n");
}

// "Started in the Nexus": the save is in a world that only a mod gives, and no mod in use gives it (des_areas.cpp).
void push_area_moved_notice(unsigned area) {
    char where[8];
    std::snprintf(where, sizeof where, "m%02u_%02u", (area >> 24) & 0xFFu, (area >> 16) & 0xFFu);
    ui::push_toast({
        .type = "warning",
        .title = "Started in the Nexus",
        .content = std::string("This character was last in ") + where +
                   ", an area that no mod in use gives (the mod is off, or missing that area's files). To go back "
                   "there, turn the mod on in Mods and restart before the game saves here.",
        .duration = kCustomServerNoticeDuration,
    });
    std::fprintf(stderr, "[ui] the started in the Nexus notice is up\n");
}

// "Report saved": a report with no desktop to open it on (report::no_desktop): where it is, and what to do with it.
void push_report_saved_notice() {
    ui::push_toast({
        .type = "warning",
        .title = "Report saved",
        .content = ui::report::take_saved_notice(),
        .duration = kReportSavedNoticeDuration,
    });
    std::fprintf(stderr, "[ui] the report saved notice is up\n");
}

// The game's frames each second, the last minute, oldest first (the watch thread counts them), for reports.
std::mutex sRateLock;
std::vector<unsigned> sRates;

const auto sStarted = std::chrono::steady_clock::now();  // (static initialisation: the start of the process)

// What a report says about this run (report.cpp's game.txt). The render thread, in frame.
std::string session_text(unsigned width, unsigned height) {
    std::string s;
    char line[256];
    {
        const unsigned long long sec =
            std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - sStarted).count();
        std::snprintf(line, sizeof line, "Running for: %llu h %02llu min %02llu s\n", sec / 3600, sec / 60 % 60, sec % 60);
        s += line;
    }
    const long long since = ps3_ms_since_frame();
    std::snprintf(line, sizeof line, "Game frames: %u", ppu_boot_frames_presented());
    s += line;
    if (since < 0) s += " (none yet)\n";
    else if (since >= kStoppedMs) {
        std::snprintf(line, sizeof line, " (no new frame for %.1f s: the game had stopped)\n", since / 1000.0);
        s += line;
    } else s += "\n";
    {
        std::lock_guard<std::mutex> lock(sRateLock);
        if (!sRates.empty()) {
            s += "Game frames each second, the last " + std::to_string(sRates.size()) + " s (oldest first):";
            for (unsigned r : sRates) s += " " + std::to_string(r);
            s += "\n";
        }
    }
    std::snprintf(line, sizeof line, "Overlay frames: %llu\n", sFrame);
    s += line;
    const unsigned dpi = ui::host::window_dpi();
    std::snprintf(line, sizeof line, "Window: %s, %ux%u, %u dpi (%u%%)\n", rsx_d3d12_borderless() ? "fullscreen" : "window",
                  width, height, dpi, dpi ? dpi * 100 / 96 : 0);
    s += line;
    return s;
}

// Why the graphics device was lost (rsx_d3d12_device_lost), for the player.
std::string lost_text(long reason) {
    switch (static_cast<unsigned long>(reason)) {
    case 0x887A0006ul: return "The graphics card stopped responding, and Windows reset its driver";
    case 0x887A0005ul: return "The graphics card was removed, or its driver was updated or restarted";
    case 0x887A0007ul: return "The graphics driver was reset after a bad command";
    case 0x887A0020ul: return "The graphics driver had an internal error";
    case 0x8007000Eul: return "The graphics card ran out of memory";
    default: {
        char text[64];
        std::snprintf(text, sizeof text, "The graphics device was lost (0x%08lX)", static_cast<unsigned long>(reason));
        return text;
    }
    }
}

// Every quarter second, on a thread of its own: what the render thread cannot do once the game has stopped. The game
// no longer reads the pad, so the menu chord is read here. A menu key or chord that frame has not answered within
// kStoppedMs means the render thread is stuck too: the hang dialog (a second process) takes over. After kHangNoticeMs
// without a new frame the overlay is asked to say how to report it (and if it cannot, the dialog opens). It also
// counts the game's frames each second for reports. A lost graphics device (a driver reset) opens the dialog in its
// lost form: the game runs on, so no frame stops, but nothing can be drawn, the menu included (issue #205).
void watch_thread() {
    bool chordWasDown = true;  // (a chord held from before is not a press)
    bool noticed = false;
    bool dialogShown = false;  // the hang dialog opened in this stop: again only when the player asks
    bool lostShown = false;
    unsigned lastFrames = ppu_boot_frames_presented(), ticks = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        if (!lostShown) {
            if (const long reason = rsx_d3d12_device_lost(nullptr)) {
                lostShown = true;
                std::fprintf(stderr, "[ui] the graphics device was lost (0x%08lX): the dialog\n", (unsigned long)reason);
                ui::crash_report::report_graphics_lost(lost_text(reason));
            }
        }
        if (++ticks % 4 == 0) {
            const unsigned frames = ppu_boot_frames_presented();
            std::lock_guard<std::mutex> lock(sRateLock);
            sRates.push_back(frames - lastFrames);
            if (sRates.size() > 60) sRates.erase(sRates.begin());
            lastFrames = frames;
        }
        const long long since = ps3_ms_since_frame();
        const bool stopped = since >= kStoppedMs;
        if (!stopped) noticed = dialogShown = false;
        if (stopped && !sCapturing.load()) {  // (the menu is not up: the chord opens it)
            bool neutral = true;
            const unsigned mask = sChordPadMask.load();
            const bool down = (read_pads(neutral).buttons & mask) == mask;
            if (down && !chordWasDown) {
                std::fprintf(stderr, "[ui] the menu chord, with no new frame for %lld s\n", since / 1000);
                push_event({InputEvent::KeyDown, VK_F1});
                push_event({InputEvent::KeyUp, VK_F1});
                wake_overlay();
            }
            chordWasDown = down;
        } else {
            chordWasDown = true;
        }
        // DES_UI_PRESS=KEY (a test, with the debug console's setenv): the key is pressed as the wndproc presses it,
        // in a running game or a stopped one, and the variable is cleared. (PS3_NO_USER_INPUT keeps the keys a test
        // posts to the window from the overlay.)
        if (const char* v = std::getenv("DES_UI_PRESS"); v && *v) {
            const int vk = vk_from_name(v);
            ps3_setenv("DES_UI_PRESS", "");
            if (vk >= kScriptChar) {
                push_event({InputEvent::Char, vk - kScriptChar});   // a digit or '.': typed, as DES_UI_KEYS types it
            } else if (vk > 0) {
                push_event({InputEvent::KeyDown, vk});
                push_event({InputEvent::KeyUp, vk});
                if (is_menu_key(WPARAM(vk)) && !sCapturing.load()) wake_overlay();
            }
        }
        if (const char* v = std::getenv("DES_UI_SHOT_NOW"); v && *v) {
            std::lock_guard<std::mutex> lock(sShotNowLock);
            sShotNow = v;
            ps3_setenv("DES_UI_SHOT_NOW", "");
        }
        // DES_UI_MOUSE=x,y[,down|up][;x,y[,down|up]...] (a test, likewise): the mouse moves to each point (back
        // buffer pixels) in turn, the left button going down or up there (rdown and rup: the right button, mdown and
        // mup the middle one); one setenv
        // is one drag. Over a menu of the game (no document up) it is that menu's, as the window's messages would be,
        // with wheelup and wheeldown for a notch.
        if (const char* v = std::getenv("DES_UI_MOUSE"); v && *v) {
            const std::string steps = v;
            ps3_setenv("DES_UI_MOUSE", "");
            const bool game = !sCapturing.load() && ui::game_menu::open();
            for (const std::string& step : split(steps, ';')) {
                int x = 0, y = 0;
                char act[12] = {};
                const int got = std::sscanf(step.c_str(), "%d,%d,%11s", &x, &y, act);
                if (got < 2) continue;
                const std::string a = got == 3 ? act : "";
                if (game) {
                    ui::game_menu::on_move(x, y);
                    if (a == "down" || a == "up") ui::game_menu::on_button(0, a == "down", x, y);
                    if (a == "rdown" || a == "rup") ui::game_menu::on_button(1, a == "rdown", x, y);
                    if (a == "mdown" || a == "mup") ui::game_menu::on_button(2, a == "mdown", x, y);
                    if (a == "wheelup" || a == "wheeldown") ui::game_menu::on_wheel(a == "wheelup" ? 120 : -120);
                    continue;
                }
                push_event({InputEvent::MouseMove, x, y});
                if (a == "down") push_event({InputEvent::MouseDown, 0});
                if (a == "up") push_event({InputEvent::MouseUp, 0});
                if (a == "rdown") push_event({InputEvent::MouseDown, 1});
                if (a == "rup") push_event({InputEvent::MouseUp, 1});
            }
        }
        if (const unsigned long long at = sWakeAt.load()) {
            if (sFramesRun.load() != sWakeMark.load()) {
                sWakeAt.store(0);
            } else if (ui::now_ms() - at >= unsigned(kStoppedMs)) {
                sWakeAt.store(0);
                if (stopped && (sWakeByUser.load() || !dialogShown) && !ui::crash_report::hang_dialog_open()) {
                    std::fprintf(stderr, "[ui] no new frame for %lld s, and the menu cannot open: the hang dialog\n",
                                 since / 1000);
                    dialogShown = true;
                    ui::crash_report::report_hang(since);
                }
            }
        }
        if (stopped && since >= kHangNoticeMs && !noticed && !sCapturing.load()) {
            noticed = true;
            sHangNotice.store(true);
            wake_overlay(false);
        }
    }
}

// Display mode (DES_FULLSCREEN) and the window follow each other. A change of the setting asks the window thread
// for it; a change of the window that nobody here asked for (Alt+Enter, handled on the window thread) becomes the
// setting, and is saved with it. 0 window, 1 borderless fullscreen, 2 exclusive fullscreen (Windows only).
const char* display_mode_name(int mode) {
    return mode == 2 ? "exclusive fullscreen" : mode == 1 ? "borderless fullscreen" : "window";
}

void sync_fullscreen() {
    static int sSeen = -1;   // the window's state as last seen here
    static int sWant = -1;   // the setting as last acted on
    static int sAsked = -1;  // what was asked of the window, until it shows it
    static int sWaited = 0;  // frames since: a window that cannot switch (no monitor information) is given up on
    const int now = rsx_d3d12_borderless();
    if (sAsked >= 0) {
        if (now != sAsked && ++sWaited < 240) return;  // (the window thread has not got to it yet)
        sAsked = -1;
        sSeen = now;
    }
    const bool pinned = ui::settings::pinned("DES_FULLSCREEN");
    const std::string v = pinned ? ui::settings::pinned_value("DES_FULLSCREEN") : ui::settings::get("DES_FULLSCREEN");
#ifdef _WIN32
    const int want = v == "2" ? 2 : !v.empty() && v != "0" ? 1 : 0;
#else
    const int want = !v.empty() && v != "0" ? 1 : 0;
#endif
    if (sSeen >= 0 && now != sSeen) {  // Alt+Enter
        sSeen = now;
        std::fprintf(stderr, "[ui] display mode: %s (Alt+Enter)%s\n", display_mode_name(now),
                     pinned ? "; DES_FULLSCREEN is set in the environment, so the setting stays" : "");
        if (pinned) return;  // (set on the command line: Alt+Enter still switches, the setting stays)
        sWant = now;
        if (now != want) ui::settings::set("DES_FULLSCREEN", std::to_string(now));
        return;
    }
    sSeen = now;
    if (want != sWant) {
        sWant = want;
        if (now != want) {
            sAsked = want;
            sWaited = 0;
            std::fprintf(stderr, "[ui] display mode: %s (setting)\n", display_mode_name(want));
            rsx_d3d12_set_borderless(want);
        }
    }
}

void frame(void*, void* back_buffer, unsigned index, unsigned width, unsigned height) {
    ++sFrame;
    sFramesRun.fetch_add(1, std::memory_order_relaxed);
    // (the crash dialog stays a window, and has the game's environment: its test knobs are the game's, not its own)
    if (!sCrashDialog) sync_fullscreen();
    ui::mouse::on_frame();  // (mouse look: is the game's camera taking the mouse?)
    if (!sCrashDialog && ui::report::frame_hook(sFrame)) sReportCountdown = 4;  // DES_REPORT_AT_FRAME (and the crash test knobs)
    const bool script = !sScriptKeys.empty();
    std::string shotNow;  // DES_UI_SHOT_NOW's, for this frame
    {
        std::lock_guard<std::mutex> lock(sShotNowLock);
        shotNow.swap(sShotNow);
    }
    const char* shot = !shotNow.empty() ? shotNow.c_str() : sShots.empty() ? nullptr : shot_for_frame(sFrame);
    if (script) script_keys_for_frame(sFrame);
    ui::trophies::poll_test_knob();  // DES_TROPHY_TEST
    ui::net_notices::poll();          // what the online sign-in has to tell the player
    ui::button_icons::poll();         // the device used last, Button icons (button_icons.hpp)
    ui::discord::poll();              // the Discord status's row (discord_presence.hpp)

    // A menu of the game with the pointer over it (game_menu.cpp) keeps the UI running too.
    const bool gameMenu = ui::game_menu::poll();
    // Fast path: nothing showing, nothing queued (input, a trophy pop-up), no chord pressed, and the frame rate counter
    // off.
    const unsigned mask = sChordMask;
    const bool chordDown = (chord_buttons() & mask) == mask;
    const bool chordEdge = chordDown && !sChordWasDown;
    sChordWasDown = chordDown;
    // The startup work (des_prework.cpp) runs before the game, with its window over the blank frames. So does the
    // privacy note's question (des_ui_privacy_wait), first.
    static bool sPreworkShown = false;
    static bool sPrivacyShown = false;
    const bool prework = ui::prework_running();
    const bool privacy = ui::privacy::asking() && !sPrivacyShown;
    if (!sActive && !sStartScreen && !gameMenu && !chordEdge && !shot && !sQueued.load(std::memory_order_acquire) &&
        !sOpenPending && !sReportCountdown && !(prework && !sPreworkShown) && !privacy && !sCloseRequested.load() &&
        !sOskPending.load(std::memory_order_acquire) && !ui::trophies::pending() && !ui::net_notices::pending() &&
        !ui::coop_notices::pending() && !ui::mods_limits::pending() &&
        !sHangNotice.load(std::memory_order_relaxed) &&
        !sCustomServerNotice.load(std::memory_order_relaxed) && !sModsNotice.load(std::memory_order_relaxed) &&
        !sAreaMoved.load(std::memory_order_relaxed) &&
        !ui::report::saved_notice_pending() && ui::perf::mode() == ui::perf::Mode::Off) {
        return;
    }

    sBufferW.store(int(width));
    sBufferH.store(int(height));
    if (!ensure_init(int(width), int(height))) {
        sStartScreen = false;
        sStartUp.store(false);
        ui::mouse::set_ui_open(false);
        if (sCloseRequested.exchange(false) && ui::app().quit) ui::app().quit();  // nothing to ask with
        if (sOskPending.exchange(false)) apply_osk_request(false);
        ui::trophies::discard();  // (the unlocks are saved; only the pop-ups are lost)
        ui::coop_notices::discard();  // (the co-op log has them)
        ui::mods_limits::discard();   // (the log has the [limits] lines; the Mods screens keep them)
        sHangNotice.store(false);
        sCustomServerNotice.store(false);
        sModsNotice.store(false);
        sAreaMoved.store(0);  // (the log has the [des] line)
        ui::report::take_saved_notice();  // (the zip and its link are saved; only the toast is lost)
        if (ui::privacy::asking()) ui::privacy::answer(false);  // (no way to ask: offline, and the start goes on)
        sActive = false;
        std::lock_guard<std::mutex> lock(sQueueLock);
        sQueue.clear();
        sQueued.store(false);
        return;
    }
    sStartScreen = false;  // pushed now; from here on it is an ordinary document
    sOpenPending = false;
    const int chord = ui::settings::get_int("pad_menu_chord");
    sChordMask = ui::input::chord_mask(chord);
    sChordPadMask = chord_pad_mask(sChordMask);
    sChordOwn = ui::input::chord_on_own_buttons();

    if (!sActive) {
        // Waking: what is held now is not a press (the chord, or the key that opened the menu, is handled here).
        sActive = true;
        ui::input::reset_input_state();
        if (chordEdge) open_menu_from_chord();
    }
    if (sHangNotice.exchange(false)) push_hang_notice();
    if (sCustomServerNotice.exchange(false)) push_custom_server_notice();
    if (sModsNotice.exchange(false)) push_mods_notice();
    if (const unsigned area = sAreaMoved.exchange(0)) push_area_moved_notice(area);
    if (ui::report::saved_notice_pending()) push_report_saved_notice();

    if (privacy) {
        sPrivacyShown = true;
        ui::push_document(std::make_unique<ui::PrivacyWindow>(ui::PrivacyWindow::Mode::Ask));
    }
    if (prework && !sPreworkShown) {
        sPreworkShown = true;
        ui::push_document(std::make_unique<ui::PreworkModal>());
    }
    if (sCloseRequested.exchange(false)) ui::request_quit_confirm();
    if (sOskPending.exchange(false)) apply_osk_request(true);
    process_queue();
    bool padNeutral = true;
    const ui::input::PadState pad = read_pads(padNeutral);
    // The pads drive the UI only while a document is up. With just the overlay (a trophy pop-up, the menu hint) the
    // UI stays awake to draw it, but the pads stay the game's as when it sleeps: Start is the game's, and the chord
    // opens the menu.
    if (ui::any_document_visible()) {
        sPadIdle = false;
        ui::input::update_pad(pad, chord);
    } else {
        if (!sPadIdle) {
            sPadIdle = true;
            ui::input::reset_input_state();  // what is held now is not a press when a document opens
        }
        if (chordEdge) open_menu_from_chord();
    }
    if (ui::OskWindow* osk = ui::active_osk()) osk->on_pad(pad.buttons);
    ui::trophies::drain();
    ui::net_notices::drain();
    ui::coop_notices::drain();   // seamless co-op's joins, leaves, deaths
    ui::mods_limits::drain();    // a mod past one of the game's limits
    ui::update();
    sStartUp.store(ui::is_prelaunch_open());

    const bool visible = ui::any_document_visible();
    const auto now = clock_type::now();
    if (visible) sLastVisible = now;
    sCapturing.store(visible, std::memory_order_release);
    // While a document is up (and through its closing fade), the hang notice shows or a report waits for its
    // picture, the UI moves at the display's refresh rate: between the game's frames (or once it has stopped) the
    // runtime shows the last one again and calls this hook for it. Not in scripted runs, whose keys and screenshots
    // count frames.
    const bool repaint =
        (now - sLastVisible <= kGrace || now < sHangNoticeUntil || sReportCountdown) && !script && sShots.empty();
    if (repaint != sRepaint) {
        sRepaint = repaint;
        rsx_d3d12_overlay_repaint(repaint ? 1 : 0);
    }
    ui::mouse::set_ui_open(visible);  // (the cursor is the UI's while a document is up)

    if (visible) sHoldWait = {};
    if (visible && !sHold) {
        sHold = true;
        cellPad_set_host_hold(1);
    } else if (!visible && sHold) {
        if (sHoldWait == clock_type::time_point{}) sHoldWait = now;
        const bool held = !padNeutral || !keyboard_neutral();
        if (!held || now - sHoldWait >= kHoldMax) {
            if (held)
                std::fprintf(stderr, "[ui] the game gets its controls back a second after the menu closed, with this "
                                     "still held: %s\n", held_inputs().c_str());
            sHold = false;
            sHoldWait = {};
            cellPad_set_host_hold(0);
        }
    }

    if (sReportCountdown > 0 && !visible && --sReportCountdown == 0)  // (the game's picture, before the UI is drawn)
        ui::report::send_issue_report(back_buffer, index, int(width), int(height), session_text(width, height));
    {  // HDR output (RSX_HDR): the menus at the game's paper white
        float scale = 1.0f;
        int srgb = 0;
        rsx_d3d12_hdr(&scale, &srgb);
        ui::host::set_hdr(scale, srgb != 0);
    }
    ui::host::set_cursor_wanted(visible);
    ui::game_menu::frame(padNeutral, visible, int(width), int(height));
    ui::host::render(back_buffer, index, int(width), int(height), shot);

    auto* overlay = static_cast<ui::Overlay*>(ui::find_document(ui::DocumentScope::Overlay));
    const bool busy = overlay && overlay->busy();
    if (!visible && !sHold && !busy && !sReportCountdown && !gameMenu && now - sLastVisible > kGrace) {
        // Asleep until F1 or the chord. The chord may still read as held from before: only a new press counts.
        sActive = false;
        ui::input::reset_input_state();
        sChordWasDown = (chord_buttons() & sChordMask) == sChordMask;
    }
}

#if defined(PS3RECOMP_RSX_HAL)
gpu_cmd* core_flush(void*) { return rsx_out_overlay_gpu_flush(); }

// The frame on the renderer's own device (overlay v2): frame's work, with the recorder and the window's image the
// core gives (sCore), for this call only.
void frame_gpu(void* user, gpu_cmd* cmd, uint32_t target, uint32_t format, unsigned index, unsigned width,
               unsigned height) {
    sCore.cmd = cmd;
    sCore.target = target;
    sCore.format = format;
    sCore.width = int(width);
    sCore.height = int(height);
    sCore.serial++;
    sCore.flush = core_flush;
    frame(user, &sCore, index, width, height);
    sCore.cmd = nullptr;  // (the core's again: it submits it)
}

bool on_core() {
    const char* route = rsx_out_renderer();
    if (!std::strcmp(route, "vulkan")) return true;  // (its only menus)
    if (std::strcmp(route, "d3d12")) return false;   // (legacy's native objects; null has none)
    const char* v = std::getenv("DES_UI_RENDER");
    return !(v && (ui::same_name(v, "d3d12") || ui::same_name(v, "d3d11")));
}
#endif

int vk_from_name(const std::string& name) {
    static const struct {
        const char* name;
        int vk;
    } kNames[] = {{"F1", VK_F1},       {"ESC", VK_ESCAPE}, {"UP", VK_UP},         {"DOWN", VK_DOWN},
                  {"LEFT", VK_LEFT},   {"RIGHT", VK_RIGHT}, {"ENTER", VK_RETURN}, {"PGUP", VK_PRIOR},
                  {"PGDN", VK_NEXT},   {"TAB", VK_TAB},    {"SPACE", VK_SPACE}, {"SHIFT", VK_SHIFT},
                  {"OSK", kScriptOsk}};
    for (const auto& n : kNames)
        if (ui::same_name(n.name, name.c_str())) return n.vk;
    if (name.size() == 1 && ((name[0] >= '0' && name[0] <= '9') || name[0] == '.')) return kScriptChar + name[0];
    if (name.size() == 1 && std::isalpha(static_cast<unsigned char>(name[0])))  // a letter: its key (P: Preview)
        return std::toupper(static_cast<unsigned char>(name[0]));
    return 0;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t next = s.find(sep, pos);
        if (next == std::string::npos) next = s.size();
        if (next > pos) out.push_back(s.substr(pos, next - pos));
        pos = next + 1;
    }
    return out;
}

void parse_debug_knobs() {
    if (const char* v = std::getenv("DES_UI_SHOT"); v && *v) {
        for (const std::string& item : split(v, ';')) {
            const size_t comma = item.rfind(',');
            Shot s{item, 300};
            if (comma != std::string::npos) {
                s.path = item.substr(0, comma);
                s.frame = std::strtoull(item.c_str() + comma + 1, nullptr, 10);
            }
            if (!s.path.empty() && s.frame > 0) sShots.push_back(s);
        }
    }
    if (const char* v = std::getenv("DES_UI_KEYS"); v && *v) {
        for (const std::string& item : split(v, ',')) {
            const size_t colon = item.find(':');
            if (colon == std::string::npos) continue;
            std::string name = item.substr(colon + 1);
            char hold = 0;
            if (name.size() > 1 && (name.back() == '+' || name.back() == '-')) {
                hold = name.back();
                name.pop_back();
            }
            const int vk = vk_from_name(name);
            const unsigned long long f = std::strtoull(item.c_str(), nullptr, 10);
            if (vk && f && (vk < kScriptChar || hold == 0)) sScriptKeys.push_back({f, vk, hold});
        }
    }
}

bool env_on(const char* name) {
    const char* v = std::getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}

}  // namespace

// (ui::app() is app.cpp's. This file had a second copy, which linked only while nothing reached app.cpp first.)

// For des_options.cpp: the start screen is up (or about to be), so DES_AUTO_CONTINUE waits for Play.
extern "C" int des_ui_start_screen_up(void) { return sStartUp.load() ? 1 : 0; }

// des_ui.h. Any thread; frame shows it (apply_osk_request).
extern "C" int des_ui_keyboard_ready(void) { return sOskHost.load() ? 1 : 0; }

extern "C" int des_ui_keyboard(const unsigned short* prompt, const unsigned short* text, unsigned limit,
                               void (*done)(int ok, const unsigned short* text, unsigned n)) {
    if (!done || !sOskHost.load()) return 0;
    std::lock_guard<std::mutex> lock(sOskLock);
    if (sOsk.open) return 0;  // (one already waits to show: the game's, or another of the port's)
    sOsk = {true, false, osk_string(prompt), osk_string(text), limit ? limit : 1, done};
    sOskPending.store(true, std::memory_order_release);
    return 1;
}

// des_ui.h. The debug menu's offline rule (des_dbgmenu.cpp): the knobs cleared and the Network tab's reason first, then
// the runtime's lock, which holds whatever sets the knobs later (the environment's or the debug console's).
extern "C" void des_ui_net_off(const char* why) {
    ui::settings::net_off(why ? why : "Off");
    ps3_net_lock_offline();
    std::fprintf(stderr, "[ui] network: %s\n", why ? why : "Off");
}

// des_ui.h. The game's thread, as the save loads; the frame hook shows the toast.
extern "C" void des_ui_area_moved(unsigned area) {
    sAreaMoved.store(area ? area : 1u, std::memory_order_relaxed);
}

// des_ui.h. The mods in use, ahead of the other settings (settings.hpp's apply_mods_early): for des_vram.cpp, before
// the guest space is reserved. Not with DES_UI=0, which reads no settings (des_ui_early_init).
extern "C" void des_ui_mods_early(void) {
    if (const char* v = std::getenv("DES_UI"); v && !std::strcmp(v, "0")) return;
    ui::settings::apply_mods_early();
}

// des_ui.h. The game's main thread, before the game's code: the frame hook shows the note while this waits (and wakes
// the overlay until it does: with no document up it sleeps). With RSX_PRESENT=0 nothing is drawn, so nothing can ask.
extern "C" void des_ui_privacy_wait(void) {
    if (!ui::privacy::unanswered()) return;
    if (!std::getenv("PS3_NET_ONLINE") || !*std::getenv("PS3_NET_ONLINE")) return;  // (a cheat session cleared it)
    if (const char* v = std::getenv("RSX_PRESENT"); v && !std::strcmp(v, "0")) {
        std::fprintf(stderr, "[ui] the privacy note cannot be shown (RSX_PRESENT=0): this run is offline\n");
        ui::privacy::answer(false);
        return;
    }
    std::fprintf(stderr, "[ui] the privacy note (version %d) waits for an answer\n", ui::privacy::version());
    ui::privacy::begin_asking();
    ui::privacy::wait_answer([] { rsx_d3d12_overlay_wake(); });
}

namespace {

// An ELF on the command line, as main reads it: an argument that is not one of its flags (--username and --psnr, with
// their value after = or as the next argument).
bool elf_given(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (std::strncmp(a, "--username", 10) && std::strncmp(a, "--psnr", 6)) return true;
        if (!std::strchr(a, '=')) ++i;
    }
    return false;
}

// Every window's title bar: the game's window is "<PRODUCT_NAME> - Demon's Souls" (setup's keeps the program's name
// alone, setup_only_env, before this), never the disc's PARAM.SFO title that the runtime takes by default. The
// renderer's numbers after it (FPS, draws, picture size: ps3recomp's RSX_TITLE_STATS) are for developers: a developer
// build keeps them, a player's build leaves them out. A value in the environment wins (tools/des runs set
// RSX_TITLE_STATS=1).
void window_title_env() {
    if (!env_on("PS3_TITLE")) ps3_setenv("PS3_TITLE", (std::string(ui::kProductName) + " - Demon's Souls").c_str());
#if DES_DEV
    if (!std::getenv("RSX_TITLE_STATS")) ps3_setenv("RSX_TITLE_STATS", "1");
#else
    if (!std::getenv("RSX_TITLE_STATS")) ps3_setenv("RSX_TITLE_STATS", "0");
#endif
}

// Setup alone: each pass of the window's thread presents, so V-sync paces it; the last build's pipeline library stays
// shut (its threads would compete with the compile); and the title bar has the program's name (no PARAM.SFO is read;
// the game's own window has the game's title from it).
void setup_only_env() {
    ps3_setenv("RSX_VSYNC", "1");
    ps3_setenv("PS3_PSO_LIBRARY", "0");
    if (!env_on("PS3_TITLE")) ps3_setenv("PS3_TITLE", ui::kProductName);
    // No game runs in this process, so none of the backend's vertex-program buffers: 1.2 GB more for the compile
    // beside the screens (docs/53 section 16). Play starts the game in a new process, with the environment this one
    // started with.
    if (!std::getenv("RSX_VP_BUFFERS")) ps3_setenv("RSX_VP_BUFFERS", "0");
}

// The crash dialog's process, on top of setup_only_env: no mark of its renderer's start (RSX_STATE_DIR: a start of
// the dialog's that never finished is not the game's), and crash_dialog.hpp's DES_CRASH_DIALOG_SHOT=<file.bmp> as a
// DES_UI_SHOT, at frame 40 (DES_CRASH_DIALOG_SHOT_FRAME=<n>: at frame n).
void crash_dialog_env() {
    ps3_setenv("RSX_STATE_DIR", "");
    if (const char* shot = std::getenv("DES_CRASH_DIALOG_SHOT"); shot && *shot) {
        const char* at = std::getenv("DES_CRASH_DIALOG_SHOT_FRAME");
        sShots.push_back({shot, at && *at ? std::strtoull(at, nullptr, 10) : 40});
    }
}

// The folder whose gamedata holds the saves (report::saves_pick, docs/164): the one data folder in a new install, the
// program's folder in a portable one or where an earlier version's saves are. A test harness run, or one with a save
// root of its own (PS3_SAVEDATA_ROOT, PS3_HDD0_ROOT), keeps the program's folder, as before the one data folder.
std::filesystem::path saves_home() {
    const std::filesystem::path exe = ui::report::program_dir();
    if (ui::settings::harness_run() || std::getenv("PS3_SAVEDATA_ROOT") || std::getenv("PS3_HDD0_ROOT")) return exe;
    const ui::setup::Pick pick = ui::report::saves_pick();
    if (pick.dir.empty()) return exe;
    std::error_code ec;
    std::filesystem::create_directories(pick.dir, ec);
    if (!std::filesystem::is_directory(pick.dir, ec)) {
        std::fprintf(stderr, "[setup] launch: cannot make %s, so the saves stay in the game's folder\n",
                     ui::path_utf8(pick.dir).c_str());
        return exe;
    }
    std::fprintf(stderr, "[setup] launch: the saves are in %s (%s)\n", ui::path_utf8(pick.dir / "gamedata").c_str(),
                 ui::setup::source_words(pick.source));
    return pick.dir;
}

// A player's start keeps the saves in one place, whatever folder the program is started from. They are the PS3 file
// system's gamedata/dev_hdd0 under the working folder (cellFs.c, cellSaveData.c; co-op's own saves and the trophies
// too), so a shortcut's "Start in", or a start from a terminal in another folder, would read and write saves there.
// So the game works in saves_home (docs/90 section 4, item 3; docs/164). Saves in the folder it was started in are
// named in the log, never moved. DES_KEEP_CWD=1 (a test run with its own copy of a save in its own folder) leaves the
// working folder as it is.
void work_in_saves_folder() {
    if (env_on("DES_KEEP_CWD")) return;
    const std::filesystem::path home = saves_home();
    std::error_code ec;
    const std::filesystem::path cwd = std::filesystem::current_path(ec);
    if (home.empty() || ec || std::filesystem::equivalent(cwd, home, ec)) return;
    std::filesystem::directory_iterator user(cwd / "gamedata" / "dev_hdd0" / "home", ec), end;
    for (; !ec && user != end; user.increment(ec)) {   // (the forms that throw would end the start)
        std::error_code ec2;
        const auto saves = user->path() / "savedata";
        if (std::filesystem::is_directory(saves, ec2) && !std::filesystem::is_empty(saves, ec2))
            std::fprintf(stderr, "[setup] launch: %s has saves; this start uses the ones in %s\n",
                         saves.string().c_str(), (home / "gamedata").string().c_str());
    }
    std::filesystem::current_path(home, ec);
    if (ec) std::fprintf(stderr, "[setup] launch: cannot work in %s, so the saves are in %s\n", home.string().c_str(),
                         (cwd / "gamedata").string().c_str());
}

// The shader cache's folder (report::shader_cache_pick, docs/164) as PS3_SHADER_CACHE, for the game, setup's shader
// pass (`--shaders`, started by setup's engine with this process's environment) and the menus' own shaders: set before
// anything reads it, as each reads it once. Only a player's start: one given in the environment stays, and a test run
// or a start with a game's ELF keeps the runtime's default (shader_cache beside the program).
void use_shader_cache_folder() {
    if (std::getenv("PS3_SHADER_CACHE") || ui::settings::harness_run()) return;
    const ui::setup::Pick pick = ui::report::shader_cache_pick();
    if (pick.dir.empty()) return;
    ps3_setenv("PS3_SHADER_CACHE", ui::path_utf8(pick.dir).c_str());
    std::fprintf(stderr, "[setup] the shader cache is in %s (%s)\n", ui::path_utf8(pick.dir).c_str(),
                 ui::setup::source_words(pick.source));
}

// The game folder whose saves this start uses, noted in the player's data folder (setup_folder.hpp's game-folders.txt,
// docs/164 section 5), so that a later version unpacked into another folder can offer to copy these saves. Only a
// player's start whose saves are the program folder's own gamedata (work_in_saves_folder: a portable install, or one
// with an earlier version's saves there; a new install's are in the one data folder, which no unpacking leaves
// behind): not a test run with a save root or a working folder of its own, nor one that keeps no data folder. Nothing
// else is written; a failure is only logged.
void note_game_folder() {
    const std::filesystem::path data = ui::report::data_dir();
    if (data.empty() || std::getenv("PS3_SAVEDATA_ROOT") || std::getenv("PS3_HDD0_ROOT") || env_on("DES_KEEP_CWD"))
        return;
    std::error_code ec;
    const std::filesystem::path here = std::filesystem::current_path(ec);
    if (ec || !ui::setup::same_folder(here, ui::report::program_dir())) return;
    const std::time_t now = std::time(nullptr);
    char when[32] = "";
    if (const std::tm* t = std::gmtime(&now)) std::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", t);
    std::string why;
    if (ui::setup::remember_game_folder(data, here, when, why))
        std::fprintf(stderr, "[setup] launch: this game folder is noted in %s\n", ui::setup::kGameFoldersFile);
    else
        std::fprintf(stderr, "[setup] launch: this game folder is not noted (%s)\n", why.c_str());
}

// Mods whose patches change the program's code (docs/184 stage 5b): the game's module is one built with them, kept for
// each set of patches (program_mods.hpp). Asks the engine only when there are patch files (PS3_PATCHES: the mods' or
// one given by hand), with the mods applied first (the same step des_vram_choose does right after, which runs once).
// True when setup must open to build the set (sProgramModsRun). Sets PS3_GAME_MODULE and PS3_PATCHES_BUILT when it is
// built. Nothing changes without code patches, when the check fails (the runtime then refuses them, with a log line),
// when DES_PROGRAM_MODS=0, or when PS3_GAME_MODULE is given by hand.
bool program_mods_at_launch() {
    if (const char* off = std::getenv("DES_PROGRAM_MODS"); off && !std::strcmp(off, "0")) return false;
    if (std::getenv("PS3_GAME_MODULE")) return false;
    ui::settings::apply_mods_early();
    const char* given = std::getenv("PS3_PATCHES");
    if (!given || !*given) return false;
    std::vector<std::string> files;
    for (size_t from = 0; from <= std::strlen(given);) {
        const char* bar = std::strchr(given + from, '|');
        const size_t end = bar ? size_t(bar - given) : std::strlen(given);
        if (end > from) files.emplace_back(given + from, end - from);
        from = end + 1;
    }
    if (files.empty()) return false;
    const ui::program_mods::Result r = ui::program_mods::check(ui::setup::data_dir(), files);
    ui::mods::note_program_changes();
    if (!r.error.empty() || r.code == 0) return false;
    if (r.built) {
        // The runtime opens both with getenv + fopen (game_host.c, ppu_patch.cpp): the system code page, as the
        // module's own path below (launch.module.string()). A path that page can't hold starts without them.
        std::string module, list;
        try {
            module = r.module.string();
            list = r.list.string();
        } catch (const std::exception&) {
            std::fprintf(stderr, "[mods] set %s is built, but its path (%s) can't be given to the game: it starts "
                                 "without the mods' program changes\n", r.set.c_str(), ui::path_utf8(r.module).c_str());
            return false;
        }
        ps3_setenv("PS3_GAME_MODULE", module.c_str());
        ps3_setenv("PS3_PATCHES_BUILT", list.c_str());
        std::fprintf(stderr, "[mods] the game is built with the mods' program changes (set %s): %s\n", r.set.c_str(),
                     ui::path_utf8(r.module).c_str());
        return false;
    }
    // (a run nobody watches, a test's or a script's: no build window that waits for a click)
    if (ui::settings::unattended_run()) {
        std::fprintf(stderr, "[mods] set %s is not built, and this run is unattended: the game starts without the "
                             "mods' program changes\n", r.set.c_str());
        return false;
    }
    // (the build just ran for this set, and its module is still not there: no second build, the game starts as it was)
    if (const char* tried = std::getenv("DES_PROGRAM_MODS_BUILT"); tried && r.set == tried) {
        std::fprintf(stderr, "[mods] the build for set %s ran, but its module is not there: the game starts without "
                             "the mods' program changes\n", r.set.c_str());
        return false;
    }
    std::fprintf(stderr, "[mods] set %s is not built yet: setup opens to build it (%s)\n", r.set.c_str(),
                 ui::program_mods::minutes_text(r.low, r.high).c_str());
    sProgramModsRun = true;
    return true;
}

}  // namespace

extern "C" int des_ui_launch(int* argc, char*** argv) {
    if (const char* v = std::getenv("DES_UI"); v && !std::strcmp(v, "0")) return -1;
    // A player's start (no game's ELF given): the shader cache's folder first, for every process of the program (the
    // crash dialog's and setup's too), so that none of them makes one in another place.
    if (!elf_given(*argc, *argv)) use_shader_cache_folder();
    // The crash dialog's process: the window alone, before anything here touches the program's files.
    if (crash_dialog_process()) return -2;
    ui::updates::drop_old_program();
    // An update's swap cut short (updates.hpp): undone, then the program that is in place now starts.
    if (ui::updates::recover_swap() && ui::crash_report::start_again({}, false)) return 0;
    if (setup_only_open(std::getenv("DES_UI_OPEN"))) return -2;
    if (elf_given(*argc, *argv)) return -1;
    const ui::setup::Launch launch = ui::setup::launch_state();
    // A folder whose name this Windows cannot give the game (docs/126): said before setup builds anything in it.
    if (!ui::setup::folders_usable(
            {ui::report::program_dir(), ui::setup::data_dir(), ui::report::data_dir(), launch.game},
            ui::settings::unattended_run()))
        return 1;
    // A portable install whose folder cannot be written stops here (docs/164): it takes no other place.
    if (!ui::setup::portable_writable(ui::settings::unattended_run())) return 1;
    if (launch.state != ui::setup::State::Ready) {
        std::fprintf(stderr, "[setup] launch: the game is not set up yet, setup opens\n");
        return -2;
    }
    work_in_saves_folder();
    note_game_folder();
    // Saves the start screen's offer asked to copy (save_offer.hpp), before this game boots and reads them.
    ui::saves::copy_at_launch();
    // Mods that change the program's code: their set's module in place of the game's, or setup opens to build it.
    if (program_mods_at_launch()) return -2;
    // What setup found of the disc copy, and whether the player went on anyway (tools/setup/des_setup/disc.py): a copy
    // that lacks files the game reads crashes later, far from the cause (issue #418).
    {
        std::vector<std::string> files;
        std::fprintf(stderr, "[setup] disc copy: %s\n", ui::setup::disc_summary(&files).c_str());
        for (const std::string& f : files) std::fprintf(stderr, "[setup]   %s\n", f.c_str());
    }
    // The game setup built (docs/88 section 7): its module, the game's folder and its EBOOT.elf as main's ELF.
    if (!std::getenv("PS3_GAME_MODULE")) ps3_setenv("PS3_GAME_MODULE", launch.module.string().c_str());
    ps3_setenv("PS3_VFS_ROOT", launch.game.string().c_str());
    // A disc with an update (the Japanese and Asian discs' 1.04): the game reads the update's files in place of the disc's.
    if (!launch.update.empty() && !std::getenv("PS3_VFS_UPDATE")) ps3_setenv("PS3_VFS_UPDATE", launch.update.string().c_str());
    // The game's folder is only read (docs/90 section 4): its .sdat files are opened as the decrypted copies setup
    // staged, and the runtime's own decryption, if a file has no copy, and the game's HDD cache (/dev_hdd1) go to
    // setup's data folder.
    if (const auto& data = ui::setup::data_dir(); !data.empty()) {
        if (!std::getenv("PS3_EDAT_PLAIN")) ps3_setenv("PS3_EDAT_PLAIN", (data / "inputs").string().c_str());
        if (!std::getenv("PS3_EDAT_CACHE")) ps3_setenv("PS3_EDAT_CACHE", (data / "edat").string().c_str());
        if (!std::getenv("PS3_HDD1_ROOT")) {
            std::error_code ec;
            std::filesystem::create_directories(data / "hdd1", ec);
            ps3_setenv("PS3_HDD1_ROOT", (data / "hdd1").string().c_str());
        }
    }
    static std::string eboot;
    static std::vector<char*> args;
    eboot = launch.eboot.string();
    args.assign(*argv, *argv + *argc);
    args.insert(args.begin() + 1, eboot.data());
    args.push_back(nullptr);
    *argc += 1;
    *argv = args.data();
    std::fprintf(stderr, "[setup] launch: the game setup built, %s\n", eboot.c_str());
    return -1;
}

extern "C" void des_ui_setup_only_init(void) {
    sSetupOnly = true;
    des_ui_early_init();
}

extern "C" void des_ui_early_init(void) {
    std::fprintf(stderr, "[des] DemonsSoulsRecomp %s, ps3recomp %s, game dump %.12s\n", ui::kVersion,
                 ui::kPs3recompVersion, *ui::kDumpSha256 ? ui::kDumpSha256 : "unknown");
    ui::crash_report::install();  // (with DES_UI=0 too; nothing in a test run)
    if (const char* v = std::getenv("DES_UI"); v && !std::strcmp(v, "0")) {
        return;
    }
    ui::settings::load_and_apply_env();
    if (sSetupOnly) setup_only_env();
    sCrashDialog = sSetupOnly && crash_dialog_process();
    if (sCrashDialog) crash_dialog_env();
    window_title_env();
    if (!sSetupOnly && ui::settings::net_custom_held()) sCustomServerNotice.store(true);
    // A gameplay mod (settings.cpp's apply_network left the network knobs unset): the network also stays off when
    // something sets them later, the environment's or the debug console's included. Not in seamless co-op, which
    // mods don't keep off (settings.cpp's apply_seamless): its game goes only between the friends' games.
    if (!sSetupOnly && ui::mods::gameplay_in_use() && des::seamless::mode() == des::seamless::Mode::Off) {
        ps3_net_lock_offline();
        if (ui::settings::net_mods_held()) sModsNotice.store(true);
    }
    if (!sCrashDialog) parse_debug_knobs();  // (the dialog's are crash_dialog_env's: these are the game's)
    sOpenPending = sSetupOnly || env_on("DES_UI_OPEN");
    sChordMask = ui::input::chord_mask(ui::settings::get_int("pad_menu_chord"));
    sChordPadMask = chord_pad_mask(sChordMask);
    sChordOwn = ui::input::chord_on_own_buttons();

    sStartScreen = !sSetupOnly && (env_on("DES_UI_START") || (ui::settings::get_int("show_start_screen") != 0 &&
                                                              !env_on("DES_SKIP_UI") && !ui::settings::scripted_run()));
    sStartUp.store(sStartScreen);
    ui::mouse::set_ui_open(sStartScreen);  // (until the first frame pushes it)

    sCloseAsks = !sSetupOnly && !ui::settings::unattended_run();  // (setup alone: nothing to lose, it carries on next time)
    ui::app().quit = [] {
        sQuitConfirmed.store(true);
        rsx_d3d12_post_message(WM_CLOSE, 0, 0);
    };
    ui::app().report_issue = [] { sReportCountdown = 4; };  // (the render thread: the menu's callbacks run in frame)

    static const rsx_d3d12_overlay kOverlay = {nullptr, wndproc, frame, [](void*) { ui::host::release_buffers(); }};
    rsx_d3d12_set_overlay(&kOverlay);
#if defined(PS3RECOMP_RSX_HAL)
    sOnCore = on_core();
    if (sOnCore) {
        static const rsx_out_overlay_gpu kOverlayGpu = {nullptr, frame_gpu};
        rsx_out_set_overlay_gpu(&kOverlayGpu);
    }
#endif
    static const CellOskDialogHost kOsk = {osk_open, osk_close};
    cellOskDialog_set_host(&kOsk);
    sOskHost.store(!sSetupOnly);
    if (sSetupOnly) return;  // (no game: no trophies, and no frames to watch)
    ui::trophies::install();
    ui::button_icons::start();  // (the button icons in the game's prompts: button_icons.hpp)
    ui::discord::start();  // (the Discord status: discord_presence.hpp)
    std::thread(watch_thread).detach();
}

// The crash dialog: a small window in the menu's style (RmlUi) that tells the player the game crashed and offers to
// restart it or report the problem. Runs in a second process started by crash_report.cpp (crash_report_posix.cpp off
// Windows), so it needs nothing from the crashed one. Adapted for Demon's Souls from FFCCEOT-Recomp's
// crash_dialog.hpp: drawn with the same host as the in-game menu. On Windows show() gives it a window, a D3D12 device
// and a swap chain of its own (crash_dialog.cpp); off Windows the second process is setup's window-only start, which
// draws push_window() (crash_dialog_window.cpp) as it draws setup's screens.
#pragma once

#include <functional>
#include <string>

namespace ui {
class Modal;
}

namespace ui::crash_dialog {

struct Content {
    std::string what;     // "access violation writing 0000000000000000", or for a hang "no new frame for 14 s"
    std::string details;  // the top of the stack, or for a hang the guest threads
    bool hang = false;    // the game is not responding (still running), not crashed
    bool lost = false;    // the game lost its graphics device (still running, drawing nothing)
    std::string limit;    // a limit a mod reached before it, as the player was told (mods_limits.hpp), or ""
};

struct Actions {
    // Makes the report and opens the issue form; the text to show the player afterwards (what was done and what to attach).
    std::function<std::string()> report;
    // Starts the game again (once the crashed process has ended).
    std::function<void()> restart;
    // A hang's "Close the game": ends the game's process.
    std::function<void()> close_game;
};

// Shows the dialog until it is closed. False if it could not be shown.
//
// Test knobs (from the crashed game's environment): DES_CRASH_DIALOG_REPORT=1 makes the report by itself, past the
// first report's question (report_ack.hpp), and =ask presses "Report on GitHub" as the player does, question first;
// DES_CRASH_DIALOG_DETAILS=1 presses "Show details" by itself, DES_CRASH_DIALOG_SHOT=<file.bmp> writes the dialog's
// picture at frame 40 (DES_CRASH_DIALOG_SHOT_FRAME=<n>: at frame n), DES_CRASH_DIALOG_EXIT_MS=<ms> closes it after
// that long.
bool show(const Content& content, const Actions& actions);

// The dialog's window over whatever shows (show's, the window-only start's off Windows, and ui_render_compare's): the
// crash's, the hang's or the lost device's, its focus on Report on GitHub. `closed` when it closes the dialog; content
// and actions must outlive it.
void push_window(const Content& content, const Actions& actions, std::function<void()> closed);
// Show details (the stack, or a hang's threads) over `modal`, the dialog's window, as its button does.
void show_details(const Content& content, Modal& modal);

}  // namespace ui::crash_dialog

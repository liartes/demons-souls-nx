// Written for Demon's Souls. The mods folder as the Mods screens show it (mods_window.cpp for Alpha UI, mods_page.cpp
// for a look that draws the F1 menu's screens as its pages): the mods as read, in their order, and what turning one
// on or off, moving it or fixing it does. Every change goes to the mods folder's order file at once (mods.hpp).
// Under them, the mod profile's plugins (docs/143 section 8): a plugin is a program, so it loads only once the
// player allowed that file, from a question that says what that means (ask_plugin).
#pragma once

#include "mods.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace ui {

struct ModsState {
    ModsState();
    ~ModsState();   // (ends setup's run, if one is going)
    ModsState(const ModsState&) = delete;
    ModsState& operator=(const ModsState&) = delete;

    std::filesystem::path dir;           // the mods folder; empty when this run keeps no data folder
    std::vector<mods::Mod> all;          // as read, in its order (the order file's), on or off
    std::vector<mods::Overlap> overlaps;  // among the mods that are on
    std::vector<mods::Plugin> plugins;   // the mod profile's plugins that are on ([[natives]]), as they are now
    unsigned generation = 1;             // moves with every change the screens show
    bool lookAgain = false;              // read the folder again (the screen's update, not inside a press)

    // The mods were given when the game started (a test run): they can't be changed here.
    static bool fixed();
    // The note a fixed list shows: why (a mod profile, or the game's start).
    static std::string fixed_note();
    // Whether the list, as a Mods screen last left it this session, differs from what this session runs with (the
    // F1 menu's closing asks about a restart then: menu_pages.hpp's waiting_for_restart). *on: the mods on in it, in
    // their order, "|" between them. False when no Mods screen has read the list yet, or the mods are fixed.
    static bool waiting(std::string* on);
    // Whether this session runs with the mod of that name.
    static bool in_use(const std::string& name);
    // A plugin was allowed, or no longer is, since this state read the list (a question's answer comes after the
    // press, so the screens read the list again in their update). Once a change.
    bool consent_changed();

    void load();
    // The order file, as `all` says now; a note over the game when it can't be written (false then).
    bool save();
    // The order file differs from the one this list was read from or last wrote (a mod manager changed it since).
    bool changed_outside() const;
    void refresh_overlaps();

    std::size_t usable() const;
    std::size_t on() const;
    // The usable mod next to all[i], above (step -1) or below (+1); all.size() when there is none.
    std::size_t neighbour(std::size_t i, int step) const;
    // What the list says differs from what this session runs with (which mods, or their order): a restart applies it.
    bool restart_needed() const;
    // all[i] is on, and this session doesn't run with it, or the other way round.
    bool pending(std::size_t i) const;
    // plugins[j] is allowed and this session didn't load it, or the other way round.
    bool plugin_pending(std::size_t j) const;
    // A plugin is pending: a restart applies it (also while the mods are fixed: plugins come only with a profile).
    bool plugins_restart_needed() const;
    // Restart now shows: the list or a plugin differs from what this session runs with.
    bool restart_shown() const;

    // all[i] moves past the next usable mod above (-1) or below (+1): where it went, or all.size() when it can't (the
    // mods are fixed, it is at that end already, the order file can't be written: the list stays as it was). Saves.
    // When another program changed the order file since the list was read, nothing moves: the list is read again
    // (lookAgain) and a note says so, so that change isn't written over.
    std::size_t move(std::size_t i, int step);
    // all[i] on or off: whether it changed (not when the mods are fixed, nor when it couldn't be saved or the order
    // file changed outside, as move()). Saves.
    bool toggle(std::size_t i);
    // all[i]'s loose files put in place (Problem::NotInPlace): "" when done, else why not. The folder is read again
    // after (lookAgain), and a note over the game says how it went.
    // Or its changed program turned into a patch file by setup (Problem::Program: `eboot-mods`, up to two minutes,
    // longer than a press can wait): "" once the run has started, else why not (setup runs for one mod at a time).
    // The screens' update() ends it (update_program): the note and lookAgain come then.
    std::string fix(std::size_t i);
    // The screens' update, once a frame: reads what setup said of a program being read, and ends the run.
    void update_program();
    // setup is reading the changed program of the mod of that name (the screens show it busy).
    bool reading(const std::string& name) const;
    // plugins[j] selected: the question that allows it (it says what a plugin can do; allowing is the answer that
    // says "I understand"), or the one that stops allowing it. The allowed list changes after the answer.
    void ask_plugin(std::size_t j);

    // "3 of 4 mods on", "No mods yet"...
    std::string summary_line() const;
    // What all[i]'s note says when another mod on gives some of its files ("" when none does).
    std::string covered_by(std::size_t i) const;
    // plugins[j]'s line in the list, and its whole note (the page's summary, the window's card).
    std::string plugin_line(std::size_t j) const;
    std::string plugin_note(std::size_t j) const;

private:
    struct Reading;   // setup's run on one mod's program (mods_state.cpp)
    std::unique_ptr<Reading> mReading;
    unsigned mConsentSeen = 0;
    std::vector<mods::Entry> mOrderSeen;   // the order file as this list read or last wrote it
    bool mOrderFound = false;              // (there was one)
    bool keep_outside_change();
};

// What the Mods screens tell a player new to mods, in "Good to know". Moving a mod names the buttons of the device the
// menus show (input::menu_device): L1 and R1, LB and RB, or Page Up and Page Down.
std::vector<std::string> mods_good_to_know();

// A gameplay mod's words on the Mods screens. It keeps online play off, not seamless co-op (settings.cpp's
// apply_seamless plays with any mod), so in co-op the summary's note asks for the same mods in the party instead.
std::string mods_gameplay_line(const mods::Mod& m);  // its line in the list (a mod with patch files says so)
// The summary's note while one is on, "" with none. *offline: it keeps this session offline (else co-op is on).
std::string mods_gameplay_note(bool* offline);

}  // namespace ui

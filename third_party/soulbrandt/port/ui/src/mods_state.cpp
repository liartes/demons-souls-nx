// Written for Demon's Souls. The mods folder as the Mods screens show it (mods_state.hpp).
#include "mods_state.hpp"

#include "../../des_seamless.h"

#include "input.hpp"
#include "mods_merge.hpp"
#include "program_mods.hpp"
#include "prompts.hpp"
#include "question.hpp"
#include "report.hpp"
#include "settings.hpp"
#include "setup_engine.hpp"
#include "sound.hpp"
#include "ui.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <system_error>
#include <utility>

namespace ui {
namespace {

// The mods on as a Mods screen last left the list (ModsState::waiting), once one has read it. The UI thread's only.
std::vector<std::string> sListedOn;
bool sListed = false;
// The plugins allowed, or no longer, since this session loaded them (by file name), as the screens last read them; and
// a count of the questions' answers that changed the allowed list (ModsState::consent_changed).
std::vector<std::string> sPluginsWaiting;
unsigned sConsentChanges = 0;

// (One the loader tried and couldn't load waits for nothing: a restart loads the same file the same way, and a changed
// file asks again.)
bool plugin_waits(const mods::Plugin& p) {
    const bool tried = p.loaded || !p.notLoaded.empty();
    return p.there && (p.consent == mods::Consent::Allowed ? !tried : p.loaded);
}

void note_plugins_waiting(const std::vector<mods::Plugin>& plugins) {
    sPluginsWaiting.clear();
    for (const mods::Plugin& p : plugins)
        if (plugin_waits(p)) sPluginsWaiting.push_back(p.name);
}

// What a plugin can do, said before the player allows it (docs/143 section 8).
std::string plugin_warning(const mods::Plugin& p) {
    return p.name + " is a plugin: a program that runs inside the game with the same rights as you. It can read, "
           "change or delete your files and do anything else a program can. Allow it only if you trust the people "
           "who made it and you got it from them. Online play is off while it's on (seamless co-op still works). It "
           "loads the next time the game starts.";
}

}  // namespace

std::vector<std::string> mods_good_to_know() {
    // (the keyboard's: Page Up and Page Down move a mod on both screens; Q and E only on a look's page)
    const prompts::Device device = input::menu_device();
    const std::string buttons = device == prompts::Device::Keyboard
                                    ? "Page Up and Page Down"
                                    : std::string(input::menu_glyph(device, prompts::Key::PrevTab).text) + " and " +
                                          std::string(input::menu_glyph(device, prompts::Key::NextTab).text);
    return {
        "Mods are made by players. Back up your save before you try one.",
        "Mods that only change how the game looks or sounds keep online play. Any other mod keeps you offline while "
        "it's on. Seamless co-op works with any mod, when everyone in the party has the same ones.",
        "When two mods change the same thing, the one higher in the list wins. To move a mod, use the arrows on its "
        "card, or " + buttons + ".",
        "Mods made for the PS3 game or for RPCS3 work when they replace the game's files. With mods on, the game has "
        "more memory than on a PS3, so larger texture mods fit. Very large ones can still run out.",
    };
}

std::string mods_gameplay_line(const mods::Mod& m) {
    if (m.program) {   // (docs/184 stage 5b: a patch of it changes the program's code)
        const program_mods::Result& p = program_mods::last();
        if (p.built)
            return "Changes the game's program: the game is built with it. Online play is off while it's on "
                   "(seamless co-op still works).";
        return "Changes the game's program: the game is built again with it at the next start (" +
               program_mods::minutes_text(p.low, p.high) + ", once). Online play is off while it's on (seamless co-op "
               "still works).";
    }
    if (!m.patches.empty())   // (docs/143 section 4c: which of them apply is known only once the game starts)
        return "Has patches for the game's program. Online play is off while it's on (seamless co-op still works).";
    return "Changes how the game plays. Online play is off while it's on (seamless co-op still works).";
}

std::string mods_gameplay_note(bool* offline) {
    if (!mods::gameplay_in_use()) return {};
    const bool coop = des::seamless::mode() != des::seamless::Mode::Off;
    if (offline) *offline = !coop;
    if (coop)
        return "Seamless co-op with a mod that changes how the game plays (" + mods::gameplay_names() +
               "): everyone in the party should have the same mods.";
    return "Playing offline: a mod that changes how the game plays is on (" + mods::gameplay_names() +
           "). Seamless co-op still works.";
}

// Setup's `eboot-mods` on one mod's folder (docs/184 stage 5d), run beside the screens: update_program reads it. Setup
// writes the reason beside the mod's file too (mods::kEbootProblem), which the list then shows.
struct ModsState::Reading {
    setup::Engine engine;
    setup::Status status;
    std::string name;   // the mod's folder name
    std::chrono::steady_clock::time_point until = std::chrono::steady_clock::now() + std::chrono::minutes(2);
};

ModsState::ModsState() = default;

// (a run that is going stops with the state: the screen is gone, and so is its answer)
ModsState::~ModsState() {
    if (mReading) mReading->engine.stop();
}

bool ModsState::fixed() {
    return settings::pinned("DES_MODS") || mods::from_environment() || !mods::profile_in_use().empty();
}

std::string ModsState::fixed_note() {
    if (const std::filesystem::path& p = mods::profile_in_use(); !p.empty() && !settings::pinned("DES_MODS") &&
                                                                   !mods::from_environment()) {
        std::error_code ec;
        const bool inFolder = std::filesystem::equivalent(p.parent_path(), mods::folder(report::data_dir()), ec);
        return "These mods and their order come from the mod profile " +
               mods::utf8(p.filename()) + (inFolder ? " in the mods folder" : " (DES_MODS_PROFILE)") +
               ", so they can't be changed here. Change the profile, or remove it to use this list.";
    }
    return "This run's mods were set when the game started, so they can't be changed here.";
}

bool ModsState::waiting(std::string* on) {
    bool mods = sListed && !fixed();
    if (mods) {
        std::vector<std::string> used;
        for (const mods::Mod& m : mods::in_use()) used.push_back(m.name);
        mods = sListedOn != used;
    }
    if (!mods && sPluginsWaiting.empty()) return false;
    if (on) {   // (the F1 menu's key for "Later": the list, and the plugins that wait)
        *on = mods ? mods::join(sListedOn, "|") : std::string();
        if (!sPluginsWaiting.empty()) *on += ";plugins=" + mods::join(sPluginsWaiting, "|");
    }
    return true;
}

bool ModsState::consent_changed() {
    if (mConsentSeen == sConsentChanges) return false;
    mConsentSeen = sConsentChanges;
    return true;
}

bool ModsState::in_use(const std::string& name) {
    const auto& used = mods::in_use();
    return std::any_of(used.begin(), used.end(), [&](const mods::Mod& m) { return m.name == name; });
}

// A toast's text with a mod's name or a path in it: as RML (overlay.cpp reads content that starts with '<' as RML,
// and anything else as plain text), so a name that starts with '<' is shown as it is.
static std::string toast_text(const std::string& s) {
    return "<toast-message-text>" + escape(s) + "</toast-message-text>";
}

void ModsState::load() {
    dir = mods::folder(report::data_dir());
    // (the order file as it is before the mods are read: a change made while they are read is seen, changed_outside)
    mOrderSeen = mods::read_order(dir, &mOrderFound);
    all = settings::pinned("DES_MODS") ? mods::scan(dir, settings::pinned_value("DES_MODS")) : mods::scan(dir);
    for (mods::Mod& m : all) mods::plan(m);  // (loose files: where the game's own files say they go)
    plugins = mods::plugins(report::data_dir());
    note_plugins_waiting(plugins);
    mConsentSeen = sConsentChanges;
    refresh_overlaps();
}

bool ModsState::save() {
    const std::vector<mods::Entry> order = mods::entries(all);
    if (mods::write_order(dir, order)) {
        mOrderSeen = order;
        mOrderFound = true;
        return true;
    }
    play_sound(kSoundWarning);
    push_toast({
        .type = "warning",
        .title = "Your change wasn't saved",
        .content = toast_text("The list is as it was: the mods folder can't be written to (" +
                          mods::utf8(dir / mods::kOrderFile) + ")."),
        .duration = std::chrono::seconds(8),
    });
    return false;
}

bool ModsState::changed_outside() const {
    bool found = false;
    const std::vector<mods::Entry> now = mods::read_order(dir, &found);
    const auto same = [](const mods::Entry& a, const mods::Entry& b) { return a.name == b.name && a.on == b.on; };
    return found != mOrderFound || now.size() != mOrderSeen.size() ||
           !std::equal(now.begin(), now.end(), mOrderSeen.begin(), same);
}

// The order file changed since the list was read (a mod manager, or the player in an editor): the change isn't made
// over it; the list is read again (lookAgain) and the player is told.
bool ModsState::keep_outside_change() {
    if (!changed_outside()) return false;
    lookAgain = true;
    play_sound(kSoundWarning);
    push_toast({
        .type = "warning",
        .title = "The list changed outside the game",
        .content = "Another program changed the mods folder's order file. The list now shows its change: make yours "
                   "again.",
        .duration = std::chrono::seconds(8),
    });
    return true;
}

void ModsState::refresh_overlaps() {
    std::vector<mods::Mod> on;
    for (const mods::Mod& m : all)
        if (m.usable() && m.enabled) on.push_back(m);
    overlaps = on.size() > 1 ? mods::overlaps(on) : std::vector<mods::Overlap>{};
    // Values two of them change in a file merged at the last start (mods_merge.cpp): the higher one's are used.
    if (on.size() > 1)
        for (const mods_merge::Pair& p : mods_merge::last_clashes()) {
            const auto is_on = [&](const std::string& name) {
                return std::any_of(on.begin(), on.end(), [&](const mods::Mod& m) { return m.name == name; });
            };
            const bool listed = std::any_of(overlaps.begin(), overlaps.end(),
                                            [&](const mods::Overlap& o) { return o.covered == p.lost; });
            if (is_on(p.lost) && is_on(p.kept) && !listed) overlaps.push_back({p.lost, p.kept, p.values});
        }
    generation++;
    sListedOn.clear();  // (every change comes here: what the F1 menu's closing compares)
    for (const mods::Mod& m : on) sListedOn.push_back(m.name);
    sListed = true;
}

std::size_t ModsState::usable() const {
    return std::count_if(all.begin(), all.end(), [](const mods::Mod& m) { return m.usable(); });
}

std::size_t ModsState::on() const {
    return std::count_if(all.begin(), all.end(), [](const mods::Mod& m) { return m.usable() && m.enabled; });
}

std::size_t ModsState::neighbour(std::size_t i, int step) const {
    for (long long j = (long long)i + step; j >= 0 && j < (long long)all.size(); j += step)
        if (all[(std::size_t)j].usable()) return (std::size_t)j;
    return all.size();
}

bool ModsState::restart_needed() const {
    if (mods::from_environment()) return false;
    std::vector<std::string> now, used;
    for (const mods::Mod& m : all)
        if (m.usable() && m.enabled) now.push_back(m.name);
    for (const mods::Mod& m : mods::in_use()) used.push_back(m.name);
    return now != used;
}

bool ModsState::pending(std::size_t i) const {
    return !mods::from_environment() && all[i].usable() && all[i].enabled != in_use(all[i].name);
}

bool ModsState::plugin_pending(std::size_t j) const {
    return j < plugins.size() && plugin_waits(plugins[j]);
}

bool ModsState::plugins_restart_needed() const {
    return std::any_of(plugins.begin(), plugins.end(), [](const mods::Plugin& p) { return plugin_waits(p); });
}

bool ModsState::restart_shown() const {
    return (!fixed() && restart_needed()) || plugins_restart_needed();
}

std::size_t ModsState::move(std::size_t i, int step) {
    if (i >= all.size() || !all[i].usable()) return all.size();
    const std::size_t to = neighbour(i, step);
    if (fixed() || to >= all.size() || keep_outside_change()) return all.size();
    std::swap(all[i], all[to]);
    if (!save()) {   // (the list as the file still has it)
        std::swap(all[i], all[to]);
        return all.size();
    }
    refresh_overlaps();
    return to;
}

bool ModsState::toggle(std::size_t i) {
    if (i >= all.size() || !all[i].usable() || fixed() || keep_outside_change()) return false;
    all[i].enabled = !all[i].enabled;
    if (!save()) {
        all[i].enabled = !all[i].enabled;
        return false;
    }
    refresh_overlaps();
    return true;
}

std::string ModsState::fix(std::size_t i) {
    if (i >= all.size() || !all[i].fixable()) return "it has no files to put in place";
    const mods::Mod& m = all[i];
    if (m.why == mods::Problem::Program) {
        if (mReading) {   // (setup runs for one mod at a time, and a press on the same one doesn't start it twice)
            const std::string err = reading(m.name) ? "setup is still reading it"
                                                    : "setup is reading the program of " + mReading->name;
            push_toast({.type = "warning", .title = "Mod not fixed", .content = toast_text(m.name + ": " + err + "."),
                        .duration = std::chrono::seconds(4)});
            return err;
        }
        auto run = std::make_unique<Reading>();
        run->name = m.name;
        std::string err;
        if (!run->engine.start_command({"eboot-mods", mods::utf8(m.folder), "--data", mods::utf8(setup::data_dir())}))
            err = run->engine.why().empty() ? std::string("setup could not start") : run->engine.why();
        if (!err.empty()) {
            push_toast({.type = "warning", .title = "Mod not fixed", .content = toast_text(m.name + ": " + err),
                        .duration = std::chrono::seconds(6)});
            return err;
        }
        mReading = std::move(run);
        generation++;   // (the card shows it busy)
        return {};
    }
    const std::string err = mods::place(m);
    push_toast({
        .type = err.empty() ? "" : "warning",
        .title = err.empty() ? "Mod fixed" : "Mod not fixed",
        .content = toast_text(err.empty() ? m.name + " is ready. Select it to turn it on."
                                      : m.name + ": " + err + ". Some of its files may have moved already."),
        .duration = std::chrono::seconds(6),
    });
    lookAgain = true;
    return err;
}

bool ModsState::reading(const std::string& name) const {
    return mReading && mReading->name == name;
}

void ModsState::update_program() {
    if (!mReading) return;
    Reading& run = *mReading;
    run.engine.poll(run.status);
    std::string err;
    if (run.status.finished()) {
        const setup::Status& status = run.status;
        std::fprintf(stderr, "[mods] %s: setup read its changed program: %s%s%s\n", run.name.c_str(),
                     status.result.c_str(), status.errorText.empty() ? "" : ": ", status.errorText.c_str());
        if (status.result != "ok")
            err = status.errorText.empty() ? std::string("setup couldn't read it") : status.errorText;
    } else if (std::chrono::steady_clock::now() > run.until) {
        run.engine.stop();
        err = "setup took more than two minutes";
    } else {
        return;
    }
    const std::string name = run.name;
    mReading.reset();
    push_toast({
        .type = err.empty() ? "" : "warning",
        .title = err.empty() ? "Mod fixed" : "Mod not fixed",
        .content = toast_text(err.empty() ? name + ": setup kept its program's changes as a patch file. Select it to turn "
                                               "it on."
                                      : name + ": " + err),
        .duration = std::chrono::seconds(6),
    });
    lookAgain = true;
}

void ModsState::ask_plugin(std::size_t j) {
    if (j >= plugins.size()) return;
    const mods::Plugin p = plugins[j];
    if (!p.there) {
        play_sound(kSoundWarning);
        return;
    }
    // (the answers run after the question has gone: they keep copies, not this state)
    const std::filesystem::path data = report::data_dir();
    const auto done = [](const std::string& err, const std::string& title, const std::string& content) {
        play_sound(err.empty() ? kSoundItemEnable : kSoundWarning);
        push_toast({
            .type = err.empty() ? "" : "warning",
            .title = err.empty() ? title : "The plugin list wasn't changed",
            .content = toast_text(err.empty() ? content : "It couldn't be saved: " + err + "."),   // (names, paths)
            .duration = std::chrono::seconds(6),
        });
        sConsentChanges++;
    };
    if (p.consent == mods::Consent::Allowed) {
        play_sound(kSoundWindowOpen);
        ask({
            .title = "Stop allowing this plugin?",
            .body = p.name + (p.loaded ? " is running now. It won't load the next time the game starts."
                                       : " won't load when the game starts.") +
                    " You can allow it again here.",
            .answers = {{"Stop allowing",
                            [data, p, done] {
                                done(mods::disallow_plugin(data, p), "Plugin no longer allowed",
                                     p.name + (p.loaded ? " goes after a restart." : " won't load."));
                            }},
                {"Keep it", {}}},
            .safe = 1,
        });
        return;
    }
    play_sound(kSoundWarning);
    ask({
        .title = p.consent == mods::Consent::Changed ? "This plugin changed. Allow it again?" : "Allow this plugin?",
        .body = (p.consent == mods::Consent::Changed
                     ? std::string("It isn't the file you allowed: an update, or something else, changed it since. ")
                     : std::string()) +
                plugin_warning(p),
        .answers = {{"I trust it",   // (the acknowledgement: short, as the look's buttons are)
                        [data, p, done] {
                            done(mods::allow_plugin(data, p), "Plugin allowed",
                                 p.name + " loads the next time the game starts.");
                        }},
            {"Don't allow", {}}},
        .safe = 1,
        .danger = true,
    });
}

std::string ModsState::plugin_line(std::size_t j) const {
    if (j >= plugins.size()) return "";
    const mods::Plugin& p = plugins[j];
    if (!p.there) return "The file isn't there.";
    if (p.consent == mods::Consent::Allowed && !p.notLoaded.empty()) return "Allowed, but it didn't load: " + p.notLoaded + ".";
    if (p.consent == mods::Consent::Allowed)
        return p.loaded ? "Allowed and running. Online play is off while it's on." : "Allowed. It loads after a restart.";
    if (p.loaded) return "No longer allowed. It goes after a restart.";
    if (p.consent == mods::Consent::Changed) return "Changed since you allowed it. Select it to check it again.";
    return "A program that runs with your rights. Not allowed yet: select it to decide.";
}

std::string ModsState::plugin_note(std::size_t j) const {
    if (j >= plugins.size()) return "";
    const mods::Plugin& p = plugins[j];
    if (!p.there)   // (the path is in the log: a long one runs out of the summary's box)
        return "The mod profile lists this file, and it isn't there. Check its path in the profile.";
    if (p.consent == mods::Consent::Allowed && !p.notLoaded.empty())
        return "You allowed this file, but the game couldn't load it: " + p.notLoaded +
               ". Check that it's a plugin made for this game and for this PC. Select it to stop allowing it.";
    if (p.consent == mods::Consent::Allowed)
        return "You allowed this file. If it changes, the game asks again. Select it to stop allowing it.";
    return plugin_warning(p);
}

std::string ModsState::summary_line() const {
    const std::size_t u = usable(), n = on();
    if (all.empty()) return "No mods yet";
    if (u == 0) return "None of your mods can be used yet";
    if (n == 0) return "No mods on (" + std::to_string(u) + " in the list)";
    return std::to_string(n) + " of " + std::to_string(u) + (u == 1 ? " mod on" : " mods on");
}

std::string ModsState::covered_by(std::size_t i) const {
    if (i >= all.size()) return "";
    for (const mods::Overlap& o : overlaps)
        if (o.covered == all[i].name) return o.by;
    return "";
}

}  // namespace ui

// The Mods window (mods.hpp, docs/143). Laid out like the Trophies window (Dusklight's windows, CC0, by way of
// FFCCEOT-Recomp): one tab, a summary over one list. Everything is in that list, so Up and Down (or the mouse) reach
// it all: the buttons, a card per mod, the folders that need attention, then a few lines worth knowing. Pressing
// a mod's card (Cross, Enter or a click) turns it on or off; pressing a card whose files only need moving moves them.
// A card's arrows (or L1 and R1, Page Up and Page Down) move the mod up or down the list: the higher one wins when two
// change the same file. Both go to the mods folder's order file at once (mods.hpp). The mods folder is read when the
// window opens and on "Refresh the list". Under the mods, the mod profile's plugins: pressing one asks whether to
// allow it, or to stop (ModsState::ask_plugin). While the list or a plugin differs from what this session runs with,
// Restart now comes first among the buttons (menu_pages.hpp's restart_for_mods). Alpha UI's; the mods folder is kept in ModsState
// (mods_state.hpp), as for the DeS UI page (mods_page.cpp).
#include "mods_window.hpp"

#include "app.hpp"
#include "button.hpp"
#include "menu_pages.hpp"
#include "mods_limits.hpp"
#include "mods.hpp"
#include "mods_state.hpp"
#include "pane.hpp"
#include "report.hpp"
#include "settings.hpp"
#include "ui.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace ui {
namespace {

Rml::String quoted(const std::string& name) {
    return "\"" + escape(name) + "\"";
}

// A turned off mod that gives a map to a world only mods give (Mod::worlds): what happens to a character saved there,
// "" when nothing is to be said. The game starts such a character in the Nexus while the mod is off.
std::string world_off_note(const mods::Mod& m) {
    if (m.worlds.empty()) return "";
    const int now = mods_limits::current_world();
    if (now >= 0 && std::find(m.worlds.begin(), m.worlds.end(), now) == m.worlds.end())
        return "";   // (in play elsewhere)
    std::string names;
    for (int w : m.worlds) {
        if (!names.empty()) names += ", ";
        names += "m" + std::string(w < 10 ? "0" : "") + std::to_string(w);
    }
    std::string text;
    if (now >= 0) {
        text = "The character in play is in this mod's area (" + names + "). With the mod off, it starts in the Nexus.";
    } else {
        text = "A character saved in this mod's area (" + names + ") starts in the Nexus while the mod is off.";
    }
    static std::set<std::string> told;   // (once for each mod, not each frame)
    if (told.insert(m.name + "\n" + text).second)
        std::fprintf(stderr, "[mods] warning: %s: %s\n", m.name.c_str(), text.c_str());
    return text;
}

}  // namespace

struct ModsWindow::State : ModsState {
    std::vector<Component*> cards;  // the card that shows all[i] (build_tab), for the focus after a move
};

namespace {

// Whether `el`, or a parent of it up to the card, is a `tag` element.
bool within(Rml::Element* el, Rml::Element* card, const char* tag) {
    for (; el != nullptr && el != card; el = el->GetParentNode())
        if (el->GetTagName() == tag) return true;
    return false;
}

// One mod: arrows to move it, a check box, its name and what it changes, and On or Off. Pressing it turns it on or
// off; an arrow, L1 or R1 moves it. A folder that needs attention instead shows a warning sign, what is wrong and
// what to do; pressing it fixes loose files.
class ModCard : public FluentComponent<ModCard> {
public:
    ModCard(Rml::Element* parent, std::shared_ptr<ModsWindow::State> state, std::size_t index)
        : FluentComponent(append(parent, "mod-card")), mState(std::move(state)), mIndex(index) {
        if (mIndex < mState->cards.size()) mState->cards[mIndex] = this;
        render();
        on_nav_command([this](Rml::Event& event, NavCommand cmd) {
            if (cmd == NavCommand::Confirm) {
                Rml::Element* target = event.GetTargetElement();
                if (within(target, mRoot, "move-up")) return move(-1);
                if (within(target, mRoot, "move-down")) return move(1);
                return press();
            }
            if (cmd == NavCommand::Previous) return move(-1);
            if (cmd == NavCommand::Next) return move(1);
            return false;
        });
    }

    void update() override {
        if (mRendered != mState->generation) render();
        FluentComponent::update();
    }

private:
    const mods::Mod& mod() const { return mState->all[mIndex]; }

    // Up (step -1) or down (+1) past the next usable mod; the focus goes with it.
    bool move(int step) {
        if (!mod().usable()) return false;
        const std::size_t to = mState->move(mIndex, step);   // (every card shows its mod again)
        if (to >= mState->all.size()) {   // (fixed, or the top or the bottom of the list already)
            play_sound(kSoundWarning);
            return true;
        }
        play_sound(kSoundItemChange);
        if (to < mState->cards.size() && mState->cards[to] != nullptr) mState->cards[to]->focus();
        return true;
    }

    bool press() {
        const mods::Mod& m = mState->all[mIndex];
        if (m.usable()) {
            if (!mState->toggle(mIndex)) play_sound(kSoundWarning);
            else play_sound(m.enabled ? kSoundItemEnable : kSoundItemDisable);
            return true;
        }
        if (!m.fixable()) {
            play_sound(kSoundWarning);
            return true;
        }
        play_sound(mState->fix(mIndex).empty() ? kSoundItemEnable : kSoundWarning);
        return true;
    }

    void render() {
        mRendered = mState->generation;
        const mods::Mod& m = mod();
        std::string rml;
        if (m.usable()) {
            const bool on = m.enabled;
            const bool pending = mState->pending(mIndex);
            const bool fixed = ModsState::fixed();
            const bool top = mState->neighbour(mIndex, -1) >= mState->all.size();
            const bool bottom = mState->neighbour(mIndex, 1) >= mState->all.size();
            mRoot->SetClass("on", on);
            mRoot->SetClass("off", !on);
            mRoot->SetClass("fixed", fixed);
            rml = "<mod-move><move-up class=\"" + std::string(fixed || top ? "none" : "") +
                  "\"><icon class=\"mods-up\"/></move-up><move-down class=\"" +
                  std::string(fixed || bottom ? "none" : "") +
                  "\"><icon class=\"mods-down\"/></move-down></mod-move>"
                  "<mod-check><icon class=\"" + std::string(on ? "check-box" : "check-box-blank") +
                  "\"/></mod-check><mod-text><mod-name>" + escape(m.name) + "</mod-name>";
            if (m.kind == mods::Kind::Gameplay) {
                rml += "<mod-line class=\"gameplay\"><icon class=\"warning\"/>" + escape(mods_gameplay_line(m)) +
                       "</mod-line>";
            } else {
                rml += "<mod-line>Changes how the game looks or sounds.</mod-line>";
            }
            if (const std::string warn = mods::warning_note(m); !warn.empty())   // (it can still be turned on)
                rml += "<mod-line class=\"warn\"><icon class=\"warning\"/>" + escape(warn) + "</mod-line>";
            if (!on && pending) {   // (it was on at the start of this session)
                if (const std::string note = world_off_note(m); !note.empty())
                    rml += "<mod-line class=\"warn\"><icon class=\"warning\"/>" + escape(note) + "</mod-line>";
            }
            if (const std::string by = mState->covered_by(mIndex); !by.empty()) {
                rml += "<mod-line class=\"note\">Some of its changes are replaced by " + quoted(by) +
                       ", which is higher in the list. Move this mod up to use its own.</mod-line>";
            }
            if (const std::string note = mods::unused_note(m); !note.empty())
                rml += "<mod-line class=\"note\">" + escape(note) + "</mod-line>";
            rml += "</mod-text><mod-state><state-word>" + std::string(on ? "On" : "Off") + "</state-word>";
            if (pending) rml += "<state-note>after a restart</state-note>";
            rml += "</mod-state>";
        } else {
            const bool fixable = m.fixable(), busy = mState->reading(m.name);
            mRoot->SetClass("problem", true);
            mRoot->SetClass("fixable", fixable);
            rml = "<mod-check><icon class=\"" + std::string(fixable ? "warning" : "error") +
                  "\"/></mod-check><mod-text><mod-name>" + escape(m.name) + "</mod-name><mod-line>" +
                  escape(busy ? std::string("Reading the mod's program...") : m.problem) +
                  "</mod-line><mod-line class=\"todo\">" + escape(mods::problem_advice(m.why)) +
                  "</mod-line></mod-text><mod-state><state-word>" +
                  (busy ? Rml::String("Reading") : fixable ? Rml::String("Fix it") : escape(mods::problem_label(m.why))) +
                  "</state-word></mod-state>";
        }
        mRoot->SetInnerRML(rml);
    }

    std::shared_ptr<ModsWindow::State> mState;
    std::size_t mIndex;
    unsigned mRendered = 0;
};

// One of the mod profile's plugins: a check box that says whether the player allowed it, its file name, where it
// stands and what it can do, and Allowed or Not allowed. Pressing it asks (ModsState::ask_plugin).
class PluginCard : public FluentComponent<PluginCard> {
public:
    PluginCard(Rml::Element* parent, std::shared_ptr<ModsWindow::State> state, std::size_t index)
        : FluentComponent(append(parent, "mod-card")), mState(std::move(state)), mIndex(index) {
        mRoot->SetClass("plugin", true);
        render();
        on_nav_command([this](Rml::Event&, NavCommand cmd) {
            if (cmd != NavCommand::Confirm) return false;
            mState->ask_plugin(mIndex);
            return true;
        });
    }

    void update() override {
        if (mRendered != mState->generation) render();
        FluentComponent::update();
    }

private:
    void render() {
        mRendered = mState->generation;
        const mods::Plugin& p = mState->plugins[mIndex];
        const bool allowed = p.consent == mods::Consent::Allowed;
        mRoot->SetClass("on", p.there && allowed);
        mRoot->SetClass("off", p.there && !allowed);
        mRoot->SetClass("problem", !p.there);
        std::string rml = "<mod-check><icon class=\"" +
                          std::string(!p.there ? "error" : allowed ? "check-box" : "check-box-blank") +
                          "\"/></mod-check><mod-text><mod-name>" + escape(p.name) + "</mod-name>";
        if (p.there && !allowed)
            rml += "<mod-line class=\"gameplay\"><icon class=\"warning\"/>" + escape(mState->plugin_line(mIndex)) +
                   "</mod-line>";
        else
            rml += "<mod-line>" + escape(mState->plugin_line(mIndex)) + "</mod-line>";
        rml += "<mod-line class=\"note\">" + escape(mState->plugin_note(mIndex)) + "</mod-line></mod-text><mod-state>"
               "<state-word>" + std::string(!p.there ? "Not there" : allowed ? "Allowed" : "Not allowed") +
               "</state-word>";
        if (mState->plugin_pending(mIndex)) rml += "<state-note>after a restart</state-note>";
        mRoot->SetInnerRML(rml + "</mod-state>");
    }

    std::shared_ptr<ModsWindow::State> mState;
    std::size_t mIndex;
    unsigned mRendered = 0;
};

// Buttons side by side; Left and Right move between them (past one that is off: Restart now with nothing to restart
// for).
class ModsActions : public FluentComponent<ModsActions> {
public:
    explicit ModsActions(Rml::Element* parent) : FluentComponent(append(parent, "mods-actions")) {
        listen(Rml::EventId::Keydown, [this](Rml::Event& event) {
            const NavCommand cmd = map_nav_event(event);
            if (cmd != NavCommand::Left && cmd != NavCommand::Right) return;
            for (std::size_t i = 0; i < mChildren.size(); ++i) {
                if (!mChildren[i]->contains(event.GetTargetElement())) continue;
                const std::size_t to = cmd == NavCommand::Right ? i + 1 : i - 1;   // (wraps past 0: out of range)
                if (to < mChildren.size() && mChildren[to]->focus()) play_sound(kSoundItemFocus);
                event.StopPropagation();
                return;
            }
        });
    }

    Button& add(const Rml::String& text) { return add_child<Button>(text); }
};

}  // namespace

ModsWindow::ModsWindow()
    : Window(Props{.tabBar = true, .styleSheets = {"res/rml/mods.rcss"}}), mState(std::make_shared<State>()) {
    mState->load();
    add_tab("Mods", [this](Rml::Element* content) { build_tab(content); });
}

void ModsWindow::build_tab(Rml::Element* content) {
    mRestart = nullptr;  // (the last tab's went with it)
    mSummary = append(content, "mods-summary");

    auto& list = add_child<Pane>(content, Pane::Type::Uncontrolled);
    const auto state = mState;
    state->cards.assign(state->all.size(), nullptr);

    auto& actions = list.add_child<ModsActions>();
    mRestart = &actions.add("Restart now").on_pressed([] {
        play_sound(kSoundClick);
        menu::restart_for_mods();
    });
    mRestart->root()->SetClass("restart", true);
    render_summary();
    if (!state->dir.empty()) {
        actions.add("Open the mods folder").on_pressed([state] {
            play_sound(kSoundClick);
            std::error_code ec;
            std::filesystem::create_directories(state->dir, ec);
            report::open_local(state->dir);
        });
    }
    actions.add("Refresh the list").on_pressed([state] {
        play_sound(kSoundClick);
        state->lookAgain = true;
    });

    if (state->all.empty() && state->plugins.empty()) {
        list.add_rml(state->dir.empty()
                         ? Rml::String("<mods-empty><empty-title>No mods folder</empty-title>This run keeps no data "
                                       "folder, so it has no mods folder.</mods-empty>")
                         : "<mods-empty><empty-title>How to add a mod</empty-title>"
                           "<empty-step>1. Download a mod and unpack it if it is a .zip, .rar or .7z file.</empty-step>"
                           "<empty-step>2. Press \"Open the mods folder\" and put the mod there, in a folder of its "
                           "own.</empty-step>"
                           "<empty-step>3. Press \"Refresh the list\", turn the mod on, then press \"Restart now\"."
                           "</empty-step></mods-empty>");
    }

    const std::size_t usable = state->usable();
    if (usable > 0) list.add_section("Your mods");
    for (std::size_t i = 0; i < state->all.size(); ++i)
        if (state->all[i].usable()) list.add_child<ModCard>(state, i);
    if (usable < state->all.size()) list.add_section("Needs attention");
    for (std::size_t i = 0; i < state->all.size(); ++i)
        if (!state->all[i].usable()) list.add_child<ModCard>(state, i);
    if (!state->plugins.empty()) list.add_section("Plugins");
    for (std::size_t j = 0; j < state->plugins.size(); ++j) list.add_child<PluginCard>(state, j);

    Rml::String footer = "<mods-footer><footer-title>Good to know</footer-title>";
    for (const std::string& line : mods_good_to_know()) footer += "<footer-line>" + escape(line) + "</footer-line>";
    list.add_rml(footer + "</mods-footer>");
}

void ModsWindow::render_summary() {
    if (mSummary == nullptr) return;
    mSummaryShown = mState->generation;
    const State& s = *mState;
    Rml::String rml = "<summary-text><summary-line>" + s.summary_line() + "</summary-line>";
    if (ModsState::fixed()) {
        rml += "<summary-note class=\"info\"><icon class=\"mods-info\"/>" + escape(ModsState::fixed_note()) +
               "</summary-note>";
    }
    if (s.restart_shown()) {   // (a plugin allowed since the start, too, with the mods fixed)
        rml += "<summary-note class=\"warning\"><icon class=\"mods-restart\"/>Restart the game to use your changes."
               "</summary-note>";
    }
    bool offline = false;
    if (const std::string note = mods_gameplay_note(&offline); !note.empty()) {  // (offline, or in co-op: a note)
        rml += std::string("<summary-note class=\"") + (offline ? "offline" : "info") + "\"><icon class=\"" +
               (offline ? "mods-offline" : "mods-info") + "\"/>" + escape(note) + "</summary-note>";
    }
    rml += mods_limits::reached_rml();   // (a limit a mod reached this session)
    mReachedShown = mods_limits::reached().size();
    mMeterRml = mods_limits::meter_rml();
    rml += mMeterRml + "</summary-text>";
    mSummary->SetInnerRML(rml);
    if (mRestart) {  // (shown with the note; off, too, so Up, Down, Left and Right pass it)
        const bool restart = s.restart_shown();
        mRestart->set_disabled(!restart);
        mRestart->root()->SetClass("none", !restart);
    }
}

void ModsWindow::update() {
    mState->update_program();
    if (mState->lookAgain || mState->consent_changed()) {  // (read again here, not inside the press or the answer)
        mState->lookAgain = false;
        mState->load();
        refresh_active_tab();
    } else if (mSummaryShown != mState->generation) {
        render_summary();
    } else if (++mMeterTick % 30 == 0 && (mods_limits::meter_rml() != mMeterRml ||
                                          mods_limits::reached().size() != mReachedShown)) {
        render_summary();   // (the meter as the area fills; a limit reached while the window is open)
    }
    Window::update();
}

}  // namespace ui

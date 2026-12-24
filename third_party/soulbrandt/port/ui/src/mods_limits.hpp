// Written for Demon's Souls (docs/187 section 5). When a mod pushes the game past one of its limits, the player is
// told: a toast, and a line on the Mods screens until the game restarts, naming the mod with the largest share of the
// area (the most bytes of the files the mods served since the area began). And the memory meter: how close this area
// is to each limit the game measures (its heaps, video memory, the point lights), the closest first.
//
// The game side tells it: des_limits.cpp (des_ui_limit_reached, the first time each limit is reached with mods on),
// des_memstat.cpp (des_ui_mods_area, a new area; des_ui_mods_file_seen, each file a mod serves; des_memstat_meter,
// the heaps), all in des_ui.h and des_meter.h.
#pragma once

#include <string>
#include <vector>

namespace ui::mods_limits {

// The log line that holds the player's sentence when a limit is reached; the crash dialog shows the last one from the
// crashed game's log (crash_report_dialog.cpp).
inline constexpr const char kToldMark[] = "[limits] the player is told: ";

// A limit reached this session, with mods on.
struct Reached {
    std::string text;  // the player's sentence: the limit, what the game does then, and the mod (or "")
    std::string mod;   // the mod with the largest share of the area then, or the file's own mod ("" when none)
};
// Each limit reached this session, the first time each, oldest first.
std::vector<Reached> reached();

// The mod with the largest share of this area's files from mods (with those from before the first area, which stay
// loaded), "" while no mod served one.
std::string largest_share();

// The world of the area that began last (des_ui_mods_area), -1 before any area began this session.
int current_world();

// The memory meter, closest first: a limit's name, its most use in this area as a share of it (0 to 1), and the
// value as the player reads it ("62%", "140 of 512"). Empty while nothing is measured (no mods).
struct Meter {
    std::string name;
    double share = 0;
    std::string value;
};
std::vector<Meter> meter();
// The meter for a Mods screen's summary, "" while there is none: "Memory in this area", the closest four as bars, and
// one line for the rest. Its elements, the same in every look (how they look is the look's sheet):
//   mods-meter > meter-head, meter-row > meter-name, meter-gauge > menu-fill, meter-value; meter-rest
std::string meter_rml();
// Each limit reached this session as a summary note (summary-note.warning), "" with none.
std::string reached_rml();

// Toasts wait to be shown (it wakes the UI). Cheap, for the frame hook's sleep check.
bool pending();
// The waiting ones, into toasts (the UI is awake).
void drain();
// No UI to show them with: dropped from the toasts (reached() keeps them).
void discard();

// For the tests (ui_render_compare): a limit as if reached.
void add_for_tests(const std::string& text, const std::string& mod);

}  // namespace ui::mods_limits

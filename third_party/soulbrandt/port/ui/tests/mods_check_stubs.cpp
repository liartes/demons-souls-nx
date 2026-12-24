// Stand-ins for mods_check (tests/mods_check.cpp): what mods_state.cpp and mods_limits.cpp call in the UI and the game
// side, so the Mods screens' state and the memory meter run on their own. Toasts are kept (g_toasts) for the cases to
// read; the data folder (g_data_dir) and the meter's numbers (g_meter_*) are the cases' own.
#include "mods_check_stubs.hpp"

#include "../../des_meter.h"
#include "../../des_seamless.h"
#include "child_process.hpp"
#include "input.hpp"
#include "question.hpp"
#include "report.hpp"
#include "settings.hpp"
#include "setup_engine.hpp"
#include "setup_python.hpp"
#include "ui.hpp"

#include <cstdio>
#include <cstring>

std::vector<ui::Toast> g_toasts;
std::filesystem::path g_data_dir;
std::vector<DesMeterRow> g_meter_rows;
unsigned g_meter_lights_now = 0, g_meter_lights_most = 0, g_meter_lights_limit = 512;

namespace ui {
void push_toast(Toast toast) noexcept {
    g_toasts.push_back(std::move(toast));
}
void play_sound(Sound) noexcept {}
std::string escape(std::string_view s) noexcept {   // (ui.cpp's: RML's special characters)
    std::string out;
    for (const char c : s) {
        switch (c) {
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '&': out += "&amp;"; break;
        case '"': out += "&quot;"; break;
        default: out += c;
        }
    }
    return out;
}
bool ask(Question) {
    return false;
}
struct ChildProcess::Os {};   // (no process is started here)
ChildProcess::ChildProcess() = default;
ChildProcess::~ChildProcess() = default;
namespace input {
prompts::Device menu_device() {
    return prompts::Device::Keyboard;
}
prompts::Glyph menu_glyph(prompts::Device, prompts::Key) {
    return {};
}
}  // namespace input
namespace settings {
bool pinned(std::string_view) {
    return false;
}
std::string pinned_value(std::string_view) {
    return {};
}
}  // namespace settings
namespace report {
const std::filesystem::path& data_dir() {
    return g_data_dir;
}
}  // namespace report
namespace setup {
const std::filesystem::path& data_dir() {
    return g_data_dir;
}
PythonFetch::~PythonFetch() = default;
bool Engine::start_command(const std::vector<std::string>&) {
    mWhy = "no setup in this test";
    return false;
}
void Engine::poll(Status&) {}
void Engine::stop() {}
}  // namespace setup
}  // namespace ui

namespace des::seamless {
Mode mode() {
    return Mode::Off;
}
}  // namespace des::seamless

extern "C" unsigned des_memstat_meter(DesMeterRow* rows, unsigned n) {
    unsigned k = 0;
    for (; k < n && k < g_meter_rows.size(); k++) rows[k] = g_meter_rows[k];
    return k;
}
extern "C" void des_limits_lights(unsigned* now, unsigned* area_most, unsigned* limit) {
    if (now) *now = g_meter_lights_now;
    if (area_most) *area_most = g_meter_lights_most;
    if (limit) *limit = g_meter_lights_limit;
}

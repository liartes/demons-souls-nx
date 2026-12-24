// mods_check's stand-ins (mods_check_stubs.cpp): what the cases set and read.
#pragma once

#include "../../des_meter.h"
#include "ui.hpp"

#include <filesystem>
#include <vector>

extern std::vector<ui::Toast> g_toasts;      // the toasts pushed, oldest first
extern std::filesystem::path g_data_dir;     // report::data_dir() and setup::data_dir()
extern std::vector<DesMeterRow> g_meter_rows;   // des_memstat_meter's heaps (none: no mods)
extern unsigned g_meter_lights_now, g_meter_lights_most, g_meter_lights_limit;   // des_limits_lights

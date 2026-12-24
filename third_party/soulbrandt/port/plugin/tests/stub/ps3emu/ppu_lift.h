/* plugin_load_check's stand-in for ps3recomp's ppu_lift.h: only what des_plugins.cpp reads, the PS3 registers of a
 * game thread and the lift's function table row. The test runs no game. */
#pragma once
#include <cstdint>

typedef struct ppu_context {
    uint64_t gpr[32];
    double fpr[32];
} ppu_context;

typedef struct { uint64_t addr; void (*func)(ppu_context*); const char* name; } func_entry;

/* The Mods screens' memory meter and limit messages (docs/187 section 5): what the game side measures, for the UI
 * (port/ui/src/mods_limits.cpp). Plain C, for both sides. */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One of the game's heaps: its name (des_memstat.cpp's, docs/59's: "MAIN", "LOCAL"...), its size, its most use in
 * this area and its use now, in bytes. */
typedef struct DesMeterRow {
    char name[12];
    uint32_t size, peak, now;
} DesMeterRow;

/* des_memstat.cpp: the heaps a mod can fill, how many rows were written (0 while nothing reads them: no mods). */
unsigned des_memstat_meter(DesMeterRow* rows, unsigned n);

/* des_limits.cpp: the point lights in use now, the most in this area, and how many there can be: the game's 512, or
 * 1024 with mods (des_point_lights.cpp's second pool, when the heaps are at their mods sizes). */
void des_limits_lights(unsigned* now, unsigned* area_most, unsigned* limit);

#ifdef __cplusplus
}
#endif

/* Where the game's own data can be in its 4 GB (ps3recomp runtime/memory/vm.h's map; docs/187), for the port's
 * checks before it reads a guest pointer it found in the game's memory. */
#pragma once

#include <cstdint>

/* Main memory and the lv2 areas below 0x50000000 (the program, TLS, the mmapper, the port's heap at 0x21000000
 * (des_heap.cpp), libsre, the sys_memory window), and the window's second range (0x5A000000-0x80000000, with mods:
 * PS3_SYSMEM_HIGH_MB). Not the HLE heap and the audio buffers between them, nor RSX local memory or the stacks.
 * Addresses in the second range are fine to read when it is off: the flat VM commits any page on first touch. */
inline bool des_guest_data(uint32_t a)
{
    return (a >= 0x00010000u && a < 0x50000000u) || (a >= 0x5A000000u && a < 0x80000000u);
}

/* A word the game's objects can point at: its data (above) or the stack area (0xD0000000-0xDFFFFFFF), where lv2 puts
 * every thread's stack (the main thread's too with PS3_MAIN_STACK_LV2=1), 4-byte aligned. */
inline bool des_guest_word(uint32_t a)
{
    return (des_guest_data(a) || (a >= 0xD0000000u && a < 0xE0000000u)) && !(a & 3u);
}

/* ppu_icall_site.h -- an indirect call (bctrl) with a cache of its own at each lifted call site (desnx, 2026-12-10,
 * tools/ppu_locals.py, DESNX_PPU_ICALL_SITE). ps3_indirect_call goes through the module's thunk, tests the diagnostic
 * variables and looks the target up in the function table at every call (2.5 % of a core in the walking survey
 * e_piles_m1). Here each site keeps the table slot it found last: the same target is called at once.
 *
 *   - the slot pointer is one word, written whole (no torn pair between threads); the slot's address and function
 *     are read from the table, which keeps them once registered;
 *   - the runtime fills a site (ps3_indirect_call_site, nonzero) only while no diagnostic variable is set; a site is
 *     used only while ps3_env_gen is the one read before that fill, so a variable set later (the console's setenv
 *     bumps it) sends every site back through the runtime;
 *   - its own depth bound (2000; the runtime's is 4000), past which the call goes through the runtime;
 *   - the tail-call trampolines are left to the DRAIN_TRAMPOLINE after the site, as after ps3_indirect_call. */
#ifndef PS3EMU_PPU_ICALL_SITE_H
#define PS3EMU_PPU_ICALL_SITE_H
#include <stdint.h>
#include "ps3emu/ps3_knob.h"
extern "C" int ps3_indirect_call_site(ppu_context* ctx, const void** site);
typedef struct { uint32_t addr; void (*fn)(ppu_context*); } ps3_icall_slot;
inline unsigned g_icall_ok_gen = ~0u;
inline __thread int g_icall_site_depth = 0;
#define PS3_ICALL_SITE(ctx)                                                                               \
    do {                                                                                                  \
        static const ps3_icall_slot* _ps3_is;                                                             \
        const ps3_icall_slot* const _s = __atomic_load_n(&_ps3_is, __ATOMIC_RELAXED);                     \
        if (__builtin_expect(_s && _s->addr == (uint32_t)(ctx)->ctr && g_icall_ok_gen == ps3_env_gen &&   \
                             g_icall_site_depth < 2000, 1)) {                                             \
            g_icall_site_depth++;                                                                         \
            _s->fn(ctx);                                                                                  \
            g_icall_site_depth--;                                                                         \
        } else {                                                                                          \
            const unsigned _g = ps3_env_gen;                                                              \
            if (ps3_indirect_call_site((ctx), (const void**)&_ps3_is)) g_icall_ok_gen = _g;               \
        }                                                                                                 \
    } while (0)
#endif

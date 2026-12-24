/* More memory for mods (docs/143 section 4, docs/59): video memory, the game's memory window and its heaps.
 *
 * Video memory. The game keeps its textures, vertex and index buffers and render targets in one heap over the RSX's
 * local memory (LOCAL), and its size is a constant: 248 MB, 8 MB less than a PS3's 256 MB (func_0002F270 is
 * `lis r3,0x0F80`, read once at the start). Big texture mods fill it (issue #635: black shapes at the 1-1 boss with
 * six mods on). The runtime can give local memory more room (PS3_LOCAL_MB, ps3recomp's vm.h): it ends where the PPU
 * stacks start, so a bigger one starts lower. The game learns the base from cellGcmGetConfiguration, and
 * des_vram_heap gives its heap the new size less the same 8 MB. With mods it is 512 MB: the runtime commits only the
 * first 256 MB up front (the part the GPU write-back maps), and the rest as the game fills it, so the PC pays only for
 * what the mods use. Past 512 MB (DES_VRAM_MB, up to 1 GB, the most local memory can be): the graphics library's SPU
 * code (SPU image 0001) writes a fragment program's command (method 0x8E4) and the index array's (0x181C) with the
 * offset ANDed with 0x1FFFFFFF, so an offset past 512 MB wrapped into the first 512 MB and drew with whatever was
 * there. With 1 GB and the heap filled past 512 MB (des_memstat.cpp's DES_HEAP_FILL), the world drew wrong at 400 MB
 * taken and black at 600 (docs/185 7.4). scripts/build_spu.py's LIFT_PATCHES lifts those five masks as 0x3FFFFFFF
 * (docs/187 stage 2f): with 512 MB or less nothing changes. The PPU library's own writers of the same commands keep
 * 29 bits too (`clrlwi 3`), but the game doesn't use them.
 *
 * The game's memory window. The game asks the OS for 15 blocks at boot, its heaps among them, from ps3recomp's
 * sys_memory window: 256 MB from 0x40000000, as on a PS3. With mods it is 511 MB from 0x30100000 (PS3_SYSMEM_MB,
 * where RPCS3 puts these blocks too), so the heaps can be bigger, and a second range of 608 MB from 0x5A000000
 * (PS3_SYSMEM_HIGH_MB, ps3recomp's vm.h; docs/187 stage 2c) for a block that no longer fits below: the blocks go to
 * the first range while they fit, so a game with mods that fit there keeps its layout.
 *
 * The heaps. Every MemMan heap's size is a constant in its creator, three `lis` (docs/59 1.1): the size it takes
 * from the window (r3), its arena's (r5), and the range the memory manager records (r5). des_heap_size gives the
 * nine that hold game data a bigger size with mods on (kHeaps): MAIN, the graphics system's, Havok's, effects,
 * sound, Lua, menus, TEMP and DEBUG (2 to 8 MB). With mods they take about 491 MB of the window's first range,
 * where the game's blocks took 164: about three times the game's sizes, four to eight for the small ones (docs/187
 * stage 2b). The 2x every-world mod filled the first, smaller mods sizes 15-84%, so this is room for heavier models,
 * areas, effects and sounds, not a fix for one seen today. The file loader's heap then goes to the second range
 * (coreres_most).
 * Each size was run with the heap filled past its PS3 size first (des_memstat.cpp's DES_HEAP_FILL): the game's heap
 * code has no limit of its own below them.
 *
 * The file loader's heap. CORERES (12.25 MB, func_0003B3B8) holds each file while it loads, the whole file at once
 * (docs/59 1.5). A mod's texture file four times the size of the disc's doesn't fit, and the loader waits for room
 * forever: the loading screen never ends. des_coreres_size gives its three sizes one bigger size. It must hold the
 * largest file unpacked, plus a little (measured: a 35.3 MB file loads with 40 MB, not with 32), so with mods it is
 * 64 MB, or the mods' largest file (mods.cpp) plus 8 MB when that is more. It takes what the window's first range
 * has left after the other blocks, or the whole second range when it needs more: up to 608 MB.
 *
 * The sound engine's limits. Its settings are text inside the program (US 0x016DB448; the disc's
 * magicorchestra2.ini is never opened): 400 cues, 30 bank sets and 400 emitters at once. With mods they are doubled,
 * one digit each in place (des_mods_sound_init), for mods with more and longer sounds. The sound heap (MO) grows with
 * the other heaps; doubling them measured 0.08 MB more of it (docs/185 8.3). Only when the heaps grow: with the
 * game's 4 MB sound heap (DES_MODS_HEAPS=0, or no room for more), the game's limits stay.
 *
 * When: with any mod on (PS3_VFS_MODS, mods.cpp), all of it. Without mods, a PS3's sizes, so the original layout
 * stays everyone else's.
 *
 * Knobs:
 *   DES_VRAM_MB=<256-1024>      video memory of that size, with or without mods (256 keeps a PS3's, for comparisons)
 *   DES_SYSMEM_MB=<256-511>     the game's memory window of that size, with or without mods (256 keeps a PS3's)
 *   DES_SYSMEM_HIGH_MB=<0-608>  its second range of that size, with or without mods (0: none, as without mods)
 *   DES_MODS_HEAPS=0            the game's own heap sizes with mods on (the window and CORERES still grow)
 *   DES_CORERES_MB=<12-...>     the file loader's heap of that size, with or without mods (12 keeps the game's)
 *   DES_MODS_SOUND=0            the sound engine's own limits with mods on
 *   PS3_LOCAL_MB, PS3_SYSMEM_MB, PS3_SYSMEM_HIGH_MB  the runtime's own knobs; when set, they are kept as they are
 */
#include "ps3emu/ppu_lift.h"   /* ppu_context, vm_read8, vm_write8 */
#include "des_region.h"         /* DES_AT: the running disc's addresses */
#include "des_rsx_route.h"      /* rsx_out_renderer, in a build with the renderer's route switch */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" uint32_t vm_rsx_local_size(void);   /* ps3recomp runtime/memory/vm.h */
extern "C" uint32_t vm_sysmem_size(void);      /* ps3recomp runtime/memory/vm.h: the sys_memory window */
extern "C" uint32_t vm_sysmem_high_size(void); /* ps3recomp runtime/memory/vm.h: its second range */
extern "C" void ps3_setenv(const char* name, const char* value);   /* boot_main.cpp */
extern "C" void des_ui_mods_early(void);   /* des_ui.h: the mods in use, found now (PS3_VFS_MODS) */
extern "C" void des_ui_mods_split(void);   /* des_ui.h: stand-ins for mod textures bigger than the disc's */
extern "C" void des_ui_mods_split_undo(const char* why);   /* des_ui.h: those taken back */
extern "C" void des_ui_mods_merge(void);   /* des_ui.h: their shared param files merged (mods_merge.cpp) */
extern "C" void des_ui_mods_sound(void);   /* des_ui.h: stand-ins for a mod's music in an open format */
extern "C" unsigned long long des_ui_mods_largest_load(char* which, unsigned n);   /* des_ui.h (mods.cpp) */
extern "C" void des_limit_loader_heap(const char* file, double mb, unsigned heap_mb);   /* des_limits.cpp */

namespace {

constexpr unsigned kModsVramMB = 512;   /* with mods; RAM only as it is used */
constexpr unsigned kVramMostMB = 1024;  /* the most local memory can be (ps3recomp vm.h: cellGcm's offset table) */
constexpr unsigned kModsSysmemMB = 511;  /* from 0x30100000, right above libsre (ps3recomp vm.h) */
constexpr unsigned kSysmemHighMB = 608;  /* the second range: 0x5A000000 up to 0x80000000 (ps3recomp vm.h) */
constexpr unsigned kModsCoreresMB = 64;  /* the file loader's heap with mods: at least this */
constexpr unsigned kCoreresSpareMB = 8;  /* beside the mods' largest file */
constexpr uint32_t kHeapLess = 8u << 20;   /* LOCAL is local memory less 8 MB, as on a PS3 */
constexpr uint32_t kCoreresGame = 0xC4u << 16;   /* 12.25 MB */
/* The game's 15 blocks other than CORERES, at the game's sizes (docs/59 1.1: 163.9 MB less CORERES's 12.25, less
 * the libc block the port skips), and the slack the window's 1 MB alignment and the page allocator's reserve take. */
constexpr uint32_t kOtherBlocks = 0x98C0000u;   /* 152.75 MB */
constexpr uint32_t kWindowSlack = 4u << 20;

/* A MemMan heap the mods may need more of: the game's size, and the size with mods. Its creator's three `lis` are
 * des_heap_size's cases. */
struct Heap {
    const char* name;
    uint32_t game, mods;
};
constexpr uint32_t MB(double mb) { return uint32_t(mb * 1048576.0); }
const Heap kHeaps[] = {
    {"MAIN", 0x5600000u, MB(256)},
    {"HGSYS", 0x0D00000u, MB(64)},
    {"HAVOK", 0x1400000u, MB(64)},
    {"FFX", 0x0900000u, MB(32)},
    {"MO", 0x0400000u, MB(32)},
    {"LUA", 0x0260000u, MB(12)},   /* 64 KB pages */
    {"MENU", 0x0200000u, MB(8)},
    {"TEMP", 0x0100000u, MB(4)},
    {"DEBUG", 0x0200000u, MB(8)},
};

bool s_modded = false;    /* a mod is on */
bool s_heaps = false;     /* the heaps at kHeaps' mods sizes */
uint32_t s_coreres = 0;   /* the file loader's heap in bytes; 0: the game's own */

/* What the heaps grow by with mods on. */
uint32_t heaps_growth()
{
    uint32_t g = 0;
    for (const Heap& h : kHeaps) g += h.mods - h.game;
    return g;
}

/* The most the file loader's heap can be: what the window's first range has left after the game's other blocks, or
 * its second range when that is more (one block is in one range: vm_sysmem_take). The other blocks stay in the first
 * range when CORERES goes to the second; when it takes the first range's room, they go to the second. */
uint32_t coreres_most()
{
    const uint32_t others = kOtherBlocks + (s_heaps ? heaps_growth() : 0) + kWindowSlack;
    const uint32_t window = vm_sysmem_size();
    uint32_t room = window > others ? window - others : 0;
    if (const uint32_t high = vm_sysmem_high_size(); high > room) room = high;
    return room > kCoreresGame ? room & ~0xFFFFFu : kCoreresGame;
}

/* A size in whole MB from a knob, from lo to hi, or 0 for a bad one (said once). */
unsigned mb_knob(const char* name, const char* v, unsigned lo, unsigned hi)
{
    char* end = nullptr;
    const unsigned long mb = std::strtoul(v, &end, 10);
    if (end == v || *end || mb < lo || mb > hi) {
        std::fprintf(stderr, "[des] %s=%s is not a size from %u to %u (MB): left as it is\n", name, v, lo, hi);
        return 0;
    }
    return unsigned(mb);
}

/* The file loader's heap for the mods in use: 64 MB, or their largest file plus 8 MB when that is more, what the
 * window has left at most (said when a file needs more). */
uint32_t coreres_for_mods()
{
    char which[512];
    const unsigned long long need = des_ui_mods_largest_load(which, sizeof which);
    const unsigned long long want = ((need + (1u << 20) - 1) >> 20) + kCoreresSpareMB;
    const unsigned most = coreres_most() >> 20;
    unsigned mb = kModsCoreresMB < most ? kModsCoreresMB : most;
    if (want > mb) mb = want > most ? most : unsigned(want);
    if (need)
        std::fprintf(stderr, "[des] the file loader's heap: %u MB, for the mods (their largest file: %.1f MB, %s; "
                     "DES_CORERES_MB=12 keeps the game's)\n", mb, need / 1048576.0, which);
    else
        std::fprintf(stderr, "[des] the file loader's heap: %u MB, for the mods (DES_CORERES_MB=12 keeps the game's)\n",
                     mb);
    if (want > most) {
        std::fprintf(stderr, "[des] %s takes %.1f MB to load, more than the file loader's heap can be (%u MB): the "
                     "loading screen may never end\n", which, need / 1048576.0, most);
        des_limit_loader_heap(which, need / 1048576.0, most);
    }
    return uint32_t(mb) << 20;
}

/* name=value for the runtime, unless that knob is set already. */
void set_unless_given(const char* name, unsigned mb, const char* what)
{
    if (const char* given = std::getenv(name); given && *given) {
        std::fprintf(stderr, "[des] %s: %s MB (%s)\n", what, given, name);
        return;
    }
    char v[16];
    std::snprintf(v, sizeof v, "%u", mb);
    ps3_setenv(name, v);
}

}  // namespace

/* Before the runtime reserves the guest space: from ps3_title_launch, once the mods in use are known. */
extern "C" void des_vram_choose(void)
{
    des_ui_mods_early();   /* (the Mods window's choice: the settings come later, after the guest space is reserved) */
    des_ui_mods_merge();   /* (before the game opens a file: the files two mods both change, merged, go first in
                            *  PS3_VFS_MODS) */
    des_ui_mods_split();   /* (after it: it splits the merged files' big textures too, and its stand-ins go ahead of
                            *  them, split|merged|mods, so a merged equipment piece keeps both the merge and its
                            *  stand-in textures) */
    des_ui_mods_sound();   /* (before the game opens a file: its banks go first in PS3_VFS_MODS) */
    const char* mods = std::getenv("PS3_VFS_MODS");
    const char* on = std::getenv("DES_MODS_ON");   /* (a mod with only patch files, such as a changed program's rows) */
    const bool modded = (mods && *mods) || (on && *on);
    s_modded = modded;

    const char* vram = std::getenv("DES_VRAM_MB");
    if (const unsigned mb = vram && *vram ? mb_knob("DES_VRAM_MB", vram, 256, kVramMostMB) : 0) {
        set_unless_given("PS3_LOCAL_MB", mb, "video memory");
        std::fprintf(stderr, "[des] video memory: %u MB (DES_VRAM_MB)\n", mb);
    } else if (modded) {
        set_unless_given("PS3_LOCAL_MB", kModsVramMB, "video memory");
        std::fprintf(stderr, "[des] video memory: up to %u MB, for the mods (DES_VRAM_MB=256 keeps a PS3's 256)\n",
                     kModsVramMB);
    }

    const char* sysmem = std::getenv("DES_SYSMEM_MB");
    if (const unsigned mb = sysmem && *sysmem ? mb_knob("DES_SYSMEM_MB", sysmem, 256, 511) : 0) {
        set_unless_given("PS3_SYSMEM_MB", mb, "the game's memory window");
        std::fprintf(stderr, "[des] the game's memory window: %u MB (DES_SYSMEM_MB)\n", mb);
    } else if (modded) {
        set_unless_given("PS3_SYSMEM_MB", kModsSysmemMB, "the game's memory window");
        std::fprintf(stderr, "[des] the game's memory window: %u MB, for the mods (DES_SYSMEM_MB=256 keeps a PS3's)\n",
                     kModsSysmemMB);
    }

    const char* high = std::getenv("DES_SYSMEM_HIGH_MB");
    if (high && *high && std::strcmp(high, "0") == 0) {
        std::fprintf(stderr, "[des] the game's memory window: no second range (DES_SYSMEM_HIGH_MB=0)\n");
    } else if (const unsigned mb = high && *high ? mb_knob("DES_SYSMEM_HIGH_MB", high, 1, kSysmemHighMB) : 0) {
        set_unless_given("PS3_SYSMEM_HIGH_MB", mb, "the memory window's second range");
        std::fprintf(stderr, "[des] the game's memory window, second range: %u MB (DES_SYSMEM_HIGH_MB)\n", mb);
    } else if (modded) {
        set_unless_given("PS3_SYSMEM_HIGH_MB", kSysmemHighMB, "the memory window's second range");
        std::fprintf(stderr, "[des] the game's memory window, second range: %u MB, for a block too big for the first "
                     "(DES_SYSMEM_HIGH_MB=0: none)\n", kSysmemHighMB);
    }

    const char* heaps = std::getenv("DES_MODS_HEAPS");
    s_heaps = modded && !(heaps && std::strcmp(heaps, "0") == 0);
    if (s_heaps) {
        /* Only if the window's first range holds the game's blocks at these sizes, and a 64 MB file loader's heap
         * fits beside them or in the second range (DES_SYSMEM_MB=256 has no room for them). */
        const uint32_t blocks = kOtherBlocks + heaps_growth() + kWindowSlack, core = uint32_t(kModsCoreresMB) << 20;
        const uint32_t low = vm_sysmem_size();
        if (blocks > low || (low - blocks < core && vm_sysmem_high_size() < core)) {
            s_heaps = false;
            std::fprintf(stderr, "[des] the game's heaps: its own sizes (the memory window has no room for more)\n");
        } else {
            std::fprintf(stderr, "[des] the game's heaps, for the mods:");
            for (const Heap& h : kHeaps) std::fprintf(stderr, " %s %u MB", h.name, h.mods >> 20);
            std::fprintf(stderr, " (DES_MODS_HEAPS=0 keeps the game's)\n");
        }
    }

    const char* coreres = std::getenv("DES_CORERES_MB");
    if (coreres && *coreres) {
        const unsigned mb = mb_knob("DES_CORERES_MB", coreres, 12, coreres_most() >> 20);
        s_coreres = mb > 12 ? uint32_t(mb) << 20 : 0;
        if (s_coreres) std::fprintf(stderr, "[des] the file loader's heap: %u MB (DES_CORERES_MB)\n", mb);
    } else if (modded) {
        s_coreres = coreres_for_mods();
    }
}

/* After `lis r3,0x0F80` in func_0002F270 (insn_hooks.txt): the size the game gives its LOCAL heap. */
extern "C" void des_vram_heap(ppu_context* ctx, uint32_t)
{
    const uint32_t local = vm_rsx_local_size();
    if (local <= 0x10000000u) return;   /* a PS3's 256 MB: the game's own 248 */
    if (uint32_t(ctx->gpr[3]) != 0x0F800000u) return;   /* (not the size it expects: left alone) */
    ctx->gpr[3] = local - kHeapLess;
    static bool said = false;
    if (!said) {
        said = true;
        std::fprintf(stderr, "[des] the game's video memory heap: %u MB of %u MB\n", (local - kHeapLess) >> 20,
                     local >> 20);
    }
}

/* After each `lis rN,0xC4` in CORERES's creator func_0003B3B8 (insn_hooks.txt): r3 at the first (the size it takes
 * from the game's memory window), r5 at the other two (its arena, and the range the memory manager records). */
extern "C" void des_coreres_size(ppu_context* ctx, uint32_t addr)
{
    if (!s_coreres) return;
    const int reg = addr == 0x0003B3FCu ? 3 : 5;
    if (uint32_t(ctx->gpr[reg]) != kCoreresGame) return;   /* (not the size it expects: left alone) */
    ctx->gpr[reg] = s_coreres;
    if (reg == 3) std::fprintf(stderr, "[des] the file loader's heap (CORERES): %u MB in place of 12.25\n", s_coreres >> 20);
}

/* After each of the three `lis` in the creators of kHeaps' heaps (insn_hooks.txt; the US address): r3 at the first
 * (k 0), r5 at the other two, as in CORERES's. */
extern "C" void des_heap_size(ppu_context* ctx, uint32_t addr)
{
    if (!s_heaps) return;
    int h, k;
    switch (addr) {
    case 0x0003FBFCu: h = 0; k = 0; break;   /* MAIN */
    case 0x0003FC44u: h = 0; k = 1; break;   /* MAIN */
    case 0x0003FCB0u: h = 0; k = 2; break;   /* MAIN */
    case 0x00031A14u: h = 2; k = 0; break;   /* HAVOK */
    case 0x00031A5Cu: h = 2; k = 1; break;   /* HAVOK */
    case 0x00031AC8u: h = 2; k = 2; break;   /* HAVOK */
    case 0x0003D7FCu: h = 1; k = 0; break;   /* HGSYS */
    case 0x0003D844u: h = 1; k = 1; break;   /* HGSYS */
    case 0x0003D8B0u: h = 1; k = 2; break;   /* HGSYS */
    case 0x0003C5FCu: h = 3; k = 0; break;   /* FFX */
    case 0x0003C644u: h = 3; k = 1; break;   /* FFX */
    case 0x0003C6B0u: h = 3; k = 2; break;   /* FFX */
    case 0x0003167Cu: h = 4; k = 0; break;   /* MO */
    case 0x000316C4u: h = 4; k = 1; break;   /* MO */
    case 0x00031730u: h = 4; k = 2; break;   /* MO */
    case 0x00038FFCu: h = 5; k = 0; break;   /* LUA */
    case 0x00039044u: h = 5; k = 1; break;   /* LUA */
    case 0x000390B0u: h = 5; k = 2; break;   /* LUA */
    case 0x00041FFCu: h = 6; k = 0; break;   /* MENU */
    case 0x00042044u: h = 6; k = 1; break;   /* MENU */
    case 0x000420B0u: h = 6; k = 2; break;   /* MENU */
    case 0x00031874u: h = 7; k = 0; break;   /* TEMP */
    case 0x000318BCu: h = 7; k = 1; break;   /* TEMP */
    case 0x00031928u: h = 7; k = 2; break;   /* TEMP */
    case 0x0003A1FCu: h = 8; k = 0; break;   /* DEBUG */
    case 0x0003A244u: h = 8; k = 1; break;   /* DEBUG */
    case 0x0003A2B0u: h = 8; k = 2; break;   /* DEBUG */
    default: return;
    }
    const int reg = k == 0 ? 3 : 5;
    if (uint32_t(ctx->gpr[reg]) != kHeaps[h].game) return;   /* (not the size it expects: left alone) */
    ctx->gpr[reg] = kHeaps[h].mods;
}

/* Mod textures' stand-ins (des_ui_mods_split, from des_vram_choose) need a renderer that draws a texture pack, so
 * that it draws the full textures in their place: the new path's (d3d12, vulkan, null). The legacy renderer has none
 * (RSX_BACKEND=legacy, or D3D12 off Windows, on vkd3d), nor has a build without the route switch: there the game
 * loads the mods' textures whole, as before. The route is known once the settings are applied: from
 * ps3_title_options_init, after des_ui_early_init and before the game opens a file (the runtime reads PS3_VFS_MODS at
 * each open). The file loader's heap is sized for the mods' own files (coreres_for_mods), so they fit either way. A
 * new path that fails to start falls back to the legacy renderer later, with the stand-ins: the mod's own smaller
 * levels. */
extern "C" void des_mods_textures_route(void)
{
    if (!s_modded) return;
#if defined(PS3RECOMP_RSX_HAL)
    if (std::strcmp(rsx_out_renderer(), "legacy") != 0) return;
    des_ui_mods_split_undo("the legacy renderer has no texture pack");
#else
    des_ui_mods_split_undo("this build's renderer has no texture pack");
#endif
}

/* The sound engine's limits with mods on (see the top): from ps3_title_options_init, once the program is in guest
 * memory and the disc is known, before the game reads the text. Each number gets its first digit doubled in place
 * ("400" to "800", "30" to "60"), only where the text is what the game ships. */
static int s_bank_sets = 30;   /* the sound engine's, once des_mods_sound_init has run */

extern "C" void des_mods_sound_init(void)
{
    if (!s_modded) return;
    if (const char* v = std::getenv("DES_MODS_SOUND"); v && std::strcmp(v, "0") == 0) {
        std::fprintf(stderr, "[des] the sound engine's limits: its own (DES_MODS_SOUND=0)\n");
        return;
    }
    if (!s_heaps) {   /* (more cues and banks at once need the bigger sound heap) */
        std::fprintf(stderr, "[des] the sound engine's limits: its own (the heaps keep the game's sizes)\n");
        return;
    }
    struct Num {
        uint32_t at;        /* the number's first digit, on the running disc */
        const char* game;   /* the text there on the disc */
        char mods;          /* its first digit with mods */
    };
    const Num kNums[] = {
        {DES_AT(0x016DB456u), "400\n", '8'},   /* CueMaxNum */
        {DES_AT(0x016DB46Bu), "30\n", '6'},    /* BankSetMaxNum */
        {DES_AT(0x016DB491u), "400\n", '8'},   /* EmitterMaxNum */
    };
    for (const Num& n : kNums) {
        const uint32_t a = n.at;
        for (uint32_t i = 0; n.game[i]; i++)
            if (vm_read8(a + i) != uint8_t(n.game[i])) {
                std::fprintf(stderr, "[des] the sound engine's limits: its own (the program's text is not the one "
                             "expected)\n");
                return;
            }
    }
    for (const Num& n : kNums) vm_write8(n.at, uint8_t(n.mods));
    s_bank_sets = 60;
    std::fprintf(stderr, "[des] the sound engine's limits, for the mods: 800 cues, 60 bank sets, 800 emitters "
                 "(DES_MODS_SOUND=0 keeps the game's)\n");
}

/* For des_sound_banks.cpp: 60 when the bank sets were doubled (its slots past the game's 16 use sets 30-59). */
extern "C" int des_mods_bank_sets(void) { return s_bank_sets; }

/* For des_chr_types.cpp: the game's heaps are at their mods sizes (the character types' files go in them). */
extern "C" int des_mods_heaps(void) { return s_heaps; }

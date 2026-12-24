/* How full the game's own heaps get: DES_MEMSTAT=1 (docs/59 section 1.4, T1).
 *
 * At boot the game makes 13 heaps of fixed sizes (MemMan, docs/59 section 1.1)
 * and never asks for more. A heap that runs out ends in the game's error
 * report ("Transaction failed", des_game_error in des_options.cpp). Mods with
 * bigger textures, models or sounds need more of some heaps; this shows which,
 * and by how much.
 *
 * Each heap class keeps its arena in a global of its own, which the class's
 * methods fill the first time they run (0x00039610 for the Lua heap). The game
 * has two kinds of arena:
 *   - ten heaps: the free bytes at +0x3C (0x00AC7A98) and the two ends of the
 *     block list at +0x04 and +0x18, so the end minus the start is the size
 *     (0x00AC75F8);
 *   - HAVOK, MO and TEMP: the same fields 8 bytes lower, the free bytes at
 *     +0x34 and the arena's two ends at +0x28 and +0x2C (read from a running
 *     game: the free bytes drop by each block taken, header included).
 * A 14th, LOCAL, is the game's heap over the RSX's local (video) memory,
 * 0xC0000000 up to 248 MB: textures, vertex buffers and render targets. Its
 * arena is the first kind, in a static object rather than one a global points
 * to: its heap object (0x01AD6364, the generic class 0x01852AA8) points at a
 * base (0x01AD6358), and the arena is that base + 0x18, as the class's methods
 * take it. The base is the address the game's code loads, so the region tables
 * can be checked for it on every disc.
 * The game's own heap report (0x000303C0) asks for both through the classes'
 * methods. A thread here reads every arena's free bytes each
 * millisecond and keeps each heap's lowest. It only reads: it takes no lock
 * and calls nothing in the game, so the game runs as it would without it.
 *
 * The log gets:
 *   - each heap's size, the first time its arena exists;
 *   - a line each time a heap's peak use passes another tenth of its size,
 *     from half full up;
 *   - a table every DES_MEMSTAT_EVERY seconds and when the game reports an
 *     error: each heap's size, use now, peak use and that as a share of the
 *     size, then the port's own guest heap (des_heap.cpp).
 * A block that lives less than a millisecond can be missed, so a peak here can
 * be a little under the true one.
 *
 * With mods on (PS3_VFS_MODS), the same thread runs quietly, every 5 ms, for the Mods screens' memory meter
 * (des_memstat_meter): each heap's most use in this area, the area being the world whose map files the game last
 * opened (map/mapstudio/mWW_..., through ps3recomp's mods hook, ps3_vfs_set_mod_hook). The hook also hands the UI
 * each file a mod serves (des_ui_mods_file_seen), so a limit reached can name the mod with the largest share of the
 * area (des_limits.cpp, mods_limits.cpp). A game error with a heap all but full names that heap (des_memstat_full).
 *
 * DES_MEMSTAT=1        on. Off by default: no thread and nothing read, until the
 *                      first game error, which still gets one table (each heap's
 *                      use at that moment), so a report shows which heap was full
 * DES_MEMSTAT_EVERY=s  the table every s seconds (default 60; 0: only on game errors)
 *
 * DES_HEAP_FILL=<heap>:<MB>[,<heap>:<MB>...]   TEST, off by default. At the game's first frame, takes that many MB
 *                      of each named heap (the names above, LOCAL too) through the game's own allocator, in 1 MB
 *                      blocks, and keeps them for the session. What the game takes after that lands above them, so
 *                      with the mods' bigger heaps (des_vram.cpp) a run uses each heap past its PS3 size without
 *                      needing mods that big. The log says what was taken and what is left; a heap that runs out
 *                      while being filled stops there. Not for play: a heap filled too far ends in the game's own
 *                      out-of-memory error.
 */
#include "ps3emu/ppu_lift.h"
#include "des_region.h"       /* DES_AT: the running disc's addresses */
#include "des_game_calls.h"   /* the game's alloc and its heap-of-an-address lookup */
#include "des_meter.h"        /* DesMeterRow, for the Mods screens' meter */
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <thread>

extern "C" void ds_heap_usage(uint64_t* cur, uint64_t* peak);   /* des_heap.cpp */
#ifndef PS3_GAME_SPLIT   /* DES_SPLIT: the game DLL's (ps3emu/game_split.h) */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif

/* ps3recomp runtime/syscalls/sys_fs.h: the mods overlay's hook */
extern "C" void ps3_vfs_set_mod_hook(void (*fn)(const char* rel, int mod_index, const char* host_path));

namespace {

/* The globals that hold each heap's arena (US addresses), and the arena's fields */
constexpr uint32_t kArenaMain = 0x01AD6AF0u, kArenaHavok = 0x01AD6960u, kArenaHgsys = 0x01AD69E0u;
constexpr uint32_t kArenaCoreRes = 0x01AD65B0u, kArenaFfx = 0x01AD6858u, kArenaMo = 0x01AD68E0u;
constexpr uint32_t kArenaLua = 0x01AD6638u, kArenaMenu = 0x01AD67D0u, kArenaDebug = 0x01AD6498u;
constexpr uint32_t kArenaIngame = 0x01AD6A68u, kArenaServer = 0x01AD6748u, kArenaNetwork = 0x01AD66C0u;
constexpr uint32_t kArenaTemp = 0x01AD6530u;
constexpr uint32_t kLocalBase = 0x01AD6358u;    /* LOCAL's base: its arena is at +0x18 */
constexpr uint32_t kBaseArena = 0x18;
constexpr uint32_t kAtFirst = 0x04, kAtEnd = 0x18, kAtFree = 0x3C;      /* the ten heaps' arenas */
constexpr uint32_t kAtFirst2 = 0x28, kAtEnd2 = 0x2C, kAtFree2 = 0x34;   /* HAVOK's, MO's and TEMP's */

struct Heap {
    const char* name;
    bool second = false;   /* the second kind of arena (kAtFirst2...) */
    bool direct = false;   /* `global` is a base whose arena is at +kBaseArena (LOCAL) */
    uint32_t global = 0;   /* the running disc's address of the global that holds the arena */
    uint32_t size = 0;     /* the arena's size, once it exists */
    uint32_t low = 0;      /* the fewest free bytes seen */
    uint32_t now = 0;      /* free bytes at the last sample */
    uint32_t told = 0;     /* the tenths of the size that the log has had */
    uint32_t area_low = 0; /* the fewest free bytes seen in this area (des_memstat_meter) */
    bool odd = false;      /* an arena that didn't read as one (said once) */
};

/* The names are docs/59's (from the game's own heap report) */
Heap s_heaps[] = {{"MAIN"}, {"HAVOK", true}, {"HGSYS"},  {"CORERES"}, {"FFX"},     {"MO", true},  {"LUA"},
                  {"MENU"}, {"DEBUG"},       {"INGAME"}, {"SERVER"},  {"NETWORK"}, {"TEMP", true},
                  {"LOCAL", false, true}};
std::mutex s_mtx;   /* s_heaps, between the thread and des_memstat_report */
bool s_on = false;
bool s_meter = false;   /* the quiet thread for the meter runs (mods on) */
int s_world = -1;       /* the area: the world whose map files the game last opened (-1: none yet) */
int s_level = 0;    /* DES_MEMSTAT */

bool guest(uint32_t a) { return a >= 0x00010000u && a < 0xD0000000u && !(a & 3u); }
double mb(uint64_t bytes) { return bytes / (1024.0 * 1024.0); }

/* The heap's arena, or 0 while it isn't made: LOCAL's is a static object, empty until the game fills it */
uint32_t arena_of(const Heap& h)
{
    if (!h.direct) return vm_read32(h.global);
    const uint32_t arena = h.global + kBaseArena;
    return vm_read32(arena + kAtEnd) ? arena : 0;
}

/* The running disc's address of each heap's global (or LOCAL's base) */
void set_globals()
{
    const uint32_t at[] = {DES_AT(kArenaMain),  DES_AT(kArenaHavok),   DES_AT(kArenaHgsys),  DES_AT(kArenaCoreRes),
                           DES_AT(kArenaFfx),   DES_AT(kArenaMo),      DES_AT(kArenaLua),    DES_AT(kArenaMenu),
                           DES_AT(kArenaDebug), DES_AT(kArenaIngame),  DES_AT(kArenaServer), DES_AT(kArenaNetwork),
                           DES_AT(kArenaTemp),  DES_AT(kLocalBase)};
    static_assert(sizeof at / sizeof at[0] == sizeof s_heaps / sizeof s_heaps[0], "one global per heap");
    for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) s_heaps[i].global = at[i];
}

/* One read of every arena; under s_mtx. Quiet: no size and tenths lines (the one read on a game error). */
void sample(bool quiet = false)
{
    for (Heap& h : s_heaps) {
        const uint32_t arena = arena_of(h);
        if (!guest(arena)) continue;
        const uint32_t first = vm_read32(arena + (h.second ? kAtFirst2 : kAtFirst));
        const uint32_t end = vm_read32(arena + (h.second ? kAtEnd2 : kAtEnd));
        const uint32_t free = vm_read32(arena + (h.second ? kAtFree2 : kAtFree));
        const uint32_t size = end - first;
        if (!guest(first) || end <= first || size > 0x40000000u || free > size) {   /* (LOCAL: up to 1 GB, des_vram.cpp) */
            if (!h.odd)
                fprintf(stderr, "[memstat] %s: the arena at %08X doesn't read as one (start %08X, end %08X, free %u)\n",
                        h.name, arena, first, end, free);
            h.odd = true;
            continue;
        }
        if (!h.size) {
            h.size = h.low = h.area_low = size;
            if (!quiet) fprintf(stderr, "[memstat] %s: %.2f MB, %.2f MB free\n", h.name, mb(size), mb(free));
        }
        h.now = free;
        if (free < h.low) h.low = free;
        if (free < h.area_low) h.area_low = free;
        const uint64_t peak = h.size - h.low;
        const uint32_t tenths = (uint32_t)(peak * 10 / h.size);
        if (tenths > h.told && tenths >= 5 && !quiet) {
            h.told = tenths;
            fprintf(stderr, "[memstat] %s: %.2f of %.2f MB used at most (%.0f%%)\n", h.name, mb(peak), mb(h.size),
                    100.0 * peak / h.size);
        }
    }
}

void table(const char* why, bool once = false)
{
    if (once)   /* DES_MEMSTAT off: this one read, so "at most" is now */
        fprintf(stderr, "[memstat] the heaps (%s, one read; DES_MEMSTAT=1 follows the peaks): size, in use now, "
                        "in use now, share\n", why);
    else
        fprintf(stderr, "[memstat] the heaps (%s): size, in use now, at most, at most of the size\n", why);
    for (const Heap& h : s_heaps) {
        if (!h.size) {
            fprintf(stderr, "[memstat]   %-8s %s\n", h.name, h.odd ? "(unreadable)" : "(not made yet)");
            continue;
        }
        const uint64_t peak = h.size - h.low;
        fprintf(stderr, "[memstat]   %-8s %7.2f MB %7.2f MB %7.2f MB %4.0f%%\n", h.name, mb(h.size), mb(h.size - h.now),
                mb(peak), 100.0 * peak / h.size);
    }
    if (s_level >= 2) {   /* DES_MEMSTAT=2: each arena's first words, to read a heap class this file doesn't know */
        for (const Heap& h : s_heaps) {
            const uint32_t arena = arena_of(h);
            if (!guest(arena)) continue;
            fprintf(stderr, "[memstat]   %-8s %08X:", h.name, arena);
            for (uint32_t o = 0; o < 0x60; o += 4) fprintf(stderr, " %08X", vm_read32(arena + o));
            fprintf(stderr, "\n");
        }
    }
    uint64_t cur = 0, peak = 0;
    ds_heap_usage(&cur, &peak);
    fprintf(stderr, "[memstat]   the port's guest heap: %.1f MB in use now, %.1f MB at most\n", mb(cur), mb(peak));
}

void run(int every, bool quiet)
{
    using clock = std::chrono::steady_clock;
    auto next = clock::now() + std::chrono::seconds(every);
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(s_mtx);
            sample(quiet);
            if (every > 0 && clock::now() >= next) {
                table("timed");
                next += std::chrono::seconds(every);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(quiet ? 5 : 1));
    }
}

/* ps3recomp's mods hook (sys_fs.h, ps3_vfs_set_mod_hook): each of the game's files the guest names with mods on.
 * A world's map files (map/mapstudio/mWW_BB_00_00.msb: the game loads every block's at once) begin a new area for
 * the meter; each file a mod serves goes to the UI, for the mod with the largest share of the area. */
extern "C" void des_ui_mods_area(int world);                                        /* des_ui.h (mods_limits.cpp) */
extern "C" void des_ui_mods_file_seen(const char* rel, int index, const char* host); /* des_ui.h (mods_limits.cpp) */
extern "C" void des_limits_area(void);                                              /* des_limits.cpp: lights */

int map_world(const char* rel)
{
    static const char kMap[] = "map/mapstudio/m";
    for (size_t i = 0; kMap[i]; i++)
        if (!rel[i] || std::tolower((unsigned char)rel[i]) != kMap[i]) return -1;
    const char* d = rel + sizeof kMap - 1;
    if (!std::isdigit((unsigned char)d[0]) || !std::isdigit((unsigned char)d[1])) return -1;
    return (d[0] - '0') * 10 + (d[1] - '0');
}

void vfs_seen(const char* rel, int index, const char* host)
{
    if (!rel) return;
    if (const int w = map_world(rel); w >= 0) {
        bool fresh = false;
        {
            std::lock_guard<std::mutex> lk(s_mtx);
            if (w != s_world) {
                s_world = w;
                fresh = true;
                for (Heap& h : s_heaps) h.area_low = h.size ? h.now : 0;
            }
        }
        if (fresh) {
            des_limits_area();
            des_ui_mods_area(w);
        }
    }
    if (index >= 0) des_ui_mods_file_seen(rel, index, host);
}

/* DES_HEAP_FILL: what is still to take of each heap (bytes; s_heaps' order), and whether any is. Only the game's
 * frame (des_memstat_frame) reads them after des_memstat_init. */
constexpr size_t kHeapCount = sizeof s_heaps / sizeof s_heaps[0];
uint32_t s_fill[kHeapCount] = {};
bool s_filling = false;
int s_fill_frames = 0;                    /* frames waited for the heaps to be made */
constexpr uint32_t kFillBlock = 1u << 20;
constexpr uint32_t kLocalObject = 0x0C;   /* LOCAL's heap object, from its base (0x01AD6364; [object + 4] = the base) */

/* "MAIN:100,LUA:4": each named heap's MB into s_fill; a name or number that doesn't read is said and skipped. */
void parse_fill(const char* v)
{
    for (const char* p = v; *p;) {
        const char* end = std::strchr(p, ',');
        const size_t n = end ? size_t(end - p) : std::strlen(p);
        const char* colon = static_cast<const char*>(std::memchr(p, ':', n));
        size_t h = kHeapCount;
        if (colon)
            for (h = 0; h < kHeapCount; h++)
                if (std::strlen(s_heaps[h].name) == size_t(colon - p) && !std::strncmp(s_heaps[h].name, p, colon - p)) break;
        const long mb = colon ? std::strtol(colon + 1, nullptr, 10) : 0;
        if (h < kHeapCount && mb > 0 && mb < 4096) {
            s_fill[h] = uint32_t(mb) << 20;
            s_filling = true;
        } else {
            fprintf(stderr, "[memstat] DES_HEAP_FILL: \"%.*s\" isn't <heap>:<MB> (heaps: MAIN HAVOK HGSYS CORERES FFX MO "
                            "LUA MENU DEBUG INGAME SERVER NETWORK TEMP LOCAL): skipped\n", int(n), p);
        }
        p += n;
        if (*p == ',') p++;
    }
}

/* Calls a game function on the frame's thread with r3.. = a, and returns r3; the registers come back as they were.
 * The frame runs on the game's TOC, so r2 stays. */
uint32_t call_game(ppu_context* ctx, void (*fn)(ppu_context*), std::initializer_list<uint32_t> a)
{
    uint64_t g[32];
    double f[32];
    uint8_t v[32][16];
    std::memcpy(g, ctx->gpr, sizeof g);
    std::memcpy(f, ctx->fpr, sizeof f);
    std::memcpy(v, ctx->vr, sizeof v);
    const uint64_t lr = ctx->lr, ctr = ctx->ctr;
    const uint32_t cr = ppu_cr_pack(ctx), xer = ctx->xer;
    ctx->gpr[1] -= 0x1000;
    int i = 0;
    for (uint32_t x : a)
        if (i < 8) ctx->gpr[3 + i++] = x;
    fn(ctx);
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
    const uint32_t r3 = (uint32_t)ctx->gpr[3];
    std::memcpy(ctx->gpr, g, sizeof g);
    std::memcpy(ctx->fpr, f, sizeof f);
    std::memcpy(ctx->vr, v, sizeof v);
    ctx->lr = lr, ctx->ctr = ctr, ctx->xer = xer;
    ppu_cr_unpack(ctx, cr);
    return r3;
}

/* Takes s_fill[i] of heap i in 1 MB blocks, each checked to be in the heap's arena. */
void fill_heap(ppu_context* ctx, size_t i)
{
    Heap& h = s_heaps[i];
    const uint32_t arena = arena_of(h);
    const uint32_t first = vm_read32(arena + (h.second ? kAtFirst2 : kAtFirst));
    const uint32_t end = vm_read32(arena + (h.second ? kAtEnd2 : kAtEnd));
    const uint32_t free0 = vm_read32(arena + (h.second ? kAtFree2 : kAtFree));
    /* The heap object: LOCAL's is a static beside its base; the others are what the game's free looks up for an
     * address in their arena (MemMan's table of arena ranges, func_00A36220). */
    uint32_t heap;
    if (h.direct) {
        heap = h.global + kLocalObject;
        if (vm_read32(heap + 4) != h.global) heap = 0;
    } else {
        heap = call_game(ctx, func_00A36220, {first});
    }
    if (!guest(heap)) {
        fprintf(stderr, "[memstat] DES_HEAP_FILL: %s: no heap object found (%08X): not filled\n", h.name, heap);
        return;
    }
    uint32_t taken = 0;
    const char* why = "done";
    while (taken < s_fill[i]) {
        const uint32_t block = call_game(ctx, func_00A941F8, {kFillBlock, heap});   /* operator new(size, heap) */
        if (!block) {
            why = "the heap ran out";
            break;
        }
        if (block < first || block >= end) {   /* (not this arena's: the lookup gave another heap) */
            fprintf(stderr, "[memstat] DES_HEAP_FILL: %s: a block came from outside its arena (%08X, arena "
                            "%08X-%08X): stopped\n", h.name, block, first, end);
            why = "stopped";
            break;
        }
        taken += kFillBlock;
    }
    const uint32_t free1 = vm_read32(arena + (h.second ? kAtFree2 : kAtFree));
    fprintf(stderr, "[memstat] DES_HEAP_FILL: %s: took %.0f of %.0f MB (%s); the heap is %.2f MB, %.2f MB free before, "
                    "%.2f MB free now\n", h.name, mb(taken), mb(s_fill[i]), why, mb(end - first), mb(free0), mb(free1));
}

}  // namespace

/* The game's frame function (des_dbgmenu.cpp's hook at 0x0001BB38), on its thread: DES_HEAP_FILL, once every heap to
 * fill is made. */
extern "C" void des_memstat_frame(ppu_context* ctx)
{
    if (!s_filling) return;
    for (size_t i = 0; i < kHeapCount; i++)
        if (s_fill[i] && !guest(arena_of(s_heaps[i]))) {
            if (++s_fill_frames == 600) {   /* (10 s at 60 fps) */
                fprintf(stderr, "[memstat] DES_HEAP_FILL: %s isn't made after 600 frames: nothing filled\n",
                        s_heaps[i].name);
                s_filling = false;
            }
            return;
        }
    s_filling = false;
    for (size_t i = 0; i < kHeapCount; i++)
        if (s_fill[i]) fill_heap(ctx, i);
}

/* The table now, for the game's error report (des_options.cpp): a full heap ends in one. With DES_MEMSTAT off it is
 * one read at that moment (no thread ran, so no peaks), at the first game error only (the log gets up to 32 of
 * them), so a player's report still shows which heap was full. */
extern "C" void des_memstat_report(const char* why)
{
    std::lock_guard<std::mutex> lk(s_mtx);
    if (!s_on && !s_meter) {
        static bool s_told = false;
        if (s_told) return;
        s_told = true;
        set_globals();
    }
    sample(!s_on);
    table(why, !s_on);
}

extern "C" void des_memstat_init(void)
{
    if (const char* f = std::getenv("DES_HEAP_FILL"); f && *f) {
        parse_fill(f);
        if (s_filling) {
            set_globals();
            fprintf(stderr, "[memstat] DES_HEAP_FILL (a test): heaps are filled at the game's first frame\n");
        }
    }
    const char* mods = std::getenv("PS3_VFS_MODS");
    if (mods && *mods) ps3_vfs_set_mod_hook(vfs_seen);   /* (with no mods it would never be called) */
    const char* on = std::getenv("DES_MODS_ON");          /* (also a mod with only patch files: mods.cpp) */
    const bool modsOn = (mods && *mods) || (on && *on);
    const char* v = std::getenv("DES_MEMSTAT");
    if (!v || (s_level = std::atoi(v)) <= 0) {
        if (!modsOn) return;
        set_globals();   /* the meter's quiet reads (mods on) */
        s_meter = true;
        std::thread(run, 0, true).detach();
        return;
    }
    set_globals();
    const char* e = std::getenv("DES_MEMSTAT_EVERY");
    const int every = e && *e ? std::atoi(e) : 60;
    s_on = true;
    fprintf(stderr, "[memstat] DES_MEMSTAT: the game's heaps, read each millisecond; a table every %d s\n", every);
    std::thread(run, every, false).detach();
}

/* For the Mods screens' memory meter (des_ui.h's DesMeterRow, mods_limits.cpp): the heaps a mod can fill, each with
 * its size and its most use in this area, in s_heaps' order; how many rows were written. Nothing while no thread
 * reads them (no mods, and DES_MEMSTAT off). */
/* The heaps a mod can fill (the meter's, and des_memstat_full's): not INGAME, SERVER or NETWORK, which hold the
 * game's own fixed tables and can read as all but full in any session. DEBUG holds about 0.3 MB in play, and a large
 * overhaul's new region needs it grown (des_vram.cpp). */
static bool fillable(const Heap& h)
{
    static const char* const kFillable[] = {"MAIN", "HAVOK", "HGSYS", "CORERES", "FFX", "MO", "LUA", "MENU", "TEMP",
                                            "DEBUG", "LOCAL"};
    for (const char* name : kFillable)
        if (std::strcmp(name, h.name) == 0) return true;
    return false;
}

extern "C" unsigned des_memstat_meter(DesMeterRow* rows, unsigned n)
{
    std::lock_guard<std::mutex> lk(s_mtx);
    if (!s_on && !s_meter) return 0;
    unsigned k = 0;
    for (const Heap& h : s_heaps) {
        if (k >= n || !h.size || !fillable(h)) continue;
        std::snprintf(rows[k].name, sizeof rows[k].name, "%s", h.name);
        rows[k].size = h.size;
        rows[k].peak = h.size - h.area_low;
        rows[k].now = h.size - h.now;
        k++;
    }
    return k;
}

/* For a game error (des_limits.cpp): the heap that is all but full now (98% or more), into out; false when none
 * is. One read, as des_memstat_report's. */
extern "C" bool des_memstat_full(char* out, unsigned n)
{
    std::lock_guard<std::mutex> lk(s_mtx);
    if (!s_on && !s_meter) set_globals();
    sample(true);
    const Heap* most = nullptr;
    for (const Heap& h : s_heaps)
        if (h.size && fillable(h) && uint64_t(h.size - h.now) * 100 >= uint64_t(h.size) * 98 &&
            (!most || uint64_t(h.size - h.now) * most->size > uint64_t(most->size - most->now) * h.size))
            most = &h;
    if (!most) return false;
    if (n) std::snprintf(out, n, "%s", most->name);
    return true;
}

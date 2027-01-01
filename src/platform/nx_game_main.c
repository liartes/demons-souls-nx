/* nx_game_main.c -- the game NRO's start, before ps3recomp's boot (runtime/ppu/tests/boot_main.cpp).
 *
 * The game links with -Wl,--wrap=main: libnx's start code calls __wrap_main, which gives the
 * boot what a PC gives it and the Switch does not, then runs the boot's own main
 * (__real_main), unchanged:
 *
 *   - the log in SD_LOG, stdout included, and the PS3's drives on the SD card (nx_vfs);
 *   - the guest's 4 GB: nx_guest's window as vm_base before the boot looks for memory. Off
 *     Windows the boot maps 8 GB and keeps the 4 GB on a 4 GB boundary inside it; the shim's
 *     mmap refuses that here, and the boot goes on with the vm_base it finds. The shim's
 *     mprotect then commits in the window (src/hos/hos_compat.c);
 *   - the EBOOT.elf's path, the argument a PC's command line gives;
 *   - a thread for it with a 16 MB stack: the lifted code nests a host call for every guest
 *     call. (hbloader's own main thread is smaller.)
 *
 * And with -Wl,--wrap=pthread_attr_setstacksize, host stacks above 4 MB get 4 MB, the boot's 16 MB. The runtime
 * asks 256 MB for each PPU thread, a reservation the PC's kernel fills only as it is used;
 * libnx takes a thread's whole stack from the heap at once.
 */

#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <switch.h>

#include "ps3emu/ppu_lift.h"

#include "../hos/hos_guest.h"
#include "nx_place.h"
#include "nx_cache_mem.h"
#include "nx_crash.h"
#include "nx_display.h"
#include "nx_game_io.h"
#include "nx_game_sdl.h"
#include "nx_game_threads.h"
#include "nx_guest.h"
#include "nx_install.h"
#include "nx_log.h"
#include "nx_osk.h"
#include "nx_pages.h"
#include "nx_paths.h"
#include "nx_salty.h"
#include "nx_settings.h"
#include "nx_system.h"
#include "nx_vfs.h"
#include "nx_waits.h"

#define HOST_STACK_MAX  (16u << 20)
#define HOST_STACK_DEFAULT (4u << 20)
#define BOOT_STACK      HOST_STACK_MAX
#define EBOOT_PATH      NX_EBOOT

/* the RSX's local memory, 256 MB: always there on a PS3, and the game fills it with its
 * textures and frame buffers, so it is one mapping from the start, not hundreds of faults */
#define RSX_LOCAL_BASE  0xC0000000ull
#define RSX_LOCAL_SIZE  0x10000000ull

extern uint8_t *vm_base;                            /* boot_main.cpp */
extern __thread ppu_context *g_active_ctx;          /* the runtime's: the PPU code this thread runs */
unsigned nx_port_images(void);                      /* of them, those that are not skip frames */
void nx_gpu_profile_report(void);                    /* gpu_dk.c: DESNX_GPU_PROFILE */
double nx_gpu_image_ms(unsigned *n);                 /* gpu_dk.c */
unsigned nx_gpu_flushes(void);                       /* gpu_dk.c: the queue's flushes since the last call */
unsigned nx_port_flips(void);                       /* nx_port_glue.c: the game's frames so far */
extern unsigned char g_vm_page_bitmap[65536 / 8];   /* runtime/spu/spu_vm_pagemap.c */

int __real_main(int argc, char **argv);
int __real_pthread_attr_setstacksize(pthread_attr_t *attr, size_t size);
int __real_setvbuf(FILE *stream, char *buf, int mode, size_t size);

/* With -Wl,--wrap=setvbuf. The runtime makes stdout unbuffered as the PPU starts
 * (ppu_loader.cpp's ppu_run), so that no line waits in a buffer when a run is killed. Here
 * stdout is the log's own stream, and newlib writes a printf to an unbuffered stream outside
 * the stream's lock: two threads at once wrote at the same offset, and moved it past a gap the
 * SD card fills with whatever its sectors held. Line buffering keeps the lock and still writes
 * each line as it ends, which is what the runtime wants. */
int __wrap_setvbuf(FILE *stream, char *buf, int mode, size_t size)
{
    if (stream && stream == nx_log_stream() && mode == _IONBF)
        return 0;   /* it stays line-buffered (nx_log.c) */
    return __real_setvbuf(stream, buf, mode, size);
}

static unsigned s_threads, s_capped;
static unsigned long long s_stack_bytes;

int __wrap_pthread_attr_setstacksize(pthread_attr_t *attr, size_t size)
{
    /* 4 MB, where the runtime asks for up to 256 (2026-12-12): the deepest any thread but the boot's went is 274 KB, an SPU
     * worker with its 260 KB context, and 23 KB for the game's own threads (DESNX_STACK_REPORT, the tunnel). At 16 MB the
     * stacks took 657 MB of the heap that the Nexus ran out of. Not 1 MB: Bink's SPU decoder overran that on Windows
     * (spu_async_pool.c). The boot's thread, the game's main one, keeps BOOT_STACK. DESNX_STACK_MB=<n>: another limit. */
    static unsigned limit;
    if (!limit) {
        const char *e = getenv("DESNX_STACK_MB");
        const int mb = e ? atoi(e) : 0;
        limit = mb >= 1 && mb <= (int)(HOST_STACK_MAX >> 20) ? (unsigned)mb << 20 : HOST_STACK_DEFAULT;
    }
    if (size > limit && size != BOOT_STACK) {
        if (__atomic_fetch_add(&s_capped, 1, __ATOMIC_RELAXED) == 0)
            nx_log("threads: a host stack of %zu MB asked for; above %u MB, %u MB is given\n", size >> 20,
                   limit >> 20, limit >> 20);
        size = limit;
    }
    const int rc = __real_pthread_attr_setstacksize(attr, size);
    if (rc == 0) {
        __atomic_fetch_add(&s_threads, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&s_stack_bytes, (unsigned long long)size, __ATOMIC_RELAXED);
    }
    return rc;
}

/* ---- crashes (nx_crash.c) ---------------------------------------------------------------- */

/* For the crash report, on the faulting thread: the PPU code it was running, if any. */
static size_t guest_context(char *out, size_t size)
{
    const ppu_context *c = g_active_ctx;
    if (!c)
        return (size_t)snprintf(out, size, "the PS3 code: none on this thread\n");
    if (!nx_crash_readable((uint64_t)(uintptr_t)c, sizeof *c))
        return (size_t)snprintf(out, size, "the PS3 code: its context at %p cannot be read\n", (const void *)c);
    size_t used = 0;
    int n = snprintf(out, size, "the PS3 code (PPU thread %llu): cia 0x%08llx, lr 0x%08llx, ctr 0x%08llx\n",
                     (unsigned long long)c->thread_id, (unsigned long long)c->cia, (unsigned long long)c->lr,
                     (unsigned long long)c->ctr);
    for (int r = 0; n > 0 && (used += (size_t)n) < size && r < 32; r += 4)
        n = snprintf(out + used, size - used, "  r%-2d 0x%016llx  r%-2d 0x%016llx  r%-2d 0x%016llx  r%-2d 0x%016llx\n",
                     r, (unsigned long long)c->gpr[r], r + 1, (unsigned long long)c->gpr[r + 1], r + 2,
                     (unsigned long long)c->gpr[r + 2], r + 3, (unsigned long long)c->gpr[r + 3]);
    return used < size ? used : size - 1;
}

/* With -Wl,--wrap=abort and --wrap=__assert_func: a report from where they were called, then
 * what they do anyway. */
void __real_abort(void) __attribute__((noreturn));
void __real___assert_func(const char *file, int line, const char *func, const char *expr) __attribute__((noreturn));

void __wrap_abort(void)
{
    nx_crash_report_here("abort()");
    __real_abort();
}

void __wrap___assert_func(const char *file, int line, const char *func, const char *expr)
{
    char why[512];
    snprintf(why, sizeof why, "assert(%s) failed, in %s, %s:%d", expr ? expr : "?", func ? func : "?",
             file ? file : "?", line);
    nx_crash_report_here(why);
    __real___assert_func(file, line, func, expr);
}

/* Something the game needs is not there: say so on the screen, and wait for + to exit. */
int nx_screen_message(const char *title, const char *text, int can_play);   /* nx_screen.c */
static int stop(const char *title, const char *text)
{
    nx_screen_message(title, text, 0);
    return 1;
}

/* Studies of two of the area's draw params (drawparam), as the game unpacked them in guest memory (2026-12-10).
 * Every 10 s the guest memory below the RSX's is searched for the bank's param: its name at +0xC, the rows' data at
 * +0x350, 64 rows (their table at +0x30: id, data offset, name offset, big-endian). A copy already changed keeps a
 * mark in the header's padding (+0x18, the name's spaces), so it is changed once. Whether the game reads the rows
 * again after the area's load is part of what the studies find out.
 *   DES_SHADOW_DIST=<percent> (default 100: untouched): SHADOW_BANK's endDist, fadeBeginDist and fadeDist
 *     (floats at +0x10, +0x18, +0x1C of a row, metres) scaled: the shadows' range.
 * (DES_DOF=0 was a study here too, DOF_BANK's farDofMul and nearDofMul made 0; Soulbrandt's des_dof instruction hook
 * already zeroes the two strengths each frame, with no search: see DES_DOF below.) */
static float be_float(const uint8_t *p) { uint32_t w; float v; memcpy(&w, p, 4); w = __builtin_bswap32(w); memcpy(&v, &w, 4); return v; }
static void be_float_put(uint8_t *p, float v) { uint32_t w; memcpy(&w, &v, 4); w = __builtin_bswap32(w); memcpy(p, &w, 4); }

static void shadow_row(uint8_t *row, int pct)
{
    static const int fields[3] = {0x10, 0x18, 0x1C};
    for (int f = 0; f < 3; f++) {
        const float v = be_float(row + fields[f]);
        if (v > 0.0f && v < 1000.0f) be_float_put(row + fields[f], v * pct / 100.0f);   /* fade -1, 9999: "none" */
    }
}

static unsigned bank_patch(const char *name, size_t len, int pct, void (*row_fn)(uint8_t *, int), unsigned *found)
{
    static const char mark[4] = "DSNX";
    unsigned patched = 0;
    *found = 0;
    for (uint32_t pg = 0; pg < 0xC0000000u >> 16; pg++) {
        if (!((g_vm_page_bitmap[pg >> 3] >> (pg & 7)) & 1)) continue;
        uint8_t *const page = (uint8_t *)vm_base + ((size_t)pg << 16);
        uint8_t *at = page, *const end = page + 0x10000 - len;
        while (at < end && (at = memmem(at, (size_t)(end - at) + len, name, len)) != NULL) {
            uint8_t *const h = at - 0xC;
            at += len;
            if (h < page) continue;   /* (its header would start on the page before) */
            {   /* the whole param, header to the last row, on mapped pages */
                const uint32_t g = (uint32_t)(h - (uint8_t *)vm_base), last = (g + 0x350 + 0x40 * 0x40) >> 16;
                if (last >= 0xC0000000u >> 16 || !((g_vm_page_bitmap[last >> 3] >> (last & 7)) & 1)) continue;
            }
            if (h[4] != 0x03 || h[5] != 0x50 || h[10] != 0x00 || h[11] != 0x40) continue;
            (*found)++;
            if (!memcmp(h + 0x18, mark, 4)) continue;
            for (int r = 0; r < 0x40; r++) {
                uint32_t off;
                memcpy(&off, h + 0x30 + r * 12 + 4, 4);
                off = __builtin_bswap32(off);
                if (off < 0x350 || off > 0x350 + 0x40 * 0x40) break;
                row_fn(h + off, pct);
            }
            memcpy(h + 0x18, mark, 4);
            patched++;
        }
    }
    return patched;
}

static void drawparam_patch(void)
{
    static int shadow = -1;
    if (shadow < 0) {
        const char *e = getenv("DES_SHADOW_DIST");
        shadow = e ? atoi(e) : 100;
        if (shadow < 1 || shadow > 1000) shadow = 100;
    }
    /* The search goes through all of guest memory, a third of a core while it runs (2026-12-10): since 2026-12-11 it
     * runs only after a draw params' file was opened (the default one at the boot, then each area's), until it has
     * scaled a param that was not yet. */
    extern unsigned g_fs_drawparam_opens;
    static unsigned seen;
    const unsigned opens = __atomic_load_n(&g_fs_drawparam_opens, __ATOMIC_RELAXED);
    if (!vm_base || shadow == 100 || opens == seen) return;
    unsigned found, n;
    if ((n = bank_patch("SHADOW_BANK", 12, shadow, shadow_row, &found)) != 0) {
        nx_log("drawparam: DES_SHADOW_DIST=%d %%: %u SHADOW_BANK params found, %u scaled now; searches stop until "
               "the next draw params' file\n", shadow, found, n);
        seen = opens;
    }
}

static void log_guest_memory(const char *when)
{
    NxGuestStats stats;
    nx_guest_stats(&stats);
    /* one write, so that no other thread's line lands inside it */
    char refused[64] = "";
    if (stats.refused)
        snprintf(refused, sizeof refused, " (the first at %#llx, result %#x)", (unsigned long long)stats.refused_at,
                 stats.refused_rc);
    nx_log("guest memory %s: %llu MB in %u mappings, %u faults answered (%u at once), %u refused%s; host stacks so far: %u, "
           "%llu MB, %u capped\n", when, (unsigned long long)(stats.mapped >> 20), stats.maps, stats.faults,
           stats.overlaps, stats.refused, refused, s_threads, s_stack_bytes >> 20, s_capped);
}

/* The log stays open: stdout and stderr are its stream, and other threads may still print.
 * The C library's exit flushes and closes it after this. */
static void at_exit(void)
{
    log_guest_memory("at the exit");
    nx_salty_close();
    nx_guest_close();
    fflush(stdout);
    nx_log_drain();
}

/* DESNX_FREEZE_DUMP=<thread name> (settings.txt, default "Havok PPU Thread" when set to 1): when no image has been drawn
 * for 20 s after some were, the guest stack of that thread, and the guest memory around every address its words name
 * (two levels, 2 KB blocks on mapped pages), go once to SD_LOG/freeze.bin as records: big-endian ea, length, bytes.
 * tools/gel.py reads it. The thread is not paused: a thread in a loop changes little of it. */
extern int ppu_thread_stack_of(const char *name, uint32_t *addr, uint32_t *size);
#define FREEZE_BLOCK   0x800u
#define FREEZE_BLOCKS  3000u
static int freeze_mapped(uint32_t ea)
{
    const uint32_t pg = ea >> 16;
    return ea >= 0x10000u && ea < 0xC0000000u && ((g_vm_page_bitmap[pg >> 3] >> (pg & 7)) & 1);
}
static void freeze_put(FILE *f, uint32_t ea, uint32_t len)
{
    const uint32_t h[2] = {__builtin_bswap32(ea), __builtin_bswap32(len)};
    fwrite(h, 4, 2, f);
    fwrite((const uint8_t *)vm_base + ea, 1, len, f);
}
static void freeze_dump(const char *name)
{
    uint32_t sa = 0, ss = 0;
    if (!ppu_thread_stack_of(name, &sa, &ss)) { nx_log("freeze: no running thread \"%s\"\n", name); return; }
    FILE *f = fopen("sdmc:/switch/demons-souls/SD_LOG/freeze.bin", "wb");
    if (!f) { nx_log("freeze: freeze.bin not opened\n"); return; }
    static uint32_t blocks[FREEZE_BLOCKS];
    unsigned n = 0;
    freeze_put(f, sa, ss);
    unsigned level_from = 0;
    for (int level = 0; level < 2; level++) {
        const unsigned level_to = n;
        /* the words to follow: the stack's at level 0, the blocks' just taken at level 1 */
        const uint32_t from_ea[1] = {sa};
        for (unsigned b = level ? level_from : 0; b < (level ? level_to : 1); b++) {
            const uint32_t base = level ? blocks[b] : from_ea[0], len = level ? FREEZE_BLOCK : ss;
            const uint8_t *p = (const uint8_t *)vm_base + base;
            for (uint32_t o = 0; o + 4 <= len && n < FREEZE_BLOCKS; o += 4) {
                uint32_t v; memcpy(&v, p + o, 4); v = __builtin_bswap32(v);
                if (v < 0x10000u || v >= 0xC0000000u) continue;
                const uint32_t blk = (v & ~(FREEZE_BLOCK - 1)) - (v & 0x400u ? 0 : FREEZE_BLOCK / 2);
                const uint32_t start = blk < 0x10000u ? 0x10000u : blk;
                if (!freeze_mapped(start) || !freeze_mapped(start + FREEZE_BLOCK - 1)) continue;
                int seen = 0;
                for (unsigned k = 0; k < n && !seen; k++) seen = blocks[k] == start;
                if (seen) continue;
                blocks[n++] = start;
            }
        }
        level_from = level_to;
    }
    for (unsigned k = 0; k < n; k++) freeze_put(f, blocks[k], FREEZE_BLOCK);
    fclose(f);
    nx_log("freeze: the stack of \"%s\" (0x%08X, 0x%X) and %u blocks of guest memory in SD_LOG/freeze.bin\n", name, sa, ss, n);
}

/* DESNX_FREEZE=1 (settings.txt): every thread's stack to SD_LOG/freeze.txt when no image was drawn for 10 s after the first
 * ones (three times at most). A thread of its own, above the game's: it sleeps, so the game's threads run as without it. */
static void *freeze_thread(void *arg)
{
    (void)arg;
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x1C);
    unsigned seen = 0, still = 0, dumps = 0;
    for (;;) {
        svcSleepThread(5ull * 1000 * 1000 * 1000);
        const unsigned made = nx_port_flips();
        still = seen && made == seen ? still + 1 : 0;
        seen = made;
        if (still >= 2 && dumps < 3) { dumps++; still = 0; nx_game_threads_dump("no image in 10 s (DESNX_FREEZE)"); }
    }
    return NULL;
}

/* Every 10 seconds: the sound, and guest memory while it changes. A game that hangs or crashes
 * never reaches the exit. */
static void *watch_thread(void *arg)
{
    (void)arg;
    NxGuestStats last = {0};
    unsigned last_threads = 0;
    NxThreadStats last_detached = {0};
    unsigned last_flips = 0;
    /* DESNX_CRASH_TEST=<seconds> (settings.txt): a write to address 8 then, on purpose, to try the
     * crash report */
    const char *crash_test = getenv("DESNX_CRASH_TEST");
    const unsigned crash_at = crash_test ? (unsigned)atoi(crash_test) : 0;
    /* DESNX_PGO_DUMP=<seconds>[,<every>] (settings.txt, a build with DESNX_PGO=gen): the lifted code's profile counters
     * to sdmc:/switch/demons-souls/pgo/ then, and again every <every> seconds if given (libgcov adds to the files
     * already there). The game is closed with HOME, which never reaches the exit that would write them. */
    const char *pgo = getenv("DESNX_PGO_DUMP");
    unsigned pgo_at = pgo ? (unsigned)atoi(pgo) : 0, pgo_every = 0;
    if (pgo && strchr(pgo, ',')) pgo_every = (unsigned)atoi(strchr(pgo, ',') + 1);
    const char *freeze = getenv("DESNX_FREEZE");
    pthread_t freeze_id;
    if (freeze && atoi(freeze) > 0 && !pthread_create(&freeze_id, NULL, freeze_thread, NULL)) pthread_detach(freeze_id);
    for (unsigned seconds = 10;; seconds += 10) {
        svcSleepThread(10ull * 1000 * 1000 * 1000);
        if (pgo_at && seconds >= pgo_at) {
            extern void __gcov_dump(void) __attribute__((weak));
            extern void __gcov_reset(void) __attribute__((weak));
            if (__gcov_dump) {
                setenv("GCOV_PREFIX", "sdmc:/switch/demons-souls", 1);
                /* libgcov makes a missing folder one component at a time from the root, "sdmc:" first, which
                 * Horizon refuses ("profiling:...:Skip"): the folder is made here. */
                mkdir("sdmc:/switch/demons-souls/pgo", 0777);
                const u64 t0 = armGetSystemTick();
                __gcov_dump();
                if (__gcov_reset) __gcov_reset();   /* the next dump adds only what came after */
                nx_log("pgo: profile written at %u s in %.1f s (DESNX_PGO_DUMP)\n", seconds,
                       (double)(armGetSystemTick() - t0) / 19200000.0);
            } else {
                nx_log("pgo: DESNX_PGO_DUMP set but this build has no profile counters (DESNX_PGO=gen)\n");
            }
            pgo_at = pgo_every ? seconds + pgo_every : 0;
        }
        if (crash_at && seconds >= crash_at) {
            nx_log("crash test: a write to address 8, on purpose (DESNX_CRASH_TEST=%u)\n", crash_at);
            fflush(stdout);
            volatile uint32_t *volatile nowhere = (volatile uint32_t *)(uintptr_t)8;
            *nowhere = 1;
        }
        /* The window's real length: writing a trace held this thread 2 s once, and 12 s were read as 10 (2026-12-23). */
        static u64 last_tick;
        const u64 tick = armGetSystemTick(), window_ns = last_tick ? armTicksToNs(tick - last_tick) : 10ull * 1000 * 1000 * 1000;
        last_tick = tick;
        const unsigned flips = nx_port_flips();
        nx_log("frames: %u in the last %.1f s, %u in all\n", flips - last_flips, window_ns / 1e9, flips);
        nx_display_late_report();
        last_flips = flips;
        static unsigned last_images, loading_flips, loading_images;
        const unsigned images = nx_port_images();
        unsigned timed;
        const double gpu_ms = nx_gpu_image_ms(&timed);
        nx_log("images: %u drawn in the last %.1f s, the GPU %.1f ms on each (%u timed)\n", images - last_images, window_ns / 1e9,
               gpu_ms, timed);
        {   /* DESNX_FREEZE_DUMP: see freeze_dump */
            static int idle, done, drew;
            const char *fz = getenv("DESNX_FREEZE_DUMP");
            if (images - last_images) { drew = 1; idle = 0; } else if (drew) idle++;
            if (fz && *fz && !done && idle >= 2) {
                done = 1;
                freeze_dump(strcmp(fz, "1") ? fz : "Havok PPU Thread");
            }
        }
        nx_log("gpu queue: %u flushes in the last 10 s\n", nx_gpu_flushes());
        {   /* the newlib heap (GPU memory blocks, host stacks, the cache in memory, every malloc): what is left */
            struct mallinfo mi = mallinfo();
            extern char *fake_heap_end;
            const unsigned long long left = (unsigned long long)(fake_heap_end - (char *)sbrk(0));
            nx_log("heap: %llu MB never taken, %llu MB in free blocks, %llu MB taken\n", left >> 20,
                   (unsigned long long)mi.fordblks >> 20, (unsigned long long)mi.uordblks >> 20);
        }
        {   /* rsxc_vertex.inc's byte counts: vertex spans, textures, write-backs by the CPU and by the GPU */
            extern unsigned long long g_rsx_copy_bytes[5];
            static unsigned long long last[5];
            unsigned long long now[5];
            for (int k = 0; k < 5; k++) now[k] = __atomic_load_n(&g_rsx_copy_bytes[k], __ATOMIC_RELAXED);
            const unsigned fr = images - last_images ? images - last_images : 1;
            nx_log("copies: MB a frame: vertex spans %.1f (%.1f of them copied the same, unwritten, a frame or two"
                   " before), textures %.1f, write-backs %.1f by the CPU, %.1f by the GPU\n",
                   (now[0] - last[0]) / 1048576.0 / fr, (now[4] - last[4]) / 1048576.0 / fr,
                   (now[1] - last[1]) / 1048576.0 / fr,
                   (now[2] - last[2]) / 1048576.0 / fr, (now[3] - last[3]) / 1048576.0 / fr);
            memcpy(last, now, sizeof last);
        }
        {   /* store cards: the held textures' checks (rsxc_texture.inc, RSX_TEX_CARDS) */
            extern unsigned g_rsx_cards_st[6];
            static unsigned last[6];
            unsigned now[6];
            for (int k = 0; k < 6; k++) now[k] = __atomic_load_n(&g_rsx_cards_st[k], __ATOMIC_RELAXED);
            nx_log("cards: texture checks in the last 10 s: %u by the cards, %u summed, %u missed;"
                   " targets: %u by the cards, %u summed, %u missed\n", now[0] - last[0],
                   now[1] - last[1], now[2] - last[2], now[3] - last[3], now[4] - last[4], now[5] - last[5]);
            memcpy(last, now, sizeof last);
        }
        {   /* RSX_SHADOW_EVERY (rsxc_record.inc): the shadow map's draws and clears left out, and kept */
            extern unsigned g_rsx_shadow_st[2];
            static unsigned last[2];
            const unsigned sk = g_rsx_shadow_st[0] - last[0], kp = g_rsx_shadow_st[1] - last[1];
            last[0] += sk; last[1] += kp;
            if (sk || kp) nx_log("shadow: in the last 10 s, %u draws and clears of the shadow map left out, %u kept\n", sk, kp);
            drawparam_patch();
        }
        {   /* a loading screen (the game draws those at 10 a second) that does not end */
            static int loading, dumped;
            const unsigned made = flips - loading_flips;
            loading_flips = flips;
            loading = made >= 95 && made <= 105 && images == loading_images ? loading + 1 : 0;
            loading_images = images;
            const char *e = getenv("DESNX_STUCK");      /* how many times 10 s, 9 by default */
            const int limit = e && atoi(e) > 0 ? atoi(e) : 9;
            if ((loading == limit || loading == limit + 1) && dumped++ < 4)
                nx_game_threads_dump("a loading screen that does not end (DESNX_STUCK)");
        }
        last_images = images;
        nx_gpu_profile_report();
        nx_game_io_report();
        nx_cache_mem_report();
        nx_game_sdl_report();
        NxThreadStats detached;
        nx_game_threads_stats(&detached);
        if (detached.freed != last_detached.freed || detached.detached != last_detached.detached ||
            detached.lost != last_detached.lost)
            nx_log("threads: %u detached ones ended and given back, %u not ended yet (at most %u at once)%s\n",
                   detached.freed, detached.detached, detached.peak,
                   detached.lost ? ", and some the list had no room for" : "");
        last_detached = detached;
        nx_game_threads_cpu_report(window_ns);
        nx_game_threads_stack_report();
        nx_alt_window();
        nx_waits_report(10ull * 1000 * 1000 * 1000);
        NxGuestStats now;
        nx_guest_stats(&now);
        if (!now.window)
            return NULL;
        if (now.maps != last.maps || now.faults != last.faults || now.refused != last.refused ||
            s_threads != last_threads) {
            char when[32];
            snprintf(when, sizeof when, "after %u s", seconds);
            log_guest_memory(when);
        }
        last = now;
        last_threads = s_threads;
    }
}

static int s_argc, s_rc;
static char **s_argv;

static void *boot_thread(void *arg)
{
    (void)arg;
    s_rc = __real_main(s_argc, s_argv);
    return NULL;
}

/* The game's language when DES_LANGUAGE names none (2026-12-23): the console's. Soulbrandt's des_region.cpp takes the PC's
 * from LANG, which nothing sets here, so a new install was in English on a French console. A language code is its tag's
 * letters ("fr", "fr-CA", "zh-TW") in eight bytes; one the disc does not have still gives English. */
static void console_language(void)
{
    u64 code = 0;
    if (getenv("LANG") || R_FAILED(setInitialize())) return;
    const Result rc = setGetSystemLanguage(&code);
    setExit();
    if (R_FAILED(rc)) { nx_log("language: the console gives none (%x)\n", rc); return; }
    char tag[sizeof code + 1] = "";
    memcpy(tag, &code, sizeof code);
    if (tag[0]) setenv("LANG", tag, 1);
    nx_log("language: the console's is %s\n", tag);
}

void nx_switch_bench(void);  /* nx_switch_bench.c */
void nx_vmx_selftest(void);  /* nx_vmx_selftest.c */
int nx_screen_shaders_run(const char *game, const char *eboot);   /* nx_screen.c; 0: the player chose to exit */
void nx_button_icons_start(const char *usrdir);                    /* nx_button_icons.cpp */

int __wrap_main(int argc, char **argv)
{
    nx_thread_pointer_set();   /* TPIDR_EL0, for the lifted SPU images (nx_game_threads.c) */
    nx_log_init(DESNX_VERSION ", build " DESNX_BUILD ", the game");
    nx_vmx_selftest();         /* ps3emu/ppu_vmx_neon.h against the lift's loops */
    /* Ryujinx with no firmware installed says 3.0.0. Below 4.0.0 libnx sends the GPU's work through a call
     * of at most 512 entries, and deko3D stops the game at the first frame with more (the character
     * creation's has 774). A console the game runs on is far past 4.0.0. */
    if (envIsNso() && hosversionBefore(4, 0, 0)) {
        nx_log("system: an emulator at firmware %u.%u.%u: 4.0.0 from here on\n", HOSVER_MAJOR(hosversionGet()),
               HOSVER_MINOR(hosversionGet()), HOSVER_MICRO(hosversionGet()));
        hosversionSet(MAKEHOSVERSION(4, 0, 0));
    }
    nx_crash_init(DESNX_VERSION ", build " DESNX_BUILD ", the game", guest_context);
    nx_vfs_init();
    nx_settings_load();     /* after the drives, so a setting may name another */
    nx_settings_args(argc, argv);
    nx_log_level();
    {
        extern int g_spurs_log;     /* nx_log.c */
        const char *e = getenv("DESNX_SPURS_LOG");
        g_spurs_log = e && atoi(e) > 0;
    }
    console_language();
    nx_cache_mem_init();    /* /dev_hdd1 in memory, unless a setting says otherwise */
    /* Soulbrandt's shader pass at the boot compiles every program in the game's shader archives for each target:
     * on the Switch it runs before the boot instead, behind the "Preparing the shaders" screen (nx_screen.c). */
    if (!getenv("DES_PRECOMPILE"))
        setenv("DES_PRECOMPILE", "0", 1);   /* (the boot's own pass: none; nx_screen.c's runs before the boot) */
    /* A true 30 (2026-12-23, the user's choice): the game's clock on every second vblank of the screen, each image held two
     * refreshes, and the game's step a whole number of refreshes (Soulbrandt's DES_VSYNC=even; nx_display.c tells it when
     * the vblanks are). A late image goes out as soon as it is done and the next one catches up: only it is shown for three.
     * Not DES_FPS=30 alone: the game's own "30FPS(NO SKIP)" counts two vblanks from each flip, so a frame a little over 33 ms
     * waits for the third, and it sat at 20 i/s for seconds at a time with a fifth of the CPU idle (DESNX_CPU_FINE,
     * 2026-12-09); nor 31, the default until today, which showed an image for one refresh about once a second. */
    if (!getenv("DES_FPS"))
        setenv("DES_FPS", "30", 1);
    if (atoi(getenv("DES_FPS")) == 30 && !getenv("DES_VSYNC"))
        setenv("DES_VSYNC", "even", 1);
    /* No camera motion blur by default (2026-12-10, the user's choice: easy GPU margin), as RPCS3's "Disable Motion
     * Blur" patch (Soulbrandt's des_motion_blur, live). Erista, still, c45: GPU 26.1 / 26.1 ms an image with it,
     * 24.0 / 24.5 without; the CPU the same. DES_MOTION_BLUR=1 in settings.txt brings it back. */
    if (!getenv("DES_MOTION_BLUR"))
        setenv("DES_MOTION_BLUR", "0", 1);
    /* DES_DOF=0 (Soulbrandt's des_dof: the depth of field's two strengths 0) leaves the blur's passes running, blended
     * at 0. Their draws are left out too (2026-12-11, rsxc_record.inc's RSX_SKIP_FP, by the guest programs' hashes,
     * traced by RSX_POST_LOG): the scene's 640x360 copy (3bd353f0, which the bloom also runs at 320x180 and 160x90)
     * and its two blurs. The composite stays: at 0 it gives the sharp scene, which the bloom then reads.
     * The bow's aim view and the Brass Telescope blur the screen's edges through the same passes, whatever DES_DOF says:
     * the "?" keeps the draws while they do (des_options.cpp's des_screen_blur_on). Without them the composite showed
     * whatever was in the blur's texture's memory.
     * On by default again since 2026-12-31 (the user's choice): 1.5 ms of GPU an image on the Erista, of 17.5 at the
     * Palace, and at 30 images a second no more late ones there. Off from 2026-12-11 until then. DES_DOF=0 takes it off.
     * DES_BLOOM=0 (a study, 2026-12-11): no bloom. Its passes after the 320x180 copy (which the exposure's 64x64
     * luminance also reads, so it stays): the bright pass b1f7bf3d, the blurs 5ed88748 and cfc47e57, the 160x90 copy;
     * the last blur's target, which the tone map (bd48771e) adds to the scene, is cleared to black in its place (!). */
    if (!getenv("DES_DOF"))
        setenv("DES_DOF", "1", 1);
    if (!getenv("RSX_SKIP_FP")) {
        char skip[256] = "";
        if (atoi(getenv("DES_DOF")) == 0)
            strcat(skip, "3bd353f0@640x360?,6b606c1c?,7744d7ec?,");
        const char *b = getenv("DES_BLOOM");
        if (b && atoi(b) == 0)
            strcat(skip, "b1f7bf3d,5ed88748,3bd353f0@160x90,cfc47e57!,");
        if (skip[0]) {
            skip[strlen(skip) - 1] = 0;
            setenv("RSX_SKIP_FP", skip, 1);
        }
    }
    nx_osk_init();          /* the PS3's on-screen keyboard as the Switch's */
    nx_game_threads_profile_start();   /* DESNX_PROFILE: the sampling profiler */
    nx_game_threads_cpu_fine_start();  /* DESNX_CPU_FINE */
    NxSystem system;
    nx_system_read(&system);
    nx_system_log(&system);
    nx_system_clocks();
    nx_salty_open();
    nx_trace_open();
    nx_switch_bench();      /* DESNX_SWITCH_BENCH */
    if (!system.application)
        return stop("The game was started as an applet",
                    "It gets too little memory that way: this is what happens from the album's homebrew menu.\n\n"
                    "Start it from its Home menu icon (forwarder), made in Sphaira with 4 CPU cores:\n"
                    "select Demon's Souls, press X, choose Install Forwarder,\n"
                    "and set CPU Cores to 4 (Advanced).");

    NxProblem wrong;
    if (nx_install_check(NX_APP_DIR, &wrong))
        return stop(wrong.title, wrong.text);
    {   /* Everything was measured with 4 cores; an emulator (no hbloader) gives 3 and is left alone.
         * DESNX_CORES_WARNING=0: never said; 2: said in any case, for a test. */
        u64 mask = 0;
        const char *e = getenv("DESNX_CORES_WARNING");
        const int want = e ? atoi(e) : !envIsNso();
        if (R_SUCCEEDED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) && mask) {
            const int cores = __builtin_popcountll(mask);
            if (cores < 4)
                nx_log("cores: only %d CPU cores (%#llx): slower than it should be; the Home menu icon must be made with 4\n",
                       cores, (unsigned long long)mask);
            if ((cores < 4 && want) || want == 2) {
                char title[96];
                snprintf(title, sizeof title, "The game has only %d CPU cores: it will be slow", cores);
                if (!nx_screen_message(title,
                        "It needs a Home menu icon (forwarder) made with 4 CPU cores. Sphaira's default is 3.\n\n"
                        "1. Exit, and delete the game's icon from the Home menu. Your saves are safe on the SD card.\n"
                        "2. In Sphaira, select Demon's Souls, press X and choose Install Forwarder.\n"
                        "3. Set CPU Cores to 4 (Advanced), then choose Create Forwarder.\n"
                        "4. Start the game from its new icon.", 1))
                    return 0;
            }
        }
    }

    uint8_t *window = nx_guest_open(g_vm_page_bitmap);
    if (!window)
        return stop("The game's memory could not be set up",
                    "Restart the console and start the game again, from its Home menu icon.\n\nIf this message comes back, open an issue with the files of\nswitch/demons-souls/SD_LOG");
    hos_guest_window(window, NX_GUEST_SIZE, nx_guest_commit);
    vm_base = window;
    atexit(at_exit);
    const uint32_t rc = nx_guest_commit(RSX_LOCAL_BASE, RSX_LOCAL_SIZE);
    if (R_SUCCEEDED(rc))
        nx_pages_report(window, RSX_LOCAL_BASE);
    if (rc)
        return stop("The game's video memory could not be set up",
                    "Restart the console and start the game again, from its Home menu icon.\n\nIf this message comes back, open an issue with the files of\nswitch/demons-souls/SD_LOG");
    log_guest_memory("at the start");

    nx_log_capture_stdout();
    /* The "Preparing the shaders" screen: the game's shader archives into deko3D's cache at the first start, then the
     * variants met in earlier sessions; before the boot, whose renderer takes the window (nx_screen.c). */
    if (!nx_screen_shaders_run(NX_GAME_DIR, EBOOT_PATH))
        return 0;
    nx_button_icons_start(NX_GAME_DIR "/PS3_GAME/USRDIR");
    static char *args[3];
    args[0] = argc > 0 && argv[0] ? argv[0] : "demonsouls_game.nro";
    args[1] = EBOOT_PATH;
    s_argc = 2;
    s_argv = args;

    pthread_t watch;
    if (pthread_create(&watch, NULL, watch_thread, NULL) == 0)
        pthread_detach(watch);
    {   /* SPU_OPS_CHECK=1 (runtime/spu/spu_ops_check.c) */
        extern void spu_ops_check_start(void);
        spu_ops_check_start();
    }

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, BOOT_STACK);
    pthread_t boot;
    int err = pthread_create(&boot, &attr, boot_thread, NULL);
    pthread_attr_destroy(&attr);
    if (err) {
        nx_log("game: the boot's thread could not start (%d)\n", err);
        return 1;
    }
    pthread_join(boot, NULL);
    nx_log("game: the boot returned %d\n", s_rc);
    return s_rc;
}

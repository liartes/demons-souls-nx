/* nx_display.c -- when the screen shows its images: Horizon's vsync event, for the frame pacing (DES_VSYNC=even,
 * third_party/soulbrandt/port/des_options.cpp: the game's clock on the screen's vblanks, each image held two of them).
 *
 * The event says that a vblank came, not when, so a thread has to be waiting for it. It takes four in a row, twice a
 * second, and keeps the one that came soonest after its place in the screen's period: a thread that wakes late only makes
 * a vblank seem late. Between two looks the number of vblanks gone by is the time over 1/60 s, rounded: no doubt, as the
 * screen is within a thousandth of 60 Hz and the looks are half a second apart.
 *
 * DESNX_PACE_LOG=1: every 300 images, how many refreshes apart they were handed to the screen.
 *
 * The images that came late are in the log in any case, with each ten-second report ("late: ..."): when, how long after
 * the one before, where the player stood, and what the game did in that time that takes long: files opened and read, bodies added to the physics
 * world (a broken object's pieces), programs still being compiled. Most of them are not seen: an image is handed over ahead
 * of its turn, and the ones waiting give it time. "seen" is how many refreshes the image before stayed too long (seen()). */
#include "nx_display.h"
#include "nx_game_io.h"
#include "nx_log.h"
#include "nx_waits.h"
#include <stdio.h>
#include <stdlib.h>
#include <switch.h>
#include <time.h>

#define NOMINAL 16666667LL      /* a sixtieth of a second, in ns */

static Thread s_thread;
static int64_t s_at;            /* a vblank's time, 0 until known; written with s_count under s_seq */
static uint32_t s_count, s_seq;

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* The display as the window opened it (libnx, nwindowGetDefault): the console, unlike Ryujinx, opens it once a process and
 * answers 0x1272 after that, and libnx keeps its number to itself (--wrap=viOpenDisplay: viOpenDefaultDisplay is in line). */
static ViDisplay s_window;
Result __real_viOpenDisplay(const char *name, ViDisplay *display);
Result __wrap_viOpenDisplay(const char *name, ViDisplay *display)
{
    const Result rc = __real_viOpenDisplay(name, display);
    if (R_SUCCEEDED(rc)) s_window = *display;
    return rc;
}

static void look(void *arg)
{
    (void)arg;
    ViDisplay display;
    Event vsync;
    Result rc = viInitialize(ViServiceType_Default), opened = 0;
    if (s_window.initialized) display = s_window;
    else if (R_SUCCEEDED(rc)) rc = opened = viOpenDefaultDisplay(&display);
    if (R_SUCCEEDED(rc)) rc = viGetDisplayVsyncEvent(&display, &vsync);
    if (R_FAILED(rc)) {
        nx_log("display: no vsync event (%x, the display %x): the clock keeps 60 Hz and its own phase\n", rc, opened);
        return;
    }
    int64_t at = 0;
    uint32_t count = 1;
    unsigned said = 0;
    for (;;) {
        int64_t best = 0, first = 0;
        eventClear(&vsync);
        for (int i = 0; i < 4; i++) {
            if (R_FAILED(eventWait(&vsync, 100000000ULL))) { best = 0; break; }
            const int64_t t = now_ns();
            if (!i) { first = best = t; continue; }
            const int64_t back = t - (t - first + NOMINAL / 2) / NOMINAL * NOMINAL;   /* as if it were the first of the four */
            if (back < best) best = back;
        }
        if (best) {
            if (at) count += (uint32_t)((best - at + NOMINAL / 2) / NOMINAL);
            at = best;
            __atomic_add_fetch(&s_seq, 1, __ATOMIC_ACQ_REL);
            __atomic_store_n(&s_at, at, __ATOMIC_RELAXED);
            __atomic_store_n(&s_count, count, __ATOMIC_RELAXED);
            __atomic_add_fetch(&s_seq, 1, __ATOMIC_RELEASE);
            if (!said++) nx_log("display: the screen's vblanks are known\n");
        }
        svcSleepThread(500000000LL);
    }
}

static int last_vblank(int64_t *ns, uint32_t *count)
{
    static int started;
    if (!started) {
        started = 1;
        /* (a priority over the game's, as it is awake a few microseconds: a wake a millisecond late would be the clock's) */
        if (R_FAILED(threadCreate(&s_thread, look, NULL, NULL, 0x4000, 0x20, -2)) || R_FAILED(threadStart(&s_thread)))
            nx_log("display: no thread for the vsync event\n");
    }
    uint32_t a, b;
    int64_t at;
    uint32_t n;
    do {
        a = __atomic_load_n(&s_seq, __ATOMIC_ACQUIRE);
        at = __atomic_load_n(&s_at, __ATOMIC_RELAXED);
        n = __atomic_load_n(&s_count, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        b = __atomic_load_n(&s_seq, __ATOMIC_RELAXED);
    } while (a != b || (a & 1));
    if (!at) return 0;
    *ns = at;
    *count = n;
    return 1;
}

/* What the renderer's clock settles on. DESNX_VBLANK_PHASE=0 (at start): nothing, and it keeps its own phase, to compare. */
int nx_display_vblank(int64_t *ns, uint32_t *count)
{
    static int say = -1;
    if (say < 0) { const char *e = getenv("DESNX_VBLANK_PHASE"); say = !(e && *e == '0'); }
    return last_vblank(ns, count) && say;
}

#define LATES 16
typedef struct { int64_t at; unsigned ms, opens, kb, bodies, shaders, seen; float p[3]; } Late;
static Mutex s_late_lock;
static Late s_late[LATES];          /* the longest ones since the last report, in no order once there are more */
static unsigned s_lates, s_lost, s_longest, s_seen, s_seen_all;
unsigned g_phys_bodies;             /* bodies added to the physics world so far (ppu_native_debris.inc) */
extern unsigned rsx_dk_waiting(void);   /* programs being compiled (rsxc_dk.c) */
extern int des_player_xyz(float *x, float *y, float *z);    /* des_options.cpp: 0 with no player */

static int s_ahead;                 /* refreshes the last image has to wait for its turn: what a late one after it may lose unseen */

static int64_t s_phase;             /* ns the game's clock ticks after the screen's vblanks */
static int s_known;                 /* the vblanks are (seen) */
static int s_extra;                 /* refreshes the images were held over their due, for the game's step */
static int64_t s_margin;            /* ns the images come before their turn, smoothed */

/* The images kept a steady time ahead of their turn on the screen (DESNX_MARGIN, in ms; 0: whatever comes of the late ones):
 * the game's clock ticks 1 ms sooner or later an image until they are. An image late by less than that is not seen. The cost
 * is as much delay between the pad and the screen; it used to be anything between 5 and 55 ms, by chance. */
static void keep_ahead(int64_t margin)
{
    static int64_t target = -1;
    if (target < 0) { const char *e = getenv("DESNX_MARGIN"); target = (e ? atoi(e) : 38) * 1000000LL; }
    s_margin += (margin - s_margin) / 5;
    if (!target) return;
    int64_t p = s_phase;
    if (s_margin < target - 4000000) p -= 1000000;
    else if (s_margin > target + 4000000) p += 1000000;
    if (p <= -NOMINAL) p += NOMINAL;
    else if (p >= NOMINAL) p -= NOMINAL;
    __atomic_store_n(&s_phase, p, __ATOMIC_RELAXED);
}

/* boot_main.cpp's vblank clock; des_options.cpp's frame step: the game moves by the time its images are on the screen. */
long long ps3_vblank_phase(void) { return __atomic_load_n(&s_phase, __ATOMIC_RELAXED); }
int ps3_display_extra(void) { return s_known ? __atomic_exchange_n(&s_extra, 0, __ATOMIC_RELAXED) : -1; }

/* The image handed over at t goes on the screen at the first vblank after it, once the one before has had its `due` refreshes:
 * how many refreshes it is late there. (The end of its drawing is not known here: a little under the truth.) */
static unsigned seen(int64_t t, unsigned due)
{
    static int64_t on;      /* the vblank at which the last image goes on the screen */
    int64_t at;
    uint32_t count;
    s_known = last_vblank(&at, &count);
    if (!s_known) return 0;
    int64_t d = t - at, first = count + (d >= 0 ? d / NOMINAL : -((-d + NOMINAL - 1) / NOMINAL)) + 1;
    const int64_t want = on + due;
    const unsigned k = on && first > want && first - want < 600 ? (unsigned)(first - want) : 0;
    if (on) keep_ahead(at + ((k ? first : want > first + 600 ? first : want) - count) * NOMINAL - t);
    if (k) __atomic_fetch_add(&s_extra, (int)k, __ATOMIC_RELAXED);
    s_ahead = !on || first > want ? 0 : want - first > 9 ? 9 : (int)(want - first);
    on = !on || first > want ? first : want > first + 2 * (int64_t)due ? first + 2 * (int64_t)due : want;   /* (two wait at most) */
    return k;
}

/* An image handed to the screen at t, k refreshes after the one before. */
static void late(int64_t t, int64_t before, int64_t k, unsigned interval)
{
    static unsigned opens, bodies;
    static uint64_t bytes;
    static int64_t player_since;
    static unsigned images;
    if (!(images++ & 31)) {
        float x[3];
        if (!des_player_xyz(&x[0], &x[1], &x[2])) player_since = 0;
        else if (!player_since) player_since = t;
    }
    unsigned o;
    uint64_t b;
    nx_game_io_counts(&o, &b);
    const unsigned p = __atomic_load_n(&g_phys_bodies, __ATOMIC_RELAXED), due = interval > 2 ? interval : 2;
    const unsigned on_screen = seen(t, due);
    if (k > due || on_screen) {
        const unsigned ms = (unsigned)((t - before) / 1000000);
        float at_p[3] = {0};
        static int64_t lost_since;
        static unsigned lost;
        des_player_xyz(&at_p[0], &at_p[1], &at_p[2]);
        if (t - lost_since > 1000000000) { lost_since = t; lost = 0; }
        const unsigned gone = k > due ? (unsigned)(k - due) : 0;
        lost += on_screen;
        if (lost >= 2 && player_since && t - player_since > 15000000000) nx_trace_late();   /* (not as an area comes in) */
        mutexLock(&s_late_lock);
        unsigned at = s_lates;
        if (at >= LATES) {      /* full: in the place of the shortest */
            at = 0;
            for (unsigned i = 1; i < LATES; i++)
                if (s_late[i].ms < s_late[at].ms) at = i;
        }
        if (s_lates < LATES || ms > s_late[at].ms)
            s_late[at] = (Late){t, ms, o - opens, (unsigned)((b - bytes) >> 10), p - bodies, rsx_dk_waiting(), on_screen,
                                  {at_p[0], at_p[1], at_p[2]}};
        s_lates++;
        s_lost += gone;
        s_seen += on_screen;
        s_seen_all += on_screen;
        if (ms > s_longest) s_longest = ms;
        mutexUnlock(&s_late_lock);
    }
    opens = o;
    bytes = b;
    bodies = p;
}

void nx_display_late_report(void)
{
    Late l[LATES];
    mutexLock(&s_late_lock);
    const unsigned n = s_lates, lost = s_lost, longest = s_longest, on_screen = s_seen;
    for (unsigned i = 0; i < n && i < LATES; i++) l[i] = s_late[i];
    s_lates = s_lost = s_longest = s_seen = 0;
    mutexUnlock(&s_late_lock);
    if (!n) return;
    for (unsigned i = 1; i < n && i < LATES; i++)       /* back in the order they came */
        for (unsigned j = i; j && l[j].at < l[j - 1].at; j--) { const Late x = l[j]; l[j] = l[j - 1]; l[j - 1] = x; }
    char line[2100];
    size_t used = 0;
    const int64_t now = now_ns();
    for (unsigned i = 0; i < n && i < LATES && used < sizeof line; i++)
        used += (size_t)snprintf(line + used, sizeof line - used, "%s%u ms %.1f s ago (%u files, %u KB, %u bodies, %u shaders) at %.1f %.1f %.1f seen %u",
                                 i ? ", " : "", l[i].ms, (now - l[i].at) / 1e9, l[i].opens, l[i].kb, l[i].bodies, l[i].shaders,
                                 l[i].p[0], l[i].p[1], l[i].p[2], l[i].seen);
    nx_log("late: %u images, %u refreshes lost, the longest %u ms, %u refreshes seen: %s%s\n", n, lost, longest, on_screen, line, n > LATES ? ", ..." : "");
}

void nx_display_presented(unsigned interval)
{
    static int on = -1;
    static int64_t last;
    static unsigned n, apart[5];
    if (on < 0) { const char *e = getenv("DESNX_PACE_LOG"); on = e && atoi(e) > 0; }
    const int64_t t = now_ns();
    const int64_t k = last ? (t - last + NOMINAL / 2) / NOMINAL : 0;
    late(t, last, k, interval);
    if (last && on) {
        static char each[301];
        static unsigned was_seen;
        mutexLock(&s_late_lock);
        const unsigned v = s_seen_all - was_seen;
        was_seen = s_seen_all;
        mutexUnlock(&s_late_lock);
        each[n] = v ? (char)(v > 26 ? 'Z' : 'A' + v - 1) : (char)('0' + s_ahead);
        apart[k < 1 ? 0 : k > 4 ? 4 : k]++;
        if (++n == 300) {
            nx_log("display: 300 images (each held %u refreshes or more): %u came 1 refresh after the one before or sooner, %u two, "
                   "%u three, %u more\n", interval, apart[0] + apart[1], apart[2], apart[3], apart[4]);
            nx_log("display: %d ms ahead of their turn, the clock %d ms after the vblanks; refreshes ahead, each (A: seen one late, B: two...): %.300s\n", (int)(s_margin / 1000000), (int)(s_phase / 1000000), each);
            n = 0;
            for (int i = 0; i < 5; i++) apart[i] = 0;
        }
    }
    last = t;
}

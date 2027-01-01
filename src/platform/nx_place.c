/* nx_place.c -- which threads go first, and on which cores (DESNX_PLACE in settings.txt).
 *
 * "name=priority[@cores],...": 28 is the highest priority, 59 the lowest and the only one shared by time; cores is a mask
 * (7: the game's three, 8: the system's, where the process may). The names are the game's own for its threads, RSX (the
 * command list and the renderer), vblank, vpj and tcj (the renderer's helpers) and spu<n> for an SPU image. */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "nx_log.h"
#include "nx_place.h"

/* By default the three heaviest threads -- the game's HighGraphics, SPU image 2 and the RSX thread (the command list
 * and the renderer) -- stay off core 3, the system's, which a forwarder may now give the process: there they took
 * the core from the system's own services, the sound's among them. The synth (SPU image 11) may use all four: alone
 * on core 3 (spu11=59@8, 2 ms of CPU a frame less) it made the sound skip, by ear and in the log (1-2 buffers short
 * of sound a pass, 0 before; 2026-12-09). Where the process may not use core 3 the kernel refuses the mask
 * ("refused" in the log) and the thread stays where it was. A priority of 0 leaves the thread's own. A rule of
 * DESNX_PLACE for the same name replaces the default one; the others stay. */
/* movie (sail_movie.cpp's reader and FFmpeg's threads, while a movie plays): off core 3 too. */
/* dkprep (rsxc_dk.c's shader preparation at the start): the lowest priority, any core. FRAME_PLACES: frame_place, below. */
#define DEFAULT_PLACES "HighGraphics=0@7,spu2=0@7,RSX=0@7,spu11=0@15,movie=0@7,dkprep=59@15,spu10=58"
#define FRAME_PLACES "PPUMain=58,ChrInsManThread::Thread=58,ChrProxyThreadMan::Thread=58,Havok PPU Thread=58"

static __thread s32 t_before;           /* the priority before a place was taken, 0: none was */
static __thread s32 t_core_before = -3; /* the ideal core and mask before a place set them; -3: none did */
static __thread u64 t_mask_before;

static const char *rule_in(const char *e, const char *name)
{
    const size_t n = strlen(name);
    while (e && *e) {
        if (!strncmp(e, name, n) && e[n] == '=')
            return e + n + 1;
        e = strchr(e, ',');
        if (!e)
            break;
        e++;
    }
    return NULL;
} static const char *frame_place(const char *name);
static const char *rule_for(const char *name)
{
    const char *r = rule_in(getenv("DESNX_PLACE"), name);
    return r || (r = rule_in(DEFAULT_PLACES, name)) ? r : frame_place(name);
}

/* "thread: <n> is <name>", once for each name a thread takes (an SPU worker runs several images): n is the
 * thread's number in DESNX_TRACE, which tools/chemin.py names with it. At most 8 names a thread, 400 lines. */
static void say_name(const char *name)
{
    static __thread char t_names[8][16];
    static u32 lines;
    for (int i = 0; i < 8; i++) {
        if (!strncmp(t_names[i], name, sizeof t_names[i] - 1))
            return;
        if (!t_names[i][0]) {
            snprintf(t_names[i], sizeof t_names[i], "%s", name);
            if (__atomic_fetch_add(&lines, 1, __ATOMIC_RELAXED) < 400)
                nx_log("thread: %u is %s\n", (u32)(uintptr_t)pthread_self(), name);
            return;
        }
    }
}

/* Two settings against each other in one pass, for tests. Each start of the game has its own pace (45.3 to 46.9 images a second
 * at the Palace with nothing changed), so passes that differ hide less than an image a second; the log's 10 s windows of one pass
 * agree within 0.3. DESNX_ALT_PLACE=<rules as in DESNX_PLACE>: every other window these threads (the game's own, not the SPU
 * images) have these priorities, theirs in between; 1: FRAME_PLACES. DESNX_ALT=<NAME>=<a>|<b>: a setting read live (PS3_KNOB) is a, then b; with both
 * set it changes every second window, so the four pairs come round. "alt:" in the log says what the window after it has. */
static const char *alt_places(void)
{
    const char *e = getenv("DESNX_ALT_PLACE");
    return e && !strcmp(e, "1") ? FRAME_PLACES : e;
}
static struct { char name[32]; Handle thread; s32 own; } s_alt[16];
static Mutex s_alt_lock;
static void alt_thread(const char *name)
{
    if (!rule_in(alt_places(), name))
        return;
    mutexLock(&s_alt_lock);
    for (u32 i = 0; i < 16; i++)
        if (!s_alt[i].name[0] || !strncmp(s_alt[i].name, name, sizeof s_alt[i].name - 1)) {   /* (the name again: a new thread) */
            snprintf(s_alt[i].name, sizeof s_alt[i].name, "%s", name);
            s_alt[i].thread = threadGetCurHandle();
            svcGetThreadPriority(&s_alt[i].own, CUR_THREAD_HANDLE);
            break;
        }
    mutexUnlock(&s_alt_lock);
}
void nx_alt_window(void)
{
    static u32 window;
    const char *rules = alt_places(), *v = getenv("DESNX_ALT");
    const bool places = rules && *rules;
    const char *eq = v ? strchr(v, '=') : NULL, *bar = eq ? strchr(eq, '|') : NULL;
    if (!places && !bar)
        return;
    window++;
    u32 moved = 0, refused = 0;
    if (places) {
        mutexLock(&s_alt_lock);
        for (u32 i = 0; i < 16 && s_alt[i].name[0]; i++) {
            const char *r = rule_in(rules, s_alt[i].name);
            const u32 prio = r && (window & 1) ? (u32)strtoul(r, NULL, 10) : (u32)s_alt[i].own;
            if (prio >= 28 && prio <= 59) {
                if (R_FAILED(svcSetThreadPriority(s_alt[i].thread, prio))) refused++; else moved++;
            }
        }
        mutexUnlock(&s_alt_lock);
    }
    const u32 side = window >> places & 1;
    if (bar) {
        char name[64], value[64];
        snprintf(name, sizeof name, "%.*s", (int)(eq - v), v);
        if (side) snprintf(value, sizeof value, "%s", bar + 1); else snprintf(value, sizeof value, "%.*s", (int)(bar - eq - 1), eq + 1);
        setenv(name, value, 1);
        extern void ps3_env_bump(void);     /* (the live settings look again; setenv alone does not tell them) */
        ps3_env_bump();
    }
    nx_log("alt: place %d (%u threads, %u refused), setting %d\n", places ? (int)(window & 1) : -1, moved, refused, bar ? (int)side : -1);
}

void nx_place(const char *name)
{
    if (!name)
        return;
    say_name(name);
    alt_thread(name);
    const char *r = rule_for(name);
    if (!r) {
        if (t_before) {                 /* (an SPU worker that goes on to another image) */
            svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)t_before);
            t_before = 0;
        }
        if (t_core_before != -3) {      /* ...and its cores */
            svcSetThreadCoreMask(CUR_THREAD_HANDLE, t_core_before, t_mask_before);
            t_core_before = -3;
        }
        return;
    }
    char *end;
    const u32 prio = (u32)strtoul(r, &end, 10);
    u32 mask = 0;
    if (*end == '@')
        mask = (u32)strtoul(end + 1, NULL, 0);
    s32 now = 59;
    svcGetThreadPriority(&now, CUR_THREAD_HANDLE);
    Result a = 0, b = 0;
    if (prio >= 28 && prio <= 59 && (s32)prio != now) {
        if (!t_before)
            t_before = now;
        a = svcSetThreadPriority(CUR_THREAD_HANDLE, prio);
    }
    if (mask && t_core_before == -3) {
        s32 core = -1;
        u64 m = 0;
        if (R_SUCCEEDED(svcGetThreadCoreMask(&core, &m, CUR_THREAD_HANDLE))) {
            t_core_before = core;
            t_mask_before = m;
        }
    }
    if (mask)
        b = svcSetThreadCoreMask(CUR_THREAD_HANDLE, mask & (mask - 1) ? -1 : __builtin_ctz(mask), mask);
    static u32 said;
    if (__atomic_fetch_add(&said, 1, __ATOMIC_RELAXED) < 40)
        nx_log("place: %s at %u%s%s\n", name, prio >= 28 && prio <= 59 ? prio : (u32)now,
               mask ? ", its cores set" : "", R_FAILED(a) || R_FAILED(b) ? ": refused" : "");
}

void nx_place_spu(int image)
{
    char name[16];
    snprintf(name, sizeof name, "spu%d", image);
    nx_place(name);
}

/* The kernel's address arbitration, for a lock-free sleep and wake (rsxc_vertex.inc's vertex workers): sleep while
 * the 32-bit word at `a` still holds `v`; wake every thread sleeping on `a`. Through nx_waits.c, which writes them in a
 * trace: until 2026-12-22 they went straight to the kernel, so a DESNX_TRACE showed an SPU worker asleep between two jobs
 * as one that was ready and had no core (16 of the 43.7 ms of k13's critical path). */
int  nx_word_wait(int *word, int value, int64_t ns);    /* nx_waits.c */
void nx_word_wake(int *word, int count);
void nx_addr_wait(volatile int32_t *a, int32_t v)
{
    nx_word_wait((int *)a, v, -1);
}
void nx_addr_wake_all(volatile int32_t *a)
{
    nx_word_wake((int *)a, -1);
}
/* For plat_event on Horizon (plat_posix.c): sleep while *a == v, at most ns nanoseconds (-1: no limit); wake one. */
void nx_addr_wait_ns(volatile int32_t *a, int32_t v, int64_t ns)
{
    nx_word_wait((int *)a, v, ns);
}
void nx_addr_wake_one(volatile int32_t *a)
{
    nx_word_wake((int *)a, 1);
}

/* The four threads that make an image one after the other: the main thread, then the physics', the characters', their
 * moves'. They go first (FRAME_PLACES): at 30 images a second they are 30 ms of the 33, and where a part of an area comes in
 * they waited 3.5 ms for a core, image after image (Erista, 2026-12-24). At 60 it cost an image a second on 2026-12-22, when
 * HighGraphics and SPU image 2 were the longest; since they are lighter this chain is, and 3.4 ms of its 21.7 were wake-ups
 * behind threads that had time to spare. Erista, 2026-12-31, both ways in one pass (nx_alt_window): the Palace 46.3 -> 48.2
 * images a second, Phalange 36.2 -> 39.1, the Tunnel the same (the GPU's limit there). DESNX_PLACE=PPUMain=0,... : not first. */
static const char *frame_place(const char *name)
{
    return rule_in(FRAME_PLACES, name);
}

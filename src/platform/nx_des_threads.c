/* nx_des_threads.c -- the host side of tools/thread_patch.py: two of the game's thread splits, made for the PS3's
 * two PPU threads and six SPUs, changed for the Switch's cores. Each has its switch in settings.txt. */
#include <stdint.h>
#include <stdlib.h>

#include "nx_log.h"

static int setting(const char *name, int otherwise)
{
    const char *e = getenv(name);
    return e && *e ? atoi(e) : otherwise;
}

/* DES_FXHG_INLINE: FXHGDrawEntityTracer's work done by HighGraphics, which only waited for it. The thread gives its
 * object and its worker as it starts, and takes them back as it ends (0, 0); HighGraphics asks for the worker of the
 * object it has, and kicks the thread as before when it gets 0. One such object in the game, four places for safety.
 * Erista, the tunnel, 2026-12-12: 102.3 ms of CPU an image against 104.1; the 2.7 to 4 ms an image that HighGraphics
 * waited for it are gone from the critical path (tools/chemin.py), but HighGraphics then waits as long for SPU image 2:
 * no more images. DES_FXHG_INLINE=0: the game's way. */
#define TRACERS 4
static uint64_t s_tracer[TRACERS];      /* object << 32 | worker */
static __thread unsigned t_tracer;      /* this thread's place + 1 */

void desnx_fxhg_worker(uint32_t obj, uint32_t worker)
{
    if (!obj) {
        if (t_tracer)
            __atomic_store_n(&s_tracer[t_tracer - 1], 0, __ATOMIC_RELEASE);
        t_tracer = 0;
        return;
    }
    const int on = setting("DES_FXHG_INLINE", 1);
    nx_log("threads: FXHGDrawEntityTracer's work %s\n", on ? "in HighGraphics (DES_FXHG_INLINE)" : "in its own thread");
    if (!on)
        return;
    for (unsigned i = 0; i < TRACERS; i++) {
        uint64_t none = 0;
        if (__atomic_compare_exchange_n(&s_tracer[i], &none, (uint64_t)obj << 32 | worker, 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            t_tracer = i + 1;
            return;
        }
    }
}

uint32_t desnx_fxhg_worker_of(uint32_t obj)
{
    for (unsigned i = 0; i < TRACERS; i++) {
        const uint64_t v = __atomic_load_n(&s_tracer[i], __ATOMIC_ACQUIRE);
        if (v && (uint32_t)(v >> 32) == obj)
            return (uint32_t)v;
    }
    return 0;
}

/* DES_HAVOK_TASKS=1..6: the SPU tasks of each physics step and character step, instead of the game's 4. Asked once, as
 * the physics makes their buffers and the list of ends it waits for, all from this count. 2 by default: each task loads
 * its 256 KB and looks at the job queue for itself. Erista, the tunnel, 2026-12-12, ms of CPU an image: 4 tasks 104.1,
 * 3 101, 2 100, 1 98-99. DES_HAVOK_TASKS=0: the game's 4. */
uint8_t desnx_havok_tasks(uint8_t asked)
{
    const int n = setting("DES_HAVOK_TASKS", 2);
    const uint8_t given = n >= 1 && n <= 6 ? (uint8_t)n : asked;
    nx_log("threads: Havok's SPU tasks: %u asked, %u given\n", asked, given);
    return given;
}

/* DES_CHR_INLINE=<n>: how many of the character step's SPU tasks (DES_HAVOK_TASKS of them) run on the thread that
 * starts them, which only waited for them: 0 none, 1 the first, 2 both, and the step then wakes no worker.
 * 1 by default: Erista, Palace, series k12 (2026-12-21), 157.9 ms of CPU an image against 160.8 with 0, same i/s.
 * DES_PC_INLINE=<n>: the same for the main thread's own step (the player's animation), 0 by default.
 * (what: 1 before the tasks are started, 0 after, 2 before the wait; 3 and 4: 1 and 2 of the main thread's step.) */
void spu_workload_keep(int n);      /* spu_workload.c */
int spu_workload_keep_run(void);

void desnx_chr_tasks(int what)
{
    static int n = -1, main_n = -1;
    if (n < 0) {
        main_n = setting("DES_PC_INLINE", 0);
        n = setting("DES_CHR_INLINE", 1);
        nx_log("threads: the characters' SPU tasks: %d on the thread that starts them (DES_CHR_INLINE), %d of the main "
               "thread's (DES_PC_INLINE)\n", n, main_n);
    }
    if (what == 2 || what == 4) {
        static int said[2];
        const int ran = spu_workload_keep_run(), k = what == 4;    /* (nothing kept: nothing to do) */
        if (ran > said[k])
            nx_log("threads: the %s step ran %d of its SPU tasks itself\n", k ? "main thread's" : "characters'", said[k] = ran);
    } else
        spu_workload_keep(what == 1 ? n : what == 3 ? main_n : 0);
}

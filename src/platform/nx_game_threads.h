/* nx_game_threads.h -- detached threads in the game (nx_game_threads.c). */

#ifndef NX_GAME_THREADS_H
#define NX_GAME_THREADS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned detached;          /* detached threads not ended yet, or not joined yet */
    unsigned freed;             /* detached threads that ended and were given back */
    unsigned peak;              /* the most detached threads at once */
    unsigned lost;              /* detached threads the list had no room for: never given back */
} NxThreadStats;

void nx_game_threads_stats(NxThreadStats *out);

/* The calling thread's thread pointer into TPIDR_EL0 too (the lifted SPU images read it there) */
void nx_thread_pointer_set(void);

/* DESNX_CPU_REPORT=1: the busiest threads over the last window_ns, in the log */
void nx_game_threads_cpu_report(uint64_t window_ns);

/* DESNX_STACK_REPORT=1: how deep each thread's stack has been, every 30 s */
void nx_game_threads_stack_report(void);

/* Every thread's stack in the log (a game that has stopped) */
void nx_game_threads_dump(const char *why);

/* DESNX_PROFILE=1: sample the busiest threads' pc and lr into SD_LOG/profile/<n>.bin */
void nx_game_threads_profile_start(void);
void nx_game_threads_cpu_fine_start(void);   /* DESNX_CPU_FINE=<ms>: each thread's share every <ms> */

#ifdef __cplusplus
}
#endif

#endif /* NX_GAME_THREADS_H */

/* nx_sync.c -- the Win32 locks of win32_compat.h on the kernel's own primitives.
 *
 * As pthread objects an SRWLOCK was a mutex, a condition variable and counters, and a CONDITION_VARIABLE the same
 * beside it. Nothing then told the kernel who held the lock: a thread that waited for one lent its priority to
 * nobody, and with three full cores the renderer waited up to 20 ms for a worker that had lost its core. And
 * a wake under the lock woke a thread only for it to wait again, for the lock.
 *
 * An SRWLOCK (8 bytes, zero when free) is a libnx Mutex, which the kernel knows the holder of, and a count of
 * readers. A writer keeps the mutex and waits for the readers inside to leave; a reader only takes it to come in.
 * A CONDITION_VARIABLE is a libnx CondVar waited on with that same mutex: the kernel hands the mutex on with the wake. */

#include <stdbool.h>
#include <stdint.h>

#include <switch.h>

#include "../../third_party/ps3recomp/runtime/platform/nx_sync.h"

typedef struct {
    Mutex m;
    u32 readers;
} Srw;

_Static_assert(sizeof(Srw) == 8, "an SRWLOCK is a pointer's size");

static void readers_out(Srw *s)         /* (with s->m held: none comes in) */
{
    for (int i = 0; __atomic_load_n(&s->readers, __ATOMIC_ACQUIRE); i++) {
        if (i < 64)
            __asm__ volatile("yield");
        else
            svcSleepThread(20000);
    }
}

void nx_srw_lock(void *l)
{
    Srw *s = l;
    mutexLock(&s->m);
    readers_out(s);
}

void nx_srw_unlock(void *l)
{
    mutexUnlock(&((Srw *)l)->m);
}

int nx_srw_trylock(void *l)
{
    Srw *s = l;
    if (!mutexTryLock(&s->m))
        return 0;
    if (!__atomic_load_n(&s->readers, __ATOMIC_ACQUIRE))
        return 1;
    mutexUnlock(&s->m);
    return 0;
}

void nx_srw_lock_shared(void *l)
{
    Srw *s = l;
    mutexLock(&s->m);
    __atomic_fetch_add(&s->readers, 1, __ATOMIC_ACQUIRE);
    mutexUnlock(&s->m);
}

void nx_srw_unlock_shared(void *l)
{
    __atomic_fetch_sub(&((Srw *)l)->readers, 1, __ATOMIC_RELEASE);
}

int nx_srw_trylock_shared(void *l)
{
    Srw *s = l;
    if (!mutexTryLock(&s->m))
        return 0;
    __atomic_fetch_add(&s->readers, 1, __ATOMIC_ACQUIRE);
    mutexUnlock(&s->m);
    return 1;
}

static u64 timeout_ns(uint32_t ms)
{
    return ms == 0xFFFFFFFFu ? UINT64_MAX : (u64)ms * 1000000ull;
}

int nx_cv_wait_srw(void *c, void *l, uint32_t ms, int shared)
{
    Srw *s = l;
    if (shared) {       /* out as a reader, with the mutex, so that no writer's wake is missed */
        mutexLock(&s->m);
        __atomic_fetch_sub(&s->readers, 1, __ATOMIC_RELEASE);
    }
    const Result rc = condvarWaitTimeout((CondVar *)c, &s->m, timeout_ns(ms));
    if (shared) {
        __atomic_fetch_add(&s->readers, 1, __ATOMIC_ACQUIRE);
        mutexUnlock(&s->m);
    } else {
        readers_out(s);
    }
    return R_SUCCEEDED(rc);
}

int nx_cv_wait_cs(void *c, void *cs, uint32_t ms)
{
    nx_critical_section *r = cs;
    const u32 count = r->count;
    r->count = 0;
    const Result rc = condvarWaitTimeout((CondVar *)c, (Mutex *)&r->lock, timeout_ns(ms));
    r->count = count;
    return R_SUCCEEDED(rc);
}

void nx_cv_wake(void *c, int all)
{
    if (all)
        condvarWakeAll((CondVar *)c);
    else
        condvarWakeOne((CondVar *)c);
}

_Static_assert(sizeof(RMutex) == sizeof(nx_critical_section), "win32_compat.h's CRITICAL_SECTION");

void nx_cs_lock(void *cs)    { rmutexLock(cs); }
void nx_cs_unlock(void *cs)  { rmutexUnlock(cs); }
int nx_cs_trylock(void *cs)  { return rmutexTryLock(cs); }

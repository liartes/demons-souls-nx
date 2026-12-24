/* nx_waits.c -- who waits, how often and how long (DESNX_WAITS=1, settings.txt).
 *
 * A thread that waits costs nothing; one that wakes thousands of times a second to wait again costs
 * the kernel's work each time, and a sampling profile shows only "in svcWaitProcessWideKeyAtomic".
 * With -Wl,--wrap on the waits that have a time limit (condition variables, sleeps and yields), this
 * counts them by call stack: every 10 s, the stacks with the most waits, with their mean length and
 * how many came back within 50 us. Off, each costs a load and a branch.
 * tools/waits_report.py names the addresses.
 */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "nx_log.h"
#include "nx_paths.h"
#include "nx_waits.h"

#define DEPTH 7
#define SLOTS 2048u

typedef struct {
    u64 key;
    u32 at[DEPTH];
    u32 kind;
    u64 count, ticks, asked, quick, asked_max;
} Site;

static Site s_site[SLOTS];
static Mutex s_lock;
static int s_on = -1;
extern void _start(void);

static bool on(void)
{
    if (s_on < 0) {
        const char *e = getenv("DESNX_WAITS");
        s_on = e && *e && *e != '0';
    }
    return s_on > 0;
}

/* kind: 0 a condition variable, 1 a sleep, 2 a yield (a sleep of 0 or less) */
static void note(u32 kind, u64 asked, u64 ticks, const u64 *fp)
{
    u32 at[DEPTH] = {0};
    u64 key = kind + 1;
    const u64 sp = (u64)(uintptr_t)&at;
    for (int i = 0; i < DEPTH; i++) {
        const u64 f = (u64)(uintptr_t)fp;
        if ((f & 7) || f < sp || f > sp + (1u << 20))      /* (the frames above are this thread's) */
            break;
        const u64 lr = fp[1];
        if (!lr)
            break;
        at[i] = (u32)(lr - (u64)(uintptr_t)&_start);
        key = (key ^ at[i]) * 0x100000001b3ull;
        fp = (const u64 *)(uintptr_t)fp[0];
    }
    mutexLock(&s_lock);
    for (u32 k = 0; k < SLOTS; k++) {
        Site *s = &s_site[(key + k) % SLOTS];
        if (s->key && s->key != key)
            continue;
        if (!s->key) {
            s->key = key;
            s->kind = kind;
            memcpy(s->at, at, sizeof at);
        }
        s->count++;
        s->ticks += ticks;
        s->asked += asked > 1000000000ull ? 1000000000ull : asked;
        if (asked > s->asked_max) s->asked_max = asked;
        if (ticks < armNsToTicks(50000)) s->quick++;
        break;
    }
    mutexUnlock(&s_lock);
}

/* ---- the trace ---------------------------------------------------------------------------
 *
 * DESNX_TRACE=<start>:<ms> (settings.txt): from <start> seconds after the start, for <ms>, every wait,
 * wake-up, lock, sleep, service call and frame of every thread, in memory, then SD_LOG/trace.bin.
 * tools/chemin.py walks each frame backwards from its flip: the run before it, what that thread had
 * waited for, the thread that woke it, and so on to the flip before. Each event has the thread's own
 * CPU ticks, so a run's time off the CPU (another thread had the core) shows too.
 *
 * DESNX_TRACE=late: for a player who meets a slow moment that no script reaches. The events go round in memory (some 20 s of
 * them) until nx_trace_late (nx_display.c) says that images are being lost; 1.5 s later it stops, and the log's thread
 * writes SD_LOG/trace_<n>.bin and starts again, six times at most. */
enum { EV_COND, EV_SIGNAL, EV_LOCK, EV_UNLOCK, EV_SLEEP, EV_EVENT, EV_IPC, EV_FLIP, EV_PRESENT, EV_JOB };
/* rc's high byte: 1 + the core the thread is on when the event is written (after a wait: the core it resumed on). EV_JOB: an
 * async SPU job, from its start to its end on a worker (or on the thread that kept it); what = the image | the thread that
 * dispatched it << 32, cpu = the worker's ticks during the job, at[0] = ticks from the dispatch to the start (~0u: unknown). */

typedef struct {
    u64 from, to;       /* system ticks */
    u64 cpu;            /* the thread's ticks as it began to wait */
    u64 what;           /* the key, the lock, or the time asked */
    u32 thread;
    u16 kind, rc;       /* rc: 1 the wait ran out of time */
    u32 at[10];
} TrEvent;

#define EVENTS (1u << 18)
static TrEvent *s_ev;
static u32 s_nev;
static u64 s_tr_from, s_tr_to;
static bool s_tr_on, s_tr_done, s_tr_ring;
static unsigned s_tr_files;
#define TRACE_FILES 6

/* Where event n goes: round and round with DESNX_TRACE=late, else nowhere (NULL) once the room is used. */
static TrEvent *slot(u32 n)
{
    return n < EVENTS ? &s_ev[n] : s_tr_ring ? &s_ev[n & (EVENTS - 1)] : NULL;
}

void nx_trace_open(void)
{
    const char *e = getenv("DESNX_TRACE");
    unsigned from, ms;
    s_tr_ring = e && !strcmp(e, "late");
    if (!s_tr_ring && (!e || sscanf(e, "%u:%u", &from, &ms) != 2))
        return;
    s_ev = malloc(sizeof(TrEvent) * EVENTS);
    if (!s_ev)
        return;
    s_tr_from = armGetSystemTick() + (s_tr_ring ? 0 : armNsToTicks(from * 1000000000ull));
    s_tr_to = s_tr_ring ? UINT64_MAX : s_tr_from + armNsToTicks(ms * 1000000ull);
    __atomic_store_n(&s_tr_on, true, __ATOMIC_RELEASE);
}

static inline bool tracing(u64 now)
{
    return __atomic_load_n(&s_tr_on, __ATOMIC_ACQUIRE) && now >= s_tr_from && now < __atomic_load_n(&s_tr_to, __ATOMIC_RELAXED);
}

void nx_trace_late(void)
{
    const u64 now = armGetSystemTick();
    if (s_tr_ring && tracing(now) && now - s_tr_from > armNsToTicks(3000000000ull) && s_tr_to == UINT64_MAX)
        __atomic_store_n(&s_tr_to, now + armNsToTicks(1500000000ull), __ATOMIC_RELAXED);
}

static u64 my_cpu(void)
{
    u64 t = 0;
    svcGetInfo(&t, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX);
    return t;
}

static void event(u32 kind, u64 what, u64 from, u64 to, u64 cpu, u32 rc, const u64 *fp)
{
    const u32 n = __atomic_fetch_add(&s_nev, 1, __ATOMIC_RELAXED);
    TrEvent *v = slot(n);
    if (!v)
        return;
    *v = (TrEvent){.from = from, .to = to, .cpu = cpu, .what = what, .thread = (u32)(uintptr_t)pthread_self(),
                 .kind = (u16)kind, .rc = (u16)((rc & 0xFF) | ((svcGetCurrentProcessorNumber() + 1) & 0xF) << 8)};
    const u64 sp = (u64)(uintptr_t)&n;
    for (int i = 0; i < 10; i++) {
        const u64 f = (u64)(uintptr_t)fp;
        if ((f & 7) || f < sp || f > sp + (1u << 20) || !fp[1])
            break;
        v->at[i] = (u32)(fp[1] - (u64)(uintptr_t)&_start);
        fp = (const u64 *)(uintptr_t)fp[0];
    }
}

void nx_trace_mark(int present)
{
    const u64 t = armGetSystemTick();
    if (tracing(t)) {
        event(present ? EV_PRESENT : EV_FLIP, 0, t, t, my_cpu(), 0, __builtin_frame_address(0));
        __asm__ volatile("");
    }
}

/* Async SPU jobs (spu_workload.c): the dispatch's time and thread, then the job's run. */
void nx_trace_stamp(uint64_t stamp[2])
{
    if (!__atomic_load_n(&s_tr_on, __ATOMIC_RELAXED))   /* (no trace: the job is not stamped, nothing read) */
        return;
    const u64 t = armGetSystemTick();
    if (!tracing(t))
        return;
    stamp[0] = t;
    stamp[1] = (u32)(uintptr_t)pthread_self();
}

int nx_trace_job_begin(uint64_t *t0, uint64_t *cpu0)
{
    const u64 t = armGetSystemTick();
    if (!tracing(t))
        return 0;
    *t0 = t;
    *cpu0 = my_cpu();
    return 1;
}

void nx_trace_job_end(int image, const uint64_t stamp[2], uint64_t t0, uint64_t cpu0)
{
    const u64 t = armGetSystemTick(), cpu = my_cpu();
    const u32 n = __atomic_fetch_add(&s_nev, 1, __ATOMIC_RELAXED);
    TrEvent *v = slot(n);
    if (!v)
        return;
    *v = (TrEvent){.from = t0, .to = t, .cpu = cpu - cpu0, .what = (u32)image | stamp[1] << 32,
                   .thread = (u32)(uintptr_t)pthread_self(), .kind = EV_JOB,
                   .rc = (u16)(((svcGetCurrentProcessorNumber() + 1) & 0xF) << 8)};
    v->at[0] = stamp[0] && t0 >= stamp[0] ? (u32)(t0 - stamp[0]) : ~0u;
}

static void trace_write(void)
{
    if (!s_ev || s_tr_done || s_tr_to == UINT64_MAX || armGetSystemTick() < s_tr_to + armNsToTicks(1000000000ull))
        return;
    if (s_tr_ring) {
        char name[64];
        snprintf(name, sizeof name, NX_LOG_DIR "/trace_%u.bin", ++s_tr_files);
        const u32 all = s_nev, first = all > EVENTS ? all & (EVENTS - 1) : 0, n = all < EVENTS ? all : EVENTS;
        FILE *f = fopen(name, "wb");
        if (f) {        /* the oldest first */
            fwrite(s_ev + first, sizeof(TrEvent), n - first, f);
            fwrite(s_ev, sizeof(TrEvent), first, f);
            fclose(f);
        }
        nx_log("trace: %u events in %s, images were lost %.1f s ago\n", n, name,
               armTicksToNs(armGetSystemTick() - s_tr_to) / 1e9 + 1.5);
        s_tr_done = s_tr_files == TRACE_FILES;
        if (!s_tr_done) {
            __atomic_store_n(&s_nev, 0, __ATOMIC_RELAXED);
            s_tr_from = armGetSystemTick();
            __atomic_store_n(&s_tr_to, UINT64_MAX, __ATOMIC_RELEASE);
        }
        return;
    }
    s_tr_done = true;
    const u32 n = s_nev < EVENTS ? s_nev : EVENTS;
    FILE *f = fopen(NX_LOG_DIR "/trace.bin", "wb");
    if (f) {
        fwrite(s_ev, sizeof(TrEvent), n, f);
        fclose(f);
    }
    nx_log("trace: %u events%s\n", n, s_nev > EVENTS ? ", and more than there was room for" : "");
}

Result __real_condvarWaitTimeout(CondVar *c, Mutex *m, u64 timeout);
Result __wrap_condvarWaitTimeout(CondVar *c, Mutex *m, u64 timeout)
{
    const u64 t = armGetSystemTick();
    const bool tr = tracing(t), count = on();
    const u64 cpu = tr ? my_cpu() : 0;
    const Result rc = __real_condvarWaitTimeout(c, m, timeout);
    if (tr || count) {
        const u64 end = armGetSystemTick();
        if (tr) event(EV_COND, (u64)(uintptr_t)c, t, end, cpu, R_FAILED(rc), __builtin_frame_address(0));
        if (count) note(0, timeout, end - t, __builtin_frame_address(0));
    }
    return rc;
}

/* A sleep on a word while it holds `value`, and its wake, with no mutex handed on (sys_event.c's evq_wait). In a trace
 * they are a condition variable's: a wait, and a signal of the same address. Returns 0 if the time ran out. */
int nx_word_wait(int *word, int value, int64_t ns)
{
    const u64 t = armGetSystemTick();
    const bool tr = tracing(t), count = on();
    const u64 cpu = tr ? my_cpu() : 0;
    const Result rc = svcWaitForAddress(word, ArbitrationType_WaitIfEqual, value, ns);
    const int out = R_VALUE(rc) == KERNELRESULT(TimedOut);
    if (tr || count) {
        const u64 end = armGetSystemTick();
        if (tr) event(EV_COND, (u64)(uintptr_t)word, t, end, cpu, (u32)out, __builtin_frame_address(0));
        if (count) note(0, ns < 0 ? UINT64_MAX : (u64)ns, end - t, __builtin_frame_address(0));
    }
    return !out;
}

void nx_word_wake(int *word, int count)
{
    const u64 t = armGetSystemTick();
    if (tracing(t))
        event(EV_SIGNAL, (u64)(uintptr_t)word, t, t, my_cpu(), 0, __builtin_frame_address(0));
    svcSignalToAddress(word, SignalType_Signal, 0, count);
    __asm__ volatile("");
}

void __real_svcSleepThread(s64 ns);
/* A yield (0, -1, -2) lets the threads of the same priority run, never the lower ones. A thread above 59 that spins on a lock
 * and yields (SPU image 10 at 58: ts_lock, the lock lines) kept its core from the thread at 59 that held it: the game stood
 * still, for good when the other cores were busy too (area 2,1 under Ryujinx with DESNX_NATIVE_CHECK=1, 2026-12-22). Such a
 * thread really sleeps, a little. Its priority is read once in 16 yields. */
#define YIELD_NS 20000
static s64 yield_ns(s64 ns)
{
    static __thread u32 yields;
    static __thread s32 prio = 59;
    if (!(yields++ & 15))
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    return prio < 59 ? YIELD_NS : ns;
}

void __wrap_svcSleepThread(s64 ns)
{
    if (ns <= 0)
        ns = yield_ns(ns);
    const u64 t = armGetSystemTick();
    const bool tr = tracing(t), count = on();
    const u64 cpu = tr ? my_cpu() : 0;
    __real_svcSleepThread(ns);
    if (tr || count) {
        const u64 end = armGetSystemTick();
        if (tr) event(EV_SLEEP, ns > 0 ? (u64)ns : 0, t, end, cpu, 1, __builtin_frame_address(0));
        if (count) note(ns > 0 ? 1 : 2, ns > 0 ? (u64)ns : 0, end - t, __builtin_frame_address(0));
        __asm__ volatile("");      /* not a tail call: this frame must still be there for note() */
    }
}

void __real_svcSignalProcessWideKey(u32 *key, s32 num);
void __wrap_svcSignalProcessWideKey(u32 *key, s32 num)
{
    /* The kernel writes 1 there as a thread comes to wait, and 0 as the last one is woken: nobody, no call. */
    if (!__atomic_load_n(key, __ATOMIC_SEQ_CST))
        return;
    const u64 t = armGetSystemTick();
    if (tracing(t))
        event(EV_SIGNAL, (u64)(uintptr_t)key, t, t, my_cpu(), 0, __builtin_frame_address(0));
    __real_svcSignalProcessWideKey(key, num);
    __asm__ volatile("");
}

Result __real_svcArbitrateLock(u32 wait_tag, u32 *tag, u32 self_tag);
Result __wrap_svcArbitrateLock(u32 wait_tag, u32 *tag, u32 self_tag)
{
    const u64 t = armGetSystemTick();
    if (!tracing(t))
        return __real_svcArbitrateLock(wait_tag, tag, self_tag);
    const u64 cpu = my_cpu();
    const Result rc = __real_svcArbitrateLock(wait_tag, tag, self_tag);
    event(EV_LOCK, (u64)(uintptr_t)tag, t, armGetSystemTick(), cpu, 0, __builtin_frame_address(0));
    return rc;
}

Result __real_svcArbitrateUnlock(u32 *tag);
Result __wrap_svcArbitrateUnlock(u32 *tag)
{
    const u64 t = armGetSystemTick();
    if (tracing(t))
        event(EV_UNLOCK, (u64)(uintptr_t)tag, t, t, my_cpu(), 0, __builtin_frame_address(0));
    return __real_svcArbitrateUnlock(tag);
}

Result __real_svcWaitSynchronization(s32 *index, const Handle *h, s32 n, u64 timeout);
Result __wrap_svcWaitSynchronization(s32 *index, const Handle *h, s32 n, u64 timeout)
{
    const u64 t = armGetSystemTick();
    if (!tracing(t) || !timeout)
        return __real_svcWaitSynchronization(index, h, n, timeout);
    const u64 cpu = my_cpu();
    const Result rc = __real_svcWaitSynchronization(index, h, n, timeout);
    event(EV_EVENT, n ? h[0] : 0, t, armGetSystemTick(), cpu, R_FAILED(rc), __builtin_frame_address(0));
    return rc;
}

Result __real_svcSendSyncRequest(Handle session);
Result __wrap_svcSendSyncRequest(Handle session)
{
    const u64 t = armGetSystemTick();
    if (!tracing(t))
        return __real_svcSendSyncRequest(session);
    const u64 cpu = my_cpu();
    const Result rc = __real_svcSendSyncRequest(session);
    event(EV_IPC, session, t, armGetSystemTick(), cpu, 0, __builtin_frame_address(0));
    return rc;
}

void nx_waits_report(u64 window_ns)
{
    trace_write();
    if (!on())
        return;
    static Site copy[SLOTS];
    mutexLock(&s_lock);
    memcpy(copy, s_site, sizeof copy);
    memset(s_site, 0, sizeof s_site);
    mutexUnlock(&s_lock);
    static const char *const kinds[] = {"cond", "sleep", "yield"};
    const double s = (double)window_ns / 1e9;
    u64 total = 0;
    for (u32 i = 0; i < SLOTS; i++) total += copy[i].count;
    nx_log("waits: %.0f a second in all\n", (double)total / s);
    for (int n = 0; n < 16; n++) {
        Site *best = NULL;
        for (u32 i = 0; i < SLOTS; i++)
            if (copy[i].count && (!best || copy[i].count > best->count)) best = &copy[i];
        if (!best || best->count < 100)
            break;
        char line[400];
        int len = snprintf(line, sizeof line, "waits: %.0f/s %s, mean %.0f us of %.0f asked, %.0f%% under 50 us:",
                           (double)best->count / s, kinds[best->kind],
                           (double)armTicksToNs(best->ticks) / 1e3 / (double)best->count,
                           (double)best->asked / 1e3 / (double)best->count,
                           100.0 * (double)best->quick / (double)best->count);
        for (int i = 0; i < DEPTH && best->at[i]; i++)
            len += snprintf(line + len, sizeof line - (size_t)len, " nro+0x%x", best->at[i]);
        nx_log("%s\n", line);
        best->count = 0;
    }
}

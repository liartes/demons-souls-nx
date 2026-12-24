/* nx_game_threads.c -- detached threads, which libnx does not have.
 *
 * newlib's pthread_create (libsysbase) passes on only the stack's address and size, so every
 * thread is joinable, and its pthread_detach calls a __syscall_thread_detach that libnx leaves
 * out, so it fails with ENOSYS. A thread is given back -- its kernel handle, its stack from the
 * heap, its control block -- only when another thread joins it. The runtime's CreateThread
 * makes every thread detached and never joins one: SPURS starts a thread for each walk of a job
 * chain, and Demon's Souls walks its texture chain again and again. About a hundred threads into
 * its boot (some 55 of them that chain's), a thread could not be created any more, a walk never
 * started, and the game waited for it forever, ten seconds in.
 *
 * So a thread created detached, or detached later, goes on a list, and a reaper joins each one
 * once it has ended (-Wl,--wrap=pthread_create, CMakeLists.txt).
 */

#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <switch.h>

#include "nx_game_threads.h"
#include "nx_log.h"
#include "nx_paths.h"

#define REAP_MAX        1024
#define REAP_EVERY_NS   (100ull * 1000 * 1000)

int __real_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg);

/* libnx's own pthread: its Thread first, whose first field is the kernel handle (nx/source/runtime/newlib.c) */
struct __pthread_t {
    Thread thr;
    void *rc;
};

static Mutex s_lock;
static pthread_t s_detached[REAP_MAX];
static unsigned s_count, s_freed, s_lost, s_peak;
static bool s_reaper;
static unsigned s_blocks_made;          /* 2 MB stack blocks (block_take) */

/* Every thread made here, for DESNX_CPU_REPORT: its start routine and its ticks at the last report */
#define CPU_MAX 512
typedef struct CpuEntry {
    pthread_t thread;
    void *(*start)(void *);
    u64 ticks;
    bool primed;
} CpuEntry;
static CpuEntry s_cpu[CPU_MAX];
static unsigned s_ncpu;

static void cpu_forget(pthread_t thread)   /* (under s_lock) */
{
    for (unsigned i = 0; i < s_ncpu; i++)
        if (s_cpu[i].thread == thread) {
            s_cpu[i] = s_cpu[--s_ncpu];
            return;
        }
}

static void *reaper(void *arg);

/* DESNX_JOINLOG=1: every thread made, put on the reaper's list, and joined, with who did it (nro+ offsets:
 * tools/crash_symbolize.py). A thread's control block is freed by its join and the next thread may get the
 * same address: a second join, or a stale entry on the list, then frees or waits for that next thread. */
static int joinlog(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("DESNX_JOINLOG");
        on = e && *e == '1';
    }
    return on;
}
extern void _start(void);
#define __start__ ((char *)(uintptr_t)&_start)   /* (the linker script's __start__ is absolute: 0, not relocated) */
#define CALLER ((unsigned long)((char *)__builtin_return_address(0) - __start__))

static void add(pthread_t thread)
{
    bool start = false;
    mutexLock(&s_lock);
    if (s_count < REAP_MAX)
        s_detached[s_count++] = thread;
    else
        s_lost++;
    if (s_count > s_peak)
        s_peak = s_count;
    if (!s_reaper) {
        s_reaper = true;
        start = true;
    }
    mutexUnlock(&s_lock);
    if (start) {
        pthread_t t;
        if (__real_pthread_create(&t, NULL, reaper, NULL) != 0)
            nx_log("threads: the reaper of detached threads did not start; their memory stays taken\n");
    }
}

/* newlib's pthread_detach comes here (libsysbase calls it when it is defined) */
int __syscall_thread_detach(struct __pthread_t *thread)
{
    if (!thread)
        return EINVAL;
    if (joinlog())
        nx_log("[join] detach %p from nro+%lx\n", (void *)thread, CALLER);
    add(thread);
    return 0;
}

/* A thread that asks for no stack size gets at least this: the renderer's core starts its workers
 * that way (CreateThread with 0), and they may compile shaders, which glslang and SPIRV-Tools do
 * with deep recursion (stage 12c). libnx's default is far less. */
#define MIN_STACK (1u << 20)

/* The thread pointer in TPIDR_EL0 as well (stage 15). The lifted SPU images are built with
 * -mtp=tpidr_el0 (CMakeLists.txt), so their thread-local reads -- the trampoline check after
 * every call -- are one mrs instead of a call to libnx's __aarch64_read_tp, which reads the same
 * pointer from the thread's ThreadVars (TPIDRRO_EL0 + 0x1F8). Horizon keeps TPIDR_EL0 for each
 * thread and nothing else here uses it. Every thread made through pthread_create sets it before
 * its start routine runs, and the main thread at the start (nx_game_main.c). */
void nx_thread_pointer_set(void)
{
    extern void *__aarch64_read_tp(void);
    void *const tp = __aarch64_read_tp();
    __asm__ volatile("msr tpidr_el0, %0" : : "r"(tp));
}

/* DESNX_STACK_REPORT=1 (settings.txt): each new thread fills the stack below it with a pattern; what no longer holds it
 * was reached. A thread that ends between two reports is not seen, but the SPU workers live on for 5 s. */
#define STACK_PATTERN 0x5AC35AC35AC35AC3ull

static bool stack_report_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("DESNX_STACK_REPORT");
        on = e && *e == '1';
    }
    return on > 0;
}

static __attribute__((noinline)) void stack_fill(void)
{
    const u64 here = (u64)(uintptr_t)__builtin_frame_address(0);
    const struct __pthread_t *t = (const struct __pthread_t *)pthread_self();
    u64 *p = (u64 *)t->thr.stack_mirror, *end = (u64 *)(uintptr_t)(here - 4096);
    if ((u64)(uintptr_t)p >= here || here > (u64)(uintptr_t)p + t->thr.stack_sz)
        return;
    while (p < end)
        *p++ = STACK_PATTERN;
}

void nx_game_threads_stack_report(void)
{
    static unsigned calls;
    if (!stack_report_on() || calls++ % 3)
        return;
    typedef struct { void *(*start)(void *); u32 id; size_t size, used; } Deep;
    static Deep d[CPU_MAX];
    unsigned n = 0;
    mutexLock(&s_lock);         /* (the reaper frees a stack only after it took the thread off the list, under it) */
    for (unsigned i = 0; i < s_ncpu; i++) {
        const Thread *thr = &s_cpu[i].thread->thr;
        u64 ticks;
        if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, thr->handle, UINT64_MAX)) || !thr->stack_mirror)
            continue;
        const u64 *p = thr->stack_mirror, *const end = p + thr->stack_sz / 8;
        if (*p != STACK_PATTERN) {      /* (not filled yet, or used to its end) */
            d[n++] = (Deep){s_cpu[i].start, (u32)(uintptr_t)s_cpu[i].thread, thr->stack_sz, thr->stack_sz};
            continue;
        }
        while (p < end && *p == STACK_PATTERN)
            p++;
        d[n++] = (Deep){s_cpu[i].start, (u32)(uintptr_t)s_cpu[i].thread, thr->stack_sz, (size_t)(end - p) * 8};
    }
    mutexUnlock(&s_lock);
    size_t total = 0;
    for (unsigned i = 0; i < n; i++)
        total += d[i].size;
    nx_log("stack depth: %u threads, %zu MB of stacks, %u blocks of 2 MB made\n", n, total >> 20, s_blocks_made);
    for (unsigned i = 0; i < n; i++)
        nx_log("stack depth: %u (nro+0x%lx): %zu KB of %zu\n", d[i].id,
               (unsigned long)((char *)d[i].start - __start__), d[i].used >> 10, d[i].size >> 10);
}

typedef struct { void *(*start)(void *); void *arg; } Start;

static void *started(void *p)
{
    const Start s = *(Start *)p;
    free(p);
    nx_thread_pointer_set();
    if (stack_report_on())
        stack_fill();
    /* DESNX_CORELOG=1: each new thread's ideal core, core mask and the core it starts on */
    static int corelog = -1;
    if (corelog < 0)
        corelog = getenv("DESNX_CORELOG") != NULL;
    if (corelog) {
        s32 ideal = -9;
        u64 mask = 0;
        svcGetThreadCoreMask(&ideal, &mask, CUR_THREAD_HANDLE);
        s32 prio = -1;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        nx_log("[core] start nro+%lx: ideal %d mask 0x%lx on %d prio %d\n",
               (unsigned long)((char *)s.start - __start__), (int)ideal, (unsigned long)mask,
               (int)svcGetCurrentProcessorNumber(), (int)prio);
    }
    return s.start(s.arg);
}

/* Stacks in one 2 MB block each (DESNX_STACK_2M, default 1; 0: from the heap at any 4 KB, as before). The kernel maps
 * 2 MB at once only where the address and the memory have the same offset in such a block, and libnx puts a stack at a
 * random multiple of 4 KB: all of it was 4 KB pages, and an SPU worker's stack holds its 256 KB local store, 64 pages
 * for the 32 translations of a core. With the memory given, libnx takes the thread-locals from its end, so a thread is
 * exactly one block; virtmemFindStack below finds the place. A block is never freed: the next thread takes it.
 * A thread that asks for more than 4 MB (the boot's 16) keeps its own. */
#define STACK_BLOCK (2u << 20)
#define BLOCKS_MAX  128
static void *s_blocks[BLOCKS_MAX];      /* (under s_lock) free blocks */
static unsigned s_nblocks;

static bool stack_2m(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("DESNX_STACK_2M");
        on = !e || atoi(e) != 0;
    }
    return on;
}

static void *block_take(void)
{
    void *b = NULL;
    mutexLock(&s_lock);
    if (s_nblocks)
        b = s_blocks[--s_nblocks];
    mutexUnlock(&s_lock);
    if (!b && (b = memalign(STACK_BLOCK, STACK_BLOCK))) {
        mutexLock(&s_lock);
        s_blocks_made++;
        mutexUnlock(&s_lock);
    }
    return b;
}

static void block_give(void *b)
{
    mutexLock(&s_lock);
    const bool kept = s_nblocks < BLOCKS_MAX;
    if (kept)
        s_blocks[s_nblocks++] = b;
    else
        s_blocks_made--;
    mutexUnlock(&s_lock);
    if (!kept)
        free(b);
}

/* threadCreate asks for the place of a stack here, with the virtmem lock held: a whole number of 2 MB goes on a 2 MB
 * boundary, inside a free range 2 MB longer (which has the guards around it). */
void *__real_virtmemFindStack(size_t size, size_t guard);
void *__wrap_virtmemFindStack(size_t size, size_t guard)
{
    if (size && size % STACK_BLOCK == 0) {
        const uintptr_t at = (uintptr_t)__real_virtmemFindStack(size + STACK_BLOCK, guard);
        if (at)
            return (void *)((at + STACK_BLOCK - 1) & ~(uintptr_t)(STACK_BLOCK - 1));
    }
    return __real_virtmemFindStack(size, guard);
}

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg)
{
    Start *s = malloc(sizeof *s);
    if (!s)
        return EAGAIN;
    *s = (Start){start, arg};
    size_t size = 0;
    pthread_attr_t bigger;
    if (!attr || (pthread_attr_getstacksize(attr, &size) == 0 && size < MIN_STACK)) {
        if (attr)
            bigger = *attr;
        else
            pthread_attr_init(&bigger);
        pthread_attr_setstacksize(&bigger, MIN_STACK);
        attr = &bigger;
    }
    pthread_attr_t own = *attr;
    void *block = stack_2m() && !own.stackaddr && own.stacksize <= 2 * STACK_BLOCK ? block_take() : NULL;
    int rc = EAGAIN;
    if (block) {
        own.stackaddr = block;
        own.stacksize = STACK_BLOCK;
        rc = __real_pthread_create(thread, &own, started, s);
        if (rc != 0)
            block_give(block);      /* (no room for it: as before) */
    }
    if (rc != 0)
        rc = __real_pthread_create(thread, attr, started, s);
    if (rc != 0)
        free(s);
    if (rc == 0) {
        mutexLock(&s_lock);
        cpu_forget(*thread);    /* (one that ended and was joined elsewhere, at the same address: counted twice) */
        if (s_ncpu < CPU_MAX)
            s_cpu[s_ncpu++] = (CpuEntry){.thread = *thread, .start = start};
        mutexUnlock(&s_lock);
    }
    if (rc == 0 && joinlog())
        nx_log("[join] create %p start nro+%lx from nro+%lx\n", (void *)*thread,
               (unsigned long)((char *)start - __start__), CALLER);
    int state = PTHREAD_CREATE_JOINABLE;
    if (rc == 0 && attr && pthread_attr_getdetachstate(attr, &state) == 0 && state == PTHREAD_CREATE_DETACHED)
        add(*thread);
    return rc;
}

int __real_pthread_join(pthread_t thread, void **rc);
int __wrap_pthread_join(pthread_t thread, void **rc)
{
    if (joinlog())
        nx_log("[join] join %p from nro+%lx\n", (void *)thread, CALLER);
    void *const block = thread->thr.owns_stack_mem ? NULL : thread->thr.stack_mem;     /* (the join frees the control block) */
    const int r = __real_pthread_join(thread, rc);
    if (r == 0 && block)
        block_give(block);
    return r;
}

/* newlib's PTHREAD_CREATE_DETACHED is 0, and its pthread_attr_init clears the whole attribute: every
 * thread made with an attribute, joinable ones included, looked detached to __wrap_pthread_create and went
 * to the reaper. A PPU thread that ended was then joined, and freed, by the reaper as well as by the game's
 * sys_ppu_thread_join; the next thread got the same control block, and the game's join waited for that one
 * (a loading screen that never ends, 1 time in 5 to 8 in Ryujinx). POSIX's default is joinable. */
int __real_pthread_attr_init(pthread_attr_t *attr);
int __wrap_pthread_attr_init(pthread_attr_t *attr)
{
    const int rc = __real_pthread_attr_init(attr);
    if (rc == 0)
        pthread_attr_setdetachstate(attr, PTHREAD_CREATE_JOINABLE);
    return rc;
}

static bool ended(pthread_t thread)
{
    s32 index;
    const Handle handle = thread->thr.handle;
    return R_SUCCEEDED(svcWaitSynchronization(&index, &handle, 1, 0));
}

static void *reaper(void *arg)
{
    (void)arg;
    for (;;) {
        svcSleepThread(REAP_EVERY_NS);
        for (;;) {
            pthread_t done = NULL;
            mutexLock(&s_lock);
            for (unsigned i = 0; i < s_count; i++)
                if (ended(s_detached[i])) {
                    done = s_detached[i];
                    s_detached[i] = s_detached[--s_count];
                    cpu_forget(done);
                    break;
                }
            mutexUnlock(&s_lock);
            if (!done)
                break;
            pthread_join(done, NULL);   /* it has ended: this returns at once, and frees it */
            mutexLock(&s_lock);
            s_freed++;
            mutexUnlock(&s_lock);
        }
    }
    return NULL;
}

/* The float counts of the lifted SPU images (SPU_FLOAT_COUNT in runtime/spu/spu_helpers.h, DESNX_SPU_FLOAT_COUNT=ON): one
 * table a file, 15 ops by 6 counts, registered by a constructor. With DESNX_CPU_REPORT, each report logs for every image
 * what its counts gained since the last: "spuf: <image> <op> calls=<n> nan inf den in255 inden" (only the ops with an
 * infinity, a NaN or a denormal). */
#define FC_OPS 15
#define FC_KINDS 6
#define FC_MAX 64
static struct { const char *file; unsigned long long *t; unsigned long long last[FC_OPS][FC_KINDS]; } s_fc[FC_MAX];
static unsigned s_nfc;
void spu_fcount_register(const char *file, unsigned long long *table)
{
    if (s_nfc < FC_MAX) { s_fc[s_nfc].file = file; s_fc[s_nfc].t = table; s_nfc++; }
}
static void spu_fcount_report(void)
{
    static const char *const op[FC_OPS] = {"fa", "fs", "fm", "fma", "fms", "fnms", "fi", "frest", "frsqest", "cflts", "cfltu",
                                           "fcgt", "fceq", "fcmgt", "fcmeq"};
    static int told;
    if (!told++) nx_log("spuf: %u lifted SPU images count their floats (SPU_FLOAT_COUNT)\n", s_nfc);
    for (unsigned i = 0; i < s_nfc; i++) {
        /* (".../spu_0002_at_0177CF00/spu_recomp.c": the folder names the image) */
        const char *name = s_fc[i].file, *slash = NULL, *prev = NULL;
        for (const char *c = s_fc[i].file; *c; c++) if (*c == '/') { prev = slash; slash = c; }
        if (prev) name = prev + 1;
        for (int o = 0; o < FC_OPS; o++) {
            unsigned long long d[FC_KINDS];
            for (int k = 0; k < FC_KINDS; k++) {
                const unsigned long long v = __atomic_load_n(&s_fc[i].t[o * FC_KINDS + k], __ATOMIC_RELAXED);
                d[k] = v - s_fc[i].last[o][k];
                s_fc[i].last[o][k] = v;
            }
            if (d[1] | d[2] | d[3] | d[4] | d[5])
                nx_log("spuf: %.*s %s calls=%llu nan=%llu inf=%llu den=%llu in255=%llu inden=%llu\n",
                       (int)(slash && slash > name ? slash - name : 40), name, op[o], d[0], d[1], d[2], d[3], d[4], d[5]);
        }
    }
}

/* DESNX_CPU_REPORT=1 (settings.txt): the busiest threads of the last window_ns, from the kernel's
 * count of each thread's ticks, as a share of one core (the game has three). A thread is named by
 * its id as the runtime's log prints it ("[THREAD n] host thread started ... hosttid=") and by
 * its start routine (nro+ offset: tools/crash_symbolize.py names it). */
void nx_game_threads_cpu_report(u64 window_ns)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("DESNX_CPU_REPORT");
        on = e && *e && *e != '0';
    }
    if (!on || !window_ns)
        return;
    extern void _start(void);
    typedef struct { unsigned i; u64 ns; } Use;
    static Use use[CPU_MAX];
    unsigned n = 0;
    u64 all = 0;
    mutexLock(&s_lock);
    for (unsigned i = 0; i < s_ncpu;) {
        u64 ticks = 0;
        const Handle h = s_cpu[i].thread->thr.handle;
        Result rc = svcGetInfo(&ticks, InfoType_ThreadTickCount, h, UINT64_MAX);
        if (R_FAILED(rc))
            rc = svcGetInfo(&ticks, InfoType_ThreadTickCountDeprecated, h, UINT64_MAX);
        if (R_FAILED(rc)) {   /* ended and joined elsewhere: its handle is gone */
            s_cpu[i] = s_cpu[--s_ncpu];
            continue;
        }
        const u64 ns = s_cpu[i].primed ? armTicksToNs(ticks - s_cpu[i].ticks) : 0;
        s_cpu[i].ticks = ticks;
        s_cpu[i].primed = true;
        all += ns;
        if (ns)
            use[n++] = (Use){i, ns};
        i++;
    }
    for (unsigned a = 0; a < n && a < 10; a++)   /* the ten busiest first */
        for (unsigned b = a + 1; b < n; b++)
            if (use[b].ns > use[a].ns) {
                const Use t = use[a];
                use[a] = use[b];
                use[b] = t;
            }
    char line[1024];
    int len = snprintf(line, sizeof line, "cpu: %u threads, %.0f%% of a core in all (the game has three);",
                       s_ncpu, 100.0 * (double)all / (double)window_ns);
    for (unsigned a = 0; a < n && a < 10 && len < (int)sizeof line; a++) {
        const CpuEntry *e = &s_cpu[use[a].i];
        len += snprintf(line + len, sizeof line - (size_t)len, " %.0f%% %lu (nro+0x%lx)",
                        100.0 * (double)use[a].ns / (double)window_ns,
                        (unsigned long)(uint32_t)(uintptr_t)e->thread,
                        (unsigned long)((uintptr_t)e->start - (uintptr_t)&_start));
    }
    mutexUnlock(&s_lock);
    nx_log("%s\n", line);
    if (s_nfc) spu_fcount_report();
}

/* ---------------------------------------------------------------------------
 * The sampling profiler
 *
 * DESNX_PROFILE=1 (settings.txt): every second the eight threads that used the most CPU in it are
 * picked, and every 2 ms each is paused for an instant (svcSetThreadActivity) and its pc and lr
 * read (svcGetThreadContext3), with the return addresses of its stack (every function keeps a frame
 * pointer; the stack's bounds are its pthread's). Every 15 seconds the samples go to SD_LOG/profile/<n>.bin with the
 * threads they came from; tools/piles.py names the functions from the game's ELF. A
 * paused thread is let go before anything else is done, so no lock it holds is ever waited on.
 * The profiler's own thread is made with __real_pthread_create, so it is not on the list.
 * -------------------------------------------------------------------------*/

extern void _start(void);

#define PROF_TOP       16   /* DESNX_PROFILE_TOP=<n> (default 8): the busiest n threads, up to 16 */
#define PROF_TICK_NS   (2ull * 1000 * 1000)
#define PROF_WINDOW    7500u          /* ticks: 15 s */
#define PROF_SAMPLES   49152u
#define PROF_THREADS   64u

#define PROF_DEPTH     24
typedef struct { uint32_t thread, depth; uint64_t pc, lr; uint32_t ret[PROF_DEPTH]; } ProfSample;  /* ret: from _start */
typedef struct { uint32_t id, pad; uint64_t start; } ProfThread;

static ProfSample *s_prof;
static ProfThread s_prof_threads[PROF_THREADS];

/* The busiest threads since the last call, by the kernel's ticks: their handles and slots in the
 * window's table (new ones are added to it). */
static unsigned prof_pick(Handle *h, pthread_t *thread, uint32_t *slot, unsigned *nthreads)
{
    static u64 last[CPU_MAX];
    static pthread_t who[CPU_MAX];
    typedef struct { Handle h; u64 used; uint32_t id; uint64_t start; pthread_t thread; } Pick;
    Pick pick[PROF_TOP];
    unsigned npick = 0;
    static unsigned top;
    if (!top) {
        const char *e = getenv("DESNX_PROFILE_TOP");
        top = e ? (unsigned)atoi(e) : 8u;
        if (top < 1 || top > PROF_TOP) top = 8;
    }
    mutexLock(&s_lock);
    for (unsigned i = 0; i < s_ncpu; i++) {
        u64 ticks = 0;
        const Handle th = s_cpu[i].thread->thr.handle;
        if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, th, UINT64_MAX)) &&
            R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCountDeprecated, th, UINT64_MAX)))
            continue;
        const u64 used = who[i] == s_cpu[i].thread ? ticks - last[i] : 0;
        who[i] = s_cpu[i].thread;
        last[i] = ticks;
        const Pick p = {th, used, (uint32_t)(uintptr_t)s_cpu[i].thread,
                        (uint64_t)(uintptr_t)s_cpu[i].start, s_cpu[i].thread};
        unsigned at = npick < top ? npick++ : top;
        if (at == top) {   /* full: replace the least busy if this one used more */
            unsigned least = 0;
            for (unsigned k = 1; k < top; k++)
                if (pick[k].used < pick[least].used) least = k;
            if (pick[least].used >= used) continue;
            at = least;
        }
        pick[at] = p;
    }
    mutexUnlock(&s_lock);
    for (unsigned k = 0; k < npick; k++) {
        unsigned s = 0;
        while (s < *nthreads && s_prof_threads[s].id != pick[k].id) s++;
        if (s == *nthreads && *nthreads < PROF_THREADS)
            s_prof_threads[(*nthreads)++] = (ProfThread){pick[k].id, 0, pick[k].start};
        h[k] = pick[k].h;
        thread[k] = pick[k].thread;
        slot[k] = s < PROF_THREADS ? s : PROF_THREADS - 1;
    }
    return npick;
}

static void prof_write(unsigned window, unsigned nthreads, unsigned nsamples, u64 ns)
{
    extern char __end__[];
    char path[96];
    mkdir(NX_LOG_DIR "/profile", 0777);
    snprintf(path, sizeof path, NX_LOG_DIR "/profile/%u.bin", window);
    FILE *f = fopen(path, "wb");
    if (!f) {
        nx_log("profile: %s could not be written\n", path);
        return;
    }
    const uint64_t head[3] = {(uint64_t)(uintptr_t)&_start, (uint64_t)(uintptr_t)__end__, ns};
    const uint32_t counts[4] = {window, nthreads, nsamples, 0};
    fwrite("DSNXPRF2", 1, 8, f);
    fwrite(head, sizeof head, 1, f);
    fwrite(counts, sizeof counts, 1, f);
    fwrite(s_prof_threads, sizeof s_prof_threads[0], nthreads, f);
    fwrite(s_prof, sizeof s_prof[0], nsamples, f);
    fclose(f);
    nx_log("profile: window %u, %u samples of %u threads, in %s\n", window, nsamples, nthreads, path);
}

static u64 thread_ticks(Handle h)
{
    u64 t = 0;
    if (R_FAILED(svcGetInfo(&t, InfoType_ThreadTickCount, h, UINT64_MAX)) &&
        R_FAILED(svcGetInfo(&t, InfoType_ThreadTickCountDeprecated, h, UINT64_MAX)))
        return 0;
    return t;
}

/* A thread is paused only when it ran for at least half the time since the last sample: one
 * that is waiting in the kernel is left alone. The first profile paused waiting threads too,
 * and the game stopped for good at a loading screen (2026-11-07). */
static void *profiler(void *arg)
{
    (void)arg; unsigned nx_port_images(void);
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x1C);
    Handle h[PROF_TOP];
    pthread_t thread[PROF_TOP];
    uint32_t slot[PROF_TOP];
    u64 seen[PROF_TOP], last_at = armGetSystemTick();
    unsigned npick = 0, nthreads = 0, nsamples = 0, window = 0, warned = 0;
    u64 t0 = armGetSystemTick();
    for (unsigned tick = 0;; tick++) {
        if (tick % 500 == 0) {   /* each second: the busiest threads of the last one */
            npick = prof_pick(h, thread, slot, &nthreads);
            for (unsigned k = 0; k < npick; k++) seen[k] = thread_ticks(h[k]);
            last_at = armGetSystemTick();
        }
        const u64 now = armGetSystemTick(), elapsed = now - last_at;
        last_at = now;
        for (unsigned k = 0; k < npick && nsamples < PROF_SAMPLES; k++) {
            const u64 tk = thread_ticks(h[k]);
            const u64 ran = tk - seen[k];
            seen[k] = tk;
            if (!tk || ran * 2 < elapsed)   /* mostly not running: maybe waiting in the kernel */
                continue;
            ThreadContext ctx;
            if (R_FAILED(svcSetThreadActivity(h[k], ThreadActivity_Paused)))
                continue;
            const Result rc = svcGetThreadContext3(&ctx, h[k]);
            ProfSample *const p = &s_prof[nsamples];
            p->depth = 0;
            if (R_SUCCEEDED(rc)) {      /* (it is still paused: its stack stays as it is) */
                const u64 lo = (u64)(uintptr_t)thread[k]->thr.stack_mirror, hi = lo + thread[k]->thr.stack_sz;
                u64 fp = ctx.fp;
                while (p->depth < PROF_DEPTH && fp >= lo && fp + 16 <= hi && !(fp & 7)) {
                    const u64 *f = (const u64 *)(uintptr_t)fp;
                    if (!f[1])
                        break;
                    p->ret[p->depth++] = (uint32_t)(f[1] - (u64)(uintptr_t)&_start);
                    if (f[0] <= fp)
                        break;
                    fp = f[0];
                }
            }
            svcSetThreadActivity(h[k], ThreadActivity_Runnable);
            if (R_FAILED(rc)) {
                if (!warned++) nx_log("profile: a thread's registers could not be read (%#x)\n", rc);
                continue;
            }
            p->thread = slot[k];
            p->pc = ctx.pc.x;
            p->lr = ctx.lr | (u64)nx_port_images() << 40; p->depth |= (uint32_t)(armTicksToNs(now) / 1000000ull) << 8;   /* when: the image, and ms */
            nsamples++;
        }
        if (tick % PROF_WINDOW == PROF_WINDOW - 1) {
            const u64 t1 = armGetSystemTick();
            prof_write(++window, nthreads, nsamples, armTicksToNs(t1 - t0));
            t0 = t1;
            nthreads = nsamples = 0;
            npick = prof_pick(h, thread, slot, &nthreads);
            for (unsigned k = 0; k < npick; k++) seen[k] = thread_ticks(h[k]);
            last_at = armGetSystemTick();
        }
        svcSleepThread(PROF_TICK_NS);
    }
    return NULL;
}

/* DESNX_CPU_FINE=<ms> (settings.txt): every <ms>, the images drawn and each busy thread's share of a core, for a load
 * that comes and goes within a few seconds (the 10 s report averages it away). One line each:
 * "cpuf: <ms> <images> <all %> <thread>:<%>... [gpu=<ms an image>/<images timed>]" (threads as DESNX_CPU_REPORT names
 * them, those above 2 %; gpu= with RSX_GPU_TIMES=1). */
static void *cpu_fine(void *arg)
{
    const u64 step = (u64)(uintptr_t)arg * 1000000ull;
    unsigned nx_port_images(void);
    double nx_gpu_image_ms_fine(unsigned *n);   /* gpu_dk.c: 0 without RSX_GPU_TIMES */
    static struct { pthread_t t; u64 ticks; } last[CPU_MAX];
    unsigned nlast = 0, images = nx_port_images();
    u64 at = armGetSystemTick();
    const u64 t0 = at;
    for (;;) {
        svcSleepThread(step);
        const u64 now = armGetSystemTick();
        const double win = (double)armTicksToNs(now - at);
        at = now;
        const unsigned im = nx_port_images();
        char line[1024];
        int len = snprintf(line, sizeof line, "cpuf: %lu %u", (unsigned long)(armTicksToNs(now - t0) / 1000000ull), im - images);
        images = im;
        static struct { pthread_t t; u64 ticks; } cur[CPU_MAX];
        unsigned ncur = 0;
        u64 all = 0;
        static u32 pct_id[CPU_MAX];
        static unsigned pct[CPU_MAX];
        unsigned np = 0;
        mutexLock(&s_lock);
        for (unsigned i = 0; i < s_ncpu; i++) {
            u64 ticks = 0;
            if (R_FAILED(svcGetInfo(&ticks, InfoType_ThreadTickCount, s_cpu[i].thread->thr.handle, UINT64_MAX)))
                continue;
            u64 before = ticks;
            for (unsigned j = 0; j < nlast; j++)
                if (last[j].t == s_cpu[i].thread) { before = last[j].ticks; break; }
            cur[ncur].t = s_cpu[i].thread;
            cur[ncur++].ticks = ticks;
            const u64 ns = armTicksToNs(ticks - before);
            all += ns;
            const unsigned p = (unsigned)(100.0 * (double)ns / win + 0.5);
            if (p > 2 && np < CPU_MAX) { pct_id[np] = (u32)(uintptr_t)s_cpu[i].thread; pct[np++] = p; }
        }
        mutexUnlock(&s_lock);
        memcpy(last, cur, sizeof cur[0] * ncur);
        nlast = ncur;
        len += snprintf(line + len, sizeof line - (size_t)len, " %.0f", 100.0 * (double)all / win);
        for (unsigned k = 0; k < np && len < (int)sizeof line - 24; k++)
            len += snprintf(line + len, sizeof line - (size_t)len, " %u:%u", pct_id[k], pct[k]);
        unsigned timed;
        const double gms = nx_gpu_image_ms_fine(&timed);
        if (timed && len < (int)sizeof line - 24)
            len += snprintf(line + len, sizeof line - (size_t)len, " gpu=%.1f/%u", gms, timed);
        nx_log("%s\n", line);
    }
    return NULL;
}

void nx_game_threads_cpu_fine_start(void)
{
    const char *e = getenv("DESNX_CPU_FINE");
    const int ms = e ? atoi(e) : 0;
    if (ms <= 0)
        return;
    pthread_t t;
    if (__real_pthread_create(&t, NULL, cpu_fine, (void *)(uintptr_t)ms) == 0)
        nx_log("cpu: every thread's share every %d ms (DESNX_CPU_FINE)\n", ms);
}

void nx_game_threads_profile_start(void)
{
    const char *e = getenv("DESNX_PROFILE");
    if (!e || !*e || *e == '0')
        return;
    s_prof = malloc(sizeof *s_prof * PROF_SAMPLES);
    if (!s_prof) return;
    pthread_t t;
    if (__real_pthread_create(&t, NULL, profiler, NULL) != 0) {
        nx_log("profile: the profiler's thread did not start\n");
        return;
    }
    nx_log("profile: sampling the busiest threads (DESNX_PROFILE_TOP, default 8) every 2 ms, a file every 15 s (DESNX_PROFILE)\n");
}

/* Every thread's stack into the log, for a game that has stopped going on: "stack <thread> start <nro+>: <nro+>..." from
 * the innermost, which tools/piles_bloquees.py names. Each thread is paused for an instant, the waiting ones too, which
 * the profiler must not do (above): this is for when nothing more is expected of them. */
void nx_game_threads_dump(const char *why)
{
    static struct { pthread_t t; void *start; s32 prio; u64 pc, lr; u32 n, ret[PROF_DEPTH]; } d[CPU_MAX];
    unsigned n = 0;
    const pthread_t self = pthread_self();
    mutexLock(&s_lock);
    for (unsigned i = 0; i < s_ncpu; i++) {
        const pthread_t t = s_cpu[i].thread;
        ThreadContext ctx;
        if (t == self || R_FAILED(svcSetThreadActivity(t->thr.handle, ThreadActivity_Paused)))
            continue;
        const Result rc = svcGetThreadContext3(&ctx, t->thr.handle);
        d[n].n = 0;
        if (R_SUCCEEDED(rc)) {
            const u64 lo = (u64)(uintptr_t)t->thr.stack_mirror, hi = lo + t->thr.stack_sz;
            for (u64 fp = ctx.fp; d[n].n < PROF_DEPTH && fp >= lo && fp + 16 <= hi && !(fp & 7);) {
                const u64 *f = (const u64 *)(uintptr_t)fp;
                if (!f[1])
                    break;
                d[n].ret[d[n].n++] = (u32)(f[1] - (u64)(uintptr_t)&_start);
                if (f[0] <= fp)
                    break;
                fp = f[0];
            }
        }
        svcSetThreadActivity(t->thr.handle, ThreadActivity_Runnable);
        if (R_FAILED(rc))
            continue;
        d[n].t = t;
        d[n].start = (void *)(uintptr_t)s_cpu[i].start;
        d[n].pc = ctx.pc.x - (u64)(uintptr_t)&_start;
        d[n].lr = ctx.lr - (u64)(uintptr_t)&_start;
        svcGetThreadPriority(&d[n].prio, t->thr.handle);
        n++;
    }
    mutexUnlock(&s_lock);
    /* DESNX_FREEZE: a thread that never sleeps keeps the log's writer (priority 58) off the cores; straight to a file, then. */
    if (getenv("DESNX_FREEZE")) {
        FILE *f = fopen("sdmc:/switch/demons-souls/SD_LOG/freeze.txt", "a");
        if (f) {
            fprintf(f, "stacks: %u threads, %s\n", n, why);
            for (unsigned i = 0; i < n; i++) {
                fprintf(f, "stack %u prio %d start %llx: %llx %llx |", (u32)(uintptr_t)d[i].t, (int)d[i].prio,
                        (unsigned long long)((u64)(uintptr_t)d[i].start - (u64)(uintptr_t)&_start), (unsigned long long)d[i].pc, (unsigned long long)d[i].lr);
                for (u32 k = 0; k < d[i].n; k++) fprintf(f, " %x", d[i].ret[k]);
                fputc('\n', f);
            }
            fclose(f);
        }
    }
    nx_log("stacks: %u threads, %s\n", n, why);
    for (unsigned i = 0; i < n; i++) {
        char line[PROF_DEPTH * 10 + 8];
        int at = 0;
        for (u32 k = 0; k < d[i].n; k++)
            at += snprintf(line + at, sizeof line - (size_t)at, " %x", d[i].ret[k]);
        line[at] = 0;
        nx_log("stack %u prio %d start %llx: %llx %llx |%s\n", (u32)(uintptr_t)d[i].t, (int)d[i].prio,
               (unsigned long long)((u64)(uintptr_t)d[i].start - (u64)(uintptr_t)&_start),
               (unsigned long long)d[i].pc, (unsigned long long)d[i].lr, line);
    }
}

void nx_game_threads_stats(NxThreadStats *out)
{
    mutexLock(&s_lock);
    *out = (NxThreadStats){.detached = s_count, .freed = s_freed, .peak = s_peak, .lost = s_lost};
    mutexUnlock(&s_lock);
}

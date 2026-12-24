/* nx_switch_bench.c -- what a wait costs (DESNX_SWITCH_BENCH=1, settings.txt), before the game starts.
 *
 * Two threads wake each other in turn, on one core and then on two, with the game's two ways to wait: a condition
 * variable and an address. CPU time is the two threads' own ticks, so a core that idles between a wake and the run
 * does not count in it; the elapsed time gives the latency. Times the waits a second (DESNX_TRACE), it says how much
 * of the CPU the waits take, which is all that fibres could save. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "nx_log.h"

#define TURNS 10000

static Mutex s_m;
static CondVar s_cv[2];
static u32 s_turn;
static int s_by_address;

static u64 cpu_ticks(void)
{
    u64 t = 0;
    svcGetInfo(&t, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, UINT64_MAX);
    return t;
}

typedef struct { u32 me; u64 cpu; } Side;

static void side(void *p)
{
    Side *s = p;
    const u64 c0 = cpu_ticks();
    for (int i = 0; i < TURNS; i++) {
        if (s_by_address) {
            u32 v;
            while ((v = __atomic_load_n(&s_turn, __ATOMIC_ACQUIRE)) != s->me)
                svcWaitForAddress(&s_turn, ArbitrationType_WaitIfEqual, v, -1);
            __atomic_store_n(&s_turn, s->me ^ 1, __ATOMIC_RELEASE);
            svcSignalToAddress(&s_turn, SignalType_Signal, 0, 1);
        } else {
            mutexLock(&s_m);
            while (s_turn != s->me)
                condvarWait(&s_cv[s->me], &s_m);
            s_turn = s->me ^ 1;
            condvarWakeOne(&s_cv[s->me ^ 1]);
            mutexUnlock(&s_m);
        }
    }
    s->cpu = cpu_ticks() - c0;
}

static void pair(const char *what, int by_address, int core_a, int core_b)
{
    Thread t[2];
    Side s[2] = {{0, 0}, {1, 0}};
    const int core[2] = {core_a, core_b};
    s_by_address = by_address;
    s_turn = 0;
    for (int i = 0; i < 2; i++)
        if (R_FAILED(threadCreate(&t[i], side, &s[i], NULL, 0x4000, 0x2C, core[i]))) {
            nx_log("switch bench: a thread did not start\n");
            if (i) { svcSleepThread(1000000); }
            return;
        }
    const u64 t0 = armGetSystemTick();
    threadStart(&t[0]);
    threadStart(&t[1]);
    for (int i = 0; i < 2; i++) {
        threadWaitForExit(&t[i]);
        threadClose(&t[i]);
    }
    const double ns = (double)armTicksToNs(armGetSystemTick() - t0) / (2.0 * TURNS);
    nx_log("switch bench: %s: %.2f us of CPU a wait and its wake, %.2f us from one to the other\n", what,
           (double)armTicksToNs(s[0].cpu + s[1].cpu) / (2.0 * TURNS) / 1000.0, ns / 1000.0);
}

#define TIMED(what, n, ...) do { \
        const u64 c0 = cpu_ticks(), t0 = armGetSystemTick(); \
        for (int i = 0; i < (n); i++) { __VA_ARGS__; } \
        nx_log("switch bench: %s: %.3f us of CPU, %.3f us elapsed\n", what, \
               (double)armTicksToNs(cpu_ticks() - c0) / (n) / 1000.0, \
               (double)armTicksToNs(armGetSystemTick() - t0) / (n) / 1000.0); \
    } while (0)

void nx_switch_bench(void)
{
    const char *e = getenv("DESNX_SWITCH_BENCH");
    if (!e || *e != '1')
        return;
    pair("condition variable, one core", 0, 1, 1);
    pair("condition variable, two cores", 0, 1, 2);
    pair("address, one core", 1, 1, 1);
    pair("address, two cores", 1, 1, 2);
    static CondVar nobody;
    static Mutex m;
    static u32 word;
    TIMED("a condition variable's wake, nobody there", TURNS, condvarWakeOne(&nobody));
    TIMED("an address's wake, nobody there", TURNS, svcSignalToAddress(&word, SignalType_Signal, 0, 1));
    TIMED("a 20 us sleep", 2000, svcSleepThread(20000));
    TIMED("a yield", TURNS, svcSleepThread(YieldType_WithoutCoreMigration));
    TIMED("a free lock and its unlock", TURNS, mutexLock(&m); mutexUnlock(&m));
    /* what each SPU job does before it runs (spu_workload.c): 256 KB allocated and cleared */
    uint8_t *hold = malloc(256 << 10);
    if (hold) {
        TIMED("256 KB cleared", 2000, memset(hold, 0, 256 << 10); __asm__ volatile("" : : "r"(hold) : "memory"));
        free(hold);
    }
    TIMED("256 KB from calloc, and free", 2000, void *p = calloc(1, 256 << 10);
          __asm__ volatile("" : : "r"(p) : "memory"); free(p));
}

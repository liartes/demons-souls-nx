/* nx_pages.c -- which page sizes the kernel gave us (DESNX_PAGES=1 in settings.txt).
 *
 * The kernel does not tell. It maps with 2 MB blocks or 64 KB runs only where an address and the memory
 * behind it have the same offset in one, and with 4 KB pages otherwise. The Cortex-A57 holds 32 data and 48
 * code translations, and 1024 more behind them: with 4 KB pages that is 4 MB of the game. So: the time of a
 * read that depends on the one before, one cache line in each 4 KB over 64 MB. Those lines (1 MB) fit in the L2
 * cache, so what changes between two places is the translation. */

#include <malloc.h>
#include <pthread.h>
#include <stdlib.h>

#include <switch.h>

#include "nx_log.h"
#include "nx_pages.h"

#define SPAN    (64ull << 20)
#define PAGES_N (SPAN >> 12)
#define BLOCK   (2ull << 20)

extern char _start;

static double read_ns(const uint8_t *at, u64 n)     /* n pages, a power of two */
{
    u64 i = 1, best = UINT64_MAX;
    for (int pass = 0; pass < 6; pass++) {
        const u64 t = armGetSystemTick();
        for (u64 k = 0; k < n; k++) {     /* (a full period: every page once, in a shuffled order) */
            u64 v = *(const volatile u64 *)(at + (i << 12) + ((i * 0x9E5u) & 63) * 64);
            __asm__ volatile("eor %0, %0, %0" : "+r"(v));
            i = (i * 0x2C9D + 0x3619 + v) & (n - 1);
        }
        const u64 d = armGetSystemTick() - t;
        if (pass && d < best)
            best = d;
    }
    return (double)armTicksToNs(best) / (double)n;
}

static void mapped_at(Handle process, u64 off, const char *what)
{
    u8 *src = memalign(BLOCK, SPAN);
    if (!src)
        return;
    for (u64 i = 0; i < SPAN; i += 4096)
        src[i] = 1;
    virtmemLock();
    u64 dst = (u64)virtmemFindCodeMemory(SPAN + 2 * BLOCK, 0);
    Result rc = dst ? 0 : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    dst = ((dst + BLOCK - 1) & ~(BLOCK - 1)) + off;
    if (R_SUCCEEDED(rc))
        rc = svcMapProcessCodeMemory(process, dst, (u64)src, SPAN);
    virtmemUnlock();
    if (R_FAILED(rc)) {
        nx_log("pages: %s: not mapped (%#x)\n", what, rc);
        free(src);
        return;
    }
    rc = svcSetProcessMemoryPermission(process, dst, SPAN, Perm_Rw);
    if (R_SUCCEEDED(rc))
        nx_log("pages: %-34s %6.1f ns a read\n", what, read_ns((const u8 *)dst, PAGES_N));
    if (R_SUCCEEDED(svcUnmapProcessCodeMemory(process, dst, (u64)src, SPAN)))
        free(src);
}

/* A thread's own stack, over the 512 KB at its far end (128 pages: more than the 32 translations at hand, fewer than the
 * 1024 behind them), and how its address and its memory lie in a 2 MB block: the same offset, or 4 KB pages. */
static void *stack_probe(void *arg)
{
    (void)arg;
    const Thread *t = threadGetSelf();
    const u64 at = (u64)t->stack_mirror, mem = (u64)t->stack_mem;
    for (u64 i = 0; i < 128; i++)
        ((volatile u8 *)at)[i << 12] = 1;
    nx_log("pages: a thread's stack (%zu KB) %9.1f ns a read; address %llu KB, memory %llu KB into a 2 MB block\n",
           t->stack_sz >> 10, read_ns((const u8 *)at, 128), (unsigned long long)((at & (BLOCK - 1)) >> 10),
           (unsigned long long)((mem & (BLOCK - 1)) >> 10));
    return NULL;
}

void nx_pages_report(const uint8_t *guest, uint64_t guest_at)
{
    if (!getenv("DESNX_PAGES"))
        return;
    const Handle process = envGetOwnProcessHandle();
    const u64 text = (u64)(uintptr_t)&_start;
    nx_log("pages: the program at %#llx: %llu KB into a 2 MB block\n", (unsigned long long)text,
           (unsigned long long)((text & (BLOCK - 1)) >> 10));
    if (process != INVALID_HANDLE) {
        mapped_at(process, 0x1000, "reference, 4 KB apart");
        mapped_at(process, 0x10000, "reference, 64 KB apart");
        mapped_at(process, 0, "reference, 2 MB aligned");
    }
    nx_log("pages: %-34s %6.1f ns a read\n", "the program's code", read_ns((const u8 *)(text + BLOCK), PAGES_N));
    nx_log("pages: %-34s %6.1f ns a read\n", "the game's memory", read_ns(guest + guest_at, PAGES_N));
    nx_log("pages: %-34s %6.1f ns a read\n", "the same 512 KB of it", read_ns(guest + guest_at, 128));
    pthread_t t;
    if (pthread_create(&t, NULL, stack_probe, NULL) == 0)
        pthread_join(t, NULL);
}

/* nx_thread_alloc.cpp -- see nx_thread_alloc.h. */
#include "nx_thread_alloc.h"

#include <malloc.h>
#include <pthread.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>

extern "C" {
#include "rpmalloc.h"
long nx_rpmalloc_sysconf(int) { return 4096; }   /* (newlib has no sysconf; rpmalloc only asks it the page size) */
}

namespace {

/* The zone: blocks of 64 KB, rpmalloc's span size (it wants its spans aligned on it), and which are taken. Its bounds do
 * not change once set: delete reads them without a lock. */
constexpr size_t kBlock = 64 * 1024, kZone = 160u << 20, kBlocks = kZone / kBlock;
uintptr_t g_start;
size_t g_size;
bool g_taken[kBlocks];
size_t g_ntaken, g_most, g_refused;
pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
bool g_ready;
thread_local int t_on;

bool in_zone(const void* p) { return uintptr_t(p) - g_start < g_size; }

/* rpmalloc's memory_map: the first gap long enough (seldom called: rpmalloc keeps its spans). */
void* zone_map(size_t size, size_t* offset)
{
    const size_t n = (size + kBlock - 1) / kBlock;
    pthread_mutex_lock(&g_lock);
    void* p = nullptr;
    for (size_t i = 0, free_run = 0; i < kBlocks; i++) {
        free_run = g_taken[i] ? 0 : free_run + 1;
        if (free_run == n) {
            const size_t first = i + 1 - n;
            for (size_t k = first; k <= i; k++) g_taken[k] = true;
            p = reinterpret_cast<void*>(g_start + first * kBlock);
            g_ntaken += n;
            if (g_ntaken > g_most) g_most = g_ntaken;
            break;
        }
    }
    if (!p) g_refused++;
    pthread_mutex_unlock(&g_lock);
    *offset = 0;
    return p;
}
/* memory_unmap: `release` (the whole size) gives the blocks back; 0, some pages of them, is nothing here. */
void zone_unmap(void* at, size_t, size_t, size_t release)
{
    if (!release) return;
    const size_t first = (uintptr_t(at) - g_start) / kBlock, n = (release + kBlock - 1) / kBlock;
    pthread_mutex_lock(&g_lock);
    for (size_t k = first; k < first + n && k < kBlocks; k++) g_taken[k] = false;
    g_ntaken -= n;
    pthread_mutex_unlock(&g_lock);
}

void zone_make()
{
    const char* e = std::getenv("DESNX_THREAD_ALLOC");   /* =0 (settings.txt): newlib for every thread, as before */
    if (e && *e == '0') return;
    void* zone = memalign(kBlock, kZone);
    if (!zone) return;
    g_start = uintptr_t(zone);
    g_size = kZone;
    rpmalloc_config_t c;
    std::memset(&c, 0, sizeof c);
    c.memory_map = zone_map;
    c.memory_unmap = zone_unmap;
    c.page_size = 4096;
    c.span_size = kBlock;
    g_ready = rpmalloc_initialize_config(&c) == 0;
}

void* take(size_t n)
{
    if (t_on)
        if (void* p = rpmalloc(n ? n : 1)) return p;
    return std::malloc(n ? n : 1);
}
void* take_aligned(size_t n, size_t align)
{
    if (t_on)
        if (void* p = rpaligned_alloc(align, n ? n : 1)) return p;
    return memalign(align, n ? n : 1);
}
void give(void* p)
{
    if (!p) return;
    if (in_zone(p)) rpfree(p);   /* (a thread that never called _on: rpmalloc hands the block to its owner) */
    else std::free(p);
}

}   /* namespace */

extern "C" int nx_thread_alloc_on(void)
{
    static std::once_flag once;
    std::call_once(once, zone_make);
    if (!g_ready) return 0;
    if (!t_on) rpmalloc_thread_initialize();
    t_on++;
    return 1;
}
extern "C" void nx_thread_alloc_off(void)
{
    if (!t_on || --t_on) return;
    rpmalloc_thread_finalize(1);   /* its caches to the others; what it allocated and still lives stays valid */
}
extern "C" void nx_thread_alloc_report(void)
{
    if (g_ready)
        std::printf("[dk] the compile threads' memory: %.1f MB of %u, %.1f at most, refused %u times\n",
                    (double)(g_ntaken * kBlock) / 1048576.0, (unsigned)(kZone >> 20),
                    (double)(g_most * kBlock) / 1048576.0, (unsigned)g_refused);
}

/* C's four, for uam: its object's malloc, calloc, realloc and free are renamed to these (third_party/uam/uam_rename.cmake).
 * Mesa allocates with them (ralloc), nouveau's code generator too. */
extern "C" void* nx_ta_malloc(size_t n) { return take(n); }
extern "C" void* nx_ta_calloc(size_t n, size_t each)
{
    if (t_on)
        if (void* p = rpcalloc(n, each)) return p;
    return std::calloc(n, each);
}
extern "C" void nx_ta_free(void* p) { give(p); }
extern "C" void* nx_ta_realloc(void* p, size_t n)
{
    if (!p) return take(n);
    if (!in_zone(p)) return std::realloc(p, n);
    if (t_on)
        if (void* q = rprealloc(p, n ? n : 1)) return q;
    void* const q = std::malloc(n ? n : 1);   /* (the zone full, or a thread without it) */
    if (!q) return nullptr;
    const size_t had = rpmalloc_usable_size(p);
    std::memcpy(q, p, had < n ? had : n);
    rpfree(p);
    return q;
}

/* The program's own operators: one test of a thread's variable, one of the address more. */
void* operator new(std::size_t n) { if (void* p = take(n)) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n) { if (void* p = take(n)) return p; throw std::bad_alloc(); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { return take(n); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { return take(n); }
void* operator new(std::size_t n, std::align_val_t a) { if (void* p = take_aligned(n, std::size_t(a))) return p; throw std::bad_alloc(); }
void* operator new[](std::size_t n, std::align_val_t a) { if (void* p = take_aligned(n, std::size_t(a))) return p; throw std::bad_alloc(); }
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return take_aligned(n, std::size_t(a)); }
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { return take_aligned(n, std::size_t(a)); }
void operator delete(void* p) noexcept { give(p); }
void operator delete[](void* p) noexcept { give(p); }
void operator delete(void* p, std::size_t) noexcept { give(p); }
void operator delete[](void* p, std::size_t) noexcept { give(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { give(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { give(p); }
void operator delete(void* p, std::align_val_t) noexcept { give(p); }
void operator delete[](void* p, std::align_val_t) noexcept { give(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { give(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { give(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { give(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { give(p); }

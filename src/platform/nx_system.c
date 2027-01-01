/* nx_system.c -- what the console gives the port: firmware, launch mode, memory.
 *
 * The PS3 code runs in a 32-bit guest address space. The first plan was to map it into the
 * alias region with svcMapPhysicalMemory, which needs a system resource budget; the first
 * console test showed hbloader's process has none, and nx_guest.c maps it another way. The
 * figures are still logged: a different loader may give them.
 */

#include <malloc.h>
#include <stdlib.h>

#include <switch.h>

#include "nx_image.h"
#include "nx_log.h"
#include "nx_system.h"

static uint64_t info(InfoType type)
{
    uint64_t value = 0;
    if (R_FAILED(svcGetInfo(&value, type, CUR_PROCESS_HANDLE, 0)))
        return 0;
    return value;
}

void nx_system_read(NxSystem *out)
{
    AppletType type = appletGetAppletType();

    out->firmware = hosversionGet();
    out->atmosphere = hosversionIsAtmosphere();
    out->application = type == AppletType_Application || type == AppletType_SystemApplication;
    out->memory_total = info(InfoType_TotalMemorySize);
    out->memory_used = info(InfoType_UsedMemorySize);
    out->alias_region = info(InfoType_AliasRegionSize);
    out->system_resource = info(InfoType_SystemResourceSizeTotal);
    out->map_physical_memory = envIsSyscallHinted(0x2C) && out->system_resource != 0;
}

void nx_system_log(const NxSystem *s)
{
    nx_log("system: firmware %u.%u.%u%s, %s\n",
           HOSVER_MAJOR(s->firmware), HOSVER_MINOR(s->firmware), HOSVER_MICRO(s->firmware),
           s->atmosphere ? " (Atmosphere)" : "",
           s->application ? "application (full memory)" : "applet (reduced memory)");
    nx_log("memory: %lu MB for the process, %lu MB in use\n",
           (unsigned long)(s->memory_total >> 20), (unsigned long)(s->memory_used >> 20));
    if (nx_image_packed_kb)
        nx_log("program: from a packed NRO (%.1f MB), unpacked in %u ms\n", nx_image_packed_kb / 1024.0, nx_image_unpack_ms);
    u64 cores = 0, prios = 0;
    svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&prios, InfoType_PriorityMask, CUR_PROCESS_HANDLE, 0);
    nx_log("threads: cores %#llx, priorities %#llx\n", (unsigned long long)cores, (unsigned long long)prios);
    nx_log("guest memory: alias region %lu GB, system resource %lu MB, svcMapPhysicalMemory %s\n",
           (unsigned long)(s->alias_region >> 30), (unsigned long)(s->system_resource >> 20),
           s->map_physical_memory ? "allowed" : "not allowed");
}

/* The GPU at 460.8 MHz on the console in hand, where the system gives an application 307.2: one of the
 * system's own performance configurations for handheld games, the CPU at 1020 MHz as in all of them and
 * the memory at 1600. DESNX_GPU_MHZ (settings.txt): 460 (default), 384, 307, or 0 to leave the clocks
 * alone. sys-clk, if it has a profile for this title, still has the last word. */
void nx_system_clocks(void)
{
    static const struct { int mhz; u32 config; } known[] = {
        {307, 0x00020003}, {384, 0x00020004}, {460, 0x92220007},
    };
    const char *e = getenv("DESNX_GPU_MHZ");
    const int want = e && *e ? atoi(e) : 460;
    if (!want)
        return;
    for (unsigned i = 0; i < sizeof known / sizeof known[0]; i++) {
        if (known[i].mhz != want)
            continue;
        Result rc = apmInitialize();
        if (R_FAILED(rc)) {
            nx_log("clocks: apm did not open (%#x)\n", rc);
            return;
        }
        rc = apmSetPerformanceConfiguration(ApmPerformanceMode_Normal, known[i].config);
        u32 now = 0;
        apmGetPerformanceConfiguration(ApmPerformanceMode_Normal, &now);
        nx_log("clocks: the GPU at %d MHz in hand: configuration %#x, result %#x, now %#x\n", want, known[i].config, rc, now);
        apmExit();      /* (the configuration stays the application's) */
        return;
    }
    nx_log("clocks: DESNX_GPU_MHZ=%d is none of 307, 384, 460: left alone\n", want);
}

/* 2026-12-14, Boletaria: two deaths, each reload's frames grew the texture staging buffers, and deko3D aborted
 * (2359-0003) where the renderer would have kept the buffer it had. 16 MB more than asked, for everyone else. */
bool nx_system_room(uint64_t size)
{
    static unsigned refused, held;
    if (!__atomic_exchange_n(&held, 1, __ATOMIC_RELAXED)) {   /* DESNX_HEAP_HOLD=<MB>: a test, that much less memory */
        const char *e = getenv("DESNX_HEAP_HOLD");
        void *volatile h = e && atoi(e) > 0 ? malloc((size_t)atoi(e) << 20) : NULL;
        if (h) nx_log("memory: %s MB held back (DESNX_HEAP_HOLD)\n", e);
    }
    void *volatile p = memalign(0x1000, size + (16u << 20));   /* (volatile: GCC may drop an allocation only freed) */
    if (p) {
        free(p);
        return true;
    }
    if (__atomic_fetch_add(&refused, 1, __ATOMIC_RELAXED) < 8)
        nx_log("memory: no room for a GPU block of %llu MB\n", (unsigned long long)(size >> 20));
    return false;
}

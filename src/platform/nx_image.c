/* nx_image.c -- the program itself in 2 MB pages.
 *
 * hbloader shows an NRO at a random address that is a multiple of 4 KB, so the kernel could only map its 160 MB of code
 * with 4 KB pages: the Cortex-A57 keeps 1024 translations, 4 MB of that, and walks the page tables for the rest (measured
 * with nx_pages.c: 224 ns for a read in the code against 167 in memory with 2 MB pages). So before libnx starts, the
 * program is copied to heap memory on a 2 MB boundary, shown again at an address on such a boundary, its pointers moved
 * (it has RELR relocations only), and goes on there. The heap hbloader handed over starts after the copy.
 *
 * The first image stays: hbloader unmaps it. Two things still come to it. A fault, as hbloader sends those to the
 * address it knows: __libnx_exception_entry goes on to the copy's (nx_image_fault_entry). And the end of the program.
 *
 * This runs before libnx and newlib are set up: no malloc, no log, no settings. Not in an emulator (no process handle). */

#include <elf.h>
#include <string.h>

#include <switch.h>

#include "nx_image.h"

#define BLOCK (2ull << 20)

#ifndef DT_RELR
#define DT_RELRSZ 35
#define DT_RELR 36
#endif

extern char _start, __bss_end__;
extern Elf64_Dyn _DYNAMIC[];
extern void __libnx_exception_entry(void);

extern u64 nx_image_fault_entry;        /* nx_guest_fault.s: the copy's, 0 in the copy */

static struct {
    Handle process;
    u64 dst, src, size;
    LoaderReturnFn back;
    Result rc;
    u32 step;
} s;

static u64 info(InfoType type)
{
    u64 v = 0;
    svcGetInfo(&v, type, CUR_PROCESS_HANDLE, 0);
    return v;
}

static bool in_region(u64 at, u64 size, InfoType base, InfoType length)
{
    const u64 b = info(base), l = info(length);
    return at < b + l && b < at + size;
}

static u64 find_place(u64 from, u64 size)
{
    const u64 end = info(InfoType_AslrRegionAddress) + info(InfoType_AslrRegionSize);
    u64 at = from;
    while (at < end) {
        MemoryInfo mi;
        u32 page;
        if (R_FAILED(svcQueryMemory(&mi, &page, at)))
            return 0;
        const u64 next = mi.addr + mi.size;
        if (mi.type == MemType_Unmapped) {
            for (u64 p = (at + 2 * BLOCK - 1) & ~(BLOCK - 1); p + size + BLOCK <= next && p + size <= end; p += 1ull << 30)
                if (!in_region(p, size, InfoType_HeapRegionAddress, InfoType_HeapRegionSize) &&
                    !in_region(p, size, InfoType_AliasRegionAddress, InfoType_AliasRegionSize) &&
                    !in_region(p, size, InfoType_StackRegionAddress, InfoType_StackRegionSize))
                    return p;
        }
        if (next <= at)
            return 0;
        at = next;
    }
    return 0;
}

static void move_pointers(u8 *image, u64 delta)
{
    u64 table = 0, size = 0;
    for (const Elf64_Dyn *d = _DYNAMIC; d->d_tag != DT_NULL; d++) {
        if (d->d_tag == DT_RELR)
            table = d->d_un.d_ptr;
        else if (d->d_tag == DT_RELRSZ)
            size = d->d_un.d_val;
    }
    const u64 *e = (const u64 *)(image + table);
    u64 *where = NULL;
    for (u64 i = 0; i < size / 8; i++) {
        if (!(e[i] & 1)) {
            where = (u64 *)(image + e[i]);
            *where++ += delta;
        } else {
            for (u64 bits = e[i] >> 1, k = 0; bits; bits >>= 1, k++)
                if (bits & 1)
                    where[k] += delta;
            where += 63;
        }
    }
}

static bool other_relocations(void)
{
    for (const Elf64_Dyn *d = _DYNAMIC; d->d_tag != DT_NULL; d++)
        if ((d->d_tag == DT_RELASZ || d->d_tag == DT_RELSZ || d->d_tag == DT_PLTRELSZ) && d->d_un.d_val)
            return true;
    return false;
}

u64 nx_image_move(void *ctx, Handle main_thread, LoaderReturnFn back)
{
    (void)main_thread;
    const u64 base = (u64)&_start;
    const u64 size = ((u64)&__bss_end__ - base + 0xFFF) & ~0xFFFull;
    if (!ctx)
        return 0;                       /* not from hbloader */
#ifdef DESNX_NO_IMAGE_COPY
    return 0;                           /* DESNX_PGO=gen: twice its 400 MB leave the game too little (2026-12-23) */
#endif
    ConfigEntry *heap = NULL;
    Handle process = INVALID_HANDLE;
    for (ConfigEntry *e = ctx; e->Key != EntryType_EndOfList; e++) {
        if (e->Key == EntryType_OverrideHeap)
            heap = e;
        else if (e->Key == EntryType_ProcessHandle)
            process = (Handle)e->Value[0];
    }
    if (!heap || process == INVALID_HANDLE || (base & (BLOCK - 1)) == 0 || other_relocations())
        return 0;
    const u64 src = (heap->Value[0] + BLOCK - 1) & ~(BLOCK - 1);
    const u64 after = (src + size + BLOCK - 1) & ~(BLOCK - 1);
    if (after + (1ull << 30) > heap->Value[0] + heap->Value[1])
        return 0;                       /* an applet's small memory: not for this */
    u64 dst = find_place(base + size, size);
    if (!dst)
        dst = find_place(info(InfoType_AslrRegionAddress), size);
    if (!dst)
        return 0;

    s.process = process;
    s.back = back;
    s.dst = dst;
    s.src = src;
    s.size = size;
    memcpy((void *)src, (const void *)base, size);
    move_pointers((u8 *)src, dst - base);
    armDCacheFlush((void *)src, size);
    Result rc = svcMapProcessCodeMemory(process, dst, src, size);
    if (R_FAILED(rc))
        return 0;
    u64 text = 0;
    for (u64 at = base; at < base + size && R_SUCCEEDED(rc);) {
        MemoryInfo mi;
        u32 page;
        rc = svcQueryMemory(&mi, &page, at);
        const u64 end = mi.addr + mi.size < base + size ? mi.addr + mi.size : base + size;
        if (R_SUCCEEDED(rc))
            rc = svcSetProcessMemoryPermission(process, at - base + dst, end - at, mi.perm);
        if (mi.perm & Perm_X)
            text = end - base;
        at = end;
    }
    if (R_FAILED(rc)) {
        svcUnmapProcessCodeMemory(process, dst, src, size);
        return 0;
    }
    armICacheInvalidate((void *)dst, text);
    heap->Value[1] -= after - heap->Value[0];
    heap->Value[0] = after;
    nx_image_fault_entry = (u64)&__libnx_exception_entry - base + dst;
    return dst - base;
}

/* In the first image, on the main thread, as libnx returns to hbloader. */
void nx_image_exit(int rc)
{
    nx_image_fault_entry = 0;
    svcUnmapProcessCodeMemory(s.process, s.dst, s.src, s.size);
    s.back(rc);
    __builtin_unreachable();
}

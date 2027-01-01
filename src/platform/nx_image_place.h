/* nx_image_place.h -- a free address for the program on a 2 MB boundary: nx_image.c (the program moves itself) and
 * src/pack/nx_pack_main.c (its loader unpacks it there). Before libnx is set up: system calls only. */
#ifndef NX_IMAGE_PLACE_H
#define NX_IMAGE_PLACE_H
#include <switch.h>

#define BLOCK (2ull << 20)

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
#endif

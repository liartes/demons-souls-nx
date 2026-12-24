/* ppu_native_io.inc -- the resource threads' waits (2026-12-24). Included by ppu_native.cpp.
 *
 * func_00BF7D28 takes a free buffer from the pool r3 the unpacking uses (its semaphore at +0x2B8, the list at +0x2A4): with
 * r4 it waits for one, without it only tries, and gives 0 when there is none. Core.Res.CacheDeviceHandler (func_00955C30)
 * only tries, then goes round its loop at once and tries again until Core.Res.Decompressor has given a buffer back: with
 * the files of a part of an area on their way it kept a core busy for nothing, 17 to 28 ms of each image, as the unpacking
 * and the image wanted all three (Erista, the rampart, rem_2 and rem_p). Here a try with none free sleeps a little first;
 * a buffer takes the unpacking about a millisecond, and the pool holds others meanwhile.
 * DESNX_POOL_NAP=<microseconds>: how long, 250 by default, 0 not at all. The lift does the taking: this returns 0. */
extern "C" int32_t ps3_semaphore_count(uint32_t id);   /* sys_semaphore.c */

NATIVE(00BF7D28)   /* after the profile */
{
    static int nap = -1;
    if (nap < 0) nap = ps3_env_int("DESNX_POOL_NAP", 250);
    if ((uint32_t)ctx->gpr[4] || nap <= 0) return 0;
    const uint32_t sem = ((uint32_t)ctx->gpr[3] + 0x2B8u + 3u) & ~3u;
    if (ps3_semaphore_count(g32(sem + 4u)) == 0) usleep((useconds_t)nap);
    return 0;
}

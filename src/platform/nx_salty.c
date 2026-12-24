/* nx_salty.c -- the frame rate for Status Monitor, through SaltyNX.
 *
 * Status Monitor shows what it finds in a page of memory SaltyNX's sysmodule shares ("SaltySD" port): a block that
 * starts with "FPS", which SaltyNX's NX-FPS fills from the graphics functions it hooks in retail games. deko3D has none
 * of those, so the game fills a block itself: NX-FPS's own where it is in this process (the title the homebrew
 * menu was opened on), else one it reserves. Layout and commands: github.com/masagrator/SaltyNX, NX-FPS-Common.hpp
 * and saltysd_ipc.cpp. Without SaltyNX nothing happens. DESNX_SALTY=0: not at all. */

#include <stdlib.h>
#include <string.h>

#include <switch.h>

#include "nx_log.h"
#include "nx_salty.h"

#define PAGE_SIZE   0x1000u
#define MAGIC       0x465053u       /* "FPS" */

typedef struct __attribute__((packed)) {
    u16 width, height, calls;
} Resolution;

typedef struct __attribute__((packed)) {
    u32 magic;
    u8 fps;                 /* frames in the last whole second */
    float fps_avg;
    u8 active;              /* Status Monitor clears it, and takes the block as live once it is set again */
    u8 locked, mode, zero_sync, patch_applied;
    u8 api;                 /* 0: none of NVN, EGL, Vulkan */
    u32 ticks[10];          /* the last ten frames' times: the average it shows */
    u8 buffers, set_buffers, active_buffers, set_active_buffers, display_sync;
    Resolution render[8], viewport[8];
    u8 force_refresh, dont_force_60, suspend, refresh;
    float read_speed;
    u8 locked_docked;
    u64 frame;
    s8 expected_buffers;
    u8 counters[136];       /* NVN's performance counters */
} Block;

_Static_assert(sizeof(Block) == 310, "NX-FPS's block");

static SharedMemory s_shmem;
static volatile Block *s_block;

static volatile Block *find(void)
{
    u8 *page = shmemGetAddr(&s_shmem);
    for (u32 at = 0; at + sizeof(Block) <= PAGE_SIZE; at += 4)
        if (*(volatile u32 *)(page + at) == MAGIC)
            return (volatile Block *)(page + at);
    return NULL;
}

/* The port serves a few sessions at a time, and on the Lite the start found it full (0x10801, the kernel's
 * LimitReached): the overlays and sysmodules there hold it in turn. Then nx_salty_frame asks again every 2 s, for a
 * minute. */
#define LIMIT_REACHED 0x10801u
static int s_retries;
static u64 s_retry_at;

static void open_port(bool quiet)
{
    Service salty = {0};    /* (not serviceCreate: its control request is none the sysmodule knows) */
    Result rc = svcConnectToNamedPort(&salty.session, "SaltySD");
    if (R_FAILED(rc)) {
        if (rc == LIMIT_REACHED && s_retries < 30) {
            s_retries++;
            s_retry_at = armGetSystemTick() + 2 * armGetSystemTickFreq();
            if (!quiet)
                nx_log("saltynx: its port is full (%#x): asked again every 2 s\n", rc);
        } else {
            nx_log("saltynx: not there (%#x): no frame rate for Status Monitor\n", rc);
        }
        return;
    }
    s_retries = 0;
    s_retry_at = 0;
    salty.own_handle = 1;

    /* one session at a time is served there: this one is ended before anything else */
    Handle shared = INVALID_HANDLE;
    const char *step = "its shared memory";
    rc = serviceDispatch(&salty, 7, .in_send_pid = true, .out_handle_attrs = {SfOutHandleAttr_HipcCopy}, .out_handles = &shared);
    bool ours = false;
    if (R_SUCCEEDED(rc)) {
        shmemLoadRemote(&s_shmem, shared, PAGE_SIZE, Perm_Rw);
        rc = shmemMap(&s_shmem);
    }
    if (R_SUCCEEDED(rc)) {
        s_block = find();
        if (!s_block) {
            step = "a block in it";
            const u64 size = sizeof(Block);
            u64 at = 0;
            rc = serviceDispatchInOut(&salty, 6, size, at, .in_send_pid = true);
            if (R_SUCCEEDED(rc) && at + sizeof(Block) <= PAGE_SIZE) {
                volatile Block *b = (volatile Block *)((u8 *)shmemGetAddr(&s_shmem) + at);
                memset((void *)b, 0, sizeof *b);
                b->expected_buffers = -1;
                b->magic = MAGIC;
                s_block = b;
                ours = true;
            }
        }
    }
    serviceDispatch(&salty, 0, .in_send_pid = true);        /* the end of the session */
    svcCloseHandle(salty.session);
    if (s_block)
        nx_log("saltynx: the frame rate goes to Status Monitor (%s)\n", ours ? "a block of our own" : "NX-FPS's block");
    else
        nx_log("saltynx: no %s (%#x): no frame rate for Status Monitor\n", step, rc);
}

void nx_salty_open(void)
{
    const char *e = getenv("DESNX_SALTY");
    if (e && !atoi(e))
        return;
    open_port(false);
}

void nx_salty_frame(unsigned width, unsigned height)
{
    if (!s_block && s_retry_at && armGetSystemTick() >= s_retry_at) {
        s_retry_at = 0;
        open_port(true);
    }
    static u64 last, second;
    static u32 at, frames;
    volatile Block *b = s_block;
    if (!b)
        return;
    const u64 now = armGetSystemTick(), hz = armGetSystemTickFreq();
    if (last) {
        const u64 d = now - last;
        b->ticks[at] = d > UINT32_MAX ? UINT32_MAX : (u32)d;
        at = (at + 1) % 10;
        u64 sum = 0;
        for (int i = 0; i < 10; i++)
            sum += b->ticks[i];
        b->fps_avg = sum ? (float)hz * 10.0f / (float)sum : 0.0f;
    }
    last = now;
    frames++;
    if (!second)
        second = now;
    if (now - second >= hz) {
        b->fps = (u8)(frames > 254 ? 254 : frames);
        frames = 0;
        second = now;
    }
    b->frame = b->frame + 1;
    b->buffers = b->active_buffers = 2;
    if (b->render[0].calls == 0xFFFF) {     /* (Status Monitor asks for the resolutions) */
        b->render[0].width = (u16)width;
        b->render[0].height = (u16)height;
        b->render[0].calls = 1;
        b->viewport[0].width = (u16)width;
        b->viewport[0].height = (u16)height;
        b->viewport[0].calls = 1;
    }
    b->active = 1;
}

void nx_salty_close(void)
{
    if (!s_block)
        return;
    s_block = NULL;
    shmemClose(&s_shmem);
}

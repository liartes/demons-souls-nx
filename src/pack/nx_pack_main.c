/* nx_pack_main.c -- the NRO on the card: this small program, and the real one packed inside (152 MB in 45).
 *
 * hbloader reads the whole NRO before it starts it, so a smaller one is on the card, in the download and in memory a
 * third of the size. This loader unpacks the program into the heap on a 2 MB boundary, shows it at an address on such a
 * boundary, as nx_image.c does with the copy it makes of a plain NRO, and starts it as hbloader would have. The heap it
 * hands on starts after the program.
 *
 * The idea of a packed NRO is mf2_nx's and renut_nx_ultimate_base's; this loader is written from nx_image.c.
 *
 * It takes the place of __libnx_init (-Wl,--wrap): crt0 has cleared the .bss and applied the relocations, libnx and
 * newlib are not set up. So no malloc and no log. What goes wrong before the program is in place leaves everything as it
 * was: libnx is set up after all, and main() says it on the screen, with its number (2351-0001 and on). The one a player
 * meets is the Album's applet, whose memory holds the plain program but not the pack beside it: until build 147 the menu
 * came back without a word. Not in an emulator, which has no process handle to give: there the plain NRO is the one to
 * use. */

#include <stdio.h>
#include <string.h>

#include <switch.h>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include "../platform/nx_image_place.h"
#include "nx_pack.h"

enum { NO_PACK = 1, NO_HEAP, NO_MEMORY, BAD_PACK, BAD_PROGRAM, NO_PLACE, NO_MAP, NO_PERMISSION };
#define FAILED(why) MAKERESULT(351, (why))

#define KEEP_FREE (32ull << 20)         /* what the program must find to say that there is too little (the Album's applet) */

#ifndef NX_PACK_TEST
extern const u8 nx_pack_data[];
#else
static const u8 *nx_pack_data;         /* src/pack/test reads a pack from a file */
#endif
__attribute__((noreturn)) void nx_pack_go(void *ctx, u64 program);
__attribute__((noreturn)) void nx_pack_exit(int rc);

u64 nx_pack_program;                    /* its address once it runs (nx_pack_start.s sends the faults there) */

static struct {
    Handle process;
    u64 dst, src, size;
    LoaderReturnFn back;
} s;
static ConfigEntry list[64];

void __real___libnx_init(void *ctx, Handle main_thread, LoaderReturnFn back);

static u32 wrong;                       /* why the program is not there: main() says it */

/* libnx as in any NRO, from hbloader's own list: crt0 goes on to main(). */
static void give_up(u32 why, void *ctx, Handle main_thread, LoaderReturnFn back)
{
    wrong = why;
    __real___libnx_init(ctx, main_thread, back);
}

#ifndef NX_PACK_TEST
static void centred(int row, const char *color, const char *text)
{
    for (; *text; row += 2) {
        const int n = (int)strcspn(text, "\n");
        printf("\x1b[%d;%dH%s%.*s\x1b[0m", row, n < 80 ? (80 - n) / 2 + 1 : 1, color, n, text);
        text += n + (text[n] != 0);
    }
}

int main(void)
{
    const AppletType type = appletGetAppletType();
    const bool applet = type != AppletType_Application && type != AppletType_SystemApplication;
    const bool damaged = wrong == NO_PACK || wrong == BAD_PACK || wrong == BAD_PROGRAM;
    char code[32];
    snprintf(code, sizeof code, "2351-%04u", (unsigned)wrong);
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    centred(5, "\x1b[31;1m", "Demon's Souls");
    /* (the first one in the words of nx_game_main.c, which says it when the program did start) */
    if (wrong == NO_MEMORY && applet) {
        centred(9, "\x1b[37;1m", "The game was started as an applet");
        centred(13, "", "It gets too little memory that way:\n"
                        "this is what happens from the album's homebrew menu.\n\n"
                        "Start it from its Home menu icon (forwarder), made in Sphaira\n"
                        "with 4 CPU cores: select Demon's Souls, press X, choose\n"
                        "Install Forwarder, and set CPU Cores to 4 (Advanced).");
    } else if (damaged) {
        centred(9, "\x1b[37;1m", "The game's program is damaged");
        centred(13, "", "Copy demons-souls.nro to the SD card again, from the zip.\n"
                        "Your saves are not in it.");
    } else {
        centred(9, "\x1b[37;1m", "The game could not start");
        centred(13, "", "Restart the console and try again. If it comes back, please open\n"
                        "an issue with the number below.");
    }
    centred(31, "", "+ : exit");
    centred(36, "\x1b[30;1m", "github.com/liartes/demons-souls-nx");
    centred(38, "\x1b[30;1m", code);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return 0;
}
#endif

/* The distances back in the bl and adrp instructions (tools/pack_nro.py, places()). */
static void distances(u32 *code, u32 count)
{
    for (u32 i = 0; i < count; i++) {
        const u32 w = code[i];
        if (w >> 26 == 0x25)
            code[i] = 0x94000000u | ((w - i) & 0x03FFFFFFu);
        else if ((w & 0x9F000000u) == 0x90000000u) {
            const u32 page = ((((w >> 5) & 0x7FFFFu) << 2 | ((w >> 29) & 3u)) - (i >> 10)) & 0x1FFFFFu;
            code[i] = (w & 0x9F00001Fu) | (page & 3u) << 29 | (page >> 2) << 5;
        }
    }
}

static u32 unpack(const nx_pack_head *h, u8 *program, void *work, size_t work_size)
{
    ZSTD_DCtx *z = ZSTD_initStaticDCtx(work, work_size);
    if (!z || ZSTD_decompressDCtx(z, program, h->program, h + 1, h->packed) != h->program)
        return BAD_PACK;                /* (the frame has a checksum) */
    distances((u32 *)program, h->text / 4);
    return 0;
}

/* The NRO's header: three segments in whole pages, one after the other. */
typedef struct { u32 magic, version, size, flags; struct { u32 at, size; } segment[3]; u32 bss; } nro_head;

static bool program_ok(const nx_pack_head *h, const nro_head *n)
{
    u32 end = 0;
    for (int i = 0; i < 3; i++) {
        if (n->segment[i].at != end || (n->segment[i].size & 0xFFF) || n->segment[i].size > h->program - end)
            return false;
        end += n->segment[i].size;
    }
    return !memcmp(&n->magic, "NRO0", 4) && end == h->program && n->size == h->program && n->bss == h->bss &&
           n->segment[0].size == h->text;
}

void __wrap___libnx_init(void *ctx, Handle main_thread, LoaderReturnFn back)
{
    const u64 start = armGetSystemTick();
    const nx_pack_head *h = (const nx_pack_head *)nx_pack_data;
    if (!ctx) {
        static const char say[] = "Demon's Souls: this NRO is packed and needs hbloader; an emulator takes the plain one";
        svcOutputDebugString(say, sizeof say - 1);
        svcBreak(BreakReason_Panic, FAILED(NO_HEAP), 0);
        svcExitProcess();
    }
    if (memcmp(h->magic, NX_PACK_MAGIC, 8) || h->version != NX_PACK_VERSION)
        return give_up(NO_PACK, ctx, main_thread, back);

    /* hbloader's list, with room for a line of our own */
    ConfigEntry *heap = NULL;
    Handle process = INVALID_HANDLE;
    u32 n = 0;
    for (const ConfigEntry *e = ctx; e->Key != EntryType_EndOfList && n < 62; e++, n++) {
        list[n] = *e;
        if (e->Key == EntryType_OverrideHeap)
            heap = &list[n];
        else if (e->Key == EntryType_ProcessHandle)
            process = (Handle)e->Value[0];
    }
    const ConfigEntry last = ((const ConfigEntry *)ctx)[n];
    if (!heap || process == INVALID_HANDLE || last.Key != EntryType_EndOfList)
        return give_up(NO_HEAP, ctx, main_thread, back);

    /* [the program and its .bss, on a 2 MB boundary | its heap, where the unpacker works first] */
    const u64 size = ((u64)h->program + h->bss + 0xFFF) & ~0xFFFull;
    const u64 src = (heap->Value[0] + BLOCK - 1) & ~(BLOCK - 1);
    const u64 after = (src + size + BLOCK - 1) & ~(BLOCK - 1);
    const size_t work_size = ZSTD_estimateDCtxSize();
    if (after + work_size + KEEP_FREE > heap->Value[0] + heap->Value[1])
        return give_up(NO_MEMORY, ctx, main_thread, back);
    u8 *const program = (u8 *)src;
    const u32 bad = unpack(h, program, (void *)after, work_size);
    if (bad)
        return give_up(bad, ctx, main_thread, back);
    nro_head nro;
    memcpy(&nro, program + 0x10, sizeof nro);
    if (!program_ok(h, &nro))
        return give_up(BAD_PROGRAM, ctx, main_thread, back);
    memset(program + h->program, 0, size - h->program);
    armDCacheFlush(program, size);

    const u64 here = (u64)nx_pack_data;
    u64 dst = find_place(here + h->packed, size);
    if (!dst)
        dst = find_place(info(InfoType_AslrRegionAddress), size);
    if (!dst)
        return give_up(NO_PLACE, ctx, main_thread, back);
    if (R_FAILED(svcMapProcessCodeMemory(process, dst, src, size)))
        return give_up(NO_MAP, ctx, main_thread, back);
    static const u32 perm[3] = {Perm_Rx, Perm_R, Perm_Rw};
    for (int i = 0; i < 3; i++) {
        const u64 bytes = i == 2 ? size - nro.segment[2].at : nro.segment[i].size;
        if (bytes && R_FAILED(svcSetProcessMemoryPermission(process, dst + nro.segment[i].at, bytes, perm[i]))) {
            svcUnmapProcessCodeMemory(process, dst, src, size);
            return give_up(NO_PERMISSION, ctx, main_thread, back);
        }
    }
    armICacheInvalidate((void *)dst, h->text);

    s.process = process;
    s.back = back;
    s.dst = dst;
    s.src = src;
    s.size = size;
    heap->Value[1] -= after - heap->Value[0];
    heap->Value[0] = after;
    list[n].Key = NX_PACK_KEY;
    list[n].Flags = 0;
    list[n].Value[0] = armTicksToNs(armGetSystemTick() - start) / 1000000;
    list[n].Value[1] = h->packed;
    list[n + 1] = last;
    nx_pack_program = dst;
    nx_pack_go(list, dst);
}

/* The program's end: its memory back to the heap, for hbloader's next NRO. */
void nx_pack_exit(int rc)
{
    nx_pack_program = 0;
    svcUnmapProcessCodeMemory(s.process, s.dst, s.src, s.size);
    s.back(rc);
    __builtin_unreachable();
}

/* test_nx_pads.c -- every controller is player 1's (nx_sdl3.c's SDL_UpdateGamepads), with made-up controllers, on a PC:
 *   sed -n '/^\/\* The states newer/,/^void SDL_FlushEvents/p' src/platform/nx_sdl3.c | sed '$d' > /tmp/pads.inc
 *   cc -std=gnu17 -Wall -I /tmp -o /tmp/test_nx_pads src/platform/tests/test_nx_pads.c && /tmp/test_nx_pads */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32; typedef int64_t s64;
typedef enum { HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4, HidNpadIdType_No5, HidNpadIdType_No6,
               HidNpadIdType_No7, HidNpadIdType_No8, HidNpadIdType_Other = 0x10, HidNpadIdType_Handheld = 0x20 } HidNpadIdType;
enum { HidNpadStyleTag_NpadFullKey = 1, HidNpadStyleTag_NpadHandheld = 2, HidNpadStyleTag_NpadJoyDual = 4,
       HidNpadStyleTag_NpadJoyLeft = 8, HidNpadStyleTag_NpadJoyRight = 16, HidNpadAttribute_IsConnected = 1 };
typedef struct { s32 x, y; } HidAnalogStickState;
typedef struct { u64 sampling_number, buttons; HidAnalogStickState analog_stick_l, analog_stick_r; u32 attributes; } HidNpadCommonState;
#define TAP_MS 100

static struct { u32 style; int n; HidNpadCommonState st[16]; } pads[33];
static u64 tick;
static u64 armGetSystemTick(void) { return tick; }
static u64 armNsToTicks(u64 ns) { return ns; }
static u32 hidGetNpadStyleSet(HidNpadIdType id) { return pads[id].style; }
static size_t get(HidNpadIdType id, HidNpadCommonState *o, size_t c)
{ size_t n = (size_t)pads[id].n < c ? (size_t)pads[id].n : c; memcpy(o, pads[id].st, n * sizeof *o); return n; }
#define hidGetNpadStatesHandheld get
#define hidGetNpadStatesFullKey get
#define hidGetNpadStatesJoyDual get
#define hidGetNpadStatesJoyLeft get
#define hidGetNpadStatesJoyRight get
static void SDL_LockJoysticks(void) {} static void SDL_UnlockJoysticks(void) {}
static char last[200];
static void nx_log(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(last, sizeof last, f, a); va_end(a); }
static bool s_pad_connected; static u64 s_down, s_until[64]; static HidAnalogStickState s_left, s_right;
#include "pads.inc"

static u64 sample = 100;
static void push(HidNpadIdType id, u32 style, u64 buttons, s32 lx, s32 rx)
{
    memmove(pads[id].st + 1, pads[id].st, 15 * sizeof pads[id].st[0]);
    pads[id].st[0] = (HidNpadCommonState){++sample, buttons, {lx, 0}, {rx, 0}, HidNpadAttribute_IsConnected};
    pads[id].style = style; if (pads[id].n < 16) pads[id].n++;
}
static int bad;
#define OK(cond) do { if (!(cond)) { bad++; printf("line %d: %s (down %llx, left %d, right %d, %s)\n", __LINE__, #cond, (unsigned long long)s_down, s_left.x, s_right.x, last); } } while (0)
static void poll(void) { SDL_UpdateGamepads(); tick += 200000000; }   /* (past the taps' 100 ms) */

int main(void)
{
    enum { H = HidNpadIdType_Handheld, P1 = HidNpadIdType_No1, P2 = HidNpadIdType_No2, P3 = HidNpadIdType_No3 };
    poll(); OK(!s_pad_connected && !s_down);
    push(H, 2, 1, 5000, 0); poll(); OK(s_pad_connected && s_down == 1 && s_left.x == 5000);       /* the console's own alone */
    push(P1, 1, 0, 30, 0); poll(); OK(s_down == 1 && s_left.x == 5000);                           /* one by Bluetooth, untouched: the console's still plays */
    push(P1, 1, 2, -20000, 300); poll(); OK(s_down == 3 && s_left.x == -20000 && s_right.x == 300);   /* both at once */
    push(H, 2, 0, 0, 0); push(P2, 1, 4, 0, 0); poll(); OK(s_down == 6);                           /* the system's player 2 plays too */
    push(P1, 1, 0, 0, 0); push(P2, 1, 0, 0, 0); poll(); poll(); OK(!s_down && !s_left.x);
    push(P2, 1, 8, 0, 0); push(P2, 1, 0, 0, 0); SDL_UpdateGamepads(); OK(s_down == 8);            /* a tap between two reads, on the second one */
    tick += 50000000; SDL_UpdateGamepads(); OK(s_down == 8);                                      /* it stays down 100 ms */
    tick += 60000000; SDL_UpdateGamepads(); OK(!s_down);
    pads[P1].n = pads[P2].n = 0; pads[P1].style = pads[P2].style = 0; push(H, 2, 16, 0, 0); poll();   /* they go: nothing stays pressed */
    OK(s_pad_connected && s_down == 16 && strstr(last, "own") && !strstr(last, "1 2"));
    push(H, 2, 0, 0, 0); poll(); push(P3, 1, 32, 0, 0); push(P3, 1, 0, 0, 0); poll(); OK(!s_down);   /* what one did before it came is not read */
    pads[H].n = pads[P3].n = 0; pads[H].style = pads[P3].style = 0;
    push(P1, 8, 1, 7000, 0); push(P2, 16, 2, 0, 9000); poll(); OK(s_down == 3 && s_left.x == 7000 && s_right.x == 9000);   /* two Joy-Cons apart make one */
    pads[P1].st[0].attributes = pads[P2].st[0].attributes = 0; poll(); OK(!s_pad_connected && !s_down && !s_left.x);
    printf("%s\n", bad ? "FAILED" : "all right"); return bad != 0;
}

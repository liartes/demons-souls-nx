/* test_nx_log_level.c -- what the log keeps with the warnings only (nx_log_level.h, and nx_log.c's line_put), on a PC:
 *   sed -n '/^static int s_warnings/,/^static int ring_write/p' src/platform/nx_log.c | sed '$d' > /tmp/line_put.inc
 *   cc -std=gnu17 -Wall -I /tmp -I src/platform -o /tmp/test_nx_log_level src/platform/tests/test_nx_log_level.c
 *   /tmp/test_nx_log_level [a log: what is kept of it goes to stdout] */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nx_log_level.h"

typedef uint32_t u32;
static char out[1 << 24];
static u32 out_n;
static void ring_put(const char *d, u32 n) { memcpy(out + out_n, d, n); out_n += n; out[out_n] = 0; }
#include "line_put.inc"

static int bad;
static void check(const char *in, const char *want, u32 step)
{
    out_n = 0; out[0] = 0; s_kept = 1; s_long = 0; s_line_n = 0;
    for (u32 i = 0, n = (u32)strlen(in); i < n; i += step) line_put(in + i, n - i < step ? n - i : step);
    if (strcmp(out, want)) { bad++; printf("by %u: <%.60s> gave <%.60s>\n", step, in, out); }
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        FILE *f = fopen(argv[1], "rb"); char b[777]; size_t n;
        if (!f) return 1;
        while ((n = fread(b, 1, sizeof b, f))) line_put(b, (u32)n);
        fclose(f); fwrite(out, 1, out_n, stdout); return 0;
    }
    static char big[2000], big_tag[2000];
    memset(big, 'x', 1500); strcpy(big + 1500, "\n"); memset(big_tag, 'x', 1500); memcpy(big_tag, "[dk] ", 5); strcpy(big_tag + 1500, "\n");
    static const char *const kept[] = { "[dk] shaders: 3 compiled, 1 failed\n", "[dk] shaders: 3 compiled, 10 failed\n", "a plain line\n", "\n",
        "[fs] open FAIL 'a'\n", "guest memory after 9 s: 3 refused\n", "sound: 48000 frames a second mixed, 12 buffers short of sound\n",
        "sound: 48000 frames a second mixed, 10 buffers short of sound\n", "late: 2 images\n", "cpu: 20 threads\n", "[hle] UNRESOLVED NID 1\n  detail\n\tmore\n" };
    static const char *const left[] = { "[dk] shaders: 3 compiled, 0 failed\n", "[fs] open 'a' -> fd 3\n", "guest memory after 9 s: 0 refused\n",
        "frames: 300 in the last 10.0 s\n", "sound: 48000 frames a second mixed, 0 buffers short of sound\n", "thread: 3 is spu1\n",
        "[cellGcmSys] a\n  detail\n", "[fs] open FAIL '/dev_hdd1/cache/1/2' -> 'hdd1:/cache/1/2'\n" };
    for (u32 step = 1; step < 700; step = step * 3 + 1) {
        for (unsigned i = 0; i < sizeof kept / sizeof *kept; i++) check(kept[i], kept[i], step);
        for (unsigned i = 0; i < sizeof left / sizeof *left; i++) check(left[i], "", step);
        check(big, big, step); check(big_tag, "", step);
        check("[a] b\nplain\n[a] error\n[a] b\n", "plain\n[a] error\n", step);
    }
    printf("%s\n", bad ? "FAILED" : "all right");
    return bad != 0;
}

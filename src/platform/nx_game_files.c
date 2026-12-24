/* nx_game_files.c -- the first start compares the player's game files with the disc's, as ds2-nx's ds2_game_files.cpp
 * (2026-12-09, the user's wish): each file of nx_game_files_list.inc (tools/liste_fichiers_jeu.py: name, size and
 * SHA-256 of what the port reads) is read once and its SHA-256 compared. files_checked.txt, beside the NRO, has a line
 * for each file found right, so it is read once and a start cut short goes on from there; the wrong ones are read again
 * at each start, until they are right. What is wrong is said on the screen (nx_screen_message), and the player may play
 * anyway. It catches what the checks before it (nx_install.c) do not: a bad copy, a failing card. On by default since 2026-12-10
 * (DESNX_VERIFY_FILES=0: off); Erista: 8.7 GB in 163 s, 0 wrong. */
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "nx_install.h"
#include "nx_log.h"
#include "nx_paths.h"

typedef struct {
    const char *name;   /* under the game's folder */
    unsigned long long size;
    const char *sha256;
} Listed;
static const Listed k_list[] = {
#include "nx_game_files_list.inc"
};
#define N_LISTED (sizeof k_list / sizeof k_list[0])
/* The game's program, decrypted by RPCS3: the player's, beside the NRO. Checked first. */
static const Listed k_eboot = {"EBOOT.elf", 28223048, "ad67e0b852faa2b459a2344f80dbae21ce3c92263ebea67c643231c653e30ed3"};
static const Listed *listed(unsigned k) { return k ? &k_list[k - 1] : &k_eboot; }
#define N_ALL ((unsigned)N_LISTED + 1)

#define CHECKED_FILE NX_APP_DIR "/files_checked.txt"

static u64 fnv(const char *s, size_t n)
{
    u64 h = 14695981039346656037ull;
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 1099511628211ull; }
    return h | 1;
}

/* files_checked.txt's line for a file: with its checksum, so that a list that changes has the file read again. */
static size_t checked_line(const Listed *f, char *out, size_t cap)
{
    return (size_t)snprintf(out, cap, "%s %s", f->sha256, f->name);
}

/* The files to read: those without their line in files_checked.txt. */
static unsigned *s_todo;
static unsigned s_ntodo;

int nx_game_files_needed(void)
{
    const char *e = getenv("DESNX_VERIFY_FILES");
    if (e && *e == '0') return 0;   /* (on by default since 2026-12-10: Erista, 8.7 GB in 163 s, 0 wrong) */
    const unsigned cap = 1u << 15;   /* past twice the list */
    u64 *set = (u64 *)calloc(cap, sizeof *set);
    if (!set) return 0;
    FILE *f = fopen(CHECKED_FILE, "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            size_t n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
            const u64 h = fnv(line, n);
            for (unsigned i = (unsigned)(h >> 49) & (cap - 1);; i = (i + 1) & (cap - 1)) {
                if (set[i] == h) break;
                if (!set[i]) { set[i] = h; break; }
            }
        }
        fclose(f);
    }
    free(s_todo);
    s_todo = (unsigned *)malloc(N_ALL * sizeof *s_todo);
    s_ntodo = 0;
    for (unsigned k = 0; s_todo && k < N_ALL; k++) {
        char line[512];
        const size_t n = checked_line(listed(k), line, sizeof line);
        const u64 h = fnv(line, n);
        int there = 0;
        for (unsigned i = (unsigned)(h >> 49) & (cap - 1); set[i]; i = (i + 1) & (cap - 1))
            if (set[i] == h) { there = 1; break; }
        if (!there) s_todo[s_ntodo++] = k;
    }
    free(set);
    nx_log("game files: %u of %u to check%s\n", s_ntodo, N_ALL, s_ntodo == N_ALL ? " (the first start)" : "");
    return s_ntodo != 0;
}

/* Reads and compares the files to check. `poll`: the bytes read so far, of how many, the file; nonzero stops (the rest
 * at the next start). What to tell the player in `out` (no title: nothing). Returns the files found wrong. */
int nx_game_files_verify(int (*poll)(u64 done, u64 total, const char *name), NxProblem *out)
{
    char *const report = out->text;
    const size_t cap = sizeof out->text;
    out->title[0] = report[0] = 0;
    u64 total = 0, before = 0;
    for (unsigned i = 0; i < s_ntodo; i++) total += listed(s_todo[i])->size;
    const size_t bufsize = 4u << 20;
    u8 *buf = (u8 *)malloc(bufsize);
    if (!buf) return 0;
    FILE *checked = fopen(CHECKED_FILE, "a");
    int wrong = 0, stopped = 0, missing = 0, unread = 0, unsaved = !checked, eboot_wrong = 0;
    size_t at = 0;
    u64 t_read = 0, t_hash = 0, t_poll = 0;   /* ticks: where the time goes (the log's last line) */
    const u64 t_all = armGetSystemTick();
    u64 last_poll = 0;   /* the screen at most every 100 ms: each draw waits for the display (~16 ms), 12,568 files */
    for (unsigned t = 0; t < s_ntodo && !stopped; t++) {
        const Listed *f = listed(s_todo[t]);
        if (poll && armTicksToNs(armGetSystemTick() - last_poll) > 100000000ull) {
            const u64 p0 = armGetSystemTick();
            last_poll = p0;
            const int st = poll(before, total, f->name);
            t_poll += armGetSystemTick() - p0;
            if (st) { stopped = 1; break; }
        }
        char path[600];
        snprintf(path, sizeof path, "%s/%s", f == &k_eboot ? NX_APP_DIR : NX_GAME_DIR, f->name);
        const char *what = NULL;
        const int fd = open(path, O_RDONLY);
        if (fd < 0) {
            const int e = errno;
            what = e == ENOENT ? "missing" : "cannot be opened";
            if (e == ENOENT) missing++; else unread++;
            nx_log("game files: %s: %s (errno %d)\n", f->name, what, e);
        } else {
            int failed = 0;
            Sha256Context c;
            sha256ContextCreate(&c);
            u64 done = 0;
            for (;;) {
                const u64 r0 = armGetSystemTick();
                const ssize_t n = read(fd, buf, bufsize);
                const u64 r1 = armGetSystemTick();
                t_read += r1 - r0;
                if (n < 0) failed = errno ? errno : EIO;
                if (n <= 0) break;
                sha256ContextUpdate(&c, buf, (size_t)n);
                done += (u64)n;
                const u64 r2 = armGetSystemTick();
                t_hash += r2 - r1;
                if (poll && armTicksToNs(r2 - last_poll) > 100000000ull) {
                    last_poll = r2;
                    const int st = poll(before + (done < f->size ? done : f->size), total, f->name);
                    t_poll += armGetSystemTick() - r2;
                    if (st) { stopped = 1; break; }
                }
            }
            close(fd);
            if (stopped) break;
            if (failed) {
                what = "cannot be read";
                unread++;
                nx_log("game files: %s: cannot be read after %llu bytes (errno %d)\n", f->name, (unsigned long long)done, failed);
            } else if (done != f->size) {
                what = "wrong size";
                nx_log("game files: %s: %llu bytes, %llu on the disc\n", f->name, (unsigned long long)done, f->size);
            } else {
                u8 h[SHA256_HASH_SIZE];
                char hex[2 * SHA256_HASH_SIZE + 1];
                sha256ContextGetHash(&c, h);
                for (int i = 0; i < SHA256_HASH_SIZE; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
                if (strcmp(hex, f->sha256)) {
                    what = "damaged or different";
                    nx_log("game files: %s: SHA-256 %s, %s on the disc\n", f->name, hex, f->sha256);
                }
            }
        }
        before += f->size;
        if (what) {
            if (f == &k_eboot) eboot_wrong = 1;
            if (wrong < 5 && at < cap) at += (size_t)snprintf(report + at, cap - at, "%s (%s)\n", f->name, what);
            wrong++;
        } else if (checked) {
            char line[512];
            checked_line(f, line, sizeof line);
            if (fprintf(checked, "%s\n", line) < 0) unsaved = 1;
        }
    }
    if (checked && fclose(checked)) unsaved = 1;
    if (unsaved) nx_log("game files: files_checked.txt cannot be written: the check will be done again at the next start\n");
    free(buf);
    nx_log("game files: %d wrong%s; %.1f MB in %.1f s: reads %.1f s, SHA-256 %.1f s, the screen %.1f s\n", wrong,
           stopped ? " (stopped: the rest at the next start)" : "", (double)before / 1e6,
           armTicksToNs(armGetSystemTick() - t_all) / 1e9, armTicksToNs(t_read) / 1e9, armTicksToNs(t_hash) / 1e9,
           armTicksToNs(t_poll) / 1e9);
    if (!wrong) {
        if (unsaved && !stopped) {
            snprintf(out->title, sizeof out->title, "The SD card is full, or cannot be written to");
            snprintf(report, cap, "The game files are right, but the game cannot keep a note of it: they will be checked again\nat each start. "
                     "It cannot save your progress either.\n\nMake room on the SD card, or check it.");
        }
        return 0;
    }
    snprintf(out->title, sizeof out->title, "%d game file%s not the same as on the disc", wrong, wrong > 1 ? "s are" : " is");
    if (wrong > 5 && at < cap) at += (size_t)snprintf(report + at, cap - at, "and %d more (the list is in SD_LOG/" NX_LOG_FILE ")\n", wrong - 5);
    if (at < cap)
        at += (size_t)snprintf(report + at, cap - at, "\n%s\n%s",
                 missing > 20 ? "The copy to the SD card is not complete: copy the whole folder PS3_GAME again."
                 : unread ? "The SD card gives errors: test it (with h2testw or F3, for example), then copy these files again."
                          : "Copy these files to the SD card again, from your disc's copy on your computer.",
                 "If this message comes back, extract them again from your disc, or check the SD card.\n");
    if (at < cap && eboot_wrong)
        at += (size_t)snprintf(report + at, cap - at, "EBOOT.elf: decrypt EBOOT.BIN again with RPCS3.\n");
    if (at < cap) snprintf(report + at, cap - at, "\nThe game may crash or stop if you play like this.");
    return wrong;
}

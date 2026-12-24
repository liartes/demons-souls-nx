/* nx_log_level.h -- which lines the log keeps when it holds the warnings only (nx_log.c; DESNX_LOG=all keeps every line).
 *
 * The lines come from the port, the runtime and Soulbrandt, by printf: none says how serious it is, so it is read from the line.
 *   "[part] ..." and the port's regular reports: kept when they name a trouble ("failed", but not "0 failed");
 *   an indented line: as the line it follows;
 *   anything else (the start's lines, the late images, what a setting asked for): kept.
 * No libnx here: src/platform/tests/test_nx_log_level.c runs it on a PC. */

#ifndef NX_LOG_LEVEL_H
#define NX_LOG_LEVEL_H

#include <string.h>
#include <strings.h>

/* A word of trouble in the line, whose count is not 0. */
static inline int nx_log_trouble(const char *s)
{
    static const char *const words[] = {
        "fail", "error", "refus", "reject", "unlifted", "unsupported", "unimplemented", "unresolved", "mismatch", "corrupt",
        "not found", "missing", "could not", "cannot", "can't", "did not", "warn", "stuck", "invalid", "unknown", "lost",
        "out of memory", "abort", "crash", "does not end",
    };
    for (const char *p = s; *p; p++) {
        if (p - s >= 2 && p[-1] == ' ' && p[-2] == '0' && (p - s == 2 || p[-3] < '0' || p[-3] > '9'))
            continue;
        for (unsigned i = 0; i < sizeof words / sizeof *words; i++)
            if ((*p | 32) == words[i][0] && !strncasecmp(p, words[i], strlen(words[i])))
                return 1;
    }
    return 0;
}

/* `before`: what was answered for the line before. */
static inline int nx_log_is_warning(const char *line, int before)
{
    static const char *const reports[] = {      /* (nx_game_main.c, every ten seconds, and a line a thread) */
        "frames: ", "images: ", "gpu queue: ", "heap: ", "copies: ", "cards: ", "shadow: ", "thread: ", "threads: ",
        "cull: an image", "files so far: ", "cache in memory: ", "guest memory after ", "place: ",
    };
    if (*line == ' ' || *line == '\t')
        return before;
    if (!strncmp(line, "[fs] open FAIL '/dev_hdd1/cache/", 32))     /* the game looks in its cache first, for each file */
        return 0;
    if (*line == '[')
        return nx_log_trouble(line);
    if (!strncmp(line, "sound: ", 7))
        return !strstr(line, " 0 buffers short");
    for (unsigned i = 0; i < sizeof reports / sizeof *reports; i++)
        if (!strncmp(line, reports[i], strlen(reports[i])))
            return nx_log_trouble(line);
    return 1;
}

#endif /* NX_LOG_LEVEL_H */

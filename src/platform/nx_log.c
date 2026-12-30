/* nx_log.c -- the log file in SD_LOG, and nxlink when it is connected. */

#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>

#include <switch.h>

#include "nx_log.h"
#include "nx_log_level.h"
#include "nx_paths.h"

/* DESNX_SPURS_LOG=1 (settings.txt): a line for each SPURS taskset, event flag and queue the game makes and ends: 15 a job,
 * 2 700 in the ten seconds of an area's load, made by the threads that load it (cellSpurs.c, spu_workload.c, sys_event.c). */
int g_spurs_log;

/* A thread as the log names it ("thread: <n> is <name>", nx_place.c). */
unsigned nx_thread_number(void)
{
    return (unsigned)(uintptr_t)pthread_self();
}

static FILE *log_file;
static int nxlink_fd = -1;

/* What is printed goes to memory, and one thread writes it to the SD card, four times a second. Written by
 * the thread that printed it, a line took that thread 5 to 13 ms: the game's drawing thread printed one a
 * frame, and stood still for a quarter of each frame while others waited for the stream's lock. A kill
 * from the HOME menu loses the last quarter of a second; a crash does not (nx_log_drain, nx_crash.c). */
#define RING (1u << 20)
static char s_ring[RING];
static u64 s_in, s_out;                 /* bytes, ever */
static u32 s_lost;
static Mutex s_ring_lock, s_file_lock;
static int s_raw = -1;                  /* the log file's descriptor */
static Thread s_writer;
static Mutex s_stop_lock;
static CondVar s_stop_wake;
static bool s_stop;

static void ring_put(const char *data, u32 n)       /* (with s_ring_lock held) */
{
    if ((u64)n > RING - (s_in - s_out)) {
        s_lost += n;
    } else {
        for (u32 i = 0; i < n;) {
            const u32 at = (u32)(s_in % RING), k = RING - at < n - i ? RING - at : n - i;
            memcpy(s_ring + at, data + i, k);
            s_in += k;
            i += k;
        }
    }
}

/* The warnings only (nx_log_level): a line is put together here, then kept or left out whole. One longer than the buffer is
 * judged by its beginning. */
static int s_warnings;
static char s_line[512];
static u32 s_line_n;
static int s_kept = 1, s_long;          /* the last line's answer; that line is not over yet */

static void line_put(const char *data, u32 n)       /* (with s_ring_lock held) */
{
    while (n) {
        const char *end = memchr(data, '\n', n);
        u32 k = end ? (u32)(end - data) + 1 : n;
        if (s_long) {
            if (s_kept) ring_put(data, k);
            if (end) s_long = 0;
        } else {
            if (k > sizeof s_line - 1 - s_line_n) {
                k = (u32)sizeof s_line - 1 - s_line_n;
                end = NULL;
            }
            memcpy(s_line + s_line_n, data, k);
            s_line_n += k;
            if (end || s_line_n == sizeof s_line - 1) {
                s_line[s_line_n] = '\0';
                s_kept = nx_log_is_warning(s_line, s_kept);
                if (s_kept) ring_put(s_line, s_line_n);
                s_line_n = 0;
                s_long = !end;
            }
        }
        data += k;
        n -= k;
    }
}

static int ring_write(void *cookie, const char *data, _READ_WRITE_BUFSIZE_TYPE n)
{
    (void)cookie;
    mutexLock(&s_ring_lock);
    if (s_warnings)
        line_put(data, (u32)n);
    else
        ring_put(data, (u32)n);
    mutexUnlock(&s_ring_lock);
    return (int)n;
}

void nx_log_level(void)
{
    const char *e = getenv("DESNX_LOG");
    const int all = e && !strcmp(e, "all");
    nx_log("log: %s\n", all ? "every line (DESNX_LOG=all)" : "the warnings only; DESNX_LOG=all in settings.txt: every line");
    if (all)
        return;
    setenv("PS3_VERBOSE", "0", 0);      /* the runtime's (ps3_log.h): without it, a stderr that is no terminal means every line */
    mutexLock(&s_ring_lock);
    s_warnings = 1;
    mutexUnlock(&s_ring_lock);
}

static void drain(void)                 /* (with s_file_lock held) */
{
    for (;;) {
        mutexLock(&s_ring_lock);
        const u32 at = (u32)(s_out % RING), left = (u32)(s_in - s_out), k = RING - at < left ? RING - at : left;
        mutexUnlock(&s_ring_lock);
        if (!k)
            return;
        write(s_raw, s_ring + at, k);   /* (nobody writes over what is not out yet) */
        mutexLock(&s_ring_lock);
        s_out += k;
        mutexUnlock(&s_ring_lock);
    }
}

/* Every ten seconds, what was written is made safe on the card too: after a freeze and a forced restart, a file never synced
 * keeps size 0. (Until 2026-12-24 the game's report asked for it by the stream's descriptor, and that stream has none.) */
static void writer(void *arg)
{
    (void)arg;
    u64 synced = 0;
    for (u32 n = 1;; n++) {
        mutexLock(&s_stop_lock);
        if (!s_stop)
            condvarWaitTimeout(&s_stop_wake, &s_stop_lock, 250000000ull);
        const bool stop = s_stop;
        mutexUnlock(&s_stop_lock);
        if (stop)
            return;
        mutexLock(&s_file_lock);
        drain();
        if (n % 40 == 0 && s_out != synced) {
            synced = s_out;
            fsync(s_raw);
        }
        mutexUnlock(&s_file_lock);
    }
}

/* Now: at the exit and from the crash report, whose thread may hold a lock. */
void nx_log_drain(void)
{
    if (s_raw < 0)
        return;
    for (int i = 0; i < 50; i++) {
        if (mutexTryLock(&s_file_lock)) {
            if (mutexTryLock(&s_ring_lock)) {
                mutexUnlock(&s_ring_lock);
                drain();
            }
            mutexUnlock(&s_file_lock);
            return;
        }
        svcSleepThread(10000000ll);
    }
}

/* The program's code goes away at its end (nx_image_exit, or hbloader's unmap): the writer, asleep in it, woke up in nothing and
 * the console reported a crash each time the game was left from a message of its start (issue 7's two reports). So it is
 * stopped and waited for. The first atexit of the program, so the last one run: what the others print is still written. */
static void stop_writer(void)
{
    mutexLock(&s_stop_lock);
    s_stop = true;
    condvarWakeAll(&s_stop_wake);
    mutexUnlock(&s_stop_lock);
    threadWaitForExit(&s_writer);
    threadClose(&s_writer);
    if (log_file)
        fflush(log_file);
    nx_log_drain();
}

void nx_log_init(const char *version)
{
    mkdir(NX_APP_DIR, 0777);
    mkdir(NX_LOG_DIR, 0777);

    /* keep the previous run: it is the one that went wrong */
    remove(NX_LOG_DIR "/" NX_LOG_FILE_OLD);
    rename(NX_LOG_DIR "/" NX_LOG_FILE, NX_LOG_DIR "/" NX_LOG_FILE_OLD);

    s_raw = open(NX_LOG_DIR "/" NX_LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (s_raw >= 0 && R_SUCCEEDED(threadCreate(&s_writer, writer, NULL, NULL, 0x4000, 58, -2)) &&
        R_SUCCEEDED(threadStart(&s_writer))) {
        log_file = funopen(NULL, NULL, ring_write, NULL, NULL);
        atexit(stop_writer);
    }
    if (log_file)
        setvbuf(log_file, NULL, _IOLBF, 4096);

    if (__nxlink_host.s_addr != 0 && R_SUCCEEDED(socketInitializeDefault()))
        nxlink_fd = nxlinkStdioForDebug();

    /* Without nxlink, what the libraries print to stderr goes to the log file too, through its
     * descriptor: the SD card's file system lets a file be open for writing once. stdout stays
     * on the screen: a descriptor moved onto the file no longer reaches libnx's console, which
     * left the first build's screen black. The game, with no console, will move stdout too. */
    if (nxlink_fd < 0 && log_file) {
        stderr = log_file;
    }

    time_t now = time(NULL);
    const struct tm *t = localtime(&now);
    nx_log("DemonSoulsNX %s log, %04d-%02d-%02d %02d:%02d:%02d, nxlink %s\n", version,
           t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec,
           nxlink_fd >= 0 ? "on" : "off");
}

/* One stream for all of it, so that its lock keeps lines from different threads apart. The
 * first game run had stdout and stderr as streams of their own on the log's descriptor: each
 * write goes where the descriptor's offset was when it began, so two threads writing at once
 * wrote over each other and moved the offset past a hole, and the SD card filled the holes with
 * whatever its sectors held before. Threads created from now on take these streams with them. */
void nx_log_capture_stdout(void)
{
    fflush(stdout);
    fflush(stderr);
    if (nxlink_fd < 0 && log_file) {
        stdout = log_file;
        stderr = log_file;
    } else {
        stdout = stderr;    /* nxlink's socket: the log file is nx_log's alone */
    }
}

FILE *nx_log_stream(void)
{
    return log_file;
}

void nx_log_shutdown(void)
{
    fflush(stdout);
    if (log_file) {
        fflush(log_file);
        nx_log_drain();
        log_file = NULL;
    }
    if (nxlink_fd >= 0) {
        close(nxlink_fd);
        nxlink_fd = -1;
        socketExit();
    }
}

/* Always to the file; with nxlink also to stderr, which goes to the socket while stdout
 * stays on the screen. */
static void write_line(const char *format, va_list args)
{
    va_list copy;
    if (log_file) {
        va_copy(copy, args);
        vfprintf(log_file, format, copy);
        va_end(copy);
    }
    if (nxlink_fd >= 0) {
        va_copy(copy, args);
        vfprintf(stderr, format, copy);
        va_end(copy);
    }
}

void nx_log(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    write_line(format, args);
    va_end(args);
}

void nx_log_fatal(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    write_line(format, args);
    va_end(args);

    FILE *fatal = fopen(NX_LOG_DIR "/" NX_FATAL_FILE, "w");
    if (fatal) {
        va_start(args, format);
        vfprintf(fatal, format, args);
        va_end(args);
        fclose(fatal);
    }
}

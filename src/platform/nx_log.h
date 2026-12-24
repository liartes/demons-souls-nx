/* nx_log.h -- the log file in SD_LOG, and nxlink when it is connected. */

#ifndef NX_LOG_H
#define NX_LOG_H

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opens SD_LOG/demonsouls_log.txt (the last run's log becomes demonsouls_log_previous.txt)
 * and sends stderr there, or to nxlink when the NRO was started with nxlink -s. */
void nx_log_init(const char *version);
void nx_log_shutdown(void);

/* Once the settings are read: from here on the file keeps the warnings only (nx_log_level.h), or every line with DESNX_LOG=all. */
void nx_log_level(void);

/* The game, which has no text screen and many threads: stdout and stderr become the log's own
 * stream (or nxlink's), for the threads created after this call. */
void nx_log_capture_stdout(void);

/* Writes what is still in memory to the SD card, now. */
void nx_log_drain(void);

/* The log file's stream, or NULL. */
FILE *nx_log_stream(void);

void nx_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

/* Writes SD_LOG/demonsouls_fatal.txt with the message, and logs it. */
void nx_log_fatal(const char *format, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif

#endif /* NX_LOG_H */

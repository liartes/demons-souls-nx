/* dk_store.h -- the shader cache in one file, <shader cache>/dk/shaders.pak, read whole at the start and kept in memory.
 *
 * It holds what the folder held as a file each: the DKSH (<key>.dksh) and the texts they are made from (<key>.vs, .ps).
 * An open costs 10 to 26 ms on the SD card in a folder of a thousand files: 11 s of the start on the Erista, and 35 to
 * 95 ms of the drawing thread's time as the Palace's cart broke (2026-12-23). A record is appended when a shader is new;
 * a torn one (the console turned off) ends the reading, and the next one is written over it. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void dks_open(const char *dir);                                     /* once; dir: the folder of shaders.pak */
int dks_has(const char *name);
int dks_read(const char *name, void **p, size_t *n);                /* a copy, for free(); 1, or 0: not here */
void dks_add(const char *name, const void *p, size_t n);            /* copied; to the file too */
void dks_batch(int on);                                             /* 1: the file stays open between records, until 0 */
void dks_defer(int on);                                             /* 1: dks_add only keeps it in memory, dks_flush writes */
int dks_unwritten(void);
void dks_flush(void);
unsigned dks_count(void);
int dks_at(unsigned i, const char **name);                          /* the i-th record's name, in the file's order */
double dks_megabytes(void);
#ifdef __cplusplus
}
#endif

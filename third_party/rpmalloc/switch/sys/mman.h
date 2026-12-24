/* <sys/mman.h> for rpmalloc.c on the Switch: newlib has none. Never called: rpmalloc is given its own mapping functions
 * (src/gpu/nx_thread_alloc.cpp), which cut up a zone taken from newlib. (From the ds2-nx port.) */
#pragma once
#include <stddef.h>
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 0x20
#define MAP_FAILED ((void*)-1)
#define MADV_DONTNEED 4
static inline void* mmap(void* a, size_t n, int p, int f, int fd, long o) { (void)a; (void)n; (void)p; (void)f; (void)fd; (void)o; return MAP_FAILED; }
static inline int munmap(void* a, size_t n) { (void)a; (void)n; return -1; }
static inline int madvise(void* a, size_t n, int v) { (void)a; (void)n; (void)v; return -1; }

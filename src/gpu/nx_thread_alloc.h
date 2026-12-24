/* nx_thread_alloc.h -- an allocator with a cache for each thread, for the threads that compile shaders.
 *
 * newlib's allocator has one lock for the whole program. Three threads in glslang, SPIRV-Tools and SPIRV-Cross (many
 * small C++ allocations) spend most of their time waiting for it: 7.5 s of thread time a shader on the Lite at 1020 MHz,
 * 2026-12-23. A thread between nx_thread_alloc_on and _off takes its `new`, and uam's malloc, from rpmalloc
 * (third_party/rpmalloc, public domain), in a zone taken once from newlib; the other threads keep newlib. `delete` goes
 * by the address, from any thread. The zone full: newlib again. From the ds2-nx port, where it was measured first. */
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
int nx_thread_alloc_on(void);   /* 0: no zone, the thread keeps newlib. Calls nest */
void nx_thread_alloc_off(void);
void nx_thread_alloc_report(void);   /* a log line */
#ifdef __cplusplus
}
#endif

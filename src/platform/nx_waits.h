/* nx_waits.h -- who waits, how often and how long (nx_waits.c). */
#pragma once
#include <stdint.h>
void nx_waits_report(uint64_t window_ns);
void nx_trace_open(void);          /* DESNX_TRACE, after the settings are read */
void nx_trace_mark(int present);   /* the game asked for a flip (0), the renderer presented (1) */
void nx_trace_late(void);          /* images are being lost: with DESNX_TRACE=late, this is what to keep */
/* An async SPU job in the trace (spu_workload.c): the dispatch, then the run. */
void nx_trace_stamp(uint64_t stamp[2]);
int nx_trace_job_begin(uint64_t *t0, uint64_t *cpu0);
void nx_trace_job_end(int image, const uint64_t stamp[2], uint64_t t0, uint64_t cpu0);

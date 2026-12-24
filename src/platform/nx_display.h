/* nx_display.h -- when the screen shows its images. */
#ifndef NX_DISPLAY_H
#define NX_DISPLAY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* A vblank of the screen: its time (CLOCK_MONOTONIC, ns) and its number. 0 when not known (yet). */
int nx_display_vblank(int64_t *ns, uint32_t *count);
void nx_display_presented(unsigned interval);   /* the RSX thread, after a present */
void nx_display_late_report(void);              /* the images that came late since the last call, in the log */
#ifdef __cplusplus
}
#endif
#endif

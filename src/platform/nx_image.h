/* nx_image.h -- the program itself in 2 MB pages. */
#ifndef NX_IMAGE_H
#define NX_IMAGE_H
#include <switch.h>
u64 nx_image_move(void *ctx, Handle main_thread, LoaderReturnFn back);  /* nx_image_start.s */
__attribute__((noreturn)) void nx_image_exit(int rc);
extern u32 nx_image_unpack_ms, nx_image_packed_kb;   /* from the packed NRO's loader; 0: a plain NRO */
#endif

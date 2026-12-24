/* nx_place.h -- which threads go first, and on which cores. */
#ifndef NX_PLACE_H
#define NX_PLACE_H
#ifdef __cplusplus
extern "C" {
#endif
void nx_place(const char *name);        /* the calling thread, by its name in DESNX_PLACE */
void nx_place_spu(int image);
#ifdef __cplusplus
}
#endif
#endif

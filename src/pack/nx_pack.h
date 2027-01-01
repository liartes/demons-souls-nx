/* nx_pack.h -- the packed NRO: what tools/pack_nro.py writes and src/pack/nx_pack_main.c reads. */
#ifndef NX_PACK_H
#define NX_PACK_H
#include <stdint.h>

#define NX_PACK_MAGIC   "DSNXPACK"
#define NX_PACK_VERSION 1u

/* In front of the zstd frame, which holds the program (the NRO up to its header's size) with the targets of its bl and
 * adrp instructions written as places in the program instead of distances: a function called from a thousand places is
 * then a thousand times the same four bytes. 50.6 MB against 55.7 without (level 12, build 143). */
typedef struct {
    char     magic[8];
    uint32_t version;
    uint32_t program;           /* bytes */
    uint32_t bss;
    uint32_t text;              /* bytes of code, from the start */
    uint64_t packed;            /* bytes of the zstd frame */
} nx_pack_head;

/* A line of its own in the list the program gets from hbloader (libnx passes over a key it does not know): Value[0] the
 * milliseconds the loader took, Value[1] the frame's bytes. */
#define NX_PACK_KEY 0x50584E44u
#endif

/* gpu_dk_sc.h -- the game's shaders on the console: the spv target's SPIR-V to DKSH
 * (gpu_dk_sc.cpp, docs/deko3d.md). */
#ifndef DESNX_GPU_DK_SC_H
#define DESNX_GPU_DK_SC_H

#include <stddef.h>
#include <stdint.h>

#include "gpu.h"
#include "gpu_shader.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A module the spv target made for `layout` (never NULL here: the guest programs' layout is
 * gpu_spv_guest_layout()) as DKSH, malloc'd into *out (for free()). mul_zero: every multiply of the program gives 0
 * when a factor is 0 (Maxwell's FMZ mode). 1, or 0 with msg. */
int gpu_dk_sc_dksh(gpu_sc_stage stage, const uint32_t* words, size_t nwords, const gpu_layout_desc* layout,
                   int mul_zero, void** out, size_t* out_size, char* msg, size_t cap);

/* DESNX_DK_NMINMAX (settings.txt, default 1): glslang's nan-clamp NMin / NMax / NClamp made FMin / FMax / FClamp
 * before SPIRV-Cross, which otherwise writes each as min and two isnan selects. Maxwell's FMNMX already returns
 * the operand that is not NaN, and its saturate gives 0 for NaN: the same values, fewer instructions. 1 or 0;
 * part of the DKSH cache's key (rsxc_dk.c). */
int gpu_dk_sc_nminmax(void);

/* After the DKSH of a lean pixel program (rsxc_dk.c, dk_lean_ps: one colour, for one fixed-point target): the key of
 * its text, of which rsx_dk_full_ps makes the whole program (malloc'd, for free(); 0: it could not). */
#define GPU_DK_LEAN_MAGIC 0x4E41454C584E5344ull   /* "DSNXLEAN" */
typedef struct gpu_dk_lean_tail { uint64_t magic, full_key; } gpu_dk_lean_tail;
int rsx_dk_full_ps(uint64_t key, void** code, size_t* size);

/* A guest program met in play that the cache lacks (rsxc_dk.c, "Compiling in the background"): these bytes in its DKSH's
 * place. The shader made of them waits: gpu_dk.c gives its index to rsx_dk_wait_start when a draw first needs it, the
 * program comes by gpu_dk_shader_fill, and a pipeline with a waiting shader draws nothing until then. */
#define GPU_DK_WAIT_MAGIC 0x54494157584E5344ull   /* "DSNXWAIT" */
typedef struct gpu_dk_wait { uint64_t magic, full_key; void* job; } gpu_dk_wait;
void rsx_dk_wait_start(void* job, gpu_device* d, uint32_t shader);
void gpu_dk_shader_fill(gpu_device* d, uint32_t shader, const void* dksh, size_t size);   /* NULL: it failed */
unsigned rsx_dk_waiting(void);

#ifdef __cplusplus
}
#endif
#endif /* DESNX_GPU_DK_SC_H */

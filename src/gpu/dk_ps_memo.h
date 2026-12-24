/* dk_ps_memo.h -- a guest pixel program's compiled shader, known without making its text.
 *
 * The shader cache names a DKSH by the text it was compiled from. The first draw of a material therefore made its program's
 * text again (1 to 3 ms of the drawing thread: the decompiler, the lean form, two hashes) only to find the DKSH that was
 * in memory all along: 32 ms of one image where a hall comes into view (2026-12-24, the Erista), with the game itself on
 * time. This table says it from what the text is made of (rsxc_ps_text_id: the program's code and the variant's masks).
 *
 * It is filled as the shader list's texts are made, once for each build, and kept in the cache's file as one record under
 * the build's own number: another build, or another setting that changes a text or a key, starts anew. What the game meets
 * besides is learned then, a record each. DESNX_DK_PS_MEMO=0 (settings.txt): every text made, as before. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void dkm_open(uint64_t settings);                                /* once, after dks_open; settings: a hash of them */
int dkm_ready(void);                                             /* the list's record is there */
int dkm_find(uint64_t id, uint64_t *dksh, uint64_t *full);       /* full: the whole program's key of a lean one, or 0 */
void dkm_add(uint64_t id, uint64_t dksh, uint64_t full, int keep); /* keep: a record of its own now (met in play) */
void dkm_save(void);                                             /* the list's record: the whole table */
unsigned dkm_count(void);
#ifdef __cplusplus
}
#endif

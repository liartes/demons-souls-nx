/* nx_sync.h -- the Switch's locks under win32_compat.h (src/platform/nx_sync.c). Without <switch.h>, whose
 * names the runtime also uses. */
#ifndef NX_SYNC_H
#define NX_SYNC_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct { uint32_t lock, count; } nx_critical_section;
void nx_srw_lock(void *l);
void nx_srw_unlock(void *l);
int  nx_srw_trylock(void *l);
void nx_srw_lock_shared(void *l);
void nx_srw_unlock_shared(void *l);
int  nx_srw_trylock_shared(void *l);
int  nx_cv_wait_srw(void *c, void *l, uint32_t ms, int shared);   /* 0: the time ran out */
int  nx_cv_wait_cs(void *c, void *cs, uint32_t ms);
void nx_cv_wake(void *c, int all);
void nx_cs_lock(void *cs);
void nx_cs_unlock(void *cs);
int  nx_cs_trylock(void *cs);
#ifdef __cplusplus
}
#endif
#endif

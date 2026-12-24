/* nx_pages.h -- which page sizes the kernel gave us. */
#ifndef NX_PAGES_H
#define NX_PAGES_H
#include <stdint.h>
/* DESNX_PAGES=1: times reads over the code and 64 MB of the game's mapped memory at guest_at, and logs them. */
void nx_pages_report(const uint8_t *guest, uint64_t guest_at);
#endif

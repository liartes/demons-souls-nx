// Dobby's code patch on Linux (in place of its own code-patch-tool-posix.cc, which does not compile: it includes a
// header Dobby no longer has).
#include "dobby/dobby_internal.h"

#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

PUBLIC int DobbyCodePatch(void *address, uint8_t *buffer, uint32_t buffer_size) {
  const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
  const uintptr_t first = (uintptr_t)address & ~(page - 1);
  const uintptr_t end = ((uintptr_t)address + buffer_size + page - 1) & ~(page - 1);
  if (mprotect((void *)first, end - first, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
    return -1;
  memcpy(address, buffer, buffer_size);
  mprotect((void *)first, end - first, PROT_READ | PROT_EXEC);
  __builtin___clear_cache((char *)address, (char *)address + buffer_size);
  return 0;
}

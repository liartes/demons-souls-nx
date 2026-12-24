// Dobby's code patch on Windows (in place of its own code-patch-tool-windows.cc, which does not compile).
#include "dobby/dobby_internal.h"
#include <windows.h>
#include <string.h>

PUBLIC int DobbyCodePatch(void *address, uint8_t *buffer, uint32_t buffer_size) {
  DWORD old;
  if (!VirtualProtect(address, buffer_size, PAGE_EXECUTE_READWRITE, &old))
    return -1;
  memcpy(address, buffer, buffer_size);
  DWORD unused;
  VirtualProtect(address, buffer_size, old, &unused);
  FlushInstructionCache(GetCurrentProcess(), address, buffer_size);
  return 0;
}

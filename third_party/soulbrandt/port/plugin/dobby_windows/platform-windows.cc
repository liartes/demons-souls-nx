// Dobby's OSMemory and OSPrint on Windows (port/plugin/dobby.cmake builds this in place of its own
// platform-windows.cc, which predates its current platform.h and does not compile).
#include <stdio.h>
#include <windows.h>
#include "PlatformUnifiedInterface/platform.h"

static DWORD protection(MemoryPermission access) {
  switch (access) {
  case kReadWriteExecute: return PAGE_EXECUTE_READWRITE;
  case kReadExecute: return PAGE_EXECUTE_READ;
  case kReadWrite: return PAGE_READWRITE;
  case kRead: return PAGE_READONLY;
  default: return PAGE_NOACCESS;
  }
}

int OSMemory::PageSize() {
  static int size = 0;
  if (!size) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    size = (int)si.dwPageSize;
  }
  return size;
}

void *OSMemory::Allocate(size_t size, MemoryPermission access) {
  return Allocate(size, access, nullptr);
}

void *OSMemory::Allocate(size_t size, MemoryPermission access, void *fixed_addr) {
  if (!fixed_addr)
    return VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, protection(access));
  /* Windows reserves on its allocation granularity (64 KB), and Dobby asks for a page at a page's address:
   * reserve the granule around it when it is free, then commit the page. */
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  const uintptr_t g = si.dwAllocationGranularity;
  const uintptr_t a = (uintptr_t)fixed_addr, base = a & ~(g - 1);
  const uintptr_t end = (a + size + g - 1) & ~(g - 1);
  MEMORY_BASIC_INFORMATION mbi;
  if (VirtualQuery((void *)base, &mbi, sizeof mbi) == sizeof mbi && mbi.State == MEM_FREE)
    VirtualAlloc((void *)base, end - base, MEM_RESERVE, PAGE_NOACCESS);
  return VirtualAlloc(fixed_addr, size, MEM_COMMIT, protection(access));
}

bool OSMemory::Free(void *address, size_t size) {
  (void)size;
  return VirtualFree(address, 0, MEM_RELEASE) != 0;
}

bool OSMemory::Release(void *address, size_t size) {
  return Free(address, size);
}

bool OSMemory::SetPermission(void *address, size_t size, MemoryPermission access) {
  DWORD old;
  return VirtualProtect(address, size, protection(access), &old) != 0;
}

void OSPrint::Print(const char *format, ...) {
  va_list args;
  va_start(args, format);
  VPrint(format, args);
  va_end(args);
}

void OSPrint::VPrint(const char *format, va_list args) {
  vfprintf(stderr, format, args);
}

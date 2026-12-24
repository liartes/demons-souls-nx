// Dobby's process runtime on Windows (in place of its own Windows/ProcessRuntime.cc, which does not compile).
#include "PlatformUtil/ProcessRuntime.h"
#include <windows.h>
#include <psapi.h>
#include <string.h>

const stl::vector<MemRegion> &ProcessRuntime::getMemoryLayout() {
  static stl::vector<MemRegion> regions;
  regions.clear();
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  char *p = (char *)si.lpMinimumApplicationAddress;
  MEMORY_BASIC_INFORMATION mbi;
  while (p < (char *)si.lpMaximumApplicationAddress && VirtualQuery(p, &mbi, sizeof mbi) == sizeof mbi) {
    if (mbi.State != MEM_FREE) {
      int perm = 0;
      const DWORD pr = mbi.Protect & 0xFF;
      if (pr & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) perm |= MEM_PERM_R;
      if (pr & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) perm |= MEM_PERM_W;
      if (pr & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) perm |= MEM_PERM_X;
      regions.push_back(MemRegion((addr_t)mbi.BaseAddress, mbi.RegionSize, perm));
    }
    p = (char *)mbi.BaseAddress + mbi.RegionSize;
  }
  return regions;
}

const stl::vector<RuntimeModule> &ProcessRuntime::getModuleMap() {
  static stl::vector<RuntimeModule> modules;
  modules.clear();
  HMODULE list[1024];
  DWORD need = 0;
  if (EnumProcessModules(GetCurrentProcess(), list, sizeof list, &need)) {
    for (DWORD i = 0; i < need / sizeof(HMODULE) && i < 1024; i++) {
      RuntimeModule m;
      m.base = (void *)list[i];
      if (!GetModuleFileNameA(list[i], m.path, sizeof m.path)) m.path[0] = 0;
      modules.push_back(m);
    }
  }
  return modules;
}

RuntimeModule ProcessRuntime::getModule(const char *name) {
  for (const RuntimeModule &m : getModuleMap())
    if (strstr(m.path, name)) return m;
  RuntimeModule none;
  none.base = nullptr;
  none.path[0] = 0;
  return none;
}

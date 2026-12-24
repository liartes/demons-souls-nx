// Dobby's process runtime on Linux (in place of its own Linux/ProcessRuntime.cc, which does not compile: it predates
// RuntimeModule's and MemRegion's current fields). Both lists come from /proc/self/maps.
#include "PlatformUtil/ProcessRuntime.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

namespace {

// Calls fn(start, end, perms, path) for each line of /proc/self/maps.
template <typename Fn> void each_map(Fn fn) {
  FILE *fp = fopen("/proc/self/maps", "r");
  if (!fp)
    return;
  char line[4096];
  while (fgets(line, sizeof line, fp)) {
    uintptr_t start = 0, end = 0;
    char perms[5] = {0};
    int path_at = 0;
    if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4c %*s %*s %*s %n", &start, &end, perms, &path_at) < 3)
      continue;
    char *path = path_at > 0 ? line + path_at : line + strlen(line);
    path[strcspn(path, "\n")] = 0;
    fn(start, end, perms, path);
  }
  fclose(fp);
}

} // namespace

const stl::vector<MemRegion> &ProcessRuntime::getMemoryLayout() {
  static stl::vector<MemRegion> regions;
  regions.clear();
  each_map([](uintptr_t start, uintptr_t end, const char *perms, const char *) {
    int perm = 0;
    if (perms[0] == 'r') perm |= MEM_PERM_R;
    if (perms[1] == 'w') perm |= MEM_PERM_W;
    if (perms[2] == 'x') perm |= MEM_PERM_X;
    regions.push_back(MemRegion((addr_t)start, end - start, perm));
  });
  return regions;
}

const stl::vector<RuntimeModule> &ProcessRuntime::getModuleMap() {
  static stl::vector<RuntimeModule> modules;
  modules.clear();
  each_map([](uintptr_t start, uintptr_t, const char *, const char *path) {
    if (path[0] != '/')
      return;
    for (const RuntimeModule &m : modules)   // (a file's first mapping is its base)
      if (!strcmp(m.path, path))
        return;
    RuntimeModule m;
    m.base = (void *)start;
    strncpy(m.path, path, sizeof m.path - 1);
    m.path[sizeof m.path - 1] = 0;
    modules.push_back(m);
  });
  return modules;
}

RuntimeModule ProcessRuntime::getModule(const char *name) {
  for (const RuntimeModule &m : getModuleMap())
    if (strstr(m.path, name))
      return m;
  RuntimeModule none;
  none.base = nullptr;
  none.path[0] = 0;
  return none;
}

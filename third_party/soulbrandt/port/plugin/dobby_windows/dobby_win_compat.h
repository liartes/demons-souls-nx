/* What Dobby's logging.cc needs on Windows (struct timeval, gettimeofday): force-included into it. */
#pragma once
#include <winsock2.h>
#include <windows.h>
static inline int gettimeofday(struct timeval *tv, void *tz) {
  (void)tz;
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  unsigned long long t = ((unsigned long long)ft.dwHighDateTime << 32 | ft.dwLowDateTime) / 10 - 11644473600000000ULL;
  tv->tv_sec = (long)(t / 1000000);
  tv->tv_usec = (long)(t % 1000000);
  return 0;
}

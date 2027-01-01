#pragma once
/* What nx_pack_main.c uses of libnx, for test_nx_pack.c on a PC. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64; typedef u32 Handle; typedef u32 Result;
typedef void (*LoaderReturnFn)(int); typedef struct { u32 Key, Flags; u64 Value[2]; } ConfigEntry;
typedef struct { u64 addr, size; u32 type, attr, perm, ipc, dev, pad; } MemoryInfo; typedef int InfoType;
enum { EntryType_EndOfList = 0, EntryType_OverrideHeap = 3, EntryType_ProcessHandle = 10 };
enum { InfoType_AliasRegionAddress = 2, InfoType_AliasRegionSize, InfoType_HeapRegionAddress, InfoType_HeapRegionSize, InfoType_AslrRegionAddress = 12, InfoType_AslrRegionSize, InfoType_StackRegionAddress, InfoType_StackRegionSize };
enum { Perm_R = 1, Perm_Rw = 3, Perm_Rx = 5, MemType_Unmapped = 0, BreakReason_Panic = 0 };
#define INVALID_HANDLE 0u
#define CUR_PROCESS_HANDLE 0xFFFF8001u
#define MAKERESULT(m, d) ((((m)) & 0x1FF) | ((d) & 0x1FFF) << 9)
#define R_FAILED(r) ((r) != 0)
#define R_SUCCEEDED(r) ((r) == 0)
u64 armGetSystemTick(void); u64 armTicksToNs(u64); void armDCacheFlush(void*, size_t); void armICacheInvalidate(void*, size_t);
Result svcGetInfo(u64*, u32, Handle, u64); Result svcQueryMemory(MemoryInfo*, u32*, u64); Result svcMapProcessCodeMemory(Handle, u64, u64, u64); Result svcUnmapProcessCodeMemory(Handle, u64, u64, u64);
Result svcSetProcessMemoryPermission(Handle, u64, u64, u32); Result svcOutputDebugString(const char*, u64); Result svcBreak(u32, u64, u64); void svcExitProcess(void) __attribute__((noreturn));

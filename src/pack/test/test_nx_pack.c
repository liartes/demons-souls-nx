/* test_nx_pack.c -- the packed NRO's loader on a PC, against a small kernel: the program comes out byte for byte with its
 * .bss clear and its three permissions, the menu gets its result back, and each failure goes on to main() with hbloader's list as it was.
 *
 *   python3 tools/pack_nro.py build/demonsouls_game.nro pack.bin --level 3
 *   gcc -std=gnu11 -O2 -w -I src/pack/test -o test_nx_pack src/pack/test/test_nx_pack.c -lzstd
 *   ./test_nx_pack pack.bin build/demonsouls_game.nro */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#define main loader_main
#define NX_PACK_TEST
#include "../nx_pack_main.c"
#undef main
static jmp_buf out; static int why, mapped, unmapped, nperm, fail_map, fail_perm, used; static u64 m_dst, m_src, m_size, go_prog; static ConfigEntry *go_list; static struct { u64 a, n; u32 p; } perm_log[8];
u64 armGetSystemTick(void) { return 0; } u64 armTicksToNs(u64 t) { return t; } void armDCacheFlush(void *p, size_t n) {} void armICacheInvalidate(void *p, size_t n) {}
Result svcGetInfo(u64 *v, u32 t, Handle h, u64 s) { *v = t == InfoType_AslrRegionAddress ? 0x8000000ull : t == InfoType_AslrRegionSize ? 0x7FF8000000ull : 0; return 0; }
Result svcQueryMemory(MemoryInfo *m, u32 *p, u64 a) { m->addr = a < 0x8000000ull ? 0 : 0x8000000ull; m->size = a < 0x8000000ull ? 0x8000000ull : 0x8000000000ull - 0x8000000ull; m->type = a >= 0x8000000000ull ? 1 : 0; if (a >= 0x8000000000ull) { m->addr = 0x8000000000ull; m->size = -m->addr; } return 0; }
Result svcMapProcessCodeMemory(Handle h, u64 d, u64 s, u64 n) { if (fail_map) return 1; mapped++; m_dst = d; m_src = s; m_size = n; return 0; }
Result svcUnmapProcessCodeMemory(Handle h, u64 d, u64 s, u64 n) { if (d != m_dst || s != m_src || n != m_size) abort(); unmapped++; return 0; }
Result svcSetProcessMemoryPermission(Handle h, u64 a, u64 n, u32 p) { if (fail_perm && nperm == 1) return 1; perm_log[nperm].a = a; perm_log[nperm].n = n; perm_log[nperm++].p = p; return 0; }
Result svcOutputDebugString(const char *s, u64 n) { return 0; } Result svcBreak(u32 r, u64 a, u64 b) { why = -2; longjmp(out, 1); } void svcExitProcess(void) { abort(); }
void nx_pack_go(void *c, u64 p) { go_list = c; go_prog = p; why = 0; longjmp(out, 1); }
static void back(int rc) { why = rc; longjmp(out, 1); }
static void *given; static ConfigEntry given_was[5];
void __real___libnx_init(void *c, Handle h, LoaderReturnFn b) { if (c != given || memcmp(c, given_was, sizeof given_was) || h != 77 || b != back || mapped != unmapped) abort(); why = FAILED(wrong); longjmp(out, 1); }
static u8 *load(const char *f, size_t *n) { FILE *h = fopen(f, "rb"); fseek(h, 0, 2); *n = ftell(h); rewind(h); u8 *p = malloc(*n); if (fread(p, 1, *n, h) != *n) abort(); fclose(h); return p; }
static int run(void *ctx) { mapped = unmapped = nperm = 0; nx_pack_program = 0; given = ctx; if (ctx) memcpy(given_was, ctx, sizeof given_was); if (!setjmp(out)) __wrap___libnx_init(ctx, 77, back); return why; }
int main(int c, char **v) {
    size_t np, nn; u8 *pack = load(v[1], &np), *nro = load(v[2], &nn); nx_pack_data = pack; int bad = 0;
    const u32 psize = *(u32 *)(nro + 0x18), bss = *(u32 *)(nro + 0x38);
    const u64 hs = 1ull << 29; u8 *heap = mmap(0, hs + 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); memset(heap, 0xA5, 420u << 20); heap += 4096;
    ConfigEntry e[5] = {{1, 0, {7, 0}}, {EntryType_OverrideHeap, 0, {(u64)heap, hs}}, {EntryType_ProcessHandle, 0, {0x1234, 0}}, {5, 0, {(u64)"argv", 0}}, {0, 0, {9, 9}}}, f[5];
#define T(nom, attendu) do { memcpy(f, e, sizeof e); int r = run(f); int ok = r == (attendu); printf("%-46s %s (%d-%d)\n", nom, ok ? "ok" : "FAILED", r < 0 ? r : 2000 + (r & 0x1FF), r < 0 ? 0 : r >> 9); bad += !ok; } while (0)
    T("the program", 0);
    { int ok = !memcmp((void *)m_src, nro, psize); for (u32 i = 0; i < bss; i++) ok &= ((u8 *)m_src)[psize + i] == 0; ok &= !(m_src & (BLOCK - 1)) && !(m_dst & (BLOCK - 1)) && go_prog == m_dst && nx_pack_program == m_dst;
      printf("  the same bytes, .bss clear, 2 MB boundaries     %s\n", ok ? "ok" : "FAILED"); bad += !ok;
      ok = nperm == 3 && perm_log[0].p == 5 && perm_log[1].p == 1 && perm_log[2].p == 3 && perm_log[0].a == m_dst && perm_log[0].n + perm_log[1].n + perm_log[2].n == m_size && perm_log[2].a + perm_log[2].n == m_dst + m_size;
      printf("  permissions of code, constants and data         %s\n", ok ? "ok" : "FAILED"); bad += !ok;
      const ConfigEntry *l = go_list; u64 h0 = l[1].Value[0]; ok = h0 >= m_src + m_size && h0 + l[1].Value[1] == (u64)heap + hs && l[4].Key == NX_PACK_KEY && l[4].Value[1] == np - sizeof(nx_pack_head) && l[5].Key == 0 && l[5].Value[0] == 9 && l[3].Value[0] == e[3].Value[0];
      printf("  the list for the program                        %s\n", ok ? "ok" : "FAILED"); bad += !ok;
      if (!setjmp(out)) nx_pack_exit(42); ok = why == 42 && unmapped == 1 && !nx_pack_program; printf("  back to the menu                                %s\n", ok ? "ok" : "FAILED"); bad += !ok; }
#define R(n) (int)FAILED(n)
    pack[np / 2] ^= 1; T("one byte of the pack changed", R(BAD_PACK)); bad += mapped; pack[np / 2] ^= 1;
    pack[0] ^= 1; T("not a pack", R(NO_PACK)); pack[0] ^= 1;
    ((nx_pack_head *)pack)->bss += 4096; T("another program's header", R(BAD_PROGRAM)); ((nx_pack_head *)pack)->bss -= 4096;
    fail_map = 1; T("the kernel refuses the address", R(NO_MAP)); fail_map = 0;
    fail_perm = 1; T("the kernel refuses the permissions", R(NO_PERMISSION)); bad += unmapped != 1; fail_perm = 0;
    e[1].Value[1] = 200u << 20; T("too little memory", R(NO_MEMORY)); e[1].Value[1] = hs;
    e[2].Key = 99; T("no process handle", R(NO_HEAP)); e[2].Key = EntryType_ProcessHandle;
    { int r = run(NULL); printf("%-46s %s\n", "an emulator (no list)", r == -2 ? "ok" : "FAILED"); bad += r != -2; }
    printf("%s\n", bad ? "FAILED" : "ALL OK"); return bad != 0; }

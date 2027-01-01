/*
 * ps3recomp - RSX_COMPACT, commands of our own in the list (rsx_commands.h)
 *
 * Each compact packet against the title's packets it stands for, on random programs and draws: the same registers, the
 * same change counters where the title's count, and the same draws given to the backend, joined the same way.
 *
 * The pixel constants' packet is run by cellGcmSys.c (checked in game: RSX_COMPACT_CHECK=1): here, that it gives back the
 * words the title's code writes.
 *
 *   cc -std=c11 -O2 -I include -I libs/video libs/video/tests/test_rsx_compact.c libs/video/rsx_commands.c libs/video/rsx_compact.c -lpthread
 */
#include "rsx_commands.h"
#include <stdio.h>
#include <string.h>

uint32_t ppu_hle_inject_base;
void vm_write32(uint32_t addr, uint32_t value) { (void)addr; (void)value; }
void ps3_ms(const char* key) { (void)key; }
void (*volatile g_rsx_trace_mark)(const char* name, uint32_t a, uint32_t b) = 0;
extern u32 g_rsx_vp_ucode_ver;

static u32 rnd(void) { static u32 s = 2463534242u; s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static u32 s_n[2], s_draws[2][8192][3]; static int s_who;
static void draw(void* u, u32 prim, u32 first, u32 n) { (void)u; u32* d = s_draws[s_who][s_n[s_who]++]; d[0] = prim; d[1] = first; d[2] = n; }
static rsx_state a, b;
static u32 rg[8192], nr;                       /* the ranges of the title's draw, sent as its packets */
static void plain(void* u, u32 m, u32 d)
{
    (void)u;
    if (m == NV4097_DRAW_INDEX_ARRAY) { rg[nr++] = __builtin_bswap32(d); return; }
    if (nr) {
        const u32 h = __builtin_bswap32(rg[0]);
        if (nr > 1 && (h >> 24) < 63u) rsx_process_index_ranges_from(&a, h, (const u8*)(rg + 1), nr - 1);
        else rsx_process_index_ranges(&a, (const u8*)rg, nr);
        nr = 0;
    }
    rsx_process_method(&a, m, d);
}
/* a title's packets, as (method with its subchannel, word) */
static u32 s_t[4096][2], s_tn, s_e[4096][2], s_en;
static void title(const u32* w, u32 n)
{
    for (u32 i = 0; i < n; ) {
        const u32 h = w[i++], c = (h >> 18) & 0x7FFu;
        for (u32 k = 0; k < c; k++, i++) { s_t[s_tn][0] = (h & 0xFFFCu) + (h >> 30 ? 0u : 4u * k); s_t[s_tn++][1] = w[i]; }
    }
}
static void given(void* u, u32 m, u32 d) { (void)u; s_e[s_en][0] = m; s_e[s_en++][1] = d; }
/* One case of the constants' packets; the title's words as spu_draw_hook.c writes them without RSX_COMPACT_ON. */
static int constants(int c, u32* cases)
{
    u32 w[RSX_COMPACT_WORDS], n = 0, x[4096], xn = 0;
    s_tn = s_en = 0;
    const int fpk = rnd() & 1u;
    if (fpk) {
        const u32 base = (rnd() & 0x0FFFFFC0u) | 1u, k = 1u + rnd() % 32u;
        for (u32 i = 0; i < k; i++) {
            const u32 at = base + 16u * (rnd() % 256u), t[] = {0x46188u, 0xFEED0000u, 0x4630Cu, at & ~63u, 0x86300u, 11u, 0x10001000u,
                0xCA304u, (at & 63u) >> 2, 0x10004u, 0x10004u, 0x10A400u};
            memcpy(x + xn, t, sizeof t); xn += 12u; w[n++] = at;
            for (int j = 0; j < 4; j++) x[xn++] = w[n++] = rnd();
        }
    } else {
        const u32 k = 9u + rnd() % 24u, first = rnd() % 16u ? rnd() % (256u - k) : 480u + rnd() % 40u;
        w[n++] = first;
        for (u32 i = 0; i < k; i++)
            for (u32 j = 0; j < 4u; j++) {
                u32 v = rnd();
                if (rnd() % 3u == 0 && first + i < RSX_MAX_VERTEX_CONSTANTS) memcpy(&v, &a.vertex_constants[first + i][j], 4);
                w[n++] = v;
            }
        for (u32 i = 0; i < k; i += 8u) {
            const u32 m = k - i < 8u ? k - i : 8u;
            x[xn++] = (4u * m + 1u) << 18 | 0x1EFCu; x[xn++] = first + i;
            memcpy(x + xn, w + 1u + 4u * i, 16u * m); xn += 4u * m;
        }
        if (rnd() % 4u == 0) a.vertex_constants_dirty = b.vertex_constants_dirty = 0;
    }
    cases[fpk]++;
    title(x, xn);
    for (u32 i = 0; i < n; i++) w[i] = __builtin_bswap32(w[i]);
    rsx_compact_expand(fpk ? RSX_COMPACT_FPK : RSX_COMPACT_VC, (const u8*)w, n, given, NULL);
    if (s_tn != s_en || memcmp(s_t, s_e, s_tn * sizeof s_t[0])) { printf("case %d: the words differ\n", c); return 1; }
    if (fpk) return 0;
    for (u32 i = 0; i < s_tn; i++) rsx_process_method(&a, s_t[i][0], s_t[i][1]);
    rsx_compact_constants(&b, (const u8*)w, n);
    if (memcmp(&a, &b, sizeof a)) { printf("case %d: the states differ\n", c); return 1; }
    return 0;
}
int main(void)
{
    static u8 code[64][512 * 16]; static u32 size[64];
    static rsx_backend back; back.draw_indexed = draw; rsx_set_backend(&back);
    rsx_state_init(&a); rsx_state_init(&b);
    for (int i = 0; i < 64; i++) { size[i] = 16u * (1u + rnd() % 512u); for (u32 k = 0; k < size[i]; k++) code[i][k] = (u8)rnd(); }
    int bad = 0; u32 progs = 0, draws = 0, consts[2] = {0};
    for (int c = 0; c < 200000 && !bad; c++) {
        u32 w[RSX_COMPACT_WORDS], n = 0, kind;
        if (rnd() & 1u) { bad = constants(c, consts); continue; }
        g_rsx_range_join = rnd() % 8u ? 65536u : 0u;
        if (rnd() % 4u == 0) {
            const u32 i = rnd() % 64u;
            if (rnd() % 16u == 0) code[i][rnd() % size[i]] ^= 1u << (rnd() % 8u);       /* the same place, other bytes */
            const u32 id = rsx_compact_program(0x100000u + 0x4000u * i, code[i], size[i]);
            if (!id) continue;
            kind = RSX_COMPACT_VP; w[n++] = id; w[n++] = rnd() % 4u ? 0u : rnd() % 600u; w[n++] = w[1]; progs++;
        } else {
            const u32 mf = rnd() & rnd() & 0xFFFFu, mo = rnd() & 0xFFFFu, all = 1u + (rnd() % 3u ? rnd() % 900u : rnd() % 200000u);
            u32 head = rnd() % 64u; if (head >= all) head = 0;
            kind = RSX_COMPACT_DRAW; w[n++] = mf << 16 | mo;
            for (int k = __builtin_popcount(mf) + __builtin_popcount(mo); k; k--) w[n++] = rnd() % 5u ? rnd() : 2u;
            w[n++] = rnd() & 0x3FFFFFFFu; w[n++] = rnd() & 0x11u; w[n++] = 1u + rnd() % 10u; w[n++] = head; w[n++] = all; draws++;
        }
        for (u32 i = 0; i < n; i++) w[i] = __builtin_bswap32(w[i]);
        s_n[0] = s_n[1] = 0;
        const u32 v0 = g_rsx_vp_ucode_ver; s_who = 0; rsx_compact_expand(kind, (const u8*)w, n, plain, NULL);
        const u32 v1 = g_rsx_vp_ucode_ver; s_who = 1; rsx_compact_run(&b, kind, (const u8*)w, n);
        const u32 v2 = g_rsx_vp_ucode_ver;
        if (memcmp(&a, &b, sizeof a)) { printf("case %d kind %u: the states differ\n", c, kind); bad = 1; }
        if ((v1 != v0) != (v2 != v1)) { printf("case %d: the program's counter\n", c); bad = 1; }
        if (s_n[0] != s_n[1] || memcmp(s_draws[0], s_draws[1], s_n[0] * sizeof s_draws[0][0])) { printf("case %d: %u and %u draws\n", c, s_n[0], s_n[1]); bad = 1; }
    }
    printf("[%s] %u programs, %u draws, %u runs of vertex constants, %u of pixel constants\n", bad ? "FAIL" : "PASS", progs, draws, consts[0], consts[1]);
    return bad;
}

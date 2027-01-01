/* ppu_native_ahead.inc (in ppu_native.cpp) -- the game's loops over every character of a map, their cold reads asked for
 * ahead. Each function below runs lifted as before (its hook returns 0); the hook only prefetches, which never faults and
 * changes nothing the game sees.
 *
 * Most characters of a map are asleep: the step of each is a few tests spread over four or five objects, so nearly all its
 * time is one read of memory after another, each waited for (Erista, Palace, profile k37, by instruction: 0.69 of the 1.41 ms
 * an image of func_00287C10 and func_00276E40 on ChrInsManThread are on 17 loads; the main thread's loops the same).
 * The character's object is a few pages apart from the next, so the CPU's own prefetcher sees no pattern.
 *
 * The lists func_00299488 makes (12 bytes an entry: the character, its time step, the next entry) are followed three entries
 * ahead: first the character's own lines, an entry later those it points to, then those these point to. An address is
 * read only from an object whose line was asked for an entry before, and only from what the loop itself will read.
 * The loops over the manager's array ([+0xC], [+0x10] of them) ask for all the characters' lines at the start.
 *
 * DESNX_AHEAD (live): 1 (default), 0 off, 2 on and the counts said in the log. */
#include "ps3emu/ps3_knob.h"

static int ahead_mode(void)
{
    static int m = 1;
    PS3_KNOB(m, ps3_env_int("DESNX_AHEAD", 1));
    return m;
}
static inline void ahead(uint32_t ea) { __builtin_prefetch(vm_base + ea, 0, 3); }
static void ahead_said(uint32_t loop, uint32_t n)      /* 0 the sleeping ones, 1-4 the loops over all */
{
    static uint32_t last[5], calls[5];
    if (++calls[loop] % 600 && n < last[loop] + 8) return;
    last[loop] = n; fprintf(stderr, "[ahead] loop %u: %u characters\n", loop, n);
}

/* The sleeping characters' list, from the entry whose call this is. */
template <void (*A)(uint32_t), void (*B)(uint32_t), void (*C)(uint32_t)> static inline void ahead_list(uint32_t entry)
{
    const uint32_t one = g32(entry + 8u); if (!one) return;
    C(g32(one));
    const uint32_t two = g32(one + 8u); if (!two) return;
    B(g32(two));
    const uint32_t three = g32(two + 8u); if (!three) return;
    A(g32(three));
}
static inline uint32_t ahead_ptr(uint32_t ea) { return ea >= 0x10000u ? g32(ea) : 0u; }

static void ahead_step_a(uint32_t o) { ahead(o); ahead(o + 0xE0u); ahead(o + 0x304u); ahead(o + 0x318u); ahead(o + 0x3C4u); }
static void ahead_step_b(uint32_t o)
{
    const uint32_t c = g32(o + 0x20u);
    ahead(g32(o + 0x304u) + 8u);
    ahead(c); ahead(c + 0x50u); ahead(c + 0xB8u); ahead(c + 0xF0u); ahead(c + 0x174u);
}
static void ahead_step_c(uint32_t o)
{
    const uint32_t c = g32(o + 0x20u); if (!c) return;
    const uint32_t d = ahead_ptr(c + 0x174u), p = ahead_ptr(c + 0x10u);
    if (d) { ahead(d); ahead(d + 0x194u); ahead(d + 0x1E0u); }
    ahead(p + 0x30u); ahead(p + 0x194u);
}
NATIVE(00287C10)
{
    if (ctx->lr != 0x00299924u || !ahead_mode()) return 0;
    const uint32_t entry = (uint32_t)ctx->gpr[29];
    if (__builtin_expect(ahead_mode() == 2, 0)) {
        static uint32_t n; n++;
        if (!g32(entry + 8u)) { ahead_said(0, n); n = 0; }
    }
    ahead_list<ahead_step_a, ahead_step_b, ahead_step_c>(entry);
    return 0;
}

static void ahead_end_a(uint32_t o) { ahead(o + 0x20u); ahead(o + 0x318u); }
static void ahead_end_b(uint32_t o) { const uint32_t c = g32(o + 0x20u); ahead(c); ahead(c + 0x50u); ahead(c + 0xB8u); }
static void ahead_end_c(uint32_t o)
{
    const uint32_t c = g32(o + 0x20u); if (!c) return;
    const uint32_t y = ahead_ptr(c + 8u), p = ahead_ptr(c + 0x10u);
    ahead(y + 0x10u); ahead(p + 0x40u); ahead(p + 0x174u);
}
NATIVE(00276E40)
{
    if ((ctx->lr != 0x002999F0u && ctx->lr != 0x00299A48u) || !ahead_mode()) return 0;
    ahead_list<ahead_end_a, ahead_end_b, ahead_end_c>((uint32_t)ctx->gpr[29]);
    return 0;
}

/* Every character of the manager at `m`: the lines at the offsets given. */
template <uint32_t LOOP, uint32_t... OFF> static void ahead_all(uint32_t m)
{
    const int mode = ahead_mode(); if (!mode) return;
    const int32_t n = (int32_t)g32(m + 0x10u); const uint32_t a = g32(m + 0xCu);
    if (n <= 0 || n > 4096 || !a) return;
    uint32_t seen = 0;
    for (int32_t i = 0; i < n; i++) {
        const uint32_t o = g32(a + 4u * (uint32_t)i);
        if (o) { seen++; (ahead(o + OFF), ...); }
    }
    if (__builtin_expect(mode == 2, 0)) ahead_said(LOOP, seen);
}
NATIVE(002989D0) { ahead_all<1, 0x0u, 0x4Cu, 0x36Cu>((uint32_t)ctx->gpr[3]); return 0; }

/* The game's own level of detail for its characters. Once an image func_002A6018 sorts those of the loaded areas from near
 * to far, whatever the distance (at the Palace's start 19, of which ten guards from 34 to 103 m away), and gives each a
 * level, its +0xE4: 0 for the first +0x24C of them (10), 2 for the others, 5 for one past the first +0x250 (20) and out of
 * view, -1 for one that is not stepped (+0x254, 40 m, is for a few that wait outside the loaded areas); the player, the
 * bosses and those a script says (ForceSetOmissionLevel) keep 0. func_00299488 then steps one of level N every N images, in
 * turn, by N times the image's time. Its names for them are in the debug menu's strings: 0x016D83D8, 0x016D83F8, 0x016D8428.
 *
 * DES_CHR_FULL=<n>, DES_CHR_SEEN=<n>, DES_CHR_DIST=<m> (live; unset: the game's): those three numbers.
 * DES_CHR_NEAR=<m> (live; default -1, the game's rule alone, the user's choice of 2026-12-31; it was 30 from 2026-12-23
 * until then): one of the first ten is at level 0 only if it is nearer to the player than that.
 * DESNX_CHR_LOG=1: every 300 images how many characters are at each level, and every 1800 those stepped, one by one. */
static bool chr_at(uint32_t o, float* v)
{
    uint32_t p = o ? g32(o + 0x20u) : 0u;
    if (p < 0x10000u || p >= 0x4A500000u || (p = g32(p + 0x10u)) < 0x10000u || p >= 0x4A500000u) return false;
    for (int k = 0; k < 3; k++) v[k] = gf(p + 0x10u + 4u * (uint32_t)k);
    return true;
}
/* (not p32: with DESNX_NATIVE_CHECK=1 that one only notes what it would write) */
static void chr_w(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); vm_card_mark(ea); }
static uint32_t s_near_man, s_near_keep; static float s_near_m;   /* DES_CHR_NEAR: for chr_lod_near, at the function's end */
static void chr_lod_log(uint32_t m)
{
    static uint32_t images, sum[6], most;
    const int32_t n = (int32_t)g32(m + 0x10u); const uint32_t a = g32(m + 0xCu);
    if (n <= 0 || n > 4096 || !a) return;
    const uint32_t player = g32(m + 0x1BCu);
    float me[3] = {0, 0, 0}; const bool have = chr_at(player, me);
    const bool list = images % 1800u == 299u;
    uint32_t within = 0;
    for (int32_t i = 0; i < n; i++) {
        const uint32_t o = g32(a + 4u * (uint32_t)i); if (!o) continue;
        const int32_t level = (int32_t)g32(o + 0xE4u);
        sum[level == 0 ? 0 : level == 1 ? 1 : level == 2 ? 2 : level > 2 ? 3 : level == -1 ? 4 : 5]++;
        if (level < 0) continue;
        within++;
        if (!list) continue;
        float v[3]; if (!have || !chr_at(o, v)) continue;
        const float d = sqrtf((v[0] - me[0]) * (v[0] - me[0]) + (v[1] - me[1]) * (v[1] - me[1]) + (v[2] - me[2]) * (v[2] - me[2]));
        fprintf(stderr, "[chr] #%d %08x type %08x%s: level %d, %.1f m, %s, flags %08x%08x\n", (int)i, o, g32(o),
                o == player ? " (the player)" : "", (int)level, (double)d, g32(o + 0x314u) & 0x80000u ? "in view" : "out of view",
                g32(o + 0x310u), g32(o + 0x314u));
    }
    if (within > most) most = within;
    if (++images % 300u) return;
    fprintf(stderr, "[chr] an image: %.1f characters at each image, %.1f one in 2, %.1f one in 3 or more, %.1f never (%.1f others); "
            "most at once %u; the game's numbers: %d, %d, %.1f m\n", (sum[0] + sum[1]) / 300.0, sum[2] / 300.0, sum[3] / 300.0,
            sum[4] / 300.0, sum[5] / 300.0, most, (int)g32(m + 0x24Cu), (int)g32(m + 0x250u), (double)gf(m + 0x254u));
    for (uint32_t& s : sum) s = 0;
    most = 0;
}
static void chr_lod(uint32_t m)
{
    static int full = -1, seen = -1, dist = -1, near_m = -1, log = 0;
    static uint32_t own;   /* the game's +0x24C */
    PS3_KNOB(full, ps3_env_int("DES_CHR_FULL", -1));
    PS3_KNOB(seen, ps3_env_int("DES_CHR_SEEN", -1));
    PS3_KNOB(dist, ps3_env_int("DES_CHR_DIST", -1));
    PS3_KNOB(near_m, ps3_env_int("DES_CHR_NEAR", -1));
    PS3_KNOB(log, ps3_env_int("DESNX_CHR_LOG", 0));
    if (!own) own = g32(m + 0x24Cu);
    const uint32_t first = full >= 0 ? (uint32_t)full : own;
    s_near_man = near_m >= 0 ? m : 0u; s_near_keep = first; s_near_m = (float)near_m;
    const uint32_t put = near_m >= 0 ? 0u : first;   /* (none at 0 but the exempted: chr_lod_near chooses) */
    if (g32(m + 0x24Cu) != put) chr_w(m + 0x24Cu, put);
    if (seen >= 0) chr_w(m + 0x250u, (uint32_t)seen);
    if (dist >= 0) { const float d = (float)dist; uint32_t w; memcpy(&w, &d, 4); chr_w(m + 0x254u, w); }
    if (log) chr_lod_log(m);
}
/* DES_CHR_NEAR, once func_002A6018 has given its levels (desnx_nat_post): back to 0 the nearest s_near_keep within s_near_m. */
static void chr_lod_near(void)
{
    const uint32_t m = s_near_man;
    if (!m) return;
    const int32_t n = (int32_t)g32(m + 0x10u); const uint32_t a = g32(m + 0xCu);
    float me[3];
    if (n <= 0 || n > 4096 || !a || !chr_at(g32(m + 0x1BCu), me)) return;
    struct { float d; uint32_t o; } best[32]; uint32_t k = 0; const uint32_t keep = s_near_keep < 32u ? s_near_keep : 32u;
    for (int32_t i = 0; i < n; i++) {
        const uint32_t o = g32(a + 4u * (uint32_t)i); float v[3];
        if (!o || g32(o + 0xE4u) != 2u || !chr_at(o, v)) continue;
        const float x = v[0] - me[0], y = v[1] - me[1], z = v[2] - me[2], d = x * x + y * y + z * z;
        if (!(d < s_near_m * s_near_m)) continue;
        uint32_t at = k < keep ? k++ : keep;
        if (at == keep) { if (!keep || !(d < best[keep - 1u].d)) continue; at = keep - 1u; }
        for (; at && d < best[at - 1u].d; at--) best[at] = best[at - 1u];
        best[at].d = d; best[at].o = o;
    }
    for (uint32_t i = 0; i < k; i++) chr_w(best[i].o + 0xE4u, 0u);
}
NATIVE(002A6018) { ahead_all<2, 0x0u, 0x310u>((uint32_t)ctx->gpr[3]); chr_lod((uint32_t)ctx->gpr[3]); return 0; }
NATIVE(00299CC8) { ahead_all<3, 0x70u, 0xE4u, 0x310u>((uint32_t)ctx->gpr[3]); return 0; }
NATIVE(002975F0)      /* its loop calls func_0027B000 on each: the character, then its animation's clock ([+0x18]) */
{
    ahead_all<4, 0x0u, 0x70u>((uint32_t)ctx->gpr[3]);
    return 0;
}
NATIVE(0027B000)      /* called by func_002975F0's loop: r29 the manager, r31 the next one's index */
{
    if (ctx->lr != 0x0029764Cu || !ahead_mode()) return 0;
    const uint32_t m = (uint32_t)ctx->gpr[29], i = (uint32_t)ctx->gpr[31] + 1u;
    if (i >= g32(m + 0x10u)) return 0;
    const uint32_t o = g32(g32(m + 0xCu) + 4u * i);
    if (o) ahead(g32(o + 0x18u) + 0x10u);
    return 0;
}

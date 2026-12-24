/* ppu_native_snd.inc -- the PPU half of the game's own cellSurMixer (0x01545000-0x01550000, linked in the EBOOT).
 *
 * 188 times a second (256 samples), _cellsurMixerMain woke _sys_MixerChStripMain (func_0154EE58) and waited until it had run
 * the strips' callbacks, mixed the strips into the buses and added the eight buses to the port (func_0154CFC8, one round of
 * its loop). Included by ppu_native.cpp; tools/native_patch.py puts the three calls below in func_0154CFC8.
 *
 * DES_MIX_INLINE (1): the round runs in _cellsurMixerMain, which waited for it anyway: no wake-up, the other thread sleeps.
 * DES_MIX_SKIP (1): the mix of a silent round is passed over. A round whose inputs and delay lines were all zero and which
 *   left the strips as it had found them (but for the place in the delay lines) can only do the same again while nothing
 *   changes: it adds zeros to the buses. Any other round is the lift's. 2: nothing is passed over, and what would have been
 *   is compared with what the lift did (strips and buses). 0: off.
 * DES_MIX_LOG=1: every 2000 rounds, the strips and what was passed over. */
void func_0154CFC8(ppu_context* ctx);

static __thread int t_mix_here;
extern "C" int desnx_mix_here(void) { return t_mix_here; }

NATIVE(0154EE58)
{
    static int on = -1;
    if (on < 0) on = ps3_env_int("DES_MIX_INLINE", 1);
    const uint32_t s = (uint32_t)ctx->gpr[3], d = (uint32_t)ctx->gpr[4], g = g32((uint32_t)ctx->gpr[2] + 0x36D0u);
    if (!on || g32(s + 0x88u) != 1u || g32(g + 0x1Cu) != 0u) return 0;   /* (0x1C: the mixer is closing) */
    p32(s + 0x1ACu, g32(d));
    p32(s + 0x1B0u, g32(d + 4u));
    t_mix_here = 1;
    func_0154CFC8(ctx); DRAIN_TRAMPOLINE(ctx);
    t_mix_here = 0;
    ctx->gpr[3] = 0;
    return 1;
}

/* A strip: its settings (the gains, their ramps and flags), then for the first two kinds a delay line, how far back it is
 * read, the place in it and where the input is. */
struct MixKind { uint32_t n, step, first, params, ring, tail, input, channels; };
static const MixKind k_mix[4] = {
    {0x524u, 0x534u, 0x554u, 0x290u, 0x800u, 0xAB8u, 0xAC0u, 1u},       /* mono: a place in the line per 4 samples, 128 */
    {0x528u, 0x538u, 0x558u, 0x290u, 0x1000u, 0x12B8u, 0x12C0u, 2u},    /* stereo: two, 256 */
    {0x52Cu, 0x53Cu, 0x55Cu, 0x234u, 0u, 0u, 0x230u, 6u},
    {0x530u, 0x540u, 0x560u, 0xB4u, 0u, 0u, 0xB0u, 8u}};
enum { MIX_STRIPS = 16, MIX_STATE = 0x2A0, MIX_TABLE = 0x70 };
struct MixStrip { uint32_t at, kind; };
static struct {
    MixStrip strip[MIX_STRIPS];
    uint8_t state[MIX_STRIPS][MIX_STATE], table[MIX_TABLE], bus[0x2000];
    int n, silent, settled, compare;
    uint32_t rounds, passed, heard[4], compared, differed;
} g_mix;   /* (one round at a time: the thread that runs it) */

static bool mix_zero(uint32_t ea, uint32_t bytes)
{
    const uint8_t* p = vm_base + ea;
    uint64_t any = 0, v;
    for (uint32_t i = 0; i + 8 <= bytes; i += 8) { memcpy(&v, p + i, 8); any |= v; }
    return (any & 0xFFFFFF7FFFFFFF7Full) == 0;   /* (big-endian floats: 0x80 of each first byte is the sign, and -0 is no sound either) */
}
static void mix_state(const MixStrip& t, uint8_t out[MIX_STATE])
{
    const MixKind& k = k_mix[t.kind];
    memset(out, 0, MIX_STATE);
    memcpy(out, vm_base + t.at, k.params);
    if (k.ring) memcpy(out + 0x290, vm_base + t.at + k.tail, 0x0C);
}
/* Where the place in the delay line is after a round: one back per 4 samples and channel. */
static void mix_advance(const MixStrip& t, uint8_t state[MIX_STATE], uint32_t quads)
{
    const MixKind& k = k_mix[t.kind];
    if (!k.ring) return;
    uint32_t at; memcpy(&at, state + 0x294, 4);
    at = __builtin_bswap32((__builtin_bswap32(at) - quads * k.channels) & (k.ring / 16u - 1u));
    memcpy(state + 0x294, &at, 4);
}

/* Before the mix. 1: silent, and done here. */
extern "C" int desnx_mix_silent(uint32_t g)
{
    static int on = -1, log;
    if (on < 0) { on = ps3_env_int("DES_MIX_SKIP", 1); log = ps3_env_int("DES_MIX_LOG", 0); }
    if (!on) return 0;
    const uint32_t m = g32(g), in = g32(g + 0x14u);
    if (!m) return 0;
    const uint32_t quads = g32(m + 0x568u), base = g32(m + 0x508u);
    if (log && ++g_mix.rounds % 2000u == 0) {
        fprintf(stderr, "[mix] of 2000 rounds %u passed over, %u compared, %u differed; strips with sound a round: mono %.2f of %u, stereo %.2f of %u, "
                        "six channels %.2f of %u, eight %.2f of %u\n", g_mix.passed, g_mix.compared, g_mix.differed, g_mix.heard[0] / 2000.0, g32(m + 0x524u),
                g_mix.heard[1] / 2000.0, g32(m + 0x528u), g_mix.heard[2] / 2000.0, g32(m + 0x52Cu), g_mix.heard[3] / 2000.0, g32(m + 0x530u));
        g_mix.passed = g_mix.compared = 0;
        memset(g_mix.heard, 0, sizeof g_mix.heard);
    }
    MixStrip strip[MIX_STRIPS];
    int n = 0, silent = 1;
    for (uint32_t k = 0; k < 4; k++)
        for (uint32_t i = 0, c = g32(m + k_mix[k].n); i < c; i++) {
            if (n == MIX_STRIPS) { g_mix.settled = g_mix.silent = 0; return 0; }
            const uint32_t at = base + g32(m + k_mix[k].first) + i * g32(m + k_mix[k].step);
            strip[n++] = {at, k};
            if ((silent || log) && !mix_zero(in + g32(at + k_mix[k].input), quads * 16u * k_mix[k].channels)) { silent = 0; g_mix.heard[k]++; }
        }
    static uint8_t now[MIX_STRIPS][MIX_STATE];
    for (int i = 0; i < n && silent; i++) mix_state(strip[i], now[i]);
    const bool same = silent && g_mix.settled && n == g_mix.n && !memcmp(strip, g_mix.strip, sizeof strip[0] * (size_t)n)
                   && !memcmp(now, g_mix.state, (size_t)n * MIX_STATE) && !memcmp(vm_base + m + 0x500u, g_mix.table, MIX_TABLE);
    g_mix.compare = same && on == 2;
    if (same && !g_mix.compare) {
        for (int i = 0; i < n; i++) {
            const MixKind& k = k_mix[strip[i].kind];
            mix_advance(strip[i], g_mix.state[i], quads);
            if (k.ring) { uint32_t at; memcpy(&at, g_mix.state[i] + 0x294, 4); p32(strip[i].at + k.tail + 4u, __builtin_bswap32(at)); }
        }
        g_mix.passed++;
        g_mix.silent = 0;   /* (nothing for desnx_mix_done to look at) */
        return 1;
    }
    /* The lift's round: what it finds, to be compared with what it leaves. */
    g_mix.settled = 0;
    g_mix.silent = silent;
    if (!silent) return 0;
    g_mix.n = n;
    memcpy(g_mix.strip, strip, sizeof strip[0] * (size_t)n);
    memcpy(g_mix.state, now, (size_t)n * MIX_STATE);
    memcpy(g_mix.table, vm_base + m + 0x500u, MIX_TABLE);
    if (g_mix.compare) memcpy(g_mix.bus, vm_base + g32(m + 0x50Cu), sizeof g_mix.bus);
    return 0;
}

/* After it. */
extern "C" void desnx_mix_done(uint32_t g)
{
    if (!g_mix.silent) return;
    const uint32_t m = g32(g), quads = g32(m + 0x568u);
    int still = 1;
    for (int i = 0; i < g_mix.n; i++) {
        uint8_t after[MIX_STATE];
        const MixKind& k = k_mix[g_mix.strip[i].kind];
        mix_advance(g_mix.strip[i], g_mix.state[i], quads);
        mix_state(g_mix.strip[i], after);
        if (memcmp(after, g_mix.state[i], MIX_STATE) || (k.ring && !mix_zero(g_mix.strip[i].at + 0x290u, k.ring))) { still = 0; break; }
    }
    if (g_mix.compare) {
        const uint8_t* bus = vm_base + g32(m + 0x50Cu);
        uint32_t bad = !still;
        for (uint32_t i = 0; i < sizeof g_mix.bus; i += 4) {
            uint32_t a, b; memcpy(&a, g_mix.bus + i, 4); memcpy(&b, bus + i, 4);
            bad += a != b && ((a | b) & __builtin_bswap32(0x7FFFFFFFu));
        }
        g_mix.compared++;
        if (bad && g_mix.differed++ < 20) fprintf(stderr, "[mix] DIFFERS: the strips %s, %u places of the buses\n", still ? "as foreseen" : "changed", bad - !still);
    }
    g_mix.settled = still;
}

/* func_01542AE8: the sound library's memcpy (dst = r3, src = r4, n = r5, r3 = dst zero extended), a byte at a time in the
 * game: 11 % of the synth's thread (k72), which copies the voices' data with it. The host's, and the pages' cards. The lift
 * keeps what func_0166800C's native leaves it, and a destination a little after the source, which the byte loop smears. */
NATIVE(01542AE8)
{
    NAT_GATE(01542AE8);
    const uint32_t dst = (uint32_t)ctx->gpr[3], src = (uint32_t)ctx->gpr[4], n = (uint32_t)ctx->gpr[5];
    if (n) {
        if (n > 0x10000000u || (uint64_t)dst + n > 0x100000000ull || (uint64_t)src + n > 0x100000000ull) return 0;
        const uint32_t last = dst + n - 1u;
        if (!vm_inl_rd(src) || !vm_inl_rd(src + n - 1u) || g_vm_inl_rd_hole - src < n || (dst > src && dst - src < n)) return 0;
        if (!vm_inl_wr(last)) return 0;
        for (uint32_t l = dst & ~0x7Fu; l <= last && l >= (dst & ~0x7Fu); l += 0x80u)
            if (!vm_inl_wr(l < dst ? dst : l)) return 0;
        if (__builtin_expect(t_chk, 0)) {
            if (dst < src && src - dst < n) return 0;   /* (the journal has the source as it was: apart only) */
            for (uint32_t k = 0; k < n; k += 16) nat_j(dst + k, vm_base + src + k, n - k < 16 ? n - k : 16);
        } else {
            memmove(vm_base + dst, vm_base + src, n);
            vm_card_mark_range(dst, n);
        }
    }
    ctx->gpr[3] = dst;
    NAT_DONE();
}

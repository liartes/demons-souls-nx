/* ppu_native.cpp -- the game's hottest PPU functions on the critical path, written again by hand (2026-12-20).
 *
 * Each NATIVE(XXXXXXXX) { ... } replaces func_XXXXXXXX of the lift: tools/native_patch.py renames the lifted one
 * func_XXXXXXXX_lifted and calls this first. It returns 1 when it did the whole function, 0 to let the lift do it
 * (switched off, or a case it does not take). What it must leave as the lift would: guest memory, r3 / f1 (the result),
 * r1 and every non-volatile register (r14-r31, f14-f31, v20-v31) as they were. The volatile ones are the PPU ABI's:
 * tools/native_abi.py checks that no caller reads one after the call without writing it first.
 *
 * DESNX_NATIVE=0 (settings.txt): none of them; DESNX_NATIVE_OFF=<addr>,<addr>: those.
 * Compiled with the lift (desnx_lift in CMakeLists.txt), so ppu_recomp.h, the guest accessors and the lifted
 * functions are at hand. Every guest store marks its page's card (ps3emu/vm_cards.h), as the lift's stores do.
 */
#define PPU_VM_INLINE 1   /* as the lifted chunks: the guest-memory fast paths and vm_base */
#include "ppu_recomp.h"
#include "ps3emu/vm_cards.h"   /* every guest store stamps its page, as the lift's do */
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

/* 1 if the native version of `addr` may run. Read once a function. */
static int nat_on(uint32_t addr)
{
    static int all = -1;
    if (all < 0) { const char* e = getenv("DESNX_NATIVE"); all = !(e && *e == '0'); }
    if (!all) return 0;
    const char* off = getenv("DESNX_NATIVE_OFF");
    if (!off) return 1;
    for (const char* p = off; *p; ) {
        char* end; unsigned long v = strtoul(p, &end, 16);
        if (end == p) break;
        if ((uint32_t)v == addr) return 0;
        p = *end ? end + 1 : end;
    }
    return 1;
}
/* DESNX_NATIVE_CHECK=1: each native version writes into a journal instead of guest memory and returns 0, the lift
 * runs, and desnx_nat_post compares what the lift left in memory with the journal ("[native] differs" in the log). */
static int nat_check(void)
{
    static int c = -1;
    if (c < 0) { const char* e = getenv("DESNX_NATIVE_CHECK"); c = e && *e == '1'; }
    return c;
}
enum { NAT_J = 4096 };
static __thread uint32_t t_j_ea[NAT_J], t_j_n, t_j_over;
static __thread uint8_t  t_j_b[NAT_J][16], t_j_len[NAT_J];
#ifdef DESNX_STORE_LOG
extern "C" { __thread int desnx_store_log; }
#define NAT_ST_ZERO (t_st_done = 1, 0)   /* the native did its work: what it left to the lift is no store forgotten */
#define t_chk desnx_store_log   /* (the lifted stores are told of while a call is checked) */
#else
static __thread int t_chk;   /* this call writes into the journal */ enum { NAT_ST_ZERO = 0 };
#endif
static __thread uint32_t t_chk_fn;   /* the function checked: one called under it (native too) is the lift's meanwhile */
static __thread int t_j_skip;        /* this call cannot be checked (ppu_native_ring.inc): its journal is dropped */
static __thread uint32_t t_dbg[64], t_dbg_n;   /* (check mode: a native's inputs, printed when it differs) */
static inline void nat_dbg_v(const void* host16) { if (t_dbg_n + 4 <= 64) { memcpy(t_dbg + t_dbg_n, host16, 16); t_dbg_n += 4; } }
/* Check mode: what a native read, kept, so that a difference can be told from another thread's write between the native
 * and the lift ("inputs changed meanwhile": the two did not see the same thing). */
enum { NAT_SAW = 64, NAT_SAW_LEN = 128 };
static __thread uint32_t t_saw_ea[NAT_SAW], t_saw_len[NAT_SAW], t_saw_n;
static __thread uint8_t  t_saw_b[NAT_SAW][NAT_SAW_LEN];
static void nat_saw(uint32_t ea, uint32_t len)
{
    if (t_saw_n >= NAT_SAW || len > NAT_SAW_LEN) return;
    t_saw_ea[t_saw_n] = ea; t_saw_len[t_saw_n] = len; memcpy(t_saw_b[t_saw_n], vm_base + ea, len); t_saw_n++;
}
#ifdef DESNX_STORE_LOG
/* The journal tells a store of the native's that is wrong, not one it forgets (the fog of the vertex programs, issue 11). A
 * test build (-DDESNX_STORE_LOG=ON) keeps the quadwords the lift wrote during the call, with what they held before: what it
 * changed and the journal has not is one. Its own frames are left out (below the caller's r1, and the caller's save area). */
enum { NAT_ST = 8192 };
struct nat_st_row { uint32_t gen, ea; uint8_t was[16]; };
static __thread nat_st_row* t_st;
static __thread uint32_t t_st_gen, t_st_n, t_st_sp, t_st_done;
static nat_st_row* nat_st_find(uint32_t q)
{
    for (uint32_t h = (q >> 4) * 2654435761u >> 19;; h = (h + 1) & (NAT_ST - 1)) if (t_st[h].gen != t_st_gen || t_st[h].ea == q) return &t_st[h];
}
extern "C" void desnx_store_note(uint32_t ea, uint32_t n)
{
    if (!t_st && !(t_st = (nat_st_row*)calloc(NAT_ST, sizeof *t_st))) return;
    for (uint32_t q = ea & ~15u; q < ea + n && t_st_n < NAT_ST / 2; q += 16u) {
        if (q - (t_st_sp - 0x40000u) < 0x40080u) continue;
        nat_st_row* const r = nat_st_find(q);
        if (r->gen == t_st_gen) continue;
        r->gen = t_st_gen; r->ea = q; memcpy(r->was, vm_base + q, 16); t_st_n++;
    }
}
#define NAT_ST_OPEN(ctx) (t_st_gen++, t_st_n = t_st_done = 0, t_st_sp = (uint32_t)(ctx)->gpr[1])
#else
#define NAT_ST_OPEN(ctx) ((void)0)
#endif
static void nat_j(uint32_t ea, const void* b, uint32_t len)
{
    if (t_j_n >= NAT_J) { t_j_over = 1; return; }   /* (the rest unchecked) */
    t_j_ea[t_j_n] = ea; t_j_len[t_j_n] = (uint8_t)len; memcpy(t_j_b[t_j_n], b, len); t_j_n++;
}
/* Where a word is in the journal, 1 up; 0: not yet (the caller sets it). A table a thread, made when checking begins. */
struct nat_j_slot { uint32_t gen, ea, at; };
static __thread nat_j_slot* t_j_tab;
static __thread uint32_t t_j_gen;   /* one a checked call: a slot of another is free */
static uint32_t* nat_j_find(uint32_t ea)
{
    static uint32_t none;
    if (!t_j_tab && !(t_j_tab = (nat_j_slot*)calloc(4 * NAT_J, sizeof *t_j_tab))) { none = 0; return &none; }
    for (uint32_t h = (ea >> 2) * 2654435761u >> 18;; h = (h + 1) & (4 * NAT_J - 1)) {
        nat_j_slot* const s = &t_j_tab[h];
        if (s->gen != t_j_gen) { s->gen = t_j_gen; s->ea = ea; s->at = 0; return &s->at; }
        if (s->ea == ea) return &s->at;
    }
}
/* A function whose result is r3 alone: in check mode the lift's r3 is compared with the native one (NAT_RET3). */
static __thread ppu_context* t_r3_ctx;
static __thread uint64_t t_r3_want;
/* The same for a function whose result is f1 alone (NAT_RETF1), compared bit for bit. */
static __thread ppu_context* t_f1_ctx;
static __thread double t_f1_want;
static __thread uint32_t t_memo_addr;   /* the function whose results the lift is making, to be kept (ppu_native_model.inc) */
#if defined(__aarch64__)
static void nat_memo_keep(void);
#else
static void nat_memo_keep(void) {}
#endif
static void chr_lod_near(void);   /* ppu_native_ahead.inc */
extern "C" void desnx_nat_post(uint32_t addr)
{
    if (__builtin_expect(addr == 0x002A6018u, 0)) chr_lod_near();
    if (__builtin_expect(t_memo_addr == addr, 0)) nat_memo_keep();
    if (!t_chk || t_chk_fn != addr) return;
    t_chk = 0;
    /* counted a function at a time (one that differs often must not hide another) */
    static struct { uint32_t addr, calls, differ, left, moved, forgets; } fn[256];
    uint32_t h = (addr >> 2) * 2654435761u >> 24;
    for (;; h = (h + 1) & 255) {
        uint32_t was = __atomic_load_n(&fn[h].addr, __ATOMIC_RELAXED);
        if (was == addr) break;
        if (!was && (__atomic_compare_exchange_n(&fn[h].addr, &was, addr, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) || was == addr)) break;
    }
    if (t_j_skip) {
        t_j_skip = 0; t_j_n = t_j_over = t_dbg_n = 0; t_r3_ctx = t_f1_ctx = NULL;
        __atomic_fetch_add(&fn[h].left, 1, __ATOMIC_RELAXED);
        return;
    }
    uint32_t bad = 0;
    if (t_r3_ctx) {
        if (t_r3_ctx->gpr[3] != t_r3_want) bad++;
        t_r3_ctx = NULL;
    }
    if (t_f1_ctx) {
        if (memcmp(&t_f1_ctx->fpr[1], &t_f1_want, 8)) bad++;
        t_f1_ctx = NULL;
    }
    for (uint32_t k = 0; k < t_j_n; k++)
        if (memcmp(vm_base + t_j_ea[k], t_j_b[k], t_j_len[k])) bad++;
    const uint32_t calls = __atomic_add_fetch(&fn[h].calls, 1, __ATOMIC_RELAXED);
#ifdef DESNX_STORE_LOG
    if (t_st && t_st_n && t_st_done) {
        for (uint32_t k = 0; k < t_j_n; k++)
            for (uint32_t c = 0; c < t_j_len[k]; c++) {
                nat_st_row* const r = nat_st_find((t_j_ea[k] + c) & ~15u);
                if (r->gen == t_st_gen) r->was[(t_j_ea[k] + c) & 15u] = t_j_b[k][c];
            }
        uint32_t many = 0;
        for (uint32_t i = 0; i < NAT_ST; i++) {
            const nat_st_row* const r = &t_st[i];
            if (r->gen != t_st_gen || !memcmp(vm_base + r->ea, r->was, 16) || many++) continue;
            if (!bad && __atomic_add_fetch(&fn[h].forgets, 1, __ATOMIC_RELAXED) <= 4) {
                uint32_t w[4], v[4]; memcpy(w, r->was, 16); memcpy(v, vm_base + r->ea, 16);
                fprintf(stderr, "[native] forgets: func_%08X at %08X: %08X %08X %08X %08X, the lift %08X %08X %08X %08X, call %u (r1 %08X, %u of ours)\n", addr, r->ea,
                        __builtin_bswap32(w[0]), __builtin_bswap32(w[1]), __builtin_bswap32(w[2]), __builtin_bswap32(w[3]), __builtin_bswap32(v[0]),
                        __builtin_bswap32(v[1]), __builtin_bswap32(v[2]), __builtin_bswap32(v[3]), calls, t_st_sp, t_j_n);
            }
        }
    }
#endif
    if (bad) {
        for (uint32_t k = 0; k < t_saw_n; k++)
            if (memcmp(vm_base + t_saw_ea[k], t_saw_b[k], t_saw_len[k])) {
                const uint32_t m = __atomic_add_fetch(&fn[h].moved, 1, __ATOMIC_RELAXED);
                if (m <= 8) fprintf(stderr, "[native] moved: func_%08X, inputs at %08X changed meanwhile by another thread, "
                                    "call %u\n", addr, t_saw_ea[k], calls);
                bad = 0;
                break;
            }
    }
    const uint32_t said = bad ? __atomic_add_fetch(&fn[h].differ, 1, __ATOMIC_RELAXED) : 0;
    if (bad && said <= 40) {
        fprintf(stderr, "[native] differs: func_%08X, %u of %u stores (first at %08X), call %u\n", addr, bad, t_j_n,
                t_j_n ? t_j_ea[0] : 0u, calls);
        if (said <= 6) {   /* the first ones in detail: native / lift words of a store that differs, and the inputs */
            for (uint32_t k = 0; k < t_j_n; k++)
                if (memcmp(vm_base + t_j_ea[k], t_j_b[k], t_j_len[k])) {
                    char line[256]; int o = 0;
                    for (uint32_t w = 0; w + 4 <= t_j_len[k]; w += 4) {
                        uint32_t a, b; memcpy(&a, t_j_b[k] + w, 4); memcpy(&b, vm_base + t_j_ea[k] + w, 4);
                        o += snprintf(line + o, sizeof line - o, " %08X/%08X", __builtin_bswap32(a), __builtin_bswap32(b));
                    }
                    fprintf(stderr, "[native]   %08X native/lift:%s\n", t_j_ea[k], line);
                    break;
                }
            if (t_dbg_n) {
                char line[512]; int o = 0;
                for (uint32_t w = 0; w < t_dbg_n && o < 480; w++) o += snprintf(line + o, sizeof line - o, " %08X", t_dbg[w]);
                fprintf(stderr, "[native]   in:%s\n", line);
            }
        }
    }
    if ((calls & (calls - 1)) == 0) {
        const uint32_t d = __atomic_load_n(&fn[h].differ, __ATOMIC_RELAXED);
        fprintf(stderr, "[native] %s: func_%08X, %u calls, %u differed, %u left out, %u moved (this one: %u stores%s)\n", d ? "count" : "same", addr, calls, d,
                __atomic_load_n(&fn[h].left, __ATOMIC_RELAXED), __atomic_load_n(&fn[h].moved, __ATOMIC_RELAXED), t_j_n, t_j_over ? ", journal full" : "");
    }
    t_dbg_n = 0;
    t_j_n = t_j_over = 0;
}

#define NATIVE(a) extern "C" int desnx_nat_##a(ppu_context* ctx)
/* At the top of each: off -> the lift; checking -> the journal, then the lift. NAT_DONE() at its end. */
#define NAT_GATE(a) do { static int on_ = -1; if (on_ < 0) on_ = nat_on(0x##a##u); if (!on_) return 0; \
                         if (nat_check()) { if (t_chk) return 0; t_chk = 1; t_chk_fn = 0x##a##u; \
                                            t_j_n = t_j_over = t_saw_n = 0; t_j_skip = 0; t_j_gen++; \
                                            NAT_ST_OPEN(ctx); } } while (0)
#define NAT_DONE() return t_chk ? NAT_ST_ZERO : 1
/* The result in r3 and done; checking: r3 left as it was for the lift, and compared after it. */
#define NAT_RET3(v) do { const uint64_t v_ = (v); if (t_chk) { t_r3_ctx = ctx; t_r3_want = v_; return NAT_ST_ZERO; } \
                         ctx->gpr[3] = v_; return 1; } while (0)
/* The result in f1 and done; checking: f1 left as it was for the lift, and compared after it. */
#define NAT_RETF1(v) do { const double v_ = (v); if (t_chk) { t_f1_ctx = ctx; t_f1_want = v_; return NAT_ST_ZERO; } \
                          ctx->fpr[1] = v_; return 1; } while (0)
/* A float kept apart: no multiply-add fused across it (the lift rounds each vector result into ctx->vr). */
static inline float nofuse(float x)
{
#if defined(__aarch64__)
    __asm__("" : "+w"(x));
#else
    __asm__("" : "+x"(x));
#endif
    return x;
}

/* Guest memory, big-endian, as the lift reads and writes it. */
static inline uint32_t g32(uint32_t ea) { uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
static inline uint32_t g16(uint32_t ea) { uint16_t v; memcpy(&v, vm_base + ea, 2); return __builtin_bswap16(v); }
/* The checking mode's half of a store is a function of its own: in line with the store, it kept GCC from putting either in
 * the callers, and p32 and pv were 0.41 ms an image as calls (Palace, 2026-12-23). */
static __attribute__((noinline, cold)) void p32_chk(uint32_t ea, uint32_t v)   /* (a word written again: the last one counts) */
{
    uint32_t* const at = nat_j_find(ea);
    if (*at) { memcpy(t_j_b[*at - 1], &v, 4); return; }
    if (t_j_n < NAT_J) *at = t_j_n + 1;
    nat_j(ea, &v, 4);
}
static inline __attribute__((always_inline)) void p32(uint32_t ea, uint32_t v)
{
    v = __builtin_bswap32(v);
    if (__builtin_expect(t_chk, 0)) { p32_chk(ea, v); return; }
    memcpy(vm_base + ea, &v, 4); vm_card_mark(ea);
}
static inline float gf(uint32_t ea) { uint32_t v = g32(ea); float f; memcpy(&f, &v, 4); return f; }
static inline void pf(uint32_t ea, float f) { uint32_t v; memcpy(&v, &f, 4); p32(ea, v); }

#if defined(__aarch64__)
/* A guest vector (big-endian words) as four host floats, and back. */
static inline float32x4_t gv(uint32_t ea) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(vm_base + (ea & ~0xFu)))); }
static __attribute__((noinline, cold)) void pv_chk(uint32_t ea, uint8x16_t b) { uint8_t t[16]; vst1q_u8(t, b); nat_j(ea & ~0xFu, t, 16); }
static inline __attribute__((always_inline)) void pv(uint32_t ea, float32x4_t v)
{
    const uint8x16_t b = vrev32q_u8(vreinterpretq_u8_f32(v));
    if (__builtin_expect(t_chk, 0)) { pv_chk(ea, b); return; }
    vst1q_u8(vm_base + (ea & ~0xFu), b); vm_card_mark(ea);
}
#endif

/* func_001070B8 (ChrInsManThread, characters' bones): o = r3, src = r5, m = r4 a 3x4 matrix (three rows of 16 bytes).
 * For each of o's [o+8] elements i, the 3x4 matrix at [src+0xC] + 0x30 i is multiplied by m into [o+0xC] + 0x30 i:
 * row r = b0 m[r][0] + b1 m[r][1] + b2 m[r][2] + w m[r][3], with b0..b2 the element's rows and w a constant vector
 * of the game's (its TOC), fused multiply-adds in that order as vmaddfp does. Then [o+4] = 2. The lift also wrote its
 * vectors to its own stack frame, which nothing reads after it returns. */
NATIVE(001070B8)
{
#if defined(__aarch64__)
    NAT_GATE(001070B8);
    const uint32_t o = (uint32_t)ctx->gpr[3], src = (uint32_t)ctx->gpr[5], m = (uint32_t)ctx->gpr[4];
    const int32_t n = (int32_t)g32(o + 8);
    if (n > 0) {
        const uint32_t toc = (uint32_t)ctx->gpr[2];
        const float32x4_t w = gv(g32(g32(toc - 0x7D38) - 0x7FC8));
        const float32x4_t m0 = gv(m), m1 = gv(m + 0x10), m2 = gv(m + 0x20);
        const float32x4_t z = vreinterpretq_f32_u32(vdupq_n_u32(0x80000000u));   /* -0.0: vmaddfp's "multiply" */
        for (uint32_t i = 0; i < (uint32_t)n; i++) {
            const uint32_t s = g32(src + 0xC) + i * 0x30u, d = g32(o + 0xC) + i * 0x30u;
            const float32x4_t b0 = gv(s), b1 = gv(s + 0x10), b2 = gv(s + 0x20);
            float32x4_t r0 = vfmaq_laneq_f32(z, b0, m0, 0), r1 = vfmaq_laneq_f32(z, b0, m1, 0), r2 = vfmaq_laneq_f32(z, b0, m2, 0);
            r0 = vfmaq_laneq_f32(r0, b1, m0, 1); r1 = vfmaq_laneq_f32(r1, b1, m1, 1); r2 = vfmaq_laneq_f32(r2, b1, m2, 1);
            r0 = vfmaq_laneq_f32(r0, b2, m0, 2); r1 = vfmaq_laneq_f32(r1, b2, m1, 2); r2 = vfmaq_laneq_f32(r2, b2, m2, 2);
            r0 = vfmaq_laneq_f32(r0, w, m0, 3);  r1 = vfmaq_laneq_f32(r1, w, m1, 3);  r2 = vfmaq_laneq_f32(r2, w, m2, 3);
            pv(d, r0); pv(d + 0x20, r2); pv(d + 0x10, r1);
        }
    }
    p32(o + 4, 2);
    NAT_DONE();
#else
    return 0;
#endif
}

/* func_0166800C: the game's memmove (dst = r3, src = r4, n = r5; overlapping ranges copied backwards; r3 = dst, zero
 * extended). Called by every PPU thread (16,700 call sites, none reading a volatile register after it), 0.28 ms an
 * image on HighGraphics alone (k29). The host's memmove, and the pages' cards. Left to the lift: a destination with a
 * line an SPU holds reserved (its stores must go through the reservation path) or below 0x10000, a source holding the
 * one word reads must not take directly (vm_read32_ref's), anything past 256 MB, and an overlap the game copies the
 * wrong way (below). */
NATIVE(0166800C)
{
    NAT_GATE(0166800C);
    const uint32_t dst = (uint32_t)ctx->gpr[3], src = (uint32_t)ctx->gpr[4];
    const uint64_t n = ctx->gpr[5];
    if (n) {
        if (n > 0x10000000u || (uint64_t)dst + n > 0x100000000ull || (uint64_t)src + n > 0x100000000ull) return 0;
        const uint32_t last = dst + (uint32_t)n - 1;
        if (!vm_inl_rd(src) || !vm_inl_rd(src + (uint32_t)n - 1) || g_vm_inl_rd_hole - src < (uint32_t)n) return 0;
        /* The game's own choice of direction: forwards below 8 bytes, else forwards when the source's offset in its 4 KB
         * page is not below the destination's (the low twelve bits only). Over overlapping ranges where that is the
         * wrong way, its copy smears and the game gets that: the lift does it (as at 0x498E0000, a page's first byte,
         * from just before it: DESNX_NATIVE_CHECK). */
        if ((uint64_t)src < (uint64_t)dst + n && (uint64_t)dst < (uint64_t)src + n && src != dst) {
            const int fwd = n < 8 || (src & 0xFFFu) >= (dst & 0xFFFu);
            if (fwd != (dst < src)) return 0;
        }
        if (!vm_inl_wr(last)) return 0;
        for (uint32_t l = dst & ~0x7Fu; l <= last && l >= (dst & ~0x7Fu); l += 0x80u)
            if (!vm_inl_wr(l < dst ? dst : l)) return 0;
        if (__builtin_expect(t_chk, 0)) {
            /* the result is the source's bytes as they were, whatever the overlap */
            uint8_t* t = (uint8_t*)malloc(n);
            if (!t) return 0;
            memcpy(t, vm_base + src, n);
            for (uint64_t k = 0; k < n; k += 16) nat_j(dst + (uint32_t)k, t + k, n - k < 16 ? (uint32_t)(n - k) : 16);
            free(t);
        } else {
            memmove(vm_base + dst, vm_base + src, n);
            vm_card_mark_range(dst, (uint32_t)n);
        }
    }
    ctx->gpr[3] = dst;
    NAT_DONE();
}

/* func_00A45190 (HighGraphics): a box against six planes. r3 the planes (six vectors, 16 bytes apart), r4 the box (its
 * low corner, then its high one 16 bytes on). Two vectors from the game's data (the TOC's word at -0x6C38, then at
 * -0x7FF0 and -0x7FEC from it): a lane mask s and a constant c; the box's corners are lo' = s ? lo : c and
 * hi' = s ? hi : c, lane by lane, bit by bit. For each plane p, the lanes where (p & s), read as a float, is >= 0
 * take the near corner from lo' and the far one from hi' (else the other way): the near dot product above 0 -> 0 (out,
 * at once); else the far one above 0 for some plane -> 1 (across); else 2 (in). A dot product is the lanes' products
 * (vmaddfp with -0.0: the product, rounded) summed as (x + z) + (y + w), as vsldoi 8 then 4 does. r3 the result; the
 * lift's other registers are volatile and no caller reads them (tools/native_abi.py). */
struct nat_box_k { float32x4_t c; uint32x4_t s; };   /* the game's two vectors */
static inline nat_box_k nat_box_open(ppu_context* ctx)
{
    const uint32_t base = g32((uint32_t)ctx->gpr[2] - 0x6C38u);
    nat_box_k k; k.s = vreinterpretq_u32_f32(gv(g32(base - 0x7FF0u))); k.c = gv(g32(base - 0x7FECu));
    return k;
}
static inline uint32_t nat_box_planes(const nat_box_k* k, uint32_t planes, uint32_t box)
{
    const float32x4_t lo = vbslq_f32(k->s, gv(box), k->c), hi = vbslq_f32(k->s, gv(box + 16u), k->c);
    uint32_t in = 2;
    for (uint32_t i = 0; i < 6u; i++) {
        const float32x4_t p = gv(planes + 16u * i);
        const uint32x4_t m = vcgezq_f32(vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(p), k->s)));
        const float32x4_t d = vmulq_f32(p, vbslq_f32(m, lo, hi)), e = vmulq_f32(p, vbslq_f32(m, hi, lo));
        const float32x2_t dh = vadd_f32(vget_low_f32(d), vget_high_f32(d)), eh = vadd_f32(vget_low_f32(e), vget_high_f32(e));
        const float32x2_t t = vpadd_f32(dh, eh);   /* (x + z) + (y + w), of the near corner then of the far one */
        if (vget_lane_f32(t, 0) > 0.0f) return 0;
        if (vget_lane_f32(t, 1) > 0.0f) in = 1;
    }
    return in;
}
NATIVE(00A45190)
{
    NAT_GATE(00A45190);
    const nat_box_k k = nat_box_open(ctx);
    NAT_RET3(nat_box_planes(&k, (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4]));
}

/* func_005E5BE8 (HighGraphics): what overlaps a box. r3 an object with four lists (heads at +0x10 + 0x10 i), r7 which
 * of them to walk (bit i), r6 the box (low corner, high one 16 bytes on), r4 where the values go, r5 how many at most.
 * A node: its value at +8, the next at +0x18, its box at +0x20 / +0x30. It overlaps when no lane the game's mask (the
 * TOC's word at -0x7564, then at -0x7FA8 from it) keeps has node.lo > box.hi or box.lo > node.hi (vcmpgtfp: false on a
 * NaN). Each value found is stored and counted; the walk ends once the count is not below r5 (tested after the store,
 * as the game does). r3 the count. */
NATIVE(005E5BE8)
{
    NAT_GATE(005E5BE8);
    const uint32_t obj = (uint32_t)ctx->gpr[3], out = (uint32_t)ctx->gpr[4], which = (uint32_t)ctx->gpr[7];
    const int32_t most = (int32_t)ctx->gpr[5];
    const uint32_t q = (uint32_t)ctx->gpr[6] & ~0xFu, qh = ((uint32_t)ctx->gpr[6] + 16u) & ~0xFu;
    const uint32_t ma = g32(g32((uint32_t)ctx->gpr[2] - 0x7564u) - 0x7FA8u) & ~0xFu;
    uint32_t m[4]; float ql[4], qhi[4];
    for (int k = 0; k < 4; k++) { m[k] = g32(ma + 4u * k); ql[k] = gf(q + 4u * k); qhi[k] = gf(qh + 4u * k); }
    int32_t n = 0;
    for (uint32_t i = 0; i < 4; i++) {
        if ((int32_t)which >> i & 1) {
            for (uint32_t node = g32(obj + 16u + 16u * i); node; node = g32(node + 0x18u)) {
                const uint32_t b = (node + 0x20u) & ~0xFu, bh = (node + 0x30u) & ~0xFu;
                uint32_t apart = 0;
                for (int k = 0; k < 4; k++)
                    apart |= ((gf(b + 4u * k) > qhi[k]) | (ql[k] > gf(bh + 4u * k))) ? m[k] : 0u;
                if (apart) continue;
                p32(out + 4u * (uint32_t)n, g32(node + 8u));
                n++;
                if (most <= n) break;
            }
            if (n >= most) break;
        }
    }
    NAT_RET3((uint64_t)(int64_t)n);
}

/* The lift's scalar float rules (ppu_lifter.py's preamble, copied): a NaN operand gives itself quieted (the first),
 * an invalid operation the positive default NaN; fmadd fused in double; a single result rounded from the double. */
static inline double nat_quiet(double x) { uint64_t b; memcpy(&b, &x, 8); b |= 0x0008000000000000ull; memcpy(&x, &b, 8); return x; }
static inline double nat_dnan(void) { const uint64_t q = 0x7FF8000000000000ull; double d; memcpy(&d, &q, 8); return d; }
static inline double nat_bin(double a, double b, double r)
{
    if (a != a) return nat_quiet(a);
    if (b != b) return nat_quiet(b);
    if (r != r) return nat_dnan();
    return r;
}
static inline double nat_madd(double a, double c, double b)
{
    if (a != a) return nat_quiet(a);
    if (b != b) return nat_quiet(b);
    if (c != c) return nat_quiet(c);
    const double r = fma(a, c, b);
    return r != r ? nat_dnan() : r;
}
static inline double nat_single(double r) { return r != r ? r : (double)(float)r; }
static inline double nat_frsp(double b) { return b != b ? nat_quiet(b) : (double)(float)b; }
static inline uint32_t nat_f2i32z(double v)
{
    if (v != v) return 0x80000000u;
    const double r = trunc(v);
    if (r >= 2147483647.0) return 0x7FFFFFFFu;
    if (r <= -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)r;
}
static inline float nat_f32(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }

#if defined(__aarch64__)
/* A vector's four lanes summed as the game does, vsldoi 8 then 4: (x + z) + (y + w). */
static inline float nat_hsum(float32x4_t v)
{
    return nofuse(vgetq_lane_f32(v, 0) + vgetq_lane_f32(v, 2)) + nofuse(vgetq_lane_f32(v, 1) + vgetq_lane_f32(v, 3));
}

/* func_009515D0 (sine) and func_00951720 (cosine), HighGraphics, f1 -> f1, the same code but for one multiply and
 * their three constant vectors. x (single) brought into [-pi, pi]: k = trunc((x + copysign(pi, x)) / P) (fctiwz),
 * x' = fmadd(k, Q, x), x2 = x' x', x3 = x' x2; t = (c0, x', x2, x3), c0 P Q from the game's data (the TOC's word at
 * -0x6E38, then -0x8000, -0x7FD4, -0x7FCC). Then, every multiply a vmaddfp with -0.0 (the product rounded), lane by
 * lane: v0 = t t (sine: times x'), s = v0[3] m (m = x' for the sine, x2 for the cosine), A = sum(v0 C1), v0 *= s,
 * B = sum(v0 C2), C = sum(v0 s C3); f1 = (A + B) + C in singles. The lift's other registers are volatile and no
 * caller reads them (tools/native_abi.py); what it leaves below r1 nothing reads. */
static inline int nat_sincos(ppu_context* ctx, int sine, uint32_t c1o, uint32_t c2o, uint32_t c3o)
{
    const uint32_t base = g32((uint32_t)ctx->gpr[2] - 0x6E38u);
    const float xf = (float)ctx->fpr[1];
    uint32_t xb; memcpy(&xb, &xf, 4);
    const double xs = (double)xf;
    const double pis = (double)nat_f32((xb & 0x80000000u) | 0x40490FDBu);
    double f0 = nat_single(nat_bin(xs, pis, xs + pis));
    const double P = (double)gf(base - 0x7FD4u), Q = (double)gf(base - 0x7FCCu);
    f0 = nat_single(nat_bin(f0, P, f0 / P));
    const double k = nat_frsp((double)(int32_t)nat_f2i32z(f0));
    const double xr = nat_single(nat_madd(k, Q, xs));
    const double x2 = nat_single(nat_bin(xr, xr, xr * xr));
    const double x3 = nat_single(nat_bin(xr, x2, xr * x2));
    const float tl[4] = { gf(base - 0x8000u), (float)xr, (float)x2, (float)x3 };
    const float32x4_t t = vld1q_f32(tl);
    const float32x4_t C1 = gv(g32(base - c1o)), C2 = gv(g32(base - c2o)), C3 = gv(g32(base - c3o));
    float32x4_t v0 = vmulq_f32(t, t);
    float32x4_t m;
    if (sine) { m = vdupq_laneq_f32(t, 1); v0 = vmulq_f32(v0, m); }
    else m = vdupq_laneq_f32(t, 2);
    const float A = nat_hsum(vmulq_f32(v0, C1));
    const float32x4_t s = vmulq_f32(vdupq_laneq_f32(v0, 3), m);
    v0 = vmulq_f32(v0, s);
    const float32x4_t v1 = vmulq_f32(v0, s);
    const float B = nat_hsum(vmulq_f32(v0, C2));
    const float C = nat_hsum(vmulq_f32(v1, C3));
    const double ab = nat_single(nat_bin((double)A, (double)B, (double)A + (double)B));
    NAT_RETF1(nat_single(nat_bin(ab, (double)C, ab + (double)C)));
}
#endif

NATIVE(009515D0)
{
#if defined(__aarch64__)
    NAT_GATE(009515D0);
    return nat_sincos(ctx, 1, 0x7FC4u, 0x7FC0u, 0x7FBCu);
#else
    return 0;
#endif
}

NATIVE(00951720)
{
#if defined(__aarch64__)
    NAT_GATE(00951720);
    return nat_sincos(ctx, 0, 0x7FB8u, 0x7FB4u, 0x7FB0u);
#else
    return 0;
#endif
}

#if defined(__aarch64__)
static inline uint32x4_t gvu(uint32_t ea) { return vreinterpretq_u32_f32(gv(ea)); }
static inline float32x4_t nat_isnan_add(float32x4_t a) { return vaddq_f32(a, a); }
/* vmaxfp / vminfp as the lift's: a NaN gives itself quieted (vA's first); of equal operands the max takes +0, the
 * min -0 (FMAX / FMIN do that too). */
static inline float32x4_t nat_vmax(float32x4_t a, float32x4_t b)
{
    float32x4_t r = vmaxq_f32(a, b);
    r = vbslq_f32(vmvnq_u32(vceqq_f32(b, b)), nat_isnan_add(b), r);
    return vbslq_f32(vmvnq_u32(vceqq_f32(a, a)), nat_isnan_add(a), r);
}
static inline float32x4_t nat_vmin(float32x4_t a, float32x4_t b)
{
    float32x4_t r = vminq_f32(a, b);
    r = vbslq_f32(vmvnq_u32(vceqq_f32(b, b)), nat_isnan_add(b), r);
    return vbslq_f32(vmvnq_u32(vceqq_f32(a, a)), nat_isnan_add(a), r);
}
#endif

/* func_000E5638 (HighGraphics): a box through a 3x4 matrix, merged into another box. r4 the box (low corner, then the
 * high one 16 bytes on), r5 the matrix (rows at +0, +0x10, +0x20), r3 the box it grows (low, high). From the game's
 * data (the TOC's word at -0x7D68, then the words at -0x7FA0 ... -0x7F94 and -0x7FF8 from it): K the matrix's fourth
 * row, C a constant, masks m0 and m2, z (zero). Columns c0..c3 of (rows, K); l = m0 ? lo : C; d = hi - lo; e_j = c_j
 * d_j; base = (l2 c2 + l0 c0) + (l3 c3 + l1 c1); N = sum of the e_j below z (z > e_j), P = the others; the corners
 * base + N and base + P (the lanes m2 keeps set to C) are merged with min / max into r3's box, then those lanes set
 * to C. A vmaddfp with -0.0 is the product rounded; the two with a real addend (base) are fused; sums in the lift's
 * order. The lift saved and restored v26-v31
 * and wrote its frame; nothing reads either after it returns. */
NATIVE(000E5638)
{
#if defined(__aarch64__)
    NAT_GATE(000E5638);
    const uint32_t r3 = (uint32_t)ctx->gpr[3], r4 = (uint32_t)ctx->gpr[4], r5 = (uint32_t)ctx->gpr[5];
    const uint32_t k = g32((uint32_t)ctx->gpr[2] - 0x7D68u);
    const float32x4_t lo = gv(r4), hi = gv(r4 + 16u);
    const float32x4_t M0 = gv(r5), M1 = gv(r5 + 16u), M2 = gv(r5 + 32u);
    const float32x4_t K = gv(g32(k - 0x7FA0u)), C = gv(g32(k - 0x7F9Cu)), z = gv(g32(k - 0x7FF8u));
    const uint32x4_t m0 = gvu(g32(k - 0x7F98u)), m2 = gvu(g32(k - 0x7F94u));
    const float32x4_t d = vsubq_f32(hi, lo);
    const float32x4_t a27 = vzip1q_f32(M0, M2), a28 = vzip2q_f32(M0, M2), a29 = vzip2q_f32(M1, K), a26 = vzip1q_f32(M1, K);
    const float32x4_t c0 = vzip1q_f32(a27, a26), c1 = vzip2q_f32(a27, a26), c2 = vzip1q_f32(a28, a29), c3 = vzip2q_f32(a28, a29);
    const float32x4_t l = vbslq_f32(m0, lo, C);
    const float32x4_t e0 = vmulq_f32(c0, vdupq_laneq_f32(d, 0)), e1 = vmulq_f32(c1, vdupq_laneq_f32(d, 1)),
                      e2 = vmulq_f32(c2, vdupq_laneq_f32(d, 2));
    const float32x4_t p0 = vmulq_f32(vdupq_laneq_f32(l, 0), c0), p1 = vmulq_f32(vdupq_laneq_f32(l, 1), c1);
    /* vmaddfp with a real addend: fused, as the lift's (DESNX_NATIVE_CHECK, k35: unfused was one ulp off) */
    const float32x4_t b9 = vfmaq_f32(p0, vdupq_laneq_f32(l, 2), c2);
    const float32x4_t b10 = vfmaq_f32(p1, vdupq_laneq_f32(l, 3), c3);
    const uint32x4_t g0 = vcgtq_f32(z, e0), g1 = vcgtq_f32(z, e1), g2 = vcgtq_f32(z, e2);
    const float32x4_t n0 = vbslq_f32(g0, e0, z), q0 = vbslq_f32(g0, z, e0);
    const float32x4_t n1 = vbslq_f32(g1, e1, z), q1 = vbslq_f32(g1, z, e1);
    const float32x4_t n2 = vbslq_f32(g2, e2, z), q2 = vbslq_f32(g2, z, e2);
    const float32x4_t N = vaddq_f32(vaddq_f32(n0, n1), n2), P = vaddq_f32(vaddq_f32(q0, q1), q2);
    const float32x4_t base = vaddq_f32(b9, b10);
    const float32x4_t lo_c = vaddq_f32(base, N), hi_c = vaddq_f32(base, P);
    const float32x4_t bs = vbslq_f32(m2, C, base);
    const float32x4_t nlo = vbslq_f32(m2, C, nat_vmin(bs, lo_c)), nhi = vbslq_f32(m2, C, nat_vmax(bs, hi_c));
    const float32x4_t olo = gv(r3), ohi = gv(r3 + 16u);
    if (t_chk) {
        t_dbg_n = 0;
        const float32x4_t in[] = { lo, hi, M0, M1, M2, K, C, z, vreinterpretq_f32_u32(m0), vreinterpretq_f32_u32(m2), olo, ohi };
        for (const float32x4_t& v : in) { float t4[4]; vst1q_f32(t4, v); nat_dbg_v(t4); }
    }
    pv(r3, vbslq_f32(m2, C, nat_vmin(olo, nlo)));
    pv(r3 + 16u, vbslq_f32(m2, C, nat_vmax(ohi, nhi)));
    NAT_DONE();
#else
    return 0;
#endif
}

#include "ppu_native_ring.inc"
#include "ppu_native_draw.inc"
#include "ppu_native_model.inc"
#include "ppu_native_math.inc"
#include "ppu_native_ez.inc"
#include "ppu_native_fx.inc"
#include "ppu_native_mopp.inc"
#include "ppu_native_key.inc"
#include "ppu_native_ahead.inc"
#include "ppu_native_snd.inc"
#include "ppu_native_net.inc"
#include "ppu_native_ray.inc"
#include "ppu_native_debris.inc"
#include "ppu_native_io.inc"
#include "ppu_native_ai.inc"
#include "ppu_native_cast.inc"
#include "ppu_native_simplex.inc"
#include "ppu_native_hitfx.inc"

/*
 * ps3recomp - decoded animation blocks kept between jobs, for Demon's Souls' SPU image 10 (Havok's animation
 * sampling; spu_0009_at_0180C600). spu_lifter.py --native-hook: a hook returns 1 having done the function's work, or
 * 0 to run it lifted.
 *
 * A wavelet-compressed animation is cut in blocks of poses. To sample one time, region 0x91E8 calls 0x8F60 twice (the
 * block of the time and the next), and each call decodes a whole block: for every degree of freedom, the bits unpacked
 * (0xB8C0), dequantized (0xBF50) and put through the inverse wavelet (0xCEC8) for all the block's poses, of which one
 * or two are then read. The next image does it again for the same block, and so does every other character that plays
 * the animation. On the Erista (Palace, profile k37) that is 4.6 of the image's 7.3 ms a picture, run on the critical
 * path (the characters' step: the main thread and ChrInsManThread both wait for these jobs).
 *
 * 0x8F60 is a function of its arguments alone (the constants 0xCEC8 copies once behind the guards at 0xFFD0 and 0xFFE0
 * are the image's, and the memory it takes at 0xDDA0 is given back), so its output is kept, with everything it was
 * made from: the counts and widths in r3, the scale, offset and width tables, and the compressed bytes it consumed
 * (0xB8C0 returns how many, one degree of freedom at a time). A block is used again only when all of these are equal,
 * byte for byte: nothing is assumed of addresses or of how long the game keeps an animation loaded.
 *
 * All the jobs share the blocks, whichever host thread runs them. Nobody waits: a set held by another thread is a
 * miss, decoded as before.
 *
 * And 0x89C0, native: it puts the sampled values where they belong. Each of ten values of a transform (three of the
 * position, four of the rotation, three of the scale) is the next word of one of two streams, the static values or the
 * sampled ones, by a bit of the transform's 16-bit mask; a rotation's fourth value of 2 or -2 stands for the root of
 * what the other three leave of 1. Then the float tracks.
 *
 * And the two that blend the poses, native: 0x5770 adds a pose, weighted, to the one being made, and 0x9B28 divides the
 * sum by the weights and makes the rotations unit ones. SPU_NATIVE_ANIM (live), for the three: 1 (default) native, 0
 * lifted, 2 checked against the lifted code.
 *
 * SPU_ANIM_CACHE (live): 1 (default) as above; 0 lifted; 2 checks: a block found is decoded again by the lifted code,
 * and the two compared ([spu-anim] lines). SPU_ANIM_CACHE_MB (default 12): the most memory the blocks may take.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"

typedef void (*anim_lifted_fn)(spu_context*);
anim_lifted_fn spu_lookup(uint32_t addr, int image_id);   /* spu_channels.c */

enum { SETS = 256, WAYS = 4 };

typedef struct {
    uint32_t dofs, poses, widths;     /* r3's words 0 and 1; its bytes 8 and 9, and bit 0: there is a width table */
    uint32_t data, out, tables;       /* bytes: compressed, decoded, the tables' */
    uint32_t used;                    /* s_tick at its last use */
    uint32_t cap;
    uint64_t hash;
    uint8_t* mem;                     /* the tables, the compressed bytes, the decoded floats (big endian, as in local store) */
} anim_block;

static struct { int held; anim_block way[WAYS]; } s_set[SETS] __attribute__((aligned(64)));
static uint32_t s_tick;
static long long s_bytes;
static unsigned long long s_hit, s_miss, s_busy, s_evict, s_full, s_checked, s_bad;

static _Thread_local int      t_lifted;      /* this thread runs 0x8F60 lifted, from here */
static _Thread_local int      t_unpack;      /* and 0xB8C0 */
static _Thread_local uint32_t t_consumed;    /* what 0xB8C0 returned since */

static int anim_mode(void)
{
    static int m = 1;
    PS3_KNOB(m, ps3_env_int("SPU_ANIM_CACHE", 1));
    return m;
}
static long long anim_limit(void)
{
    static int mb = 12;
    PS3_KNOB(mb, ps3_env_int("SPU_ANIM_CACHE_MB", 12));
    return (long long)mb << 20;
}

static void run_lifted(spu_context* ctx, uint32_t entry, int* inside)
{
    const anim_lifted_fn fn = spu_lookup(entry, (int)ctx->image_id);
    if (!fn) { fprintf(stderr, "[spu-anim] no lifted 0x%X\n", entry); abort(); }
    const uint32_t ret = ctx->gpr[0]._u32[0];
    const int32_t si = (int32_t)ctx->image_id;
    const int was = *inside;
    *inside = 1;
    ctx->host_depth++;
    fn(ctx);
    spu_call_done(ctx, ret, si);
    *inside = was;
}

/* 0xB8C0, the unpacker: r3 = the compressed bytes it consumed. */
int spu_hook_anim_unpack(spu_context* ctx)
{
    if (!t_lifted || t_unpack) return 0;
    run_lifted(ctx, 0xB8C0u, &t_unpack);
    t_consumed += ctx->gpr[3]._u32[0];
    return 1;
}

static inline uint64_t mix(uint64_t h, uint64_t w)
{
    h = (h ^ w) * 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

static void say(void)
{
    fprintf(stderr, "[spu-anim] %llu blocks found, %llu decoded, %llu busy, %llu put out, %llu no room; %lld KB; "
            "%llu checked, %llu wrong\n", s_hit, s_miss, s_busy, s_evict, s_full, s_bytes >> 10, s_checked, s_bad);
}
static void count(unsigned long long* n)
{
    __atomic_add_fetch(n, 1, __ATOMIC_RELAXED);
    const uint32_t t = __atomic_add_fetch(&s_tick, 1, __ATOMIC_RELAXED);
    if (t >= 1024 && (t & (t - 1)) == 0) say();
}

/* 0x8F60: r3 = dofs, poses, widths, the scales' address; r4 = the offsets', the widths' (0: none) and the compressed
 * data's addresses; r5 = where the decoded floats go, dofs x poses. */
int spu_hook_anim_decode(spu_context* ctx)
{
    const int mode = anim_mode();
    if (!mode || t_lifted) return 0;
    uint8_t* const ls = ctx->ls;
    const uint32_t dofs = ctx->gpr[3]._u32[0], poses = ctx->gpr[3]._u32[1], scale = ctx->gpr[3]._u32[3];
    const uint32_t offs = ctx->gpr[4]._u32[0], wide = ctx->gpr[4]._u32[1], data = ctx->gpr[4]._u32[2];
    const uint32_t dst = ctx->gpr[5]._u32[0];
    if (!dofs || dofs > 4096u || !poses || poses > 1024u) return 0;
    const uint32_t out = dofs * poses * 4u, words = dofs * 4u;
    if (dst >= SPU_LS_SIZE || out > SPU_LS_SIZE - dst || scale >= SPU_LS_SIZE || words > SPU_LS_SIZE - scale ||
        offs >= SPU_LS_SIZE || words > SPU_LS_SIZE - offs || wide >= SPU_LS_SIZE || dofs > SPU_LS_SIZE - wide ||
        data > SPU_LS_SIZE - 64u)
        return 0;
    const uint32_t widths = (ctx->gpr[3]._u32[2] & 0xFFFF0000u) | (wide != 0);
    const uint32_t tables = words * 2u + (wide ? dofs : 0u);

    uint64_t h = mix(((uint64_t)dofs << 32) | poses, widths), w[8];
    memcpy(w, ls + data, sizeof w);
    for (int i = 0; i < 8; i++) h = mix(h, w[i]);
    memcpy(w, ls + scale, words < sizeof w ? 4 : sizeof w);
    for (uint32_t i = 0; i < (words < sizeof w ? 0u : 8u); i++) h = mix(h, w[i]);

    const uint32_t si = (uint32_t)(h >> 40) % SETS;
    if (__atomic_exchange_n(&s_set[si].held, 1, __ATOMIC_ACQUIRE)) { count(&s_busy); return 0; }
    for (int k = 0; k < WAYS; k++) {
        anim_block* const b = &s_set[si].way[k];
        if (!b->mem || b->hash != h || b->dofs != dofs || b->poses != poses || b->widths != widths) continue;
        if (b->data > SPU_LS_SIZE - data) continue;
        const uint8_t* const m = b->mem;
        if (memcmp(m, ls + scale, words) || memcmp(m + words, ls + offs, words) ||
            (wide && memcmp(m + 2u * words, ls + wide, dofs)) || memcmp(m + tables, ls + data, b->data))
            continue;
        const uint8_t* const got = m + tables + b->data;
        int bad = 0;
        if (mode == 2) {
            run_lifted(ctx, 0x8F60u, &t_lifted);
            bad = memcmp(got, ls + dst, out) != 0;
        } else {
            memcpy(ls + dst, got, out);
        }
        b->used = __atomic_load_n(&s_tick, __ATOMIC_RELAXED);
        __atomic_store_n(&s_set[si].held, 0, __ATOMIC_RELEASE);
        count(&s_hit);
        if (mode == 2) {
            __atomic_add_fetch(&s_checked, 1, __ATOMIC_RELAXED);
            if (bad && __atomic_add_fetch(&s_bad, 1, __ATOMIC_RELAXED) <= 8)
                fprintf(stderr, "[spu-anim] WRONG: %u degrees, %u poses, widths %08X, %u bytes\n", dofs, poses, widths,
                        b->data);
        }
        return 1;
    }
    __atomic_store_n(&s_set[si].held, 0, __ATOMIC_RELEASE);

    /* Not there: the lifted code decodes it (the inputs are read before anything is written over them), then kept. */
    count(&s_miss);
    t_consumed = 0;
    run_lifted(ctx, 0x8F60u, &t_lifted);
    const uint32_t nd = t_consumed;
    if (nd > SPU_LS_SIZE - data) return 1;
    /* An output over its inputs would have changed them: none is, but a block kept must be what it says. */
    const uint32_t in[4][2] = { { scale, words }, { offs, words }, { wide, wide ? dofs : 0u }, { data, nd } };
    for (int k = 0; k < 4; k++)
        if (in[k][1] && in[k][0] < dst + out && dst < in[k][0] + in[k][1]) return 1;
    const uint32_t need = tables + nd + out;
    if (__atomic_exchange_n(&s_set[si].held, 1, __ATOMIC_ACQUIRE)) return 1;
    anim_block* b = &s_set[si].way[0];
    for (int k = 0; k < WAYS; k++) {
        anim_block* const c = &s_set[si].way[k];
        if (!c->mem) { b = c; break; }
        if ((int32_t)(c->used - b->used) < 0) b = c;
    }
    if (b->mem) __atomic_add_fetch(&s_evict, 1, __ATOMIC_RELAXED);
    if (b->cap < need) {
        const uint32_t cap = (need + 1023u) & ~1023u;
        const long long more = (long long)cap - b->cap;
        uint8_t* m = NULL;
        if (__atomic_load_n(&s_bytes, __ATOMIC_RELAXED) + more <= anim_limit()) m = (uint8_t*)malloc(cap);
        if (!m) {
            __atomic_store_n(&s_set[si].held, 0, __ATOMIC_RELEASE);
            __atomic_add_fetch(&s_full, 1, __ATOMIC_RELAXED);
            return 1;
        }
        free(b->mem);
        b->mem = m;
        b->cap = cap;
        __atomic_add_fetch(&s_bytes, more, __ATOMIC_RELAXED);
    }
    b->dofs = dofs; b->poses = poses; b->widths = widths; b->data = nd; b->out = out; b->tables = tables; b->hash = h;
    b->used = __atomic_load_n(&s_tick, __ATOMIC_RELAXED);
    memcpy(b->mem, ls + scale, words);
    memcpy(b->mem + words, ls + offs, words);
    if (wide) memcpy(b->mem + 2u * words, ls + wide, dofs);
    memcpy(b->mem + tables, ls + data, nd);
    memcpy(b->mem + tables + nd, ls + dst, out);
    __atomic_store_n(&s_set[si].held, 0, __ATOMIC_RELEASE);
    return 1;
}

/* ---- 0x89C0 ---- */

static inline uint32_t be32(const uint8_t* p) { uint32_t w; memcpy(&w, p, 4); return SPU_BSWAP32(w); }
static inline u128 word1(uint32_t w) { u128 v; memset(&v, 0, sizeof v); v._u32[0] = w; return v; }

/* The rotation's fourth value from the other three, as the image computes it. */
static uint32_t quat_w(uint32_t x, uint32_t y, uint32_t z, uint32_t sign)
{
    const u128 one = word1(0x3F800000u), vx = word1(x), vy = word1(y), vz = word1(z);
    const u128 t = spu_fma(vz, vz, spu_fma(vx, vx, spu_fm(vy, vy)));
    const u128 d = spu_fs(one, spu_selb(t, one, spu_fcgt(t, one)));
    const u128 e = spu_fi(d, spu_frsqest(d));
    const u128 r = spu_fm(e, d);
    const u128 c = spu_fnms(e, r, word1(0x3F800001u));
    return spu_fma(c, spu_fm(r, word1(0x3F000000u)), r)._u32[0] ^ sign;
}

/* r3 = the tracks: how many transforms and floats, the masks' and the static values' addresses; r4 = the sampled values;
 * r5 = the transforms, 48 bytes each; r6 = the floats. */
static int anim_place(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t rec = ctx->gpr[3]._u32[0], out = ctx->gpr[5]._u32[0], fout = ctx->gpr[6]._u32[0];
    uint32_t dyn = ctx->gpr[4]._u32[0];
    if ((rec & 3u) || rec > SPU_LS_SIZE - 16u) return 0;
    const uint32_t n = be32(ls + rec), nf = be32(ls + rec + 4), mask = be32(ls + rec + 8);
    uint32_t fix = be32(ls + rec + 12);
    if (n > 4096u || nf > 4096u) return 0;
    const uint32_t most = 40u * n + 4u * nf;   /* the most either stream gives */
    if ((dyn & 3u) || (fix & 3u) || (mask & 1u) || (n && (out & 15u)) || (nf && (fout & 3u)) ||
        dyn > SPU_LS_SIZE - most || fix > SPU_LS_SIZE - most || mask > SPU_LS_SIZE - 2u * (n + nf) ||
        (n && out > SPU_LS_SIZE - 48u * n) || (nf && fout > SPU_LS_SIZE - 4u * nf))
        return 0;
    const uint8_t *const m = ls + mask, *d = ls + dyn, *f = ls + fix;
    uint8_t* o = ls + out;
#define NEXT(at, bit) do { const uint8_t** const s_ = (g & (bit)) ? &d : &f; uint32_t w_; memcpy(&w_, *s_, 4); \
                           *s_ += 4; memcpy(o + (at), &w_, 4); } while (0)
    for (uint32_t i = 0; i < n; i++, o += 48) {
        const uint32_t v = ((uint32_t)m[2u * i] << 8) | m[2u * i + 1u], g = v >> 6;
        if ((v & 3u) == 2u) {
            memset(o, 0, 16);
        } else {
            NEXT(0, 4u); NEXT(4, 2u); NEXT(8, 1u);
        }
        if (((v >> 2) & 3u) == 2u) {
            memcpy(o + 16, ls + 0xD7D0u, 16);
        } else {
            NEXT(16, 64u); NEXT(20, 32u); NEXT(24, 16u); NEXT(28, 8u);
            const uint32_t w = be32(o + 28);
            if ((w & 0x7FFFFFFFu) == 0x40000000u) {
                const uint32_t q = SPU_BSWAP32(quat_w(be32(o + 16), be32(o + 20), be32(o + 24), w & 0x80000000u));
                memcpy(o + 28, &q, 4);
            }
        }
        if (((v >> 4) & 3u) == 2u) {
            static const uint8_t ones[16] = { 0x3F, 0x80, 0, 0, 0x3F, 0x80, 0, 0, 0x3F, 0x80, 0, 0, 0x3F, 0x80, 0, 0 };
            memcpy(o + 32, ones, 16);
        } else {
            NEXT(32, 512u); NEXT(36, 256u); NEXT(40, 128u);
        }
    }
#undef NEXT
    uint8_t* q = ls + fout;
    for (uint32_t j = 0; j < nf; j++, q += 4) {   /* (the floats' masks the other way round: 0 is a sampled one) */
        const uint8_t** const s = (m[2u * (n + j)] | m[2u * (n + j) + 1u]) ? &f : &d;
        uint32_t w;
        memcpy(&w, *s, 4);
        *s += 4;
        memcpy(q, &w, 4);
    }
    return 1;
}

int spu_hook_anim_place(spu_context* ctx)
{
    static int mode = 1;
    static _Thread_local int inside;
    static _Thread_local uint8_t *was, *nat;
    static unsigned long long checked, bad, refused;
    PS3_KNOB(mode, ps3_env_int("SPU_NATIVE_ANIM", 1));
    if (!mode || inside) return 0;
    if (mode != 2) return anim_place(ctx);
    if (!was && !(was = (uint8_t*)malloc(2u * SPU_LS_SIZE))) return 0;
    nat = was + SPU_LS_SIZE;
    uint8_t* const ls = ctx->ls;
    memcpy(was, ls, SPU_LS_SIZE);
    if (!anim_place(ctx)) { __atomic_add_fetch(&refused, 1, __ATOMIC_RELAXED); return 0; }
    memcpy(nat, ls, SPU_LS_SIZE);
    memcpy(ls, was, SPU_LS_SIZE);
    run_lifted(ctx, 0x89C0u, &inside);
    const unsigned long long c = __atomic_add_fetch(&checked, 1, __ATOMIC_RELAXED);
    if (memcmp(nat, ls, SPU_LS_SIZE)) {
        uint32_t i = 0;
        while (nat[i] == ls[i]) i++;
        if (__atomic_add_fetch(&bad, 1, __ATOMIC_RELAXED) <= 8)
            fprintf(stderr, "[spu-anim] 89C0 WRONG at 0x%X: native %08X, lifted %08X\n", i, be32(nat + (i & ~3u)),
                    be32(ls + (i & ~3u)));
    }
    if ((c & (c - 1)) == 0)
        fprintf(stderr, "[spu-anim] 89C0: %llu checked, %llu wrong, %llu left lifted\n", c, bad, refused);
    return 1;
}

/* The poses: 48 bytes a bone, position, rotation, scale. */
static inline u128 an_lq(const uint8_t* p)
{
    u128 v;
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
    const uint8x16_t b = vrev32q_u8(vld1q_u8(p));
    memcpy(&v, &b, 16);
#else
    memcpy(&v, p, 16);
    for (int i = 0; i < 4; i++) v._u32[i] = SPU_BSWAP32(v._u32[i]);
#endif
    return v;
}
static inline void an_stq(uint8_t* p, u128 v)
{
#if defined(__aarch64__) && defined(PS3_SSE2NEON)
    uint8x16_t b;
    memcpy(&b, &v, 16);
    vst1q_u8(p, vrev32q_u8(b));
#else
    for (int i = 0; i < 4; i++) v._u32[i] = SPU_BSWAP32(v._u32[i]);
    memcpy(p, &v, 16);
#endif
}
static inline void an_stw(uint8_t* p, uint32_t w) { w = SPU_BSWAP32(w); memcpy(p, &w, 4); }
/* (x + z) + (y + w), in the first word */
static inline u128 an_sum(u128 v)
{
    v = spu_fa(v, spu_rotqbyi(v, 8));
    return spu_fa(v, spu_rotqbyi(v, 4));
}

/* 0x5770: r3 what to add (the pose, its last bone, the bones there are, the weight, a byte of weight a bone or none,
 * the bone each one goes to or none), r4 the pose being made, r5 a sum of weights a bone, or none. A rotation is added
 * on the side of the sphere the sum is on. */
static int anim_add(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t a = ctx->gpr[3]._u32[0], to = ctx->gpr[4]._u32[0], sums = ctx->gpr[5]._u32[0];
    if ((a & 3u) || a >= SPU_LS_SIZE - 24u) return 0;
    const uint32_t from = be32(ls + a), bytes = be32(ls + a + 16), map = be32(ls + a + 20);
    const int32_t last = (int32_t)be32(ls + a + 4), bones = (int32_t)be32(ls + a + 8);
    const u128 weight = spu_v(be32(ls + a + 12)), k255 = spu_v(0x3B808080u), zero = spu_v(0);
    if (last < 0) return 1;
    const uint32_t n = (uint32_t)last + 1u, end = map ? (uint32_t)(bones > 0 ? bones : 0) : n;
    if (((from | to) & 15u) || (sums & 3u) || (map & 1u) || n > 1024u || end > 1024u || from + 48u * n > SPU_LS_SIZE ||
        to + 48u * end > SPU_LS_SIZE || sums + 4u * end > SPU_LS_SIZE || bytes + n > SPU_LS_SIZE || map + 2u * n > SPU_LS_SIZE)
        return 0;
    const int keep = map || sums;   /* (with a map the title adds to the sums whatever r5 is) */
    for (uint32_t i = 0; i < n; i++) {
        uint32_t b = i;
        if (map) {
            const int16_t h = (int16_t)((uint32_t)ls[map + 2u * i] << 8 | ls[map + 2u * i + 1u]);
            if (h < 0 || h >= bones) continue;
            b = (uint32_t)h;
        }
        u128 w = weight;
        if (bytes) w = spu_fm(spu_fm(spu_cuflt(spu_v(ls[bytes + i]), 155), k255), weight);
        const uint8_t* const s = ls + from + 48u * i;
        uint8_t* const d = ls + to + 48u * b;
        an_stq(d, spu_fma(an_lq(s), w, an_lq(d)));
        const u128 q = an_lq(s + 16), r = an_lq(d + 16);
        an_stq(d + 32, spu_fma(an_lq(s + 32), w, an_lq(d + 32)));
        const u128 other = spu_fcgt(zero, an_sum(spu_fm(r, q)));
        an_stq(d + 16, spu_fma(q, other._u32[0] ? spu_fs(zero, w) : w, r));
        if (keep) an_stw(ls + sums + 4u * b, spu_fa(spu_v(be32(ls + sums + 4u * b)), w)._u32[0]);
    }
    return 1;
}

/* 1 / the root of each word of x, as the title makes it. */
static inline u128 an_rsqrt(u128 x, u128 one, u128 half)
{
    const u128 e = spu_fi(x, spu_frsqest(x));
    return spu_fma(spu_fnms(x, spu_fm(e, e), one), spu_fm(e, half), e);
}
/* 0x9B28: r3 a pose, r4 a sum of weights a bone, r5 the bones: position and scale over the sum, the rotation made a unit
 * one. The rotations go four at a time; of the last ones, one of no length stays 0. */
static int anim_unit(spu_context* ctx)
{
    uint8_t* const ls = ctx->ls;
    const uint32_t pose = ctx->gpr[3]._u32[0], sums = ctx->gpr[4]._u32[0], n = ctx->gpr[5]._u32[0];
    if (!n) return 1;
    if ((pose & 15u) || (sums & 3u) || n > 1024u || pose + 48u * n > SPU_LS_SIZE || sums + 4u * n > SPU_LS_SIZE ||
        (sums < pose + 48u * n && pose < sums + 4u * n)) return 0;
    const u128 one = an_lq(ls + 0xD7C0u), half = an_lq(ls + 0xD7E0u), zero = spu_v(0), k1 = spu_v(0x3F800000u);
    for (uint32_t i = 0; i < n; i += 4) {
        const uint32_t m = n - i < 4u ? n - i : 4u;
        u128 s = k1;
        for (uint32_t k = 0; k < m; k++) s._u32[k] = be32(ls + sums + 4u * (i + k));
        const u128 e = spu_fi(s, spu_frest(s));
        const u128 inv = spu_fma(spu_fma(spu_fnms(e, s, one), e, e), k1, zero);
        uint8_t* const p = ls + pose + 48u * i;
        u128 q[4], len = k1;
        for (uint32_t k = 0; k < m; k++) {
            const u128 by = spu_v(inv._u32[k]);
            an_stq(p + 48u * k, spu_fm(an_lq(p + 48u * k), by));
            an_stq(p + 48u * k + 32u, spu_fm(an_lq(p + 48u * k + 32u), by));
            q[k] = an_lq(p + 48u * k + 16u);
            len._u32[k] = an_sum(spu_fm(q[k], q[k]))._u32[0];
        }
        const u128 r = an_rsqrt(len, one, half);
        for (uint32_t k = 0; k < m; k++)
            an_stq(p + 48u * k + 16u, spu_fm(q[k], spu_v(m < 4u && !len._u32[k] ? 0u : r._u32[k])));
    }
    return 1;
}

/* As spu_hook_anim_place, the stack the call gave back left out of the comparison. */
typedef struct { unsigned long long checked, bad, refused; } anim_counts;
static int anim_checked(spu_context* ctx, int (*fn)(spu_context*), uint32_t entry, anim_counts* n, int* inside)
{
    static _Thread_local uint8_t *was, *nat;
    if (!was && !(was = (uint8_t*)malloc(2u * SPU_LS_SIZE))) return 0;
    nat = was + SPU_LS_SIZE;
    uint8_t* const ls = ctx->ls;
    const uint32_t sp = ctx->gpr[1]._u32[0] & SPU_LS_MASK & ~15u, lo = sp >= 0x1000u ? sp - 0x1000u : 0u;
    memcpy(was, ls, SPU_LS_SIZE);
    if (!fn(ctx)) { __atomic_add_fetch(&n->refused, 1, __ATOMIC_RELAXED); return 0; }
    memcpy(nat, ls, SPU_LS_SIZE);
    memcpy(ls, was, SPU_LS_SIZE);
    run_lifted(ctx, entry, inside);
    const unsigned long long c = __atomic_add_fetch(&n->checked, 1, __ATOMIC_RELAXED);
    if (memcmp(nat, ls, lo) || memcmp(nat + sp, ls + sp, SPU_LS_SIZE - sp)) {
        uint32_t i = 0;
        while (nat[i] == ls[i] || (i >= lo && i < sp)) i++;
        if (__atomic_add_fetch(&n->bad, 1, __ATOMIC_RELAXED) <= 8)
            fprintf(stderr, "[spu-anim] %X WRONG at 0x%X: native %08X, lifted %08X, before %08X\n", entry, i,
                    be32(nat + (i & ~3u)), be32(ls + (i & ~3u)), be32(was + (i & ~3u)));
    }
    if ((c & (c - 1)) == 0)
        fprintf(stderr, "[spu-anim] %X: %llu checked, %llu wrong, %llu left lifted\n", entry, c, n->bad, n->refused);
    return 1;
}
/* (Written out, not made by a macro: see spu_fx_hook.c.) */
static int native_anim_mode(void)
{
    static int mode = 1;
    PS3_KNOB(mode, ps3_env_int("SPU_NATIVE_ANIM", 1));
    return mode;
}
int spu_hook_anim_add(spu_context* ctx)
{
    static _Thread_local int inside;
    static anim_counts n;
    const int mode = native_anim_mode();
    if (!mode || inside) return 0;
    return mode == 2 ? anim_checked(ctx, anim_add, 0x5770u, &n, &inside) : anim_add(ctx);
}
int spu_hook_anim_unit(spu_context* ctx)
{
    static _Thread_local int inside;
    static anim_counts n;
    const int mode = native_anim_mode();
    if (!mode || inside) return 0;
    return mode == 2 ? anim_checked(ctx, anim_unit, 0x9B28u, &n, &inside) : anim_unit(ctx);
}

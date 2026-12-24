/*
 * ps3recomp - SPU_OPS_CHECK=1 (diagnostic): the SPU operations of spu_helpers.h
 * that have a form of their own on arm64, compared bit for bit with the loops
 * they replace, on the machine itself: every one of the 2^32 inputs for those
 * of one operand, random and edge operands for the others. A thread an
 * operation; "[spu-ops]" lines, each with its count of differences (0). SPU_OPS_CHECK=<n>, n > 1: the operation n - 2
 * of the list alone (15: the doubles).
 * spu_ops_check_start is called once by the port at boot.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"

void spu_ops_check_start(void);

#if defined(__aarch64__)
typedef u128 (*op1)(u128);
#define ONE(name, new_, ref_) static u128 name##_n(u128 a) { return new_; } static u128 name##_r(u128 a) { return ref_; }
ONE(frest,   spu_frest(a),       spu_frest_ref(a))
ONE(frsqest, spu_frsqest(a),     spu_frsqest_ref(a))
ONE(cfltu,   spu_cfltu(a, 173),  spu_cfltu_ref(a, 173))
ONE(cfltu8,  spu_cfltu(a, 165),  spu_cfltu_ref(a, 165))
ONE(cuflt,   spu_cuflt(a, 155),  spu_cuflt_ref(a, 155))
ONE(csflt,   spu_csflt(a, 155),  spu_csflt_ref(a, 155))
ONE(csflt14, spu_csflt(a, 141),  spu_csflt_ref(a, 141))

/* The product and the sum in one rounding, each operand clamped, as the arm64 forms have it. */
static u128 fma1(u128 a, u128 b, u128 c, int neg_b, int neg_c)
{
    u128 r;
    for (int i = 0; i < 4; i++) {
        const float x = spu_clamp_smax(a._f32[i]), y = spu_clamp_smax(b._f32[i]);
        r._f32[i] = fmaf(x, neg_b ? -y : y, neg_c ? -c._f32[i] : c._f32[i]);
    }
    return r;
}

static uint64_t rnd(uint64_t* s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }
static uint32_t word(uint64_t* s)
{
    static const uint32_t edge[16] = { 0, 0x80000000u, 0x7F800000u, 0xFF800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 1, 0x80000001u,
                                       0x007FFFFFu, 0x00800000u, 0x3F800000u, 0xBF800000u, 0x7FC00000u, 0x7FFFFFFFu, 0xFFFFFFFFu, 0x7E800000u };
    const uint64_t v = rnd(s);
    if (!(v & 7)) return edge[v >> 8 & 15];
    if ((v & 7) < 4) return (uint32_t)(v >> 32 & 0x80FFFFFFu) | (0x3A000000u + ((uint32_t)(v >> 8 & 0xF) << 24));   /* of near sizes */
    return (uint32_t)(v >> 32);
}
static u128 quad(uint64_t* s) { u128 r; for (int i = 0; i < 4; i++) r._u32[i] = word(s); return r; }
static int is_nan(uint32_t u) { return (u & 0x7FFFFFFFu) > 0x7F800000u; }

typedef struct { const char* name; op1 n, r; int two; } job;
static const job jobs[] = {
    { "frest", frest_n, frest_r, 0 }, { "frsqest", frsqest_n, frsqest_r, 0 }, { "cfltu 173", cfltu_n, cfltu_r, 0 },
    { "cfltu 165", cfltu8_n, cfltu8_r, 0 }, { "cuflt 155", cuflt_n, cuflt_r, 0 }, { "csflt 155", csflt_n, csflt_r, 0 },
    { "csflt 141", csflt14_n, csflt14_r, 0 }, { "fi", NULL, NULL, 1 }, { "fs", NULL, NULL, 2 }, { "fms", NULL, NULL, 3 },
    { "fnms", NULL, NULL, 4 }, { "mpyh", NULL, NULL, 5 }, { "shifts, masks", NULL, NULL, 6 },
    { "doubles", NULL, NULL, 7 },
};

/* rotqby and rotqbybi by their meaning: byte i of the quadword, counted from its top, is byte i + count of a's. */
static u128 rot_bytes(u128 a, unsigned count)
{
    u128 r;
    for (unsigned i = 0; i < 16; i++) r._u8[i ^ 3] = a._u8[(i + count & 15) ^ 3];
    return r;
}

/* The operations with no rounding, all on the same operands: the number of the first that differs, 0 for none. */
#define SAME(k, new_, ref_) do { x = (new_); y = (ref_); if (memcmp(&x, &y, 16)) { *px = x; *py = y; return (k); } } while (0)
static int shifts(u128 a, u128 b, int i7, u128* px, u128* py)
{
    u128 x, y;
    SAME(1, spu_shl(a, b), spu_shl_ref(a, b));           SAME(2, spu_shlh(a, b), spu_shlh_ref(a, b));
    SAME(3, spu_rot(a, b), spu_rot_ref(a, b));           SAME(4, spu_rotm(a, b), spu_rotm_ref(a, b));
    SAME(5, spu_rotma(a, b), spu_rotma_ref(a, b));       SAME(6, spu_rothm(a, b), spu_rothm_ref(a, b));
    SAME(7, spu_rothma(a, b), spu_rothma_ref(a, b));     SAME(8, spu_shlqbi(a, b), spu_shlqbi_ref(a, b));
    SAME(9, spu_rotqbi(a, b), spu_rotqbi_ref(a, b));     SAME(10, spu_rotqmbi(a, b), spu_rotqmbi_ref(a, b));
    SAME(11, spu_shlqbii(a, i7), spu_shlqbii_ref(a, i7)); SAME(12, spu_rotqbii(a, i7), spu_rotqbii_ref(a, i7));
    SAME(13, spu_rotqmbii(a, i7), spu_rotqmbii_ref(a, i7)); SAME(14, spu_gb(a), spu_gb_ref(a));
    SAME(15, spu_fsm(a), spu_fsm_ref(a));                SAME(16, spu_orx(a), spu_orx_ref(a));
    SAME(17, spu_mpyhh(a, b), spu_mpyhh_ref(a, b));      SAME(18, spu_mpyhhu(a, b), spu_mpyhhu_ref(a, b));
    SAME(19, spu_cntb(a), spu_cntb_ref(a));              SAME(20, spu_rotqby(a, b), rot_bytes(a, b._u32[0]));
    SAME(21, spu_rotqbybi(a, b), rot_bytes(a, b._u32[0] >> 3));
    /* by counts the compiler sees, as the lifted code has them: its immediate shifts */
    SAME(22, spu_shlqbii(a, 3), spu_shlqbii_ref(a, 3));  SAME(23, spu_rotqbii(a, 5), spu_rotqbii_ref(a, 5));
    SAME(24, spu_rotqmbii(a, -1), spu_rotqmbii_ref(a, -1)); SAME(25, spu_rotqmbii(a, -7), spu_rotqmbii_ref(a, -7));
    return 0;
}

/* Two doubles (each its high word first): any bits, values of near sizes, singles made doubles, and the limits. */
static u128 pair(uint64_t* s)
{
    static const uint64_t edge[8] = { 0, 0x8000000000000000ull, 0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FEFFFFFFFFFFFFFull,
                                      0x0010000000000000ull, 1, 0x7FF8000000000000ull };
    u128 r;
    for (int i = 0; i < 2; i++) {
        const uint64_t v = rnd(s), w = rnd(s);
        uint64_t d = w;
        if (!(v & 15)) d = edge[v >> 8 & 7];
        else if ((v & 15) < 6) d = (w & 0x800FFFFFFFFFFFFFull) | (uint64_t)(0x3F0u + (v >> 8 & 0x1F)) << 52;
        else if ((v & 15) < 10) { float f; double x; const uint32_t u = word(s); memcpy(&f, &u, 4); x = f; memcpy(&d, &x, 8); }
        else if ((v & 15) < 13) d = (w & 0x800FFFFFFFFFFFFFull) | (uint64_t)(0x360u + (v >> 8 & 0x1FF)) << 52;   /* past a single's limits */
        r._u32[2 * i] = (uint32_t)(d >> 32); r._u32[2 * i + 1] = (uint32_t)d;
    }
    return r;
}
static int same_pair(u128 x, u128 y, int single, unsigned long long* nans)
{
    for (int i = 0; i < 2; i++) {
        if (x._u32[2 * i] == y._u32[2 * i] && x._u32[2 * i + 1] == y._u32[2 * i + 1]) continue;
        const uint64_t p = (uint64_t)x._u32[2 * i] << 32 | x._u32[2 * i + 1], q = (uint64_t)y._u32[2 * i] << 32 | y._u32[2 * i + 1];
        const int nan = single ? is_nan(x._u32[2 * i]) && is_nan(y._u32[2 * i]) && x._u32[2 * i + 1] == y._u32[2 * i + 1]
                               : (p << 1) > 0xFFE0000000000000ull && (q << 1) > 0xFFE0000000000000ull;
        if (!nan) return 0;
        ++*nans;                        /* (which NaN) */
    }
    return 1;
}
static int doubles(u128 a, u128 b, u128 f, u128* x, u128* y, unsigned long long* nans)
{
#define PAIR(k, new_, ref_, single) do { *x = (new_); *y = (ref_); if (!same_pair(*x, *y, single, nans)) return k; } while (0)
    PAIR(1, spu_dfa(a, b), spu_dfa_ref(a, b), 0);
    PAIR(2, spu_dfs(a, b), spu_dfs_ref(a, b), 0);
    PAIR(3, spu_dfm(a, b), spu_dfm_ref(a, b), 0);
    PAIR(4, spu_fesd(f), spu_fesd_ref(f), 0);
    PAIR(5, spu_frds(a), spu_frds_ref(a), 1);
    *x = spu_dfceq(a, b); *y = spu_dfceq_ref(a, b); if (memcmp(x, y, 16)) return 6;
    *x = spu_dfceq(a, a); *y = spu_dfceq_ref(a, a); if (memcmp(x, y, 16)) return 7;
#undef PAIR
    return 0;
}

static void* run(void* arg)
{
    const job* j = (const job*)arg;
    unsigned long long n = 0, bad = 0, nans = 0;
    uint64_t s = 88172645463325252ull + (uint64_t)j->two * 7919u;
    const unsigned long long count = j->two >= 6 ? 1ull << 25 : j->two ? 1ull << 27 : 1ull << 30;
    for (unsigned long long k = 0; k < count; k++, n += 4) {
        u128 a, b, c, x, y;
        if (!j->two) {
            for (int i = 0; i < 4; i++) a._u32[i] = (uint32_t)(k * 4 + (unsigned)i);
            x = j->n(a); y = j->r(a);
            b = c = a;
        } else {
            if (j->two == 7) {
                a = pair(&s); b = pair(&s); c = quad(&s);
                const int which = doubles(a, b, c, &x, &y, &nans);
                if (which && bad++ < 8)
                    fprintf(stderr, "[spu-ops] double %d: %08X %08X and %08X %08X (%08X %08X) gives %08X %08X %08X %08X, the loop %08X %08X %08X %08X\n",
                            which, a._u32[0], a._u32[1], b._u32[0], b._u32[1], c._u32[0], c._u32[2], x._u32[0], x._u32[1], x._u32[2], x._u32[3],
                            y._u32[0], y._u32[1], y._u32[2], y._u32[3]);
                continue;
            }
            a = quad(&s); b = quad(&s); c = quad(&s);
            if (j->two == 6) {
                if (k & 1) for (int i = 0; i < 4; i++) b._u32[i] &= 0x007F007Fu;   /* counts near the lanes' widths */
                const int which = shifts(a, b, (int)(k >> 1 & 127), &x, &y);
                if (which && bad++ < 8)
                    fprintf(stderr, "[spu-ops] shift %d: %08X %08X %08X %08X by %08X %08X (%d) gives %08X %08X %08X %08X, the loop %08X %08X %08X %08X\n",
                            which, a._u32[0], a._u32[1], a._u32[2], a._u32[3], b._u32[0], b._u32[1], (int)(k >> 1 & 127),
                            x._u32[0], x._u32[1], x._u32[2], x._u32[3], y._u32[0], y._u32[1], y._u32[2], y._u32[3]);
                continue;
            }
            switch (j->two) {
            case 1:
                if (k & 1) b = k & 2 ? spu_frest_ref(a) : spu_frsqest_ref(a);   /* as the title has it: the estimate of a */
                x = spu_fi(a, b); y = spu_fi_ref(a, b); break;
            case 2:  x = spu_fs(a, b); y = spu_fs_ref(a, b); break;
            case 3:  x = spu_fms(a, b, c); y = fma1(a, b, c, 0, 1); break;
            case 4:  x = spu_fnms(a, b, c); y = fma1(a, b, c, 1, 0); break;
            default: x = spu_mpyh(a, b); y = spu_mpyh_ref(a, b); break;
            }
        }
        if (!memcmp(&x, &y, 16)) continue;
        for (int i = 0; i < 4; i++) {
            if (x._u32[i] == y._u32[i]) continue;
            if (j->two >= 2 && j->two <= 4 && is_nan(x._u32[i]) && is_nan(y._u32[i])) { nans++; continue; }   /* (which NaN) */
            if (bad++ < 4)
                fprintf(stderr, "[spu-ops] %s: %08X %08X %08X gives %08X, the loop %08X\n", j->name,
                        a._u32[i], b._u32[i], c._u32[i], x._u32[i], y._u32[i]);
        }
    }
    fprintf(stderr, "[spu-ops] %s: %llu inputs, %llu differ, %llu another NaN\n", j->name, n, bad, nans);
    return NULL;
}

void spu_ops_check_start(void)
{
    const int which = ps3_env_int("SPU_OPS_CHECK", 0);
    if (!which) return;
    fprintf(stderr, "[spu-ops] checking %d operations\n", (int)(sizeof jobs / sizeof *jobs));
    for (unsigned i = 0; i < sizeof jobs / sizeof *jobs; i++) {
        pthread_t t;
        if (which > 1 && (int)i != which - 2) continue;
        if (!pthread_create(&t, NULL, run, (void*)&jobs[i])) pthread_detach(t);
        else fprintf(stderr, "[spu-ops] %s: no thread\n", jobs[i].name);
    }
}
#else
void spu_ops_check_start(void) {}
#endif

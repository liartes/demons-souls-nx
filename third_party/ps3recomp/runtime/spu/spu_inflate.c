/*
 * ps3recomp - raw DEFLATE decoder (RFC 1951)
 *
 * See spu_inflate.h. Canonical Huffman codes decoded through a lookup table
 * whose entries hold what the symbol means (a byte, or a length or distance
 * with its extra bits), with a bit-at-a-time walk for the longer codes; a
 * 64-bit bit buffer refilled eight bytes at a time. Away from the ends of the
 * two buffers a turn of the loop takes up to three bytes, or a length and its
 * distance, on one refill, and copies eight bytes at a time. Nothing here
 * allocates or keeps state between calls, so any number of SPU threads can be
 * in it at once.
 */

#include <string.h>
#include "spu_inflate.h"

#define LIT_BITS  11      /* the tables: bytes and lengths, distances, the code lengths' own code */
#define DIST_BITS 9
#define LEN_BITS  7
#define MAX_BITS  15

/* What a code says, 32 bits: its length (bits 0-3; 0 in the table: a longer
 * code, or none), how many extra bits follow (4-7), what it is (8-9), and the
 * byte, the length or distance before its extra bits, or the symbol (16-31). */
enum { E_BASE = 0, E_BYTE = 1u << 8, E_END = 2u << 8, E_BAD = 3u << 8, E_KIND = 3u << 8 };

typedef struct {
    uint32_t fast[1u << LIT_BITS];    /* (the first 1 << bits of them) */
    uint16_t count[MAX_BITS + 1];     /* codes of each length */
    uint16_t sym[288];                /* symbols by code length, then value */
} huff;

typedef struct {
    const uint8_t* in;
    const uint8_t* in_end;
    uint64_t bits;
    unsigned nbits;
    unsigned fake;    /* zero bits fed past the end of the input */
} bitin;

static void refill(bitin* s)
{
    while (s->nbits <= 56) {
        if (s->in < s->in_end) s->bits |= (uint64_t)*s->in++ << s->nbits;
        else s->fake += 8;
        s->nbits += 8;
    }
}

static unsigned getbits(bitin* s, unsigned n)   /* n <= 32 */
{
    if (s->nbits < n) refill(s);
    const unsigned v = (unsigned)(s->bits & ((1ull << n) - 1));
    s->bits >>= n; s->nbits -= n;
    return v;
}

/* 0, or -1 for an over-subscribed set of lengths. An incomplete set is
 * accepted (a distance code with one symbol is one); a code it leaves out
 * decodes to an error. */
typedef enum { T_PLAIN, T_LITERAL, T_DISTANCE } table_kind;   /* T_PLAIN: the code lengths' own, the symbol as it is */
static uint32_t meaning(table_kind kind, unsigned sym);

static int build(huff* h, const uint8_t* len, unsigned n, table_kind kind)
{
    uint16_t offs[MAX_BITS + 2];
    memset(h->count, 0, sizeof h->count);
    for (unsigned i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    int left = 1;
    for (unsigned l = 1; l <= MAX_BITS; l++) {
        left = (left << 1) - h->count[l];
        if (left < 0) return -1;
    }
    offs[1] = 0;
    for (unsigned l = 1; l <= MAX_BITS; l++) offs[l + 1] = offs[l] + h->count[l];
    for (unsigned i = 0; i < n; i++)
        if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;

    /* The table: codes are sent most significant bit first, so a code's index is the code reversed. It is made for the
     * shortest codes, then doubled for each length more: what is in it is good for either value of the next bit, and a
     * place no code has taken yet stays 0. */
    const unsigned bits = kind == T_LITERAL ? LIT_BITS : kind == T_DISTANCE ? DIST_BITS : LEN_BITS;
    unsigned rev = 0, k = 0, size = 1;
    h->fast[0] = 0;
    for (unsigned l = 1; l <= bits; l++) {
        memcpy(h->fast + size, h->fast, size * sizeof h->fast[0]);
        size <<= 1;
        for (unsigned c = h->count[l]; c; c--, k++) {
            h->fast[rev] = meaning(kind, h->sym[k]) | l;
            unsigned bit = size >> 1;           /* the next code, reversed: a carry from the top bit down */
            while (rev & bit) { rev ^= bit; bit >>= 1; }
            rev |= bit;                         /* (after the last code, all ones, rev is 0 and nothing more is put) */
        }
    }
    return 0;
}

/* A code longer than the table's: its symbol, or -1. At least MAX_BITS bits in hand. */
static int walk(bitin* s, const huff* h)
{
    int code = 0, first = 0, index = 0;
    for (unsigned l = 1; l <= MAX_BITS; l++) {
        code |= (int)(s->bits & 1); s->bits >>= 1; s->nbits--;
        const int count = h->count[l];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count; first += count;
        first <<= 1; code <<= 1;
    }
    return -1;
}

/* The next code's entry, its bits taken (at least MAX_BITS in hand). */
static inline uint32_t entry(bitin* s, const huff* h, table_kind kind)
{
    const unsigned bits = kind == T_LITERAL ? LIT_BITS : kind == T_DISTANCE ? DIST_BITS : LEN_BITS;
    const uint32_t e = h->fast[s->bits & ((1u << bits) - 1)];
    if (__builtin_expect((e & 15) != 0, 1)) {
        s->bits >>= e & 15; s->nbits -= e & 15;
        return e;
    }
    const int sym = walk(s, h);
    return sym < 0 ? E_BAD : meaning(kind, (unsigned)sym);
}

static int decode(bitin* s, const huff* h)
{
    if (s->nbits < MAX_BITS) refill(s);
    const uint32_t e = entry(s, h, T_PLAIN);
    return (e & E_KIND) == E_BAD ? -1 : (int)(e >> 16);
}

static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const uint8_t len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const uint16_t dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
    8193, 12289, 16385, 24577 };
static const uint8_t dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static uint32_t meaning(table_kind kind, unsigned sym)
{
    if (kind == T_PLAIN) return (uint32_t)sym << 16;
    if (kind == T_DISTANCE)
        return sym < 30 ? (uint32_t)dist_base[sym] << 16 | (uint32_t)dist_extra[sym] << 4 : E_BAD;
    if (sym < 256) return (uint32_t)sym << 16 | E_BYTE;
    if (sym == 256) return E_END;
    return sym < 257 + 29 ? (uint32_t)len_base[sym - 257] << 16 | (uint32_t)len_extra[sym - 257] << 4 : E_BAD;
}

static inline uint32_t extra(bitin* s, uint32_t e)   /* the entry's value and its extra bits, which are in hand */
{
    const unsigned n = e >> 4 & 15;
    const uint32_t v = (e >> 16) + (uint32_t)(s->bits & ((1u << n) - 1));
    s->bits >>= n; s->nbits -= n;
    return v;
}

#define FAST_IN  8     /* bytes a refill of the fast loop reads */
#define FAST_OUT 280   /* bytes one turn may write: 3, or 258 and what an eight-byte copy runs over */

__attribute__((hot))
static int codes(bitin* in, const huff* lit, const huff* dist,
                 uint8_t* dst, uint32_t cap, uint32_t* pos)
{
    uint32_t o = *pos;
    bitin s = *in;      /* (a copy of its own: the compiler keeps it in registers, dst could be anything) */
    int r = 0;
    for (;;) {
        uint32_t e;
        while (s.in_end - s.in >= FAST_IN && cap - o >= FAST_OUT) {
            uint64_t w;
            memcpy(&w, s.in, 8);        /* (little-endian hosts, as the rest of the runtime) */
            s.bits |= w << s.nbits;
            s.in += (63 - s.nbits) >> 3;
            s.nbits |= 56;              /* 56 bits or more: three codes, or 15 + 5 and 15 + 13 */
            e = entry(&s, lit, T_LITERAL);
            if ((e & E_KIND) == E_BYTE) {
                dst[o++] = (uint8_t)(e >> 16);
                e = entry(&s, lit, T_LITERAL);
                if ((e & E_KIND) == E_BYTE) {
                    dst[o++] = (uint8_t)(e >> 16);
                    if (s.nbits < 15 + 5 + 15 + 13) {   /* (what is left may not do for a length and its distance) */
                        const uint32_t f = lit->fast[s.bits & ((1u << LIT_BITS) - 1)];
                        if ((f & 15) && (f & E_KIND) == E_BYTE) {
                            dst[o++] = (uint8_t)(f >> 16);
                            s.bits >>= f & 15; s.nbits -= f & 15;
                        }
                        continue;
                    }
                    e = entry(&s, lit, T_LITERAL);
                    if ((e & E_KIND) == E_BYTE) { dst[o++] = (uint8_t)(e >> 16); continue; }
                }
            }
            if ((e & E_KIND) != E_BASE) goto end_or_bad;
            if (s.nbits < 5 + 15 + 13) refill(&s);
            const uint32_t n = extra(&s, e);
            e = entry(&s, dist, T_DISTANCE);
            if ((e & E_KIND) != E_BASE) { r = -1; goto out; }
            const uint32_t d = extra(&s, e);
            if (d > o) { r = -1; goto out; }
            uint8_t* to = dst + o;
            const uint8_t* from = to - d;
            uint8_t* const end = to + n;
            o += n;
            if (d >= 8) {
                do { memcpy(to, from, 8); to += 8; from += 8; } while (to < end);
            } else if (d == 1) {
                memset(to, *from, n);
            } else {
                do { *to++ = *from++; } while (to < end);   /* overlapping run */
            }
        }
        /* Near an end of either buffer: a symbol at a time. */
        if (s.nbits < 48) refill(&s);
        e = entry(&s, lit, T_LITERAL);
        if ((e & E_KIND) == E_BYTE) {
            if (o >= cap) { r = -2; goto out; }
            dst[o++] = (uint8_t)(e >> 16);
            continue;
        }
        if ((e & E_KIND) != E_BASE) {
end_or_bad:
            if ((e & E_KIND) != E_END) r = -1;
            goto out;
        }
        {
            const uint32_t n = extra(&s, e);
            if (s.nbits < 15 + 13) refill(&s);
            e = entry(&s, dist, T_DISTANCE);
            if ((e & E_KIND) != E_BASE) { r = -1; goto out; }
            const uint32_t d = extra(&s, e);
            if (d > o) { r = -1; goto out; }
            if (n > cap - o) { r = -2; goto out; }
            for (uint32_t i = 0; i < n; i++) dst[o + i] = dst[o + i - d];
            o += n;
        }
    }
out:
    *in = s;
    *pos = o;
    return r;
}

static void fixed_tables(huff* lit, huff* dist)
{
    uint8_t l[288];
    unsigned i = 0;
    for (; i < 144; i++) l[i] = 8;
    for (; i < 256; i++) l[i] = 9;
    for (; i < 280; i++) l[i] = 7;
    for (; i < 288; i++) l[i] = 8;
    build(lit, l, 288, T_LITERAL);
    for (i = 0; i < 30; i++) l[i] = 5;
    build(dist, l, 30, T_DISTANCE);
}

static int dynamic_tables(bitin* s, huff* lit, huff* dist)
{
    static const uint8_t order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    uint8_t l[288 + 32];
    const unsigned nlen = getbits(s, 5) + 257;
    const unsigned ndist = getbits(s, 5) + 1;
    const unsigned ncode = getbits(s, 4) + 4;
    if (nlen > 286 || ndist > 30) return -1;
    memset(l, 0, 19);
    for (unsigned i = 0; i < ncode; i++) l[order[i]] = (uint8_t)getbits(s, 3);
    huff lc;
    if (build(&lc, l, 19, T_PLAIN)) return -1;
    for (unsigned i = 0; i < nlen + ndist;) {
        const int sym = decode(s, &lc);
        if (sym < 0) return -1;
        if (sym < 16) { l[i++] = (uint8_t)sym; continue; }
        uint8_t v = 0;
        unsigned rep;
        if (sym == 16) {
            if (i == 0) return -1;
            v = l[i - 1];
            rep = 3 + getbits(s, 2);
        } else if (sym == 17) rep = 3 + getbits(s, 3);
        else rep = 11 + getbits(s, 7);
        if (i + rep > nlen + ndist) return -1;
        while (rep--) l[i++] = v;
    }
    if (l[256] == 0) return -1;   /* no end-of-block code */
    if (build(lit, l, nlen, T_LITERAL) || build(dist, l + nlen, ndist, T_DISTANCE)) return -1;
    return 0;
}

int ps3_inflate_raw(uint8_t* dst, uint32_t dst_cap, const uint8_t* src,
                    uint32_t src_len, uint32_t* out_len)
{
    bitin s = { src, src + src_len, 0, 0, 0 };
    uint32_t o = 0;
    huff lit, dist;
    unsigned last;
    *out_len = 0;
    do {
        last = getbits(&s, 1);
        const unsigned type = getbits(&s, 2);
        if (type == 0) {
            getbits(&s, s.nbits & 7);   /* to a byte boundary */
            if (s.fake > s.nbits) return -1;
            s.in -= (s.nbits - s.fake) / 8;   /* hand the buffered bytes back */
            s.bits = 0; s.nbits = 0; s.fake = 0;
            if (s.in_end - s.in < 4) return -1;
            const unsigned n = s.in[0] | s.in[1] << 8;
            if ((n ^ (s.in[2] | s.in[3] << 8)) != 0xFFFF) return -1;
            s.in += 4;
            if ((uint32_t)(s.in_end - s.in) < n) return -1;
            if (n > dst_cap - o) return -2;
            memcpy(dst + o, s.in, n);
            s.in += n; o += n;
        } else if (type == 1 || type == 2) {
            if (type == 1) fixed_tables(&lit, &dist);
            else if (dynamic_tables(&s, &lit, &dist)) return -1;
            const int r = codes(&s, &lit, &dist, dst, dst_cap, &o);
            if (r) { *out_len = o; return r; }
        } else {
            return -1;
        }
        if (s.fake > s.nbits) return -1;   /* read past the end of the input */
    } while (!last);
    *out_len = o;
    return 0;
}

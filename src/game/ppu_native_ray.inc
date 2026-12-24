/* ppu_native_ray.inc (in ppu_native.cpp) -- a part of func_0123A228, Havok's cast of a segment through its three-axis
 * sweep (hk3AxisSweep), on ChrProxyThread: 0.35 ms an image at the Palace (k103), half of it here.
 *
 * Which boxes of the world hold the segment's start: a byte a box, bit `axis` flipped once for each of the box's ends met
 * when an axis' sorted ends are walked from the nearer side to the segment, and flipped or not by the end's kind (the low
 * bit of its value: 0 a start, 1 an end) for those inside its thickness. An end is 4 bytes, value then box. The lift did
 * ~15 instructions a flip, with the store's test and card; here the pages are asked once, before, and marked once, after.
 * tools/native_patch.py puts the call at loc_0123A46C; the lift goes on at loc_0123A85C, which sets anew every register
 * these loops leave (r26, the bytes, is only read). */
struct ray_chk { uint32_t bits, len, sp, at[6], calls, differ, room; uint8_t* want; };
static __thread ray_chk* t_ray;

static inline uint32_t ray_end(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }   /* value << 16 | box */
static inline void ray_flip4(uint8_t* b, const uint8_t* p, uint8_t bit)
{
    uint64_t u, v;
    memcpy(&u, p, 8); memcpy(&v, p + 8, 8);
    u = __builtin_bswap64(u); v = __builtin_bswap64(v);
    b[(uint16_t)(u >> 32)] ^= bit; b[(uint16_t)u] ^= bit;
    b[(uint16_t)(v >> 32)] ^= bit; b[(uint16_t)v] ^= bit;
}

/* axes: the three arrays of ends (address, count, 12 bytes each); bits: the bytes, n boxes of them zeroed by the caller;
 * sp: the lift's frame, the segment's box at +0x160 (its three low values) and +0xF0 (the high ones), the ends just
 * inside and just past it left at +0xA0 and +0xB8. 1: done. */
extern "C" int desnx_ray_axes(uint32_t axes, uint32_t bits, uint32_t n, uint32_t sp)
{
    static int on = -1;
    if (on < 0) on = nat_on(0x0123A228u);
    if (!on || (int32_t)n < 0 || n >= 1u << 20) return 0;
    const uint32_t len = (n >> 4) * 16u + 16u;
    for (uint32_t p = bits >> VM_CARD_SHIFT; p <= (bits + len - 1u) >> VM_CARD_SHIFT; p++) if (g_vm_pages.ask[p]) return 0;
    uint8_t* b = vm_base + bits;
    const int chk = nat_check();
    if (__builtin_expect(chk, 0)) {
        if (!t_ray && !(t_ray = (ray_chk*)calloc(1, sizeof(ray_chk)))) return 0;
        t_ray->len = 0;
        if (t_ray->room < len) {
            free(t_ray->want);
            t_ray->room = (t_ray->want = (uint8_t*)malloc(len)) ? len : 0u;
            if (!t_ray->room) return 0;
        }
        t_ray->bits = bits; t_ray->len = len; t_ray->sp = sp;
        b = (uint8_t*)memcpy(t_ray->want, b, len);
    }
    for (uint32_t i = 0; i < 3; i++) {
        const uint8_t* const e = vm_base + g32(axes + 12u * i);
        const uint32_t cnt = g32(axes + 12u * i + 4u), lo = g32(sp + 0x160u + 4u * i), hi = g32(sp + 0xF0u + 4u * i);
        /* an end's word against "value <= lo" and "value > hi": both are 16 bits */
        const uint32_t lo_w = lo << 16 | 0xFFFFu, hi_w = hi << 16 | 0xFFFFu;
        const uint8_t bit = (uint8_t)(1u << i);
        const uint8_t *p, *in, *past;
        uint32_t w;
        if (ray_end(e + (cnt * 2u & ~3u)) > lo_w) {      /* the middle end is past the box: from the first */
            const uint8_t* const stop = e + cnt * 4u - 16u;
            p = e + 4;
            while (p < stop && ray_end(p + 12) <= lo_w) { ray_flip4(b, p, bit); p += 16; }
            while ((w = ray_end(p)) <= lo_w) { b[(uint16_t)w] ^= bit; p += 4; }
            in = p;
            for (; w <= hi_w; w = ray_end(p += 4)) b[(uint16_t)w] ^= w >> 16 & 1u ? 0 : bit;
            past = p;
        } else {                                         /* from the last */
            const uint8_t* const stop = e + 16;
            p = e + (cnt - 2u) * 4u;
            while (p >= stop && ray_end(p - 12) > hi_w) { ray_flip4(b, p - 12, bit); p -= 16; }
            while ((w = ray_end(p)) > hi_w) { b[(uint16_t)w] ^= bit; p -= 4; }
            past = p + 4;
            for (; w > lo_w; w = ray_end(p -= 4)) b[(uint16_t)w] ^= w >> 16 & 1u ? bit : 0;
            in = p + 4;
        }
        const uint32_t at_in = (uint32_t)(in - vm_base), at_past = (uint32_t)(past - vm_base);
        if (__builtin_expect(chk, 0)) { t_ray->at[i] = at_in; t_ray->at[3 + i] = at_past; continue; }
        p32(sp + 0xA0u + 4u * i, at_in);
        p32(sp + 0xB8u + 4u * i, at_past);
    }
    if (__builtin_expect(chk, 0)) return 0;
    vm_card_mark_range(bits, len);
    return 1;
}
/* DESNX_NATIVE_CHECK=1: after the lift's own loops, their bytes and addresses against the native ones. */
extern "C" void desnx_ray_axes_post(void)
{
    ray_chk* const c = t_ray;
    if (__builtin_expect(!c || !c->len, 1)) return;
    int bad = memcmp(vm_base + c->bits, c->want, c->len) != 0;
    for (uint32_t i = 0; i < 3; i++) bad |= g32(c->sp + 0xA0u + 4u * i) != c->at[i] || g32(c->sp + 0xB8u + 4u * i) != c->at[3 + i];
    c->len = 0; c->calls++; c->differ += (uint32_t)bad;
    if ((bad && c->differ <= 20) || !(c->calls & (c->calls - 1u)))
        fprintf(stderr, "[native] %s: func_0123A228's axes, %u calls, %u differed\n", bad ? "differs" : c->differ ? "count" : "same", c->calls, c->differ);
}

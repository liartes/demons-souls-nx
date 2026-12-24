/* ppu_native_mopp.inc (in ppu_native.cpp, after ppu_native_ez.inc) -- Havok's tree of a mesh's boxes, walked along a ray
 * (its "MOPP" byte code: hkpMoppLongRayVirtualMachine): func_012747C8 starts at the root, func_01272F98 takes one side of
 * a split and calls itself. 0.75 ms an image of their own at the Palace (k37), 2 ms with what they call, on
 * ChrProxyThread: each character's feet and steps.
 *
 * The code's space is integers 0-255 on each axis, at an offset and a scale the code changes as it goes down. The ray is
 * a segment p0-p1 in that space; the shape cast has a half extent on each axis. A code:
 *   00 the end; 01-04 a scale of 2^n after an offset (3 bytes); 05-07 a jump of 8, 16, 24 bits; 09-0B what is added to a leaf's number,
 *   + 8 bits, + 16, = 32; 0C a jump to a chunk of 512 bytes; 0D a header, skipped; 10-12 a split along x y z, 13-18 along y + z, y - z, x + z,
 *   x - z, x + y, x - y, 19-1C along x + y + z, x + y - z, x - y + z, x - y - z: the left side is what is under hi, the
 *   right what is over lo, right after the code and further on; 20-22 a split with one plane; 23-25 a split with two
 *   16-bit jumps; 26-28 only what is between two planes; 29-2B the same with 24 bits in the mesh's space; 30-4F a leaf,
 *   50-53 a leaf's number in 8-32 bits; 60-6B a property (never read here).
 * Both sides of a split met: the nearer first, on the segment cut at the plane; then the segment starts at the other's
 * plane, and ends at the hit if the leaves gave one ([vm + 0x1C], the fraction) nearer than before ([vm + 0x20]).
 *
 * Same operations in the same order as the lift, vmaddfp fused: same bits. The walk's own state was in the guest's
 * stack, a store and a load each; here it is the host's. A leaf's three calls act on the game: DESNX_NATIVE_CHECK leaves this to the lift;
 * checked by tools/ez_banc/neon.py mopp on a PC. */
#if defined(__aarch64__) || defined(NAT_NEON_PC)

struct mopp_st { float off[4], ext[4]; float rad, scale; uint32_t base; };
struct mopp_vm { ppu_context* ctx; uint32_t vm, sp; };
enum { MOPP_KEY = 0x70, MOPP_OK = 0x80, MOPP_SHAPE = 0x90, MOPP_FRAME = 0x290 };
static inline void mopp_wf(uint32_t ea, float f) { uint32_t v; memcpy(&v, &f, 4); ez_w(ea, v); }

/* a (1 - t) + b t */
static inline float32x4_t mopp_mix(float32x4_t a, float32x4_t b, float t)
{
    const float32x4_t s = vdupq_n_f32(t);
    return vfmaq_f32(vfmaq_f32(vdupq_n_f32(0.0f), vsubq_f32(vdupq_n_f32(1.0f), s), a), s, b);
}

/* A leaf: the mesh's child shape, the filter, the cast by the shape's type; the nearest hit so far into [vm + 0x1C]. */
static __attribute__((noinline)) void mopp_leaf(const mopp_vm& v, uint32_t id, uint32_t chunk)
{
    ppu_context* const ctx = v.ctx;
    const uint32_t key = id | (chunk << 8 & g32(v.vm + 0x30u));
    const uint32_t mesh = g32(g32(g32(v.vm + 0x2Cu) + 0x38u)), box0 = g32(mesh + 0x34u), box = box0 ? box0 + 0x10u : 0u;
    ctx->gpr[3] = box; ctx->gpr[4] = key; ctx->gpr[5] = v.sp + MOPP_SHAPE;
    ez_call(ctx, g32(g32(box) + 0x18u));
    const uint32_t shape = (uint32_t)ctx->gpr[3];
    uint32_t in = g32(v.vm + 0x2Cu), what = g32(in + 0x30u);
    const uint32_t filter = g32(what + 0x30u);
    ctx->gpr[3] = v.sp + MOPP_OK; ctx->gpr[4] = filter; ctx->gpr[5] = what; ctx->gpr[6] = g32(in + 0x34u); ctx->gpr[7] = g32(in + 0x38u);
    ctx->gpr[8] = box; ctx->gpr[9] = key;
    ez_call(ctx, g32(g32(filter)));
    if (!vm_base[v.sp + MOPP_OK]) return;
    in = g32(v.vm + 0x2Cu); what = g32(in + 0x30u);
    const uint32_t body = g32(in + 0x38u), k = v.sp + MOPP_KEY;
    ez_w(k, shape); ez_w(k + 4u, key); ez_w(k + 8u, g32(body + 8u)); ez_w(k + 12u, body);
    const uint32_t t = g32(what), kind = vm_base[t + (g32(v.vm + 0x18u) << 5) + g32(shape + 0xCu) + 0x1A0u];
    ctx->gpr[3] = g32(in + 0x34u); ctx->gpr[4] = k; ctx->gpr[5] = what; ctx->gpr[6] = g32(v.vm + 0x24u); ctx->gpr[7] = g32(v.vm + 0x28u);
    ez_call(ctx, g32(t + 20u * kind + 0x9ACu));
    ez_w(v.vm + 0x1Cu, g32(g32(v.vm + 0x24u) + 4u));
}

/* After one side: a nearer hit ends the segment there. */
static inline int mopp_nearer(const mopp_vm& v, const mopp_st* st, float* p1)
{
    const float f = gf(v.vm + 0x1Cu);
    if (!(gf(v.vm + 0x20u) > f)) return 0;
    mopp_wf(v.vm + 0x20u, f);
    const uint32_t in = g32(v.vm + 0x2Cu), code = g32(v.vm + 0x10u);
    const float32x4_t p = vsubq_f32(mopp_mix(gv(in), gv(in + 16u), f), gv(code + 16u));
    vst1q_f32(p1, vsubq_f32(vfmaq_f32(vdupq_n_f32(0.0f), p, vdupq_n_f32(st->scale)), vld1q_f32(st->off)));
    return 1;
}

static void mopp_run(const mopp_vm& v, const mopp_st* st, uint32_t pc, float32x4_t a0, float32x4_t a1, uint32_t chunk)
{
    alignas(16) float p0[4], p1[4];
    alignas(16) mopp_st mine;     /* st once this walk has changed it */
    vst1q_f32(p0, a0); vst1q_f32(p1, a1);
    for (;;) {
        const uint8_t* const b = vm_base + pc;
        const uint32_t op = b[0];
        float q0, q1, lo, hi;             /* the segment's ends along the split's axis, and its two planes */
        uint32_t axis = 999, left = 0, right, from;
        switch (op) {
        case 0x00: return;
        case 0x01: case 0x02: case 0x03: case 0x04: {
            const float x = (float)(1u << op);
            const float o_[4] = { (float)b[1], (float)b[2], (float)b[3], 0.0f };
            const float32x4_t o = vld1q_f32(o_), z = vdupq_n_f32(0.0f), s = vdupq_n_f32(x);
            vst1q_f32(p0, vfmaq_f32(z, vsubq_f32(vld1q_f32(p0), o), s));
            vst1q_f32(p1, vfmaq_f32(z, vsubq_f32(vld1q_f32(p1), o), s));
            vst1q_f32(mine.off, vfmaq_f32(z, vaddq_f32(vld1q_f32(st->off), o), s));
            vst1q_f32(mine.ext, vfmaq_f32(z, s, vld1q_f32(st->ext)));
            mine.rad = x * st->rad; mine.scale = x * st->scale; mine.base = st->base;
            st = &mine; pc += 4;
            continue;
        }
        case 0x05: pc += 2u + b[1]; continue;
        case 0x06: pc += 3u + (b[1] << 8 | b[2]); continue;
        case 0x07: pc += 4u + (b[1] << 16 | b[2] << 8 | b[3]); continue;
        case 0x09: case 0x0A: case 0x0B:
            if (st != &mine) { mine = *st; st = &mine; }
            if (op == 0x09) { mine.base += b[1]; pc += 2; }
            else if (op == 0x0A) { mine.base += b[1] << 8 | b[2]; pc += 3; }
            else { mine.base = (uint32_t)b[1] << 24 | b[2] << 16 | b[3] << 8 | b[4]; pc += 5; }
            continue;
        case 0x0C: chunk = b[1] << 8 | b[2]; pc = (chunk << 9) + g32(g32(v.vm + 0x10u) + 0x20u); continue;
        case 0x0D: pc += 5; continue;
        case 0x10: case 0x11: case 0x12:
            axis = op - 0x10;
            q0 = p0[axis]; q1 = p1[axis];
            hi = (float)b[1] + st->ext[axis]; lo = (float)b[2] - st->ext[axis];
            right = b[3]; from = pc + 4;
            break;
        case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: {
            const uint32_t i = op < 0x15, j = op < 0x17 ? 2 : 1, minus = !(op & 1);
            float e = st->ext[i] + st->ext[j];
            e = e + e;
            q0 = minus ? p0[i] - p0[j] : p0[i] + p0[j]; q1 = minus ? p1[i] - p1[j] : p1[i] + p1[j];
            hi = (float)(2 * b[1] - (minus ? 255 : 0)) + e; lo = (float)(2 * b[2] - (minus ? 255 : 0)) - e;
            right = b[3]; from = pc + 4;
            break;
        }
        case 0x19: case 0x1A: case 0x1B: case 0x1C: {
            const uint32_t my = op >= 0x1B, mz = !(op & 1);
            const int bias = 255 * (int)(my + mz);
            const float s0 = my ? p0[0] - p0[1] : p0[0] + p0[1], s1 = my ? p1[0] - p1[1] : p1[0] + p1[1];
            q0 = mz ? s0 - p0[2] : s0 + p0[2]; q1 = mz ? s1 - p1[2] : s1 + p1[2];
            hi = (float)(3 * b[1] - bias) + st->rad; lo = (float)(3 * b[2] - bias) - st->rad;
            right = b[3]; from = pc + 4;
            break;
        }
        case 0x20: case 0x21: case 0x22:
            axis = op - 0x20;
            q0 = p0[axis]; q1 = p1[axis];
            hi = ((float)b[1] + 1.0f) + st->ext[axis]; lo = (float)b[1] - st->ext[axis];
            right = b[2]; from = pc + 3;
            break;
        case 0x23: case 0x24: case 0x25:
            axis = op - 0x23;
            q0 = p0[axis]; q1 = p1[axis];
            hi = (float)b[1] + st->ext[axis]; lo = (float)b[2] - st->ext[axis];
            left = b[3] << 8 | b[4]; right = b[5] << 8 | b[6]; from = pc + 7;
            break;
        case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B: {
            if (op < 0x29) {
                axis = op - 0x26;
                lo = (float)b[1]; hi = (float)b[2]; pc += 3;
            } else {
                axis = op - 0x29;
                const float k = gf(v.vm + 0x14u);
                lo = (float)(b[1] << 16 | b[2] << 8 | b[3]) * k; hi = k * (float)(b[4] << 16 | b[5] << 8 | b[6]); pc += 7;
                lo = (float)((double)lo * (double)st->scale - (double)st->off[axis]);
                hi = (float)((double)hi * (double)st->scale - (double)st->off[axis]);
            }
            lo -= st->ext[axis]; hi += st->ext[axis];
            q0 = p0[axis]; q1 = p1[axis];
            const int up = q0 < q1;       /* the segment enters by lo */
            if (up) { if (lo > q1 || hi < q0) return; } else { if (lo > q0 || hi < q1) return; }
            const float32x4_t a = vld1q_f32(p0), e = vld1q_f32(p1);
            const float h1 = q1 - hi, h0 = q0 - hi;
            if (h0 * h1 < 0.0f) vst1q_f32(up ? p1 : p0, mopp_mix(a, e, h0 / (h0 - h1)));
            const float l1 = q1 - lo, l0 = q0 - lo;
            if (l0 * l1 < 0.0f) vst1q_f32(up ? p0 : p1, mopp_mix(a, e, l0 / (l0 - l1)));
            continue;
        }
        case 0x50: mopp_leaf(v, st->base + b[1], chunk); return;
        case 0x51: mopp_leaf(v, st->base + (b[1] << 8 | b[2]), chunk); return;
        case 0x52: mopp_leaf(v, st->base + (b[1] << 16 | b[2] << 8 | b[3]), chunk); return;
        case 0x53: mopp_leaf(v, st->base + ((uint32_t)b[1] << 24 | b[2] << 16 | b[3] << 8 | b[4]), chunk); return;
        case 0x60: case 0x61: case 0x62: case 0x63: pc += 2; continue;
        case 0x64: case 0x65: case 0x66: case 0x67: pc += 3; continue;
        case 0x68: case 0x69: case 0x6A: case 0x6B: pc += 5; continue;
        default:
            if (op >= 0x30 && op <= 0x4F) { mopp_leaf(v, st->base + op - 0x30u, chunk); return; }
            {   /* (the game says so and tries it again, for ever) */
                static int said;
                if (!said) { said = 1; fprintf(stderr, "[mopp] unknown code %02X at %08X: that side left\n", op, pc); }
            }
            return;
        }
        if (q1 < lo && q0 < lo) { pc = from + left; continue; }
        if (q0 > hi && q1 > hi) { pc = from + right; continue; }
        const float h0 = q0 - hi, h1 = q1 - hi, l0 = q0 - lo, l1 = q1 - lo;
        const float32x4_t a = vld1q_f32(p0), e = vld1q_f32(p1);
        if (h0 < h1) {
            mopp_run(v, st, from + left, a, h0 * h1 < 0.0f ? mopp_mix(a, e, h0 / (h0 - h1)) : e, chunk);
            if (l0 * l1 < 0.0f) vst1q_f32(p0, mopp_mix(a, e, l0 / (l0 - l1)));
            if (mopp_nearer(v, st, p1) && axis < 3 && p1[axis] < lo) return;
            pc = from + right;
        } else {
            mopp_run(v, st, from + right, a, l0 * l1 < 0.0f ? mopp_mix(a, e, l0 / (l0 - l1)) : e, chunk);
            if (h0 * h1 < 0.0f) vst1q_f32(p0, mopp_mix(a, e, h0 / (h0 - h1)));
            if (mopp_nearer(v, st, p1) && axis < 3 && p1[axis] > hi) return;
            pc = from + left;
        }
    }
}

static int mopp_ok(uint32_t toc)
{
    static uint32_t good;
    if (__builtin_expect(__atomic_load_n(&good, __ATOMIC_RELAXED) == toc, 1)) return 1;
    if (g32(toc + 0x568u) != 0x3F800000u || g32(toc + 0x57Cu) || g32(toc + 0x580u) != 0x37800000u || g32(toc + 0x584u) != 0x40400000u) return 0;
    const uint32_t ones = g32(toc + 0x56Cu) & ~0xFu;
    for (uint32_t k = 0; k < 4; k++) if (g32(ones + 4u * k) != 0x3F800000u) return 0;
    if (g32(toc + 0x58Cu) != g32(toc + 0x56Cu)) return 0;
    if (!vm_base[g32(toc + 0x55Cu)]) return 0;      /* Havok's own check, done at the first call: by the lift */
    __atomic_store_n(&good, toc, __ATOMIC_RELAXED);
    return 1;
}

/* func_012747C8: r3 = the walk's object, r4 = what is cast ([+0] [+0x10] the ray, [+0x20] the half extents, [+0x30] the
 * world's tables, [+0x34] the shape cast, [+0x38] the mesh), r5 = who collects the hits, r6 = a second one. */
NATIVE(012747C8)
{
    if (!mopp_ok((uint32_t)ctx->gpr[2])) return 0;
    EZ_GATE(012747C8);
    const uint64_t sp0 = ctx->gpr[1], lr = ctx->lr;
    const uint32_t vm = (uint32_t)ctx->gpr[3], in = (uint32_t)ctx->gpr[4], sp = (uint32_t)sp0 - MOPP_FRAME;
    vm_write64_stk(sp, sp0);
    const uint32_t code = g32(g32(g32(in + 0x38u)) + 0x10u), pc = g32(code + 0x20u);
    const float size = gf(code + 0x1Cu), s = size * nat_f32(0x37800000u);
    ez_w(vm + 0x10u, code); mopp_wf(vm + 0x14u, 1.0f / size);
    ez_w(vm + 0x18u, g32(g32(g32(in + 0x34u)) + 0xCu));
    mopp_wf(vm + 0x1Cu, 1.0f); mopp_wf(vm + 0x20u, 1.0f);
    ez_w(vm + 0x24u, (uint32_t)ctx->gpr[5]); ez_w(vm + 0x28u, (uint32_t)ctx->gpr[6]); ez_w(vm + 0x2Cu, in);
    ez_w(vm + 0x30u, vm_base[pc] == 0x0D ? ~0u : 0u);
    const float32x4_t z = vdupq_n_f32(0.0f), k = vdupq_n_f32(s), o = gv(code + 16u), e = gv(in + 0x20u);
    alignas(16) mopp_st st;
    vst1q_f32(st.off, z); vst1q_f32(st.ext, vfmaq_f32(z, e, k));
    st.rad = ((vgetq_lane_f32(e, 0) + vgetq_lane_f32(e, 2)) + vgetq_lane_f32(e, 1)) * 3.0f;   /* (not in the code's space: the game's) */
    st.scale = s; st.base = 0;
    const mopp_vm v = { ctx, vm, sp };
    ctx->gpr[1] = sp0 - MOPP_FRAME;
    mopp_run(v, &st, pc, vfmaq_f32(z, vsubq_f32(gv(in), o), k), vfmaq_f32(z, vsubq_f32(gv(in + 16u), o), k), 0);
    ctx->gpr[1] = sp0; ctx->lr = lr;
    return 1;
}
#else
NATIVE(012747C8) { (void)ctx; return 0; }
#endif

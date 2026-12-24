/* ppu_native_ez.inc (in ppu_native.cpp) -- EzState, the game's state machines (characters' behaviour on ChrInsManThread,
 * menus and events on PPUMain): func_00ECF0A0 steps a machine, func_00F21D10 evaluates one of its expressions. 1.43 ms an
 * image at the Palace (k37), all on the critical path: 0.94 on ChrInsManThread, 0.50 on PPUMain. In the lift each byte
 * of an expression is a guest call through a table of 256 functions, from one call site whose cache never hits.
 *
 * An expression is a byte code over a stack of values { vtable, value, type }: type 1 a float, 2 an int, 3 an object
 * with a count at +4, anything else counts as 0. The evaluation's frame: 64 values, eight registers at +0x300, the
 * top's address at +0x360. A value popped stays in its place, type and all, and an object is let go when its place is
 * written again or the frame ends: kept so here, everything lives in guest memory as in the lift. Byte codes:
 *   00-7F an int, the code less 0x40; 80 81 82 a float, a double, an int, in the code; 84-86 a call into the game (the
 *   machine's environment, [m + 0x68], its vtable's third function) with the function's number and 0-2 arguments;
 *   8C-90 + negate - * /; 91-96 < > <= >= == !=; 97 abs; 98 99 and, or; A2 A6 nothing; A7-AE keep in a register;
 *   AF-B6 a register; B7 stop here with 0 if the value is 0; A1 the end. The others go to the game's own functions.
 * A number that is exactly an int is stored as one (ez_set).
 *
 * Not checkable by DESNX_NATIVE_CHECK (the calls act on the game): in that mode the lift does it. Checked instead by
 * tools/ez_banc (the lift's functions and these, on a PC, over random machines and expressions: same memory, same calls). */
#include "ps3emu/ppu_icall_site.h"
#ifndef DRAIN_TRAMPOLINE   /* as at the top of each lifted file: the tail calls a callee left */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#define DRAIN_TRAMPOLINE(ctx) do { while (g_trampoline_fn) { void (*tf_)(void*) = g_trampoline_fn; g_trampoline_fn = 0; tf_((void*)(ctx)); } } while (0)
#endif

static inline void ez_w(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); vm_card_mark(ea); }

/* A guest call through a descriptor { code, TOC }, the table's slot of each target kept (ppu_icall_site.h). */
static void ez_call(ppu_context* ctx, uint32_t opd)
{
    static const ps3_icall_slot* sites[256];
    const uint64_t toc = ctx->gpr[2];
    const uint32_t f = g32(opd);
    ctx->ctr = f; ctx->gpr[2] = g32(opd + 4);
    const ps3_icall_slot** const site = &sites[(f >> 3 ^ f >> 11) & 255u];
    const ps3_icall_slot* const s = __atomic_load_n(site, __ATOMIC_RELAXED);
    if (__builtin_expect(s && s->addr == f && g_icall_ok_gen == ps3_env_gen && g_icall_site_depth < 2000, 1)) {
        g_icall_site_depth++; s->fn(ctx); g_icall_site_depth--;
    } else {
        const unsigned gen = ps3_env_gen;
        if (ps3_indirect_call_site(ctx, (const void**)site)) g_icall_ok_gen = gen;
    }
    DRAIN_TRAMPOLINE(ctx);
    ctx->gpr[2] = toc;
}
static inline void ez_ref(uint32_t obj) { ez_w(obj + 4, g32(obj + 4) + 1u); }
static void ez_unref(ppu_context* ctx, uint32_t obj)
{
    const uint32_t n = g32(obj + 4) - 1u;
    ez_w(obj + 4, n);
    if ((int32_t)n > 0) return;
    ctx->gpr[3] = obj;
    ez_call(ctx, g32(g32(obj)));   /* its first virtual function: deleted */
}
static inline void ez_drop(ppu_context* ctx, uint32_t slot) { if (g32(slot + 8) == 3) ez_unref(ctx, g32(slot + 4)); }
static inline void ez_put(ppu_context* ctx, uint32_t slot, uint32_t type, uint32_t v)
{
    ez_drop(ctx, slot);
    ez_w(slot + 4, v); ez_w(slot + 8, type);
}
static inline double ez_num(uint32_t slot)
{
    const uint32_t t = g32(slot + 8);
    if (t == 2) return (double)(int32_t)g32(slot + 4);
    return t == 1 ? (double)gf(slot + 4) : 0.0;
}
static inline int32_t ez_int(uint32_t slot)
{
    const uint32_t t = g32(slot + 8);
    if (t == 2) return (int32_t)g32(slot + 4);
    return t == 1 ? (int32_t)nat_f2i32z((double)gf(slot + 4)) : 0;
}
static inline void ez_set(ppu_context* ctx, uint32_t slot, double d)
{
    const uint32_t i = nat_f2i32z(d);
    if ((double)(int32_t)i == d) { ez_put(ctx, slot, 2, i); return; }
    const float f = (float)nat_frsp(d);
    uint32_t b; memcpy(&b, &f, 4);
    ez_put(ctx, slot, 1, b);
}
static inline void ez_copy(ppu_context* ctx, uint32_t to, uint32_t from)
{
    const uint32_t t = g32(from + 8), v = g32(from + 4);
    if (t == 3) ez_ref(v);
    ez_put(ctx, to, t, v);
}

/* The expression at pc, for the machine m, over the frame fr; its value into res. r1 is moved for the calls. */
static void ez_eval(ppu_context* ctx, uint32_t res, uint32_t m, uint32_t fr, uint32_t pc)
{
    enum { TOP = 0x360, REGS = 0x300, FRAME = 0x150, PC = 0x70, RET = 0x7C, ARGS = 0xA0 };
    const uint32_t base = g32((uint32_t)ctx->gpr[2] - 0x611Cu), vt = g32(base - 0x8000u);
    const uint64_t sp0 = ctx->gpr[1];
    const uint32_t sp = (uint32_t)sp0 - FRAME;
    vm_write64_stk(sp, sp0);
    ctx->gpr[1] = sp0 - FRAME;
    uint32_t top = g32(fr + TOP);
    while (pc) {
        const uint32_t op = vm_base[pc];
        if (op == 0xA1) break;
        pc++;
        if (op < 0x80) { ez_put(ctx, top, 2, op - 0x40u); top += 12; continue; }
        const uint32_t s = top - 12;     /* the value on top */
        if (op >= 0x8C && op <= 0x99 && op != 0x8D && op != 0x97) {
            const uint32_t t = s - 12;   /* the one under it, where the result goes */
            const double a = ez_num(t), b = ez_num(s);
            top = s;
            switch (op) {
            case 0x8C: ez_set(ctx, t, nat_bin(b, a, b + a)); break;
            case 0x8E: ez_set(ctx, t, nat_bin(a, b, a - b)); break;
            case 0x8F: ez_set(ctx, t, nat_bin(b, a, b * a)); break;
            case 0x90: ez_set(ctx, t, nat_bin(a, b, a / b)); break;
            case 0x91: ez_put(ctx, t, 2, a < b); break;
            case 0x92: ez_put(ctx, t, 2, a > b); break;
            case 0x93: ez_put(ctx, t, 2, a <= b); break;
            case 0x94: ez_put(ctx, t, 2, a >= b); break;
            case 0x95: ez_put(ctx, t, 2, a == b); break;
            case 0x96: ez_put(ctx, t, 2, a != b); break;
            case 0x98: ez_put(ctx, t, 2, a != 0.0 && b != 0.0); break;
            default:   ez_put(ctx, t, 2, a != 0.0 || b != 0.0); break;
            }
            continue;
        }
        if (op >= 0xA7 && op <= 0xAE) { ez_copy(ctx, fr + REGS + 12u * (op - 0xA7u), s); continue; }
        if (op >= 0xAF && op <= 0xB6) { ez_copy(ctx, top, fr + REGS + 12u * (op - 0xAFu)); top += 12; continue; }
        switch (op) {
        case 0x80: ez_set(ctx, top, (double)gf(pc)); top += 12; pc += 4; continue;
        case 0x81: {
            const uint64_t w = (uint64_t)g32(pc) << 32 | g32(pc + 4);
            double d; memcpy(&d, &w, 8);
            ez_set(ctx, top, d); top += 12; pc += 8; continue;
        }
        case 0x82: ez_put(ctx, top, 2, g32(pc)); top += 12; pc += 4; continue;
        case 0x84: case 0x85: case 0x86: {
            const uint32_t n = op - 0x83u, args = sp + ARGS, ret = sp + RET;
            const uint32_t head[2] = { __builtin_bswap32(g32(base - 0x7F70u)), __builtin_bswap32(n) };
            const uint32_t none[3] = { __builtin_bswap32(vt), 0, __builtin_bswap32(2u) };
            memcpy(vm_base + args, head, 8);
            for (uint32_t k = 0; k < 7; k++) memcpy(vm_base + args + 8u + 12u * k, none, 12);
            for (uint32_t k = n - 1; k; k--) {   /* the arguments, last first, then the function's number */
                top -= 12;
                const uint32_t t = g32(top + 8), v = g32(top + 4), at = args + 8u + 12u * k;
                if (t == 3) ez_ref(v);
                ez_w(at + 4, v); ez_w(at + 8, t);
            }
            top -= 12;
            ez_w(args + 12, (uint32_t)ez_int(top));
            ez_w(fr + TOP, top);
            const uint32_t env = g32(m + 0x68);
            if (env) {
                ctx->gpr[3] = ret; ctx->gpr[4] = env; ctx->gpr[5] = args; ctx->gpr[6] = m;
                ez_call(ctx, g32(g32(env) + 8));
            } else { ez_w(ret + 4, g32(base - 0x7EF0u)); ez_w(ret + 8, 1); }
            for (uint32_t k = 7; k--; ) ez_drop(ctx, args + 8u + 12u * k);
            top = g32(fr + TOP);
            ez_put(ctx, top, g32(ret + 8), g32(ret + 4));   /* (the result's own count goes with it) */
            top += 12;
            continue;
        }
        case 0x8D: ez_set(ctx, s, -ez_num(s)); continue;
        case 0x97: ez_set(ctx, s, fabs(ez_num(s))); continue;
        case 0xA2: case 0xA6: continue;
        case 0xB7: {
            const double d = ez_num(s);
            const uint32_t i = nat_f2i32z(d);
            if (i) { ez_set(ctx, s, d); continue; }   /* (0.5 is 0 here, as in the game: the int part) */
            ez_put(ctx, fr, 2, 0); top = fr + 12; pc = 0;
            continue;
        }
        default:
            ez_w(fr + TOP, top); ez_w(sp + PC, pc);
            ctx->gpr[3] = m; ctx->gpr[4] = fr; ctx->gpr[5] = sp + PC;
            ez_call(ctx, g32(g32(base - 0x7EE8u) + 4u * op));
            pc = g32(sp + PC); top = g32(fr + TOP);
            continue;
        }
    }
    top -= 12;
    ez_w(fr + TOP, top);
    const uint32_t t = g32(top + 8), v = g32(top + 4);
    if (t == 3) ez_ref(v);
    ez_w(res, vt); ez_w(res + 4, v); ez_w(res + 8, t);
    ctx->gpr[1] = sp0;
}

/* In check mode the lift does these two (above). */
#define EZ_GATE(a) do { static int on_ = -1; if (on_ < 0) on_ = nat_on(0x##a##u) && !nat_check(); if (!on_) return 0; } while (0)

/* func_00F21D10: r3 = where the value goes, r4 the machine, r5 the frame, r6 the expression (0: none). */
NATIVE(00F21D10)
{
    EZ_GATE(00F21D10);
    const uint32_t res = (uint32_t)ctx->gpr[3];
    ez_eval(ctx, res, (uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5], (uint32_t)ctx->gpr[6]);
    ctx->gpr[3] = res;
    return 1;
}

/* func_00ECF0A0: r3 = the machine, r4 = the most steps (-1: until it stays where it is). A step: the state's
 * transitions in order, the first whose expression is true and that leads somewhere (itself, or one of those under it:
 * func_00ECEB48) is taken: the state's leaving commands, the transition's, the new state's entering ones. */
NATIVE(00ECF0A0)
{
    enum { FRAME = 0x490, RES = 0x70, FR = 0x7C };
    EZ_GATE(00ECF0A0);
    const uint64_t sp0 = ctx->gpr[1];
    const uint32_t m = (uint32_t)ctx->gpr[3], sp = (uint32_t)sp0 - FRAME, fr = sp + FR;
    const int32_t steps = (int32_t)ctx->gpr[4];
    const uint32_t vt = g32(g32((uint32_t)ctx->gpr[2] - 0x6160u) - 0x7FDCu);
    vm_write64_stk(sp, sp0);
    ctx->gpr[1] = sp0 - FRAME;
    const uint32_t none[3] = { __builtin_bswap32(vt), 0, __builtin_bswap32(2u) };
    for (uint32_t k = 0; k < 72; k++) memcpy(vm_base + fr + 12u * k, none, 12);   /* 64 values, 8 registers */
    ez_w(fr + 0x360, fr); ez_w(fr + 0x364, g32(m + 8));
    if (vm_base[m + 12]) {
        ctx->gpr[3] = g32(m + 0x10); ctx->gpr[4] = m; ctx->gpr[5] = fr;
        func_00EDB548(ctx); DRAIN_TRAMPOLINE(ctx);
        vm_base[m + 12] = 0; vm_card_mark(m + 12);
    }
    for (int32_t i = 0; i < steps || steps == -1; i++) {
        if (const uint32_t h = g32(m + 0x18)) {
            ctx->gpr[3] = h; ctx->gpr[4] = 1;
            ez_call(ctx, g32(g32(h) + 0x18));
        }
        const uint32_t state = g32(m + 0x10);
        uint32_t tr = 0;
        for (uint32_t it = g32(state + 12); it != g32(state + 16) && !tr; it += 4) {
            const uint32_t t = g32(it);
            ez_eval(ctx, sp + RES, m, fr, g32(t + 0x18));
            const uint32_t type = g32(sp + RES + 8);
            if (type == 3) { ez_unref(ctx, g32(sp + RES + 4)); continue; }
            if (!ez_int(sp + RES)) continue;
            if (g32(t + 4)) { tr = t; break; }
            for (uint32_t u = g32(t + 12); u != g32(t + 16) && !tr; u += 4) {
                ctx->gpr[3] = g32(g32(u) + 4); ctx->gpr[4] = m; ctx->gpr[5] = fr;
                func_00ECEB48(ctx); DRAIN_TRAMPOLINE(ctx);
                tr = (uint32_t)ctx->gpr[3];
            }
        }
        int moved = 0;
        if (tr) {
            ctx->gpr[3] = state; ctx->gpr[4] = m; ctx->gpr[5] = fr;
            func_00EDB450(ctx); DRAIN_TRAMPOLINE(ctx);
            for (uint32_t k = 0;; k++) {
                const uint32_t at = g32(tr + 12);
                if (!at || (uint32_t)((int32_t)(g32(tr + 16) - at) >> 2) <= k) break;
                uint32_t c = g32(at + 4u * k);
                ctx->gpr[3] = c; ctx->gpr[4] = m; ctx->gpr[5] = fr;
                ez_call(ctx, g32(g32(c) + 0x24));
                if (!(ctx->gpr[3] & 0xFFu)) continue;
                c = g32(g32(tr + 12) + 4u * k);
                ctx->gpr[3] = c; ctx->gpr[4] = m; ctx->gpr[5] = fr;
                ez_call(ctx, g32(g32(c) + 0x20));
            }
            const uint32_t next = g32(tr + 4);
            ctx->gpr[3] = next; ctx->gpr[4] = m; ctx->gpr[5] = fr;
            func_00EDB548(ctx); DRAIN_TRAMPOLINE(ctx);
            if (next) {
                ez_w(m + 0x10, next);
                ctx->gpr[3] = m;
                ez_call(ctx, g32(g32(m) + 0x1C));
                moved = 1;
            }
        }
        ctx->gpr[3] = m;
        func_00ECE340(ctx); DRAIN_TRAMPOLINE(ctx);
        if (steps == -1 && !moved) break;
    }
    for (uint32_t k = 72; k-- > 64; ) ez_drop(ctx, fr + 12u * k);
    for (uint32_t k = 64; k--; ) ez_drop(ctx, fr + 12u * k);
    ctx->gpr[1] = sp0; ctx->gpr[3] = 1;
    return 1;
}

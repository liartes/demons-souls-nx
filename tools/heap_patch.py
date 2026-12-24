#!/usr/bin/env python3
"""heap_patch.py [work/recomp]: the game's heap (European disc) allocates and frees without its lifted lock.

func_00033AF0 (heap, size, alignment) and func_000353A8 (heap, pointer) take the lock of the object heap+0x40 through a
virtual method (func_00A67F58: sys_lwmutex_lock(object+8, 0), func_00A67D40: sys_lwmutex_unlock), call the heap's algorithm
(func_00AC9FF0 / func_00ACA740) and give the lock back. On the Switch the two locks and the HLE dispatch took 2.3 % of a core
of the render thread, the algorithm 1.1 %.

The versions written here keep the lifted algorithm (the heap's structures stay the game's) and take the lock through the
native lwmutex (ps3_lwmutex_lock_direct, runtime/ppu/ppu_sysprx.cpp). They do so only when the object's virtual methods are
those; else, and with DESNX_HEAP_FAST=0, the lifted function runs. Its stack frame is kept (the same r1 for the algorithm).
To run again after each lift.
"""
import pathlib, re, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
LIFT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "work" / "recomp"
MARK = "/* desnx heap_patch.py */"

COMMON = MARK + r'''
extern "C" int ps3_lwmutex_lock_direct(ppu_context* ctx, uint32_t lwm);
extern "C" int ps3_lwmutex_unlock_direct(ppu_context* ctx, uint32_t lwm);
/* the heap's lock object has the lwmutex lock and unlock the patch takes the place of */
static inline int desnx_heap_lock_known(uint32_t lk)
{
    const uint32_t vt = vm_read32(lk);
    return vm_read32(vm_read32(vt + 0xC)) == 0x00A67F58u && vm_read32(vm_read32(vt + 0x14)) == 0x00A67D40u;
}
'''

FUNCS = {
    "00033AF0": r'''
void func_00033AF0(ppu_context* ctx) {
    const uint32_t heap = (uint32_t)ctx->gpr[3], lk = heap + 0x40;
    if (!desnx_heap_lock_known(lk) || ps3_lwmutex_lock_direct(ctx, lk + 8) == 0x7FFFFFFF) {
        func_00033AF0_lifted(ctx);
        return;
    }
    const uint32_t size = (uint32_t)ctx->gpr[4], align = (uint32_t)ctx->gpr[5];
    const uint64_t sp = ctx->gpr[1], lr = ctx->lr;
    vm_write64(sp - 0xB0, sp); ctx->gpr[1] = sp - 0xB0;   /* the lifted function's frame */
    ctx->gpr[3] = heap; ctx->gpr[4] = size; ctx->gpr[5] = align;
    ctx->lr = 0x00033B5C; func_00AC9FF0(ctx); DRAIN_TRAMPOLINE(ctx);
    const uint32_t p = (uint32_t)ctx->gpr[3];
    ps3_lwmutex_unlock_direct(ctx, lk + 8);
    ctx->gpr[1] = sp; ctx->lr = lr;
    ctx->gpr[3] = p;
}
''',
    "000353A8": r'''
void func_000353A8(ppu_context* ctx) {
    const uint32_t heap = (uint32_t)ctx->gpr[3], lk = heap + 0x40;
    if (!desnx_heap_lock_known(lk) || ps3_lwmutex_lock_direct(ctx, lk + 8) == 0x7FFFFFFF) {
        func_000353A8_lifted(ctx);
        return;
    }
    const uint32_t ptr = (uint32_t)ctx->gpr[4];
    const uint64_t sp = ctx->gpr[1], lr = ctx->lr;
    vm_write64(sp - 0xA0, sp); ctx->gpr[1] = sp - 0xA0;   /* the lifted function's frame */
    ctx->gpr[3] = heap; ctx->gpr[4] = ptr;
    ctx->lr = 0x00035408; func_00ACA740(ctx); DRAIN_TRAMPOLINE(ctx);
    ps3_lwmutex_unlock_direct(ctx, lk + 8);
    ctx->gpr[1] = sp; ctx->lr = lr;
    ctx->gpr[3] = 0;   /* the unlock wrapper's result, which the lifted function returns */
}
''',
}

done = 0
for f in sorted(LIFT.glob("ppu_recomp_*.cpp")):
    s = f.read_text()
    if not any(f"void func_{a}(ppu_context* ctx) {{" in s for a in FUNCS):
        continue
    if MARK in s:
        print(f"heap_patch: {f.name} already patched"); done = len(FUNCS); break
    for a, body in FUNCS.items():
        head = f"void func_{a}(ppu_context* ctx) {{"
        if s.count(head) != 1:
            sys.exit(f"heap_patch: func_{a} is not there exactly once in {f.name}")
        i = s.index(head)
        j = s.index("\n}\n", i) + 3                     # the end of the lifted function
        lifted = s[i:j].replace(head, f"static void func_{a}_lifted(ppu_context* ctx) {{", 1)
        s = s[:i] + lifted + body + s[j:]
        done += 1
    # the shared declarations, before the first of the two
    k = min(s.index(f"static void func_{a}_lifted") for a in FUNCS)
    s = s[:k] + COMMON + "\n" + s[k:]
    f.write_text(s)
    print(f"heap_patch: {f.name} : {', '.join('func_' + a for a in FUNCS)}")
if done != len(FUNCS):
    sys.exit("heap_patch: the functions were not found in one chunk")

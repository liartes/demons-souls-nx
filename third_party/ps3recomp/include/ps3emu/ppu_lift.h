/*
 * ps3recomp - the fixed part of a PPU lift's header.
 *
 * tools/ppu_lifter.py writes a ppu_recomp.h beside each lift. Most of it is
 * the same for every title: ppu_context, which the lifted code and the
 * runtime hand each other, the guest memory accessors, the syscall entry,
 * the thread-local qualifier, the function table's type and declaration, and
 * the shadow call stack's guard. That part is this header, and this is its
 * only copy. A lift's ppu_recomp.h includes it, then declares the title's own
 * names: a prototype for each lifted function and call target, and the
 * function overrides.
 *
 * The host's sources include this header, not a lift's: the boot scaffold in
 * runtime/ppu/ and a port's own code. They use nothing of a lift's own names,
 * so a host exe compiles with no lift at all (a CI build). A host source that
 * calls a lifted function by name declares it itself, the way a lift's header
 * does: void func_<address>(ppu_context* ctx);
 *
 * DS_SHADOW_STACK: a lift made with --shadow-stack defines it in its
 * ppu_recomp.h, ahead of the include, unless DS_NO_SHADOW_STACK is defined.
 * A host source does not see that line, so its build defines DS_SHADOW_STACK
 * itself when it wants the same DS_FRAME.
 *
 * A lift made before this header carries the same text inline in its
 * ppu_recomp.h, with only #pragma once around it. It needs no new lift: the
 * lifted sources include only that header and the host's sources only this
 * one, so each translation unit has one definition of ppu_context, and the
 * two are the same text. A translation unit must not include both, as the
 * inline copy cannot see this guard. A lift's header written since includes
 * this one, so it and this header can meet in either order.
 *
 * A --symbol-prefix lift (a system module such as libsre, linked beside the
 * title's own lift) carries the text inline too, with function_table and
 * function_table_count renamed to the prefixed names its source defines. So
 * its header is what it always was, and compiles with only its own folder on
 * the include path. ppu_lifter.py cuts that text out of this file at the
 * ppu_lifter:<part>:begin and :end lines below, which is why every
 * declaration and macro here belongs inside one of those parts, and why the
 * marker lines stay as they are (tools/test_ppu_lift_header.py checks both).
 */
#ifndef PS3EMU_PPU_LIFT_H
#define PS3EMU_PPU_LIFT_H

/* ppu_lifter:preamble:begin */
#include <stdint.h>

/* ppu_lifter:fence:begin */
/* Guest memory barriers: the lowering of sync/lwsync/eieio/isync/ptesync.
 *
 * These used to be no-ops, which x86-64 forgave -- its store order is total,
 * so the ordering a guest asked for was already there. A weakly ordered host
 * does not give it away. The gcm command buffer is the shape that breaks
 * first: the SDK writes its command words, separates them with eieio or
 * lwsync, then writes the FIFO put pointer, and with the barrier dropped the
 * pointer can become visible before the words it publishes. Every lock-free
 * handoff in a title has the same exposure.
 *
 * The macro lives in the header so the lifted code, the boot scaffold and the
 * smoke title all spell a fence the same way. On x86-64 the acquire, release
 * and acq_rel forms emit no instruction at all and cost only the reordering
 * the compiler no longer does; only seq_cst becomes a barrier instruction
 * (mfence, or the locked op LLVM prefers to it). On arm64 they are one dmb
 * each, around half a nanosecond. */
#ifndef PPU_FENCE
#  ifdef __cplusplus
#    include <atomic>
#    define PPU_FENCE(o) std::atomic_thread_fence(std::memory_order_##o)
#  else
#    include <stdatomic.h>
#    define PPU_FENCE(o) atomic_thread_fence(memory_order_##o)
#  endif
#endif
/* ppu_lifter:fence:end */

/* 128-bit vector register for VMX/AltiVec */
typedef union {
    uint8_t  b[16];
    uint16_t h[8];
    uint32_t w[4];
    uint64_t d[2];
    float    f[4];
} ppu_vr;

/* Field order and types match runtime/ppu/ppu_context.h exactly, so the
 * same pointer can flow between recompiled code and runtime syscall
 * handlers without layout drift. Keep the two in sync. */
typedef struct ppu_context {
    uint64_t gpr[32];   /* General-purpose registers  */
    double   fpr[32];   /* Floating-point registers   */
#ifdef _MSC_VER
    __declspec(align(16)) ppu_vr vr[32];  /* VMX/AltiVec vector regs */
#else
    ppu_vr   vr[32] __attribute__((aligned(16)));
#endif
    uint8_t  crf[8];    /* Condition register: one byte per field, CR0..CR7 */
    uint64_t lr;        /* Link register               */
    uint64_t ctr;       /* Count register              */
    uint32_t xer;       /* Fixed-point exception reg   */
    uint32_t fpscr;     /* FP status/control register  */
    uint32_t vscr;      /* Vector status/control reg   */
    uint64_t cia;       /* Current instruction address */
    uint64_t thread_id;     /* PPU thread ID              */
    uint64_t reserve_addr;  /* lwarx/stwcx. reservation address */
    uint64_t reserve_value; /* lwarx/stwcx. reservation value   */
    int      reserve_valid; /* lwarx/stwcx. reservation flag    */
} ppu_context;

/* Condition register access for host code (insn hooks, HLE): ppu_cr_get and
 * ppu_cr_set read and write one field (0 = CR0 ... 7 = CR7; LT=8 GT=4 EQ=2
 * SO=1), ppu_cr_pack and ppu_cr_unpack the whole register as the guest sees
 * it (mfcr / mtcr: CR0 is bits 31:28, CR7 bits 3:0). runtime/ppu/ppu_context.h
 * has the same four. */
#ifndef PPU_CR_PACK_DEFINED
#define PPU_CR_PACK_DEFINED
static inline uint8_t ppu_cr_get(const ppu_context* ctx, int field)
{
    return (uint8_t)(ctx->crf[field] & 0xF);
}
static inline void ppu_cr_set(ppu_context* ctx, int field, uint8_t value)
{
    ctx->crf[field] = (uint8_t)(value & 0xF);
}
static inline uint32_t ppu_cr_pack(const ppu_context* ctx)
{
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) v = (v << 4) | (ctx->crf[i] & 0xFu);
    return v;
}
static inline void ppu_cr_unpack(ppu_context* ctx, uint32_t v)
{
    for (int i = 0; i < 8; i++) ctx->crf[i] = (uint8_t)((v >> (28 - 4 * i)) & 0xFu);
}
#endif

/* Memory access helpers (provided by runtime) */
#ifdef __cplusplus
extern "C" {
#endif
uint8_t  vm_read8 (uint64_t addr);
uint16_t vm_read16(uint64_t addr);
uint32_t vm_read32(uint64_t addr);
uint64_t vm_read64(uint64_t addr);
void     vm_write8 (uint64_t addr, uint8_t  val);
void     vm_write16(uint64_t addr, uint16_t val);
void     vm_write32(uint64_t addr, uint32_t val);
void     vm_write64(uint64_t addr, uint64_t val);
/* stwcx./stdcx. store-conditional: atomically store `val` at `addr` iff the raw
 * big-endian guest word still equals `expected` (the value the paired lwarx/ldarx
 * loaded). Returns 1 if the reservation held (store applied), 0 otherwise. This
 * makes lock-free sequences (free-list CAS, refcounts) correct across host
 * threads -- a plain conditional write races and corrupts under real concurrency. */
int      ppu_stwcx32(uint64_t addr, uint32_t expected, uint32_t val);
int      ppu_stdcx64(uint64_t addr, uint64_t expected, uint64_t val);
#ifdef __cplusplus
}
#endif

/* Inline fast paths for the accessors above. The runtime keeps the limits
 * (ppu_loader.cpp): an access at ea is a plain big-endian load or store when
 * ea - 0x10000 < the limit (below the raw-SPU window, above the null page),
 * a load is not the one special word (g_vm_inl_rd_hole), and the line of a
 * store is not SPU-reserved. Anything else, and everything while a limit is 0
 * (a diagnostic is on, or not yet decided), calls the accessor, which also
 * sets the limits. The call was ~20% of Demon's Souls' HighGraphics thread.
 * Only for the lifted sources (their preamble defines PPU_VM_INLINE), not the
 * runtime that defines the accessors; PPU_VM_NO_INLINE always calls. */
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
#include <string.h>
#if defined(PS3_LIFT_VM_CONST) && !defined(PS3_LIFT_HIDDEN)
#define PS3_LIFT_HIDDEN __attribute__((visibility("hidden")))
#endif
#include "ps3emu/vm_cards.h"   /* each store stamps its page (store cards) */
/* Forced (PPU_VM_ALWAYS_INLINE, set by the build): "static inline" is a hint, and in the longest lifted
 * functions GCC stopped taking it -- vm_read32_inl was a call, 13% of Demon's Souls' HighGraphics thread. */
#if defined(PPU_VM_ALWAYS_INLINE) && defined(__GNUC__)
#define PPU_VM_INL static inline __attribute__((always_inline))
#else
#define PPU_VM_INL static inline
#endif
#if defined(PPU_VM_DIRECT) && defined(__GNUC__)   /* three instructions: shorter than the call */
#define PPU_VM_RD static inline __attribute__((always_inline))
#else
#define PPU_VM_RD PPU_VM_INL
#endif
#ifdef __cplusplus
extern "C" {
#endif
#ifdef PS3_LIFT_VM_CONST
/* The lifted code alone (a split build's module, where game_module.c defines
 * these and sets vm_base once before any lifted code runs): vm_base const, so
 * GCC keeps it in a register across the guest stores instead of reading it
 * again after each (with -fno-strict-aliasing any store may have changed it);
 * hidden, so each read is one PC-relative load, not two through the GOT. */
extern PS3_LIFT_HIDDEN uint8_t* const vm_base;
extern PS3_LIFT_HIDDEN unsigned g_vm_inl_rd_lim, g_vm_inl_wr_lim, g_vm_inl_rd_hole;
#else
extern uint8_t* vm_base;
extern unsigned g_vm_inl_rd_lim, g_vm_inl_wr_lim, g_vm_inl_rd_hole;
#endif
#ifndef PS3_LIFT_HIDDEN
#define PS3_LIFT_HIDDEN
#endif
extern PS3_LIFT_HIDDEN unsigned char g_spu_coh_bitmap[];
extern PS3_LIFT_HIDDEN struct spu_coh_armed_line_t { int v; unsigned stk_lim; unsigned stk_run; unsigned st_run; } g_spu_coh_armed_line;
#ifdef __cplusplus
}
#endif
#ifdef PPU_VM_DIRECT
/* PPU_VM_DIRECT (desnx, 2026-12-13): the window is 4 GB, vm_base + any 32-bit ea, and the host maps what is absent
 * (nx_guest_fault), so a load needs no range test: add, ldr, rev instead of ~13 instructions. For a title with no raw
 * SPU (0xE0000000 up is plain memory here) and a lift made by tools/ppu_locals.py, which names vm_read32_ref the
 * loads that can be the one special word (the GCM reference register: base + 8, base + index, anything computed).
 * A store asks one byte of its page (g_vm_pages.ask, ps3emu/vm_cards.h); where that is set, vm_write*_pg makes the
 * null-page test and the reservation test (the armed flag before the latter is left out, since the
 * bitmap is 0 until an SPU reserves a line). The read diagnostics (PPU_HOTREAD, PPU_RWATCH, PPU_RVAL...) and the store
 * ones (PPU_WWATCH, PPU_WVAL) see nothing of the lifted code in such a build. */
#define vm_inl_rd(ea) ((void)(ea), 1)
#define VM_INL_HOLE(ea) 0
PPU_VM_INL int vm_inl_wr(uint32_t ea) { VM_STORE_NOTE(ea, 8); return !g_vm_pages.ask[ea >> VM_CARD_SHIFT]; }
static inline int vm_inl_wr_line(uint32_t ea)
{
    return (ea >> 16) != 0 && !((g_spu_coh_bitmap[ea >> 10] >> (ea >> 7 & 7)) & 1u);
}
/* A store on a page that asks: out of line, once a file. */
#define VM_WR_PG(n) \
static __attribute__((noinline, cold, unused)) void vm_write##n##_pg(uint64_t a, uint##n##_t val) \
{ \
    const uint32_t ea = (uint32_t)a; \
    if (!vm_inl_wr_line(ea)) { (vm_write##n)(a, val); return; } \
    const uint##n##_t v = VM_BE##n(val); memcpy(vm_base + ea, &v, sizeof v); vm_card_mark(ea); \
}
#define VM_BE8(v)  (v)
#define VM_BE16(v) __builtin_bswap16(v)
#define VM_BE32(v) __builtin_bswap32(v)
#define VM_BE64(v) __builtin_bswap64(v)
VM_WR_PG(8) VM_WR_PG(16) VM_WR_PG(32) VM_WR_PG(64)
#define VM_WR_FAR(n) vm_write##n##_pg
#else
#define VM_WR_FAR(n) (vm_write##n)
#define VM_INL_HOLE(ea) ((ea) == g_vm_inl_rd_hole)
PPU_VM_INL int vm_inl_rd(uint32_t ea) { return ea - 0x10000u < g_vm_inl_rd_lim; }
PPU_VM_INL int vm_inl_wr(uint32_t ea)
{
    if (!(ea - 0x10000u < g_vm_inl_wr_lim)) return 0;
    if (!*(volatile int*)&g_spu_coh_armed_line.v) return 1;
    const uint32_t line = ea >> 7;
    return !((g_spu_coh_bitmap[line >> 3] >> (line & 7)) & 1u);
}
#endif
PPU_VM_RD uint8_t vm_read8_inl(uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_rd(ea), 1)) return vm_base[ea];
    return (vm_read8)(a);
}
PPU_VM_RD uint16_t vm_read16_inl(uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_rd(ea), 1)) {
        uint16_t v; memcpy(&v, vm_base + ea, 2); return __builtin_bswap16(v);
    }
    return (vm_read16)(a);
}
PPU_VM_RD uint32_t vm_read32_inl(uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_rd(ea) && !VM_INL_HOLE(ea), 1)) {
        uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v);
    }
    return (vm_read32)(a);
}
PPU_VM_RD uint64_t vm_read64_inl(uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_rd(ea), 1)) {
        uint64_t v; memcpy(&v, vm_base + ea, 8); return __builtin_bswap64(v);
    }
    return (vm_read64)(a);
}
PPU_VM_INL void vm_write8_inl(uint64_t a, uint8_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_wr(ea), 1)) { vm_base[ea] = val; vm_card_mark(ea); return; }
    VM_WR_FAR(8)(a, val);
}
PPU_VM_INL void vm_write16_inl(uint64_t a, uint16_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_wr(ea), 1)) {
        const uint16_t v = __builtin_bswap16(val); memcpy(vm_base + ea, &v, 2); vm_card_mark(ea); return;
    }
    VM_WR_FAR(16)(a, val);
}
PPU_VM_INL void vm_write32_inl(uint64_t a, uint32_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_wr(ea), 1)) {
        const uint32_t v = __builtin_bswap32(val); memcpy(vm_base + ea, &v, 4); vm_card_mark(ea); return;
    }
    VM_WR_FAR(32)(a, val);
}
PPU_VM_INL void vm_write64_inl(uint64_t a, uint64_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_wr(ea), 1)) {
        const uint64_t v = __builtin_bswap64(val); memcpy(vm_base + ea, &v, 8); vm_card_mark(ea); return;
    }
    VM_WR_FAR(64)(a, val);
}
#ifdef PPU_VM_DIRECT
PPU_VM_RD uint32_t vm_read32_ref(uint64_t a)
{
    return __builtin_expect((uint32_t)a == g_vm_inl_rd_hole, 0) ? (vm_read32)(a) : vm_read32_inl(a);
}
#else
#define vm_read32_ref(a) vm_read32_inl(a)
#endif
#define vm_read8(a)      vm_read8_inl(a)
#define vm_read16(a)     vm_read16_inl(a)
#define vm_read32(a)     vm_read32_inl(a)
#define vm_read64(a)     vm_read64_inl(a)
#define vm_write8(a, v)  vm_write8_inl((a), (v))
#define vm_write16(a, v) vm_write16_inl((a), (v))
#define vm_write32(a, v) vm_write32_inl((a), (v))
#define vm_write64(a, v) vm_write64_inl((a), (v))
/* Stores with base r1, frame saves and spills (the lifter writes them as
 * vm_write*_stk; two thirds of Demon's Souls' lifted stores): an address in
 * the stack region, 0xD0000000 up, is stored straight away while it is below
 * the stack limit, the word after the armed flag. The runtime keeps the limit
 * (spu_coh_stk_eval): 0 while the store limit is 0, and for good once an SPU
 * reserves a line in the stack region, so these stores skip only a
 * reservation test that cannot hit. Any other address takes the path above. */
#ifdef PPU_VM_DIRECT
/* The lifted code moves r1 by frame sizes, longjmp and alloca alone, so a store with base r1 is always in the stack
 * region: what is left to ask is whether the limit is on. The other path is out of line, once a file. */
#define vm_inl_stk(ea) ((void)(ea), *(volatile unsigned*)&g_spu_coh_armed_line.stk_lim != 0)
#define vm_inl_stk_ai(ea) vm_inl_stk(ea)
#define PPU_VM_STK static inline __attribute__((always_inline))
#define PPU_VM_COLD static __attribute__((noinline, cold, unused))
PPU_VM_COLD void vm_write8_far(uint64_t a, uint8_t v)   { vm_write8_inl(a, v); }
PPU_VM_COLD void vm_write16_far(uint64_t a, uint16_t v) { vm_write16_inl(a, v); }
PPU_VM_COLD void vm_write32_far(uint64_t a, uint32_t v) { vm_write32_inl(a, v); }
PPU_VM_COLD void vm_write64_far(uint64_t a, uint64_t v) { vm_write64_inl(a, v); }
#else
#define PPU_VM_STK static inline
#define vm_write8_far(a, v)  vm_write8_inl(a, v)
#define vm_write16_far(a, v) vm_write16_inl(a, v)
#define vm_write32_far(a, v) vm_write32_inl(a, v)
#define vm_write64_far(a, v) vm_write64_inl(a, v)
static inline int vm_inl_stk(uint32_t ea)
{
    return ea - 0xD0000000u < *(volatile unsigned*)&g_spu_coh_armed_line.stk_lim;
}
#endif
PPU_VM_STK void vm_write8_stk(uint64_t a, uint8_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_stk(ea), 1)) { vm_base[ea] = val; return; }
    vm_write8_far(a, val);
}
PPU_VM_STK void vm_write16_stk(uint64_t a, uint16_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_stk(ea), 1)) {
        const uint16_t v = __builtin_bswap16(val); memcpy(vm_base + ea, &v, 2); return;
    }
    vm_write16_far(a, val);
}
PPU_VM_STK void vm_write32_stk(uint64_t a, uint32_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_stk(ea), 1)) {
        const uint32_t v = __builtin_bswap32(val); memcpy(vm_base + ea, &v, 4); return;
    }
    vm_write32_far(a, val);
}
PPU_VM_STK void vm_write64_stk(uint64_t a, uint64_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_stk(ea), 1)) {
        const uint64_t v = __builtin_bswap64(val); memcpy(vm_base + ea, &v, 8); return;
    }
    vm_write64_far(a, val);
}
/* A run of stack stores the lifter writes under one test (ppu_lifter.py,
 * _stack_store_runs: a function's frame saves). The host address of ea when
 * every byte of [ea, ea + span) would take vm_write*_stk's direct store; else
 * 0, and the run's stores take vm_write*_stk one by one. The limit is the run
 * limit, the third word on the armed flag's line: the stack limit, or 0 while
 * PPU_STK_RUN=0 (spu_coh_stk_eval). */
static inline uint8_t* vm_stk_run(uint64_t a, uint32_t span)
{
    const uint32_t ea = (uint32_t)a;
    const unsigned lim = *(volatile unsigned*)&g_spu_coh_armed_line.stk_run;
#ifdef PPU_VM_DIRECT
    (void)span;
    return lim ? vm_base + ea : (uint8_t*)0;     /* (base r1: see vm_inl_stk) */
#else
    return ea - 0xD0000000u < lim && ea + span - 1u - 0xD0000000u < lim ? vm_base + ea : (uint8_t*)0;
#endif
}
/* Always in line (tools/ppu_locals.py's hot list, DESNX_PPU_HOT): the same accessors, for the functions where the
 * profile found the "static inline" ones called out of line. Everywhere they cost +107 MB of code. */
#if defined(__GNUC__)
#define PPU_VM_AI static inline __attribute__((always_inline))
#else
#define PPU_VM_AI static inline
#endif
#ifdef PPU_VM_DIRECT
#define vm_inl_rd_ai(ea) ((void)(ea), 1)
PPU_VM_AI int vm_inl_wr_ai(uint32_t ea) { VM_STORE_NOTE(ea, 8); return !g_vm_pages.ask[ea >> VM_CARD_SHIFT]; }
#else
PPU_VM_AI int vm_inl_rd_ai(uint32_t ea) { return ea - 0x10000u < g_vm_inl_rd_lim; }
PPU_VM_AI int vm_inl_wr_ai(uint32_t ea)
{
    if (!(ea - 0x10000u < g_vm_inl_wr_lim)) return 0;
    if (!*(volatile int*)&g_spu_coh_armed_line.v) return 1;
    const uint32_t line = ea >> 7;
    return !((g_spu_coh_bitmap[line >> 3] >> (line & 7)) & 1u);
}
#endif
PPU_VM_AI uint8_t vm_read8_ai(uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_rd_ai(ea), 1)) return vm_base[ea];
    return (vm_read8)(a);
}
PPU_VM_AI uint16_t vm_read16_ai(uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_rd_ai(ea), 1)) { uint16_t v; memcpy(&v, vm_base + ea, 2); return __builtin_bswap16(v); }
    return (vm_read16)(a);
}
PPU_VM_AI uint32_t vm_read32_ai(uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_rd_ai(ea) && !VM_INL_HOLE(ea), 1)) {
        uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v);
    }
    return (vm_read32)(a);
}
PPU_VM_AI uint64_t vm_read64_ai(uint64_t a)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_rd_ai(ea), 1)) { uint64_t v; memcpy(&v, vm_base + ea, 8); return __builtin_bswap64(v); }
    return (vm_read64)(a);
}
PPU_VM_AI void vm_write8_ai(uint64_t a, uint8_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_wr_ai(ea), 1)) { vm_base[ea] = val; vm_card_mark(ea); return; }
    VM_WR_FAR(8)(a, val);
}
PPU_VM_AI void vm_write16_ai(uint64_t a, uint16_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_wr_ai(ea), 1)) { const uint16_t v = __builtin_bswap16(val); memcpy(vm_base + ea, &v, 2); vm_card_mark(ea); return; }
    VM_WR_FAR(16)(a, val);
}
PPU_VM_AI void vm_write32_ai(uint64_t a, uint32_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_wr_ai(ea), 1)) { const uint32_t v = __builtin_bswap32(val); memcpy(vm_base + ea, &v, 4); vm_card_mark(ea); return; }
    VM_WR_FAR(32)(a, val);
}
PPU_VM_AI void vm_write64_ai(uint64_t a, uint64_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_wr_ai(ea), 1)) { const uint64_t v = __builtin_bswap64(val); memcpy(vm_base + ea, &v, 8); vm_card_mark(ea); return; }
    VM_WR_FAR(64)(a, val);
}
#ifdef PPU_VM_DIRECT
#define VM_STK_AI_FAR(n) vm_write##n##_far
#else
#define VM_STK_AI_FAR(n) vm_write##n##_ai
PPU_VM_AI int vm_inl_stk_ai(uint32_t ea) { return ea - 0xD0000000u < *(volatile unsigned*)&g_spu_coh_armed_line.stk_lim; }
#endif
PPU_VM_AI void vm_write8_stk_ai(uint64_t a, uint8_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_stk_ai(ea), 1)) { vm_base[ea] = val; return; }
    VM_STK_AI_FAR(8)(a, val);
}
PPU_VM_AI void vm_write16_stk_ai(uint64_t a, uint16_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_stk_ai(ea), 1)) { const uint16_t v = __builtin_bswap16(val); memcpy(vm_base + ea, &v, 2); return; }
    VM_STK_AI_FAR(16)(a, val);
}
PPU_VM_AI void vm_write32_stk_ai(uint64_t a, uint32_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_stk_ai(ea), 1)) { const uint32_t v = __builtin_bswap32(val); memcpy(vm_base + ea, &v, 4); return; }
    VM_STK_AI_FAR(32)(a, val);
}
PPU_VM_AI void vm_write64_stk_ai(uint64_t a, uint64_t val)
{
    const uint32_t ea = (uint32_t)a;
    if (__builtin_expect(vm_inl_stk_ai(ea), 1)) { const uint64_t v = __builtin_bswap64(val); memcpy(vm_base + ea, &v, 8); return; }
    VM_STK_AI_FAR(64)(a, val);
}
/* A run of stores through one other base register (a structure filled in),
 * spanning at most 256 bytes: the host address of ea when every byte of
 * [ea, ea + span) would take vm_write*_inl's direct store (below the store
 * limit, no line of it reserved), else 0 and the run's stores take vm_write*
 * one by one. The fourth word on the armed flag's line is 0 while
 * PPU_ST_RUN=0 (spu_coh_stk_eval), which does the same. */
static inline uint8_t* vm_st_run(uint64_t a, uint32_t span)
{
    const uint32_t ea = (uint32_t)a, last = ea + span - 1u;
#ifdef PPU_VM_DIRECT
    if (last < ea) return (uint8_t*)0;
    VM_STORE_NOTE(ea, span);
    if (__builtin_expect(!(g_vm_pages.ask[ea >> VM_CARD_SHIFT] | g_vm_pages.ask[last >> VM_CARD_SHIFT]), 1) &&
        *(volatile unsigned*)&g_spu_coh_armed_line.st_run) {
        vm_card_mark(ea);
        vm_card_mark(last);
        return vm_base + ea;
    }
    if (!(ea >> 16)) return (uint8_t*)0;
#else
    if (!(ea - 0x10000u < g_vm_inl_wr_lim && last - 0x10000u < g_vm_inl_wr_lim)) return (uint8_t*)0;
#endif
    if (!*(volatile unsigned*)&g_spu_coh_armed_line.st_run) return (uint8_t*)0;
    if (*(volatile int*)&g_spu_coh_armed_line.v)
        for (uint32_t line = ea >> 7; line <= last >> 7; line++)
            if ((g_spu_coh_bitmap[line >> 3] >> (line & 7)) & 1u) return (uint8_t*)0;
    vm_card_mark(ea);   /* (at most 256 bytes: this page and maybe the next) */
    vm_card_mark(last);
    return vm_base + ea;
}
#else
#define vm_read32_ref(a)        vm_read32(a)
#define vm_read8_ai(a)          vm_read8(a)
#define vm_read16_ai(a)         vm_read16(a)
#define vm_read32_ai(a)         vm_read32(a)
#define vm_read64_ai(a)         vm_read64(a)
#define vm_write8_ai(a, v)      vm_write8((a), (v))
#define vm_write16_ai(a, v)     vm_write16((a), (v))
#define vm_write32_ai(a, v)     vm_write32((a), (v))
#define vm_write64_ai(a, v)     vm_write64((a), (v))
#define vm_write8_stk_ai(a, v)  vm_write8((a), (v))
#define vm_write16_stk_ai(a, v) vm_write16((a), (v))
#define vm_write32_stk_ai(a, v) vm_write32((a), (v))
#define vm_write64_stk_ai(a, v) vm_write64((a), (v))
#define vm_write8_stk(a, v)  vm_write8((a), (v))
#define vm_write16_stk(a, v) vm_write16((a), (v))
#define vm_write32_stk(a, v) vm_write32((a), (v))
#define vm_write64_stk(a, v) vm_write64((a), (v))
static inline uint8_t* vm_stk_run(uint64_t a, uint32_t span) { (void)a; (void)span; return (uint8_t*)0; }
static inline uint8_t* vm_st_run(uint64_t a, uint32_t span)  { (void)a; (void)span; return (uint8_t*)0; }
#endif
/* The stores of such a run, big-endian, as the direct stores above. */
#include <string.h>
static inline void vm_run_put8(uint8_t* p, uint8_t v)   { *p = v; }
static inline void vm_run_put16(uint8_t* p, uint16_t v) { v = __builtin_bswap16(v); memcpy(p, &v, 2); }
static inline void vm_run_put32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void vm_run_put64(uint8_t* p, uint64_t v) { v = __builtin_bswap64(v); memcpy(p, &v, 8); }

/* Syscall handler */
#ifdef __cplusplus
extern "C"
#endif
void lv2_syscall(ppu_context* ctx);

/* Thread-local storage qualifier. The runtime's boot scaffold declares the
 * same objects the generated code does (g_active_ctx, g_trampoline_fn), so
 * this has to live in the HEADER both sides include -- not in the generated
 * source, where only the lifted code could see it. */
#ifndef PPU_THREAD_LOCAL
#  ifdef _MSC_VER
#    define PPU_THREAD_LOCAL __declspec(thread)
#  else
#    define PPU_THREAD_LOCAL __thread
#  endif
#endif

/* Function table (defined in the generated source, sentinel-terminated).
 * The game project's indirect-call dispatcher builds its lookup from this. */
typedef struct { uint64_t addr; void (*func)(ppu_context*); const char* name; } func_entry;
#ifdef __cplusplus
extern "C" {
#endif
extern const func_entry function_table[];
extern const uint64_t  function_table_count;  /* entries, excluding sentinel */
#ifdef __cplusplus
}
#endif

/* ppu_lifter:preamble:end */

/* The shadow call stack. Every lifted function starts with DS_FRAME(its guest
 * address). With DS_SHADOW_STACK defined, that pushes the address onto a
 * thread-local stack for the length of the call: a guest backtrace where the
 * host's stack walk fails on the tail-call trampolines (ds_dump_shadow prints
 * it). Without it DS_FRAME is nothing. The title defines the stack itself,
 * g_ds_sp and g_ds_stk. */
/* ppu_lifter:shadow_stack:begin */
#ifdef DS_SHADOW_STACK
#if defined(_MSC_VER)
  #define DS_TLS __declspec(thread)
#else
  #define DS_TLS __thread
#endif
extern "C" { extern DS_TLS unsigned g_ds_sp; extern DS_TLS unsigned g_ds_stk[8192]; }
struct DsFrame { DsFrame(unsigned a){ if (g_ds_sp < 8192u) g_ds_stk[g_ds_sp] = a; ++g_ds_sp; }
                 ~DsFrame(){ if (g_ds_sp) --g_ds_sp; } };
#define DS_FRAME(a) DsFrame _dsf((a))
#else
#define DS_FRAME(a) ((void)0)
#endif
/* ppu_lifter:shadow_stack:end */

#endif /* PS3EMU_PPU_LIFT_H */

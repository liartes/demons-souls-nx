/* vm_rt_direct.h -- a guest word read or stored by the runtime's and the port's own code, in the few places the profile
 * names: a sys_lwmutex's words (ppu_sysprx.cpp), the TOC saved after an HLE call (ppu_hle.cpp), the walk through the
 * world's bodies (Soulbrandt's des_options.cpp).
 *
 * PPU_RT_DIRECT (set by a build whose lifted code has PPU_VM_DIRECT, ps3emu/ppu_lift.h) does as that code does: a load is
 * a plain one, a store asks one byte of its page (g_vm_pages.ask, ps3emu/vm_cards.h), and one that asks, on the null
 * page or where an SPU ever reserved a line, takes vm_write* as before. Without it, these are vm_read* and vm_write*:
 * out of line, with every diagnostic (PPU_WWATCH, PPU_HOTREAD...), which see nothing of these places with it. At the
 * Palace of Demon's Souls they were 0.7 ms of CPU an image on the Switch (2026-12-23). */
#ifndef PS3EMU_VM_RT_DIRECT_H
#define PS3EMU_VM_RT_DIRECT_H
#include <stdint.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
extern uint8_t* vm_base;
uint32_t vm_read32(uint64_t addr);
void     vm_write32(uint64_t addr, uint32_t val);
void     vm_write64(uint64_t addr, uint64_t val);
#ifdef __cplusplus
}
#endif
#include "ps3emu/vm_cards.h"
#ifdef PPU_RT_DIRECT
static inline uint32_t vm_rt_read32(uint32_t ea)
{
    uint32_t v;
    memcpy(&v, vm_base + ea, 4);
    return __builtin_bswap32(v);
}
static inline void vm_rt_write32(uint32_t ea, uint32_t val)
{
    if (__builtin_expect(g_vm_pages.ask[ea >> VM_CARD_SHIFT], 0)) { vm_write32(ea, val); return; }
    val = __builtin_bswap32(val);
    memcpy(vm_base + ea, &val, 4);
    vm_card_mark(ea);
}
static inline void vm_rt_write64(uint32_t ea, uint64_t val)
{
    if (__builtin_expect(g_vm_pages.ask[ea >> VM_CARD_SHIFT], 0)) { vm_write64(ea, val); return; }
    val = __builtin_bswap64(val);
    memcpy(vm_base + ea, &val, 8);
    vm_card_mark(ea);
}
#else
static inline uint32_t vm_rt_read32(uint32_t ea) { return vm_read32(ea); }
static inline void vm_rt_write32(uint32_t ea, uint32_t val) { vm_write32(ea, val); }
static inline void vm_rt_write64(uint32_t ea, uint64_t val) { vm_write64(ea, val); }
#endif

/* Two words of one structure (a mutex's owner and count). Where an SPU holds a reservation on their line (Havok's: the lock
 * and its job queue share one), each store takes the line's lock and looks for the SPUs to tell: once for the two. */
#ifdef __cplusplus
extern "C" {
#endif
int  spu_coh_is_reserved(uint32_t addr);
void spu_lockline_lock_ea(uint32_t ea, uint32_t len);
void spu_lockline_unlock_ea(uint32_t ea, uint32_t len);
void spu_coh_notify_write(uint32_t addr);
extern int g_resv_store_active;
#ifdef __cplusplus
}
#endif
static inline void vm_rt_write32_two(uint32_t a, uint32_t va, uint32_t b, uint32_t vb)
{
    const uint32_t lo = a < b ? a : b, len = (a < b ? b : a) + 4u - lo;
    if (((lo ^ (lo + len - 1u)) & ~127u) || g_resv_store_active > 0 || !spu_coh_is_reserved(lo)) {
        vm_rt_write32(a, va);
        vm_rt_write32(b, vb);
        return;
    }
    va = __builtin_bswap32(va); vb = __builtin_bswap32(vb);
    spu_lockline_lock_ea(lo, len);
    memcpy(vm_base + a, &va, 4);
    memcpy(vm_base + b, &vb, 4);
    spu_coh_notify_write(lo);
    spu_lockline_unlock_ea(lo, len);
    vm_card_mark_range(lo, len);
}
#endif

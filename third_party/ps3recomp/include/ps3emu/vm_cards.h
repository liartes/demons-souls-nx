/* vm_cards.h -- store cards: a byte for each 4 KB page of guest memory, which every writer stamps with the current
 * epoch (g_vm_card_epoch, advanced once a frame by the renderer). The renderer then knows, without reading them,
 * which pages nobody wrote since it last looked: a texture whose pages are all older than its last check is
 * unchanged (rsxc_texture.inc, RSX_TEX_CARDS).
 *
 * The writers that stamp: the lifted PPU stores (vm_write*_inl and _ai, the vector stores, vm_st_run), the
 * runtime's own vm_write*, the SPUs' PUTs, the renderer's write-backs, the file reads. A writer that does not stamp
 * is found by the safety net: every RSX_TEX_CARDS_K-th frame a texture is checked as before, and a change the cards
 * missed is logged ("[cards] missed").
 *
 * A writer reads the epoch and stores it after its data; a write landing near an epoch's change may carry the old
 * one, so a reader takes a page stamped with the epoch before its check, or any after, as written.
 *
 * Beside the cards, a byte a page for what a lifted store asks before it writes (PPU_VM_DIRECT, ps3emu/ppu_lift.h):
 * `ask` is 0 on a page where any store is a plain one. It is set, for good, on the null page's 64 KB and on every page
 * that ever had a line an SPU reserved (spu_coh_register, before the SPU reads the line): there the store asks for its
 * own line as before. One object, so a store needs one address, not those of the reservation bitmap, the epoch and the
 * cards; two arrays, as `ask` is only read and `card` is written by every core. */
#ifndef PS3EMU_VM_CARDS_H
#define PS3EMU_VM_CARDS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define VM_CARD_SHIFT 12
#define VM_CARDS (1u << (32 - VM_CARD_SHIFT))
#ifndef PS3_LIFT_HIDDEN     /* the lifted code (ps3emu/ppu_lift.h): reached without the GOT */
#define PS3_LIFT_HIDDEN
#endif
struct vm_pages_t {
    uint8_t epoch, pad[63];
    uint8_t ask[VM_CARDS];
    uint8_t card[VM_CARDS];
};
extern PS3_LIFT_HIDDEN struct vm_pages_t g_vm_pages;
#define g_vm_card_epoch g_vm_pages.epoch
#define g_vm_cards      g_vm_pages.card
#ifdef __cplusplus
}
#endif
/* DESNX_STORE_LOG (a test build): before each store of the lifted code, while desnx_store_log is set, desnx_store_note is
 * told of it and keeps what was there (src/game/ppu_native.cpp: what a native function forgets to write). */
#ifdef DESNX_STORE_LOG
#ifdef __cplusplus
extern "C" {
#endif
extern __thread int desnx_store_log;
void desnx_store_note(uint32_t ea, uint32_t n);
#ifdef __cplusplus
}
#endif
#define VM_STORE_NOTE(ea, n) do { if (__builtin_expect(desnx_store_log, 0)) desnx_store_note(ea, n); } while (0)
#else
#define VM_STORE_NOTE(ea, n) ((void)0)
#endif
static inline __attribute__((always_inline)) void vm_card_mark(uint32_t ea)
{
    g_vm_cards[ea >> VM_CARD_SHIFT] = __atomic_load_n(&g_vm_card_epoch, __ATOMIC_RELAXED);
}
static inline void vm_card_mark_range(uint32_t ea, uint32_t len)
{
    if (!len) return;
    const uint8_t e = __atomic_load_n(&g_vm_card_epoch, __ATOMIC_RELAXED);
    const uint32_t last = (uint32_t)((uint64_t)ea + len - 1 > 0xFFFFFFFFull ? 0xFFFFFFFFu : ea + len - 1);
    for (uint32_t p = ea >> VM_CARD_SHIFT; p <= last >> VM_CARD_SHIFT; p++) g_vm_cards[p] = e;
}
/* A lifted vector store (stvx, stvewx: at most 16 bytes inside one aligned quadword, so one page). */
static inline __attribute__((always_inline)) void vm_card_memcpy(uint8_t* base, uint32_t ea, const void* src, uint32_t n)
{
    VM_STORE_NOTE(ea, n);
    __builtin_memcpy(base + ea, src, n);
    vm_card_mark(ea);
}
/* Was any page of [ea, ea + len) stamped with epoch since - 1 or later, up to now (modulo 256)? */
static inline int vm_cards_written(uint32_t ea, uint32_t len, uint8_t since, uint8_t now)
{
    if (!len) return 0;
    const uint8_t lo = (uint8_t)(since - 1u), span = (uint8_t)(now - lo);
    const uint32_t last = (uint32_t)((uint64_t)ea + len - 1 > 0xFFFFFFFFull ? 0xFFFFFFFFu : ea + len - 1);
    for (uint32_t p = ea >> VM_CARD_SHIFT; p <= last >> VM_CARD_SHIFT; p++)
        if ((uint8_t)(g_vm_cards[p] - lo) <= span) return 1;
    return 0;
}
#endif

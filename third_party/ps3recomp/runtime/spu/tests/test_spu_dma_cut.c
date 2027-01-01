/*
 * spu_hook_dma_cut and spu_hook_dma_cut_lsa (spu_dma_hook.c) against the routines they replace: random transfers, each run both
 * ways from the same state, then the local store, the guest's memory, the engine, the store cards, the reservations, the latches
 * and what the put hook and the wake were told compared. A size that is not whole quadwords ends in pieces of 8, 4, 2 and 1.
 *
 * The routines here are written from their description. With -DLIFTED='"file"', the file gives lifted_cut(ctx) and
 * lifted_cut_lsa(ctx), the lift's own (it is not in the repository).
 *
 * Build: as test_spu_quick_xfer.c, with runtime/spu/spu_dma_hook.c. Exit code 0: no difference.
 */
#define main slots_main
#include "test_spu_mfc_slots.c"
#undef main
#include <string.h>
#include <sys/mman.h>
#include "ps3emu/vm_cards.h"

int spu_hook_dma_cut(spu_context* ctx);
int spu_hook_dma_cut_lsa(spu_context* ctx);
#ifdef LIFTED
#include LIFTED
#else
static void plain(spu_context* c, int by_lsa)
{
    u128* r = c->gpr;
    uint32_t lsa = r[3]._u32[0], size = r[5]._u32[0]; uint64_t ea = (uint64_t)r[4]._u32[0] << 32 | r[4]._u32[1];
    while (size) {
        uint32_t n = 1;
        if (size > 1) n = 2;
        if (size > 3) n = 4;
        if (size > 7) n = 8;
        if (size > 15) n = size - size % 16;
        if (size > 16383) n = 16384;
        if (by_lsa) {
            if (size > 7 && lsa % 16 / 8) n = 8;
            if (size > 3 && lsa % 8 / 4) n = 4;
            if (size > 1 && lsa % 4 / 2) n = 2;
            if (lsa % 2) n = 1;
        }
        spu_wrch_word(c, MFC_LSA, lsa); spu_wrch_word(c, MFC_EAH, (uint32_t)(ea >> 32)); spu_wrch_word(c, MFC_EAL, (uint32_t)ea);
        spu_wrch_word(c, MFC_Size, n); spu_wrch(c, MFC_TagID, r[6]); spu_wrch(c, MFC_Cmd, r[7]);
        size -= n; lsa += n; ea += n;
    }
}
static void lifted_cut(spu_context* c) { plain(c, 0); }
static void lifted_cut_lsa(spu_context* c) { plain(c, 1); }
#endif

#define ARENA 0x40000u                  /* four pages of 64 KB, from guest 0x10000 */
#define BASE  0x10000u
static uint32_t s_told[64][2], s_ntold, s_woke;
static void told(uint32_t ea, uint32_t size) { if (s_ntold < 64) { s_told[s_ntold][0] = ea; s_told[s_ntold][1] = size; } s_ntold++; }
static void woke(uint32_t ea) { s_woke += ea; }
static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 11); }

typedef struct {
    uint8_t mem[ARENA], ls[SPU_LS_SIZE], cards[(BASE + ARENA) >> VM_CARD_SHIFT], coh[(BASE + ARENA) >> 10];
    uint32_t told[64][2], ntold, woke, tags, rea, rlsa, rn, latch[5]; unsigned long xfers;
} Out;

int main(void)
{
    extern uint8_t g_vm_page_bitmap[65536 / 8];
    vm_base = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (vm_base == MAP_FAILED) return 2;
    g_vm_page_bitmap[0] = 0x1E;         /* pages 1 to 4 */
    spu_context* c = (spu_context*)calloc(1, sizeof *c);
    if (!c->ls) *(uint8_t**)&c->ls = (uint8_t*)calloc(1, SPU_LS_SIZE);
    mfc_engine* e = mfc_for(c);
    g_spu_xfer_log = 0; g_spu_ovl_note = 0; g_spu_put_hook = told; g_spu_wake_fire = woke;
    uint8_t *mem0 = malloc(ARENA), *ls0 = malloc(SPU_LS_SIZE);
    static Out o[2];
    unsigned bad = 0, pieces = 0, refused = 0;
    static const uint32_t cmds[] = { 0x40, 0x41, 0x42, 0x20, 0x21, 0x22 };
    for (unsigned k = 0; k < 4000; k++) {
        if (!(k & 63)) {
            for (uint32_t i = 0; i < ARENA; i++) mem0[i] = (uint8_t)rnd();
            for (uint32_t i = 0; i < SPU_LS_SIZE; i++) ls0[i] = (uint8_t)rnd();
        }
        const int by = (int)(k & 1);
        const uint32_t how = rnd() % 8, size = how == 0 ? 0 : how < 3 ? rnd() % 64 : how < 6 ? (rnd() % 64) * 16 : how == 6 ? rnd() % 0x9000 : (rnd() % 0x900) * 16;
        const uint32_t part = how < 3 || how == 6 ? rnd() & 15 : 0;       /* the MFC wants the same offset in a quadword on both sides */
        const uint32_t lsa = ((rnd() % (SPU_LS_SIZE - 0x9010)) & ~15u) + part, ea = BASE + ((rnd() % (ARENA - 0x9010)) & ~15u) + part;
        const uint32_t cmd = cmds[rnd() % 6], tag = rnd() & 63, tags = rnd(), stall = rnd() % 4 ? 0 : rnd(), res = rnd();
        const int img = (int[]){ 2, 5, 6 }[rnd() % 3], armed = (int)(rnd() & 1);
        const uint32_t wake = rnd() % 4 ? 0 : (ea & ~3u) + (rnd() % 80) * 4;
        u128 r[8]; for (int i = 0; i < 8; i++) for (int j = 0; j < 4; j++) r[i]._u32[j] = rnd();
        r[3]._u32[0] = lsa; r[4]._u32[0] = 0; r[4]._u32[1] = ea; r[5]._u32[0] = size; r[6]._u32[0] = tag; r[7]._u32[0] = cmd;
        for (int w = 0; w < 2; w++) {
            Out* q = &o[w];
            memcpy(vm_base + BASE, mem0, ARENA); memcpy(c->ls, ls0, SPU_LS_SIZE); memcpy(c->gpr, r, sizeof r);
            memset(g_vm_cards, 0, sizeof q->cards); g_vm_card_epoch = 7;
            memset(g_spu_coh_bitmap, 0, sizeof q->coh);
            *(volatile int*)&g_spu_coh_armed_line.v = armed;
            if (armed) for (int i = 0; i < 4; i++) { const uint32_t l = ((ea >> 7) + ((res >> (8 * i)) & 31u)) & 0x7FFu; g_spu_coh_bitmap[l >> 3] |= (uint8_t)(1u << (l & 7)); }
            s_ntold = s_woke = 0; memset(s_told, 0, sizeof s_told); g_spu_wake_ea = wake; t_spu_xfers = 0;
            c->mfc_lsa = c->mfc_eah = c->mfc_eal = c->mfc_size = c->mfc_tag = 9; c->list_stall_mask = stall; c->image_id = img;
            e->tag_completed = tags; e->rep_ea = 0; e->rep_lsa = 0; e->rep_n = 0;
            if (w == 0) { if (by) lifted_cut_lsa(c); else lifted_cut(c); pieces += t_spu_xfers; }
            else if (!(by ? spu_hook_dma_cut_lsa(c) : spu_hook_dma_cut(c))) { refused++; if (by) lifted_cut_lsa(c); else lifted_cut(c); }
            memcpy(q->mem, vm_base + BASE, ARENA); memcpy(q->ls, c->ls, SPU_LS_SIZE); memcpy(q->cards, g_vm_cards, sizeof q->cards);
            memcpy(q->coh, g_spu_coh_bitmap, sizeof q->coh); memcpy(q->told, s_told, sizeof s_told);
            q->ntold = s_ntold; q->woke = s_woke; q->tags = e->tag_completed; q->rea = e->rep_ea; q->rlsa = e->rep_lsa; q->rn = e->rep_n;
            q->latch[0] = c->mfc_lsa; q->latch[1] = c->mfc_eah; q->latch[2] = c->mfc_eal; q->latch[3] = c->mfc_size; q->latch[4] = c->mfc_tag;
            q->xfers = t_spu_xfers;
        }
        if (memcmp(&o[0], &o[1], sizeof o[0]) && ++bad <= 10)
            printf("%u DIFFERENT: by_lsa %d cmd %02X ea %08X lsa %05X size %u img %d armed %d transfers %lu/%lu\n", k, by, cmd, ea, lsa, size, img, armed, o[0].xfers, o[1].xfers);
    }
    printf("cut transfers: 4000 tried, %u pieces, %u refused, %u different\n", pieces, refused, bad);
    return bad || refused || pieces < 4000;
}

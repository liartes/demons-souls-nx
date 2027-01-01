/*
 * mfc_quick_xfer (spu_dma.h) does what mfc_fast_xfer does without it: random transfers, each run both ways from the same
 * state, then the local store, the guest's memory, the engine, the store cards, the reservations, what the put hook and
 * the wake were told, and the counters compared.
 *
 * Build: as test_spu_mfc_slots.c, compiled in here for its stubs (this file in its place). Exit code 0: no difference.
 */
#define main slots_main
#include "test_spu_mfc_slots.c"
#undef main
#include <string.h>
#include <sys/mman.h>
#include "ps3emu/vm_cards.h"

#define ARENA 0x40000u                  /* four pages of 64 KB, from guest 0x10000 */
#define BASE  0x10000u
static uint32_t s_told[64][2], s_ntold, s_woke;
static void told(uint32_t ea, uint32_t size) { if (s_ntold < 64) { s_told[s_ntold][0] = ea; s_told[s_ntold][1] = size; } s_ntold++; }
static void woke(uint32_t ea) { s_woke += ea; }
static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)(rs >> 11); }

typedef struct {
    uint8_t mem[ARENA], ls[SPU_LS_SIZE], cards[(BASE + ARENA) >> VM_CARD_SHIFT], coh[(BASE + ARENA) >> 10];
    uint32_t told[64][2], ntold, woke, tags, rea, rlsa, rn, wws; unsigned long xfers; int rc;
} Out;

int main(void)
{
    extern uint8_t g_vm_page_bitmap[65536 / 8];
    extern volatile unsigned g_wws_batch_gets;
    vm_base = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (vm_base == MAP_FAILED) return 2;
    g_vm_page_bitmap[0] = 0x0E;         /* pages 1 to 3: page 4 is there, but not marked */
    spu_context* c = (spu_context*)calloc(1, sizeof *c);
    uint8_t* ls = c->ls ? c->ls : NULL; (void)ls;
#ifdef SPU_LS_EXTERNAL
#endif
    if (!c->ls) *(uint8_t**)&c->ls = (uint8_t*)calloc(1, SPU_LS_SIZE);
    mfc_engine* e = mfc_for(c);
    g_spu_xfer_log = 0; g_spu_ovl_note = 0; g_spu_put_hook = told; g_spu_wake_fire = woke;
    uint8_t *mem0 = malloc(ARENA), *ls0 = malloc(SPU_LS_SIZE);
    static Out o[2];
    unsigned quick = 0, bad = 0, refused = 0;
    static const uint32_t cmds[] = { 0x40, 0x41, 0x42, 0x20, 0x21, 0x22 };
    for (unsigned k = 0; k < 6000; k++) {
        if (!(k & 63)) {
            for (uint32_t i = 0; i < ARENA; i++) mem0[i] = (uint8_t)rnd();
            for (uint32_t i = 0; i < SPU_LS_SIZE; i++) ls0[i] = (uint8_t)rnd();
        }
        const uint32_t how = rnd() % 16;
        uint32_t size = (rnd() % 17) * 16, ea = BASE - 0x100 + (rnd() % (ARENA + 0x100)), lsa = rnd() % SPU_LS_SIZE;
        if (how) { ea &= ~15u; lsa &= ~15u; } else if (rnd() & 1) lsa = (lsa & ~15u) | (ea & 15u);
        if (how == 1) size = rnd() % 0x4100;
        if (how >= 13) size = (rnd() % 0x410) * 16;
        if (how == 2) size = 1u << (rnd() % 5);
        if (how == 3) ea = (ea & 0xFFFF0000u) + 0x10000u - (rnd() % 20) * 16;
        if (how == 4) lsa = SPU_LS_SIZE - (rnd() % 20) * 16;
        if (how == 5) lsa |= SPU_LS_SIZE;
        if (how == 6) lsa = 0xC00;
        const uint32_t cmd = cmds[rnd() % 6], tag = rnd() & 31, stall = rnd() % 4 ? 0 : rnd(), tags = rnd(), eah = rnd() % 8 ? 0 : 1;
        const int img = (int[]){ 2, 5, 7, 22, 23, 2, 6, 2 }[rnd() % 8], pol = rnd() % 32 == 0, armed = (int)(rnd() & 1);
        const uint32_t wake = rnd() % 4 ? 0 : (ea & ~3u) + (rnd() % 80) * 4, res = rnd();
        const uint32_t rep = rnd() % 4 == 0;
        for (int w = 0; w < 2; w++) {
            Out* r = &o[w];
            memcpy(vm_base + BASE, mem0, ARENA); memcpy(c->ls, ls0, SPU_LS_SIZE);
            memset(g_vm_cards, 0, sizeof r->cards); g_vm_card_epoch = 7;
            memset(g_spu_coh_bitmap, 0, sizeof r->coh);
            *(volatile int*)&g_spu_coh_armed_line.v = armed;
            if (armed) for (int i = 0; i < 4; i++) { const uint32_t l = ((ea >> 7) + ((res >> (8 * i)) & 7u) - 3u) & 0x7FFu; g_spu_coh_bitmap[l >> 3] |= (uint8_t)(1u << (l & 7)); }
            s_ntold = s_woke = 0; memset(s_told, 0, sizeof s_told); g_spu_wake_ea = wake; g_wws_batch_gets = 0; t_spu_xfers = 0;
            c->mfc_lsa = lsa; c->mfc_eah = eah; c->mfc_eal = ea; c->mfc_size = size; c->mfc_tag = tag; c->list_stall_mask = stall;
            c->image_id = img; c->policy_mode = pol; e->tag_completed = tags;
            e->rep_ea = rep ? ea : 0; e->rep_lsa = rep ? lsa : 0; e->rep_n = 3;
            s_mfc_calm_gen = w ? ps3_env_gen : ~0u; s_mfc_stir_gen = w ? ~0u : ps3_env_gen;
            if (w) {                    /* does the quick one take it? (asked apart, on the same state) */
                const mfc_engine was = *e; const int q = mfc_quick_xfer(e, c, cmd); quick += (unsigned)q;
                if (!q && (memcmp(&was, e, sizeof was) || t_spu_xfers || s_ntold || memcmp(vm_base + BASE, mem0, ARENA) || memcmp(c->ls, ls0, SPU_LS_SIZE))) { bad++; printf("%u: refused, but something changed\n", k); }
                r->rc = q ? 0 : mfc_fast_xfer(e, c, cmd);
            } else r->rc = mfc_fast_xfer(e, c, cmd);
            memcpy(r->mem, vm_base + BASE, ARENA); memcpy(r->ls, c->ls, SPU_LS_SIZE); memcpy(r->cards, g_vm_cards, sizeof r->cards);
            memcpy(r->coh, g_spu_coh_bitmap, sizeof r->coh); memcpy(r->told, s_told, sizeof s_told);
            r->ntold = s_ntold; r->woke = s_woke; r->tags = e->tag_completed; r->rea = e->rep_ea; r->rlsa = e->rep_lsa; r->rn = e->rep_n;
            r->wws = g_wws_batch_gets; r->xfers = t_spu_xfers;
        }
        refused += o[0].rc != 0;
        if (memcmp(&o[0], &o[1], sizeof o[0])) {
            if (++bad <= 10) printf("%u DIFFERENT: cmd %02X ea %08X lsa %05X size %u img %d armed %d rc %d/%d tags %08X/%08X\n", k, cmd, ea, lsa, size, img, armed, o[0].rc, o[1].rc, o[0].tags, o[1].tags);
        }
    }
    printf("quick transfers: 6000 tried, %u by the quick way, %u left to the full one, %u different\n", quick, refused, bad);
    return bad || quick < 1500;
}

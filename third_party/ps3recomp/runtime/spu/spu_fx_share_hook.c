/*
 * ps3recomp - Demon's Souls' particles, SPU images spu_0004_at_0178CC00 and spu_0005_at_0179CD00 (image_id 5 and 6), each
 * on two host threads (spu_lifter.py --native-block: see spu_ring_hook.c for what a hook returns).
 *
 * One task a picture each: 7.3 and 3.3 ms of a console's core. Both have the same region 0x4768, which takes a list of
 * effects, 32 bytes each, in lots of 10 (the loop at 0x4958): each effect is read, worked on and written back with its
 * vertices, at the address the PPU gave it, and at the end of each lot {list, number done so far} goes to a queue (0x5610).
 * HighGraphics, about to draw effect n, waits until that number has come to it: 3 to 6 ms in half the pictures, up to 10.
 *
 * Here two threads take the effects one after the other, from the start, each the next one nobody has. What goes to the
 * queue is the number of effects done with none missing before it, from the thread that finds it has grown (one at a time:
 * the numbers go up). The second thread is a copy of the task's context and local store as the loop starts, and leaves at
 * the end of the loop: nothing of what the task does afterwards. The task goes on once the second has written its last
 * effect. The queue holds 250 entries, and HighGraphics empties it before the next picture's lists: an entry an effect fits.
 *
 * What allows it: no effect reads or writes what another one writes. (The game's own pipeline has the next effects read
 * before the last ones are written; checked on the transfers of 490 and 198 tasks, 2026-12-24.)
 *
 * SPU_FX_SHARE (live): the fewest effects of a list to share (default 8); 0 never. SPU_FX_SHARE_IMAGES: 1 the first image,
 * 2 the second (default), 3 both. SPU_FX_SHARE_LOT: effects taken at a time, 1 to 10 (default 1). SPU_FX_SHARE_LOG=1: a line
 * every 600 pictures; 2: with the time of each effect of that one.
 */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_async_pool.h"
#include "../platform/plat.h"

extern int  spu_run_with_halt(void (*entry)(spu_context*), spu_context* ctx);
extern void spu_indirect_branch(spu_context* ctx);
extern void spu_coh_unregister(spu_context* ctx);
extern void spu_mfc_release(spu_context* ctx);
extern void spu_tail_flush(void);
#ifdef __SWITCH__
extern void nx_place_spu(int image);
extern int  nx_trace_job_begin(uint64_t*, uint64_t*);
extern void nx_trace_job_end(int, const uint64_t*, uint64_t, uint64_t);
#endif

enum { FX_IDLE, FX_QUEUED, FX_RUNNING, FX_DONE, FX_GIVEN_UP };
#define FX_MOST 256u
typedef struct {
    int state;                      /* FX_* */
    uint32_t list, n, helped;
    uint32_t next;                  /* the first effect nobody has taken */
    uint8_t done[FX_MOST];
    uint32_t pushed;                /* the last number for the queue; under `pushing` */
    int pushing;
    spu_context* c;                 /* the second thread's context */
    plat_event ev;
    uint32_t us[FX_MOST];           /* (the log's) */
    unsigned pictures, effects, effects_helped, given_up;
    uint64_t sum_us, top_us, top2_us, top_at, long_us;
    int64_t t0;
} fx_share;
static fx_share s_fx[2];             /* of image_id 5 and 6 */
/* The list this thread works on, whether as the second thread; the effects it is on; whether it is at the queue. */
static _Thread_local fx_share* t_fx;
static _Thread_local int t_second, t_pushing;
static _Thread_local uint32_t t_at, t_k;
static _Thread_local int64_t t_since;

static int fx_share_least(void) { static int v = 8; PS3_KNOB(v, ps3_env_int("SPU_FX_SHARE", 8)); return v; }
static int fx_share_log(void) { static int v = 0; PS3_KNOB(v, ps3_env_int("SPU_FX_SHARE_LOG", 0)); return v; }
static uint32_t fx_share_lot(void)
{
    static int v = 1;
    PS3_KNOB(v, ps3_env_int("SPU_FX_SHARE_LOT", 1));
    return v < 1 ? 1u : v > 10 ? 10u : (uint32_t)v;
}

/* The next effects, for the registers of the loop: r99 how many, r112 the address of the first, r105 the number the lifted
 * code would send at their end: 0, nothing. */
static int fx_take(fx_share* s, spu_context* ctx)
{
    const uint32_t lot = fx_share_lot(), at = __atomic_fetch_add(&s->next, lot, __ATOMIC_ACQ_REL);
    if (at >= s->n) return 0;
    const uint32_t k = s->n - at < lot ? s->n - at : lot;
    t_at = at; t_k = k;
    ctx->gpr[99]._u32[0] = k;
    ctx->gpr[112]._u32[0] = s->list + 32u * at;
    ctx->gpr[105]._u32[0] = 0u - k;
    if (t_second) __atomic_fetch_add(&s->helped, k, __ATOMIC_RELAXED);
    if (fx_share_log()) t_since = plat_clock_now();
    return 1;
}

static uint32_t fx_done(fx_share* s)       /* (under `pushing`) */
{
    uint32_t p = s->pushed;
    while (p < s->n && __atomic_load_n(&s->done[p], __ATOMIC_SEQ_CST)) p++;
    return p;
}

/* Whether the number of effects done has grown and is for this thread to send: the entry is made, `pushing` kept until it is
 * in. Who finds another thread at the queue leaves it to that one, which looks again after. */
static int fx_push(fx_share* s, spu_context* ctx)
{
    if (__atomic_exchange_n(&s->pushing, 1, __ATOMIC_SEQ_CST)) return 0;
    const uint32_t p = fx_done(s);
    if (p <= s->pushed) { __atomic_store_n(&s->pushing, 0, __ATOMIC_SEQ_CST); return 0; }
    s->pushed = p; t_pushing = 1;
    const uint32_t at = ctx->gpr[1]._u32[0] + 0x20u;
    u128 q = spu_ls_read128(ctx, at);
    q._u32[0] = s == &s_fx[0]; q._u32[1] = p;       /* (the list's number: 1 the first image's, 0 the second's) */
    spu_ls_write128(ctx, at, q);
    return 1;
}

static void fx_second(void* list)
{
    fx_share* const s = (fx_share*)list;
    int was = FX_QUEUED;
    if (!__atomic_compare_exchange_n(&s->state, &was, FX_RUNNING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s->state, FX_IDLE, __ATOMIC_RELEASE);      /* the task has done them all before this thread ran */
        return;
    }
    spu_context* const c = s->c;
#ifdef __SWITCH__
    nx_place_spu(c->image_id);
    uint64_t t0, cpu0; const uint64_t stamp[2] = {0, 0};
    const int traced = nx_trace_job_begin(&t0, &cpu0);
#endif
    t_fx = s; t_second = 1; t_pushing = 0; t_k = 0;
    if (fx_take(s, c)) {
        c->pc = 0x4958u;
        if (spu_run_with_halt(spu_indirect_branch, c)) fprintf(stderr, "[fx-share] the second thread stopped before the end of its effects\n");
    }
    t_fx = NULL; t_second = 0;
    spu_coh_unregister(c);
    spu_mfc_release(c);
#ifdef __SWITCH__
    if (traced) nx_trace_job_end(30 + (int)c->image_id, stamp, t0, cpu0);
#endif
    __atomic_store_n(&s->state, FX_DONE, __ATOMIC_RELEASE);
    plat_event_set(&s->ev);
}

/* Before 0x4958, the loop's first pass: r99 the effects of the list, r112 its address. */
int spu_hook_fx_share(spu_context* ctx)
{
    const int least = fx_share_least();
    static int images = 3;
    PS3_KNOB(images, ps3_env_int("SPU_FX_SHARE_IMAGES", 2));
    const uint32_t n = ctx->gpr[99]._u32[0], which = (uint32_t)ctx->image_id - 5u;
    t_fx = NULL;
    if (least <= 0 || n < (uint32_t)least || n > FX_MOST || which > 1u || !(images >> which & 1)) return 0;
    fx_share* const s = &s_fx[which];
    int was = FX_IDLE;
    if (!__atomic_compare_exchange_n(&s->state, &was, FX_QUEUED, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 0;
    if (!s->c) {
        s->c = (spu_context*)aligned_alloc(64, (sizeof(spu_context) + 63u) & ~(size_t)63u);
        if (!s->c || !plat_event_init(&s->ev)) { free(s->c); s->c = NULL; __atomic_store_n(&s->state, FX_IDLE, __ATOMIC_RELEASE); return 0; }
    }
    spu_context* const c = s->c;
    const size_t after = offsetof(spu_context, ls_store) + SPU_LS_SIZE;
    memcpy(c, ctx, offsetof(spu_context, ls_store));
    memcpy(c->ls_store, ctx->ls, SPU_LS_SIZE);
    memcpy((uint8_t*)c + after, (const uint8_t*)ctx + after, sizeof *c - after);
    c->ls = c->ls_store;
    c->resv_ea = 0; c->resv_valid = 0; c->mfc_slot1 = 0; c->ch_wait_cv = c->ch_wait_lock = NULL;
    s->list = ctx->gpr[112]._u32[0]; s->n = n; s->helped = 0; s->pushed = 0; s->pushing = 0;
    memset(s->done, 0, n);
    if (fx_share_log()) s->t0 = plat_clock_now();
    __atomic_store_n(&s->next, 0u, __ATOMIC_RELEASE);
    t_fx = s; t_second = 0; t_pushing = 0;
    fx_take(s, ctx);                   /* (before the second thread is there to take them all) */
    if (!spu_async_pool_start(fx_second, s, 0)) {
        __atomic_store_n(&s->state, FX_IDLE, __ATOMIC_RELEASE);
        ctx->gpr[99]._u32[0] = n; ctx->gpr[105]._u32[0] = 0; t_fx = NULL;
    }
    return 0;
}

static void fx_say(fx_share* s, int log, uint32_t n, uint32_t helped)
{
    uint32_t sum = 0, top = 0, top2 = 0, at = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t u = s->us[i]; sum += u;
        if (u > top) { top2 = top; top = u; at = i; } else if (u > top2) top2 = u;
    }
    s->pictures++; s->effects += n; s->effects_helped += helped;
    s->sum_us += sum; s->top_us += top; s->top2_us += top2; s->top_at += at; s->long_us += (uint64_t)(plat_clock_now() - s->t0) / 1000u;
    if (s->pictures % 600) return;
    const double k = 1.0 / s->pictures;
    fprintf(stderr, "[fx-share] image %d, %u lists: %.1f effects, %.1f by the second thread (too late %u times); %.2f ms of work in %.2f; the longest effect %.2f, the next %.2f, at %.1f of the list\n",
            (int)(s - s_fx) + 5, s->pictures, s->effects * k, s->effects_helped * k, s->given_up, s->sum_us * k * 1e-3, s->long_us * k * 1e-3, s->top_us * k * 1e-3,
            s->top2_us * k * 1e-3, s->top_at * k);
    if (log > 1) {
        char line[1400]; int o = 0;
        for (uint32_t i = 0; i < n && o < 1380; i++) o += snprintf(line + o, sizeof line - (size_t)o, " %u", s->us[i]);
        fprintf(stderr, "[fx-share] us:%s\n", line);
    }
    s->pictures = s->effects = s->effects_helped = s->given_up = 0;
    s->sum_us = s->top_us = s->top2_us = s->top_at = s->long_us = 0;
}

/* At 0x5638, some effects done, or an entry put in the queue. 0 as the lifted code; 1 the next effects (0x4958); 2 the second
 * thread leaves; 3 an entry for the queue (0x5610, which comes back here). */
int spu_hook_fx_more(spu_context* ctx)
{
    fx_share* const s = t_fx;
    if (!s) return 0;
    if (t_pushing) { t_pushing = 0; __atomic_store_n(&s->pushing, 0, __ATOMIC_SEQ_CST); }
    if (t_k) {
        if (t_since && fx_share_log())
            for (uint32_t i = 0; i < t_k; i++) s->us[t_at + i] = (uint32_t)((plat_clock_now() - t_since) / 1000 / t_k);
        for (uint32_t i = 0; i < t_k; i++) __atomic_store_n(&s->done[t_at + i], 1, __ATOMIC_SEQ_CST);
        t_k = 0;
    }
    if (fx_push(s, ctx)) return 3;
    if (fx_take(s, ctx)) return 1;
    if (t_second) { ctx->host_depth = 1; return 2; }      /* (a plain return, to spu_run_with_halt) */
    int was = FX_QUEUED;
    if (__atomic_compare_exchange_n(&s->state, &was, FX_GIVEN_UP, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) s->given_up++;
    else {
        if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != FX_DONE) spu_tail_flush();
        for (int i = 0; __atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != FX_DONE; i++) if (i > 400) plat_event_wait(&s->ev, 1);
        if (fx_push(s, ctx)) return 3;     /* (it comes back here with the state as it is) */
        const uint32_t n = s->n, helped = s->helped;
        if (fx_share_log()) fx_say(s, fx_share_log(), n, helped);
        __atomic_store_n(&s->state, FX_IDLE, __ATOMIC_RELEASE);
    }
    t_fx = NULL;
    ctx->gpr[99]._u32[0] = 0;
    ctx->gpr[105]._u32[0] = s->n;
    return 0;
}

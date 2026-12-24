/*
 * ps3recomp - the sound's SPU work done in the PPU thread that asks for it (desnx, 2026-12-18).
 *
 * Demon's Souls mixes its sound in MultiStream's synth, an SPU thread (image 11, spu_0010_at_01818080). Its PPU
 * partner, MOMixerThread, sends it one event a round on a queue the synth bound as spuq 0x01012000; the synth answers
 * on its port 58, MOMixerThread waits for that answer and copies the synth's output into cellAudio port 1. So each
 * round (~188 a second) wakes two threads in turn, and the synth's thread wants a core of its own at once.
 *
 * SPU_AUDIO_HLE=1 runs the round in MOMixerThread instead, as it sends the event: sys_event_port_send calls
 * spu_audio_hle_port_send, which runs the synth's own lifted code on the synth's own context, and the answers reach
 * MOMixerThread's queue before it waits on it. The synth's thread stays parked in its receive (a 100 ms timed wait
 * that loops) and never runs again until the game stops the synth (command 4096, left to it).
 *
 * The synth's main loop (0x8BA8, from 0x8CF0) for an event whose data1 is (cmd << 16 | arg):
 *   cmd 4080 + k, k = 0..6 through the table at 0x8D44: k 2 and 6 (0x8D60) GET the 10 880-byte voice table (EA in LS
 *   0x20680, to LS 0x21210) and answer (port 58, data cmd); k 0, 2, 4, 6 (0x8D88) then do the round (0x7418, r3 = arg)
 *   and answer again; k 1, 3, 5 do nothing. cmd 4096 stops; any other cmd does nothing.
 * The lifted 0x6C70 (the GET), 0x7418 (the round) and 0x6B88 (the answer, sys_spu_thread_send_event through the
 * mailboxes) run here as the loop would call them. The context's registers and the few fields a call changes are
 * saved before and put back after, so the parked thread finds its context as it left it; the local store is the
 * synth's state and is meant to change.
 *
 * SPU_AUDIO_HLE (read once): 0 off (the synth's thread runs as before), 1 on (default).
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_knob.h"
#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_interp.h"

#define SYN_SPUQ   0x01012000u   /* the synth's sys_spu_thread_receive_event queue number (0x6BC8) */

static spu_context* volatile s_syn_ctx;
static volatile uint32_t s_syn_q;          /* the event queue bound under SYN_SPUQ */
static volatile int s_syn_parked;          /* 1 while the synth's thread waits in that receive, touching nothing */
static pthread_mutex_t s_syn_lock = PTHREAD_MUTEX_INITIALIZER;
static spu_lifted_fn s_fn_get, s_fn_round, s_fn_answer;

static int hle_on(void)
{
    static int on = -1;
    if (on < 0) on = ps3_env_int("SPU_AUDIO_HLE", 1);
    return on;
}

/* SPU_AUDIO_HLE_TIME=1: every 5 s, the ms a second each engine's rounds took, and the rounds a second. */
#include <time.h>
static int time_on(void)
{
    static int on = -1;
    if (on < 0) on = ps3_env_int("SPU_AUDIO_HLE_TIME", 0);
    return on;
}
static inline uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static void time_add(int which, uint64_t ns)
{
    static uint64_t sum[2], t0;
    static unsigned n[2];
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    sum[which] += ns; n[which]++;
    const uint64_t t = now_ns();
    if (!t0) t0 = t;
    if (t - t0 >= 5000000000ull) {
        const double s = (double)(t - t0) / 1e9;
        fprintf(stderr, "[audio-hle] synth %.1f ms/s (%.0f rounds/s), mixer %.1f ms/s (%.0f rounds/s)\n",
                sum[0] / 1e6 / s, n[0] / s, sum[1] / 1e6 / s, n[1] / s);
        sum[0] = sum[1] = 0; n[0] = n[1] = 0; t0 = t;
    }
    pthread_mutex_unlock(&m);
}

/* spu_channels.c, as an SPU thread enters a receive (stop 0x110, got 0) and leaves it with an event (got 1): note the
 * synth's context and queue, and whether its thread waits. A round runs here only while it waits: the event before
 * the first parking, or one the thread took itself, is the thread's to finish. */
void spu_audio_hle_note_receive(spu_context* ctx, uint32_t spuq, uint32_t q, int got)
{
    if (spuq != SYN_SPUQ || !q || !hle_on()) return;
    if (s_syn_ctx == ctx) {
        pthread_mutex_lock(&s_syn_lock);                     /* (got: never while a round runs on the context) */
        s_syn_parked = !got;
        pthread_mutex_unlock(&s_syn_lock);
        return;
    }
    if (s_syn_q) return;
    spu_lifted_fn g = spu_lifted_lookup(ctx, 0x6C70), r = spu_lifted_lookup(ctx, 0x7418),
                  a = spu_lifted_lookup(ctx, 0x6B88);
    if (!g || !r || !a) {
        fprintf(stderr, "[audio-hle] spuq 0x%X img=%d: not the synth (no lifted 0x6C70/0x7418/0x6B88), left alone\n",
                spuq, ctx->image_id);
        s_syn_q = 0xFFFFFFFFu;
        return;
    }
    s_fn_get = g; s_fn_round = r; s_fn_answer = a;
    s_syn_ctx = ctx;
    s_syn_parked = 1;
    __atomic_store_n(&s_syn_q, q, __ATOMIC_RELEASE);
    fprintf(stderr, "[audio-hle] synth (img=%d spu=0x%X) parked on queue %u: its rounds now run in the sender\n",
            ctx->image_id, ctx->spu_id, q);
}

#if defined(__aarch64__)
static inline uint64_t fpcr_get(void) { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
static inline void fpcr_set(uint64_t v) { __asm__ volatile("msr fpcr, %0" : : "r"(v)); }
#endif

/* One lifted call, as a brsl from the main loop would make it. */
static void call(spu_context* c, spu_lifted_fn fn, uint32_t ret_pc)
{
    const int32_t si = (int32_t)c->image_id;
    c->gpr[0] = spu_link(ret_pc);
    c->host_depth++;
    fn(c);
    spu_call_done(c, ret_pc, si);
}

/* SPU_AUDIO_HLE_TRACE=<lines> (diagnostic): after each round, the 16-byte lines of the voice table (LS 0x21210,
 * 10,880 bytes, the PPU's) and of the state the synth hands back (LS 0x23C70, 5,376 bytes) that changed since the round
 * before, with the round's cmd and arg; at most <lines> lines in all. */
static void trace_round(const spu_context* c, uint32_t cmd, uint32_t arg)
{
    static int left = -1;
    static uint8_t prev_t[10880], prev_s[5376];
    static unsigned long long rounds;
    if (left < 0) left = ps3_env_int("SPU_AUDIO_HLE_TRACE", 0);
    if (!left) return;
    rounds++;
    const uint8_t* t = c->ls + 0x21210u, *st = c->ls + 0x23C70u;
    if (rounds == 1) { memcpy(prev_t, t, sizeof prev_t); memcpy(prev_s, st, sizeof prev_s); return; }
    for (int pass = 0; pass < 2 && left > 0; pass++) {
        const uint8_t* cur = pass ? st : t;
        uint8_t* old = pass ? prev_s : prev_t;
        const unsigned size = pass ? 5376u : 10880u;
        for (unsigned o = 0; o < size && left > 0; o += 16) {
            if (!memcmp(cur + o, old + o, 16)) continue;
            char a[40], b[40];
            for (int k = 0; k < 4; k++) {
                uint32_t x, y;
                memcpy(&x, old + o + 4 * k, 4); memcpy(&y, cur + o + 4 * k, 4);
                snprintf(a + 9 * k, 10, "%08X ", __builtin_bswap32(x));
                snprintf(b + 9 * k, 10, "%08X ", __builtin_bswap32(y));
            }
            fprintf(stderr, "[audio-trace] r%llu cmd=%u arg=%u %s+%04X: %s-> %s\n", rounds, cmd, arg,
                    pass ? "state" : "table", o, a, b);
            left--;
        }
        memcpy(old, cur, size);
    }
}

/* sys_event_port_send (sys_event.c), before the push: 1 when the event was the synth's and is done. */
int spu_audio_hle_port_send(uint32_t q, uint64_t data1, uint64_t data2, uint64_t data3)
{
    (void)data2; (void)data3;
    const uint32_t sq = __atomic_load_n(&s_syn_q, __ATOMIC_ACQUIRE);
    if (!sq || q != sq) return 0;
    const uint32_t w = (uint32_t)data1, cmd = w >> 16 & 0x7FFF, arg = w & 0xFFFF;
    if (cmd == 4096) return 0;                               /* stop: the synth's thread does it */
    if (cmd < 4080 || cmd > 4086 || (cmd - 4080) & 1) return 1;   /* the loop does nothing with it */

    spu_context* c = s_syn_ctx;
    const uint64_t t_in = time_on() ? now_ns() : 0;
    pthread_mutex_lock(&s_syn_lock);
    if (!s_syn_parked) { pthread_mutex_unlock(&s_syn_lock); return 0; }   /* busy with an event of its own */
    static SPU_ALIGN16 u128 gpr[128];
    memcpy(gpr, c->gpr, sizeof gpr);
    const uint32_t pc = c->pc, status = c->status, stop = c->stop_code, depth = c->host_depth,
                   dret = c->drain_ret_pc, lsa = c->mfc_lsa, eah = c->mfc_eah, eal = c->mfc_eal, size = c->mfc_size,
                   tag = c->mfc_tag, tmask = c->mfc_tag_mask, tstat = c->mfc_tag_status;
    const int img = c->image_id;
#if defined(__aarch64__)
    const uint64_t fpcr = fpcr_get();
    fpcr_set(fpcr | (1ull << 24));                           /* FZ, as spu_run_with_halt runs the SPU */
#endif
    /* Below the parked frames, the back chain written as a frame would be. */
    c->gpr[1]._u32[0] = (gpr[1]._u32[0] - 0x100) & ~15u;
    c->gpr[80] = spu_il(0); c->gpr[80]._u32[0] = cmd;
    c->gpr[81] = spu_il(0); c->gpr[81]._u32[0] = arg;
    if ((cmd - 4080) & 2) {                                  /* 0x8D60 */
        c->gpr[4] = spu_ila(0x21210); c->gpr[5] = spu_fsmbi(0); c->gpr[6] = spu_il(10880); c->gpr[3] = spu_ila(0x20680);
        call(c, s_fn_get, 0x8D78);
        c->gpr[5] = c->gpr[80]; c->gpr[4] = spu_fsmbi(0); c->gpr[3] = spu_ila(0x20F80);
        call(c, s_fn_answer, 0x8D88);
    }
    c->gpr[3] = c->gpr[81];                                  /* 0x8D88 */
    call(c, s_fn_round, 0x8D90);
    c->gpr[5] = c->gpr[80]; c->gpr[4] = spu_fsmbi(0); c->gpr[3] = spu_ila(0x20F80);
    call(c, s_fn_answer, 0x8DA0);
#if defined(__aarch64__)
    fpcr_set(fpcr);
#endif
    memcpy(c->gpr, gpr, sizeof gpr);
    c->pc = pc; c->status = status; c->stop_code = stop; c->host_depth = depth; c->drain_ret_pc = dret;
    c->mfc_lsa = lsa; c->mfc_eah = eah; c->mfc_eal = eal; c->mfc_size = size; c->mfc_tag = tag;
    c->mfc_tag_mask = tmask; c->mfc_tag_status = tstat; c->image_id = img;
    pthread_mutex_unlock(&s_syn_lock);
    if (t_in) time_add(0, now_ns() - t_in);

    static int n;
    if (n < 3 && ++n) fprintf(stderr, "[audio-hle] round cmd=%u arg=0x%X done in the sender\n", cmd, arg);
    trace_round(c, cmd, arg);
    return 1;
}

/* ---- The mixer (image 12, a SPURS task) -------------------------------------------------------------------------
 * Its main loop (0x6270) starts each round at 0x6360, which clears four LS words and calls 0x5F78; that calls 0xF290
 * at once, the WAIT_SIGNAL taskset syscall (num 2, spu_channels.c), and the round follows the wait. The PPU wakes it
 * with a signal (spu_taskset_signal_task); it then mixes and waits again, and the wait's entry tells the PPU the round
 * is done (spurs_ef_notify_taskset_round).
 * With SPU_AUDIO_HLE=1 the task's thread parks in that wait for good, and the signal runs the round in the thread
 * that sends it: from 0x6360 with the loop's registers, the first wait (the one the signal answers) passing at once,
 * up to the next wait, which does the wait's round-done notice and jumps back here (longjmp: the lifted frames hold
 * nothing but the call depth, put back after). The loop's registers come from the parked context: inside the wait,
 * r1 is the loop's less 48 (0x5F78's frame) and 64 (0xF290's), 0x5F78 saved r80 at loop r1 - 0x10 and 0xF290 saved r81
 * at its r1 - 0x20; the rest is as the loop left it. Both link slots (0x6378, 0x5F8C) are checked first. */
#include <setjmp.h>

static spu_context* volatile s_mix_ctx;
static volatile uint32_t s_mix_ts, s_mix_tid;
static volatile int s_mix_parked;
static pthread_mutex_t s_mix_lock = PTHREAD_MUTEX_INITIALIZER;
static SPU_ALIGN16 u128 s_mix_loop[128];       /* the loop's registers at 0x6360 */
static spu_lifted_fn s_fn_mix_round;
static _Thread_local spu_context* t_run_ctx;   /* the context this thread runs a round of, if any */
static _Thread_local int t_run_waits;
static _Thread_local jmp_buf t_run_jb;

static inline uint32_t ls32(const spu_context* c, uint32_t a)
{
    const uint8_t* p = &c->ls[a & 0x3FFFF];
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* spu_channels.c, WAIT_SIGNAL. 1: the round run here passes its first wait (the caller delivers and returns 0).
 * Does not return for a round's second wait. 0: an ordinary wait. */
int spu_audio_hle_mixer_wait(spu_context* ctx, uint32_t ts, uint32_t tid)
{
    if (t_run_ctx == ctx) {
        if (t_run_waits++ == 0) return 1;
        extern void spurs_ef_notify_taskset_round(uint32_t);
        spurs_ef_notify_taskset_round(ts);                   /* what the wait's entry tells the PPU */
        longjmp(t_run_jb, 1);
    }
    if (s_mix_ctx || ctx->image_id != 12 || !hle_on()) return 0;
    const uint32_t r1 = ctx->gpr[1]._u32[0] + 112;
    if (ls32(ctx, r1 + 0x10) != 0x6378 || ls32(ctx, r1 - 48 + 0x10) != 0x5F8C) return 0;   /* not the loop's wait */
    spu_lifted_fn f = spu_lifted_lookup(ctx, 0x6360);
    if (!f) return 0;
    s_fn_mix_round = f;
    s_mix_ts = ts; s_mix_tid = tid;
    s_mix_ctx = ctx;
    fprintf(stderr, "[audio-hle] mixer (img=12 taskset 0x%08X task %u) parks: its rounds now run in the signaller\n",
            ts, tid);
    return 0;
}

/* Around the parked task's wait on its own thread: the loop's registers taken as it parks. */
void spu_audio_hle_mixer_park(spu_context* ctx, int parked)
{
    if (ctx != s_mix_ctx) return;
    pthread_mutex_lock(&s_mix_lock);
    if (parked) {
        const uint32_t r1 = ctx->gpr[1]._u32[0] + 112;
        if (ls32(ctx, r1 + 0x10) == 0x6378 && ls32(ctx, r1 - 48 + 0x10) == 0x5F8C) {
            memcpy(s_mix_loop, ctx->gpr, sizeof s_mix_loop);
            s_mix_loop[1]._u32[0] = r1;
            memcpy(&s_mix_loop[80], &ctx->ls[(r1 - 0x10) & 0x3FFFF], 16);
            memcpy(&s_mix_loop[81], &ctx->ls[(r1 - 48 - 0x20) & 0x3FFFF], 16);
            for (int i = 0; i < 4; i++) {                    /* (LS is big-endian words; gpr lanes are host words) */
                s_mix_loop[80]._u32[i] = __builtin_bswap32(s_mix_loop[80]._u32[i]);
                s_mix_loop[81]._u32[i] = __builtin_bswap32(s_mix_loop[81]._u32[i]);
            }
            s_mix_parked = 1;
        }
    } else s_mix_parked = 0;
    pthread_mutex_unlock(&s_mix_lock);
}

/* spu_taskset_signal_task, first: 1 when it was the parked mixer's signal and its round is done. */
int spu_audio_hle_mixer_signal(uint32_t ts, uint32_t tid)
{
    spu_context* c = s_mix_ctx;
    if (!c || ts != s_mix_ts || tid != s_mix_tid) return 0;
    pthread_mutex_lock(&s_mix_lock);
    if (!s_mix_parked || t_run_ctx) { pthread_mutex_unlock(&s_mix_lock); return 0; }
    const uint64_t t_in = time_on() ? now_ns() : 0;
    /* SPU_MIX_SKIP=<n> (live, default 16, 0 off): Demon's Souls sends cellSurMixer nothing (port 0 silent from the
     * boot to the Initiation's fights, Ryujinx and the Erista), yet its rounds cost ~35 ms a second on the Lite; once 64 rounds in a row were silent (their eight inverse FFTs all took the
     * silent path, spu_ifft_hook.c: every channel's spectrum and overlap zero, so the 32-block port ring holds
     * zeros), only one round in n runs; the others only do what tells the PPU a round is done: bit 0x0001 of the
     * taskset's SPU->PPU event flag (the round's atomic at 0x77EC) and the wait's notice. A round that runs and is
     * not silent starts the count again. */
    static int skip_n = 16;
    PS3_KNOB(skip_n, ps3_env_int("SPU_MIX_SKIP", 16));
    static unsigned silent_run, skip_tick;
    extern volatile unsigned g_ifft_calls, g_ifft_loud;
    extern int spurs_ef_set_taskset_flags(uint32_t, uint16_t);
    if (skip_n > 1 && silent_run >= 64u && ++skip_tick % (unsigned)skip_n != 0u &&
        spurs_ef_set_taskset_flags(ts, 0x0001u)) {   /* the round's end: its flag set (0x77EC's atomic) */
        pthread_mutex_unlock(&s_mix_lock);
        extern void spurs_ef_notify_taskset_round(uint32_t);
        spurs_ef_notify_taskset_round(ts);
        if (t_in) time_add(1, now_ns() - t_in);
        return 1;
    }
    const unsigned ifft_calls0 = g_ifft_calls, ifft_loud0 = g_ifft_loud;
    static SPU_ALIGN16 u128 gpr[128];
    memcpy(gpr, c->gpr, sizeof gpr);
    const uint32_t pc = c->pc, status = c->status, stop = c->stop_code, depth = c->host_depth,
                   dret = c->drain_ret_pc, lsa = c->mfc_lsa, eah = c->mfc_eah, eal = c->mfc_eal, size = c->mfc_size,
                   tag = c->mfc_tag, tmask = c->mfc_tag_mask, tstat = c->mfc_tag_status, atom = c->atomic_stat;
    const int img = c->image_id;
#if defined(__aarch64__)
    const uint64_t fpcr = fpcr_get();
    fpcr_set(fpcr | (1ull << 24));
#endif
    memcpy(c->gpr, s_mix_loop, sizeof s_mix_loop);
    int ended = 0;
    t_run_ctx = c; t_run_waits = 0;
    if (!setjmp(t_run_jb)) {
        c->host_depth = 1;
        s_fn_mix_round(c);
        while (g_spu_trampoline_fn) { void (*f)(spu_context*) = g_spu_trampoline_fn; g_spu_trampoline_fn = 0; f(c); }
    } else ended = 1;
    g_spu_trampoline_fn = 0;
    t_run_ctx = 0;
    silent_run = (g_ifft_calls != ifft_calls0 && g_ifft_loud == ifft_loud0) ? silent_run + 1u : 0u;
#if defined(__aarch64__)
    fpcr_set(fpcr);
#endif
    memcpy(c->gpr, gpr, sizeof gpr);
    c->pc = pc; c->status = status; c->stop_code = stop; c->host_depth = depth; c->drain_ret_pc = dret;
    c->mfc_lsa = lsa; c->mfc_eah = eah; c->mfc_eal = eal; c->mfc_size = size; c->mfc_tag = tag;
    c->mfc_tag_mask = tmask; c->mfc_tag_status = tstat; c->atomic_stat = atom; c->image_id = img;
    pthread_mutex_unlock(&s_mix_lock);
    if (t_in) time_add(1, now_ns() - t_in);
    static int n;
    if ((n < 3 || !ended) && n < 20 && ++n)
        fprintf(stderr, "[audio-hle] mixer round %s in the signaller (caller %p)\n",
                ended ? "done" : "LEFT WITHOUT WAITING", __builtin_return_address(0));
    return 1;
}

/* A plugin for plugin_load_check: it uses every function of the table (des_plugin.h) and keeps what it saw, which the
 * check reads through probe_get. Built twice: as it is, and with PROBE_NO_INIT (a library without des_plugin_init). */
#include "../des_plugin.h"

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

typedef struct probe_state {
    uint32_t version, size;
    char disc[16];
    int guest_ok;       /* guest() gave the bytes the check put there */
    int find_none_ok;   /* find() of an address with no function gave NULL */
    int bad_hook_rc;    /* hook() without a target */
    int hook_rc;
    int on_frame_rc;
    unsigned fired;     /* the hook's calls */
    unsigned frames;
} probe_state;

static probe_state s;
static const des_plugin_api* s_api;
static des_game_fn s_target;
static des_game_fn s_orig;

#define PROBE_ADDR 0x00100000u   /* the check's game function; its guest bytes: 0xDEADBEEF at 0x20 */

static void my_fn(des_plugin_ctx* ctx)
{
    s.fired++;
    s_api->gpr(ctx)[4] = s_api->gpr(ctx)[3] * 2;
    s_api->fpr(ctx)[1] = 2.5;
    s_orig(ctx);
}

static void every_frame(void* user)
{
    (void)user;
    s.frames++;
}

EXPORT const probe_state* probe_get(void) { return &s; }
EXPORT int probe_unhook(void) { return s_api->unhook(s_target); }

#ifndef PROBE_NO_INIT
EXPORT int des_plugin_init(const des_plugin_api* api)
{
    const unsigned char* g;
    int i;
    s_api = api;
    s.version = api->version;
    s.size = api->size;
    for (i = 0; api->disc[i] && i < 15; i++) s.disc[i] = api->disc[i];
    g = (const unsigned char*)api->guest(0x20);
    s.guest_ok = g && g[0] == 0xDE && g[1] == 0xAD && g[2] == 0xBE && g[3] == 0xEF;
    s.find_none_ok = api->find(0x0DEAD000u) == 0;
    s_target = api->find(PROBE_ADDR);
    s.bad_hook_rc = api->hook(0, my_fn, &s_orig);
    s.hook_rc = s_target ? api->hook(s_target, my_fn, &s_orig) : -2;
    s.on_frame_rc = api->on_frame(every_frame, 0);
    api->log("probe", "hooked 0x%08X (rc %d)", PROBE_ADDR, s.hook_rc);
    return s.hook_rc;
}
#endif

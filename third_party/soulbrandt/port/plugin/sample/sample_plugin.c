/* A sample native plugin (docs/143 section 8): logs each character sound bank the game loads, and a line every
 * 600 frames. Build it as a .dll (.so): the port's CMake has it as the target des_sample_plugin.
 *
 * It hooks the game's sound bank load (0x003DF118 on the US disc; the others' in load_address, each 0x1C before the
 * function's row 0x003DF134 in port/regions/), whose first argument (r3) is the bank's ID, and calls the game's own
 * code after. */
#include "../des_plugin.h"

#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

static const des_plugin_api* s_api;
static des_game_fn s_load;   /* the game's own bank load */
static unsigned s_frames;

/* The bank load's PS3 address on each disc (from port/regions/: the same function). */
static uint32_t load_address(const char* disc)
{
    if (!strcmp(disc, "BLUS30443")) return 0x003DF118u;
    if (!strcmp(disc, "BLES00932")) return 0x003DFEF8u;
    if (!strcmp(disc, "BCJS30022")) return 0x003DD408u;
    if (!strcmp(disc, "BCAS20071")) return 0x003DD480u;
    return 0;
}

static void my_load(des_plugin_ctx* ctx)
{
    s_api->log("sample", "the game loads character sound bank %u", (unsigned)(uint32_t)s_api->gpr(ctx)[3]);
    s_load(ctx);
}

static void every_frame(void* user)
{
    (void)user;
    if (++s_frames % 600 == 0) s_api->log("sample", "%u frames", s_frames);
}

EXPORT int des_plugin_init(const des_plugin_api* api)
{
    if (api->version < 1) return 1;
    s_api = api;
    const uint32_t at = load_address(api->disc);
    des_game_fn load = at ? api->find(at) : 0;
    if (!load) {
        api->log("sample", "no sound bank load for %s: not used", api->disc);
        return 1;
    }
    if (api->hook(load, my_load, &s_load) != 0) {
        api->log("sample", "the hook failed");
        return 1;
    }
    api->on_frame(every_frame, 0);
    api->log("sample", "hooked the sound bank load at 0x%08X", at);
    return 0;
}

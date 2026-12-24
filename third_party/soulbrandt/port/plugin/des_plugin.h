/* des_plugin.h: the C interface for native plugins (docs/143 section 8).
 *
 * A plugin is a .dll (.so on Linux) that a mod profile lists ([[natives]], as me3's profiles do). The game loads it
 * once its program is in memory and before any of the game's code runs, and calls the plugin's export
 *
 *     int des_plugin_init(const des_plugin_api* api);   (0: loaded; anything else: not used, but left loaded)
 *
 * with the table below. Everything a plugin uses goes through that table, so it links with nothing of ours.
 *
 * The game's code is the PS3 program translated to native code, one native function per PS3 function, all of the
 * form `void f(des_plugin_ctx* ctx)`: the PS3 registers are in ctx (gpr: r0-r31, fpr: f0-f31), the arguments in
 * r3-r10 and f1-f13, the result in r3 or f1, as on the PS3. `find` gives a function's native code from its PS3
 * address, and `hook` puts a plugin's function in its place (an inline hook, as PC game plugins use), with the
 * original still callable:
 *
 *     static des_game_fn s_orig;
 *     static void my_load(des_plugin_ctx* ctx) { s_api->log("myplugin", "bank %u", (unsigned)s_api->gpr(ctx)[3]);
 *                                                s_orig(ctx); }
 *     ... in des_plugin_init: api->hook(api->find(0x003DF118), my_load, &s_orig);
 *
 * Rules:
 * - Addresses are the running disc's: `disc` says which ("BLUS30443", "BLES00932", "BCJS30022", "BCAS20071").
 *   A plugin made for one disc checks it and returns non-zero on another.
 * - Hook in des_plugin_init (or before the game's code can run the function), not later from another thread.
 * - The PS3's memory is big-endian: `guest` gives a pointer to its bytes; swap them yourself.
 * - Native code runs with the player's rights, like any program. The game loads a plugin only after the player has
 *   allowed that file (section 8 of docs/143).
 *
 * The table only grows: a field is never moved or changed, `version` goes up when one is added, and `size` is the
 * table's size, so a plugin built against an older header works with a newer game. */
#ifndef DES_PLUGIN_H
#define DES_PLUGIN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DES_PLUGIN_API_VERSION 1

typedef struct des_plugin_ctx des_plugin_ctx;   /* a game thread's PS3 registers; through gpr/fpr below */
typedef void (*des_game_fn)(des_plugin_ctx* ctx);

typedef struct des_plugin_api {
    uint32_t version;    /* DES_PLUGIN_API_VERSION of the game */
    uint32_t size;       /* sizeof(des_plugin_api) of the game */
    const char* disc;    /* the running disc's title ID: "BLUS30443", ... */

    /* A line in the game's log: "[plugin] <name>: <text>". */
    void (*log)(const char* name, const char* fmt, ...);

    /* The native code of the game's function at a PS3 address of the running disc; NULL when there is none. */
    des_game_fn (*find)(uint32_t ps3_addr);
    /* Puts `replacement` in place of `target` (from find); *original gets what calls the old code. 0 when done. */
    int (*hook)(des_game_fn target, des_game_fn replacement, des_game_fn* original);
    /* Takes a hook out again. 0 when done. */
    int (*unhook)(des_game_fn target);

    /* A pointer to the PS3's memory at `ps3_addr` (big-endian), NULL outside it. */
    void* (*guest)(uint32_t ps3_addr);
    /* The registers of a game thread, in a hooked function: r0-r31 and f0-f31. */
    uint64_t* (*gpr)(des_plugin_ctx* ctx);
    double* (*fpr)(des_plugin_ctx* ctx);

    /* `fn(user)` once a frame, on the game's main thread, after its sound update. Register in des_plugin_init.
     * 0 when registered. */
    int (*on_frame)(void (*fn)(void* user), void* user);
} des_plugin_api;

/* The plugin's export. */
typedef int (*des_plugin_init_fn)(const des_plugin_api* api);

#ifdef __cplusplus
}
#endif

#endif /* DES_PLUGIN_H */

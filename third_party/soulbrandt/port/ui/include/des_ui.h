/* The wrapper UI's interface to the rest of the port (port/ui, docs/32). */
#ifndef DES_UI_H
#define DES_UI_H

#ifdef __cplusplus
extern "C" {
#endif

/* Called first thing in ps3_title_options_init (des_options.cpp), before the
 * game's options are read: loads settings.ini into the environment variables
 * that are not set yet, and installs the overlay (start screen, menu,
 * settings) on the D3D12 backend. DES_UI=0 skips all of it. */
void des_ui_early_init(void);

/* ps3recomp's launch hook (ps3_title_launch, des_options.cpp), first thing in
 * main, before it reads its arguments (docs/88 section 3): -1 boots the game,
 * -2 shows setup's screens alone, with no game (ps3recomp's PS3_LAUNCH_WINDOW).
 * Setup alone with DES_UI_OPEN=setup or setup-run. The game with an ELF on the
 * command line (a developer's run), or once setup has built it (setup's
 * ready.txt: the ELF, PS3_GAME_MODULE and PS3_VFS_ROOT are filled in); else
 * setup. DES_UI=0: the game, as before. */
int des_ui_launch(int* argc, char*** argv);

/* ps3_title_prework (des_prework.cpp), before the game's code runs: when the
 * game goes online with a server the privacy note is about and the player has
 * not accepted this version of it (port/ui/src/privacy.hpp), shows the note
 * and returns once the player answers. Decline leaves this run offline. With
 * no way to show it (no presenting, or the UI could not start) the answer is
 * Decline at once. Otherwise returns at once. */
void des_ui_privacy_wait(void);

/* This session is offline, whatever is set: the network knobs are cleared, the
 * runtime is locked offline (ps3_net_lock_offline) and the Network tab says
 * why. For the debug menu (des_dbgmenu.cpp), from ps3_title_options_init after
 * des_ui_early_init. A build without the UI does the first two. */
void des_ui_net_off(const char* why);

/* The mods in use found now, ahead of the other settings (des_ui_early_init
 * reads those): for des_vram.cpp, from ps3_title_launch, before the guest space
 * is reserved, since the mods decide its video memory. Sets PS3_VFS_MODS as
 * the settings would. A build without the UI does nothing. */
void des_ui_mods_early(void);

/* The param files two or more of the mods in use change, merged value by
 * value into one file each (mods_merge.cpp, docs/143 section 4d), whose folder
 * goes first in PS3_VFS_MODS. For des_vram.cpp, after des_ui_mods_early and
 * before the game opens a file. A build without the UI does nothing. */
void des_ui_mods_merge(void);

/* The most room one file of the mods in use takes in the game's file loader
 * (mods.cpp: a .dcx file's unpacked size, another's own), in bytes, 0 with no
 * mods; `which` gets "<mod>: <file>". For des_vram.cpp, once des_ui_launch has
 * found the mods. A build without the UI has 0. */
unsigned long long des_ui_mods_largest_load(char* which, unsigned n);

/* What the plugin loader (des_plugins.cpp) made of a plugin in DES_PLUGINS, by
 * its path there: why = "" when it loaded, else why not in the player's words.
 * The Mods screens show it on the plugin's row (mods.cpp). */
void des_ui_plugin_result(const char* path, const char* why);

/* A limit of the game's reached with mods on, the first time this session (des_limits.cpp): kind as des_limits.cpp
 * numbers them (0 character types, 1 sound banks, 2 sound bank IDs, 3 point lights, 4 the file loader's heap, whose
 * detail starts "<mod>: <file>", 5 a full heap, whose detail is its name), the limit and what the game does then in
 * words, and the detail. A toast and a line on the Mods screens (mods_limits.cpp). */
void des_ui_limit_reached(int kind, const char* limit, const char* what, const char* detail);

/* From ps3recomp's mods hook (des_memstat.cpp): a new area began (the game opened another world's map files), and
 * each file a mod serves (its name below USRDIR, its folder's place in PS3_VFS_MODS, the host path), for the mod
 * with the largest share of the area (mods_limits.cpp). */
void des_ui_mods_area(int world);
void des_ui_mods_file_seen(const char* rel, int index, const char* host);

/* From des_areas.cpp: the save being loaded is in area (w<<24|b<<16|...), a world no mod in use gives a map, so the
 * character starts in the Nexus instead. A toast says why. */
void des_ui_area_moved(unsigned area);

/* Mod textures bigger than the disc's (mods_split.cpp, docs/184 stage 3a): the
 * game gets stand-ins at the disc's size, ahead of the mods in PS3_VFS_MODS,
 * and RSX_TEXTURE_PACK names the store of the full ones the renderer draws.
 * For des_vram.cpp, after des_ui_mods_early. A build without the UI does
 * nothing. */
void des_ui_mods_split(void);
/* What des_ui_mods_split set, taken back: the renderer this start runs has no texture pack (why), so the game
 * loads the mods' textures whole, as before. Before the game opens a file. */
void des_ui_mods_split_undo(const char* why);
/* A mod's music in an open format (mods_sound.cpp, docs/184 stage 4a): the
 * banks with stand-ins, ahead of the mods in PS3_VFS_MODS. For des_vram.cpp,
 * after des_ui_mods_early. A build without the UI does nothing. */
void des_ui_mods_sound(void);

/* Setup's screens alone (ps3_title_window_only_init), in place of
 * des_ui_early_init: settings.ini, the overlay and setup's start screen, whose
 * Play starts the game in a new process of this program and closes this one. */
void des_ui_setup_only_init(void);

/* Mouse look (docs/41; port/ui/src/mouse.cpp): the mouse's counts (x right,
 * y down) gathered on the window's thread since the last call, while the game
 * has the mouse (DES_MOUSE_LOOK on, the window in front, no document of the
 * UI open); 0 otherwise. des_mouse_look (des_options.cpp) takes them once a
 * game frame while the follow camera runs, with mouse look on or off, and the
 * game has the mouse (and its buttons and wheel) only while these calls keep
 * coming. Any thread. */
void des_mouse_take(int* dx, int* dy);

/* Mouse look's settings changed: the window's thread takes or lets go of the
 * mouse to match, soon after. Any thread. */
void des_mouse_refresh(void);

/* A level's script archive opened (des_options.cpp's file hook, the file
 * thread): map is its mNN. The Discord status shows that map's area
 * (port/ui/src/discord_presence.hpp). Any thread. */
void des_discord_map(int map);

/* At each of the game's flip requests (des_options.cpp, the game's thread):
 * the report test knob DES_HANG_AT_FRAME (port/ui/src/report.hpp). */
void des_report_flip_hook(void);

/* The on-screen keyboard the game's cellOskDialog shows, for a text the port
 * asks for itself (the Nexus statue's Change Name, des_respec.cpp): the prompt
 * and the text it starts with (UTF-16, zero-ended, either may be null) and the
 * most characters. done runs once, on the render thread, with ok 1 for Done
 * or 0 for Cancel (also when the keyboard closes for the game's own), and the
 * text: n characters, not zero-ended. Returns 0, and done never runs, when
 * there is no keyboard to show (des_ui_keyboard_ready is 0) or another
 * request waits to show. Any thread. */
int des_ui_keyboard(const unsigned short* prompt, const unsigned short* text, unsigned limit,
                    void (*done)(int ok, const unsigned short* text, unsigned n));

/* 1 when des_ui_keyboard can show the keyboard: the UI is installed (not
 * DES_UI=0, not a build without it). Any thread. */
int des_ui_keyboard_ready(void);

/* The UI's sounds, by id (ui::Sound in port/ui/src/sound.hpp, in this order). */
enum {
    DES_UI_SOUND_CLICK = 0,       /* a button pressed */
    DES_UI_SOUND_PLAY,            /* the start screen's Continue */
    DES_UI_SOUND_BINDING_CHANGED,
    DES_UI_SOUND_MENU_OPEN,       /* the menu bar opened */
    DES_UI_SOUND_MENU_CLOSE,
    DES_UI_SOUND_WINDOW_OPEN,     /* a window (settings, a question) opened */
    DES_UI_SOUND_WINDOW_CLOSE,
    DES_UI_SOUND_TAB_CHANGED,
    DES_UI_SOUND_ITEM_FOCUS,      /* the cursor moved */
    DES_UI_SOUND_ITEM_CHANGE,     /* a value changed */
    DES_UI_SOUND_ITEM_ENABLE,     /* a value turned on */
    DES_UI_SOUND_ITEM_DISABLE,    /* a value turned off */
    DES_UI_SOUND_WARNING,         /* a warning question */
    DES_UI_SOUND_TROPHY = 16      /* a trophy earned: a tune, not a menu sound (13-15 are the spell radial's, unused here) */
};

/* Plays a UI sound with the game's own menu sounds. Null (the default) is
 * silent. Called on the render thread, from the overlay's frame hook. */
extern void (*g_des_ui_sound)(int id);

#ifdef __cplusplus
}
#endif
#endif

/* dk_shader_list.h -- the texts of the shaders the game is known to draw with, made from the player's own game files. */
#pragma once
#include <stddef.h>
/* Each line of assets/shader_list.txt (tools/shaders/shader_list.cpp), which the NRO carries, as the text the renderer
 * makes for it: `take` gets them in the list's order (id: rsxc_ps_text_id's, of a fragment program), on the caller's thread; `poll` (may be NULL) is asked now and then,
 * nonzero stops. Returns the texts made, -1 when the game's shader files are not there. */
int dk_shader_list_run(const char *usrdir, const char *eboot, int (*poll)(unsigned done, unsigned total),
                       void (*take)(int fragment, unsigned long long id, const char *text, size_t n));
unsigned long long dk_shader_list_hash(void);

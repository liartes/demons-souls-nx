/* nx_port_glue.c -- what Soulbrandt's game code takes from parts of the build the Switch does not have.
 *
 * Soulbrandt's PC build has a D3D12 renderer and a launcher UI (port/ui) that the Switch replaces
 * with its own. Its game code calls into both in a few places; these are the Switch's answers.
 */

#include "nx_paths.h"
#include "nx_waits.h"
#include <stdlib.h>

/* des_prework.cpp, the shader cache's work at startup, asks the D3D12 renderer where its cache
 * is. The Switch's shader cache is a folder on the SD card, which the deko3D backend fills
 * (docs/architecture.md). */
const char *rsx_d3d12_shader_cache_path(void)
{
    static const char *dir;   /* DESNX_SHADER_DIR (settings.txt): another folder, to time the shaders' screen on an empty one */
    if (!dir) {
        const char *e = getenv("DESNX_SHADER_DIR");
        dir = e && *e ? e : NX_SHADER_CACHE_DIR;
    }
    return dir;
}

/* des_options.cpp calls the UI's problem-report hook at every frame flip (ui/src/report.cpp).
 * The Switch writes its crash reports to SD_LOG instead; here it counts the game's frames, which
 * the log gives every 10 seconds (nx_game_main.c): the screen shows nothing yet. */
static unsigned s_flips;

void des_report_flip_hook(void)
{
    __atomic_fetch_add(&s_flips, 1, __ATOMIC_RELAXED);
    nx_trace_mark(0);
}

/* Of those, the images the game drew (rsxc_record.inc, at each flip's present). Over 36.3 ms a frame the game's
 * pacer goes to 15 a second: each image is followed by a "skip frame", a clear and one quad that show the
 * same image again (Soulbrandt's docs/28, Frame rate), and the flips count both. */
static unsigned s_images;

void nx_port_present(unsigned draws)
{
    if (draws >= 50)
        __atomic_fetch_add(&s_images, 1, __ATOMIC_RELAXED);
}

unsigned nx_port_images(void)
{
    return __atomic_load_n(&s_images, __ATOMIC_RELAXED);
}

unsigned nx_port_flips(void)
{
    return __atomic_load_n(&s_flips, __ATOMIC_RELAXED);
}

/* "des_boot --icon <game> <out>" draws the launcher's icon from the game's files on a PC
 * (ui/src/souls_icon.cpp). The NRO's icon is made on the PC (assets/icon.jpg): no such mode here. */
int des_icon_render(const char *game, const char *out)
{
    (void)game;
    (void)out;
    return 1;
}

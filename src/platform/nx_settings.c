/* nx_settings.c -- switch/demons-souls/settings.txt: the runtime's and Soulbrandt's options.
 *
 * On a PC they are environment variables, set before the game starts (PS3_*, SPURS_*, PAD_*,
 * DES_*). The Switch has no shell to set them in, so the game reads them from this file, one
 * NAME=value a line, before the boot does: a test can turn one on without a new NRO.
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "nx_log.h"
#include "nx_paths.h"
#include "nx_settings.h"

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
        *--end = '\0';
    return s;
}

static int is_name(const char *s)
{
    if (!*s)
        return 0;
    for (; *s; s++)
        if (!isupper((unsigned char)*s) && !isdigit((unsigned char)*s) && *s != '_')
            return 0;
    return 1;
}

int nx_settings_args(int argc, char **argv)
{
    int set = 0;
    for (int i = 1; i < argc; i++) {
        char *eq = argv[i] ? strchr(argv[i], '=') : NULL;
        if (!eq)
            continue;
        *eq = '\0';
        if (is_name(argv[i])) {
            setenv(argv[i], eq + 1, 1);
            nx_log("settings, from the NRO's arguments: %s=%s\n", argv[i], eq + 1);
            set++;
        }
        *eq = '=';
    }
    return set;
}

/* assets/settings.txt, in the NRO: every setting in it is behind a #. The two labels are global: through the GOT, the linker
 * gives two local labels of one section the same address, and the text was empty. */
__asm__(".section .rodata.nx_settings_text, \"a\"\n"
        ".global nx_settings_text, nx_settings_text_end\n"
        "nx_settings_text:\n"
        ".incbin \"" DESNX_SETTINGS_TEXT "\"\n"
        "nx_settings_text_end:\n"
        ".previous\n");
extern const char nx_settings_text[], nx_settings_text_end[];

/* The first start: a file with what a player may change, that changes nothing by itself. Never over one that exists (an error
 * other than "no such file" leaves the card alone). */
static void write_first(void)
{
    const size_t n = (size_t)(nx_settings_text_end - nx_settings_text);
    FILE *f = errno == ENOENT ? fopen(NX_SETTINGS_FILE, "wb") : NULL;
    const int ok = f && fwrite(nx_settings_text, 1, n, f) == n && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (f) fclose(f);
    nx_log("settings: none, %s (" NX_SETTINGS_FILE ")\n", ok ? "a file with the usual ones written" : "and no file written");
}

int nx_settings_load(void)
{
    FILE *f = fopen(NX_SETTINGS_FILE, "r");
    if (!f) {
        write_first();
        return 0;
    }
    char line[512];
    int set = 0, number = 0;
    while (fgets(line, sizeof line, f)) {
        number++;
        char *s = trim(line);
        if (!*s || *s == '#')
            continue;
        char *eq = strchr(s, '=');
        if (eq)
            *eq = '\0';
        char *name = trim(s);
        if (!eq || !is_name(name)) {
            nx_log("settings: line %d left out: a setting is NAME=value, the name in capitals\n", number);
            continue;
        }
        const char *value = trim(eq + 1);
        setenv(name, value, 1);
        nx_log("settings: %s=%s\n", name, value);
        set++;
    }
    fclose(f);
    return set;
}

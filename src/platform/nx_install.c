/* nx_install.c -- before anything else: is the game where it should be, is it the right one, is its program decrypted?
 * As ds2-nx's ds2_game_files.cpp (the user's wish, 2026-12-24), and one step further: the usual mistakes are looked for (a
 * folder too deep, EBOOT.elf left in USRDIR, still encrypted...), and the message says what to move, and where.
 * The files themselves are compared with the disc's after that, at the first start (nx_game_files.c).
 * No libnx here: src/platform/tests/test_nx_install.c runs it on a PC. */

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "nx_data.h"
#include "nx_install.h"

#define EBOOT_SIZE 28223048L    /* EBOOT.elf of BLES00932 01.00, decrypted */
#define PLACE "switch/demons-souls"

static int is_file(const char *path) { struct stat st; return stat(path, &st) == 0 && S_ISREG(st.st_mode); }
static int is_dir(const char *path) { struct stat st; return stat(path, &st) == 0 && S_ISDIR(st.st_mode); }

static int there(const char *app, const char *rest, int (*kind)(const char *))
{
    char path[700];
    snprintf(path, sizeof path, "%s/%s", app, rest);
    return kind(path);
}

static int problem(NxProblem *out, const char *title, const char *format, ...)
{
    va_list args;
    snprintf(out->title, sizeof out->title, "%s", title);
    va_start(args, format);
    vsnprintf(out->text, sizeof out->text, format, args);
    va_end(args);
    return 1;
}

/* A folder in app/`in` that holds PS3_GAME: "<in>/<folder>", or 0. */
static int deeper(const char *app, const char *in, char *found, size_t cap)
{
    char path[700];
    snprintf(path, sizeof path, "%s/%s", app, in);
    DIR *d = opendir(path);
    int yes = 0;
    for (struct dirent *e; d && !yes && (e = readdir(d));) {
        if (e->d_name[0] == '.' || !strcmp(e->d_name, "PS3_GAME") || (!*in && !strcmp(e->d_name, "game")))
            continue;
        snprintf(found, cap, "%s%s%.200s", in, *in ? "/" : "", e->d_name);
        snprintf(path, sizeof path, "%s/%s/PS3_GAME", app, found);
        yes = is_dir(path);
    }
    if (d) closedir(d);
    return yes;
}

static int no_game(const char *app, NxProblem *out)
{
    char where[256];
    if (there(app, "PS3_GAME", is_dir))
        return problem(out, "The folder PS3_GAME is not in the right place",
                       "Move the folder PS3_GAME from\n" PLACE "\nto\n" PLACE "/game\n\n(Make the folder game if it is not there.)");
    if (deeper(app, "game", where, sizeof where))
        return problem(out, "The game's files are one folder too deep",
                       "Move the folder PS3_GAME from\n" PLACE "/%s\nto\n" PLACE "/game", where);
    if (deeper(app, "", where, sizeof where))
        return problem(out, "The folder PS3_GAME is not in the right place",
                       "Move the folder PS3_GAME from\n" PLACE "/%s\nto\n" PLACE "/game", where);
    if (there(app, "game/USRDIR", is_dir) || there(app, "game/PARAM.SFO", is_file))
        return problem(out, "The folder PS3_GAME itself is missing",
                       "What is in it was copied to\n" PLACE "/game\nwithout it.\n\nMake a folder PS3_GAME there, and move PARAM.SFO, USRDIR "
                       "and the rest into it.");
    if (there(app, "game/PS3_GAME", is_dir))
        return problem(out, "The copy of the game is not complete",
                       "PARAM.SFO is missing from\n" PLACE "/game/PS3_GAME\nor cannot be read.\n\nCopy the whole folder PS3_GAME of your disc "
                       "there again.");
    return problem(out, "The game's files are missing",
                   "Copy the folder PS3_GAME of your own disc to\n" PLACE "/game\n\nThe port needs the European disc of Demon's Souls for "
                   "PlayStation 3:\nBLES00932, version 01.00.");
}

static int wrong_game(const NxData *d, NxProblem *out)
{
    if (!strcmp(d->title_id, "BLES00932"))
        return problem(out, "This is not the right version of the game",
                       "Found: BLES00932, version %s.\nThe port needs version 01.00, as on the disc.\n\nCopy the folder PS3_GAME of the disc "
                       "again to\n" PLACE "/game", d->version[0] ? d->version : "unknown");
    return problem(out, "These are not the files of the right disc",
                   "Found: %s, version %s%s.\n\nThe port needs the European disc of Demon's Souls for PlayStation 3:\nBLES00932, version "
                   "01.00. The other discs do not work.", d->title_id[0] ? d->title_id : "an unknown game",
                   d->version[0] ? d->version : "unknown", !strcmp(d->title_id, "BLUS30443") ? " (the American disc)" : "");
}

#define DECRYPT "On your computer, in RPCS3: Utilities > Decrypt PS3 Binaries, and pick\nPS3_GAME/USRDIR/EBOOT.BIN\n\nCopy the EBOOT.elf " \
                "that it writes to\n" PLACE "\nnext to demons-souls.nro."

static int eboot(const char *app, NxProblem *out)
{
    char path[700];
    unsigned char head[4] = {0};
    struct stat st;
    snprintf(path, sizeof path, "%s/EBOOT.elf", app);
    if (!is_file(path)) {
        static const char *const elsewhere[] = {"game/PS3_GAME/USRDIR", "game/PS3_GAME", "game"};
        for (int i = 0; i < 3; i++) {
            snprintf(path, sizeof path, "%s/%s/EBOOT.elf", app, elsewhere[i]);
            if (is_file(path))
                return problem(out, "EBOOT.elf is not in the right folder",
                               "Move it from\n" PLACE "/%s\nto\n" PLACE "\nnext to demons-souls.nro.", elsewhere[i]);
        }
        if (there(app, "EBOOT.BIN", is_file))
            return problem(out, "The game's program is still encrypted", "EBOOT.BIN must be decrypted first.\n\n" DECRYPT);
        return problem(out, "The game's program, EBOOT.elf, is missing", DECRYPT);
    }
    FILE *f = fopen(path, "rb");
    const size_t got = f ? fread(head, 1, sizeof head, f) : 0;
    if (f) fclose(f);
    if (got < sizeof head)
        return problem(out, "EBOOT.elf is empty or cannot be read", "Copy it to the SD card again. If this comes back, check the SD card.");
    if (!memcmp(head, "SCE\0", 4))
        return problem(out, "The game's program is still encrypted",
                       "EBOOT.elf is EBOOT.BIN under another name: it must be decrypted, not renamed.\n\n" DECRYPT);
    if (memcmp(head, "\177ELF", 4))
        return problem(out, "EBOOT.elf is damaged, or is another file", DECRYPT);
    if (stat(path, &st) != 0 || st.st_size != EBOOT_SIZE)
        return problem(out, "EBOOT.elf is not the right one, or its copy is not complete",
                       "It has %ld bytes instead of %ld.\n\nCopy it again. If this comes back, decrypt it again:\n\n" DECRYPT,
                       (long)st.st_size, EBOOT_SIZE);
    return 0;
}

int nx_install_check(const char *app, NxProblem *out)
{
    char game[600];
    NxData d;
    snprintf(game, sizeof game, "%s/game", app);
    nx_data_check(game, &d);
    nx_data_log(&d);
    if (!d.found)
        return no_game(app, out);
    if (!d.right_version)
        return wrong_game(&d, out);
    if (d.first_missing)
        return problem(out, "The copy of the game is not complete",
                       "%d of the %d folders of the game are missing, the first one:\nPS3_GAME/USRDIR/%s\n\nCopy the whole folder PS3_GAME of "
                       "your disc again to\n" PLACE "/game", d.folders_expected - d.folders_found, d.folders_expected, d.first_missing);
    return eboot(app, out);
}

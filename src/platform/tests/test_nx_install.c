/* test_nx_install.c -- nx_install.c on a PC, with made-up copies of the game in a temporary folder:
 *   cc -std=gnu17 -Wall -I src/platform -o /tmp/t src/platform/tests/test_nx_install.c src/platform/nx_install.c src/platform/nx_data.c && /tmp/t [-v] */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "nx_install.h"
void nx_log(const char *f, ...) { (void)f; }

static char app[] = "/tmp/nx_installXXXXXX";
static int bad, talk;
static void sh(const char *f, ...) { char c[4000]; int n = snprintf(c, sizeof c, "cd %s && ", app); va_list a; va_start(a, f); vsnprintf(c + n, sizeof c - n, f, a); va_end(a); if (system(c)) { printf("failed: %s\n", c); exit(2); } }
static void sfo(const char *path, const char *id, const char *version)
{
    unsigned char b[128] = {0, 'P', 'S', 'F', 1, 1, 0, 0, 52, 0, 0, 0, 72, 0, 0, 0, 2};
    char full[600];
    memcpy(b + 20, (unsigned char[]){0, 0, 4, 2, 6, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0}, 16);
    memcpy(b + 36, (unsigned char[]){8, 0, 4, 2, 10, 0, 0, 0, 16, 0, 0, 0, 8, 0, 0, 0}, 16);
    memcpy(b + 52, "APP_VER\0TITLE_ID", 17);
    snprintf((char *)b + 72, 8, "%s", version); snprintf((char *)b + 80, 16, "%s", id);
    snprintf(full, sizeof full, "%s/%s", app, path);
    FILE *f = fopen(full, "wb"); fwrite(b, 1, sizeof b, f); fclose(f);
}
static void good(void)
{
    sh("rm -rf ./* && mkdir -p game/PS3_GAME/USRDIR && cd game/PS3_GAME/USRDIR && mkdir chr facegen font map menu movie msg mtd obj other param paramdef parts remo script sfx shader sound");
    sfo("game/PS3_GAME/PARAM.SFO", "BLES00932", "01.00");
    sh("printf '\\177ELF' > EBOOT.elf && truncate -s 28223048 EBOOT.elf");
}
static void want(const char *title, const char *inside)
{
    NxProblem p = {"", ""};
    const int n = nx_install_check(app, &p);
    int lines = 0, wide = 0;
    for (const char *s = p.text; *s;) { const int w = (int)strcspn(s, "\n"); if (w > wide) wide = w; lines += w ? 31 : 16; s += w + (s[w] != 0); }
    const int ok = title ? n == 1 && strstr(p.title, title) && strstr(p.text, inside) && lines <= 390 && wide <= 140 : n == 0;
    if (!ok) bad++;
    if (!ok || talk) printf("%s [%s] lines %d px, %d wide\n%s\n\n", ok ? "ok" : "WRONG", p.title, lines, wide, p.text);
}

int main(int argc, char **argv)
{
    talk = argc > 1 && !strcmp(argv[1], "-v");
    if (!mkdtemp(app)) return 2;
    good(); want(NULL, "");
    sh("rm -rf game"); want("files are missing", "BLES00932");
    good(); sh("mkdir x && mv game x/game && mv x game"); want("one folder too deep", "game/game\n");
    good(); sh("mv game/PS3_GAME . && rm -r game"); want("not in the right place", "from\nswitch/demons-souls\nto");
    good(); sh("mv game 'Demons Souls BLES00932'"); want("not in the right place", "demons-souls/Demons Souls BLES00932\nto");
    good(); sh("mv game/PS3_GAME/* game && rmdir game/PS3_GAME"); want("itself is missing", "Make a folder PS3_GAME");
    good(); sh("rm game/PS3_GAME/PARAM.SFO"); want("not complete", "PARAM.SFO is missing");
    good(); sfo("game/PS3_GAME/PARAM.SFO", "BLUS30443", "01.00"); want("right disc", "BLUS30443, version 01.00 (the American disc)");
    good(); sfo("game/PS3_GAME/PARAM.SFO", "BCAS20071", "01.00"); want("right disc", "BCAS20071");
    good(); sfo("game/PS3_GAME/PARAM.SFO", "BLES00932", "01.01"); want("right version", "version 01.01");
    good(); sh("rm -r game/PS3_GAME/USRDIR/map game/PS3_GAME/USRDIR/sfx"); want("not complete", "2 of the 18 folders of the game are missing, the first one:\nPS3_GAME/USRDIR/map");
    good(); sh("rm EBOOT.elf"); want("EBOOT.elf, is missing", "Decrypt PS3 Binaries");
    good(); sh("mv EBOOT.elf game/PS3_GAME/USRDIR/"); want("not in the right folder", "game/PS3_GAME/USRDIR\nto");
    good(); sh("mv EBOOT.elf EBOOT.BIN"); want("still encrypted", "EBOOT.BIN must be decrypted");
    good(); sh("printf 'SCE\\0' > EBOOT.elf && truncate -s 28225480 EBOOT.elf"); want("still encrypted", "not renamed");
    good(); sh(": > EBOOT.elf"); want("empty", "SD card");
    good(); sh("truncate -s 0 EBOOT.elf && truncate -s 28223048 EBOOT.elf"); want("damaged", "RPCS3");
    good(); sh("truncate -s 20000000 EBOOT.elf"); want("not complete", "20000000 bytes instead of 28223048");
    sh("cd / && rm -rf %s", app);
    printf("%s\n", bad ? "FAILED" : "all right");
    return bad != 0;
}

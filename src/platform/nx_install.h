/* nx_install.h -- what is wrong with the player's copy of the game on the SD card, said so that they can put it right. */

#ifndef NX_INSTALL_H
#define NX_INSTALL_H

#include <stddef.h>

typedef struct {
    char title[96];
    char text[1200];        /* lines; an empty one is a space */
} NxProblem;

/* Looks at `app` ("sdmc:/switch/demons-souls"): 1 and the problem that keeps the game from starting, or 0. */
int nx_install_check(const char *app, NxProblem *out);

#endif /* NX_INSTALL_H */

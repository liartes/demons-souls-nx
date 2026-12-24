/* nx_salty.h -- the frame rate for Status Monitor, through SaltyNX. */
#ifndef NX_SALTY_H
#define NX_SALTY_H
void nx_salty_open(void);                                   /* after the settings are read */
void nx_salty_frame(unsigned width, unsigned height);       /* at each present, with the size the game is drawn at */
void nx_salty_close(void);
#endif

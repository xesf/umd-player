#ifndef LINUX_H
#define LINUX_H

/* linux_vblank.c: waiting for the screen's refreshes. vblank_open finds a display to follow
   (0) or leaves the loop on its timer (-1); vblank_wait waits for the next refresh the app
   runs on (0), or -1 when there is none to wait for. */
int vblank_open(void);
int vblank_wait(void);

#endif

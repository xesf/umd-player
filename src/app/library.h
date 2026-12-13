#ifndef LIBRARY_H
#define LIBRARY_H

#include <stdint.h>

/* The disc browser, modelled on the PSP's XMB: a column of discs with the selected disc's
   PIC1.PNG as the background, its ICON1.PMF animation as the icon, and its SND0.AT3 playing.
   Portable: uses only src/core and src/platform/platform.h. */

typedef struct library library;

/* Lists the disc images in dir, a folder or several separated by ';'. With none, the library
   says where to copy them and lists the folders again when the user presses ×. Returns NULL
   only when out of memory. */
library *library_open(const char *dir);

/* 1 if dir holds at least one disc image (.iso, .cso, .zso). The desktop platforms use it to
   pick the library folder when none is given: the app's own folder, then a UMD folder next
   to it, then UMD in the home folder. */
int library_has_discs(const char *dir);

/* Call once per display refresh. Returns the index of the disc (or folder) the user picks,
   -1 to keep browsing, -3 when the library must be listed again (library_reload: "Reload
   movies", or the Folders setting changed), -4 for ○ inside a folder (library_back), or -5 for a tap on the Manual hint.
   (Quitting is the PS button.) */
int library_update(library *l, uint32_t pressed);

/* Folders: Grouped. 1 if the entry is a folder: library_enter opens it. Each of these closes l
   and returns the library that replaces it, or NULL if it cannot open. */
int library_is_folder(const library *l, int index);
library *library_enter(library *l, int index);
library *library_back(library *l);
library *library_reload(library *l);

const char *library_path(const library *l, int index);
/* 1 for a UMD-PG disc (an interactive movie): it plays only through its own menus. */
int library_interactive(const library *l, int index);
/* 1 for a DVD-Video image: play it with dvdplay.c, not player.c. */
int library_is_dvd(const library *l, int index);

/* Stops the icon animation and sound (before playing a disc); library_update starts them again. */
void library_suspend(library *l);
/* A message for a few seconds above the hints ("cannot play this disc image"). */
void library_notice(library *l, const char *text);

void library_close(library *l);

#endif

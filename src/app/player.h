#ifndef PLAYER_H
#define PLAYER_H

#include <stdint.h>

#include "../platform/platform.h"

/* Plays one title of a UMD Video ISO. Portable: uses only src/core and src/platform/platform.h.

   Threads:
   - The reader thread demuxes the clip, times every video access unit (vtiming), queues the
     access units, and decodes ATRAC3plus into a PCM ring.
   - The platform's audio callback pulls from the PCM ring. Its played-sample count is the clock.
   - The main thread (player_update) decodes video a few frames ahead and shows the frame whose
     time has come. */

typedef struct player player;

typedef struct player_options {
    const char *iso_path;
    int title;          /* -1: the longest title */
    int audio;          /* audio substream 0x00-0x0F, or -1 for the first */
    const char *resume_key;   /* remember position and settings under this name, or NULL */
    int intro;                /* an intro before the movie: × or START skips it, L and R do nothing */
    /* Disc menus (src/app/disc.c): the title holds its last frame when it ends (see
       player_title_ended), Circle asks for the menu (player_menu_requested), L and R do
       nothing. With menu set, chapter (1-based, 0 for the start), start_pts (0 for none) and
       subtitle (a substream, -1 for off, -2 for the default) choose where and how to play. */
    int menu;
    int chapter;
    uint64_t start_pts;
    int subtitle;
    int interactive;    /* menus: an interactive disc, which always plays at 1x */
    int one_chapter;    /* menus: end the title where the next chapter starts */
} player_options;

player *player_open(const player_options *opt);
/* Call once per display refresh. Returns 0 when the player should close: the title ended,
   the user left, or the user asked for another title (see player_next_title). */
int player_update(player *p, uint32_t pressed);
/* After player_update returned 0: the title to open next on the same disc, or -1. */
int player_next_title(const player *p);
/* After player_update returned 0: 1 if the title played to its end or was skipped, 0 if the
   user left. */
int player_finished(const player *p);

/* For the disc menus. */
int player_title_held(const player *p);
void player_play_on(player *p);                    /* a one-chapter play goes on to the title's end */           /* it ended at a one-chapter play's next chapter: the picture holds */
int player_title_ended(const player *p);          /* the title played to its end (menu mode) */
int player_started(const player *p);              /* a picture (or, without video, sound) is out since the last seek */
int player_menu_requested(player *p);             /* Circle was pressed; clears the request */
int player_chapter(const player *p);              /* 1-based */
/* The current chapter's mark: its name ("Mark1783") and data, for UMD-PG scripts. */
const char *player_chapter_mark(const player *p, uint32_t *data);
/* The next event mark that playback has reached since the last call, a seek or a restart
   ("BlankMark"), or NULL. Marks are reported in time order, one per call. */
const char *player_next_event(player *p, uint32_t *data);
int player_paused(const player *p);
/* 1 once a picture has been decoded: before that the player presents nothing. */
int player_has_picture(const player *p);
/* 1 once a picture has been decoded, held or not. */
int player_picture_ready(const player *p);
/* 1: the pictures are decoded but not presented (the screen keeps what it shows) until 0. */
void player_set_hold(player *p, int hold);
int player_audio(const player *p);                /* substream */
int player_subtitle(const player *p);             /* substream, or -1 for off */
uint64_t player_position(const player *p);        /* 90 kHz, in the clip's time */
uint64_t player_title_end(const player *p);       /* 90 kHz, in the clip's time */
uint64_t player_title_start(const player *p);     /* 90 kHz, in the clip's time */
/* Plays the same title again from a chapter (1-based) without reopening anything: a menu
   video that loops. */
uint64_t player_restart(player *p, int chapter, int one_chapter);   /* returns how far it jumped, 90 kHz */
/* Another title of the same clip, without reopening (title from 0, subtitle a substream):
   how far it jumped, or UINT64_MAX when the title needs a new player. */
uint64_t player_switch_title(player *p, int title, int chapter, int audio, int subtitle, int one_chapter);
void player_set_audio(player *p, int audio);
void player_set_subtitle(player *p, int subtitle);   /* -1 turns them off */
/* Shows the video in part of the screen (fractions of it), or full screen when dst is NULL. */
void player_set_window(player *p, const float *dst);
/* Draws this RGBA layer (screen size) instead of the player's own on-screen display, or the
   display again when rgba is NULL. id changes when the picture changes. */
/* 0 while something else (the disc's menus) takes the touch screen. */
void player_set_touch(player *p, int on);
/* How much larger than the app's screen the disc's menus and intros show (their video and the
   layer), so that a 4:3 disc fills a 4:3 window: 1 or more. wide 1: the menus use the sides, which
   that would cut off, so they stay as they are. */
float player_menu_scale(const player *p);
void player_set_menu_wide(player *p, int wide);
void player_set_layer(player *p, const uint8_t *rgba, int w, int h, int stride, uint32_t id);
/* With the layer, where the GPU draws the menus (plat_draws_sprites): their pictures, drawn
   instead of the layer's pixels. They stay the caller's. */
void player_set_sprites(player *p, const plat_sprite *sprites, int count);
void player_close(player *p);

#endif

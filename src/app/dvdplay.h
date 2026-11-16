#ifndef DVDPLAY_H
#define DVDPLAY_H

#include <stdint.h>

/* Plays one title of a DVD-Video image (an ISO of a decrypted DVD). Portable: uses only
   src/core and src/platform/platform.h, like player.c, which plays UMD Video.

   Threads:
   - The reader thread reads the title's cells in order, maps every time stamp onto the title's
     own timeline (the cells of a title can restart their clocks), queues the compressed video,
     and decodes AC-3 into a PCM ring.
   - The video thread decodes MPEG-2 (src/core/mpeg2dec.c, its slices on a pool of worker
     threads) into frames for display.
   - The platform's audio callback pulls from the PCM ring. Its played-sample count is the clock.
   - The main thread (dvdplay_update) shows the frame whose time has come and runs the controls
     and the on-screen display. */

typedef struct dvdplay dvdplay;

typedef struct dvdplay_options {
    const char *iso_path;
    int title;                /* index into the disc's titles, -1 for the longest */
    const char *resume_key;   /* remember the position under this name, or NULL */
    uint64_t start;           /* 90 kHz title time to start at, 0 for the start or the resume point */
    int subtitle;             /* logical subtitle stream, -1 for off, -2 for the settings' choice */
    int menus;                /* play through the disc's menus (First Play), not one title */
} dvdplay_options;

/* NULL when the image is not DVD-Video or cannot be played. */
dvdplay *dvdplay_open(const dvdplay_options *opt);
/* Call once per display refresh. Returns 0 when the player should close. */
int dvdplay_update(dvdplay *p, uint32_t pressed);
/* After dvdplay_update returned 0: the title to open next (L or R), or -1. */
int dvdplay_next_title(const dvdplay *p);
void dvdplay_close(dvdplay *p);

/* A picture from the disc's main title for the library: w x h RGBA, the frame cropped to
   that shape at its display aspect ratio. Tries a few points (10%, 25%, 40% in) and takes the
   first that is not close to black. NULL when no picture decodes. Free it with free(). */
struct iso_volume;
uint8_t *dvdplay_cover(struct iso_volume *vol, int w, int h);

/* True when the image holds DVD-Video (VIDEO_TS/VIDEO_TS.IFO). */
int dvdplay_is_dvd(const char *iso_path);

/* Counters for tests (tools/dvdplaytest). */
typedef struct dvdplay_stats {
    uint64_t now;             /* the clock, 90 kHz title time */
    uint32_t shown, dropped, late, decoded, underruns;
    uint32_t es_bytes, pcm_frames, queued;
    uint32_t subtitles;       /* subtitle pictures decoded */   /* compressed video, sound and frames waiting */
    int title, titles;
} dvdplay_stats;
void dvdplay_get_stats(const dvdplay *p, dvdplay_stats *out);

#endif

#ifndef DVD2UMD_H
#define DVD2UMD_H

#include <stdint.h>
#include <stdio.h>

#include "../../src/core/dvd_nav.h"
#include "../../src/core/iso9660.h"
#include "../../src/core/umd_source.h"

#define SECTOR 2048
#define CLIP_START 90000            /* the first picture's PTS on every test disc */

/* The pictures of a clip: on the DVD, and on the UMD. */
typedef enum clip_rate {
    RATE_PAL,                       /* 25 a second, slowed to 23.976 */
    RATE_FILM,                      /* NTSC film with pulldown flags: 23.976 on both */
    RATE_TELECINE,                  /* NTSC film stored as 29.97 with repeated fields: 23.976 on the UMD */
    RATE_VIDEO                      /* NTSC video: 29.97 on both */
} clip_rate;

#define MAX_CLIPS 200

typedef struct job {
    const char *in, *out, *name, *atracdenc;
    char work[1024];
    int kbps;                       /* the film's video, 0: from the size budget */
    double seconds;                 /* convert only this much of each title cell, 0: all (for tests) */
    uint64_t size;                  /* the budget in MB */
    const char *audio_langs, *sub_langs;    /* "es,en": the DVD's tracks in order, for a DVD that does not name them */
    umd_source src;
    iso_volume vol;
    dvd_nav *nav;
} job;

/* A piece of the DVD to convert. A hold cell gets half a second of its last picture after it,
   behind a chapter mark: the script plays it as one chapter, which holds the picture. */
typedef struct src_cell {
    uint32_t first, last;           /* disc sectors */
    uint32_t ms;
    int interleaved, hold;
    uint32_t frame, frames;         /* set by the extraction: first picture, and length without the hold */
} src_cell;

typedef struct clip_audio {
    int id;                         /* DVD stream ID, as nav_play.audio_id */
    char lang[3];
} clip_audio;

typedef struct clip_sub {
    int id;                         /* DVD substream, 0x20+n */
    int forced;                     /* 1: only the units the DVD shows with subtitles off */
    char lang[3];
} clip_sub;

typedef struct clip {
    char name[9];                   /* "00001" */
    int film;                       /* the main film: 2 passes at the budget's bit rate; else constant quality */
    int menu;
    int wide;
    int pal, height;                /* of the DVD's pictures */
    src_cell *cells;
    int ncells;
    clip_audio audio[8];
    int naudio;
    clip_sub sub[32];
    int nsub;
    uint32_t palette[16];
    /* set by clip_extract */
    uint32_t frames;
    uint32_t audio_seen, dts_seen, lpcm_seen, mpeg_seen;   /* streams with data, one bit each */
    uint64_t subs_seen;
    int interlaced;
    clip_rate rate;
    /* set by clip_mux */
    uint32_t end_pts;
    uint8_t *clp;
    uint32_t clp_size;
} clip;

/* dvd2umd.c: errors end the program */
void die(const char *msg, const char *arg);

/* convert.c. Every step keeps its result in the clip's folder and is skipped when it is there. */
void clip_path(const job *j, const clip *c, const char *file, char *out, size_t size);
void clip_extract(job *j, clip *c);           /* title.vob on one clock, and the cells' pictures */
void clip_drop_empty(job *j, clip *c);        /* forced subtitle tracks without forced units */
void clip_audio_encode(job *j, clip *c);
void clip_video_encode(job *j, clip *c, int kbps, const uint32_t *marks, int nmarks);   /* kbps 0: constant quality */
void clip_mux(job *j, clip *c);
void clip_cover(job *j, clip *c, const char *file, int w, int h, double at);
uint32_t clip_audio_bytes(const clip *c);     /* sound of all tracks in the .MPS */
uint64_t file_size(const char *path);
int make_dir(const char *path);
/* The display time of the k-th picture. */
uint64_t frame_pts(const clip *c, uint64_t k);     /* the UMD's display time of picture k */
double clip_seconds(const clip *c, uint32_t frames);    /* what the pictures take on the UMD */

/* menus.c */
typedef struct disc_menus disc_menus;
disc_menus *menus_plan(job *j);               /* reads every PGC and lists the clips to convert */
clip *menus_clips(disc_menus *m, int *count);
int menus_marks(disc_menus *m, int clip_index, uint32_t *marks, int max);   /* pictures that start a chapter */
uint8_t *menus_playlist(disc_menus *m, uint32_t *size);
uint8_t *menus_rco(job *j, disc_menus *m, uint32_t *size);
int menus_film(const disc_menus *m);          /* index of the film's clip */

#endif

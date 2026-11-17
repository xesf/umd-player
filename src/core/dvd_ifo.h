#ifndef DVD_IFO_H
#define DVD_IFO_H

#include <stdint.h>
#include "iso9660.h"

/* DVD-Video structure from VIDEO_TS.IFO and the VTS_xx_0.IFO files: titles, chapters, cells,
   and the audio and subtitle streams. Layouts follow the DVD-Video information pages by
   MPUCoder (see docs/plan/dvd-playback.md). Encrypted discs are not supported: the caller
   must give a decrypted image. */

#define DVD_MAX_AUDIO 8
#define DVD_MAX_SUBP  32

enum { DVD_AUDIO_AC3, DVD_AUDIO_MPEG1, DVD_AUDIO_MPEG2, DVD_AUDIO_LPCM, DVD_AUDIO_DTS, DVD_AUDIO_OTHER };

typedef struct dvd_audio {
    uint8_t coding;          /* DVD_AUDIO_* */
    uint8_t channels;
    uint32_t rate;           /* Hz */
    char lang[3];            /* ISO 639 code, "" when the disc gives none */
    uint8_t ext;             /* 1 normal, 2 visually impaired, 3 and 4 director's comments */
} dvd_audio;

typedef struct dvd_subp {
    char lang[3];
    uint8_t ext;             /* 1 normal, 2 large, 3 children, 5 to 7 captions, 9 forced, 13 to 15 comments */
} dvd_subp;

/* One title set: the VOBs of its titles and the stream attributes they share. */
typedef struct dvd_vts {
    uint32_t vob_lba;        /* disc sector of VTS_xx_1.VOB; cell sectors count from here */
    uint32_t vob_sectors;    /* VTS_xx_1.VOB onwards, which are contiguous on the disc */
    uint8_t mpeg;            /* 1 or 2 */
    uint8_t pal;             /* 0 NTSC (525 lines, 29.97 Hz), 1 PAL (625 lines, 25 Hz) */
    uint8_t wide;            /* 16:9 */
    uint16_t width, height;  /* coded size from the attributes */
    uint8_t letterboxed;
    int naudio, nsubp;
    dvd_audio audio[DVD_MAX_AUDIO];
    dvd_subp subp[DVD_MAX_SUBP];
} dvd_vts;

typedef struct dvd_cell {
    uint32_t first;          /* first sector, relative to dvd_vts.vob_lba */
    uint32_t last;           /* last sector, inclusive */
    uint32_t last_vobu;      /* first sector of the last VOBU */
    uint32_t ms;             /* playback time */
    uint8_t interleaved;     /* stored in interleaved units (ILVUs) with other angles or paths:
                                follow the units' links instead of reading straight on */
    uint8_t angles;          /* an angle block: its cells, 1 otherwise */
    struct { uint32_t first, last, last_vobu; } angle[9];   /* each angle's sectors (angle[0] as above) */
} dvd_cell;

typedef struct dvd_title {
    int vts;                 /* index into dvd_disc.vts */
    int angles;
    int ncells;
    dvd_cell *cells;         /* in playback order, first angle (dvd_title_set_angle picks another) */
    int nchapters;
    uint32_t *chapter_ms;    /* start of each chapter */
    uint32_t *chapter_cell;  /* first cell of each chapter */
    uint32_t ms;             /* total playback time */
    uint8_t fps;             /* 25 or 30, from the playback time */
    /* Stream IDs on the disc for logical stream i (attributes in dvd_vts.audio[i] and
       subp[i]), or -1 when the title does not have it. Audio: AC-3 0x80+n, DTS 0x88+n,
       LPCM 0xA0+n (private stream 1 sub IDs), MPEG audio 0xC0+n (PES stream IDs).
       Subtitles: 0x20+n in private stream 1, the variant for the title's display shape. */
    int16_t audio_id[DVD_MAX_AUDIO];
    int16_t subp_id[DVD_MAX_SUBP];
    uint32_t palette[16];    /* subtitle colours as 0x00YYCrCb */
} dvd_title;

typedef struct dvd_disc {
    int ntitles;
    dvd_title *titles;
    int nvts;
    dvd_vts *vts;
} dvd_disc;

/* True when the image has VIDEO_TS/VIDEO_TS.IFO. */
int dvd_detect(iso_volume *v);

/* Reads every title. Returns 0, or negative when the disc is not DVD-Video or is damaged. */
int dvd_open(dvd_disc *d, iso_volume *v);
void dvd_close(dvd_disc *d);

/* Index of the longest title, the main feature on most discs, or -1. */
int dvd_longest_title(const dvd_disc *d);

/* Points the title's angle-block cells at the sectors of angle 1..angles (the first one for a
   block with fewer). */
void dvd_title_set_angle(dvd_title *t, int angle);

/* Disc sector of a title's cell sector. */
static inline uint32_t dvd_sector(const dvd_disc *d, const dvd_title *t, uint32_t rel)
{
    return d->vts[t->vts].vob_lba + rel;
}

/* A BCD playback time (hh mm ss ff, frame rate in the top bits of ff) in ms. */
uint32_t dvd_bcd_time_ms(const uint8_t *p, uint8_t *fps);

#endif

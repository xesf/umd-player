#ifndef DVD_SPU_H
#define DVD_SPU_H

#include <stdint.h>

/* DVD subtitles (subpicture units): a run-length coded bitmap of 2-bit pixels, the two fields
   stored apart, with 4 colours and 4 alpha levels picked from the title's 16-colour palette,
   and control sequences that say when the picture shows and hides. Layout from the DVD-Video
   information pages by MPUCoder. */

typedef struct dvd_spu {
    int x, y, w, h;            /* place on the video picture */
    uint8_t *rgba;             /* w * h * 4, straight alpha; free() it */
    uint32_t start, stop;      /* 90 kHz after the unit's time stamp; stop is UINT32_MAX when the
                                  unit does not say (it shows until the next one) */
    int forced;                /* shown even when subtitles are off (FSTA_DSP) */
} dvd_spu;

/* Total size of a unit from its first two bytes, or 0. */
uint32_t dvd_spu_size(const uint8_t *p, uint32_t len);

/* Decodes a whole unit. palette: 16 entries 0x00YYCrCb from the program chain. Returns 0, or
   -1 for a damaged unit or one that shows nothing. */
int dvd_spu_decode(const uint8_t *unit, uint32_t size, const uint32_t palette[16], dvd_spu *out);

#endif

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
    /* Menus (dvd_spu_decode_menu): the 2-bit pixels and the unit's own colours, kept so
       buttons can be drawn in their highlight colours. NULL otherwise. */
    uint8_t *index;            /* w * h values 0..3; free() it */
    uint8_t color[4], alpha[4];
} dvd_spu;

/* Total size of a unit from its first two bytes, or 0. */
uint32_t dvd_spu_size(const uint8_t *p, uint32_t len);

/* Decodes a whole unit. palette: 16 entries 0x00YYCrCb from the program chain. Returns 0, or
   -1 for a damaged unit or one that shows nothing. */
int dvd_spu_decode(const uint8_t *unit, uint32_t size, const uint32_t palette[16], dvd_spu *out);

/* The same for a menu: the whole display area is kept (a menu's normal state is often fully
   transparent, the highlight colours show the buttons), with the 2-bit pixels. */
int dvd_spu_decode_menu(const uint8_t *unit, uint32_t size, const uint32_t palette[16], dvd_spu *out);

/* Redraws out->rgba from its pixels: everywhere in the unit's own colours, and inside the
   rectangle x0..x1, y0..y1 (video coordinates, inclusive) in color/alpha, a button's highlight
   (colour numbers into the palette, alpha 0..15). x1 < x0 for no button. */
void dvd_spu_highlight(dvd_spu *s, const uint32_t palette[16], int x0, int y0, int x1, int y1,
                       const uint8_t color[4], const uint8_t alpha[4]);

#endif

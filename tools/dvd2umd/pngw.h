#ifndef PNGW_H
#define PNGW_H

#include <stddef.h>
#include <stdint.h>

/* Writes the PNG files that a UMD's subtitles and menus use: a palette of up to 16 colours with
   transparency (4 bits a pixel), compressed with our own deflate encoder (one block, fixed
   Huffman codes, hash-chain matches). */

/* rgba: w * h * 4, straight alpha. More than 16 colours are reduced to the 16 that cover the
   picture best. Returns a malloc'd file and its size, or NULL. */
uint8_t *pngw_16(const uint8_t *rgba, int w, int h, uint32_t *size);

/* The same with up to max colours (2 to 16), for a smaller file. */
uint8_t *pngw_few(const uint8_t *rgba, int w, int h, int max, uint32_t *size);

/* zlib data of n bytes. Returns malloc'd data and its size, or NULL. */
uint8_t *pngw_zlib(const uint8_t *d, uint32_t n, size_t *size);

/* Scales a picture into a new one of dw x dh. The source covers x0..x1, y0..y1 of the new
   picture (in its pixels, fractions allowed); the rest is transparent. Box filter on
   premultiplied colours. Returns malloc'd RGBA with straight alpha, or NULL. */
uint8_t *pngw_scale(const uint8_t *rgba, int w, int h, double x0, double y0, double x1, double y1, int dw, int dh);

#endif

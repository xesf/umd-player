#ifndef RCO_WRITE_H
#define RCO_WRITE_H

#include <stdint.h>
#include "rco.h"

/* Writes an RCO file (version 0x71, as in UMD_VIDEO/RESOURCE/): the reverse of rco.c, plus what
   the PSP's own reader needs and ours does not: the name hash tables (a prime number of slots,
   the sum of the name's characters, then the next free slot) and the back links. Uses rco's
   images, objects (parents before children, siblings in order; parent, name, pos, color, size,
   scale, anchor, image, action, init) and script. No animations or sounds. Every name must be
   unique in its table. Returns a malloc'd file, or NULL. */
uint8_t *rco_write(const rco *r, const char *script_name, uint32_t *size);

/* The part of a file from rco_write that a compressed file packs: from 0xA4, this many bytes. */
uint32_t rco_tables(const uint8_t *file, uint32_t size);

/* The same file with that part replaced by z, its zlib form. Returns a malloc'd file, or NULL. */
uint8_t *rco_pack(const uint8_t *file, const uint8_t *z, uint32_t zsize, uint32_t *size);

#endif

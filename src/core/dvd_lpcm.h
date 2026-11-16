#ifndef DVD_LPCM_H
#define DVD_LPCM_H

#include <stdint.h>

/* DVD LPCM audio (private stream 1, 0xA0 to 0xA7): 16, 20 or 24-bit big-endian samples at 48
   or 96 kHz, 1 to 8 channels. Output is 48 kHz 16-bit stereo: the first two channels (one
   channel is copied to both sides), 96 kHz halved by averaging sample pairs. */

typedef struct dvd_lpcm {
    uint8_t carry[64];         /* a sample group split between packets */
    uint32_t carry_len;
    int half;                  /* 96 kHz: an odd sample is waiting for its pair */
    int32_t pend[2];
} dvd_lpcm;

/* One packet's payload after the sub ID (frame count, first-frame offset, 3-byte header,
   samples). Writes up to max stereo frames to out and returns how many. */
int dvd_lpcm_decode(dvd_lpcm *s, const uint8_t *payload, uint32_t size, int16_t *out, int max);

#endif

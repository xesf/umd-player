#ifndef MP2DEC_H
#define MP2DEC_H

#include <stdint.h>

/* MPEG-1 Layer II audio (ISO/IEC 11172-3), the MPEG audio of DVD-Video: 32, 44.1 and 48 kHz,
   mono, stereo, joint stereo and dual channel. MPEG-2 extensions (more channels, half sample
   rates) are not decoded; an extension stream's base layer still plays as stereo. */

#define MP2_FRAME_SAMPLES 1152

typedef struct mp2_info {
    uint32_t frame_size;   /* bytes */
    int sample_rate, bit_rate, channels;
} mp2_info;

/* Reads the 4-byte header. Returns 0, or -1 if p does not start a Layer II frame. */
int mp2_parse_info(const uint8_t *p, uint32_t len, mp2_info *out);

typedef struct mp2dec mp2dec;
mp2dec *mp2dec_open(void);
void mp2dec_close(mp2dec *d);

/* Decodes one frame into MP2_FRAME_SAMPLES stereo samples per side (mono: both the same),
   nominal range -1..1. Returns 0, or -1 on a damaged frame (silence). */
int mp2dec_decode(mp2dec *d, const uint8_t *frame, uint32_t size, float *left, float *right);

#endif

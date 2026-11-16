#ifndef AC3DEC_H
#define AC3DEC_H

#include <stdint.h>

/* An AC-3 (Dolby Digital, ATSC A/52) audio decoder for DVD-Video: 32, 44.1 and 48 kHz, every
   channel mode, LFE, coupling, rematrixing, block switching, dynamic range control. E-AC-3 is
   not supported. Output is planar float, nominal range -1..1, and a stereo downmix. */

#define AC3_FRAME_SAMPLES 1536
#define AC3_MAX_CHANNELS  6

typedef struct ac3_info {
    uint32_t frame_size;   /* bytes, header included */
    int sample_rate;
    int bit_rate;          /* kbit/s */
    int acmod;             /* 0 dual mono (1+1), 1 mono, 2 stereo, 3 3/0, 4 2/1, 5 3/1, 6 2/2, 7 3/2 */
    int lfe;
    int channels;          /* full bandwidth channels plus LFE */
} ac3_info;

/* Reads the sync frame header (7 bytes). Returns 0, or -1 if p is not an AC-3 frame start. */
int ac3_parse_info(const uint8_t *p, uint32_t len, ac3_info *out);

typedef struct ac3dec ac3dec;

ac3dec *ac3dec_open(void);
void ac3dec_close(ac3dec *d);

/* Dynamic range control: 0 off (full range, the default), 1 the stream's compression. */
void ac3dec_set_drc(ac3dec *d, float amount);

/* Decodes one sync frame. out[ch] receives AC3_FRAME_SAMPLES samples per channel, in bitstream
   order (the full bandwidth channels, then LFE): L R for stereo, L C R Ls Rs LFE for 3/2.1.
   Returns the channel count, or -1 on a damaged frame (the output is then silence). */
int ac3dec_decode(ac3dec *d, const uint8_t *frame, uint32_t size, float *out[AC3_MAX_CHANNELS]);

/* Mixes the channels of the last frame to stereo with the levels the stream gives (Lo/Ro),
   normalised so the mix cannot clip, as A/52 section 7.8 describes. */
void ac3dec_downmix(const ac3dec *d, float *const in[AC3_MAX_CHANNELS], float *left, float *right);

#endif

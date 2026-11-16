#ifndef MPEG2DEC_H
#define MPEG2DEC_H

#include <stdint.h>

/* A software MPEG-2 video decoder for DVD-Video: Main profile at Main level, 4:2:0, frame and
   field pictures, every motion type (frame, field, 16x8, dual prime). MPEG-1 video is not
   supported; it reports what it cannot decode instead of guessing.

   Feed it the elementary stream in any chunks, with the PTS of the PES packet each chunk came
   from; take decoded frames in display order. A field pair comes out as one frame. Each frame
   stays valid until the next call to mpeg2dec_feed, mpeg2dec_flush or mpeg2dec_reset. */

#define MPEG2_NO_PTS UINT64_MAX

typedef struct mpeg2dec mpeg2dec;

typedef struct mpeg2dec_frame {
    const uint8_t *plane[3];   /* Y, Cb, Cr */
    int stride[3];
    int width, height;         /* from the sequence header; chroma is half of each */
    int interlaced;            /* progressive_frame == 0 */
    int top_field_first;
    int repeat_first_field;    /* show the first field again: 3:2 pulldown */
    int aspect;                /* aspect_ratio_information: 2 = 4:3, 3 = 16:9 */
    int frame_rate_code;       /* 3 = 25 Hz, 4 = 29.97 Hz */
    char type;                 /* 'I', 'P' or 'B' */
    uint64_t pts;              /* MPEG2_NO_PTS when the stream gave none */
} mpeg2dec_frame;

mpeg2dec *mpeg2dec_open(void);
void mpeg2dec_close(mpeg2dec *d);

/* Adds stream bytes and decodes every picture that is complete. pts belongs to the first
   picture that starts in this chunk, as in a PES packet. Returns 0, or -1 on a stream it cannot
   decode (the message is in mpeg2dec_error); it keeps going with the next picture. */
int mpeg2dec_feed(mpeg2dec *d, const uint8_t *data, uint32_t size, uint64_t pts);

/* Decodes the picture still waiting for its end and releases the last reference frame. */
void mpeg2dec_flush(mpeg2dec *d);

/* The next frame for display; 0 when none is ready. */
int mpeg2dec_output(mpeg2dec *d, mpeg2dec_frame *out);

/* Forgets the stream and every picture, for a seek. Decoding restarts at the next I picture. */
void mpeg2dec_reset(mpeg2dec *d);

const char *mpeg2dec_error(const mpeg2dec *d);

/* Slice threading. The slices of a picture are independent, so the decoder can split them
   into count jobs. exec must run job(arg, 0) .. job(arg, count - 1), in parallel if it can,
   and return when all are done. The core has no threads of its own; the caller brings them. */
typedef void (*mpeg2dec_job)(void *arg, int index);
typedef void (*mpeg2dec_exec)(void *user, mpeg2dec_job job, void *arg, int count);
void mpeg2dec_set_threads(mpeg2dec *d, mpeg2dec_exec exec, void *user, int count);

#endif

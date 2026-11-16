/*
 * DTS (DCA) core audio decoder interface for umd-player.
 *
 * Copyright (c) 2026 xesf
 *
 * This file is part of the DTS core decoder in umd-player, which is derived from FFmpeg.
 * It is free software; you can redistribute it and/or modify it under the terms of the
 * GNU Lesser General Public License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * You should have received a copy of the GNU Lesser General Public License along with it;
 * see src/core/dca/COPYING.LGPLv2.1.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef DTS_H
#define DTS_H

#include <stdint.h>

/* A DTS Coherent Acoustics core decoder for DVD-Video: every core channel arrangement (mono to
   5.0) plus LFE, ADPCM prediction, joint intensity, high frequency VQ, sum/difference coding.
   Extensions (XCH 6.1, X96, DTS-HD) are skipped; the core channels still decode. Output is
   planar float, nominal range -1..1, and a stereo downmix. */

#define DTS_MAX_CHANNELS 6
#define DTS_MAX_SAMPLES  4096   /* per channel per frame; DVD frames carry 512 */

typedef struct dts_info {
    uint32_t frame_size;   /* bytes in the stream as given, header included */
    int sample_rate;
    int channels;          /* full bandwidth channels plus LFE */
    int lfe;
    int samples;           /* per channel per frame */
} dts_info;

/* Reads the core frame header. Accepts the 16-bit big-endian form (sync 7FFE8001, what
   DVD-Video carries), 16-bit little-endian, and the 14-bit forms in either byte order.
   Returns 0, or -1 if p is not a DTS core frame start. */
int dts_parse_info(const uint8_t *p, uint32_t len, dts_info *out);

typedef struct dtsdec dtsdec;

/* The first call also builds the shared Huffman tables: open the first decoder before any
   other thread uses one. */
dtsdec *dtsdec_open(void);
void dtsdec_close(dtsdec *d);

/* Drops the filter and prediction history, for a seek. */
void dtsdec_flush(dtsdec *d);

/* Decodes one frame (frame_size bytes from dts_parse_info). out[ch] receives info.samples
   floats per channel, for the channels present, in FFmpeg's (WAV) order:
     mono C;  stereo, dual mono, Lt/Rt L R;  3/0 L R C;  2/1 L R Cs;  3/1 L R C Cs;
     2/2 L R Ls Rs;  3/2 L R C Ls Rs;  with LFE after C, or after R when there is no C
     (5.1: L R C LFE Ls Rs).
   Returns the channel count, or -1 on a damaged frame (the output is then silence, when the
   header could be read). */
int dtsdec_decode(dtsdec *d, const uint8_t *frame, uint32_t size, float *out[DTS_MAX_CHANNELS]);

/* Mixes the channels of the last frame (in the order above) to stereo, Lo/Ro. It uses the
   stream's own downmix coefficients when the frame carries Lo/Ro or Lt/Rt ones, otherwise
   centre and surrounds at -3 dB (a single surround at -6 dB per side), LFE dropped; either
   way scaled so the mix cannot clip. */
void dtsdec_downmix(const dtsdec *d, float *const in[DTS_MAX_CHANNELS], float *left, float *right,
                    int samples);

#endif

/*
 * DTS (DCA) core audio decoder front end for umd-player.
 *
 * Based on FFmpeg libavcodec/dcadec.c and dca.c (n7.1):
 * Copyright (C) 2016 foo86
 * Copyright (C) 2004 Gildas Bazin
 *
 * Changes for umd-player, Copyright (c) 2026 xesf: removed the AVCodec framework, the core
 * only, a plain interface (dts.h), and a stereo downmix normalised so it cannot clip.
 *
 * This file is part of the DTS core decoder in umd-player, which is derived from FFmpeg.
 * It is free software; you can redistribute it and/or modify it under the terms of the
 * GNU Lesser General Public License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without
 * even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License along with it;
 * see src/core/dca/COPYING.LGPLv2.1.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "dts.h"

#include <stdlib.h>

#include "dca_core.h"

#define DTS_MAX_FRAME 16384   /* the 14-bit frame size field, in 16-bit form */

struct dtsdec {
    DCACoreDecoder core;
    uint8_t buf[DTS_MAX_FRAME + 64];
    int ch_mask;      /* speakers of the last decoded frame */
    int ok;           /* the last frame decoded */
};

enum { FMT_BE16, FMT_LE16, FMT_BE14, FMT_LE14 };

static int detect(const uint8_t *p, uint32_t len)
{
    uint32_t w;

    if (len < 6)
        return -1;
    w = AV_RB32(p);
    if (w == DCA_SYNCWORD_CORE_BE)
        return FMT_BE16;
    if (w == DCA_SYNCWORD_CORE_LE)
        return FMT_LE16;
    if (w == DCA_SYNCWORD_CORE_14B_BE && p[4] == 0x07 && (p[5] & 0xF0) == 0xF0)
        return FMT_BE14;
    if (w == DCA_SYNCWORD_CORE_14B_LE && p[5] == 0x07 && (p[4] & 0xF0) == 0xF0)
        return FMT_LE14;
    return -1;
}

/* libavcodec/dca.c avpriv_dca_convert_bitstream: to the 16-bit big-endian form. */
static uint32_t convert(int fmt, const uint8_t *src, uint32_t n, uint8_t *dst)
{
    uint32_t i, out = 0, acc = 0;
    int bits = 0;

    switch (fmt) {
    case FMT_BE16:
        memcpy(dst, src, n);
        return n;
    case FMT_LE16:
        for (i = 0; i + 1 < n; i += 2)
            dst[i] = src[i + 1], dst[i + 1] = src[i];
        return n & ~1U;
    default:
        for (i = 0; i + 1 < n; i += 2) {
            unsigned w = fmt == FMT_BE14 ? (unsigned)src[i] << 8 | src[i + 1]
                                         : (unsigned)src[i + 1] << 8 | src[i];
            acc = acc << 14 | (w & 0x3FFF);
            bits += 14;
            while (bits >= 8) {
                bits -= 8;
                dst[out++] = (uint8_t)(acc >> bits);
            }
        }
        if (bits)
            dst[out++] = (uint8_t)(acc << (8 - bits));
        return out;
    }
}

int dts_parse_info(const uint8_t *p, uint32_t len, dts_info *out)
{
    uint8_t hdr[32];
    DCACoreFrameHeader h;
    GetBitContext gb;
    int fmt = detect(p, len);
    uint32_t n;

    if (fmt < 0)
        return -1;
    n = len < 32 ? len : 32;
    n = convert(fmt, p, n, hdr);
    if (n < DCA_CORE_FRAME_HEADER_SIZE)
        return -1;
    init_get_bits8(&gb, hdr, (int)n);
    if (ff_dca_parse_core_frame_header(&h, &gb) < 0)
        return -1;
    out->frame_size = h.frame_size;
    if (fmt >= FMT_BE14)   /* 14 bits in each 16-bit word */
        out->frame_size = (h.frame_size * 8U + 13) / 14 * 2;
    out->sample_rate = (int)ff_dca_sample_rates[h.sr_code];
    out->lfe = h.lfe_present != DCA_LFE_FLAG_NONE;
    out->channels = ff_dca_channels[h.audio_mode] + out->lfe;
    out->samples = h.npcmblocks * DCA_PCMBLOCK_SAMPLES;
    return 0;
}

static int vlcs_built;

dtsdec *dtsdec_open(void)
{
    dtsdec *d = malloc(sizeof(*d));

    if (!d)
        return NULL;
    if (!vlcs_built) {
        ff_dca_init_vlcs();
        vlcs_built = 1;
    }
    ff_dca_core_init(&d->core);
    d->ch_mask = 0;
    d->ok = 0;
    return d;
}

void dtsdec_close(dtsdec *d)
{
    free(d);
}

void dtsdec_flush(dtsdec *d)
{
    ff_dca_core_flush(&d->core);
}

/* Speakers in FFmpeg's output order (dcadec.c dca2wav_norm): L R C LFE Cs Ls Rs. */
static const int8_t wav_order[DCA_SPEAKER_COUNT] = {
    DCA_SPEAKER_L, DCA_SPEAKER_R, DCA_SPEAKER_C, DCA_SPEAKER_LFE1,
    DCA_SPEAKER_Cs, DCA_SPEAKER_Ls, DCA_SPEAKER_Rs
};

int dtsdec_decode(dtsdec *d, const uint8_t *frame, uint32_t size, float *out[DTS_MAX_CHANNELS])
{
    float *spkr_out[DCA_SPEAKER_COUNT] = { NULL };
    const uint8_t *data = frame;
    dts_info info;
    int fmt = detect(frame, size), i, n = 0, mask;

    d->ok = 0;
    if (fmt < 0 || dts_parse_info(frame, size, &info) < 0)
        return -1;
    if (fmt != FMT_BE16) {
        uint32_t m = size < DTS_MAX_FRAME ? size : DTS_MAX_FRAME;
        size = convert(fmt, frame, m, d->buf);
        data = d->buf;
    }

    /* The layout comes from the header, so the output is placed even if the data is bad. */
    {
        static const uint8_t amode_mask[DCA_AMODE_COUNT] = {
            DCA_SPEAKER_LAYOUT_MONO, DCA_SPEAKER_LAYOUT_STEREO, DCA_SPEAKER_LAYOUT_STEREO,
            DCA_SPEAKER_LAYOUT_STEREO, DCA_SPEAKER_LAYOUT_STEREO, DCA_SPEAKER_LAYOUT_3_0,
            DCA_SPEAKER_LAYOUT_2_1, DCA_SPEAKER_LAYOUT_3_1, DCA_SPEAKER_LAYOUT_2_2,
            DCA_SPEAKER_LAYOUT_5POINT0
        };
        GetBitContext gb;
        DCACoreFrameHeader h;

        init_get_bits8(&gb, data, (int)(size < 32 ? size : 32));
        if (ff_dca_parse_core_frame_header(&h, &gb) < 0)
            return -1;
        mask = amode_mask[h.audio_mode] | (h.lfe_present ? DCA_SPEAKER_MASK_LFE1 : 0);
    }
    for (i = 0; i < DCA_SPEAKER_COUNT; i++)
        if (mask & (1 << wav_order[i]))
            spkr_out[wav_order[i]] = out[n++];

    if (ff_dca_core_parse(&d->core, data, (int)size) < 0 ||
        d->core.ch_mask != mask ||
        ff_dca_core_filter_frame(&d->core, spkr_out) < 0) {
        for (i = 0; i < n; i++)
            memset(out[i], 0, (size_t)info.samples * sizeof(float));
        return -1;
    }
    d->ch_mask = mask;
    d->ok = 1;
    return n;
}

void dtsdec_downmix(const dtsdec *d, float *const in[DTS_MAX_CHANNELS], float *left, float *right,
                    int samples)
{
    const float *spkr[DCA_SPEAKER_COUNT] = { NULL };
    float cl[DCA_SPEAKER_COUNT] = { 0 }, cr[DCA_SPEAKER_COUNT] = { 0 };
    const DCACoreDecoder *s = &d->core;
    int i, n = 0, mask = d->ch_mask;
    float suml = 0, sumr = 0, norm;

    if (!d->ok || !mask) {
        memset(left, 0, (size_t)samples * sizeof(float));
        memset(right, 0, (size_t)samples * sizeof(float));
        return;
    }
    for (i = 0; i < DCA_SPEAKER_COUNT; i++)
        if (mask & (1 << wav_order[i]))
            spkr[wav_order[i]] = in[n++];

    if (mask == DCA_SPEAKER_LAYOUT_MONO || mask == (DCA_SPEAKER_LAYOUT_MONO | DCA_SPEAKER_MASK_LFE1)) {
        cl[DCA_SPEAKER_C] = cr[DCA_SPEAKER_C] = 1;
    } else if (s->prim_dmix_embedded && (s->prim_dmix_type == DCA_DMIX_TYPE_LoRo ||
                                         s->prim_dmix_type == DCA_DMIX_TYPE_LtRt)) {
        /* libavcodec/dcadec.c ff_dca_downmix_to_stereo_float: Q15 coefficients for each
           speaker in mask order, left row then right row. */
        const int *coeff_l = s->prim_dmix_coeff, *coeff_r = coeff_l + av_popcount((unsigned)mask);
        for (i = 0; i < DCA_SPEAKER_COUNT; i++) {
            if (!(mask & (1 << i)))
                continue;
            cl[i] = *coeff_l++ * (1.0f / (1 << 15));
            cr[i] = *coeff_r++ * (1.0f / (1 << 15));
        }
    } else {
        const float m3 = 0.70710678f;
        cl[DCA_SPEAKER_L] = cr[DCA_SPEAKER_R] = 1;
        cl[DCA_SPEAKER_C] = cr[DCA_SPEAKER_C] = m3;
        cl[DCA_SPEAKER_Ls] = cr[DCA_SPEAKER_Rs] = m3;
        cl[DCA_SPEAKER_Cs] = cr[DCA_SPEAKER_Cs] = 0.5f;
    }
    for (i = 0; i < DCA_SPEAKER_COUNT; i++) {
        if (!spkr[i])
            cl[i] = cr[i] = 0;
        suml += fabsf(cl[i]);
        sumr += fabsf(cr[i]);
    }
    norm = FFMAX(suml, sumr);
    norm = norm > 1 ? 1 / norm : 1;

    for (int k = 0; k < samples; k++) {
        float l = 0, r = 0;
        for (i = 0; i < DCA_SPEAKER_COUNT; i++) {
            if (!spkr[i])
                continue;
            l += cl[i] * spkr[i][k];
            r += cr[i] * spkr[i][k];
        }
        left[k] = l * norm;
        right[k] = r * norm;
    }
}

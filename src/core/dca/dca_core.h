/*
 * Copyright (C) 2016 foo86
 *
 * Changes for umd-player, Copyright (c) 2026 xesf: the core decoder only (float output, no
 * fixed-point path, no XCH, XXCH, X96, XBR, EXSS, XLL or LBR), fixed-size buffers in place of
 * av_fast_malloc, and no AVCodecContext.
 *
 * This file is part of the DTS core decoder in umd-player, which is derived from FFmpeg 7.1
 * (libavcodec/dca_core.h, dca.h, dcamath.h). It is free software; you can redistribute it
 * and/or modify it under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1 of the License, or (at your option) any
 * later version.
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

#ifndef DCA_DCA_CORE_H
#define DCA_DCA_CORE_H

#include <stdint.h>

#include "ffcompat.h"
#include "dcadata.h"
#include "dcahuff.h"

/* ---- dca_syncwords.h ---- */
#define DCA_SYNCWORD_CORE_BE              0x7FFE8001U
#define DCA_SYNCWORD_CORE_LE              0xFE7F0180U
#define DCA_SYNCWORD_CORE_14B_BE          0x1FFFE800U
#define DCA_SYNCWORD_CORE_14B_LE          0xFF1F00E8U
#define DCA_SYNCWORD_REV1AUX              0x9A1105A0U

/* ---- dca.h ---- */
#define DCA_CORE_FRAME_HEADER_SIZE      18

enum DCAParseError {
    DCA_PARSE_ERROR_SYNC_WORD       = -1,
    DCA_PARSE_ERROR_DEFICIT_SAMPLES = -2,
    DCA_PARSE_ERROR_PCM_BLOCKS      = -3,
    DCA_PARSE_ERROR_FRAME_SIZE      = -4,
    DCA_PARSE_ERROR_AMODE           = -5,
    DCA_PARSE_ERROR_SAMPLE_RATE     = -6,
    DCA_PARSE_ERROR_RESERVED_BIT    = -7,
    DCA_PARSE_ERROR_LFE_FLAG        = -8,
    DCA_PARSE_ERROR_PCM_RES         = -9,
};

typedef struct DCACoreFrameHeader {
    uint8_t     normal_frame;       ///< Frame type
    uint8_t     deficit_samples;    ///< Deficit sample count
    uint8_t     crc_present;        ///< CRC present flag
    uint8_t     npcmblocks;         ///< Number of PCM sample blocks
    uint16_t    frame_size;         ///< Primary frame byte size
    uint8_t     audio_mode;         ///< Audio channel arrangement
    uint8_t     sr_code;            ///< Core audio sampling frequency
    uint8_t     br_code;            ///< Transmission bit rate
    uint8_t     drc_present;        ///< Embedded dynamic range flag
    uint8_t     ts_present;         ///< Embedded time stamp flag
    uint8_t     aux_present;        ///< Auxiliary data flag
    uint8_t     hdcd_master;        ///< HDCD mastering flag
    uint8_t     ext_audio_type;     ///< Extension audio descriptor flag
    uint8_t     ext_audio_present;  ///< Extended coding flag
    uint8_t     sync_ssf;           ///< Audio sync word insertion flag
    uint8_t     lfe_present;        ///< Low frequency effects flag
    uint8_t     predictor_history;  ///< Predictor history flag switch
    uint8_t     filter_perfect;     ///< Multirate interpolator switch
    uint8_t     encoder_rev;        ///< Encoder software revision
    uint8_t     copy_hist;          ///< Copy history
    uint8_t     pcmr_code;          ///< Source PCM resolution
    uint8_t     sumdiff_front;      ///< Front sum/difference flag
    uint8_t     sumdiff_surround;   ///< Surround sum/difference flag
    uint8_t     dn_code;            ///< Dialog normalization / unspecified
} DCACoreFrameHeader;

/* Only the core's speakers. */
enum DCASpeaker {
    DCA_SPEAKER_C,    DCA_SPEAKER_L,    DCA_SPEAKER_R,    DCA_SPEAKER_Ls,
    DCA_SPEAKER_Rs,   DCA_SPEAKER_LFE1, DCA_SPEAKER_Cs,
    DCA_SPEAKER_COUNT
};

enum DCASpeakerMask {
    DCA_SPEAKER_MASK_C     = 0x00000001,
    DCA_SPEAKER_MASK_L     = 0x00000002,
    DCA_SPEAKER_MASK_R     = 0x00000004,
    DCA_SPEAKER_MASK_Ls    = 0x00000008,
    DCA_SPEAKER_MASK_Rs    = 0x00000010,
    DCA_SPEAKER_MASK_LFE1  = 0x00000020,
    DCA_SPEAKER_MASK_Cs    = 0x00000040,
};

#define DCA_SPEAKER_LAYOUT_MONO         (DCA_SPEAKER_MASK_C)
#define DCA_SPEAKER_LAYOUT_STEREO       (DCA_SPEAKER_MASK_L | DCA_SPEAKER_MASK_R)
#define DCA_SPEAKER_LAYOUT_3_0          (DCA_SPEAKER_LAYOUT_STEREO | DCA_SPEAKER_MASK_C)
#define DCA_SPEAKER_LAYOUT_2_1          (DCA_SPEAKER_LAYOUT_STEREO | DCA_SPEAKER_MASK_Cs)
#define DCA_SPEAKER_LAYOUT_3_1          (DCA_SPEAKER_LAYOUT_3_0 | DCA_SPEAKER_MASK_Cs)
#define DCA_SPEAKER_LAYOUT_2_2          (DCA_SPEAKER_LAYOUT_STEREO | DCA_SPEAKER_MASK_Ls | DCA_SPEAKER_MASK_Rs)
#define DCA_SPEAKER_LAYOUT_5POINT0      (DCA_SPEAKER_LAYOUT_3_0 | DCA_SPEAKER_MASK_Ls | DCA_SPEAKER_MASK_Rs)

enum DCADownMixType {
    DCA_DMIX_TYPE_1_0,
    DCA_DMIX_TYPE_LoRo,
    DCA_DMIX_TYPE_LtRt,
    DCA_DMIX_TYPE_3_0,
    DCA_DMIX_TYPE_2_1,
    DCA_DMIX_TYPE_2_2,
    DCA_DMIX_TYPE_3_1,
    DCA_DMIX_TYPE_COUNT
};

extern const uint32_t ff_dca_sample_rates[16];
extern const uint8_t ff_dca_bits_per_sample[8];

int ff_dca_parse_core_frame_header(DCACoreFrameHeader *h, GetBitContext *gb);

/* ---- dcamath.h ---- */
static inline int32_t norm__(int64_t a, int bits)
{
    if (bits > 0)
        return (int32_t)((a + (INT64_C(1) << (bits - 1))) >> bits);
    else
        return (int32_t)a;
}

static inline int32_t mul__(int32_t a, int32_t b, int bits)
{
    return norm__((int64_t)a * b, bits);
}

static inline int32_t norm13(int64_t a) { return norm__(a, 13); }
static inline int32_t mul17(int32_t a, int32_t b) { return mul__(a, b, 17); }
static inline int32_t mul23(int32_t a, int32_t b) { return mul__(a, b, 23); }
static inline int32_t clip23(int32_t a) { return av_clip_intp2(a, 23); }

/* ---- dca_core.h ---- */
#define DCA_CHANNELS            5   /* core channels without LFE (FFmpeg: 7, for XCH/XXCH) */
#define DCA_SUBBANDS            32
#define DCA_SUBFRAMES           16
#define DCA_SUBBAND_SAMPLES     8
#define DCA_PCMBLOCK_SAMPLES    32
#define DCA_LFE_HISTORY         8
#define DCA_ABITS_MAX           26
#define DCA_PCMBLOCKS_MAX       128

#define DCA_CORE_CHANNELS_MAX       6
#define DCA_DMIX_CHANNELS_MAX       4

enum DCACoreAudioMode {
    DCA_AMODE_MONO,             // Mode 0: A (mono)
    DCA_AMODE_MONO_DUAL,        // Mode 1: A + B (dual mono)
    DCA_AMODE_STEREO,           // Mode 2: L + R (stereo)
    DCA_AMODE_STEREO_SUMDIFF,   // Mode 3: (L+R) + (L-R) (sum-diff)
    DCA_AMODE_STEREO_TOTAL,     // Mode 4: LT + RT (left and right total)
    DCA_AMODE_3F,               // Mode 5: C + L + R
    DCA_AMODE_2F1R,             // Mode 6: L + R + S
    DCA_AMODE_3F1R,             // Mode 7: C + L + R + S
    DCA_AMODE_2F2R,             // Mode 8: L + R + SL + SR
    DCA_AMODE_3F2R,             // Mode 9: C + L + R + SL + SR

    DCA_AMODE_COUNT
};

enum DCACoreLFEFlag {
    DCA_LFE_FLAG_NONE,
    DCA_LFE_FLAG_128,
    DCA_LFE_FLAG_64,
    DCA_LFE_FLAG_INVALID
};

typedef struct DCADSPData {
    float hist1[512];
    float hist2[32];
    int offset;
} DCADSPData;

/* av_tx inverse MDCT of 32 coefficients, half output; see dca_core.c. */
typedef struct DCAIMDCT {
    float pre_re[16], pre_im[16];
    float post_re[16], post_im[16];
    float tw_re[8], tw_im[8];
    uint8_t bitrev[16];
} DCAIMDCT;

typedef struct DCACoreDecoder {
    GetBitContext   gb;

    // Bit stream header
    int     crc_present;        ///< CRC present flag
    int     npcmblocks;         ///< Number of PCM sample blocks
    int     frame_size;         ///< Primary frame byte size
    int     audio_mode;         ///< Audio channel arrangement
    int     sample_rate;        ///< Core audio sampling frequency
    int     bit_rate;           ///< Transmission bit rate
    int     drc_present;        ///< Embedded dynamic range flag
    int     ts_present;         ///< Embedded time stamp flag
    int     aux_present;        ///< Auxiliary data flag
    int     ext_audio_type;     ///< Extension audio descriptor flag
    int     ext_audio_present;  ///< Extended coding flag
    int     sync_ssf;           ///< Audio sync word insertion flag
    int     lfe_present;        ///< Low frequency effects flag
    int     predictor_history;  ///< Predictor history flag switch
    int     filter_perfect;     ///< Multirate interpolator switch
    int     source_pcm_res;     ///< Source PCM resolution
    int     es_format;          ///< Extended surround (ES) mastering flag
    int     sumdiff_front;      ///< Front sum/difference flag
    int     sumdiff_surround;   ///< Surround sum/difference flag

    // Primary audio coding header
    int         nsubframes;     ///< Number of subframes
    int         nchannels;      ///< Number of primary audio channels
    int         ch_mask;        ///< Speaker layout mask (incl. LFE)
    int8_t      nsubbands[DCA_CHANNELS];                ///< Subband activity count
    int8_t      subband_vq_start[DCA_CHANNELS];         ///< High frequency VQ start subband
    int8_t      joint_intensity_index[DCA_CHANNELS];    ///< Joint intensity coding index
    int8_t      transition_mode_sel[DCA_CHANNELS];      ///< Transient mode code book
    int8_t      scale_factor_sel[DCA_CHANNELS];         ///< Scale factor code book
    int8_t      bit_allocation_sel[DCA_CHANNELS];       ///< Bit allocation quantizer select
    int8_t      quant_index_sel[DCA_CHANNELS][DCA_CODE_BOOKS];  ///< Quantization index codebook select
    int32_t     scale_factor_adj[DCA_CHANNELS][DCA_CODE_BOOKS]; ///< Scale factor adjustment

    // Primary audio coding side information
    int8_t      nsubsubframes[DCA_SUBFRAMES];   ///< Subsubframe count for each subframe
    int8_t      prediction_mode[DCA_CHANNELS][DCA_SUBBANDS];            ///< Prediction mode
    int16_t     prediction_vq_index[DCA_CHANNELS][DCA_SUBBANDS];        ///< Prediction coefficients VQ address
    int8_t      bit_allocation[DCA_CHANNELS][DCA_SUBBANDS];             ///< Bit allocation index
    int8_t      transition_mode[DCA_SUBFRAMES][DCA_CHANNELS][DCA_SUBBANDS]; ///< Transition mode
    int32_t     scale_factors[DCA_CHANNELS][DCA_SUBBANDS][2];               ///< Scale factors (2x for transients)
    int8_t      joint_scale_sel[DCA_CHANNELS];                              ///< Joint subband codebook select
    int32_t     joint_scale_factors[DCA_CHANNELS][DCA_SUBBANDS];            ///< Scale factors for joint subband coding

    // Auxiliary data
    int     prim_dmix_embedded; ///< Auxiliary dynamic downmix flag
    int     prim_dmix_type;     ///< Auxiliary primary channel downmix type
    int     prim_dmix_coeff[DCA_DMIX_CHANNELS_MAX * DCA_CORE_CHANNELS_MAX]; ///< Dynamic downmix code coefficients

    // Sample buffers
    int32_t subband_buffer[DCA_CHANNELS * DCA_SUBBANDS * (DCA_ADPCM_COEFFS + DCA_PCMBLOCKS_MAX)];
    int32_t *subband_samples[DCA_CHANNELS][DCA_SUBBANDS];   ///< Subband samples
    int32_t lfe_samples[DCA_LFE_HISTORY + DCA_PCMBLOCKS_MAX / 2];   ///< Decimated LFE samples

    // DSP contexts
    DCADSPData  dcadsp_data[DCA_CHANNELS];    ///< FIR history buffers
    DCAIMDCT    imdct;
} DCACoreDecoder;

int ff_dca_core_parse(DCACoreDecoder *s, const uint8_t *data, int size);
/* output_samples[spkr]: npcmblocks * 32 floats for each speaker in ch_mask. */
int ff_dca_core_filter_frame(DCACoreDecoder *s, float *output_samples[DCA_SPEAKER_COUNT]);
void ff_dca_core_flush(DCACoreDecoder *s);
void ff_dca_core_init(DCACoreDecoder *s);

#endif

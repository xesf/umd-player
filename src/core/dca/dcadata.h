/*
 * DCA compatible decoder data
 *
 * This file is part of the DTS core decoder in umd-player, which is derived from FFmpeg 7.1
 * (libavcodec/dcadata.h), trimmed to the core decoder's tables by xesf, 2026.
 * It is free software; you can redistribute it and/or modify it under the terms of the
 * GNU Lesser General Public License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * You should have received a copy of the GNU Lesser General Public License along with it;
 * see src/core/dca/COPYING.LGPLv2.1.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef DCA_DCADATA_H
#define DCA_DCADATA_H

#include <stdint.h>

#include "dcahuff.h"

#define DCA_ADPCM_COEFFS        4
#define DCA_ADPCM_VQCODEBOOK_SZ 4096

extern const uint32_t ff_dca_bit_rates[32];

extern const uint8_t ff_dca_channels[16];

extern const uint8_t ff_dca_dmix_primary_nch[8];

extern const uint8_t ff_dca_quant_index_sel_nbits[DCA_CODE_BOOKS];
extern const uint8_t ff_dca_quant_index_group_size[DCA_CODE_BOOKS];

extern const int16_t ff_dca_adpcm_vb[DCA_ADPCM_VQCODEBOOK_SZ][DCA_ADPCM_COEFFS];

extern const uint32_t ff_dca_scale_factor_quant6[64];
extern const uint32_t ff_dca_scale_factor_quant7[128];

extern const uint32_t ff_dca_joint_scale_factors[129];

extern const uint32_t ff_dca_scale_factor_adj[4];

extern const uint32_t ff_dca_quant_levels[32];

extern const uint32_t ff_dca_lossy_quant[32];

extern const uint32_t ff_dca_lossless_quant[32];

extern const int8_t ff_dca_high_freq_vq[1024][32];

extern const float ff_dca_fir_32bands_perfect[512];
extern const float ff_dca_fir_32bands_nonperfect[512];

extern const float ff_dca_lfe_fir_64[256];
extern const float ff_dca_lfe_fir_128[256];

#define FF_DCA_DMIXTABLE_SIZE       242U

extern const uint16_t ff_dca_dmixtable[FF_DCA_DMIXTABLE_SIZE];

#endif /* DCA_DCADATA_H */

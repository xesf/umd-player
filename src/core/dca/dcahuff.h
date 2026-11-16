/*
 * DCA compatible decoder - huffman tables
 * Copyright (C) 2004 Gildas Bazin
 * Copyright (C) 2007 Konstantin Shishkov
 *
 * This file is part of the DTS core decoder in umd-player, which is derived from FFmpeg 7.1
 * (libavcodec/dcahuff.h), trimmed to the core decoder's codebooks by xesf, 2026.
 * It is free software; you can redistribute it and/or modify it under the terms of the
 * GNU Lesser General Public License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * You should have received a copy of the GNU Lesser General Public License along with it;
 * see src/core/dca/COPYING.LGPLv2.1.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef DCA_DCAHUFF_H
#define DCA_DCAHUFF_H

#include <stdint.h>

#include "ffcompat.h"

#define DCA_CODE_BOOKS      10
#define DCA_BITALLOC_12_COUNT    5

extern VLC  ff_dca_vlc_bit_allocation[5];
#define DCA_TMODE_VLC_BITS 3
extern VLC  ff_dca_vlc_transition_mode[4];
#define DCA_SCALES_VLC_BITS 9
extern VLC  ff_dca_vlc_scale_factor[5];
extern VLC  ff_dca_vlc_quant_index[DCA_CODE_BOOKS][7];

extern const int8_t  ff_dca_bitalloc_offsets[DCA_CODE_BOOKS];
extern const uint8_t ff_dca_bitalloc_sizes[DCA_CODE_BOOKS];
extern const uint8_t ff_dca_vlc_src_tables[][2];

void ff_dca_init_vlcs(void);

#endif /* DCA_DCAHUFF_H */

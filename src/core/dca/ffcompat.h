/*
 * Minimal replacements for the FFmpeg framework used by the DTS core decoder.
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

#ifndef DCA_FFCOMPAT_H
#define DCA_FFCOMPAT_H

#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define av_log(...) ((void)0)
#define av_assert1(cond) ((void)0)

#define AVERROR_INVALIDDATA  (-1)
#define AVERROR_PATCHWELCOME (-2)

#define FFMIN(a, b) ((a) > (b) ? (b) : (a))
#define FFMAX(a, b) ((a) > (b) ? (a) : (b))
#define FF_ARRAY_ELEMS(a) (sizeof(a) / sizeof((a)[0]))

#define DECLARE_ALIGNED(n, t, v) t v

static inline int av_log2(unsigned v)
{
    int n = 0;
    while (v >>= 1)
        n++;
    return n;
}

static inline int av_popcount(unsigned v)
{
    int n = 0;
    for (; v; v &= v - 1)
        n++;
    return n;
}

static inline int32_t av_clip_intp2(int32_t a, int p)
{
    if (((uint32_t)a + (1U << p)) & ~((2U << p) - 1))
        return (a >> 31) ^ ((1 << p) - 1);
    return a;
}

static inline uint32_t AV_RB32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Bit reader. Reads past the end return zero bits, like FFmpeg's zero-padded packets; the
   position may run past the end, so get_bits_left() can go negative, which the decoder checks. */
typedef struct GetBitContext {
    const uint8_t *buffer;
    int index;
    int size_in_bits;
} GetBitContext;

static inline int init_get_bits8(GetBitContext *s, const uint8_t *buffer, int byte_size)
{
    s->buffer = buffer;
    s->index = 0;
    s->size_in_bits = byte_size * 8;
    return 0;
}

/* n: 0..32 */
static inline uint32_t show_bits_long(const GetBitContext *s, int n)
{
    uint64_t w = 0;
    int byte = s->index >> 3, bytes = s->size_in_bits >> 3, i;

    if (n == 0)
        return 0;
    for (i = 0; i < 5; i++) {
        int b = byte + i;
        w = (w << 8) | (b < bytes && b >= 0 ? s->buffer[b] : 0);
    }
    return (uint32_t)((w >> (40 - (s->index & 7) - n)) & ((1ULL << n) - 1));
}

static inline unsigned get_bits(GetBitContext *s, int n)
{
    unsigned v = show_bits_long(s, n);
    s->index += n;
    return v;
}

#define get_bits_long get_bits

static inline unsigned get_bits1(GetBitContext *s)
{
    return get_bits(s, 1);
}

/* n: 1..32 */
static inline int get_sbits(GetBitContext *s, int n)
{
    uint32_t v = get_bits(s, n);
    if (n < 32 && (v & (1U << (n - 1))))
        v |= ~0U << n;
    return (int32_t)v;
}

static inline void skip_bits(GetBitContext *s, int n)
{
    s->index += n;
}

#define skip_bits_long skip_bits

static inline int get_bits_count(const GetBitContext *s)
{
    return s->index;
}

static inline int get_bits_left(const GetBitContext *s)
{
    return s->size_in_bits - s->index;
}

/* Two-level VLC tables. A primary entry with len < 0 links to a subtable at table + sym
   indexed by the next -len bits; the subtable entry's len is the rest of the code. */
typedef struct VLCElem {
    int16_t sym;
    int16_t len;
} VLCElem;

typedef struct VLC {
    int bits;
    VLCElem *table;
    int table_size;
    int table_allocated;
} VLC;

static inline int get_vlc2(GetBitContext *s, const VLCElem *table, int bits, int max_depth)
{
    const VLCElem *e = &table[show_bits_long(s, bits)];
    (void)max_depth;
    if (e->len < 0) {
        s->index += bits;
        e = &table[e->sym + (int)show_bits_long(s, -e->len)];
    }
    s->index += e->len;
    return e->sym;
}

#endif

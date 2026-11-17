/* MPEG-2 video decoder (ISO/IEC 13818-2), Main profile at Main level. Section numbers in the
   comments refer to that standard. The IDCT is the separable integer IDCT of the MPEG Software
   Simulation Group's reference decoder, which meets the IEEE 1180 accuracy rules. */
#include "mpeg2dec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NBUF       8
#define MAX_SLICES 1200     /* one per macroblock row is usual; DVD allows more */
#define PAD        16

enum { PIC_I = 1, PIC_P = 2, PIC_B = 3 };
enum { ST_TOP = 1, ST_BOTTOM = 2, ST_FRAME = 3 };
enum { MT_FIELD = 1, MT_FRAME = 2, MT_16X8 = 2, MT_DUAL = 3 };
enum { MB_QUANT = 1, MB_FWD = 2, MB_BWD = 4, MB_PATTERN = 8, MB_INTRA = 16 };

/* ---- VLC tables (Annex B) ---- */

typedef struct vlc_code { uint32_t code; uint8_t len; int16_t val; } vlc_code;
typedef struct vlc_entry { int16_t val; int8_t len; } vlc_entry;  /* len < 0: subtable of -len bits at val */
typedef struct vlc { vlc_entry *t; int bits; } vlc;

#define VLC_BITS 9
#define V_EOB 0x7FF
#define V_ESC 0x7FE
#define RL(r, l) ((int16_t)((r) | (l) << 5))

static const vlc_code mba_codes[] = {
    {0x1,1,1},{0x3,3,2},{0x2,3,3},{0x3,4,4},{0x2,4,5},{0x3,5,6},{0x2,5,7},{0x7,7,8},{0x6,7,9},
    {0xB,8,10},{0xA,8,11},{0x9,8,12},{0x8,8,13},{0x7,8,14},{0x6,8,15},{0x17,10,16},{0x16,10,17},
    {0x15,10,18},{0x14,10,19},{0x13,10,20},{0x12,10,21},{0x23,11,22},{0x22,11,23},{0x21,11,24},
    {0x20,11,25},{0x1F,11,26},{0x1E,11,27},{0x1D,11,28},{0x1C,11,29},{0x1B,11,30},{0x1A,11,31},
    {0x19,11,32},{0x18,11,33},{0x8,11,34 /* escape: +33 */},{0xF,11,0 /* MPEG-1 stuffing */},
};
static const vlc_code mbi_codes[] = { {1,1,MB_INTRA}, {1,2,MB_QUANT|MB_INTRA} };
static const vlc_code mbp_codes[] = {
    {1,1,MB_FWD|MB_PATTERN},{1,2,MB_PATTERN},{1,3,MB_FWD},{3,5,MB_INTRA},
    {2,5,MB_QUANT|MB_FWD|MB_PATTERN},{1,5,MB_QUANT|MB_PATTERN},{1,6,MB_QUANT|MB_INTRA},
};
static const vlc_code mbb_codes[] = {
    {2,2,MB_FWD|MB_BWD},{3,2,MB_FWD|MB_BWD|MB_PATTERN},{2,3,MB_BWD},{3,3,MB_BWD|MB_PATTERN},
    {2,4,MB_FWD},{3,4,MB_FWD|MB_PATTERN},{3,5,MB_INTRA},{2,5,MB_QUANT|MB_FWD|MB_BWD|MB_PATTERN},
    {3,6,MB_QUANT|MB_FWD|MB_PATTERN},{2,6,MB_QUANT|MB_BWD|MB_PATTERN},{1,6,MB_QUANT|MB_INTRA},
};
static const vlc_code cbp_codes[] = {
    {0x7,3,60},{0xD,4,4},{0xC,4,8},{0xB,4,16},{0xA,4,32},{0x13,5,12},{0x12,5,48},{0x11,5,20},
    {0x10,5,40},{0xF,5,28},{0xE,5,44},{0xD,5,52},{0xC,5,56},{0xB,5,1},{0xA,5,61},{0x9,5,2},
    {0x8,5,62},{0xF,6,24},{0xE,6,36},{0xD,6,3},{0xC,6,63},{0x17,7,5},{0x16,7,9},{0x15,7,17},
    {0x14,7,33},{0x13,7,6},{0x12,7,10},{0x11,7,18},{0x10,7,34},{0x1F,8,7},{0x1E,8,11},{0x1D,8,19},
    {0x1C,8,35},{0x1B,8,13},{0x1A,8,49},{0x19,8,21},{0x18,8,41},{0x17,8,14},{0x16,8,50},{0x15,8,22},
    {0x14,8,42},{0x13,8,15},{0x12,8,51},{0x11,8,23},{0x10,8,43},{0xF,8,25},{0xE,8,37},{0xD,8,26},
    {0xC,8,38},{0xB,8,29},{0xA,8,45},{0x9,8,53},{0x8,8,57},{0x7,8,30},{0x6,8,46},{0x5,8,54},
    {0x4,8,58},{0x7,9,31},{0x6,9,47},{0x5,9,55},{0x4,9,59},{0x3,9,27},{0x2,9,39},{0x1,9,0},
};
static const vlc_code mv_codes[] = {   /* motion_code magnitude; the sign bit follows */
    {1,1,0},{1,2,1},{1,3,2},{1,4,3},{3,6,4},{5,7,5},{4,7,6},{3,7,7},{0xB,9,8},{0xA,9,9},{9,9,10},
    {0x11,10,11},{0x10,10,12},{0xF,10,13},{0xE,10,14},{0xD,10,15},{0xC,10,16},
};
static const vlc_code dcl_codes[] = {
    {4,3,0},{0,2,1},{1,2,2},{5,3,3},{6,3,4},{0xE,4,5},{0x1E,5,6},{0x3E,6,7},{0x7E,7,8},
    {0xFE,8,9},{0x1FE,9,10},{0x1FF,9,11},
};
static const vlc_code dcc_codes[] = {
    {0,2,0},{1,2,1},{2,2,2},{6,3,3},{0xE,4,4},{0x1E,5,5},{0x3E,6,6},{0x7E,7,7},{0xFE,8,8},
    {0x1FE,9,9},{0x3FE,10,10},{0x3FF,10,11},
};

/* DCT coefficients, Table B.14, per run: the codes for level 1, 2, ... (sign bit not included). */
typedef struct rl_row { uint8_t run, n; struct { uint16_t code; uint8_t len; } c[40]; } rl_row;
static const rl_row b14[] = {
    {0,40,{{0x3,2},{0x4,4},{0x5,5},{0x6,7},{0x26,8},{0x21,8},{0xA,10},{0x1D,12},{0x18,12},{0x13,12},
           {0x10,12},{0x1A,13},{0x19,13},{0x18,13},{0x17,13},{0x1F,14},{0x1E,14},{0x1D,14},{0x1C,14},
           {0x1B,14},{0x1A,14},{0x19,14},{0x18,14},{0x17,14},{0x16,14},{0x15,14},{0x14,14},{0x13,14},
           {0x12,14},{0x11,14},{0x10,14},{0x18,15},{0x17,15},{0x16,15},{0x15,15},{0x14,15},{0x13,15},
           {0x12,15},{0x11,15},{0x10,15}}},
    {1,18,{{0x3,3},{0x6,6},{0x25,8},{0xC,10},{0x1B,12},{0x16,13},{0x15,13},{0x1F,15},{0x1E,15},
           {0x1D,15},{0x1C,15},{0x1B,15},{0x1A,15},{0x19,15},{0x13,16},{0x12,16},{0x11,16},{0x10,16}}},
    {2,5,{{0x5,4},{0x4,7},{0xB,10},{0x14,12},{0x14,13}}},
    {3,4,{{0x7,5},{0x24,8},{0x1C,12},{0x13,13}}},
    {4,3,{{0x6,5},{0xF,10},{0x12,12}}},
    {5,3,{{0x7,6},{0x9,10},{0x12,13}}},
    {6,3,{{0x5,6},{0x1E,12},{0x14,16}}},
    {7,2,{{0x4,6},{0x15,12}}},
    {8,2,{{0x7,7},{0x11,12}}},
    {9,2,{{0x5,7},{0x11,13}}},
    {10,2,{{0x27,8},{0x10,13}}},
    {11,2,{{0x23,8},{0x1A,16}}},
    {12,2,{{0x22,8},{0x19,16}}},
    {13,2,{{0x20,8},{0x18,16}}},
    {14,2,{{0xE,10},{0x17,16}}},
    {15,2,{{0xD,10},{0x16,16}}},
    {16,2,{{0x8,10},{0x15,16}}},
    {17,1,{{0x1F,12}}},{18,1,{{0x1A,12}}},{19,1,{{0x19,12}}},{20,1,{{0x17,12}}},{21,1,{{0x16,12}}},
    {22,1,{{0x1F,13}}},{23,1,{{0x1E,13}}},{24,1,{{0x1D,13}}},{25,1,{{0x1C,13}}},{26,1,{{0x1B,13}}},
    {27,1,{{0x1F,16}}},{28,1,{{0x1E,16}}},{29,1,{{0x1D,16}}},{30,1,{{0x1C,16}}},{31,1,{{0x1B,16}}},
};
/* Table B.15 differs from B.14 only in these codes. */
static const struct { uint8_t run, level; uint16_t code; uint8_t len; } b15_diff[] = {
    {0,1,0x2,2},{0,2,0x6,3},{0,3,0x7,4},{0,4,0x1C,5},{0,5,0x1D,5},{0,6,0x5,6},{0,7,0x4,6},
    {0,8,0x7B,7},{0,9,0x7C,7},{0,10,0x23,8},{0,11,0x22,8},{0,12,0xFA,8},{0,13,0xFB,8},
    {0,14,0xFE,8},{0,15,0xFF,8},{1,1,0x2,3},{1,2,0x6,5},{1,3,0x79,7},{1,4,0x27,8},{1,5,0x20,8},
    {2,1,0x5,5},{2,2,0x7,7},{2,3,0xFC,8},{2,4,0xC,10},{3,1,0x7,5},{3,2,0x26,8},{4,1,0x6,6},
    {4,2,0xFD,8},{5,1,0x7,6},{5,2,0x4,9},{6,1,0x6,7},{7,1,0x4,7},{8,1,0x5,7},{9,1,0x78,7},
    {10,1,0x7A,7},{11,1,0x21,8},{12,1,0x25,8},{13,1,0x24,8},{14,1,0x5,9},{15,1,0x7,9},{16,1,0xD,10},
};

static vlc vlc_mba, vlc_mbi, vlc_mbp, vlc_mbb, vlc_cbp, vlc_mv, vlc_dcl, vlc_dcc, vlc_b14, vlc_b15;

static int vlc_build(vlc *v, const vlc_code *c, int n)
{
    int size = 1 << VLC_BITS;
    vlc_entry *t;

    /* First pass: the size of each subtable. */
    int sub_bits[1 << VLC_BITS];
    memset(sub_bits, 0, sizeof sub_bits);
    for (int i = 0; i < n; i++)
        if (c[i].len > VLC_BITS) {
            int p = (int)(c[i].code >> (c[i].len - VLC_BITS));
            if (c[i].len - VLC_BITS > sub_bits[p])
                sub_bits[p] = c[i].len - VLC_BITS;
        }
    int total = size;
    for (int p = 0; p < size; p++)
        if (sub_bits[p])
            total += 1 << sub_bits[p];
    t = calloc((size_t)total, sizeof *t);
    if (!t)
        return -1;
    for (int i = 0; i < total; i++)
        t[i].val = -1;
    int next = size;
    for (int p = 0; p < size; p++)
        if (sub_bits[p]) {
            t[p].val = (int16_t)next;
            t[p].len = (int8_t)-sub_bits[p];
            next += 1 << sub_bits[p];
        }
    for (int i = 0; i < n; i++) {
        int len = c[i].len;
        if (len <= VLC_BITS) {
            int base = (int)(c[i].code << (VLC_BITS - len));
            for (int k = 0; k < 1 << (VLC_BITS - len); k++) {
                if (t[base + k].len < 0)
                    continue;   /* a longer code shares this prefix: never happens in a prefix code */
                t[base + k].val = c[i].val;
                t[base + k].len = (int8_t)len;
            }
        } else {
            int p = (int)(c[i].code >> (len - VLC_BITS));
            int sb = -t[p].len, rest = len - VLC_BITS;
            int base = t[p].val + (int)((c[i].code & ((1u << rest) - 1)) << (sb - rest));
            for (int k = 0; k < 1 << (sb - rest); k++) {
                t[base + k].val = c[i].val;
                t[base + k].len = (int8_t)len;
            }
        }
    }
    v->t = t;
    v->bits = VLC_BITS;
    return 0;
}

static int build_dct(vlc *v, int table_one)
{
    vlc_code c[120];
    int n = 0;

    for (size_t r = 0; r < sizeof b14 / sizeof b14[0]; r++)
        for (int l = 0; l < b14[r].n; l++) {
            vlc_code e = { b14[r].c[l].code, b14[r].c[l].len, RL(b14[r].run, l + 1) };
            if (table_one)
                for (size_t k = 0; k < sizeof b15_diff / sizeof b15_diff[0]; k++)
                    if (b15_diff[k].run == b14[r].run && b15_diff[k].level == l + 1) {
                        e.code = b15_diff[k].code;
                        e.len = b15_diff[k].len;
                    }
            c[n++] = e;
        }
    c[n++] = (vlc_code){ table_one ? 0x6u : 0x2u, table_one ? 4 : 2, V_EOB };
    c[n++] = (vlc_code){ 0x1, 6, V_ESC };
    return vlc_build(v, c, n);
}

static int tables_ready;

/* crop_tab[v + 512] clamps v to 0..255, for v in -512..767 */
static uint8_t crop_tab[1280];
#define CROP(v) crop_tab[(v) + 512]

static int tables_init(void)
{
#define B(v, t) vlc_build(&v, t, (int)(sizeof t / sizeof t[0]))
    if (tables_ready)
        return 0;
    if (B(vlc_mba, mba_codes) || B(vlc_mbi, mbi_codes) || B(vlc_mbp, mbp_codes) || B(vlc_mbb, mbb_codes) ||
        B(vlc_cbp, cbp_codes) || B(vlc_mv, mv_codes) || B(vlc_dcl, dcl_codes) || B(vlc_dcc, dcc_codes) ||
        build_dct(&vlc_b14, 0) || build_dct(&vlc_b15, 1))
        return -1;
#undef B
    for (int i = 0; i < 1280; i++)
        crop_tab[i] = (uint8_t)(i < 512 ? 0 : i > 767 ? 255 : i - 512);
    tables_ready = 1;
    return 0;
}

/* ---- bit reader ---- */

typedef struct br { const uint8_t *buf; uint32_t pos, end; } br;   /* bit positions */

static inline uint32_t br_show(const br *b, int n)    /* n <= 25 */
{
    const uint8_t *q = b->buf + (b->pos >> 3);
    uint32_t v = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
    return (v << (b->pos & 7)) >> (32 - n);
}
static inline void br_skip(br *b, int n) { b->pos += (uint32_t)n; }
static inline uint32_t br_get(br *b, int n) { uint32_t v = br_show(b, n); b->pos += (uint32_t)n; return v; }
static inline int br_over(const br *b) { return b->pos > b->end; }

static inline int vlc_get(br *b, const vlc *v)
{
    vlc_entry e = v->t[br_show(b, v->bits)];
    if (e.len < 0) {
        int sb = -e.len;
        e = v->t[e.val + (int)(br_show(b, v->bits + sb) & ((1u << sb) - 1))];
    }
    if (e.len <= 0)
        return -1;
    br_skip(b, e.len);
    return e.val;
}

/* ---- scan orders, matrices, IDCT ---- */

static const uint8_t zigzag[64] = {
    0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63,
};
static const uint8_t altscan[64] = {
    0,8,16,24,1,9,2,10,17,25,32,40,48,56,57,49,41,33,26,18,3,11,4,12,19,27,34,42,50,58,35,43,
    51,59,20,28,5,13,6,14,21,29,36,44,52,60,37,45,53,61,22,30,7,15,23,31,38,46,54,62,39,47,55,63,
};
static const uint8_t default_intra[64] = {   /* natural order */
    8,16,19,22,26,27,29,34, 16,16,22,24,27,29,34,37, 19,22,26,27,29,34,34,38, 22,22,26,27,29,34,37,40,
    22,26,27,29,32,35,40,48, 26,27,29,32,35,40,48,58, 26,27,29,34,38,46,56,69, 27,29,35,38,46,56,69,83,
};
static const uint8_t nonlinear_q[32] = {
    0,1,2,3,4,5,6,7,8,10,12,14,16,18,20,22,24,28,32,36,40,44,48,52,56,64,72,80,88,96,104,112,
};

#define W1 2841
#define W2 2676
#define W3 2408
#define W5 1609
#define W6 1108
#define W7 565

static inline int clip_idct(int v) { v = v < -256 ? -256 : v; return v > 255 ? 255 : v; }

static void idct_row(int16_t *b)
{
    int x0, x1 = b[4] << 11, x2 = b[6], x3 = b[2], x4 = b[1], x5 = b[7], x6 = b[5], x7 = b[3], x8;
    if (!(x1 | x2 | x3 | x4 | x5 | x6 | x7)) {
        int16_t v = (int16_t)(b[0] * 8);
        b[0] = b[1] = b[2] = b[3] = b[4] = b[5] = b[6] = b[7] = v;
        return;
    }
    x0 = (b[0] << 11) + 128;
    x8 = W7 * (x4 + x5);
    x4 = x8 + (W1 - W7) * x4;
    x5 = x8 - (W1 + W7) * x5;
    x8 = W3 * (x6 + x7);
    x6 = x8 - (W3 - W5) * x6;
    x7 = x8 - (W3 + W5) * x7;
    x8 = x0 + x1;
    x0 -= x1;
    x1 = W6 * (x3 + x2);
    x2 = x1 - (W2 + W6) * x2;
    x3 = x1 + (W2 - W6) * x3;
    x1 = x4 + x6;
    x4 -= x6;
    x6 = x5 + x7;
    x5 -= x7;
    x7 = x8 + x3;
    x8 -= x3;
    x3 = x0 + x2;
    x0 -= x2;
    x2 = (181 * (x4 + x5) + 128) >> 8;
    x4 = (181 * (x4 - x5) + 128) >> 8;
    b[0] = (int16_t)((x7 + x1) >> 8);
    b[1] = (int16_t)((x3 + x2) >> 8);
    b[2] = (int16_t)((x0 + x4) >> 8);
    b[3] = (int16_t)((x8 + x6) >> 8);
    b[4] = (int16_t)((x8 - x6) >> 8);
    b[5] = (int16_t)((x0 - x4) >> 8);
    b[6] = (int16_t)((x3 - x2) >> 8);
    b[7] = (int16_t)((x7 - x1) >> 8);
}

/* The column pass for all 8 columns at once: no early exits, so the loop vectorises. */
static void idct_cols(int16_t *restrict b)
{
    for (int i = 0; i < 8; i++) {
        int x0, x1 = b[32 + i] * 256, x2 = b[48 + i], x3 = b[16 + i], x4 = b[8 + i], x5 = b[56 + i];
        int x6 = b[40 + i], x7 = b[24 + i], x8;
        x0 = b[i] * 256 + 8192;
        x8 = W7 * (x4 + x5) + 4;
        x4 = (x8 + (W1 - W7) * x4) >> 3;
        x5 = (x8 - (W1 + W7) * x5) >> 3;
        x8 = W3 * (x6 + x7) + 4;
        x6 = (x8 - (W3 - W5) * x6) >> 3;
        x7 = (x8 - (W3 + W5) * x7) >> 3;
        x8 = x0 + x1;
        x0 -= x1;
        x1 = W6 * (x3 + x2) + 4;
        x2 = (x1 - (W2 + W6) * x2) >> 3;
        x3 = (x1 + (W2 - W6) * x3) >> 3;
        x1 = x4 + x6;
        x4 -= x6;
        x6 = x5 + x7;
        x5 -= x7;
        x7 = x8 + x3;
        x8 -= x3;
        x3 = x0 + x2;
        x0 -= x2;
        x2 = (181 * (x4 + x5) + 128) >> 8;
        x4 = (181 * (x4 - x5) + 128) >> 8;
        b[i]      = (int16_t)clip_idct((x7 + x1) >> 14);
        b[8 + i]  = (int16_t)clip_idct((x3 + x2) >> 14);
        b[16 + i] = (int16_t)clip_idct((x0 + x4) >> 14);
        b[24 + i] = (int16_t)clip_idct((x8 + x6) >> 14);
        b[32 + i] = (int16_t)clip_idct((x8 - x6) >> 14);
        b[40 + i] = (int16_t)clip_idct((x0 - x4) >> 14);
        b[48 + i] = (int16_t)clip_idct((x3 - x2) >> 14);
        b[56 + i] = (int16_t)clip_idct((x7 - x1) >> 14);
    }
}

/* rows: bit r set when row r has a nonzero coefficient. A block with only the DC coefficient
   gives the same value everywhere, the value the full transform computes for it. */
static void idct(int16_t *b, unsigned rows, int dc_only)
{
    if (dc_only) {
        int16_t v = (int16_t)clip_idct((b[0] + 4) >> 3);
        for (int i = 0; i < 64; i++)
            b[i] = v;
        return;
    }
    for (int i = 0; i < 8; i++)
        if (rows & (1u << i))
            idct_row(b + 8 * i);
    if (rows == 1) {             /* only row 0: every column holds just its top value */
        for (int i = 0; i < 8; i++) {
            int16_t v = (int16_t)clip_idct((b[i] + 32) >> 6);
            for (int j = 8; j < 64; j += 8)
                b[i + j] = v;
            b[i] = v;
        }
        return;
    }
    idct_cols(b);
}


static void put_block(uint8_t *restrict dst, int stride, const int16_t *restrict b)
{
    for (int y = 0; y < 8; y++, dst += stride, b += 8)
        for (int x = 0; x < 8; x++)
            dst[x] = CROP(b[x]);
}

static void add_block(uint8_t *restrict dst, int stride, const int16_t *restrict b)
{
    for (int y = 0; y < 8; y++, dst += stride, b += 8)
        for (int x = 0; x < 8; x++)
            dst[x] = CROP(dst[x] + b[x]);
}

/* ---- decoder state ---- */

typedef struct fbuf {
    uint8_t *mem, *plane[3];
    uint64_t pts;
    int type, tff, rff, progressive, queued;
} fbuf;

typedef struct picture {
    int type, structure;
    int f_code[2][2];
    int intra_dc_precision, top_field_first, frame_pred_frame_dct, concealment, q_scale_type;
    int intra_vlc_format, alternate_scan, repeat_first_field, progressive_frame;
    int second_field;          /* the second field of a field pair */
    uint64_t pts;
} picture;

typedef struct slice_pos { uint32_t start, end; int vpos; } slice_pos;

struct mpeg2dec {
    /* sequence */
    int width, height, mb_w, mb_h, stride, cstride, aspect, frame_rate_code, have_seq, progressive_seq;
    uint8_t intra_q[64], inter_q[64];    /* natural order */
    fbuf buf[NBUF];
    int ref[2];                          /* older, newer; -1 when absent */
    int cur;                             /* frame being decoded, -1 when none */
    int cur_fields;                      /* fields of cur decoded so far (field pictures) */
    int cur_first_structure;
    int out_queue[NBUF], out_n;
    int broken;                          /* no forward reference yet: skip B pictures */
    /* stream */
    uint8_t *data;
    uint32_t len, cap, scan;             /* scan: where the start code search resumes */
    uint64_t base;                       /* stream offset of data[0] */
    struct { uint64_t start, end, pts; } pts_q[32];
    int pts_n;
    int unit;                            /* offset of the current start code, -1 before the first */
    int pic_open;                        /* a picture header was read, its slices follow */
    picture pic;
    slice_pos slices[MAX_SLICES];
    int nslices;
    char err[96];
    mpeg2dec_exec exec;
    void *exec_user;
    int jobs;
    int job_err[16];
};

typedef struct sctx {
    mpeg2dec *d;
    const picture *p;
    br b;
    int qscale, dc_pred[3], pmv[2][2][2];
    int mb_x, mb_y;
    int last_mb_type;                    /* for skipped macroblocks in B pictures */
    int16_t blk[64];
    uint8_t *dst[3];                     /* current picture planes (field picture: field base) */
    int dstride[3];                      /* line step in the current picture */
} sctx;

static void set_err(mpeg2dec *d, const char *msg)
{
    snprintf(d->err, sizeof d->err, "%s", msg);
}

/* ---- motion compensation ---- */

#define MC_ROWS(EXPR, AVG)                                                     \
    for (int j = 0; j < h; j++, d += ds, s += ss)                              \
        for (int i = 0; i < w; i++) {                                          \
            int v = EXPR;                                                      \
            d[i] = (uint8_t)(AVG ? (d[i] + v + 1) >> 1 : v);                   \
        }

/* One case per half-sample position and averaging, so each loop can be vectorised. */
static inline void mc_w(uint8_t *restrict d, int ds, const uint8_t *restrict s, int ss, int w, int h, int k)
{
    switch (k) {
    case 0: for (int j = 0; j < h; j++, d += ds, s += ss) memcpy(d, s, (size_t)w); break;
    case 1: MC_ROWS((s[i] + s[i + 1] + 1) >> 1, 0) break;
    case 2: MC_ROWS((s[i] + s[i + ss] + 1) >> 1, 0) break;
    case 3: MC_ROWS((s[i] + s[i + 1] + s[i + ss] + s[i + ss + 1] + 2) >> 2, 0) break;
    case 4: MC_ROWS(s[i], 1) break;
    case 5: MC_ROWS((s[i] + s[i + 1] + 1) >> 1, 1) break;
    case 6: MC_ROWS((s[i] + s[i + ss] + 1) >> 1, 1) break;
    default: MC_ROWS((s[i] + s[i + 1] + s[i + ss] + s[i + ss + 1] + 2) >> 2, 1) break;
    }
}

/* Predicts a w x h block at (x, y) of a plane w_p x h_p (lines step sstride) displaced by a
   half-sample vector, into dst; avg averages with what dst holds (7.6.7). */
static void mc(uint8_t *dst, int dstride, const uint8_t *src, int sstride, int w_p, int h_p,
               int x, int y, int w, int h, int mvx, int mvy, int avg)
{
    int ix = x + (mvx >> 1), iy = y + (mvy >> 1), hx = mvx & 1, hy = mvy & 1;

    if (ix < 0) ix = 0;
    if (iy < 0) iy = 0;
    if (ix > w_p - w - hx) ix = w_p - w - hx;
    if (iy > h_p - h - hy) iy = h_p - h - hy;
    src += iy * sstride + ix;
    int k = hx | hy << 1 | avg << 2;
    if (w == 16)
        mc_w(dst, dstride, src, sstride, 16, h, k);
    else
        mc_w(dst, dstride, src, sstride, 8, h, k);
}

/* Predicts one macroblock part from a reference field or frame.
   ref: frame buffer; field: -1 frame, 0 top, 1 bottom. dfield: the destination lines, -1 all
   of cur (frame), else the field parity inside a frame picture; in field pictures sc->dst
   already points at the field. y0, h: luma lines of the part in the reference's line units. */
static void predict(sctx *sc, const fbuf *ref, int field, int dfield, int y0, int h, int mvx, int mvy, int avg)
{
    mpeg2dec *d = sc->d;
    int x0 = sc->mb_x * 16;
    for (int c = 0; c < 3; c++) {
        int sstride = c ? d->cstride : d->stride;
        const uint8_t *src = ref->plane[c];
        int ph = c ? d->mb_h * 8 : d->mb_h * 16, pw = c ? d->mb_w * 8 : d->mb_w * 16;
        int mx = c ? mvx / 2 : mvx, my = c ? mvy / 2 : mvy;
        int bx = c ? x0 / 2 : x0, by = c ? y0 / 2 : y0, bw = c ? 8 : 16, bh = c ? h / 2 : h;
        uint8_t *dst;
        int dstride;

        if (field >= 0) {
            src += field * sstride;
            sstride *= 2;
            ph /= 2;
        }
        if (dfield >= 0) {      /* field prediction inside a frame picture: by counts field lines */
            dstride = sc->dstride[c] * 2;
            dst = sc->dst[c] + dfield * sc->dstride[c] + by * dstride + bx;
        } else {
            dstride = sc->dstride[c];
            dst = sc->dst[c] + by * dstride + bx;
        }
        mc(dst, dstride, src, sstride, pw, ph, bx, by, bw, bh, mx, my, avg);
    }
}

/* ---- macroblock decoding ---- */

static int read_mv(sctx *sc, int r, int s, int field_in_frame, int dual, int vec[2], int dmv[2])
{
    br *b = &sc->b;
    for (int t = 0; t < 2; t++) {
        int fcode = sc->p->f_code[s][t], rsize = fcode - 1, f = 1 << rsize;
        int code = vlc_get(b, &vlc_mv), delta;

        if (code < 0 || fcode < 1 || fcode > 9)
            return -1;
        if (code && br_get(b, 1))
            code = -code;
        if (f == 1 || code == 0) {
            delta = code;
        } else {
            int resid = (int)br_get(b, rsize);
            delta = ((code < 0 ? -code : code) - 1) * f + resid + 1;
            if (code < 0)
                delta = -delta;
        }
        if (dual) {
            int dv = br_get(b, 1) ? (br_get(b, 1) ? -1 : 1) : 0;
            dmv[t] = dv;
        }
        int pred = sc->pmv[r][s][t];
        if (t == 1 && field_in_frame)
            pred >>= 1;
        int v = pred + delta, low = -16 * f, high = 16 * f - 1, range = 32 * f;
        if (v < low)
            v += range;
        else if (v > high)
            v -= range;
        vec[t] = v;
        sc->pmv[r][s][t] = t == 1 && field_in_frame ? v * 2 : v;
    }
    return 0;
}

/* Reads one block's coefficients, dequantises them (7.4) and runs the IDCT into sc->blk. */
static int read_block(sctx *sc, int i_blk, int intra)
{
    const picture *p = sc->p;
    br *b = &sc->b;
    int16_t *blk = sc->blk;
    const uint8_t *scan = p->alternate_scan ? altscan : zigzag;
    const uint8_t *w = intra ? sc->d->intra_q : sc->d->inter_q;
    const vlc *tab = intra && p->intra_vlc_format ? &vlc_b15 : &vlc_b14;
    int q = sc->qscale, sum, i, other = 0;   /* other: a coefficient besides the DC */
    unsigned rows = 0;

    memset(blk, 0, sizeof sc->blk);
    if (intra) {
        int c = i_blk < 4 ? 0 : i_blk - 3;
        int size = vlc_get(b, c ? &vlc_dcc : &vlc_dcl), diff = 0;
        if (size < 0)
            return -1;
        if (size) {
            diff = (int)br_get(b, size);
            if (diff < 1 << (size - 1))
                diff -= (1 << size) - 1;
        }
        sc->dc_pred[c] += diff;
        blk[0] = (int16_t)(sc->dc_pred[c] << (3 - p->intra_dc_precision));
        sum = blk[0];
        rows = 1;
        i = 1;
    } else {
        sum = 0;
        i = 0;
        if (br_show(b, 1)) {     /* first coefficient: "1s" is run 0, level 1 */
            int level = br_get(b, 2) & 1 ? -1 : 1;
            int v = ((2 * level + (level > 0 ? 1 : -1)) * w[scan[0]] * q) / 32;
            blk[scan[0]] = (int16_t)v;
            sum += v;
            rows = 1u << (scan[0] >> 3);
            other = scan[0] != 0;
            i = 1;
        }
    }
    for (;;) {
        int v = vlc_get(b, tab), run, level;
        if (v < 0 || br_over(b))
            return -1;
        if (v == V_EOB)
            break;
        if (v == V_ESC) {
            run = (int)br_get(b, 6);
            level = (int)br_get(b, 12);
            if (level >= 2048)
                level -= 4096;
            if (level == 0 || level == -2048)
                return -1;
        } else {
            run = v & 31;
            level = v >> 5;
            if (br_get(b, 1))
                level = -level;
        }
        i += run;
        if (i > 63)
            return -1;
        int pos = scan[i++];
        int val = intra ? (level * q * w[pos]) / 16
                        : ((2 * level + (level > 0 ? 1 : -1)) * w[pos] * q) / 32;
        if (val > 2047) val = 2047;
        if (val < -2048) val = -2048;
        blk[pos] = (int16_t)val;
        sum += val;
        rows |= 1u << (pos >> 3);
        other |= pos != 0;
    }
    if (!(sum & 1)) {            /* mismatch control (7.4.4) */
        blk[63] ^= 1;
        rows |= 0x80;
        other = 1;
    }
    idct(blk, rows, !other);
    return 0;
}

static fbuf *field_ref(sctx *sc, int fwd, int parity)
{
    mpeg2dec *d = sc->d;
    const picture *p = sc->p;
    if (p->type == PIC_P) {
        /* The second field of a P field pair can predict from the first field of its frame. */
        int cur_parity = p->structure == ST_BOTTOM;
        if (p->second_field && parity != cur_parity)
            return &d->buf[d->cur];
        return d->ref[1] >= 0 ? &d->buf[d->ref[1]] : NULL;
    }
    int r = fwd ? d->ref[0] : d->ref[1];
    return r >= 0 ? &d->buf[r] : NULL;
}

static fbuf *frame_ref(sctx *sc, int fwd)
{
    mpeg2dec *d = sc->d;
    int r = sc->p->type == PIC_P ? d->ref[1] : fwd ? d->ref[0] : d->ref[1];
    return r >= 0 ? &d->buf[r] : NULL;
}

typedef struct mbmv {
    int type, motion_type;
    int vec[2][2][2];        /* [vector][direction][x/y] */
    int sel[2][2];           /* field select */
    int dmv[2];
} mbmv;

static void form_prediction(sctx *sc, const mbmv *m)
{
    const picture *p = sc->p;
    int frame = p->structure == ST_FRAME;
    int cur_parity = p->structure == ST_BOTTOM;
    int avg = 0;

    for (int s = 0; s < 2; s++) {
        if (!(m->type & (s ? MB_BWD : MB_FWD)))
            continue;
        int fwd = s == 0;
        if (frame) {
            if (m->motion_type == MT_FRAME) {
                fbuf *r = frame_ref(sc, fwd);
                if (r)
                    predict(sc, r, -1, -1, sc->mb_y * 16, 16, m->vec[0][s][0], m->vec[0][s][1], avg);
            } else if (m->motion_type == MT_FIELD) {
                fbuf *r = frame_ref(sc, fwd);
                if (r)
                    for (int k = 0; k < 2; k++)
                        predict(sc, r, m->sel[k][s], k, sc->mb_y * 8, 8, m->vec[k][s][0], m->vec[k][s][1], avg);
            } else {             /* dual prime in a frame picture (7.6.3.6) */
                fbuf *r = frame_ref(sc, 1);
                int mx = m->vec[0][0][0], my = m->vec[0][0][1];
                if (!r)
                    continue;
                for (int k = 0; k < 2; k++) {
                    /* m = 1 for the field nearer in time, 3 for the further one */
                    int near = (k == 0) == (p->top_field_first != 0);
                    int mm = near ? 1 : 3, e = k == 0 ? -1 : 1;
                    int ox = ((mx * mm + (mx > 0)) >> 1) + m->dmv[0];
                    int oy = ((my * mm + (my > 0)) >> 1) + m->dmv[1] + e;
                    predict(sc, r, k, k, sc->mb_y * 8, 8, mx, my, 0);
                    predict(sc, r, 1 - k, k, sc->mb_y * 8, 8, ox, oy, 1);
                }
            }
        } else {
            if (m->motion_type == MT_FIELD) {
                fbuf *r = field_ref(sc, fwd, m->sel[0][s]);
                if (r)
                    predict(sc, r, m->sel[0][s], -1, sc->mb_y * 16, 16, m->vec[0][s][0], m->vec[0][s][1], avg);
            } else if (m->motion_type == MT_16X8) {
                for (int k = 0; k < 2; k++) {
                    fbuf *r = field_ref(sc, fwd, m->sel[k][s]);
                    if (r)
                        predict(sc, r, m->sel[k][s], -1, sc->mb_y * 16 + 8 * k, 8, m->vec[k][s][0], m->vec[k][s][1], avg);
                }
            } else {             /* dual prime in a field picture */
                int mx = m->vec[0][0][0], my = m->vec[0][0][1];
                int ox = ((mx + (mx > 0)) >> 1) + m->dmv[0];
                int oy = ((my + (my > 0)) >> 1) + m->dmv[1] + (cur_parity ? 1 : -1);
                fbuf *same = field_ref(sc, 1, cur_parity), *opp = field_ref(sc, 1, !cur_parity);
                if (same)
                    predict(sc, same, cur_parity, -1, sc->mb_y * 16, 16, mx, my, 0);
                if (opp)
                    predict(sc, opp, !cur_parity, -1, sc->mb_y * 16, 16, ox, oy, same != NULL);
            }
        }
        avg = 1;
    }
}

static void reset_pmv(sctx *sc) { memset(sc->pmv, 0, sizeof sc->pmv); }
static void reset_dc(sctx *sc)
{
    sc->dc_pred[0] = sc->dc_pred[1] = sc->dc_pred[2] = 1 << (7 + sc->p->intra_dc_precision);
}

/* A macroblock with no data (7.6.6). */
static void skipped_mb(sctx *sc)
{
    const picture *p = sc->p;
    mbmv m;

    memset(&m, 0, sizeof m);
    reset_dc(sc);
    if (p->type == PIC_P) {
        reset_pmv(sc);
        m.type = MB_FWD;
    } else {
        m.type = sc->last_mb_type & (MB_FWD | MB_BWD);
        if (!m.type)
            m.type = MB_FWD;
        for (int s = 0; s < 2; s++) {
            m.vec[0][s][0] = sc->pmv[0][s][0];
            m.vec[0][s][1] = sc->pmv[0][s][1];
        }
    }
    m.motion_type = p->structure == ST_FRAME ? MT_FRAME : MT_FIELD;
    m.sel[0][0] = m.sel[0][1] = p->structure == ST_BOTTOM;
    form_prediction(sc, &m);
}

static int decode_mb(sctx *sc)
{
    const picture *p = sc->p;
    br *b = &sc->b;
    const vlc *mbt = p->type == PIC_I ? &vlc_mbi : p->type == PIC_P ? &vlc_mbp : &vlc_mbb;
    int frame = p->structure == ST_FRAME;
    int dct_field = 0, cbp;
    mbmv m;

    memset(&m, 0, sizeof m);
    m.type = vlc_get(b, mbt);
    if (m.type < 0)
        return -1;
    int intra = m.type & MB_INTRA;
    if (m.type & (MB_FWD | MB_BWD)) {
        if (frame)
            m.motion_type = p->frame_pred_frame_dct ? MT_FRAME : (int)br_get(b, 2);
        else
            m.motion_type = (int)br_get(b, 2);
        if (m.motion_type == 0)
            return -1;
    } else if (intra && p->concealment) {
        m.motion_type = frame ? MT_FRAME : MT_FIELD;
    }
    if (frame && !p->frame_pred_frame_dct && (intra || (m.type & MB_PATTERN)))
        dct_field = (int)br_get(b, 1);
    if (m.type & MB_QUANT) {
        int code = (int)br_get(b, 5);
        sc->qscale = p->q_scale_type ? nonlinear_q[code] : code * 2;
    }

    /* motion vectors (6.2.5.2) */
    for (int s = 0; s < 2; s++) {
        int has = s == 0 ? (m.type & MB_FWD) || (intra && p->concealment) : (m.type & MB_BWD);
        if (!has)
            continue;
        int mt = m.motion_type, dual = mt == MT_DUAL;
        int field_fmt = frame ? mt != MT_FRAME : 1;    /* mv_format "field"; dual prime is field format */
        int count = frame ? (mt == MT_FIELD ? 2 : 1) : (mt == MT_16X8 ? 2 : 1);
        for (int r = 0; r < count; r++) {
            if (field_fmt && !dual)
                m.sel[r][s] = (int)br_get(b, 1);
            if (read_mv(sc, r, s, frame && field_fmt, dual, m.vec[r][s], m.dmv) < 0)
                return -1;
        }
        if (count == 1) {
            sc->pmv[1][s][0] = sc->pmv[0][s][0];
            sc->pmv[1][s][1] = sc->pmv[0][s][1];
        }
    }
    if (intra && p->concealment)
        br_skip(b, 1);           /* marker bit */

    if (m.type & MB_PATTERN) {
        cbp = vlc_get(b, &vlc_cbp);
        if (cbp < 0)
            return -1;
    } else {
        cbp = intra ? 63 : 0;
    }

    if (intra) {
        if (!p->concealment)
            reset_pmv(sc);
    } else {
        reset_dc(sc);
        if (p->type == PIC_P && !(m.type & MB_FWD)) {
            reset_pmv(sc);       /* "No MC": zero vector, frame or same-parity field */
            m.type |= MB_FWD;
            m.motion_type = frame ? MT_FRAME : MT_FIELD;
            m.sel[0][0] = p->structure == ST_BOTTOM;
        }
        form_prediction(sc, &m);
    }
    sc->last_mb_type = m.type;

    /* residual */
    for (int i = 0; i < 6; i++) {
        if (!(cbp & (1 << (5 - i))))
            continue;
        if (read_block(sc, i, intra) < 0)
            return -1;
        uint8_t *dst;
        int stride;
        if (i < 4) {
            stride = sc->dstride[0];
            dst = sc->dst[0] + sc->mb_y * 16 * stride + sc->mb_x * 16 + (i & 1) * 8;
            if (dct_field) {
                dst += (i >> 1) * stride;
                stride *= 2;
            } else {
                dst += (i >> 1) * 8 * stride;
            }
        } else {
            stride = sc->dstride[i - 3];
            dst = sc->dst[i - 3] + sc->mb_y * 8 * stride + sc->mb_x * 8;
        }
        if (intra)
            put_block(dst, stride, sc->blk);
        else
            add_block(dst, stride, sc->blk);
    }
    return 0;
}

static int decode_slice(mpeg2dec *d, const slice_pos *sp)
{
    const picture *p = &d->pic;
    int mb_h = p->structure == ST_FRAME ? d->mb_h : d->mb_h / 2;
    sctx sc;

    memset(&sc, 0, sizeof sc);
    sc.d = d;
    sc.p = p;
    sc.b.buf = d->data;
    sc.b.pos = (sp->start + 4) * 8;
    sc.b.end = sp->end * 8;
    sc.mb_y = sp->vpos - 1;
    if (sc.mb_y >= mb_h)
        return -1;
    for (int c = 0; c < 3; c++) {
        int stride = c ? d->cstride : d->stride;
        sc.dst[c] = d->buf[d->cur].plane[c];
        sc.dstride[c] = stride;
        if (p->structure != ST_FRAME) {
            sc.dst[c] += (p->structure == ST_BOTTOM) * stride;
            sc.dstride[c] = stride * 2;
        }
    }
    int code = (int)br_get(&sc.b, 5);
    sc.qscale = p->q_scale_type ? nonlinear_q[code] : code * 2;
    while (br_get(&sc.b, 1))
        br_skip(&sc.b, 8);
    reset_dc(&sc);
    reset_pmv(&sc);

    sc.mb_x = -1;
    for (;;) {
        int inc = 0, v;
        for (;;) {                    /* macroblock_address_increment, with escapes */
            v = vlc_get(&sc.b, &vlc_mba);
            if (v < 0 || br_over(&sc.b))
                return -1;
            if (v == 34)
                inc += 33;
            else if (v != 0)          /* 0: MPEG-1 stuffing */
                break;
        }
        inc += v;
        if (sc.mb_x < 0) {
            sc.mb_x = inc - 1;
        } else {
            for (int k = 1; k < inc; k++) {
                if (++sc.mb_x >= d->mb_w)
                    return -1;
                skipped_mb(&sc);
            }
            sc.mb_x++;
        }
        if (sc.mb_x >= d->mb_w)
            return -1;
        if (decode_mb(&sc) < 0)
            return -1;
        if (br_over(&sc.b))
            return -1;
        /* The slice ends where 23 zero bits start (the next start code). */
        if (sc.b.pos >= sc.b.end || br_show(&sc.b, 23) == 0)
            break;
    }
    return 0;
}

/* ---- pictures and frames ---- */

static int alloc_frames(mpeg2dec *d)
{
    size_t ysize = (size_t)d->stride * (size_t)(d->mb_h * 16), csize = (size_t)d->cstride * (size_t)(d->mb_h * 8);
    for (int i = 0; i < NBUF; i++) {
        free(d->buf[i].mem);
        memset(&d->buf[i], 0, sizeof d->buf[i]);
        d->buf[i].mem = malloc(ysize + 2 * csize);
        if (!d->buf[i].mem)
            return -1;
        memset(d->buf[i].mem, 16, ysize);
        memset(d->buf[i].mem + ysize, 128, 2 * csize);
        d->buf[i].plane[0] = d->buf[i].mem;
        d->buf[i].plane[1] = d->buf[i].mem + ysize;
        d->buf[i].plane[2] = d->buf[i].mem + ysize + csize;
    }
    d->ref[0] = d->ref[1] = d->cur = -1;
    d->out_n = 0;
    return 0;
}

static int free_buffer(mpeg2dec *d)
{
    for (int i = 0; i < NBUF; i++)
        if (i != d->ref[0] && i != d->ref[1] && i != d->cur && !d->buf[i].queued)
            return i;
    return -1;
}

static void queue_out(mpeg2dec *d, int i)
{
    if (i < 0 || d->out_n == NBUF)
        return;
    d->buf[i].queued = 1;
    d->out_queue[d->out_n++] = i;
}

/* A frame (both fields, for field pictures) is complete. */
static void frame_done(mpeg2dec *d)
{
    int i = d->cur;
    d->cur = -1;
    if (d->buf[i].type == PIC_B) {
        queue_out(d, i);
    } else {
        queue_out(d, d->ref[1]);
        d->ref[0] = d->ref[1];
        d->ref[1] = i;
    }
}

/* Job k of n decodes every n-th slice from k: neighbouring rows go to different threads,
   which balances busy and quiet parts of the picture. */
static void slice_job(void *arg, int k)
{
    mpeg2dec *d = arg;
    int n = d->jobs < d->nslices ? d->jobs : d->nslices;
    for (int i = k; i < d->nslices; i += n)
        if (decode_slice(d, &d->slices[i]) < 0)
            d->job_err[k] = 1;
}

static void decode_picture(mpeg2dec *d)
{
    picture *p = &d->pic;
    int field = p->structure != ST_FRAME;

    d->pic_open = 0;
    if (!d->have_seq || d->nslices == 0)
        return;
    /* Second field of a pair: same frame, opposite parity. */
    p->second_field = field && d->cur >= 0 && d->cur_fields == 1 && d->cur_first_structure != p->structure;
    if (!p->second_field) {
        if (d->cur >= 0)         /* a lone field: finish it as it is */
            frame_done(d);
        if (p->type == PIC_B && (d->ref[0] < 0 || d->ref[1] < 0))
            return;              /* no references yet (open GOP after a seek) */
        if (p->type == PIC_P && d->ref[1] < 0)
            return;
        d->cur = free_buffer(d);
        if (d->cur < 0) {
            set_err(d, "no free frame buffer");
            return;
        }
        fbuf *f = &d->buf[d->cur];
        f->type = p->type;
        f->pts = p->pts;
        f->tff = field ? p->structure == ST_TOP : p->top_field_first;
        f->rff = p->repeat_first_field;
        f->progressive = p->progressive_frame;
        d->cur_fields = 0;
        d->cur_first_structure = p->structure;
    }
    if (d->exec && d->jobs > 1 && d->nslices > 1) {
        int jobs = d->jobs < d->nslices ? d->jobs : d->nslices;
        for (int k = 0; k < jobs; k++)
            d->job_err[k] = 0;
        d->exec(d->exec_user, slice_job, d, jobs);
        for (int k = 0; k < jobs; k++)
            if (d->job_err[k])
                set_err(d, "damaged slice");
    } else {
        for (int i = 0; i < d->nslices; i++)
            if (decode_slice(d, &d->slices[i]) < 0)
                set_err(d, "damaged slice");
    }
    if (field && ++d->cur_fields < 2)
        return;
    frame_done(d);
}

/* ---- headers ---- */

static void read_matrix(br *b, uint8_t *m)
{
    for (int i = 0; i < 64; i++)
        m[zigzag[i]] = (uint8_t)br_get(b, 8);
}

static int sequence_header(mpeg2dec *d, br *b)
{
    int w = (int)br_get(b, 12), h = (int)br_get(b, 12);
    d->aspect = (int)br_get(b, 4);
    d->frame_rate_code = (int)br_get(b, 4);
    br_skip(b, 18 + 1 + 10 + 1);
    if (br_get(b, 1))
        read_matrix(b, d->intra_q);
    else
        memcpy(d->intra_q, default_intra, 64);
    if (br_get(b, 1))
        read_matrix(b, d->inter_q);
    else
        memset(d->inter_q, 16, 64);
    if (w <= 0 || h <= 0 || w > 1920 || h > 1152) {
        set_err(d, "unsupported picture size");
        d->have_seq = 0;
        return -1;
    }
    if (w != d->width || h != d->height || !d->buf[0].mem) {
        d->width = w;
        d->height = h;
        d->mb_w = (w + 15) / 16;
        d->mb_h = 2 * ((h + 31) / 32);      /* room for interlaced frames */
        d->stride = d->mb_w * 16;
        d->cstride = d->mb_w * 8;
        if (alloc_frames(d) < 0) {
            set_err(d, "out of memory");
            d->have_seq = 0;
            return -1;
        }
    }
    d->have_seq = 1;
    return 0;
}

static void extension(mpeg2dec *d, br *b)
{
    picture *p = &d->pic;
    switch (br_get(b, 4)) {
    case 1:                      /* sequence extension */
        br_skip(b, 8);
        d->progressive_seq = (int)br_get(b, 1);
        if (br_get(b, 2) != 1) {
            set_err(d, "only 4:2:0 is supported");
            d->have_seq = 0;
        }
        break;
    case 3:                      /* quant matrix extension */
        if (br_get(b, 1))
            read_matrix(b, d->intra_q);
        if (br_get(b, 1))
            read_matrix(b, d->inter_q);
        break;
    case 8:                      /* picture coding extension */
        p->f_code[0][0] = (int)br_get(b, 4);
        p->f_code[0][1] = (int)br_get(b, 4);
        p->f_code[1][0] = (int)br_get(b, 4);
        p->f_code[1][1] = (int)br_get(b, 4);
        p->intra_dc_precision = (int)br_get(b, 2);
        p->structure = (int)br_get(b, 2);
        p->top_field_first = (int)br_get(b, 1);
        p->frame_pred_frame_dct = (int)br_get(b, 1);
        p->concealment = (int)br_get(b, 1);
        p->q_scale_type = (int)br_get(b, 1);
        p->intra_vlc_format = (int)br_get(b, 1);
        p->alternate_scan = (int)br_get(b, 1);
        p->repeat_first_field = (int)br_get(b, 1);
        br_skip(b, 1);
        p->progressive_frame = (int)br_get(b, 1);
        if (p->structure == 0)
            p->structure = ST_FRAME;
        break;
    default:
        break;
    }
}

static uint64_t pts_for(mpeg2dec *d, uint64_t at)
{
    for (int i = 0; i < d->pts_n; i++)
        if (at >= d->pts_q[i].start && at < d->pts_q[i].end) {
            uint64_t pts = d->pts_q[i].pts;
            d->pts_q[i].pts = MPEG2_NO_PTS;     /* only the first picture in the packet */
            return pts;
        }
    return MPEG2_NO_PTS;
}

/* Handles the unit at data[o .. e): the start code and what follows up to the next one. */
static void unit(mpeg2dec *d, uint32_t o, uint32_t e)
{
    int code = d->data[o + 3];
    br b = { d->data, (o + 4) * 8, e * 8 };

    if (code >= 0x01 && code <= 0xAF) {
        if (d->pic_open && d->nslices < MAX_SLICES) {
            d->slices[d->nslices].start = o;
            d->slices[d->nslices].end = e;
            d->slices[d->nslices].vpos = code;
            d->nslices++;
        }
        return;
    }
    if (d->pic_open && d->nslices > 0 && code != 0xB5 && code != 0xB2)
        decode_picture(d);
    switch (code) {
    case 0x00: {                 /* picture header */
        picture *p = &d->pic;
        br_skip(&b, 10);
        int type = (int)br_get(&b, 3);
        memset(p, 0, sizeof *p);
        p->type = type;
        p->structure = ST_FRAME;
        p->pts = pts_for(d, d->base + o);
        d->nslices = 0;
        d->pic_open = type >= PIC_I && type <= PIC_B;
        if (d->pic_open && type == PIC_I)
            d->broken = 0;
        break;
    }
    case 0xB3:
        sequence_header(d, &b);
        break;
    case 0xB5:
        extension(d, &b);
        break;
    case 0xB7:                   /* sequence end */
        break;
    default:
        break;
    }
}

/* ---- public API ---- */

static void end_sequence(mpeg2dec *d);

mpeg2dec *mpeg2dec_open(void)
{
    mpeg2dec *d;
    if (tables_init() < 0)
        return NULL;
    d = calloc(1, sizeof *d);
    if (!d)
        return NULL;
    d->ref[0] = d->ref[1] = d->cur = -1;
    d->unit = -1;
    return d;
}

void mpeg2dec_close(mpeg2dec *d)
{
    if (!d)
        return;
    for (int i = 0; i < NBUF; i++)
        free(d->buf[i].mem);
    free(d->data);
    free(d);
}

void mpeg2dec_set_threads(mpeg2dec *d, mpeg2dec_exec exec, void *user, int count)
{
    d->exec = exec;
    d->exec_user = user;
    d->jobs = count < 1 ? 1 : count > 16 ? 16 : count;
}

const char *mpeg2dec_error(const mpeg2dec *d)
{
    return d->err;
}

static void release_outputs(mpeg2dec *d)
{
    for (int i = 0; i < NBUF; i++)
        d->buf[i].queued = 0;
    d->out_n = 0;
}

int mpeg2dec_feed(mpeg2dec *d, const uint8_t *data, uint32_t size, uint64_t pts)
{
    d->err[0] = 0;
    release_outputs(d);
    if (d->len + size + PAD > d->cap) {
        uint32_t cap = (d->len + size + PAD) * 2;
        uint8_t *n = realloc(d->data, cap);
        if (!n) {
            set_err(d, "out of memory");
            return -1;
        }
        d->data = n;
        d->cap = cap;
    }
    if (pts != MPEG2_NO_PTS) {
        if (d->pts_n == 32) {
            memmove(d->pts_q, d->pts_q + 1, sizeof d->pts_q[0] * 31);
            d->pts_n--;
        }
        d->pts_q[d->pts_n].start = d->base + d->len;
        d->pts_q[d->pts_n].end = d->base + d->len + size;
        d->pts_q[d->pts_n].pts = pts;
        d->pts_n++;
    }
    memcpy(d->data + d->len, data, size);
    d->len += size;
    memset(d->data + d->len, 0, PAD);

    /* Find start codes; each unit ends where the next one starts. */
    uint32_t i = d->scan;
    while (i + 4 <= d->len) {
        if (d->data[i] == 0 && d->data[i + 1] == 0 && d->data[i + 2] == 1) {
            if (d->unit >= 0)
                unit(d, (uint32_t)d->unit, i);
            d->unit = (int)i;
            if (d->data[i + 3] == 0xB7) {
                /* sequence end: nothing follows to push the last picture out (a menu's still) */
                d->unit = -1;
                end_sequence(d);
            }
            i += 4;
        } else {
            i++;
        }
    }
    d->scan = i;

    /* Drop what no unit needs any more: keep the open picture's slices and the current unit. */
    uint32_t keep = d->unit >= 0 ? (uint32_t)d->unit : d->len;
    if (d->pic_open && d->nslices > 0 && d->slices[0].start < keep)
        keep = d->slices[0].start;
    if (keep > 0 && keep >= d->len / 2 && !(d->pic_open && d->nslices)) {
        memmove(d->data, d->data + keep, d->len - keep + PAD);
        d->len -= keep;
        d->scan -= keep;
        d->base += keep;
        if (d->unit >= 0)
            d->unit -= (int)keep;
        int n = 0;
        for (int k = 0; k < d->pts_n; k++)
            if (d->pts_q[k].end > d->base)
                d->pts_q[n++] = d->pts_q[k];
        d->pts_n = n;
    }
    return d->err[0] ? -1 : 0;
}

/* The last pictures out: the open one decoded, the reference held back for display order. */
static void end_sequence(mpeg2dec *d)
{
    if (d->pic_open)
        decode_picture(d);
    if (d->cur >= 0)
        frame_done(d);
    queue_out(d, d->ref[1]);
    d->ref[0] = d->ref[1] = -1;
}

void mpeg2dec_flush(mpeg2dec *d)
{
    release_outputs(d);
    if (d->unit >= 0) {
        unit(d, (uint32_t)d->unit, d->len);
        d->unit = -1;
    }
    end_sequence(d);
}

int mpeg2dec_output(mpeg2dec *d, mpeg2dec_frame *out)
{
    if (d->out_n == 0)
        return 0;
    int i = d->out_queue[0];
    memmove(d->out_queue, d->out_queue + 1, sizeof d->out_queue[0] * (size_t)(d->out_n - 1));
    d->out_n--;
    fbuf *f = &d->buf[i];
    for (int c = 0; c < 3; c++) {
        out->plane[c] = f->plane[c];
        out->stride[c] = c ? d->cstride : d->stride;
    }
    out->width = d->width;
    out->height = d->height;
    out->interlaced = !f->progressive;
    out->top_field_first = f->tff;
    out->repeat_first_field = f->rff;
    out->aspect = d->aspect;
    out->frame_rate_code = d->frame_rate_code;
    out->type = f->type == PIC_I ? 'I' : f->type == PIC_P ? 'P' : 'B';
    out->pts = f->pts;
    return 1;
}

void mpeg2dec_reset(mpeg2dec *d)
{
    release_outputs(d);
    d->ref[0] = d->ref[1] = d->cur = -1;
    d->len = d->scan = 0;
    d->unit = -1;
    d->pic_open = 0;
    d->nslices = 0;
    d->pts_n = 0;
}

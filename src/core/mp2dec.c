/* MPEG-1 Layer II audio decoder (ISO/IEC 11172-3). Section numbers refer to that standard. The
   tables are the standard's: the bit allocation tables (Table 3-B.2), the quantiser classes
   (Table 3-B.4) and the synthesis window (Table 3-B.3, as 1/65536 units, its first half). */
#include "mp2dec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const uint16_t bitrates[15] = { 0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384 };
static const int rates[3] = { 44100, 48000, 32000 };

/* quantiser classes: levels, and bits per sample (negative: 3 samples grouped in that many bits) */
static const int q_levels[17] = { 3, 5, 7, 9, 15, 31, 63, 127, 255, 511, 1023, 2047, 4095, 8191, 16383, 32767, 65535 };
static const int q_bits[17] = { -5, -7, 3, -10, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };

/* Bit allocation: per subband, the allocation field's bits, then the quantiser class for
   each nonzero allocation (Table 3-B.2a/b for high rates, c/d for low ones). */
static const uint8_t alloc_hi[] = {
    4,0,2,4,5,6,7,8,9,10,11,12,13,14,15,16, 4,0,2,4,5,6,7,8,9,10,11,12,13,14,15,16, 4,0,2,4,5,6,7,8,9,10,11,12,13,14,15,16,
    4,0,1,2,3,4,5,6,7,8,9,10,11,12,13,16, 4,0,1,2,3,4,5,6,7,8,9,10,11,12,13,16, 4,0,1,2,3,4,5,6,7,8,9,10,11,12,13,16,
    4,0,1,2,3,4,5,6,7,8,9,10,11,12,13,16, 4,0,1,2,3,4,5,6,7,8,9,10,11,12,13,16, 4,0,1,2,3,4,5,6,7,8,9,10,11,12,13,16,
    4,0,1,2,3,4,5,6,7,8,9,10,11,12,13,16, 4,0,1,2,3,4,5,6,7,8,9,10,11,12,13,16,
    3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16,
    3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16, 3,0,1,2,3,4,5,16,
    2,0,1,16, 2,0,1,16, 2,0,1,16, 2,0,1,16, 2,0,1,16, 2,0,1,16, 2,0,1,16,
};
static const uint8_t alloc_lo[] = {
    4,0,1,3,4,5,6,7,8,9,10,11,12,13,14,15, 4,0,1,3,4,5,6,7,8,9,10,11,12,13,14,15,
    3,0,1,3,4,5,6,7, 3,0,1,3,4,5,6,7, 3,0,1,3,4,5,6,7, 3,0,1,3,4,5,6,7, 3,0,1,3,4,5,6,7,
    3,0,1,3,4,5,6,7, 3,0,1,3,4,5,6,7, 3,0,1,3,4,5,6,7, 3,0,1,3,4,5,6,7, 3,0,1,3,4,5,6,7,
};

static const int32_t window_half[257] = {
     0,    -1,    -1,    -1,    -1,    -1,    -1,    -2,
    -2,    -2,    -2,    -3,    -3,    -4,    -4,    -5,
    -5,    -6,    -7,    -7,    -8,    -9,   -10,   -11,
   -13,   -14,   -16,   -17,   -19,   -21,   -24,   -26,
   -29,   -31,   -35,   -38,   -41,   -45,   -49,   -53,
   -58,   -63,   -68,   -73,   -79,   -85,   -91,   -97,
  -104,  -111,  -117,  -125,  -132,  -139,  -147,  -154,
  -161,  -169,  -176,  -183,  -190,  -196,  -202,  -208,
   213,   218,   222,   225,   227,   228,   228,   227,
   224,   221,   215,   208,   200,   189,   177,   163,
   146,   127,   106,    83,    57,    29,    -2,   -36,
   -72,  -111,  -153,  -197,  -244,  -294,  -347,  -401,
  -459,  -519,  -581,  -645,  -711,  -779,  -848,  -919,
  -991, -1064, -1137, -1210, -1283, -1356, -1428, -1498,
 -1567, -1634, -1698, -1759, -1817, -1870, -1919, -1962,
 -2001, -2032, -2057, -2075, -2085, -2087, -2080, -2063,
  2037,  2000,  1952,  1893,  1822,  1739,  1644,  1535,
  1414,  1280,  1131,   970,   794,   605,   402,   185,
   -45,  -288,  -545,  -814, -1095, -1388, -1692, -2006,
 -2330, -2663, -3004, -3351, -3705, -4063, -4425, -4788,
 -5153, -5517, -5879, -6237, -6589, -6935, -7271, -7597,
 -7910, -8209, -8491, -8755, -8998, -9219, -9416, -9585,
 -9727, -9838, -9916, -9959, -9966, -9935, -9863, -9750,
 -9592, -9389, -9139, -8840, -8492, -8092, -7640, -7134,
  6574,  5959,  5288,  4561,  3776,  2935,  2037,  1082,
    70,  -998, -2122, -3300, -4533, -5818, -7154, -8540,
 -9975,-11455,-12980,-14548,-16155,-17799,-19478,-21189,
-22929,-24694,-26482,-28289,-30112,-31947,-33791,-35640,
-37489,-39336,-41176,-43006,-44821,-46617,-48390,-50137,
-51853,-53534,-55178,-56778,-58333,-59838,-61289,-62684,
-64019,-65290,-66494,-67629,-68692,-69679,-70590,-71420,
-72169,-72835,-73415,-73908,-74313,-74630,-74856,-74992,
 75038,
};

static float D[512];             /* synthesis window */
static float N[64][32];          /* matrixing (3-A.2) */
static float scf[64];
static int tables_ready;

static void tables_init(void)
{
    if (tables_ready)
        return;
    for (int i = 0; i <= 256; i++) {
        float v = (float)window_half[i] / 65536.0f;
        D[i] = v;
        if (i && i < 256)
            D[512 - i] = (i & 63) ? -v : v;
    }
    for (int i = 0; i < 64; i++)
        for (int k = 0; k < 32; k++)
            N[i][k] = (float)cos((16 + i) * (2 * k + 1) * M_PI / 64);
    for (int i = 0; i < 63; i++)
        scf[i] = (float)pow(2.0, 1.0 - i / 3.0);
    scf[63] = 0;
    tables_ready = 1;
}

struct mp2dec {
    float v[2][1024];
    int voff[2];
};

typedef struct br { const uint8_t *p; uint32_t pos, end; } br;
static uint32_t get(br *b, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++, b->pos++)
        v = v << 1 | (b->pos < b->end ? (b->p[b->pos >> 3] >> (7 - (b->pos & 7)) & 1) : 0);
    return v;
}

int mp2_parse_info(const uint8_t *p, uint32_t len, mp2_info *out)
{
    if (len < 4 || p[0] != 0xFF || (p[1] & 0xF8) != 0xF8 || ((p[1] >> 1) & 3) != 2)   /* MPEG-1, Layer II */
        return -1;
    int bi = p[2] >> 4, fi = p[2] >> 2 & 3, pad = p[2] >> 1 & 1, mode = p[3] >> 6;
    if (bi == 0 || bi == 15 || fi == 3)
        return -1;
    out->bit_rate = bitrates[bi];
    out->sample_rate = rates[fi];
    out->channels = mode == 3 ? 1 : 2;
    out->frame_size = (uint32_t)(144000 * out->bit_rate / out->sample_rate + pad);
    return 0;
}

mp2dec *mp2dec_open(void)
{
    tables_init();
    return calloc(1, sizeof(mp2dec));
}

void mp2dec_close(mp2dec *d) { free(d); }

/* Polyphase synthesis of 32 subband samples into 32 output samples (3-A.2). */
static void synth(mp2dec *d, int ch, const float *s, float *out)
{
    float *v;
    d->voff[ch] = (d->voff[ch] - 64) & 1023;
    v = d->v[ch];
    for (int i = 0; i < 64; i++) {
        float sum = 0;
        for (int k = 0; k < 32; k++)
            sum += N[i][k] * s[k];
        v[(d->voff[ch] + i) & 1023] = sum;
    }
    for (int j = 0; j < 32; j++) {
        float sum = 0;
        for (int i = 0; i < 8; i++) {
            sum += D[i * 64 + j] * v[(d->voff[ch] + i * 128 + j) & 1023];
            sum += D[i * 64 + 32 + j] * v[(d->voff[ch] + i * 128 + 96 + j) & 1023];
        }
        out[j] = sum;
    }
}

int mp2dec_decode(mp2dec *d, const uint8_t *f, uint32_t size, float *left, float *right)
{
    mp2_info info;
    int alloc[2][32], scfsi[2][32], sf[2][32][3];
    float sb[2][3][32];

    if (mp2_parse_info(f, size, &info) < 0 || info.frame_size > size)
        goto bad;
    br b = { f, 32, info.frame_size * 8 };
    int prot = !(f[1] & 1), mode = f[3] >> 6, ext = f[3] >> 4 & 3, nch = info.channels;
    if (prot)
        b.pos += 16;
    int per_ch = info.bit_rate / nch;
    int table_lo = !((info.sample_rate == 48000 && per_ch >= 56) || (per_ch >= 56 && per_ch <= 80)) &&
                   !(info.sample_rate != 48000 && per_ch >= 96);
    int sblimit = table_lo ? (info.sample_rate == 32000 ? 12 : 8) : (info.sample_rate == 48000 || per_ch < 96 ? 27 : 30);
    const uint8_t *tab = table_lo ? alloc_lo : alloc_hi;
    int bound = mode == 1 ? (ext + 1) * 4 : sblimit;
    if (bound > sblimit)
        bound = sblimit;

    int row[32], j = 0;
    for (int s = 0; s < sblimit; s++) {
        row[s] = j;
        j += 1 << tab[j];
    }
    for (int s = 0; s < sblimit; s++)
        for (int c = 0; c < nch; c++) {
            if (s < bound || c == 0)
                alloc[c][s] = (int)get(&b, tab[row[s]]);
            else
                alloc[c][s] = alloc[0][s];
        }
    for (int s = 0; s < sblimit; s++)
        for (int c = 0; c < nch; c++)
            scfsi[c][s] = alloc[c][s] ? (int)get(&b, 2) : 0;
    for (int s = 0; s < sblimit; s++)
        for (int c = 0; c < nch; c++) {
            if (!alloc[c][s])
                continue;
            int *x = sf[c][s];
            switch (scfsi[c][s]) {
            case 0: x[0] = (int)get(&b, 6); x[1] = (int)get(&b, 6); x[2] = (int)get(&b, 6); break;
            case 1: x[0] = x[1] = (int)get(&b, 6); x[2] = (int)get(&b, 6); break;
            case 2: x[0] = x[1] = x[2] = (int)get(&b, 6); break;
            default: x[0] = (int)get(&b, 6); x[1] = x[2] = (int)get(&b, 6); break;
            }
        }
    for (int gr = 0; gr < 12; gr++) {
        int part = gr / 4;
        memset(sb, 0, sizeof sb);
        for (int s = 0; s < sblimit; s++)
            for (int c = 0; c < nch; c++) {
                if (s >= bound && c == 1)
                    continue;           /* joint stereo: channel 0 read the samples for both */
                if (!alloc[c][s])
                    continue;
                int q = tab[row[s] + alloc[c][s]], lv = q_levels[q], bits = q_bits[q];
                int code[3];
                if (bits < 0) {
                    int v = (int)get(&b, -bits);
                    code[0] = v % lv;
                    code[1] = v / lv % lv;
                    code[2] = v / lv / lv % lv;
                } else {
                    for (int k = 0; k < 3; k++)
                        code[k] = (int)get(&b, bits);
                }
                for (int k = 0; k < 3; k++) {
                    float fr = (float)(2 * code[k] - (lv - 1)) / (float)lv;
                    sb[c][k][s] = fr * scf[sf[c][s][part]];
                    if (s >= bound && nch == 2)
                        sb[1][k][s] = fr * scf[sf[1][s][part]];
                }
            }
        for (int k = 0; k < 3; k++) {
            float *l = left + (gr * 3 + k) * 32, *r = right + (gr * 3 + k) * 32;
            synth(d, 0, sb[0][k], l);
            if (nch == 2)
                synth(d, 1, sb[1][k], r);
            else
                memcpy(r, l, 32 * sizeof *r);
        }
    }
    if (b.pos > b.end)
        goto bad;
    return 0;
bad:
    memset(left, 0, MP2_FRAME_SAMPLES * sizeof *left);
    memset(right, 0, MP2_FRAME_SAMPLES * sizeof *right);
    return -1;
}

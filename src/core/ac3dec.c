/* AC-3 audio decoder (ATSC A/52). Section numbers in the comments refer to A/52. The tables
   are those of the standard. */
#include "ac3dec.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CPL 0            /* channel index of the coupling channel; fbw channels are 1..nf */
#define NCH 7            /* coupling + 5 fbw + LFE */

/* ---- tables (A/52 section 7.2 and 7.9) ---- */

static const uint16_t frame_words[38][3] = {   /* frmsizecod x fscod: 16-bit words per frame */
    {64,69,96},{64,70,96},{80,87,120},{80,88,120},{96,104,144},{96,105,144},{112,121,168},{112,122,168},
    {128,139,192},{128,140,192},{160,174,240},{160,175,240},{192,208,288},{192,209,288},{224,243,336},
    {224,244,336},{256,278,384},{256,279,384},{320,348,480},{320,349,480},{384,417,576},{384,418,576},
    {448,487,672},{448,488,672},{512,557,768},{512,558,768},{640,696,960},{640,697,960},{768,835,1152},
    {768,836,1152},{896,975,1344},{896,976,1344},{1024,1114,1536},{1024,1115,1536},{1152,1253,1728},
    {1152,1254,1728},{1280,1393,1920},{1280,1394,1920},
};
static const uint16_t bitrates[19] = { 32,40,48,56,64,80,96,112,128,160,192,224,256,320,384,448,512,576,640 };
static const int rates[3] = { 48000, 44100, 32000 };
static const uint8_t fbw_channels[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };

static const uint8_t band_start[51] = {
    0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,31,
    34,37,40,43,46,49,55,61,67,73,79,85,97,109,121,133,157,181,205,229,253,
};
static uint8_t bin_band[256];

static const uint8_t log_add[260] = {
    0x40,0x3f,0x3e,0x3d,0x3c,0x3b,0x3a,0x39,0x38,0x37,0x36,0x35,0x34,0x34,0x33,0x32,0x31,0x30,0x2f,0x2f,
    0x2e,0x2d,0x2c,0x2c,0x2b,0x2a,0x29,0x29,0x28,0x27,0x26,0x26,0x25,0x24,0x24,0x23,0x23,0x22,0x21,0x21,
    0x20,0x20,0x1f,0x1e,0x1e,0x1d,0x1d,0x1c,0x1c,0x1b,0x1b,0x1a,0x1a,0x19,0x19,0x18,0x18,0x17,0x17,0x16,
    0x16,0x15,0x15,0x15,0x14,0x14,0x13,0x13,0x13,0x12,0x12,0x12,0x11,0x11,0x11,0x10,0x10,0x10,0x0f,0x0f,
    0x0f,0x0e,0x0e,0x0e,0x0d,0x0d,0x0d,0x0d,0x0c,0x0c,0x0c,0x0c,0x0b,0x0b,0x0b,0x0b,0x0a,0x0a,0x0a,0x0a,
    0x0a,0x09,0x09,0x09,0x09,0x09,0x08,0x08,0x08,0x08,0x08,0x08,0x07,0x07,0x07,0x07,0x07,0x07,0x06,0x06,
    0x06,0x06,0x06,0x06,0x06,0x06,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x05,0x04,0x04,0x04,0x04,0x04,0x04,
    0x04,0x04,0x04,0x04,0x04,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x03,0x02,
    0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x02,0x01,0x01,
    0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,
    0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,
};
static const uint16_t hth[50][3] = {
    {0x4d0,0x4f0,0x580},{0x4d0,0x4f0,0x580},{0x440,0x460,0x4b0},{0x400,0x410,0x450},{0x3e0,0x3e0,0x420},
    {0x3c0,0x3d0,0x3f0},{0x3b0,0x3c0,0x3e0},{0x3b0,0x3b0,0x3d0},{0x3a0,0x3b0,0x3c0},{0x3a0,0x3a0,0x3b0},
    {0x3a0,0x3a0,0x3b0},{0x3a0,0x3a0,0x3b0},{0x3a0,0x3a0,0x3a0},{0x390,0x3a0,0x3a0},{0x390,0x390,0x3a0},
    {0x390,0x390,0x3a0},{0x380,0x390,0x3a0},{0x380,0x380,0x3a0},{0x370,0x380,0x3a0},{0x370,0x380,0x3a0},
    {0x360,0x370,0x390},{0x360,0x370,0x390},{0x350,0x360,0x390},{0x350,0x360,0x390},{0x340,0x350,0x380},
    {0x340,0x350,0x380},{0x330,0x340,0x380},{0x320,0x340,0x370},{0x310,0x320,0x360},{0x300,0x310,0x350},
    {0x2f0,0x300,0x340},{0x2f0,0x2f0,0x330},{0x2f0,0x2f0,0x320},{0x2f0,0x2f0,0x310},{0x300,0x2f0,0x300},
    {0x310,0x300,0x2f0},{0x340,0x320,0x2f0},{0x390,0x350,0x2f0},{0x3e0,0x390,0x300},{0x420,0x3e0,0x310},
    {0x460,0x420,0x330},{0x490,0x450,0x350},{0x4a0,0x4a0,0x3c0},{0x460,0x490,0x410},{0x440,0x460,0x470},
    {0x440,0x440,0x4a0},{0x520,0x480,0x460},{0x800,0x630,0x440},{0x840,0x840,0x450},{0x840,0x840,0x4e0},
};
static const uint8_t bap_tab[64] = {
    0,1,1,1,1,1,2,2,3,3,3,4,4,5,5,6,6,6,6,7,7,7,7,8,8,8,8,9,9,9,9,10,10,10,10,11,11,11,11,12,
    12,12,12,13,13,13,13,14,14,14,14,14,14,14,14,15,15,15,15,15,15,15,15,15,
};
static const uint8_t slow_decay[4] = { 0x0f, 0x11, 0x13, 0x15 };
static const uint8_t fast_decay[4] = { 0x3f, 0x53, 0x67, 0x7b };
static const uint16_t slow_gain[4] = { 0x540, 0x4d8, 0x478, 0x410 };
static const uint16_t db_per_bit[4] = { 0x000, 0x700, 0x900, 0xb00 };
static const int16_t floor_tab[8] = { 0x2f0, 0x2b0, 0x270, 0x230, 0x1f0, 0x170, 0x0f0, (int16_t)0xf800 };
static const uint16_t fast_gain[8] = { 0x080, 0x100, 0x180, 0x200, 0x280, 0x300, 0x380, 0x400 };
static const uint8_t remat_band[5] = { 13, 25, 37, 61, 253 };
static const uint8_t asym_bits[16] = { 0, 0, 0, 0, 0, 0, 5, 6, 7, 8, 9, 10, 11, 12, 14, 16 };

/* Mix levels (7.8): +3, +1.5, 0, -1.5, -3, -4.5, -6 dB, off, -9 dB */
static const float gain_levels[9] = { 1.4142135f, 1.1892071f, 1.0f, 0.8408964f, 0.7071068f,
                                      0.5946036f, 0.5f, 0.0f, 0.3548134f };
static const uint8_t center_levels[4] = { 4, 5, 6, 5 };
static const uint8_t surround_levels[4] = { 4, 6, 7, 6 };
/* Default Lo/Ro levels per channel mode and channel: { left, right } as gain_levels indexes */
static const uint8_t mix_default[8][5][2] = {
    {{2,7},{7,2}}, {{4,4}}, {{2,7},{7,2}}, {{2,7},{5,5},{7,2}}, {{2,7},{7,2},{6,6}},
    {{2,7},{5,5},{7,2},{8,8}}, {{2,7},{7,2},{6,7},{7,6}}, {{2,7},{5,5},{7,2},{6,7},{7,6}},
};

static float sym_q[6][16];      /* symmetric quantizer levels for bap 1..5 */
static float exp_scale[25];     /* 2^-e */
static float window[256];       /* KBD, alpha 5 (7.9.4) */
static float drc_tab[256];
static int tables_ready;

typedef struct fft { int n, rev[128]; float cs[64], sn[64]; } fft;
static fft fft64, fft128;
static float tcos512[128], tsin512[128], tcos256[64], tsin256[64];

static void fft_init(fft *f, int n)
{
    int bits = 0;
    while ((1 << bits) < n)
        bits++;
    f->n = n;
    for (int i = 0; i < n; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++)
            if (i & (1 << b))
                r |= 1 << (bits - 1 - b);
        f->rev[i] = r;
    }
    for (int i = 0; i < n / 2; i++) {
        f->cs[i] = (float)cos(2 * M_PI * i / n);
        f->sn[i] = (float)sin(2 * M_PI * i / n);   /* inverse FFT */
    }
}

static void tables_init(void)
{
    static const int levels[6] = { 0, 3, 5, 7, 11, 15 };
    if (tables_ready)
        return;
    for (int b = 0; b < 50; b++)
        for (int i = band_start[b]; i < band_start[b + 1]; i++)
            bin_band[i] = (uint8_t)b;
    for (int b = 1; b <= 5; b++)
        for (int c = 0; c < levels[b]; c++)
            sym_q[b][c] = (float)(2 * c - (levels[b] - 1)) / (float)levels[b];
    for (int e = 0; e < 25; e++)
        exp_scale[e] = ldexpf(1.0f, -e);
    /* KBD window, alpha 5, from the zeroth order Bessel function */
    {
        double sum = 0, local[256], a2 = (5.0 * M_PI / 256) * (5.0 * M_PI / 256);   /* (x/2)^2 / (i (n - i)) */
        for (int i = 0; i < 256; i++) {
            double t = i * (256 - i) * a2, bessel = 1.0;
            for (int j = 50; j > 0; j--)            /* I0(x) = sum (x/2)^2k / (k!)^2 */
                bessel = bessel * t / (j * j) + 1;
            sum += bessel;
            local[i] = sum;
        }
        sum++;
        for (int i = 0; i < 256; i++)
            window[i] = (float)sqrt(local[i] / sum);
    }
    /* dynrng: a signed 3-bit exponent and a 5-bit mantissa (7.7.1) */
    for (int i = 0; i < 256; i++) {
        int v = (i >> 5) - ((i >> 7) << 3) - 5;
        drc_tab[i] = ldexpf((float)((i & 0x1F) | 0x20), v);
    }
    fft_init(&fft64, 64);
    fft_init(&fft128, 128);
    for (int k = 0; k < 128; k++) {
        tcos512[k] = (float)-cos(2 * M_PI * (k + 0.125) / 512);
        tsin512[k] = (float)-sin(2 * M_PI * (k + 0.125) / 512);
    }
    for (int k = 0; k < 64; k++) {
        tcos256[k] = (float)-cos(2 * M_PI * (k + 0.125) / 256);
        tsin256[k] = (float)-sin(2 * M_PI * (k + 0.125) / 256);
    }
    tables_ready = 1;
}

/* ---- transform ---- */

typedef struct cpx { float re, im; } cpx;

static void fft_run(const fft *f, cpx *z)
{
    int n = f->n;
    for (int size = 2; size <= n; size <<= 1) {
        int half = size >> 1, step = n / size;
        for (int i = 0; i < n; i += size)
            for (int j = 0; j < half; j++) {
                float wr = f->cs[j * step], wi = f->sn[j * step];
                cpx *a = &z[i + j], *b = &z[i + j + half];
                float tr = b->re * wr - b->im * wi, ti = b->re * wi + b->im * wr;
                b->re = a->re - tr;
                b->im = a->im - ti;
                a->re += tr;
                a->im += ti;
            }
    }
}

/* The middle half of an inverse MDCT of n2 coefficients (output n2 values), the form the
   windowing below needs. Standard algorithm: pre-rotation, an n/4 point FFT, post-rotation. */
static void imdct_half(float *out, const float *in, int n2)
{
    int n4 = n2 / 2, n8 = n2 / 4;
    const fft *f = n4 == 128 ? &fft128 : &fft64;
    const float *tc = n4 == 128 ? tcos512 : tcos256, *ts = n4 == 128 ? tsin512 : tsin256;
    cpx z[128];

    for (int k = 0; k < n4; k++) {
        float re = in[n2 - 1 - 2 * k], im = in[2 * k];
        cpx *d = &z[f->rev[k]];
        d->re = re * tc[k] - im * ts[k];
        d->im = re * ts[k] + im * tc[k];
    }
    fft_run(f, z);
    for (int k = 0; k < n8; k++) {
        cpx a = z[n8 - k - 1], b = z[n8 + k];
        float r0 = a.im * ts[n8 - k - 1] - a.re * tc[n8 - k - 1];
        float i1 = a.im * tc[n8 - k - 1] + a.re * ts[n8 - k - 1];
        float r1 = b.im * ts[n8 + k] - b.re * tc[n8 + k];
        float i0 = b.im * tc[n8 + k] + b.re * ts[n8 + k];
        z[n8 - k - 1].re = r0;
        z[n8 - k - 1].im = i0;
        z[n8 + k].re = r1;
        z[n8 + k].im = i1;
    }
    for (int k = 0; k < n4; k++) {
        out[2 * k] = z[k].re;
        out[2 * k + 1] = z[k].im;
    }
}

/* Overlap-add of the previous block's second half and this block's first half (TDAC). */
static void window_overlap(float *out, const float *delay, const float *h)
{
    for (int i = 0; i < 128; i++) {
        float s0 = delay[i], s1 = h[127 - i], wi = window[i], wj = window[255 - i];
        out[i] = s0 * wj - s1 * wi;
        out[255 - i] = s0 * wi + s1 * wj;
    }
}

/* ---- decoder ---- */

typedef struct br { const uint8_t *p; uint32_t pos, end; } br;

/* Reads n <= 16 bits. Past the end of the frame it reads zeros, so a damaged frame cannot
   read outside its buffer; the caller checks b->pos against b->end. */
static uint32_t get(br *b, int n)
{
    uint32_t byte = b->pos >> 3, v = 0;
    for (int i = 0; i < 4; i++)
        v = v << 8 | (byte + (uint32_t)i < (b->end >> 3) ? b->p[byte + (uint32_t)i] : 0);
    v = (v << (b->pos & 7)) >> (32 - n);
    b->pos += (uint32_t)n;
    return n ? v : 0;
}
static int get1(br *b) { return (int)get(b, 1); }

struct ac3dec {
    float drc;
    /* frame */
    int fscod, acmod, nf, lfe, lfe_ch, nch;     /* nch: fbw + LFE */
    int cmix, smix;
    float dynrng[2];
    /* block state, kept across blocks */
    int blksw[6], dithflag[6];
    int cplinu, chincpl[6], phsflginu, cplbegf, cplendf, ncplbnd, cplbndsz[18], phsflg[18];
    float cplco[6][18];
    int nrematbd, rematflg[4];
    int expstr[NCH], strtmant[NCH], endmant[NCH];
    int8_t exps[NCH][256];
    int sdecay, fdecay, sgain, dbknee, floor_, cplfleak, cplsleak;
    int fgain[NCH], snroff[NCH];
    int deltbae[NCH], deltnseg[NCH], deltoffst[NCH][8], deltlen[NCH][8], deltba[NCH][8];
    int16_t psd[NCH][256], bndpsd[NCH][50], mask[NCH][50];
    uint8_t bap[NCH][256];
    float coef[NCH][256];
    float delay[AC3_MAX_CHANNELS][128];
    uint32_t seed;
};

ac3dec *ac3dec_open(void)
{
    ac3dec *d;
    tables_init();
    d = calloc(1, sizeof *d);
    if (d)
        d->seed = 1;
    return d;
}

void ac3dec_close(ac3dec *d) { free(d); }
void ac3dec_set_drc(ac3dec *d, float amount) { d->drc = amount; }

int ac3_parse_info(const uint8_t *p, uint32_t len, ac3_info *out)
{
    if (len < 7 || p[0] != 0x0B || p[1] != 0x77)
        return -1;
    int fscod = p[4] >> 6, frmsizecod = p[4] & 0x3F, bsid = p[5] >> 3;
    if (fscod == 3 || frmsizecod > 37 || bsid > 8)
        return -1;
    br b = { p, 6 * 8 + 0, (uint32_t)len * 8 };
    b.pos = 5 * 8 + 8;               /* past bsid and bsmod */
    int acmod = (int)get(&b, 3);
    if ((acmod & 1) && acmod != 1) get(&b, 2);
    if (acmod & 4) get(&b, 2);
    if (acmod == 2) get(&b, 2);
    out->lfe = get1(&b);
    out->acmod = acmod;
    out->frame_size = frame_words[frmsizecod][fscod] * 2u;
    out->sample_rate = rates[fscod];
    out->bit_rate = bitrates[frmsizecod >> 1];
    out->channels = fbw_channels[acmod] + out->lfe;
    return 0;
}

static int bsi(ac3dec *d, br *b)
{
    b->pos = 32;                      /* past syncword and crc1 */
    d->fscod = (int)get(b, 2);
    get(b, 6);                        /* frmsizecod */
    if (get(b, 5) > 8)                /* bsid: 8 or lower is AC-3 */
        return -1;
    get(b, 3);                        /* bsmod */
    d->acmod = (int)get(b, 3);
    d->cmix = 5;
    d->smix = 6;
    if ((d->acmod & 1) && d->acmod != 1)
        d->cmix = center_levels[get(b, 2)];
    if (d->acmod & 4)
        d->smix = surround_levels[get(b, 2)];
    if (d->acmod == 2)
        get(b, 2);                    /* dsurmod */
    d->lfe = get1(b);
    d->nf = fbw_channels[d->acmod];
    d->lfe_ch = d->lfe ? d->nf + 1 : -1;
    d->nch = d->nf + d->lfe;
    for (int i = 0; i < (d->acmod == 0 ? 2 : 1); i++) {
        get(b, 5);                    /* dialnorm */
        if (get1(b)) get(b, 8);       /* compr */
        if (get1(b)) get(b, 8);       /* langcod */
        if (get1(b)) get(b, 7);       /* mixlevel, roomtyp */
    }
    get(b, 2);                        /* copyrightb, origbs */
    if (get1(b)) get(b, 14);          /* timecod1 or xbsi1 */
    if (get1(b)) get(b, 14);          /* timecod2 or xbsi2 */
    if (get1(b)) {                    /* addbsi */
        int n = (int)get(b, 6) + 1;
        b->pos += 8u * (uint32_t)n;
    }
    return d->fscod == 3 ? -1 : 0;
}

static int exponents(br *b, int strategy, int ngrps, int absexp, int8_t *dst)
{
    int prev = absexp, gs = strategy == 3 ? 4 : strategy;   /* D15, D25, D45 */
    for (int g = 0; g < ngrps; g++) {
        int m = (int)get(b, 7);
        if (m >= 125)
            return -1;
        int dexp[3] = { m / 25, m % 25 / 5, m % 5 };
        for (int k = 0; k < 3; k++) {
            prev += dexp[k] - 2;
            if (prev < 0 || prev > 24)
                return -1;
            for (int r = 0; r < gs; r++)
                *dst++ = (int8_t)prev;
        }
    }
    return 0;
}

/* Bit allocation (7.2.2): exponents to PSD, excitation, masking curve, delta, bap. */
static void bit_alloc(ac3dec *d, int ch)
{
    int start = d->strtmant[ch], end = d->endmant[ch], is_lfe = ch == d->lfe_ch;
    int16_t *psd = d->psd[ch], *bndpsd = d->bndpsd[ch], *mask = d->mask[ch];
    int16_t excite[50];
    int fgain = d->fgain[ch], lowcomp = 0, fastleak = 0, slowleak = 0, begin;

    if (end <= start) {
        memset(d->bap[ch], 0, 256);
        return;
    }
    for (int bin = start; bin < end; bin++)
        psd[bin] = (int16_t)(3072 - (d->exps[ch][bin] << 7));
    {
        int bin = start, band = bin_band[start];
        do {
            int v = psd[bin++], bend = band_start[band + 1] < end ? band_start[band + 1] : end;
            for (; bin < bend; bin++) {
                int mx = v > psd[bin] ? v : psd[bin];
                int adr = mx - ((v + psd[bin] + 1) >> 1);
                v = mx + log_add[adr < 255 ? adr : 255];
            }
            bndpsd[band++] = (int16_t)v;
        } while (end > band_start[band]);
    }
    int bstart = bin_band[start], bend = bin_band[end - 1] + 1;
#define LOWCOMP(a, b0, b1, c) ((b0) + 256 == (b1) ? (c) : (b0) > (b1) ? ((a) - 64 > 0 ? (a) - 64 : 0) : (a))
    if (bstart == 0) {
        lowcomp = LOWCOMP(lowcomp, bndpsd[0], bndpsd[1], 384);
        excite[0] = (int16_t)(bndpsd[0] - fgain - lowcomp);
        lowcomp = LOWCOMP(lowcomp, bndpsd[1], bndpsd[2], 384);
        excite[1] = (int16_t)(bndpsd[1] - fgain - lowcomp);
        begin = 7;
        for (int band = 2; band < 7; band++) {
            if (!(is_lfe && band == 6))
                lowcomp = LOWCOMP(lowcomp, bndpsd[band], bndpsd[band + 1], 384);
            fastleak = bndpsd[band] - fgain;
            slowleak = bndpsd[band] - d->sgain;
            excite[band] = (int16_t)(fastleak - lowcomp);
            if (!(is_lfe && band == 6) && bndpsd[band] <= bndpsd[band + 1]) {
                begin = band + 1;
                break;
            }
        }
        int end1 = bend < 22 ? bend : 22;
        for (int band = begin; band < end1; band++) {
            if (!(is_lfe && band == 6)) {
                if (band < 7)
                    lowcomp = LOWCOMP(lowcomp, bndpsd[band], bndpsd[band + 1], 384);
                else if (band < 20)
                    lowcomp = LOWCOMP(lowcomp, bndpsd[band], bndpsd[band + 1], 320);
                else
                    lowcomp = lowcomp - 128 > 0 ? lowcomp - 128 : 0;
            }
            int f = fastleak - d->fdecay, fs = bndpsd[band] - fgain;
            fastleak = f > fs ? f : fs;
            int s = slowleak - d->sdecay, ss = bndpsd[band] - d->sgain;
            slowleak = s > ss ? s : ss;
            excite[band] = (int16_t)(fastleak - lowcomp > slowleak ? fastleak - lowcomp : slowleak);
        }
        begin = 22;
    } else {
        begin = bstart;
        fastleak = (d->cplfleak << 8) + 768;
        slowleak = (d->cplsleak << 8) + 768;
    }
#undef LOWCOMP
    for (int band = begin; band < bend; band++) {
        int f = fastleak - d->fdecay, fs = bndpsd[band] - fgain;
        fastleak = f > fs ? f : fs;
        int s = slowleak - d->sdecay, ss = bndpsd[band] - d->sgain;
        slowleak = s > ss ? s : ss;
        excite[band] = (int16_t)(fastleak > slowleak ? fastleak : slowleak);
    }
    for (int band = bstart; band < bend; band++) {
        int t = d->dbknee - bndpsd[band], e = excite[band];
        if (t > 0)
            e += t >> 2;
        int h = hth[band][d->fscod];
        mask[band] = (int16_t)(h > e ? h : e);
    }
    if (d->deltbae[ch] == 0 || d->deltbae[ch] == 1) {
        int band = bstart;
        for (int seg = 0; seg < d->deltnseg[ch]; seg++) {
            band += d->deltoffst[ch][seg];
            int delta = d->deltba[ch][seg] >= 4 ? (d->deltba[ch][seg] - 3) * 128 : (d->deltba[ch][seg] - 4) * 128;
            for (int k = 0; k < d->deltlen[ch][seg] && band < 50; k++, band++)
                mask[band] = (int16_t)(mask[band] + delta);
        }
    }
    if (d->snroff[ch] == -960) {
        memset(d->bap[ch], 0, 256);
        return;
    }
    {
        int bin = start, band = bin_band[start], bandend;
        do {
            int m = mask[band] - d->snroff[ch] - d->floor_;
            m = ((m > 0 ? m : 0) & 0x1FE0) + d->floor_;
            bandend = band_start[++band];
            if (bandend > end)
                bandend = end;
            for (; bin < bandend; bin++) {
                int adr = (psd[bin] - m) >> 5;
                d->bap[ch][bin] = bap_tab[adr < 0 ? 0 : adr > 63 ? 63 : adr];
            }
        } while (end > bandend);
    }
}

static float dither(ac3dec *d)
{
    d->seed = d->seed * 1664525u + 1013904223u;
    return ((float)(int32_t)d->seed / 2147483648.0f) * 0.7071068f;
}

typedef struct grp { float v[3]; int n; } grp;   /* a mantissa group being consumed */

static void mantissas(ac3dec *d, br *b, int ch, grp g[6])
{
    int dith = ch == CPL || d->dithflag[ch];
    for (int bin = d->strtmant[ch]; bin < d->endmant[ch]; bin++) {
        int bap = d->bap[ch][bin];
        float m;
        switch (bap) {
        case 0:
            m = dith ? dither(d) : 0.0f;
            break;
        case 1:
        case 2:
        case 4:
            if (g[bap].n == 0) {
                int v = (int)get(b, bap == 1 ? 5 : 7);
                if (bap == 1) {
                    g[1].v[0] = sym_q[1][v / 9 % 3]; g[1].v[1] = sym_q[1][v % 9 / 3]; g[1].v[2] = sym_q[1][v % 3];
                    g[1].n = 3;
                } else if (bap == 2) {
                    g[2].v[0] = sym_q[2][v / 25 % 5]; g[2].v[1] = sym_q[2][v % 25 / 5]; g[2].v[2] = sym_q[2][v % 5];
                    g[2].n = 3;
                } else {
                    g[4].v[0] = sym_q[4][v / 11 % 11]; g[4].v[1] = sym_q[4][v % 11];
                    g[4].n = 2;
                }
            }
            m = g[bap].v[(bap == 4 ? 2 : 3) - g[bap].n];
            g[bap].n--;
            break;
        case 3:
            m = sym_q[3][get(b, 3) % 7];
            break;
        case 5:
            m = sym_q[5][get(b, 4) % 15];
            break;
        default: {
            int bits = asym_bits[bap];
            int v = (int)get(b, bits);
            if (v >= 1 << (bits - 1))
                v -= 1 << bits;
            m = (float)v / (float)(1 << (bits - 1));
            break;
        }
        }
        d->coef[ch][bin] = m * exp_scale[d->exps[ch][bin]];
    }
}

static int audio_block(ac3dec *d, br *b, int blk, float *out[AC3_MAX_CHANNELS])
{
    int nf = d->nf, nch = d->nch;

    for (int ch = 1; ch <= nf; ch++)
        d->blksw[ch] = get1(b);
    for (int ch = 1; ch <= nf; ch++)
        d->dithflag[ch] = get1(b);
    for (int i = 0; i < (d->acmod == 0 ? 2 : 1); i++) {
        if (get1(b)) {
            float r = drc_tab[get(b, 8)];
            d->dynrng[i] = d->drc > 0 ? powf(r, d->drc) : 1.0f;
        } else if (blk == 0) {
            d->dynrng[i] = 1.0f;
        }
    }
    /* coupling strategy (5.4.3.13) */
    if (get1(b)) {
        d->cplinu = get1(b);
        if (d->cplinu) {
            if (d->acmod < 2)
                return -1;
            for (int ch = 1; ch <= nf; ch++)
                d->chincpl[ch] = get1(b);
            d->phsflginu = d->acmod == 2 ? get1(b) : 0;
            d->cplbegf = (int)get(b, 4);
            d->cplendf = (int)get(b, 4) + 3;
            if (d->cplbegf >= d->cplendf)
                return -1;
            int nsub = d->cplendf - d->cplbegf, nb = 0;
            d->cplbndsz[0] = 12;
            for (int s = 1; s < nsub; s++) {
                if (get1(b))
                    d->cplbndsz[nb] += 12;
                else
                    d->cplbndsz[++nb] = 12;
            }
            d->ncplbnd = nb + 1;
            d->strtmant[CPL] = d->cplbegf * 12 + 37;
            d->endmant[CPL] = d->cplendf * 12 + 37;
        } else {
            for (int ch = 1; ch <= nf; ch++)
                d->chincpl[ch] = 0;
            d->phsflginu = 0;
        }
    } else if (blk == 0) {
        return -1;
    }
    /* coupling coordinates (5.4.3.14) */
    if (d->cplinu) {
        int any = 0;
        for (int ch = 1; ch <= nf; ch++) {
            if (!d->chincpl[ch])
                continue;
            if (get1(b)) {
                int mstr = 3 * (int)get(b, 2);
                any = 1;
                for (int bnd = 0; bnd < d->ncplbnd; bnd++) {
                    int e = (int)get(b, 4), m = (int)get(b, 4);
                    float co = e == 15 ? m / 16.0f : (m + 16) / 32.0f;
                    d->cplco[ch][bnd] = co * ldexpf(1.0f, -(e + mstr)) * 8.0f;
                }
            } else if (blk == 0) {
                return -1;
            }
        }
        if (d->acmod == 2 && any)
            for (int bnd = 0; bnd < d->ncplbnd; bnd++)
                d->phsflg[bnd] = d->phsflginu ? get1(b) : 0;
    }
    /* rematrixing (5.4.3.19) */
    if (d->acmod == 2) {
        if (get1(b)) {
            d->nrematbd = 4;
            if (d->cplinu && d->strtmant[CPL] <= 61)
                d->nrematbd -= 1 + (d->strtmant[CPL] == 37);
            for (int r = 0; r < d->nrematbd; r++)
                d->rematflg[r] = get1(b);
        } else if (blk == 0) {
            d->nrematbd = 0;
        }
    }
    /* exponent strategies, bandwidth, exponents (5.4.3.21 to 5.4.3.27) */
    if (d->cplinu)
        d->expstr[CPL] = (int)get(b, 2);
    for (int ch = 1; ch <= nf; ch++)
        d->expstr[ch] = (int)get(b, 2);
    if (d->lfe)
        d->expstr[d->lfe_ch] = (int)get(b, 1);
    for (int ch = 1; ch <= nf; ch++) {
        d->strtmant[ch] = 0;
        if (d->expstr[ch]) {
            if (d->chincpl[ch] && d->cplinu) {
                d->endmant[ch] = d->strtmant[CPL];
            } else {
                int bw = (int)get(b, 6);
                if (bw > 60)
                    return -1;
                d->endmant[ch] = bw * 3 + 73;
            }
        }
    }
    if (d->lfe) {
        d->strtmant[d->lfe_ch] = 0;
        d->endmant[d->lfe_ch] = 7;
    }
    if (d->cplinu && d->expstr[CPL]) {
        int absexp = (int)get(b, 4) << 1;
        int ngrps = (d->endmant[CPL] - d->strtmant[CPL]) / (3 << (d->expstr[CPL] - 1));
        if (exponents(b, d->expstr[CPL], ngrps, absexp, &d->exps[CPL][d->strtmant[CPL]]) < 0)
            return -1;
    }
    for (int ch = 1; ch <= nf; ch++) {
        if (!d->expstr[ch])
            continue;
        int gs = 3 << (d->expstr[ch] - 1);
        int ngrps = (d->endmant[ch] + gs - 4) / gs;
        d->exps[ch][0] = (int8_t)get(b, 4);
        if (exponents(b, d->expstr[ch], ngrps, d->exps[ch][0], &d->exps[ch][1]) < 0)
            return -1;
        get(b, 2);                    /* gainrng */
    }
    if (d->lfe && d->expstr[d->lfe_ch]) {
        int ch = d->lfe_ch;
        d->exps[ch][0] = (int8_t)get(b, 4);
        if (exponents(b, 1, 2, d->exps[ch][0], &d->exps[ch][1]) < 0)
            return -1;
    }
    /* bit allocation parameters (5.4.3.30 to 5.4.3.47) */
    if (get1(b)) {
        d->sdecay = slow_decay[get(b, 2)];
        d->fdecay = fast_decay[get(b, 2)];
        d->sgain = slow_gain[get(b, 2)];
        d->dbknee = db_per_bit[get(b, 2)];
        d->floor_ = floor_tab[get(b, 3)];
    } else if (blk == 0) {
        return -1;
    }
    if (get1(b)) {
        int csnr = ((int)get(b, 6) - 15) << 4;
        int first = d->cplinu ? CPL : 1;
        for (int ch = first; ch <= nch; ch++) {
            d->snroff[ch] = (csnr + (int)get(b, 4)) << 2;
            d->fgain[ch] = fast_gain[get(b, 3)];
        }
    } else if (blk == 0) {
        return -1;
    }
    if (d->cplinu) {
        if (get1(b)) {
            d->cplfleak = (int)get(b, 3);
            d->cplsleak = (int)get(b, 3);
        } else if (blk == 0) {
            return -1;
        }
    }
    if (get1(b)) {                    /* delta bit allocation */
        int first = d->cplinu ? CPL : 1;
        for (int ch = first; ch <= nf; ch++) {
            d->deltbae[ch] = (int)get(b, 2);
            if (d->deltbae[ch] == 3)
                return -1;
        }
        for (int ch = first; ch <= nf; ch++)
            if (d->deltbae[ch] == 1) {
                d->deltnseg[ch] = (int)get(b, 3) + 1;
                for (int s = 0; s < d->deltnseg[ch]; s++) {
                    d->deltoffst[ch][s] = (int)get(b, 5);
                    d->deltlen[ch][s] = (int)get(b, 4);
                    d->deltba[ch][s] = (int)get(b, 3);
                }
            }
    } else if (blk == 0) {
        for (int ch = 0; ch < NCH; ch++)
            d->deltbae[ch] = 2;
    }
    if (get1(b)) {                    /* skip field */
        int n = (int)get(b, 9);
        b->pos += 8u * (uint32_t)n;
    }
    for (int ch = d->cplinu ? CPL : 1; ch <= nch; ch++)
        bit_alloc(d, ch);

    /* mantissas (5.4.3.61): each channel, the coupling channel after the first coupled one */
    grp g[6];
    memset(g, 0, sizeof g);
    int got_cpl = 0;
    for (int ch = 1; ch <= nch; ch++) {
        mantissas(d, b, ch, g);
        int end = d->endmant[ch];
        if (ch <= nf && d->cplinu && d->chincpl[ch]) {
            if (!got_cpl) {
                mantissas(d, b, CPL, g);
                got_cpl = 1;
            }
            /* decouple (7.4.3) */
            int bin = d->strtmant[CPL];
            end = d->endmant[CPL];
            for (int bnd = 0; bnd < d->ncplbnd; bnd++) {
                int bend = bin + d->cplbndsz[bnd];
                for (; bin < bend; bin++)
                    d->coef[ch][bin] = 0;
                bin = bend;
            }
        }
        for (int k = end; k < 256; k++)
            d->coef[ch][k] = 0;
    }
    if (d->cplinu) {
        for (int ch = 1; ch <= nf; ch++) {
            if (!d->chincpl[ch])
                continue;
            int bin = d->strtmant[CPL];
            for (int bnd = 0; bnd < d->ncplbnd; bnd++) {
                int bend = bin + d->cplbndsz[bnd];
                float co = d->cplco[ch][bnd];
                if (ch == 2 && d->acmod == 2 && d->phsflg[bnd])
                    co = -co;
                for (; bin < bend; bin++) {
                    /* coupled channels without dither get no noise where the coupling
                       channel has no bits */
                    if (!d->dithflag[ch] && !d->bap[CPL][bin])
                        d->coef[ch][bin] = 0;
                    else
                        d->coef[ch][bin] = d->coef[CPL][bin] * co;
                }
            }
        }
    }
    /* rematrixing (7.5) */
    if (d->acmod == 2) {
        int end = d->endmant[1] < d->endmant[2] ? d->endmant[1] : d->endmant[2];
        for (int r = 0; r < d->nrematbd; r++) {
            if (!d->rematflg[r])
                continue;
            int bend = remat_band[r + 1] < end ? remat_band[r + 1] : end;
            for (int i = remat_band[r]; i < bend; i++) {
                float l = d->coef[1][i], rr = d->coef[2][i];
                d->coef[1][i] = l + rr;
                d->coef[2][i] = l - rr;
            }
        }
    }
    /* scaling, inverse transform, overlap (7.9) */
    for (int ch = 1; ch <= nch; ch++) {
        float gain = 2.0f * d->dynrng[d->acmod == 0 && ch == 2 ? 1 : 0];
        float *c = d->coef[ch], h[256], x[128];
        float *o = out[ch - 1] + blk * 256;
        for (int k = 0; k < 256; k++)
            c[k] *= gain;
        if (ch <= nf && d->blksw[ch]) {
            for (int k = 0; k < 128; k++)
                x[k] = c[2 * k];
            imdct_half(h, x, 128);
            window_overlap(o, d->delay[ch - 1], h);
            for (int k = 0; k < 128; k++)
                x[k] = c[2 * k + 1];
            imdct_half(d->delay[ch - 1], x, 128);
        } else {
            imdct_half(h, c, 256);
            window_overlap(o, d->delay[ch - 1], h);
            memcpy(d->delay[ch - 1], h + 128, sizeof d->delay[0]);
        }
    }
    return 0;
}

int ac3dec_decode(ac3dec *d, const uint8_t *frame, uint32_t size, float *out[AC3_MAX_CHANNELS])
{
    ac3_info info;
    br b;

    if (ac3_parse_info(frame, size, &info) < 0 || info.frame_size > size)
        goto bad;
    b.p = frame;
    b.end = info.frame_size * 8;
    if (bsi(d, &b) < 0)
        goto bad;
    for (int blk = 0; blk < 6; blk++) {
        if (audio_block(d, &b, blk, out) < 0)
            goto bad;
        if (b.pos > b.end)
            goto bad;
    }
    return d->nch;
bad:
    for (int ch = 0; ch < AC3_MAX_CHANNELS; ch++)
        if (out[ch])
            memset(out[ch], 0, sizeof(float) * AC3_FRAME_SAMPLES);
    memset(d->delay, 0, sizeof d->delay);
    return -1;
}

void ac3dec_downmix(const ac3dec *d, float *const in[AC3_MAX_CHANNELS], float *left, float *right)
{
    float cl[5], cr[5], n0 = 0, n1 = 0;
    int nf = d->nf, acmod = d->acmod;

    for (int i = 0; i < nf; i++) {
        cl[i] = gain_levels[mix_default[acmod][i][0]];
        cr[i] = gain_levels[mix_default[acmod][i][1]];
    }
    if (acmod > 1 && (acmod & 1))
        cl[1] = cr[1] = gain_levels[d->cmix];
    if (acmod == 4 || acmod == 5) {
        int s = acmod - 2;
        cl[s] = cr[s] = gain_levels[d->smix] * 0.7071068f;
    }
    if (acmod == 6 || acmod == 7) {
        int s = acmod - 4;
        cl[s] = cr[s + 1] = gain_levels[d->smix];
    }
    for (int i = 0; i < nf; i++) {
        n0 += cl[i];
        n1 += cr[i];
    }
    for (int i = 0; i < nf; i++) {
        cl[i] /= n0;
        cr[i] /= n1;
    }
    for (int k = 0; k < AC3_FRAME_SAMPLES; k++) {
        float l = 0, r = 0;
        for (int i = 0; i < nf; i++) {
            l += cl[i] * in[i][k];
            r += cr[i] * in[i][k];
        }
        left[k] = l;
        right[k] = r;
    }
}

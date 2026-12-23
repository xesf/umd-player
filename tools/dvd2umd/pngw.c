/* A small PNG writer: see pngw.h. */
#include "pngw.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- deflate: RFC 1951, one block of fixed Huffman codes ---- */

typedef struct bits {
    uint8_t *p;
    size_t len, cap;
    uint32_t acc;
    int n;
} bits;

static void put_byte(bits *b, uint8_t v)
{
    if (b->len == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 4096;
        b->p = realloc(b->p, b->cap);
    }
    b->p[b->len++] = v;
}

static void put_bits(bits *b, uint32_t v, int n)
{
    b->acc |= v << b->n;
    b->n += n;
    while (b->n >= 8) {
        put_byte(b, (uint8_t)b->acc);
        b->acc >>= 8;
        b->n -= 8;
    }
}

/* Huffman codes go most significant bit first. */
static void put_code(bits *b, uint32_t code, int n)
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++)
        r |= (code >> i & 1) << (n - 1 - i);
    put_bits(b, r, n);
}

static void put_symbol(bits *b, int s)
{
    if (s < 144)
        put_code(b, 0x30 + (uint32_t)s, 8);
    else if (s < 256)
        put_code(b, 0x190 + (uint32_t)(s - 144), 9);
    else if (s < 280)
        put_code(b, (uint32_t)(s - 256), 7);
    else
        put_code(b, 0xC0 + (uint32_t)(s - 280), 8);
}

static void put_match(bits *b, int len, int dist)
{
    static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                       67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11,
                                     12, 12, 13, 13};
    int l = 28, d = 29;
    while (lbase[l] > len)
        l--;
    while (dbase[d] > dist)
        d--;
    put_symbol(b, 257 + l);
    put_bits(b, (uint32_t)(len - lbase[l]), lext[l]);
    put_code(b, (uint32_t)d, 5);
    put_bits(b, (uint32_t)(dist - dbase[d]), dext[d]);
}

#define HASH_SIZE 32768

static uint32_t hash3(const uint8_t *p)
{
    return ((uint32_t)p[0] << 16 ^ (uint32_t)p[1] << 8 ^ p[2]) * 2654435761u >> 17;
}

uint8_t *pngw_zlib(const uint8_t *d, uint32_t n, size_t *out)
{
    bits b = {0};
    int32_t *head = malloc(HASH_SIZE * sizeof(int32_t)), *prev = malloc((n + 1) * sizeof(int32_t));
    uint32_t a = 1, c = 0;

    if (!head || !prev) {
        free(head);
        free(prev);
        return NULL;
    }
    memset(head, 0xFF, HASH_SIZE * sizeof(int32_t));
    put_byte(&b, 0x78);
    put_byte(&b, 0xDA);
    put_bits(&b, 1, 1);
    put_bits(&b, 1, 2);
    for (uint32_t i = 0; i < n;) {
        int best = 0, dist = 0;
        if (i + 3 <= n) {
            int32_t k = head[hash3(d + i)];
            int max = n - i < 258 ? (int)(n - i) : 258;
            for (int tries = 0; k >= 0 && i - (uint32_t)k <= 32768 && tries < 128; tries++, k = prev[k]) {
                int l = 0;
                while (l < max && d[(uint32_t)k + (uint32_t)l] == d[i + (uint32_t)l])
                    l++;
                if (l > best) {
                    best = l;
                    dist = (int)(i - (uint32_t)k);
                    if (l == max)
                        break;
                }
            }
        }
        int step = best >= 3 ? best : 1;
        if (best >= 3)
            put_match(&b, best, dist);
        else
            put_symbol(&b, d[i]);
        for (int s = 0; s < step; s++, i++)
            if (i + 3 <= n) {
                uint32_t h = hash3(d + i);
                prev[i] = head[h];
                head[h] = (int32_t)i;
            }
    }
    put_symbol(&b, 256);
    if (b.n)
        put_bits(&b, 0, 8 - b.n);
    for (uint32_t i = 0; i < n; i++) {
        a = (a + d[i]) % 65521;
        c = (c + a) % 65521;
    }
    put_byte(&b, (uint8_t)(c >> 8));
    put_byte(&b, (uint8_t)c);
    put_byte(&b, (uint8_t)(a >> 8));
    put_byte(&b, (uint8_t)a);
    free(head);
    free(prev);
    *out = b.len;
    return b.p;
}

/* ---- PNG ---- */

static uint32_t crc32_of(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint8_t *chunk(uint8_t *p, const char *type, const uint8_t *data, size_t n)
{
    put32(p, (uint32_t)n);
    memcpy(p + 4, type, 4);
    if (n)
        memcpy(p + 8, data, n);
    put32(p + 8 + n, crc32_of(p + 4, n + 4));
    return p + 12 + n;
}

typedef struct colour {
    uint8_t c[4];
    uint32_t count;
} colour;

static int colour_dist(const uint8_t *a, const uint8_t *b)
{
    /* on premultiplied colours: a clear pixel's colour does not matter */
    int d = 0;
    for (int k = 0; k < 3; k++) {
        int v = (a[k] * a[3] - b[k] * b[3]) / 255;
        d += v * v;
    }
    return d + 2 * (a[3] - b[3]) * (a[3] - b[3]);
}

/* Picks up to max colours: the most used one, then each time the colour whose pixels are worst
   off with those picked. */
static int pick_palette(colour *col, int n, int max, uint8_t pal[16][4])
{
    int np = 0, *best = malloc(sizeof(int) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++)
        best[i] = 1 << 28;
    while (np < max) {
        int pick = -1;
        double worst = 0;
        for (int i = 0; i < n; i++) {
            double err = (double)best[i] * col[i].count;
            if (err > worst) {
                worst = err;
                pick = i;
            }
        }
        if (pick < 0)
            break;
        memcpy(pal[np++], col[pick].c, 4);
        for (int i = 0; i < n; i++) {
            int d = colour_dist(col[i].c, pal[np - 1]);
            if (d < best[i])
                best[i] = d;
        }
    }
    free(best);
    return np;
}

uint8_t *pngw_16(const uint8_t *rgba, int w, int h, uint32_t *size) { return pngw_few(rgba, w, h, 16, size); }

uint8_t *pngw_few(const uint8_t *rgba, int w, int h, int max, uint32_t *size)
{
    enum { TABLE = 1 << 14 };
    colour *col = calloc(TABLE, sizeof(colour));
    int16_t *slot = malloc(TABLE * sizeof(int16_t));
    int n = 0, np, shift = 0;
    uint8_t pal[16][4], plte[48], trns[16], ihdr[13], *raw, *z, *out, *p;
    size_t stride = (size_t)(w + 1) / 2, zlen;

    if (!col || !slot) {
        free(col);
        free(slot);
        return NULL;
    }
    /* Every colour once; with too many, in coarser steps. */
    for (;; shift++) {
        n = 0;
        memset(slot, 0xFF, TABLE * sizeof(int16_t));
        for (int i = 0; i < w * h && n >= 0; i++) {
            uint8_t c[4];
            uint32_t v, k;
            memcpy(c, rgba + (size_t)i * 4, 4);
            if (shift)
                for (int j = 0; j < 4; j++) {
                    int s = c[j] >> shift << shift;
                    c[j] = (uint8_t)(s | s >> (8 - shift));
                }
            if (c[3] == 0)
                memset(c, 0, 4);
            v = (uint32_t)c[0] << 24 | (uint32_t)c[1] << 16 | (uint32_t)c[2] << 8 | c[3];
            k = v * 2654435761u >> 18;
            while (slot[k] >= 0 && memcmp(col[slot[k]].c, c, 4) != 0)
                k = (k + 1) & (TABLE - 1);
            if (slot[k] < 0) {
                if (n >= 1024 && shift < 5) {
                    n = -1;
                    break;
                }
                if (n >= TABLE / 2)
                    continue;
                slot[k] = (int16_t)n;
                memcpy(col[n].c, c, 4);
                col[n++].count = 0;
            }
            col[slot[k]].count++;
        }
        if (n >= 0)
            break;
    }
    np = pick_palette(col, n, max, pal);
    if (np == 0) {
        memset(pal, 0, sizeof(pal));
        np = 1;
    }
    raw = calloc((stride + 1) * (size_t)h, 1);
    {
        uint8_t last[4] = {1, 2, 3, 0};
        int li = -1;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const uint8_t *s = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4;
                if (li < 0 || memcmp(s, last, 4) != 0) {
                    int bd = 1 << 30;
                    memcpy(last, s, 4);
                    li = 0;
                    for (int k = 0; k < np; k++) {
                        int d = colour_dist(s, pal[k]);
                        if (d < bd) {
                            bd = d;
                            li = k;
                        }
                    }
                }
                raw[(stride + 1) * (size_t)y + 1 + (size_t)x / 2] |= (uint8_t)(x & 1 ? li : li << 4);
            }
    }
    free(col);
    free(slot);
    z = pngw_zlib(raw, (uint32_t)((stride + 1) * (size_t)h), &zlen);
    free(raw);
    if (!z)
        return NULL;
    for (int k = 0; k < np; k++) {
        memcpy(plte + 3 * k, pal[k], 3);
        trns[k] = pal[k][3];
    }
    put32(ihdr, (uint32_t)w);
    put32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 4;
    ihdr[9] = 3;
    ihdr[10] = ihdr[11] = ihdr[12] = 0;
    out = malloc(8 + 25 + 12 + 48 + 12 + 16 + 12 + zlen + 12);
    if (out) {
        memcpy(out, "\x89PNG\r\n\x1A\n", 8);
        p = chunk(out + 8, "IHDR", ihdr, 13);
        p = chunk(p, "PLTE", plte, (size_t)np * 3);
        p = chunk(p, "tRNS", trns, (size_t)np);
        p = chunk(p, "IDAT", z, zlen);
        p = chunk(p, "IEND", NULL, 0);
        *size = (uint32_t)(p - out);
    }
    free(z);
    return out;
}

uint8_t *pngw_scale(const uint8_t *src, int w, int h, double x0, double y0, double x1, double y1, int dw, int dh)
{
    uint8_t *out = calloc((size_t)dw * (size_t)dh, 4);
    double sx = w / (x1 - x0), sy = h / (y1 - y0);

    if (!out)
        return NULL;
    for (int y = 0; y < dh; y++) {
        double v0 = (y - y0) * sy, v1 = (y + 1 - y0) * sy;
        for (int x = 0; x < dw; x++) {
            double u0 = (x - x0) * sx, u1 = (x + 1 - x0) * sx, sum[4] = {0, 0, 0, 0};
            double cx = (u0 + u1) / 2, cy = (v0 + v1) / 2, uu0 = u0, uu1 = u1, vv0 = v0, vv1 = v1;
            /* at least one source pixel wide: linear between pixels when enlarging */
            if (u1 - u0 < 1) {
                uu0 = cx - 0.5;
                uu1 = cx + 0.5;
            }
            if (v1 - v0 < 1) {
                vv0 = cy - 0.5;
                vv1 = cy + 0.5;
            }
            for (int j = (int)floor(vv0); j < vv1; j++) {
                double wy = fmin(j + 1, vv1) - fmax(j, vv0);
                if (j < 0 || j >= h || wy <= 0)
                    continue;
                for (int i = (int)floor(uu0); i < uu1; i++) {
                    double wt = (fmin(i + 1, uu1) - fmax(i, uu0)) * wy;
                    const uint8_t *s = src + ((size_t)j * (size_t)w + (size_t)i) * 4;
                    if (i < 0 || i >= w || wt <= 0)
                        continue;
                    for (int k = 0; k < 3; k++)
                        sum[k] += wt * s[k] * s[3];
                    sum[3] += wt * s[3];
                }
            }
            if (sum[3] > 0) {
                uint8_t *o = out + ((size_t)y * (size_t)dw + (size_t)x) * 4;
                double a = sum[3] / ((uu1 - uu0) * (vv1 - vv0));
                for (int k = 0; k < 3; k++)
                    o[k] = (uint8_t)(sum[k] / sum[3] + 0.5);
                o[3] = (uint8_t)(a + 0.5);
            }
        }
    }
    return out;
}

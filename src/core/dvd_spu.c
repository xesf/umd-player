#include "dvd_spu.h"

#include <stdlib.h>
#include <string.h>

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

uint32_t dvd_spu_size(const uint8_t *p, uint32_t len)
{
    return len >= 2 ? be16(p) : 0;
}

typedef struct nib { const uint8_t *p; uint32_t pos, end; } nib;   /* in nibbles */

static int get_nib(nib *n)
{
    if (n->pos >= n->end)
        return 0;
    int v = n->p[n->pos >> 1];
    v = n->pos & 1 ? v & 15 : v >> 4;
    n->pos++;
    return v;
}

/* One line: runs of 4, 8, 12 or 16 bits, the run length above the 2-bit colour; a run of 0
   fills the rest of the line. Each line starts on a byte. */
static void rle_line(nib *n, uint8_t *dst, int w)
{
    int x = 0;
    while (x < w && n->pos < n->end) {
        int v = get_nib(n);
        if (v < 0x4) {
            v = v << 4 | get_nib(n);
            if (v < 0x10) {
                v = v << 4 | get_nib(n);
                if (v < 0x40)
                    v = v << 4 | get_nib(n);
            }
        }
        int run = v >> 2, c = v & 3;
        if (run == 0 || x + run > w)
            run = w - x;
        memset(dst + x, c, (size_t)run);
        x += run;
    }
    n->pos = (n->pos + 1) & ~1u;
}

static void ycrcb_to_rgb(uint32_t e, uint8_t *rgb)
{
    int y = (int)(e >> 16 & 255) - 16, cr = (int)(e >> 8 & 255) - 128, cb = (int)(e & 255) - 128;
    int r = (298 * y + 409 * cr + 128) >> 8;
    int g = (298 * y - 100 * cb - 208 * cr + 128) >> 8;
    int b = (298 * y + 516 * cb + 128) >> 8;
    rgb[0] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
    rgb[1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
    rgb[2] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
}

static int decode(const uint8_t *u, uint32_t size, const uint32_t palette[16], dvd_spu *out, int menu)
{
    uint32_t dcsq, top = 0, bottom = 0;
    int color[4] = { 0, 1, 2, 3 }, alpha[4] = { 0, 15, 15, 15 };
    int x1 = 0, x2 = -1, y1 = 0, y2 = -1, have_area = 0, have_offsets = 0;

    memset(out, 0, sizeof *out);
    out->stop = UINT32_MAX;
    if (size < 4 || be16(u) > size)
        return -1;
    size = be16(u);
    dcsq = be16(u + 2);
    /* Control sequences: delay (1024 ticks of 90 kHz), offset of the next, then commands. */
    for (int seqs = 0; dcsq + 4 <= size && seqs < 32; seqs++) {
        uint32_t delay = (uint32_t)be16(u + dcsq) * 1024, next = be16(u + dcsq + 2), q = dcsq + 4;
        int end = 0;
        while (q < size && !end) {
            switch (u[q++]) {
            case 0x00: out->forced = 1; out->start = delay; break;   /* FSTA_DSP */
            case 0x01: out->start = delay; break;                     /* STA_DSP */
            case 0x02: out->stop = delay; break;                      /* STP_DSP */
            case 0x03:                                                /* SET_COLOR */
                if (q + 2 > size) return -1;
                color[3] = u[q] >> 4; color[2] = u[q] & 15; color[1] = u[q + 1] >> 4; color[0] = u[q + 1] & 15;
                q += 2;
                break;
            case 0x04:                                                /* SET_CONTR */
                if (q + 2 > size) return -1;
                alpha[3] = u[q] >> 4; alpha[2] = u[q] & 15; alpha[1] = u[q + 1] >> 4; alpha[0] = u[q + 1] & 15;
                q += 2;
                break;
            case 0x05:                                                /* SET_DAREA */
                if (q + 6 > size) return -1;
                x1 = u[q] << 4 | u[q + 1] >> 4;
                x2 = (u[q + 1] & 15) << 8 | u[q + 2];
                y1 = u[q + 3] << 4 | u[q + 4] >> 4;
                y2 = (u[q + 4] & 15) << 8 | u[q + 5];
                have_area = 1;
                q += 6;
                break;
            case 0x06:                                                /* SET_DSPXA */
                if (q + 4 > size) return -1;
                top = be16(u + q);
                bottom = be16(u + q + 2);
                have_offsets = 1;
                q += 4;
                break;
            case 0x07:                                                /* CHG_COLCON: skip it */
                if (q + 2 > size) return -1;
                q += be16(u + q);
                break;
            case 0xFF:
                end = 1;
                break;
            default:
                end = 1;                                              /* unknown: stop reading */
                break;
            }
        }
        if (next == dcsq || next >= size)
            break;
        dcsq = next;
    }
    if (!have_area || !have_offsets || x2 < x1 || y2 < y1)
        return -1;
    int w = x2 - x1 + 1, h = y2 - y1 + 1;
    if (w > 1920 || h > 1152 || top >= size || bottom >= size)
        return -1;

    uint8_t *idx = malloc((size_t)w * (size_t)h);
    out->rgba = malloc((size_t)w * (size_t)h * 4);
    if (!idx || !out->rgba) {
        free(idx);
        free(out->rgba);
        out->rgba = NULL;
        return -1;
    }
    nib fields[2] = { { u, top * 2, size * 2 }, { u, bottom * 2, size * 2 } };
    for (int y = 0; y < h; y++)
        rle_line(&fields[y & 1], idx + (size_t)y * (size_t)w, w);

    uint8_t lut[4][4];
    int visible = 0;
    for (int i = 0; i < 4; i++) {
        ycrcb_to_rgb(palette[color[i] & 15], lut[i]);
        lut[i][3] = (uint8_t)(alpha[i] * 17);
    }
    for (size_t k = 0; k < (size_t)w * (size_t)h; k++) {
        memcpy(out->rgba + k * 4, lut[idx[k]], 4);
        visible |= lut[idx[k]][3];
    }
    if (menu) {
        out->index = idx;
        for (int i = 0; i < 4; i++) {
            out->color[i] = (uint8_t)color[i];
            out->alpha[i] = (uint8_t)alpha[i];
        }
        out->x = x1;
        out->y = y1;
        out->w = w;
        out->h = h;
        return 0;
    }
    free(idx);
    if (!visible) {
        free(out->rgba);
        out->rgba = NULL;
        return -1;
    }
    /* Most units cover the whole picture: keep only the part with visible pixels. */
    int cx0 = w, cy0 = h, cx1 = -1, cy1 = -1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (out->rgba[((size_t)y * (size_t)w + (size_t)x) * 4 + 3]) {
                if (x < cx0) cx0 = x;
                if (x > cx1) cx1 = x;
                if (y < cy0) cy0 = y;
                if (y > cy1) cy1 = y;
            }
    int cw = cx1 - cx0 + 1, ch = cy1 - cy0 + 1;
    for (int y = 0; y < ch; y++)
        memmove(out->rgba + (size_t)y * (size_t)cw * 4, out->rgba + ((size_t)(cy0 + y) * (size_t)w + (size_t)cx0) * 4,
                (size_t)cw * 4);
    out->x = x1 + cx0;
    out->y = y1 + cy0;
    out->w = cw;
    out->h = ch;
    return 0;
}

int dvd_spu_decode(const uint8_t *u, uint32_t size, const uint32_t palette[16], dvd_spu *out)
{
    return decode(u, size, palette, out, 0);
}

int dvd_spu_decode_menu(const uint8_t *u, uint32_t size, const uint32_t palette[16], dvd_spu *out)
{
    return decode(u, size, palette, out, 1);
}

void dvd_spu_highlight(dvd_spu *s, const uint32_t palette[16], int x0, int y0, int x1, int y1,
                       const uint8_t color[4], const uint8_t alpha[4])
{
    uint8_t base[4][4], hl[4][4];
    if (!s->index || !s->rgba)
        return;
    for (int i = 0; i < 4; i++) {
        ycrcb_to_rgb(palette[s->color[i] & 15], base[i]);
        base[i][3] = (uint8_t)(s->alpha[i] * 17);
        ycrcb_to_rgb(palette[color[i] & 15], hl[i]);
        hl[i][3] = (uint8_t)((alpha[i] & 15) * 17);
    }
    for (int y = 0; y < s->h; y++)
        for (int x = 0; x < s->w; x++) {
            int vx = s->x + x, vy = s->y + y;
            int in = vx >= x0 && vx <= x1 && vy >= y0 && vy <= y1;
            size_t k = (size_t)y * (size_t)s->w + (size_t)x;
            memcpy(s->rgba + k * 4, in ? hl[s->index[k]] : base[s->index[k]], 4);
        }
}

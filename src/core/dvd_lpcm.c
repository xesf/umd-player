#include "dvd_lpcm.h"

#include <string.h>

/* The value of sample (k, c) of a group of two samples per channel, as 16 bits. A 20 or 24-bit
   group holds the top 16 bits of all its samples first, then their low bits, so the top bits
   are at the same place for every width. */
static int16_t sample(const uint8_t *g, int ch, int k, int c)
{
    int i = k * ch + c;
    return (int16_t)(g[2 * i] << 8 | g[2 * i + 1]);
}

int dvd_lpcm_decode(dvd_lpcm *s, const uint8_t *d, uint32_t n, int16_t *out, int max)
{
    if (n < 6)
        return 0;
    int bits = 16 + 4 * (d[4] >> 6), rate96 = (d[4] >> 4 & 3) == 1, ch = (d[4] & 7) + 1;
    if (bits > 24)
        return 0;
    uint32_t group = (uint32_t)(bits == 16 ? 4 : bits == 20 ? 5 : 6) * (uint32_t)ch;   /* 2 samples a channel */
    const uint8_t *q = d + 6;
    uint32_t len = n - 6;
    int frames = 0;
    uint8_t g[64];

    if (group > sizeof g)
        return 0;
    while (len + s->carry_len >= group) {
        const uint8_t *src;
        if (s->carry_len) {
            uint32_t take = group - s->carry_len;
            memcpy(g, s->carry, s->carry_len);
            memcpy(g + s->carry_len, q, take);
            q += take;
            len -= take;
            s->carry_len = 0;
            src = g;
        } else {
            src = q;
            q += group;
            len -= group;
        }
        for (int k = 0; k < 2; k++) {
            int32_t l = sample(src, ch, k, 0), r = sample(src, ch, k, ch > 1 ? 1 : 0);
            if (rate96) {
                if (!s->half) {
                    s->pend[0] = l;
                    s->pend[1] = r;
                    s->half = 1;
                    continue;
                }
                l = (l + s->pend[0]) / 2;
                r = (r + s->pend[1]) / 2;
                s->half = 0;
            }
            if (frames < max) {
                out[frames * 2] = (int16_t)l;
                out[frames * 2 + 1] = (int16_t)r;
                frames++;
            }
        }
    }
    memcpy(s->carry + s->carry_len, q, len);
    s->carry_len += len;
    return frames;
}

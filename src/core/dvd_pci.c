#include "dvd_pci.h"

#include <string.h>

#include "mpeg_ps.h"

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* SL_COLI nibbles: code 3 (emphasis 2), 2 (emphasis 1), 1 (pattern), 0 (background). */
static void nibbles(const uint8_t *p, uint8_t out[4])
{
    out[3] = p[0] >> 4;
    out[2] = p[0] & 15;
    out[1] = p[1] >> 4;
    out[0] = p[1] & 15;
}

int dvd_pci_parse(const uint8_t *s, dvd_hli *out)
{
    uint32_t pos = 0;
    ps_packet pk;
    while (pos < 2048 && ps_next(s, 2048, &pos, &pk) == PS_OK) {
        if (pk.stream_id != PS_STREAM_PRIVATE2 || pk.size < 0x3D4 || pk.data[0] != 0)
            continue;
        const uint8_t *pci = pk.data + 1;
        const uint8_t *h = pci + 0x60;
        memset(out, 0, sizeof *out);
        out->status = h[1] & 3;
        if (!out->status)
            return 0;
        out->start = be32(h + 2);
        out->end = be32(h + 6);
        out->select_end = be32(h + 10);
        out->first = h[0x10];
        out->count = h[0x11];
        if (out->count > DVD_MAX_BUTTONS)
            out->count = DVD_MAX_BUTTONS;
        out->force_select = h[0x14];
        out->force_action = h[0x15];
        for (int k = 0; k < 3; k++) {
            const uint8_t *c = h + 0x16 + 8 * k;
            nibbles(c, out->sel_color[k]);
            nibbles(c + 2, out->sel_alpha[k]);
            nibbles(c + 4, out->act_color[k]);
            nibbles(c + 6, out->act_alpha[k]);
        }
        /* Button groups (btn_md): up to 3 layouts of the same buttons. Each group's type is a
           set of flags: 1 a 16:9 screen, 2 letterbox, 4 pan and scan (both on a 4:3 screen),
           0 a 4:3 picture. The groups share the 36 slots evenly. The Vita's screen is 16:9: the
           group with flag 1, else one of type 0, else the first. (Mad Max: 0x2160, groups 1
           and 6; Star Wars: 0x2120 and 0x2140.) */
        int md = h[0x0E] << 8 | h[0x0F], groups = md >> 12 & 3, slot0 = 0;
        if (groups > 1) {
            int types[3] = { md >> 8 & 7, md >> 4 & 7, md & 7 }, pick = -1;
            for (int g = 0; g < groups && pick < 0; g++)
                if (types[g] & 1)
                    pick = g;
            for (int g = 0; g < groups && pick < 0; g++)
                if (types[g] == 0)
                    pick = g;
            slot0 = (pick < 0 ? 0 : pick) * (DVD_MAX_BUTTONS / groups);
            if (out->count > DVD_MAX_BUTTONS / groups)
                out->count = DVD_MAX_BUTTONS / groups;
        }
        for (int b = 0; b < out->count; b++) {
            const uint8_t *t = h + 0x2E + 18 * (slot0 + b);
            dvd_button *bt = &out->button[b];
            bt->scheme = t[0] >> 6;
            bt->x0 = (t[0] & 0x3F) << 4 | t[1] >> 4;
            bt->x1 = (t[1] & 3) << 8 | t[2];
            bt->auto_action = t[3] >> 6 == 1;
            bt->y0 = (t[3] & 0x3F) << 4 | t[4] >> 4;
            bt->y1 = (t[4] & 3) << 8 | t[5];
            bt->up = t[6] & 0x3F;
            bt->down = t[7] & 0x3F;
            bt->left = t[8] & 0x3F;
            bt->right = t[9] & 0x3F;
            memcpy(bt->cmd, t + 10, 8);
        }
        return 1;
    }
    return -1;
}

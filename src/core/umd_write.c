/* Writers for the UMD Video navigation files. See umd_write.h. */
#include "umd_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }
static void le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void le32(uint8_t *p, uint32_t v) { le16(p, v); le16(p + 2, v >> 16); }
static void put48(uint8_t *p, uint64_t v) { put16(p, (uint32_t)(v >> 32)); put32(p + 2, (uint32_t)v); }

#define CLP_STREAMS  0x30
#define CLP_STREAM   14                /* bytes per stream entry */
#define CLP_MAP      10
#define CLP_ENTRY    10

uint8_t *umd_write_clp(uint32_t start_pts, uint32_t end_pts, const umdv_stream *streams, int stream_count,
                       const umd_seek_list *video, const umd_clp_sub_map *subs, int sub_count,
                       uint32_t *size)
{
    uint32_t stream_len = 14 + CLP_STREAM * (uint32_t)stream_count;
    uint32_t seek = CLP_STREAMS + 4 + stream_len + 6;
    uint32_t maps = 1 + (uint32_t)sub_count, entries = video->count, total, off;
    uint8_t *b, *p;

    for (int i = 0; i < sub_count; i++)
        entries += subs[i].seek ? subs[i].seek->count : 0;
    total = seek + 4 + 4 + CLP_MAP * maps + CLP_ENTRY * entries;
    if ((b = calloc(1, total)) == NULL)
        return NULL;

    memcpy(b, "CLPI0088", 8);
    put32(b + 0x08, CLP_STREAMS);
    put32(b + 0x0C, seek);
    put32(b + 0x10, seek - 6);
    put32(b + 0x28, 4);                /* constant on every disc */
    put32(b + 0x2C, 0x100);

    p = b + CLP_STREAMS;
    put32(p, stream_len);
    put48(p + 4, start_pts);
    put48(p + 10, end_pts);
    put16(p + 16, (uint32_t)stream_count);
    p += 18;
    for (int i = 0; i < stream_count; i++, p += CLP_STREAM) {
        p[0] = streams[i].stream_id;
        p[1] = streams[i].sub_id;
        put16(p + 4, 8);
        memcpy(p + 6, streams[i].attr, 8);
    }
    put32(p, 2);                       /* an empty table before the seek table */
    p += 6;

    put32(p, total - seek - 4);
    put16(p + 4, 1);
    put16(p + 6, maps);
    off = 2 + CLP_MAP * maps;          /* entries count from the map count field */
    {
        uint8_t *map = p + 8, *ent = p + 6 + off;
        for (uint32_t m = 0; m < maps; m++, map += CLP_MAP) {
            const umd_seek_list *l = m == 0 ? video : subs[m - 1].seek;
            uint32_t n = l ? l->count : 0;
            map[0] = m == 0 ? 0xE0 : 0xBD;
            map[1] = m == 0 ? 0x00 : subs[m - 1].sub_id;
            put32(map + 2, n);
            put32(map + 6, off);
            for (uint32_t k = 0; k < n; k++, ent += CLP_ENTRY) {
                put16(ent, l->e[k].flags);
                put32(ent + 2, l->e[k].pts);
                put32(ent + 6, l->e[k].sector);
            }
            off += CLP_ENTRY * n;
        }
    }
    *size = total;
    return b;
}

/* ---- PLAYLIST.UMD ---- */

#define PL_TITLES     0x130
#define PL_ITEMS      0x310            /* the item table's offset in a title entry */
#define PL_ITEM_SIZE  26
#define PL_MARK_SIZE  40

/* Bytes 0x08-0x2F of the file and 0x08-0x35 of a title entry: the same on all 9 test discs. */
static const uint8_t pl_header[40] = {
    0x00, 0x00, 0x01, 0x30,                               /* 0x08: the title table's offset */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x01, 0x04, 0x00, 0x00, 0x00, 0x01                    /* 0x2A-0x2F */
};
static const uint8_t pl_title_fixed[46] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x00, 0x00, 0x02, 0xE8, 0x00, 0x00, 0x20, 0x04,      /* 0x24-0x2B; 0x28 holds the flags */
    0x08, 0x15, 0x23, 0x00, 0x00, 0x00, 0x00, 0x06, 0x09, 0x00
};

uint8_t *umd_write_playlist(const char *name, const umd_pl_title *titles, int title_count, uint32_t *size)
{
    uint32_t total = PL_TITLES + 6, pos;
    size_t nlen = strlen(name);
    uint8_t *b;

    if (nlen > 255)
        nlen = 255;
    for (int t = 0; t < title_count; t++)
        total += PL_ITEMS + 8 + PL_ITEM_SIZE * (uint32_t)titles[t].item_count + 6 + PL_MARK_SIZE * (uint32_t)titles[t].mark_count;
    if ((b = calloc(1, total)) == NULL)
        return NULL;
    memcpy(b, "UMDV0088", 8);
    memcpy(b + 8, pl_header, sizeof(pl_header));
    b[0x30] = (uint8_t)nlen;
    memcpy(b + 0x31, name, nlen);
    put32(b + PL_TITLES, total - PL_TITLES - 4);
    put16(b + PL_TITLES + 4, (uint32_t)title_count);
    pos = PL_TITLES + 6;
    for (int t = 0; t < title_count; t++) {
        const umd_pl_title *ti = &titles[t];
        uint8_t *e = b + pos;
        uint32_t marks = PL_ITEMS + 8 + PL_ITEM_SIZE * (uint32_t)ti->item_count;
        uint32_t len = marks + 6 + PL_MARK_SIZE * (uint32_t)ti->mark_count;
        size_t tlen = strlen(ti->name);
        uint8_t *p;

        if (tlen > 255)
            tlen = 255;
        put32(e, len - 4);
        put16(e + 4, PL_ITEMS);
        put16(e + 6, marks);
        memcpy(e + 8, pl_title_fixed, sizeof(pl_title_fixed));
        e[0x28] = ti->flags;
        e[0x36] = (uint8_t)tlen;
        memcpy(e + 0x37, ti->name, tlen);
        p = e + PL_ITEMS;
        put32(p, 4 + PL_ITEM_SIZE * (uint32_t)ti->item_count);
        put16(p + 6, (uint32_t)ti->item_count);
        p += 8;
        for (int i = 0; i < ti->item_count; i++, p += PL_ITEM_SIZE) {
            put32(p, PL_ITEM_SIZE - 4);
            put16(p + 4, 5);
            memcpy(p + 6, ti->items[i].clip, strnlen(ti->items[i].clip, 8));
            put48(p + 14, ti->items[i].start_pts);
            put48(p + 20, ti->items[i].end_pts);
        }
        put32(p, 2 + PL_MARK_SIZE * (uint32_t)ti->mark_count);
        put16(p + 4, (uint32_t)ti->mark_count);
        p += 6;
        for (int m = 0; m < ti->mark_count; m++, p += PL_MARK_SIZE) {
            const umd_pl_mark *mk = &ti->marks[m];
            size_t ml = strnlen(mk->name, 24);
            p[0] = mk->type;
            p[1] = (uint8_t)ml;
            put16(p + 2, mk->item);
            put48(p + 4, mk->pts);
            put32(p + 12, mk->data);
            memcpy(p + 16, mk->name, ml);
        }
        pos += len;
    }
    *size = total;
    return b;
}

/* ---- PARAM.SFO ---- */

uint8_t *umd_write_sfo(const umd_sfo_key *keys, int count, uint32_t *size)
{
    uint32_t key_table = 20 + 16 * (uint32_t)count, key_len = 0, data_len = 0, data_table, total;
    uint8_t *b;

    for (int i = 0; i < count; i++) {
        key_len += (uint32_t)strlen(keys[i].key) + 1;
        data_len += keys[i].str ? keys[i].max : 4;
    }
    data_table = key_table + ((key_len + 3) & ~3u);
    total = data_table + data_len;
    if ((b = calloc(1, total)) == NULL)
        return NULL;
    memcpy(b, "\0PSF", 4);
    le32(b + 4, 0x0101);
    le32(b + 8, key_table);
    le32(b + 12, data_table);
    le32(b + 16, (uint32_t)count);
    key_len = data_len = 0;
    for (int i = 0; i < count; i++) {
        uint8_t *e = b + 20 + 16 * i;
        size_t kl = strlen(keys[i].key) + 1;
        le16(e, key_len);
        memcpy(b + key_table + key_len, keys[i].key, kl);
        key_len += (uint32_t)kl;
        if (keys[i].str) {
            size_t sl = strlen(keys[i].str) + 1;
            if (sl > keys[i].max)
                sl = keys[i].max;
            le16(e + 2, 0x0204);
            le32(e + 4, (uint32_t)sl);
            le32(e + 8, keys[i].max);
            memcpy(b + data_table + data_len, keys[i].str, sl - 1);
        } else {
            le16(e + 2, 0x0404);
            le32(e + 4, 4);
            le32(e + 8, 4);
            le32(b + data_table + data_len, keys[i].num);
        }
        le32(e + 12, data_len);
        data_len += keys[i].str ? keys[i].max : 4;
    }
    *size = total;
    return b;
}

/* ---- UMD_DATA.BIN ---- */

int umd_write_umd_data(const char *short_title, const char *disc_id, uint8_t out[UMD_DATA_SIZE])
{
    size_t il = strlen(disc_id), tl = strlen(short_title);
    char line[35];

    if (il > 26)
        return -1;
    if (tl > 26 - il)
        tl = 26 - il;
    snprintf(line, sizeof(line), "%-*.*s|%s|0002|V", (int)(26 - il), (int)tl, short_title, disc_id);
    memset(out, 0, UMD_DATA_SIZE);
    memcpy(out, line, 34);
    out[UMD_DATA_SIZE - 1] = '|';
    return 0;
}

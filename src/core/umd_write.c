/* Writers for the UMD Video navigation files. See umd_write.h. */
#include "umd_write.h"

#include <stdlib.h>
#include <string.h>

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }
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

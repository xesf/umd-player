/* UMD Video .MPS muxer. The rules are in umd_mux.h and docs/formats/umd-video.md. */
#include "umd_mux.h"

#include <stdlib.h>
#include <string.h>

#define PACK           UMD_MUX_PACK
#define PACK_HEADER    14
#define PES_ROOM       (PACK - PACK_HEADER)        /* 2034: one PES packet, 6-byte start included */
#define MUX_RATE       25000                       /* 50-byte units a second: 10 Mbit/s */
#define PACK_TIME5     221184                      /* one pack at 10 Mbit/s, 1/5 of a 27 MHz tick */
#define VIDEO_LEAD     90000                       /* 1.0 s before the decoding time */
#define AUDIO_LEAD     38400                       /* 10 ATRAC3plus frames of 2048 samples at 48 kHz */
#define SUB_LEAD       90000
#define TS_GAP         45000                       /* a video time stamp at least every 0.5 s */
#define NAV_FIXED      22                          /* 0xBF packet body without its entries */
#define START_CODE     5                           /* 00 00 00 01 09: the access unit delimiter */
#define NO_TIME        UINT64_MAX

static const uint8_t system_header[18] = {
    0x00, 0x00, 0x01, 0xBB, 0x00, 0x0C,
    0x80, 0xC3, 0x51, 0x20, 0xE9, 0x7F, 0xB9, 0xE5, 0xC2, 0xBD, 0xE0, 0x90
};
static const uint8_t ext_video[3] = {0x1E, 0x65, 0xC2};   /* P-STD buffer: 1474 KB */
static const uint8_t ext_audio[3] = {0x1E, 0x60, 0x08};   /* 8 KB */
static const uint8_t ext_sub[3]   = {0x1E, 0x60, 0x80};   /* 128 KB */

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

void umd_put_ts(uint8_t *p, int prefix, uint64_t ts)
{
    p[0] = (uint8_t)(prefix << 4 | ((ts >> 29) & 0x0E) | 1);
    p[1] = (uint8_t)(ts >> 22);
    p[2] = (uint8_t)((ts >> 14) | 1);
    p[3] = (uint8_t)(ts >> 7);
    p[4] = (uint8_t)((ts << 1) | 1);
}

static void put_pack_header(uint8_t *p, uint64_t scr27)
{
    uint64_t base = scr27 / 300, ext = scr27 % 300;

    p[0] = 0; p[1] = 0; p[2] = 1; p[3] = 0xBA;
    p[4] = (uint8_t)(0x44 | ((base >> 27) & 0x38) | ((base >> 28) & 0x03));
    p[5] = (uint8_t)(base >> 20);
    p[6] = (uint8_t)(((base >> 12) & 0xF8) | 0x04 | ((base >> 13) & 0x03));
    p[7] = (uint8_t)(base >> 5);
    p[8] = (uint8_t)(((base << 3) & 0xF8) | 0x04 | ((ext >> 7) & 0x03));
    p[9] = (uint8_t)((ext << 1) | 1);
    p[10] = (uint8_t)(MUX_RATE >> 14);
    p[11] = (uint8_t)(MUX_RATE >> 6);
    p[12] = (uint8_t)((MUX_RATE << 2) | 3);
    p[13] = 0xF8;
}

/* Header data length for these fields, before stuffing. */
static uint32_t pes_hl(uint64_t pts, uint64_t dts, int ext)
{
    return (pts == NO_TIME ? 0 : (dts != NO_TIME && dts != pts ? 10 : 5)) + (ext ? 3 : 0);
}

/* Writes one PES packet header at p, for a packet with payload bytes after the header, in
   room bytes (the rest of the pack, 6-byte start code and length included). When the packet
   leaves fewer than 6 bytes, too few for a padding packet, the header takes them as stuffing.
   Returns the header size; *pad gets the bytes left for a padding packet (0 or at least 6). */
static uint32_t put_pes(uint8_t *p, uint8_t id, uint32_t room, uint64_t pts, uint64_t dts,
                        const uint8_t *ext, uint32_t payload, uint32_t *pad)
{
    uint32_t hl = pes_hl(pts, dts, ext != NULL), stuffing = 0, used = 9 + hl + payload;
    uint8_t flags = 0, *q;

    *pad = 0;
    if (used < room) {
        if (room - used < 6)
            stuffing = room - used;
        else
            *pad = room - used;
    }
    hl += stuffing;
    used += stuffing;
    if (pts != NO_TIME)
        flags = dts != NO_TIME && dts != pts ? 0xC0 : 0x80;
    if (ext)
        flags |= 0x01;
    p[0] = 0; p[1] = 0; p[2] = 1; p[3] = id;
    put16(p + 4, used - 6);
    p[6] = 0x80;
    p[7] = flags;
    p[8] = (uint8_t)hl;
    q = p + 9;
    if (flags & 0x80) {
        umd_put_ts(q, (flags & 0x40) ? 3 : 2, pts);
        q += 5;
        if (flags & 0x40) {
            umd_put_ts(q, 1, dts);
            q += 5;
        }
    }
    if (ext) {
        memcpy(q, ext, 3);
        q += 3;
    }
    memset(q, 0xFF, stuffing);
    return 9 + hl;
}

/* Fills the pack from pos with a padding packet (pos is the end, or at least 6 bytes before). */
static void pad_pack(uint8_t *pack, uint32_t pos)
{
    uint32_t left = PACK - pos;

    if (left == 0)
        return;
    pack[pos] = 0; pack[pos + 1] = 0; pack[pos + 2] = 1; pack[pos + 3] = 0xBE;
    put16(pack + pos + 4, left - 6);
    memset(pack + pos + 6, 0xFF, left - 6);
}

/* ---- queues ---- */

static int queue_push(umd_mux_queue *q, const uint8_t *data, uint32_t size, uint64_t pts)
{
    if (q->head > 0 && q->head >= q->len / 2) {     /* drop what was sent */
        memmove(q->buf, q->buf + q->head, q->len - q->head);
        q->len -= q->head;
        q->pos += q->head;
        q->head = 0;
    }
    if (q->len + size > q->cap) {
        uint32_t cap = q->cap ? q->cap : 64 * 1024;
        uint8_t *b;
        while (cap < q->len + size)
            cap *= 2;
        if ((b = realloc(q->buf, cap)) == NULL)
            return -1;
        q->buf = b;
        q->cap = cap;
    }
    if (q->mark_head > 0 && q->mark_head >= q->mark_count / 2) {
        memmove(q->marks, q->marks + q->mark_head, (q->mark_count - q->mark_head) * sizeof(q->marks[0]));
        q->mark_count -= q->mark_head;
        q->mark_head = 0;
    }
    if (q->mark_count == q->mark_cap) {
        uint32_t cap = q->mark_cap ? q->mark_cap * 2 : 256;
        struct umd_mux_mark *mk = realloc(q->marks, cap * sizeof(*mk));
        if (!mk)
            return -1;
        q->marks = mk;
        q->mark_cap = cap;
    }
    q->marks[q->mark_count].pos = q->pos + q->len;
    q->marks[q->mark_count].pts = pts;
    q->marks[q->mark_count].size = size;
    q->mark_count++;
    memcpy(q->buf + q->len, data, size);
    q->len += size;
    return 0;
}

static uint32_t queue_left(const umd_mux_queue *q) { return q->len - q->head; }

/* The first unit that starts in [head, head + span), or NULL. */
static const struct umd_mux_mark *queue_unit_from(const umd_mux_queue *q, uint32_t span)
{
    uint64_t from = q->pos + q->head;

    for (uint32_t i = q->mark_head; i < q->mark_count; i++) {
        if (q->marks[i].pos >= from + span)
            return NULL;
        if (q->marks[i].pos >= from)
            return &q->marks[i];
    }
    return NULL;
}

static void queue_consume(umd_mux_queue *q, uint32_t n)
{
    q->head += n;
    while (q->mark_head < q->mark_count &&
           q->marks[q->mark_head].pos + q->marks[q->mark_head].size <= q->pos + q->head)
        q->mark_head++;
}

static void queue_free(umd_mux_queue *q)
{
    free(q->buf);
    free(q->marks);
    memset(q, 0, sizeof(*q));
}

static int seek_add(umd_seek_list *l, uint16_t flags, uint64_t pts, uint32_t sector)
{
    if (l->count == l->cap) {
        uint32_t cap = l->cap ? l->cap * 2 : 1024;
        umd_seek_entry *e = realloc(l->e, cap * sizeof(*e));
        if (!e)
            return -1;
        l->e = e;
        l->cap = cap;
    }
    l->e[l->count].flags = flags;
    l->e[l->count].pts = (uint32_t)pts;
    l->e[l->count].sector = sector;
    l->count++;
    return 0;
}

/* ---- output ---- */

/* The pack to fill next: a slot of the GOP buffer while a GOP is being built, else m->tmp. */
static uint8_t *pack_slot(umd_mux *m)
{
    if (!m->buffering)
        return m->tmp;
    if (m->gop_packs == m->gop_cap) {
        uint32_t cap = m->gop_cap ? m->gop_cap * 2 : 512;
        uint8_t *g = realloc(m->gop, (size_t)cap * PACK);
        if (!g)
            return NULL;
        m->gop = g;
        m->gop_cap = cap;
    }
    return m->gop + (size_t)m->gop_packs * PACK;
}

static int pack_done(umd_mux *m)
{
    m->sector++;
    m->stats.packs++;
    if (m->buffering) {
        m->gop_packs++;
        return 0;
    }
    return m->write(m->user, m->tmp);
}

/* Writes the pack header for a packet released at release (90 kHz): the SCR moves on by one
   pack time, or to the release time when that is later. */
static void begin_pack(umd_mux *m, uint8_t *pack, uint64_t release)
{
    uint64_t want5 = release * 300 * 5;

    if (!m->started) {
        m->scr5 = want5;
        m->started = 1;
    } else {
        m->scr5 += PACK_TIME5;
        if (m->scr5 < want5)
            m->scr5 = want5;
    }
    put_pack_header(pack, m->scr5 / 5);
}

static uint64_t scr90(const umd_mux *m) { return m->scr5 / 1500; }

/* ---- audio and subtitles ---- */

/* The SCR (90 kHz) a pack sent now would get, before any wait for its release. */
static uint64_t next_scr90(const umd_mux *m) { return m->started ? (m->scr5 + PACK_TIME5) / 1500 : 0; }


static uint32_t audio_room(int ext) { return PES_ROOM - 9 - 5 - (ext ? 3 : 0) - 4; }

/* Release time of the track's next audio packet (90 kHz), or NO_TIME if it cannot be sent yet:
   nothing queued, or less than a packet before the clip's end. */
static uint64_t audio_release(const umd_mux *m, int t)
{
    const umd_mux_queue *q = &m->audio[t];
    uint32_t room = audio_room(!m->audio_ext[t]), left = queue_left(q);
    const struct umd_mux_mark *mk;

    if (left == 0)
        return NO_TIME;
    if ((mk = queue_unit_from(q, left < room ? left : room)) == NULL)
        return left < room && !m->ended ? NO_TIME : 0;    /* the tail of a frame: at once */
    /* Less than a packet waits for more frames, unless the first is due within a quarter of
       the lead: callers give audio at least 1 s ahead, so then the track has ended. */
    if (left < room && !m->ended && mk->pts > next_scr90(m) + AUDIO_LEAD / 4)
        return NO_TIME;
    return mk->pts > AUDIO_LEAD ? mk->pts - AUDIO_LEAD : 0;
}

static uint64_t sub_release(const umd_mux *m, int t)
{
    const umd_mux_queue *q = &m->sub[t];

    if (queue_left(q) == 0)
        return NO_TIME;
    if (m->sub_left[t] == 0) {          /* a unit starts at the head */
        uint64_t pts = q->marks[q->mark_head].pts;
        return pts > SUB_LEAD ? pts - SUB_LEAD : 0;
    }
    return 0;                           /* the rest of an open unit follows at once */
}

static int send_audio(umd_mux *m, int t, uint64_t release)
{
    umd_mux_queue *q = &m->audio[t];
    int ext = !m->audio_ext[t];
    uint32_t room = audio_room(ext), n = queue_left(q), hsize, pad;
    const struct umd_mux_mark *mk;
    uint8_t *pack = pack_slot(m), *p;

    if (!pack)
        return -1;
    if (n > room)
        n = room;
    mk = queue_unit_from(q, n);
    begin_pack(m, pack, release);
    hsize = put_pes(pack + PACK_HEADER, 0xBD, PES_ROOM, mk ? mk->pts : NO_TIME, NO_TIME,
                    ext ? ext_audio : NULL, 4 + n, &pad);
    p = pack + PACK_HEADER + hsize;
    p[0] = (uint8_t)t;
    p[1] = 0;
    put16(p + 2, mk ? (uint32_t)(mk->pos - (q->pos + q->head)) : 0xFFFF);
    memcpy(p + 4, q->buf + q->head, n);
    pad_pack(pack, PACK_HEADER + hsize + 4 + n);
    if (mk && mk->pts < scr90(m))
        m->stats.late_audio++;
    queue_consume(q, n);
    m->audio_ext[t] = 1;
    m->stats.audio_packs++;
    return pack_done(m);
}

static int send_sub(umd_mux *m, int t, uint64_t release)
{
    umd_mux_queue *q = &m->sub[t];
    int first = m->sub_left[t] == 0;
    uint32_t hdr = first ? 4 : 2, room, n, hsize, pad;
    uint64_t pts = NO_TIME;
    uint8_t *pack = pack_slot(m), *p;

    if (!pack)
        return -1;
    if (first) {
        const struct umd_mux_mark *mk = &q->marks[q->mark_head];
        m->sub_left[t] = mk->size;
        pts = mk->pts;
        if (seek_add(&m->sub_seek[t], 0, pts, m->sector) < 0)
            return -1;
    }
    room = PES_ROOM - 9 - pes_hl(pts, NO_TIME, first) - hdr;
    n = m->sub_left[t] < room ? m->sub_left[t] : room;
    begin_pack(m, pack, release);
    if (first && pts < scr90(m))
        m->stats.late_sub++;
    hsize = put_pes(pack + PACK_HEADER, 0xBD, PES_ROOM, pts, NO_TIME, first ? ext_sub : NULL, hdr + n, &pad);
    p = pack + PACK_HEADER + hsize;
    p[0] = (uint8_t)(0x80 + t);
    p[1] = 0;
    if (first)
        p[2] = p[3] = 0;
    memcpy(p + hdr, q->buf + q->head, n);
    pad_pack(pack, PACK_HEADER + hsize + hdr + n);
    queue_consume(q, n);
    m->sub_left[t] -= n;
    m->stats.sub_packs++;
    return pack_done(m);
}

/* Which of two packets goes first: among those already released at the next SCR, the one with
   the earlier deadline (its time stamp), so that audio with 0.43 s of lead is not held up by
   video with 1.0 s when the stream is busier than 10 Mbit/s; else the one released first.
   Returns 1 if a goes first; ties go to a. */
static int goes_first(const umd_mux *m, uint64_t a_rel, uint64_t a_dl, uint64_t b_rel, uint64_t b_dl)
{
    uint64_t now = next_scr90(m);
    int ar = a_rel <= now, br = b_rel <= now;

    if (ar && br)
        return a_dl <= b_dl;
    if (ar != br)
        return ar;
    return a_rel <= b_rel;
}

/* The audio or subtitle packet to send next, or 0 if none can go. */
static int next_other(const umd_mux *m, uint64_t *release, uint64_t *deadline, int *track)
{
    uint64_t best = NO_TIME, best_dl = NO_TIME, r;
    int kind = 0;

    for (int t = 0; t < UMD_MUX_AUDIO_TRACKS; t++)
        if (m->audio_on[t] && (r = audio_release(m, t)) != NO_TIME) {
            uint64_t dl = r ? r + AUDIO_LEAD : 0;
            if (best == NO_TIME || !goes_first(m, best, best_dl, r, dl)) {
                best = r; best_dl = dl; kind = 1; *track = t;
            }
        }
    for (int t = 0; t < UMD_MUX_SUB_TRACKS; t++)
        if (m->sub_on[t] && (r = sub_release(m, t)) != NO_TIME) {
            uint64_t dl = m->sub_left[t] ? 0 : r + SUB_LEAD;
            if (best == NO_TIME || !goes_first(m, best, best_dl, r, dl)) {
                best = r; best_dl = dl; kind = 2; *track = t;
            }
        }
    *release = best;
    *deadline = best_dl;
    return kind;
}

/* Sends the audio and subtitle packets released at or before limit (NO_TIME: all). */
static int send_others(umd_mux *m, uint64_t limit)
{
    uint64_t r, dl;
    int t, kind;

    while ((kind = next_other(m, &r, &dl, &t)) != 0 && (limit == NO_TIME || r <= limit))
        if ((kind == 1 ? send_audio(m, t, r) : send_sub(m, t, r)) < 0)
            return -1;
    return 0;
}

/* ---- video ---- */

int umd_mux_gop(umd_mux *m, const umd_mux_au *aus, int count)
{
    uint32_t nav_len = NAV_FIXED + 4 * (uint32_t)count, start;
    uint32_t refs[4] = {0, 0, 0, 0}, ref_count = 0;
    uint64_t first_release;
    int i = 0;                          /* access unit of the next video byte */
    uint32_t off = 0;                   /* its offset in that access unit */
    int first = 1;

    if (count <= 0 || nav_len - 6 > 0xFFFF)
        return -1;
    first_release = aus[0].dts > VIDEO_LEAD ? aus[0].dts - VIDEO_LEAD : 0;
    for (;;) {                                   /* packets before the navigation pack end the previous GOP */
        uint64_t orel, odl;
        int t, kind = next_other(m, &orel, &odl, &t);
        if (!kind || goes_first(m, first_release, aus[0].dts, orel, odl))
            break;
        if ((kind == 1 ? send_audio(m, t, orel) : send_sub(m, t, orel)) < 0)
            return -1;
    }
    start = m->sector;                           /* the navigation pack */
    m->buffering = 1;
    m->gop_packs = 0;
    memset(m->audio_ext, 0, sizeof(m->audio_ext));

    while (i < count) {
        uint64_t vrel, orel, odl, pts = NO_TIME, dts = NO_TIME;
        uint32_t room, hsize, pad, n, pos, start_in;
        int t, kind, s;
        uint8_t *pack, *p;

        /* Plan the packet: what goes before the video payload, its time stamp, its size. */
        pos = PACK_HEADER + (first ? sizeof(system_header) + 6 + nav_len : 0);
        s = off == 0 ? i : i + 1;
        start_in = off == 0 ? 0 : aus[i].size - off;
        if (first) {
            pts = aus[0].pts;
            dts = aus[0].dts;
        } else if (s < count && (off == 0 || off >= START_CODE) &&
                   start_in + START_CODE <= PACK - pos - 9 - pes_hl(aus[s].pts, aus[s].dts, 0) &&
                   (m->last_video_ts == NO_TIME || aus[s].dts >= m->last_video_ts + TS_GAP)) {
            /* A reader ties the time stamp to the first access unit whose start code begins in
               the packet, so no stamp when a start code crosses either end of the packet. */
            pts = aus[s].pts;
            dts = aus[s].dts;
        }
        room = PACK - pos - 9 - pes_hl(pts, dts, first);
        n = aus[i].size - off;          /* bytes left in the GOP, up to a packet */
        for (int k = i + 1; k < count && n < room; k++)
            n += aus[k].size;
        if (n > room)
            n = room;
        /* Released 1.0 s before the decoding time of the first access unit that starts in it,
           or of the one it continues: the discs never send an access unit that starts in a
           packet more than 1.0 s early. */
        vrel = aus[s < count && start_in < n ? s : i].dts;
        vrel = vrel > VIDEO_LEAD ? vrel - VIDEO_LEAD : 0;
        if (!first && (kind = next_other(m, &orel, &odl, &t)) != 0 && !goes_first(m, vrel, aus[i].dts, orel, odl)) {
            if ((kind == 1 ? send_audio(m, t, orel) : send_sub(m, t, orel)) < 0)
                return -1;
            continue;
        }
        if ((pack = pack_slot(m)) == NULL)
            return -1;
        begin_pack(m, pack, vrel);
        if ((int64_t)aus[i].dts - (int64_t)scr90(m) < m->stats.min_video_margin)
            m->stats.min_video_margin = (int64_t)aus[i].dts - (int64_t)scr90(m);
        if (aus[i].dts < scr90(m))
            m->stats.late_video++;
        if (first) {
            p = pack + PACK_HEADER;
            memcpy(p, system_header, sizeof(system_header));
            p += sizeof(system_header);
            p[0] = 0; p[1] = 0; p[2] = 1; p[3] = 0xBF;   /* the 0xBF packet, filled in below */
            put16(p + 4, nav_len);
        }
        hsize = put_pes(pack + pos, 0xE0, PACK - pos, pts, dts, first ? ext_video : NULL, n, &pad);
        if (pts != NO_TIME)
            m->last_video_ts = dts != NO_TIME ? dts : pts;
        p = pack + pos + hsize;
        while (n > 0) {
            uint32_t take = aus[i].size - off;
            if (take > n)
                take = n;
            memcpy(p, aus[i].data + off, take);
            p += take;
            n -= take;
            off += take;
            if (off == aus[i].size) {
                if (aus[i].ref && ref_count < 4)
                    refs[ref_count++] = m->sector - start;
                i++;
                off = 0;
            }
        }
        pad_pack(pack, (uint32_t)(p - pack));
        first = 0;
        m->stats.video_packs++;
        if (pack_done(m) < 0)
            return -1;
    }

    /* The navigation packet: the reference end packs and every access unit. */
    {
        uint8_t *nav = m->gop + PACK_HEADER + sizeof(system_header) + 6;
        for (uint32_t k = ref_count; k < 4; k++)
            refs[k] = ref_count ? refs[ref_count - 1] : 0;
        memset(nav, 0, nav_len);
        nav[0] = 0x01;
        nav[1] = 0xE0;
        for (int k = 0; k < 4; k++)
            put16(nav + 2 + 2 * k, refs[k]);
        put16(nav + 0x0E, 2 + 4 * (uint32_t)count);
        put16(nav + 0x10, (uint32_t)count);
        for (int k = 0; k < count; k++) {
            uint8_t *e = nav + 0x12 + 4 * k;
            e[0] = aus[k].pic_struct;
            e[1] = aus[k].ref ? 0x80 : 0x00;
            put16(e + 2, aus[k].size > 0xFFFF ? 0xFFFF : aus[k].size);
        }
    }
    {
        uint32_t kb = 2 * refs[3];
        if (seek_add(&m->video_seek, (uint16_t)(0xC000 | (kb > 0x3FFF ? 0x3FFF : kb)), aus[0].pts, start) < 0)
            return -1;
    }
    m->stats.nav_packs++;
    m->buffering = 0;
    for (uint32_t k = 0; k < m->gop_packs; k++)
        if (m->write(m->user, m->gop + (size_t)k * PACK) != 0)
            return -1;
    return 0;
}

/* ---- public ---- */

void umd_mux_init(umd_mux *m, umd_mux_write_fn write, void *user)
{
    memset(m, 0, sizeof(*m));
    m->write = write;
    m->user = user;
    m->last_video_ts = NO_TIME;
    m->stats.min_video_margin = INT64_MAX;
}

void umd_mux_free(umd_mux *m)
{
    for (int i = 0; i < UMD_MUX_AUDIO_TRACKS; i++)
        queue_free(&m->audio[i]);
    for (int i = 0; i < UMD_MUX_SUB_TRACKS; i++) {
        queue_free(&m->sub[i]);
        free(m->sub_seek[i].e);
    }
    free(m->video_seek.e);
    free(m->gop);
    memset(m, 0, sizeof(*m));
}

int umd_mux_audio(umd_mux *m, int track, const uint8_t *frame, uint32_t size, uint64_t pts)
{
    if (track < 0 || track >= UMD_MUX_AUDIO_TRACKS)
        return -1;
    m->audio_on[track] = 1;
    return queue_push(&m->audio[track], frame, size, pts);
}

int umd_mux_subtitle(umd_mux *m, int track, const uint8_t *unit, uint32_t size, uint64_t pts)
{
    track -= 0x80;
    if (track < 0 || track >= UMD_MUX_SUB_TRACKS)
        return -1;
    m->sub_on[track] = 1;
    return queue_push(&m->sub[track], unit, size, pts);
}

int umd_mux_finish(umd_mux *m)
{
    m->ended = 1;
    return send_others(m, NO_TIME);
}

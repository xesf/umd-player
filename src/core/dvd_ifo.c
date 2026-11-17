#include "dvd_ifo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IFO_MAX (4u * 1024 * 1024)

typedef struct ifo {
    uint8_t *p;
    uint32_t size;
} ifo;

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int ifo_load(iso_volume *v, const char *path, const char *magic, ifo *out)
{
    iso_entry e;

    out->p = NULL;
    if (iso_find(v, path, &e) < 0 || e.is_dir || e.size < 0x400 || e.size > IFO_MAX)
        return -1;
    out->p = malloc(e.size);
    if (!out->p)
        return -1;
    out->size = e.size;
    if (iso_read(v, &e, 0, out->p, e.size) != (int64_t)e.size || memcmp(out->p, magic, 12) != 0) {
        free(out->p);
        out->p = NULL;
        return -1;
    }
    return 0;
}

/* Checks that n bytes at off are inside the file. */
static int in(const ifo *f, uint32_t off, uint32_t n)
{
    return off <= f->size && n <= f->size - off;
}

static int bcd(uint8_t b) { return (b >> 4) * 10 + (b & 15); }

uint32_t dvd_bcd_time_ms(const uint8_t *p, uint8_t *fps)
{
    int rate = p[3] >> 6;    /* 1: 25 fps, 3: 29.97 fps */
    uint32_t ms = ((uint32_t)bcd(p[0]) * 3600 + (uint32_t)bcd(p[1]) * 60 + (uint32_t)bcd(p[2])) * 1000;
    uint32_t frames = (uint32_t)bcd(p[3] & 0x3F);

    if (fps)
        *fps = rate == 1 ? 25 : rate == 3 ? 30 : 0;
    if (rate == 1)
        ms += frames * 40;
    else if (rate == 3)
        ms += frames * 1001 / 30;
    return ms;
}

static void lang(char out[3], const uint8_t *p, int present)
{
    out[0] = out[1] = out[2] = 0;
    if (present && p[0] >= 'a' && p[0] <= 'z' && p[1] >= 'a' && p[1] <= 'z') {
        out[0] = (char)p[0];
        out[1] = (char)p[1];
    }
}

static int vts_parse(dvd_vts *t, iso_volume *v, int n, const ifo *f)
{
    static const uint16_t widths[4] = { 720, 704, 352, 352 };
    const uint8_t *a = f->p + 0x200;
    char path[32];
    iso_entry e;

    t->mpeg = (a[0] >> 6) == 0 ? 1 : 2;
    t->pal = (a[0] >> 4 & 3) == 1;
    t->wide = (a[0] >> 2 & 3) == 3;
    t->width = widths[a[1] >> 3 & 3];
    t->height = t->pal ? 576 : 480;
    if ((a[1] >> 3 & 3) == 3)
        t->height /= 2;
    t->letterboxed = a[1] >> 2 & 1;

    t->naudio = be16(f->p + 0x202);
    if (t->naudio > DVD_MAX_AUDIO)
        t->naudio = DVD_MAX_AUDIO;
    for (int i = 0; i < t->naudio; i++) {
        static const uint8_t codings[8] = { DVD_AUDIO_AC3, DVD_AUDIO_OTHER, DVD_AUDIO_MPEG1, DVD_AUDIO_MPEG2,
                                            DVD_AUDIO_LPCM, DVD_AUDIO_OTHER, DVD_AUDIO_DTS, DVD_AUDIO_OTHER };
        const uint8_t *p = f->p + 0x204 + 8 * i;
        dvd_audio *au = &t->audio[i];
        au->coding = codings[p[0] >> 5];
        au->channels = (uint8_t)((p[1] & 7) + 1);
        au->rate = (p[1] >> 4 & 3) == 1 ? 96000 : 48000;
        lang(au->lang, p + 2, (p[0] >> 2 & 3) == 1);
        au->ext = p[5];
    }
    t->nsubp = be16(f->p + 0x254);
    if (t->nsubp > DVD_MAX_SUBP)
        t->nsubp = DVD_MAX_SUBP;
    for (int i = 0; i < t->nsubp; i++) {
        const uint8_t *p = f->p + 0x256 + 6 * i;
        lang(t->subp[i].lang, p + 2, (p[0] & 3) == 1);
        t->subp[i].ext = p[5];
    }

    /* The title VOBs, VTS_xx_1.VOB to VTS_xx_9.VOB, follow each other on the disc. */
    t->vob_lba = 0;
    t->vob_sectors = 0;
    for (int part = 1; part <= 9; part++) {
        snprintf(path, sizeof path, "VIDEO_TS/VTS_%02d_%d.VOB", n, part);
        if (iso_find(v, path, &e) < 0)
            break;
        if (part == 1)
            t->vob_lba = e.lba;
        else if (e.lba != t->vob_lba + t->vob_sectors)
            return -1;
        t->vob_sectors += (e.size + UMD_SECTOR_SIZE - 1) / UMD_SECTOR_SIZE;
    }
    return 0;
}

/* Byte offset of PGC number pgcn (1-based) in the VTS IFO, or 0. */
static uint32_t pgc_offset(const ifo *f, uint32_t pgci, int pgcn)
{
    if (!in(f, pgci, 8) || pgcn < 1 || pgcn > be16(f->p + pgci))
        return 0;
    uint32_t sp = pgci + 8 + 8 * (uint32_t)(pgcn - 1);
    if (!in(f, sp, 8))
        return 0;
    uint32_t off = pgci + be32(f->p + sp + 4);
    return in(f, off, 0xEC) ? off : 0;
}

typedef struct cellmap {
    int pgcn;
    int base;        /* index of the PGC's first kept cell in the title's list */
    int ncells;      /* cells in the PGC, all angles */
    int *keep;       /* PGC cell (0-based) -> title cell index, the next kept one for skipped cells */
} cellmap;

static int add_pgc(dvd_title *t, const ifo *f, uint32_t pgc, cellmap *m)
{
    const uint8_t *g = f->p + pgc;
    int ncells = g[3];
    uint32_t cpb = pgc + be16(g + 0xE8);
    dvd_cell *cells;

    m->ncells = ncells;
    m->base = t->ncells;
    m->keep = calloc((size_t)ncells + 1, sizeof *m->keep);
    if (!m->keep || (ncells && !in(f, cpb, 24u * (uint32_t)ncells)))
        return -1;
    cells = realloc(t->cells, sizeof *cells * (size_t)(t->ncells + ncells));
    if (!cells)
        return -1;
    t->cells = cells;
    for (int i = 0; i < ncells; i++) {
        const uint8_t *c = f->p + cpb + 24 * (uint32_t)i;
        int block_mode = c[0] >> 6, block_type = c[0] >> 4 & 3;

        m->keep[i] = t->ncells;
        if (block_type == 1 && block_mode != 1) {  /* a later angle of an angle block */
            dvd_cell *d = t->ncells > m->base ? &t->cells[t->ncells - 1] : NULL;
            if (d && d->angles < 9) {
                d->angle[d->angles].first = be32(c + 8);
                d->angle[d->angles].last_vobu = be32(c + 0x10);
                d->angle[d->angles].last = be32(c + 0x14);
                d->angles++;
            }
            continue;
        }
        dvd_cell *d = &t->cells[t->ncells++];
        memset(d, 0, sizeof *d);
        d->ms = dvd_bcd_time_ms(c + 4, NULL);
        d->first = be32(c + 8);
        d->last_vobu = be32(c + 0x10);
        d->interleaved = c[0] >> 2 & 1;
        d->last = be32(c + 0x14);
        d->angles = 1;
        d->angle[0].first = d->first;
        d->angle[0].last = d->last;
        d->angle[0].last_vobu = d->last_vobu;
    }
    m->keep[ncells] = t->ncells;
    return 0;
}

static int title_parse(dvd_title *t, const dvd_vts *vts, const ifo *f, int ttn)
{
    uint32_t ptt = be32(f->p + 0xC8) * UMD_SECTOR_SIZE;
    uint32_t pgci = be32(f->p + 0xCC) * UMD_SECTOR_SIZE;
    uint32_t start, end, first_pgc = 0;
    cellmap maps[64];
    int nmaps = 0, ok = -1;

    if (!in(f, ptt, 8) || ttn < 1 || ttn > be16(f->p + ptt))
        return -1;
    start = ptt + be32(f->p + ptt + 8 + 4 * (uint32_t)(ttn - 1));
    end = ttn < be16(f->p + ptt) ? ptt + be32(f->p + ptt + 8 + 4 * (uint32_t)ttn)
                                 : ptt + be32(f->p + ptt + 4) + 1;
    if (end <= start || !in(f, start, end - start))
        return -1;
    t->nchapters = (int)((end - start) / 4);
    t->chapter_ms = calloc((size_t)t->nchapters, sizeof *t->chapter_ms);
    t->chapter_cell = calloc((size_t)t->nchapters, sizeof *t->chapter_cell);
    if (!t->chapter_ms || !t->chapter_cell)
        return -1;

    for (int i = 0; i < t->nchapters; i++) {
        int pgcn = be16(f->p + start + 4 * (uint32_t)i);
        int pgn = be16(f->p + start + 4 * (uint32_t)i + 2);
        uint32_t pgc = pgc_offset(f, pgci, pgcn);
        cellmap *m = NULL;

        if (!pgc)
            goto done;
        for (int k = 0; k < nmaps; k++)
            if (maps[k].pgcn == pgcn)
                m = &maps[k];
        if (!m) {
            if (nmaps == 64)
                goto done;
            m = &maps[nmaps++];
            m->pgcn = pgcn;
            m->keep = NULL;
            if (add_pgc(t, f, pgc, m) < 0)
                goto done;
            if (!first_pgc)
                first_pgc = pgc;
        }
        const uint8_t *g = f->p + pgc;
        uint32_t pmap = pgc + be16(g + 0xE6);
        if (pgn < 1 || pgn > g[2] || !in(f, pmap + (uint32_t)pgn - 1, 1))
            goto done;
        int cell = f->p[pmap + pgn - 1] - 1;    /* entry cell of the program, 0-based */
        if (cell < 0 || cell >= m->ncells)
            goto done;
        t->chapter_cell[i] = (uint32_t)m->keep[cell];
    }
    if (!first_pgc || t->ncells == 0)
        goto done;

    for (int i = 0; i < t->ncells; i++)
        t->ms += t->cells[i].ms;
    for (int i = 0; i < t->nchapters; i++) {
        uint32_t ms = 0;
        for (uint32_t c = 0; c < t->chapter_cell[i] && c < (uint32_t)t->ncells; c++)
            ms += t->cells[c].ms;
        t->chapter_ms[i] = ms;
    }

    /* Streams, palette, and frame rate come from the first program chain. */
    const uint8_t *g = f->p + first_pgc;
    dvd_bcd_time_ms(g + 4, &t->fps);
    for (int i = 0; i < DVD_MAX_AUDIO; i++) {
        uint16_t c = be16(g + 0x0C + 2 * i);
        int n = c >> 8 & 7;
        t->audio_id[i] = -1;
        if (!(c & 0x8000) || i >= vts->naudio)
            continue;
        switch (vts->audio[i].coding) {
        case DVD_AUDIO_AC3:   t->audio_id[i] = (int16_t)(0x80 + n); break;
        case DVD_AUDIO_DTS:   t->audio_id[i] = (int16_t)(0x88 + n); break;
        case DVD_AUDIO_LPCM:  t->audio_id[i] = (int16_t)(0xA0 + n); break;
        case DVD_AUDIO_MPEG1:
        case DVD_AUDIO_MPEG2: t->audio_id[i] = (int16_t)(0xC0 + n); break;
        default: break;
        }
    }
    for (int i = 0; i < DVD_MAX_SUBP; i++) {
        uint32_t c = be32(g + 0x1C + 4 * i);
        t->subp_id[i] = -1;
        if ((c & 0x80000000u) && i < vts->nsubp)
            t->subp_id[i] = (int16_t)(0x20 + (vts->wide ? c >> 16 & 31 : c >> 24 & 31));
    }
    for (int i = 0; i < 16; i++)
        t->palette[i] = be32(g + 0xA4 + 4 * i) & 0xFFFFFF;
    ok = 0;
done:
    for (int k = 0; k < nmaps; k++)
        free(maps[k].keep);
    return ok;
}

int dvd_detect(iso_volume *v)
{
    iso_entry e;
    return iso_find(v, "VIDEO_TS/VIDEO_TS.IFO", &e) == 0 && !e.is_dir;
}

int dvd_open(dvd_disc *d, iso_volume *v)
{
    ifo vmg, vtsi[100];
    uint32_t tt;
    int n;

    memset(d, 0, sizeof *d);
    memset(vtsi, 0, sizeof vtsi);
    if (ifo_load(v, "VIDEO_TS/VIDEO_TS.IFO", "DVDVIDEO-VMG", &vmg) < 0)
        return -1;
    tt = be32(vmg.p + 0xC4) * UMD_SECTOR_SIZE;
    if (!in(&vmg, tt, 8)) {
        free(vmg.p);
        return -1;
    }
    n = be16(vmg.p + tt);
    d->nvts = be16(vmg.p + 0x3E);
    if (d->nvts > 99)
        d->nvts = 99;
    d->titles = calloc((size_t)n + 1, sizeof *d->titles);
    d->vts = calloc((size_t)d->nvts + 1, sizeof *d->vts);
    if (!d->titles || !d->vts) {
        free(vmg.p);
        dvd_close(d);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        const uint8_t *e = vmg.p + tt + 8 + 12 * (uint32_t)i;
        int vn = e[6], ttn = e[7];
        dvd_title *t = &d->titles[d->ntitles];

        if (!in(&vmg, tt + 8 + 12 * (uint32_t)i, 12) || vn < 1 || vn > d->nvts)
            continue;
        if (!vtsi[vn].p) {
            char path[32];
            snprintf(path, sizeof path, "VIDEO_TS/VTS_%02d_0.IFO", vn);
            if (ifo_load(v, path, "DVDVIDEO-VTS", &vtsi[vn]) < 0 ||
                vts_parse(&d->vts[vn - 1], v, vn, &vtsi[vn]) < 0) {
                free(vtsi[vn].p);
                vtsi[vn].p = NULL;
                continue;
            }
        }
        memset(t, 0, sizeof *t);
        t->vts = vn - 1;
        t->angles = e[1] ? e[1] : 1;
        if (d->vts[vn - 1].vob_sectors == 0 || title_parse(t, &d->vts[vn - 1], &vtsi[vn], ttn) < 0) {
            free(t->cells);
            free(t->chapter_ms);
            free(t->chapter_cell);
            continue;
        }
        d->ntitles++;
    }
    free(vmg.p);
    for (int i = 0; i < 100; i++)
        free(vtsi[i].p);
    return d->ntitles > 0 ? 0 : -1;
}

void dvd_close(dvd_disc *d)
{
    for (int i = 0; i < d->ntitles; i++) {
        free(d->titles[i].cells);
        free(d->titles[i].chapter_ms);
        free(d->titles[i].chapter_cell);
    }
    free(d->titles);
    free(d->vts);
    memset(d, 0, sizeof *d);
}

void dvd_title_set_angle(dvd_title *t, int angle)
{
    for (int i = 0; i < t->ncells; i++) {
        dvd_cell *c = &t->cells[i];
        int k = angle >= 1 && angle <= c->angles ? angle - 1 : 0;
        c->first = c->angle[k].first;
        c->last = c->angle[k].last;
        c->last_vobu = c->angle[k].last_vobu;
    }
}

int dvd_longest_title(const dvd_disc *d)
{
    int best = -1;
    for (int i = 0; i < d->ntitles; i++)
        if (best < 0 || d->titles[i].ms > d->titles[best].ms)
            best = i;
    return best;
}

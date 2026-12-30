/* Converts one piece of the DVD into a UMD clip: see dvd2umd.h. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../../src/core/dvd_spu.h"
#include "../../src/core/h264.h"
#include "../../src/core/mpeg_ps.h"
#include "../../src/core/umd_mux.h"
#include "../../src/core/umd_write.h"
#include "../../src/core/umdv.h"
#include "dvd2umd.h"
#include "pngw.h"
#include "proc.h"

#define NO_TS UINT64_MAX
#define TS_MASK ((1ull << 33) - 1)
#define HOLD_FRAMES 12
#define DTS_DELAY 4505              /* DTS = the i-th smallest PTS - 4504.5, as on the discs */
#define AT3_FRAME 688               /* 129 kbit/s, config 0x4855 */
#define AT3_SAMPLES 2048
#define AT3_SKIP 3                  /* atracdenc's delay 4464 + 1680 samples of silence = 3 frames */
#define AT3_PAD 1680
#define PAL_SLOW "0.959040959"      /* 24000/1001 / 25 */
#define LONG_CLIP (10 * 60 * 25)    /* pictures: longer clips are sampled, not read whole */

/* A picture's length in quarters of a 90 kHz tick: on the DVD's clock, and on the UMD's. */
static uint32_t dvd_quarters(const clip *c)
{
    return c->rate == RATE_PAL ? 14400 : c->rate == RATE_VIDEO ? 12012 : 15015;
}

static uint32_t umd_quarters(const clip *c) { return c->rate == RATE_VIDEO ? 12012 : 15015; }

/* The time of picture k in title.vob. */
static uint64_t dvd_pts(const clip *c, uint64_t k) { return CLIP_START + (k * dvd_quarters(c) + 2) / 4; }

/* The pictures that ticks take, a part of one as a whole one. NTSC times are rounded, so there a
   rest of half a millisecond is none. */
static uint32_t dvd_pictures(const clip *c, uint64_t ticks)
{
    uint64_t q = ticks * 4, slack = c->rate == RATE_PAL ? 0 : 180, one = dvd_quarters(c);
    return (uint32_t)(((q > slack ? q - slack : 0) + one - 1) / one);
}

/* The display time of the k-th picture, rounded as the film discs round 3753.75 (90000, 93754,
   97508, 101261, ...). */
uint64_t frame_pts(const clip *c, uint64_t k) { return CLIP_START + (k * umd_quarters(c) + 2) / 4; }

double clip_seconds(const clip *c, uint32_t frames) { return (double)frames * umd_quarters(c) / 360000; }

void clip_path(const job *j, const clip *c, const char *file, char *out, size_t size)
{
    snprintf(out, size, "%s/%s%s%s", j->work, c->name, file[0] ? "/" : "", file);
}

int make_dir(const char *path)
{
    return mkdir(path, 0777) != 0 && errno != EEXIST ? -1 : 0;
}

static int exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && st.st_size > 0;
}

uint64_t file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
}

/* A step writes to <file>.part and renames it when it ends, so a finished file is complete. */
static void finish_file(const char *part, const char *path)
{
    if (rename(part, path) != 0)
        die("cannot rename", part);
}

/* ---- the VOB data, on one continuous clock ---- */

static uint64_t get_ts(const uint8_t *p)
{
    return (uint64_t)((p[0] >> 1) & 7) << 30 | (uint64_t)(p[1] << 7 | p[2] >> 1) << 15 | (uint64_t)(p[3] << 7 | p[4] >> 1);
}

/* The start and end times of the VOBU a navigation pack starts (its PCI), or NO_TS. */
static uint64_t nav_times(const uint8_t *s, uint64_t *end)
{
    uint32_t q;
    const uint8_t *pci;
    if (memcmp(s, "\0\0\1\xBA", 4) != 0)
        return NO_TS;
    q = 14 + (s[13] & 7);
    if (memcmp(s + q, "\0\0\1\xBB", 4) == 0)
        q += 6 + (uint32_t)(s[q + 4] << 8 | s[q + 5]);
    if (q + 0x20 > SECTOR || memcmp(s + q, "\0\0\1\xBF", 4) != 0 || s[q + 6] != 0)
        return NO_TS;
    pci = s + q + 7;
    *end = (uint64_t)pci[16] << 24 | (uint64_t)pci[17] << 16 | (uint64_t)pci[18] << 8 | pci[19];
    return (uint64_t)pci[12] << 24 | (uint64_t)pci[13] << 16 | (uint64_t)pci[14] << 8 | pci[15];
}

/* The interleaved unit a navigation pack starts (DSI sml_pbi): its last sector and the angle's
   next unit, relative to the pack. 0 when the pack is not in one. As in src/app/dvdplay.c. */
static int nav_ilvu(const uint8_t *s, uint32_t *end_rel, uint32_t *next_rel)
{
    uint32_t q = 0;
    ps_packet pk;
    while (q < SECTOR && ps_next(s, SECTOR, &q, &pk) == PS_OK) {
        const uint8_t *dsi;
        if (pk.stream_id != PS_STREAM_PRIVATE2 || pk.size < 0x30 || pk.data[0] != 1)
            continue;
        dsi = pk.data + 1;
        if (!(dsi[0x20] & 0x40))
            return 0;
        *end_rel = (uint32_t)dsi[0x22] << 24 | (uint32_t)dsi[0x23] << 16 | (uint32_t)dsi[0x24] << 8 | dsi[0x25];
        *next_rel = (uint32_t)dsi[0x26] << 24 | (uint32_t)dsi[0x27] << 16 | (uint32_t)dsi[0x28] << 8 | dsi[0x29];
        return 1;
    }
    return 0;
}

/* Moves every PES time stamp of a pack by offset. */
static void shift_pack(uint8_t *s, int64_t offset)
{
    uint32_t q;
    if (memcmp(s, "\0\0\1\xBA", 4) != 0 || (s[4] & 0xC0) != 0x40)
        return;
    q = 14 + (s[13] & 7);
    while (q + 9 <= SECTOR && s[q] == 0 && s[q + 1] == 0 && s[q + 2] == 1) {
        uint8_t sid = s[q + 3];
        uint32_t len = (uint32_t)(s[q + 4] << 8 | s[q + 5]);
        if ((sid == 0xBD || (sid >= 0xC0 && sid <= 0xEF)) && (s[q + 6] & 0xC0) == 0x80) {
            uint8_t flags = s[q + 7];
            if ((flags & 0x80) && q + 14 <= SECTOR)
                umd_put_ts(s + q + 9, flags & 0x40 ? 3 : 2, (uint64_t)((int64_t)get_ts(s + q + 9) + offset) & TS_MASK);
            if ((flags & 0x40) && q + 19 <= SECTOR)
                umd_put_ts(s + q + 14, 1, (uint64_t)((int64_t)get_ts(s + q + 14) + offset) & TS_MASK);
        }
        q += 6 + len;
    }
}

static void see_streams(clip *c, const uint8_t *s)
{
    uint32_t pos = 0;
    ps_packet pk;
    while (pos < SECTOR && ps_next(s, SECTOR, &pos, &pk) == PS_OK) {
        if (pk.stream_id >= 0xC0 && pk.stream_id < 0xC8)
            c->mpeg_seen |= 1u << (pk.stream_id & 7);
        if (pk.stream_id != PS_STREAM_PRIVATE1)
            continue;
        if (pk.sub_id >= 0x80 && pk.sub_id < 0x88)
            c->audio_seen |= 1u << (pk.sub_id & 7);
        else if (pk.sub_id >= 0x88 && pk.sub_id < 0x90)
            c->dts_seen |= 1u << (pk.sub_id & 7);
        else if (pk.sub_id >= 0xA0 && pk.sub_id < 0xA8)
            c->lpcm_seen |= 1u << (pk.sub_id & 7);
        else if (pk.sub_id >= 0x20 && pk.sub_id < 0x40)
            c->subs_seen |= 1ull << (pk.sub_id & 31);
    }
}

static int audio_present(const clip *c, int id)
{
    uint32_t m = id >= 0xC0 ? c->mpeg_seen : id >= 0xA0 ? c->lpcm_seen : id >= 0x88 ? c->dts_seen : c->audio_seen;
    return m >> (id & 7) & 1;
}

static int load_cells(const job *j, clip *c)
{
    char path[1200];
    unsigned long long subs;
    int n, lace;
    FILE *f;
    clip_path(j, c, "cells.txt", path, sizeof(path));
    if ((f = fopen(path, "r")) == NULL)
        return 0;
    if (fscanf(f, "%d %u %d %x %x %x %x %llx", &n, &c->frames, &lace, &c->audio_seen, &c->dts_seen, &c->lpcm_seen,
               &c->mpeg_seen, &subs) != 8 || n != c->ncells)
        die("the work folder is from another run: delete", path);
    c->subs_seen = subs;
    c->interlaced = lace & 1;
    c->rate = (clip_rate)(lace >> 1);
    for (int i = 0; i < n; i++) {
        unsigned first, last;
        if (fscanf(f, "%u %u %u %u", &first, &last, &c->cells[i].frame, &c->cells[i].frames) != 4 ||
            first != c->cells[i].first || last != c->cells[i].last)
            die("the work folder is from another run: delete", path);
    }
    fclose(f);
    return 1;
}

static void analyse(job *j, clip *c);

/* What an NTSC clip holds, from up to three samples of its cells. Film on a DVD has the flag
   "repeat first field" on every second picture; film that was made into video before has the
   repeated fields in the pictures, two in five (FFmpeg's idet counts them); the rest is video. */
static clip_rate ntsc_rate(job *j, const clip *c)
{
    enum { SAMPLE = 6000 };
    static uint8_t buf[SAMPLE * SECTOR];
    char path[1200], out[16384];
    long pictures = 0, flags = 0, fields = 0, repeated = 0;
    uint32_t total = 0;

    clip_path(j, c, "sample.vob", path, sizeof(path));
    for (int k = 0; k < c->ncells; k++)
        total += c->cells[k].last + 1 - c->cells[k].first;
    for (int part = 0; part < 3 && (part == 0 || total > 3 * SAMPLE); part++) {
        uint32_t skip = total > 3 * SAMPLE ? total / 10 * (part == 0 ? 2 : part == 1 ? 5 : 8) : 0, n = 0, last4 = 0xFFFFFFFF;
        char *argv[] = {"ffmpeg", "-nostdin", "-hide_banner", "-nostats", "-v", "info", "-i", path, "-map", "0:v:0",
                        "-vf", "idet", "-f", "null", "-", NULL};
        const char *m = NULL;
        long a = 0, b = 0, d = 0;
        FILE *f;
        for (int k = 0; k < c->ncells && n < SAMPLE; k++) {
            uint32_t size = c->cells[k].last + 1 - c->cells[k].first, take;
            if (skip >= size) {
                skip -= size;
                continue;
            }
            take = size - skip < SAMPLE - n ? size - skip : SAMPLE - n;
            if (j->src.read_sectors(j->src.user, c->cells[k].first + skip, take, buf + (size_t)n * SECTOR) < 0)
                die("read error in", j->in);
            n += take;
            skip = 0;
        }
        for (uint32_t k = 0; k < n; k++) {      /* the picture coding extensions */
            uint32_t pos = 0;
            ps_packet pk;
            while (pos < SECTOR && ps_next(buf + (size_t)k * SECTOR, SECTOR, &pos, &pk) == PS_OK) {
                if ((pk.stream_id & 0xF0) != 0xE0)
                    continue;
                for (uint32_t i = 0; i < pk.size; i++) {
                    if (last4 == 0x1B5 && pk.data[i] >> 4 == 8 && i + 3 < pk.size) {
                        pictures++;
                        flags += pk.data[i + 3] >> 1 & 1;
                    }
                    last4 = last4 << 8 | pk.data[i];
                }
            }
        }
        if ((f = fopen(path, "wb")) == NULL || fwrite(buf, SECTOR, n, f) != n || fclose(f) != 0)
            die("write error in", path);
        if (proc_capture(argv, 2, out, sizeof(out)) == 0)
            for (const char *q = out; (q = strstr(q, "Repeated Fields:")) != NULL; q++)
                m = q;
        if (m && sscanf(m, "Repeated Fields: Neither: %ld Top: %ld Bottom: %ld", &a, &b, &d) == 3) {
            fields += a + b + d;
            repeated += b + d;
        }
    }
    remove(path);
    if (pictures > 0 && flags * 100 >= pictures * 35)
        return RATE_FILM;
    return fields >= 50 && repeated * 100 >= fields * 30 ? RATE_TELECINE : RATE_VIDEO;
}

/* Writes the clip's cells in order, the first angle's units only. The first cell starts at
   CLIP_START; each cell goes on from where the one before ended (after its hold), on a whole
   picture, and a jump of the clock inside a cell is closed up, so FFmpeg sees one continuous
   stream. */
void clip_extract(job *j, clip *c)
{
    enum { CHUNK = 64 };
    char path[1200], part[1210];
    static uint8_t buf[CHUNK * SECTOR];
    uint64_t out_end = CLIP_START, last_end = NO_TS, done = 0, total = 0;
    int64_t offset = 0;
    FILE *f;

    clip_path(j, c, "", path, sizeof(path));
    if (make_dir(path) < 0)
        die("cannot create", path);
    if (load_cells(j, c))
        return;
    c->rate = c->pal ? RATE_PAL : ntsc_rate(j, c);
    clip_path(j, c, "title.vob", path, sizeof(path));
    snprintf(part, sizeof(part), "%s.part", path);
    if ((f = fopen(part, "wb")) == NULL)
        die("cannot create", part);
    for (int k = 0; k < c->ncells; k++)
        total += c->cells[k].last + 1 - c->cells[k].first;
    for (int k = 0; k < c->ncells; k++) {
        src_cell *cl = &c->cells[k];
        uint32_t sector = cl->first, ilvu_end = UINT32_MAX, ilvu_next = UINT32_MAX;
        uint32_t at = dvd_pictures(c, out_end - CLIP_START);
        uint64_t start = dvd_pts(c, at);
        int first_nav = 1;
        out_end = start;
        while (sector <= cl->last) {
            uint32_t n = cl->last + 1 - sector, jump = UINT32_MAX, i;
            if (j->seconds > 0 && !c->menu && (double)(out_end - start) > j->seconds * 90000)
                break;
            if (n > CHUNK)
                n = CHUNK;
            if (cl->interleaved && ilvu_end != UINT32_MAX && ilvu_end >= sector && ilvu_end + 1 - sector < n)
                n = ilvu_end + 1 - sector;
            if (j->src.read_sectors(j->src.user, sector, n, buf) < 0)
                die("read error in", j->in);
            for (i = 0; i < n; i++) {
                uint8_t *s = buf + i * SECTOR;
                uint64_t ve, vs = nav_times(s, &ve);
                uint32_t e, nx;
                if (vs != NO_TS) {
                    if (first_nav)
                        offset = (int64_t)out_end - (int64_t)vs;
                    else if (!cl->interleaved && last_end != NO_TS &&
                             ((int64_t)vs - (int64_t)last_end > 45000 || (int64_t)last_end - (int64_t)vs > 45000))
                        offset += (int64_t)last_end - (int64_t)vs;
                    first_nav = 0;
                    last_end = ve;
                    out_end = (uint64_t)((int64_t)ve + offset);
                    if (cl->interleaved && nav_ilvu(s, &e, &nx)) {
                        ilvu_end = sector + i + e;
                        ilvu_next = nx == 0x7FFFFFFF || nx == 0 ? UINT32_MAX : sector + i + nx;
                    }
                }
                shift_pack(s, offset);
                see_streams(c, s);
                /* one angle never holds more sectors than the cells do: more means a loop */
                if (done >= total)
                    die("extract read past the title's cells, stopped:", part);
                if (fwrite(s, 1, SECTOR, f) != SECTOR)
                    die("write error in", part);
                done++;
                if (cl->interleaved && sector + i == ilvu_end) {
                    /* only forward: the cell's last unit can point back, which would loop for ever */
                    jump = ilvu_next != UINT32_MAX && ilvu_next > sector + i && ilvu_next <= cl->last ? ilvu_next : cl->last + 1;
                    ilvu_end = UINT32_MAX;
                    break;
                }
            }
            sector = jump != UINT32_MAX ? jump : sector + n;
        }
        cl->frame = at;
        cl->frames = dvd_pictures(c, out_end - start);
        if (cl->frames < (cl->hold ? HOLD_FRAMES : 1))
            cl->frames = cl->hold ? HOLD_FRAMES : 1;
        c->frames = cl->frame + cl->frames + (cl->hold ? HOLD_FRAMES : 0);
        out_end = dvd_pts(c, c->frames);
    }
    if (fclose(f) != 0)
        die("write error in", part);
    finish_file(part, path);
    analyse(j, c);
    clip_path(j, c, "cells.txt", path, sizeof(path));
    snprintf(part, sizeof(part), "%s.part", path);
    if ((f = fopen(part, "w")) == NULL)
        die("cannot create", part);
    fprintf(f, "%d %u %d %x %x %x %x %llx\n", c->ncells, c->frames, c->interlaced | (int)c->rate << 1, c->audio_seen, c->dts_seen, c->lpcm_seen,
            c->mpeg_seen, (unsigned long long)c->subs_seen);
    for (int k = 0; k < c->ncells; k++)
        fprintf(f, "%u %u %u %u\n", c->cells[k].first, c->cells[k].last, c->cells[k].frame, c->cells[k].frames);
    if (fclose(f) != 0)
        die("write error in", part);
    finish_file(part, path);
}

/* Interlaced or progressive: FFmpeg's idet on 400 pictures at 20 %, 50 % and 80 % of a long
   clip, or on all of a short one. A film transfer is progressive; a video master (or a
   standards conversion) is interlaced in nearly every picture, and field matching does not
   help it (Mad Max). */
static void analyse(job *j, clip *c)
{
    char vob[1200], ss[32], out[16384];
    long tff = 0, bff = 0, prog = 0;
    int parts = c->frames > LONG_CLIP ? 3 : 1;

    clip_path(j, c, "title.vob", vob, sizeof(vob));
    for (int k = 1; k <= parts; k++) {
        char *argv[] = {"ffmpeg", "-nostdin", "-hide_banner", "-nostats", "-v", "info", "-ss", ss, "-i", vob, "-map", "0:v:0",
                        "-vf", "idet", "-frames:v", parts == 1 ? "3000" : "400", "-f", "null", "-", NULL};
        const char *m = NULL;
        long t = 0, b = 0, p = 0;
        snprintf(ss, sizeof(ss), "%.0f", parts == 1 ? 0 : (double)c->frames * dvd_quarters(c) / 360000 * (k == 1 ? 0.2 : k == 2 ? 0.5 : 0.8));
        /* The last report: FFmpeg may also print one from an empty first filter graph. */
        if (proc_capture(argv, 2, out, sizeof(out)) == 0)
            for (const char *q = out; (q = strstr(q, "Multi frame detection:")) != NULL; q++)
                m = q;
        if (m == NULL || sscanf(m, "Multi frame detection: TFF: %ld BFF: %ld Progressive: %ld", &t, &b, &p) != 3)
            die("ffmpeg idet failed on", vob);
        tff += t;
        bff += b;
        prog += p;
    }
    c->interlaced = tff + bff > prog && c->rate != RATE_FILM && c->rate != RATE_TELECINE;
}

/* ---- sound ---- */

/* What the clip's sound takes in 48 kHz samples: a picture of 23.976 a second makes 2002. */
static uint64_t clip_samples(const clip *c) { return (uint64_t)c->frames * umd_quarters(c) * 2 / 15; }

uint32_t clip_audio_bytes(const clip *c)
{
    return (uint32_t)((clip_samples(c) / AT3_SAMPLES + 1) * (AT3_FRAME + 8) * (uint64_t)(c->naudio ? c->naudio : 1));
}

/* Every clip gets at least one track: silence when the DVD has none there, since every clip of
   the test discs has sound. */
static int track_count(const clip *c) { return c->naudio ? c->naudio : 1; }

/* 1 when the frames hold the sound up to 15 kHz, as on the commercial discs: 26 quant units, whose
   number less one is in the first byte. atracdenc by itself drops the high ones to make the
   others fit, which leaves 4.5 kHz. */
static int full_range(const char *path)
{
    uint8_t frame[AT3_FRAME];
    uint32_t n = 0, full = 0;
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    while (fread(frame, 1, AT3_FRAME, f) == AT3_FRAME) {
        n++;
        full += (frame[0] & 0x1F) >= 24;
    }
    fclose(f);
    return full * 10 >= n * 9;
}

void clip_audio_encode(job *j, clip *c)
{
    for (int t = 0; t < track_count(c); t++) {
        char vob[1200], file[32], wav[1200], part[1210], at3[1200], at3part[1210], map[32], filter[640];
        char *argv[40];
        int n = 0, id = c->naudio ? c->audio[t].id : -1, sound = id >= 0 && audio_present(c, id);

        clip_path(j, c, "title.vob", vob, sizeof(vob));
        snprintf(file, sizeof(file), "audio%d.at3", t);
        clip_path(j, c, file, at3, sizeof(at3));
        if (exists(at3))
            continue;
        snprintf(file, sizeof(file), "audio%d.wav", t);
        clip_path(j, c, file, wav, sizeof(wav));
        snprintf(part, sizeof(part), "%s.part.wav", wav);
        argv[n++] = "ffmpeg";
        argv[n++] = "-nostdin";
        argv[n++] = "-y";
        argv[n++] = "-v";
        argv[n++] = "error";
        /* Fill from the clip's start, slow PAL to 23.976, make the length the pictures', and put
           the 1680 samples in front that make atracdenc's delay a whole 3 frames (and enough
           behind to push them out). The WAV says 44.1 kHz: atracdenc only takes that, and the
           frames do not carry the rate. */
        if (sound) {
            if (id >= 0x80 && id < 0x88) {   /* AC-3: Lo/Ro with the stream's mix levels */
                argv[n++] = "-downmix";
                argv[n++] = "stereo";
            }
            argv[n++] = "-reinit_filter";    /* as for the pictures: one filter chain for the whole clip */
            argv[n++] = "0";
            argv[n++] = "-copyts";
            if (c->frames <= LONG_CLIP) {    /* a stream can start far into a clip of many cells */
                argv[n++] = "-probesize";
                argv[n++] = "2000M";
                argv[n++] = "-analyzeduration";
                argv[n++] = "2000M";
            }
            argv[n++] = "-i";
            argv[n++] = vob;
            snprintf(map, sizeof(map), "0:i:0x%x", id);
            argv[n++] = "-map";
            argv[n++] = map;
            snprintf(filter, sizeof(filter),
                     "aresample=async=1:first_pts=0,aformat=channel_layouts=stereo,atrim=start=1,asetpts=PTS-STARTPTS,"
                     "%saresample=48000,apad,atrim=end_sample=%llu,adelay=delays=%dS:all=1,asetrate=44100",
                     c->rate == RATE_PAL ? "atempo=" PAL_SLOW "," : "", (unsigned long long)(clip_samples(c) + 4 * AT3_SAMPLES), AT3_PAD);
        } else {
            argv[n++] = "-f";
            argv[n++] = "lavfi";
            argv[n++] = "-i";
            argv[n++] = "anullsrc=r=44100:cl=stereo";
            snprintf(filter, sizeof(filter), "atrim=end_sample=%llu", (unsigned long long)(clip_samples(c) + 5 * AT3_SAMPLES));
        }
        argv[n++] = "-af";
        argv[n++] = filter;
        argv[n++] = "-c:a";
        argv[n++] = "pcm_s16le";
        argv[n++] = part;
        argv[n] = NULL;
        if (proc_run(argv) != 0)
            die("ffmpeg failed on the audio of", vob);
        finish_file(part, wav);
        snprintf(at3part, sizeof(at3part), "%s.part", at3);
        {
            char *enc[] = {(char *)j->atracdenc, "-e", "atrac3plus", "-i", wav, "-o", at3part, "--container", "raw",
                           "--advanced", "framesize=688", NULL};
            char log[256];
            if (proc_capture(enc, 1, log, sizeof(log)) != 0)
                die("atracdenc failed; it needs tools/dvd2umd/atracdenc-framesize.patch", NULL);
        }
        if (file_size(at3part) % AT3_FRAME != 0)
            die("atracdenc did not write 688-byte frames:", at3part);
        if (file_size(at3part) / AT3_FRAME < clip_samples(c) / AT3_SAMPLES + AT3_SKIP)
            die("the sound is shorter than the pictures:", at3part);
        if (sound && !full_range(at3part))
            die("atracdenc left out the high tones; it needs tools/dvd2umd/atracdenc-bitalloc.patch", NULL);
        finish_file(at3part, at3);
        remove(wav);
    }
}

/* ---- pictures ---- */

/* ---- the SPS's timing ---- */

typedef struct sps_bits {
    uint8_t *p;
    int pos, end;                   /* in bits */
} sps_bits;

static uint32_t sps_u(sps_bits *b, int n)
{
    uint32_t v = 0;
    while (n-- > 0) {
        v = v << 1 | (b->pos < b->end ? b->p[b->pos >> 3] >> (7 - (b->pos & 7)) & 1u : 0);
        b->pos++;
    }
    return v;
}

static uint32_t sps_ue(sps_bits *b)
{
    int z = 0;
    while (z < 31 && b->pos < b->end && !sps_u(b, 1))
        z++;
    return (1u << z) - 1 + sps_u(b, z);
}

static void sps_put32(sps_bits *b, int at, uint32_t v)
{
    for (int i = 0; i < 32; i++, at++) {
        uint8_t bit = (uint8_t)(0x80 >> (at & 7));
        b->p[at >> 3] = (uint8_t)(v >> (31 - i) & 1 ? b->p[at >> 3] | bit : b->p[at >> 3] & ~bit);
    }
}

/* Main profile, frames only, as x264 writes it here. Sets num_units_in_tick, and time_scale
   240000. nal: after the start code. Returns the new size, or 0
   for an SPS that is not as expected. out must hold size * 3 / 2 + 8 bytes. */
static int sps_set_timing(const uint8_t *nal, int size, uint32_t units, uint8_t *out)
{
    uint8_t raw[256];
    sps_bits b = {raw, 0, 0};
    int n = 0, w = 0, zeros = 0;
    if (size < 8 || size > 200 || (nal[0] & 0x1F) != 7 || nal[1] != 77)
        return 0;
    for (int i = 0; i < size; i++) {        /* without the emulation prevention bytes */
        if (zeros == 2 && nal[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = nal[i] ? 0 : zeros + 1;
        raw[n++] = nal[i];
    }
    b.end = n * 8;
    b.pos = 32;
    sps_ue(&b);                             /* id */
    sps_ue(&b);                             /* log2_max_frame_num */
    if (sps_ue(&b) != 0)                    /* picture order count type 0 */
        return 0;
    sps_ue(&b);
    sps_ue(&b);                             /* reference frames */
    sps_u(&b, 1);
    sps_ue(&b);                             /* size */
    sps_ue(&b);
    if (!sps_u(&b, 1))                      /* frame_mbs_only */
        sps_u(&b, 1);
    sps_u(&b, 1);
    if (sps_u(&b, 1))                       /* cropping */
        for (int i = 0; i < 4; i++)
            sps_ue(&b);
    if (!sps_u(&b, 1))                      /* VUI */
        return 0;
    if (sps_u(&b, 1) && sps_u(&b, 8) == 255)
        sps_u(&b, 32);
    if (sps_u(&b, 1))
        sps_u(&b, 1);
    if (sps_u(&b, 1)) {
        sps_u(&b, 4);
        if (sps_u(&b, 1))
            sps_u(&b, 24);
    }
    if (sps_u(&b, 1)) {
        sps_ue(&b);
        sps_ue(&b);
    }
    if (!sps_u(&b, 1) || b.pos + 64 > b.end)
        return 0;
    sps_put32(&b, b.pos, units);
    sps_put32(&b, b.pos + 32, 240000);
    zeros = 0;
    for (int i = 0; i < n; i++) {
        if (zeros == 2 && raw[i] <= 3) {
            out[w++] = 3;
            zeros = 0;
        }
        out[w++] = raw[i];
        zeros = raw[i] ? 0 : zeros + 1;
    }
    return w;
}

/* A PSP plays pictures at 24 a second only when num_units_in_tick is 5005, the value at the time
   scale of UMD streams (240000). x264 writes 1001 and 48000, the same rate: with these a PSP
   shows the film at 30 a second, ahead of its sound, and stops after a few minutes. Video of
   30000/1001 pictures a second has 4004. */
static int fix_timing(const job *j, const clip *c)
{
    char path[1200], part[1210];
    static uint8_t in[1 << 16], sps[512], out[1024];
    size_t got;
    int nsps = -1, changed = 0;
    uint32_t last = 0xFFFFFFFF;
    FILE *f, *o;
    clip_path(j, c, "video.264", path, sizeof(path));
    snprintf(part, sizeof(part), "%s.part", path);
    if ((f = fopen(path, "rb")) == NULL || (o = fopen(part, "wb")) == NULL)
        die("cannot open", path);
    while ((got = fread(in, 1, sizeof(in), f)) > 0)
        for (size_t i = 0; i < got; i++) {
            int ch = in[i];
            if (nsps >= 0) {
                /* inside an SPS: it ends at the next start code */
                if (nsps == (int)sizeof(sps))
                    die("an SPS is too long in", path);
                sps[nsps++] = (uint8_t)ch;
                last = last << 8 | (uint32_t)ch;
                if ((last & 0xFFFFFF) == 1) {
                    int n = nsps - 3, tail, w;
                    while (n > 0 && sps[n - 1] == 0)
                        n--;
                    tail = nsps - n;
                    if ((w = sps_set_timing(sps, n, umd_quarters(c) / 3, out)) == 0)
                        die("cannot set the timing of", path);
                    changed |= w != n || memcmp(out, sps, (size_t)n) != 0;
                    fwrite(out, 1, (size_t)w, o);
                    fwrite(sps + n, 1, (size_t)tail, o);
                    nsps = -1;
                }
                continue;
            }
            if ((last & 0xFFFFFF) == 1 && (ch & 0x1F) == 7) {
                nsps = 0;
                sps[nsps++] = (uint8_t)ch;
            } else {
                putc(ch, o);
            }
            last = last << 8 | (uint32_t)ch;
        }
    fclose(f);
    if (fclose(o) != 0 || nsps >= 0)
        die("cannot write", part);
    if (changed)
        finish_file(part, path);
    else
        remove(part);
    return changed;
}

/* The largest access unit of an H.264 file with delimiters. */
static uint32_t largest_picture(const char *path)
{
    FILE *f = fopen(path, "rb");
    uint32_t last4 = 0xFFFFFFFF, n = 0, max = 0;
    int ch;
    if (!f)
        die("cannot read", path);
    while ((ch = getc(f)) != EOF) {
        if (last4 == 1 && (ch & 0x1F) == 9) {
            max = n - 4 > max && n > 4 ? n - 4 : max;
            n = 4;
        }
        last4 = last4 << 8 | (uint32_t)ch;
        n++;
    }
    fclose(f);
    return n > max ? n : max;
}

/* Encodes a clip. vbv: the size of the decoder's buffer in kbit, which also limits a picture. */
static void encode_video(job *j, clip *c, int kbps, const uint32_t *marks, int nmarks, int vbv);

void clip_video_encode(job *j, clip *c, int kbps, const uint32_t *marks, int nmarks)
{
    char h264[1200], part[1210];
    clip_path(j, c, "video.264", h264, sizeof(h264));
    if (exists(h264))
        return;
    snprintf(part, sizeof(part), "%s.part", h264);
    /* A PSP reads 65535 bytes of a picture and drops the rest. x264 can miss the limit a little. */
    for (int vbv = 500;; vbv -= 60) {
        encode_video(j, c, kbps, marks, nmarks, vbv);
        if (largest_picture(part) <= 65535)
            break;
        if (vbv < 300)
            die("cannot keep the pictures under 64 KB in", part);
        fprintf(stderr, "  a picture is over 64 KB: encoding again\n");
    }
    finish_file(part, h264);
}

static void encode_video(job *j, clip *c, int kbps, const uint32_t *marks, int nmarks, int vbv)
{
    char vob[1200], h264[1200], part[1210], stats[1200], qp[1200], rate[32], count[32], vf[320], pass_s[4], buf[16];
    int passes = kbps ? 2 : 1;
    FILE *f;

    clip_path(j, c, "title.vob", vob, sizeof(vob));
    clip_path(j, c, "video.264", h264, sizeof(h264));
    snprintf(buf, sizeof(buf), "%d", vbv);
    clip_path(j, c, "x264.stats", stats, sizeof(stats));
    clip_path(j, c, "chapters.qp", qp, sizeof(qp));
    snprintf(part, sizeof(part), "%s.part", h264);
    /* An IDR picture at every chapter start: the source's picture n is the output's picture n. */
    if ((f = fopen(qp, "w")) == NULL)
        die("cannot create", qp);
    for (int i = 0; i < nmarks; i++)
        if (marks[i] > 0 && marks[i] < c->frames)
            fprintf(f, "%u I\n", marks[i]);
    fclose(f);
    snprintf(rate, sizeof(rate), "%d", kbps ? kbps : 20);
    snprintf(count, sizeof(count), "%u", c->frames);
    /* fps: a still is one picture on the DVD; here it is repeated for as long as it shows, and
       tpad holds the last one to the end. setfield=prog: the y4m header says progressive, or
       x264 would code fields (MBAFF), which the Vita shows at half height. */
    snprintf(vf, sizeof(vf), "fps=%s:start_time=1,%stpad=stop=-1:stop_mode=clone,%sscale=720:480:flags=lanczos,setfield=prog,"
             "format=yuv420p",
             c->rate == RATE_PAL ? "25" : c->rate == RATE_FILM ? "24000/1001" : "30000/1001",
             c->rate == RATE_TELECINE ? "fieldmatch,bwdif=mode=send_frame:deint=interlaced,decimate," : "",
             c->interlaced ? "bwdif=mode=send_frame:parity=auto," : "");
    for (int pass = 1; pass <= passes; pass++) {
        /* reinit_filter 0: the colour label can change from cell to cell, and FFmpeg would build the
           filters anew, with fps starting again at the clip's start */
        char *dec[] = {"ffmpeg", "-nostdin", "-v", "error", "-reinit_filter", "0", "-copyts", "-i", vob, "-map", "0:v:0", "-an", "-sn", "-vf", vf,
                       "-fps_mode", "passthrough", "-frames:v", count, "-f", "yuv4mpegpipe", "-", NULL};
        char *enc[64];
        int n = 0;
        snprintf(pass_s, sizeof(pass_s), "%d", pass);
        enc[n++] = "x264";
        enc[n++] = "--quiet";
        enc[n++] = "--no-progress";
        enc[n++] = "--demuxer";
        enc[n++] = "y4m";
        enc[n++] = "--preset";
        enc[n++] = "slow";
        enc[n++] = "--tune";
        enc[n++] = "film";
        enc[n++] = "--profile";
        enc[n++] = "main";
        enc[n++] = "--level";
        enc[n++] = "3.0";
        enc[n++] = "--fps";
        enc[n++] = c->rate == RATE_VIDEO ? "30000/1001" : "24000/1001";
        enc[n++] = "--pic-struct";          /* pic_struct 0 on every frame, as on the film discs */
        enc[n++] = "--ref";
        enc[n++] = "2";
        enc[n++] = "--bframes";
        enc[n++] = "1";
        enc[n++] = "--b-pyramid";
        enc[n++] = "none";
        enc[n++] = "--weightp";             /* no disc uses weighted prediction */
        enc[n++] = "0";
        enc[n++] = "--no-weightb";
        enc[n++] = "--direct";              /* temporal direct: no disc uses it, our decoder neither */
        enc[n++] = "spatial";
        enc[n++] = "--keyint";
        enc[n++] = c->rate == RATE_VIDEO ? "30" : "24";
        enc[n++] = "--min-keyint";
        enc[n++] = "12";
        enc[n++] = "--aud";
        enc[n++] = "--sar";
        enc[n++] = c->wide ? "40:33" : "10:11";
        enc[n++] = "--colorprim";
        enc[n++] = "smpte170m";
        enc[n++] = "--transfer";
        enc[n++] = "smpte170m";
        enc[n++] = "--colormatrix";
        enc[n++] = "smpte170m";
        enc[n++] = "--vbv-maxrate";
        enc[n++] = "6000";
        enc[n++] = "--vbv-bufsize";
        enc[n++] = buf;
        enc[n++] = kbps ? "--bitrate" : "--crf";
        enc[n++] = rate;
        if (kbps) {
            enc[n++] = "--pass";
            enc[n++] = pass_s;
            enc[n++] = "--stats";
            enc[n++] = stats;
        }
        enc[n++] = "--qpfile";
        enc[n++] = qp;
        enc[n++] = "-o";
        enc[n++] = pass < passes ? "/dev/null" : part;
        enc[n++] = "-";
        enc[n] = NULL;
        if (proc_pipe(dec, enc) != 0)
            die("the video encode failed for", vob);
    }
}

/* ---- covers ---- */

void clip_cover(job *j, clip *c, const char *file, int w, int h, double at)
{
    char vob[1200], path[1200], vf[256], ss[32];
    clip_path(j, c, "title.vob", vob, sizeof(vob));
    clip_path(j, c, file, path, sizeof(path));
    if (exists(path))
        return;
    snprintf(ss, sizeof(ss), "%.1f", at);
    /* The most typical picture of 100 (FFmpeg's thumbnail filter), square pixels, filled. */
    snprintf(vf, sizeof(vf), "thumbnail=100,scale=iw*sar:ih,scale=%d:%d:force_original_aspect_ratio=increase:flags=lanczos,crop=%d:%d",
             w, h, w, h);
    {
        char *argv[] = {"ffmpeg", "-nostdin", "-y", "-v", "error", "-ss", ss, "-i", vob, "-map", "0:v:0", "-vf", vf,
                        "-frames:v", "1", "-pix_fmt", "rgb24", path, NULL};
        if (proc_run(argv) != 0)
            die("ffmpeg cannot make", path);
    }
}

/* ---- subtitles ---- */

typedef struct sub_unit {
    uint64_t pts;
    uint8_t *data;
    uint32_t size;
} sub_unit;

typedef struct sub_track {
    sub_unit *u;
    int n, cap, next;
} sub_track;

/* The DVD's clock (title.vob) to the UMD's: 25 pictures a second become 23.976. */
static uint64_t slow(const clip *c, uint64_t t)
{
    if (c->rate != RATE_PAL)
        return t <= CLIP_START ? CLIP_START : t;
    return t <= CLIP_START ? CLIP_START : CLIP_START + ((t - CLIP_START) * 25 * 1001 + 12000) / 24000;
}

/* A UMD subtitle unit: 18 bytes and a PNG, on the 720x480 picture. */
static uint8_t *make_unit(const dvd_spu *sp, int height, uint64_t ticks, uint32_t *size)
{
    double y0 = sp->y * 480.0 / height, y1 = (sp->y + sp->h) * 480.0 / height;
    int top = (int)y0, h = (int)(y1 + 0.999) - top;
    uint32_t len;
    uint8_t *small = pngw_scale(sp->rgba, sp->w, sp->h, 0, y0 - top, sp->w, y1 - top, sp->w, h);
    uint8_t *png = small ? pngw_16(small, sp->w, h, &len) : NULL, *u = NULL;

    if (png && len + 16 <= 0xFFFF && (u = calloc(1, len + 18)) != NULL) {
        uint32_t rest = len + 16, d = (uint32_t)ticks;
        u[0] = (uint8_t)(rest >> 8);
        u[1] = (uint8_t)rest;
        memcpy(u + 2, "0088", 4);
        u[6] = (uint8_t)(d >> 24);
        u[7] = (uint8_t)(d >> 16);
        u[8] = (uint8_t)(d >> 8);
        u[9] = (uint8_t)d;
        u[11] = 0x10;
        u[12] = (uint8_t)(sp->x >> 8);
        u[13] = (uint8_t)sp->x;
        u[14] = (uint8_t)(top >> 8);
        u[15] = (uint8_t)top;
        memcpy(u + 18, png, len);
        *size = len + 18;
    }
    free(small);
    free(png);
    return u;
}

/* Reads every subtitle track of the clip in one pass over title.vob. count_only: just counts
   the units each track would get. */
static void read_subs(job *j, clip *c, sub_track *out, int count_only)
{
    enum { CHUNK = 256 };
    typedef struct pending { uint64_t start, stop; dvd_spu sp; int have; } pending;
    static struct { uint8_t buf[65536]; uint32_t len, size; uint64_t pts; pending wait; } in[32];
    static uint8_t buf[CHUNK * SECTOR];
    char vob[1200];
    size_t got;
    uint64_t clip_end = dvd_pts(c, c->frames);
    FILE *f;

    memset(in, 0, sizeof(in));
    clip_path(j, c, "title.vob", vob, sizeof(vob));
    if ((f = fopen(vob, "rb")) == NULL)
        die("cannot read", vob);
#define FLUSH(s, limit) do { \
        pending *w = &in[s].wait; \
        if (w->have) { \
            uint64_t stop = w->stop < (limit) ? w->stop : (limit); \
            for (int t = 0; t < c->nsub; t++) \
                if ((c->sub[t].id & 31) == (s) && (!c->sub[t].forced || w->sp.forced) && stop > w->start && w->start < clip_end) { \
                    sub_track *tr = &out[t]; \
                    if (tr->n == tr->cap) { \
                        tr->cap = tr->cap ? tr->cap * 2 : 256; \
                        tr->u = realloc(tr->u, (size_t)tr->cap * sizeof(sub_unit)); \
                    } \
                    memset(&tr->u[tr->n], 0, sizeof(sub_unit)); \
                    if (!count_only) { \
                        tr->u[tr->n].pts = slow(c, w->start); \
                        tr->u[tr->n].data = make_unit(&w->sp, c->height, slow(c, stop) - slow(c, w->start), &tr->u[tr->n].size); \
                        if (!tr->u[tr->n].data) \
                            continue; \
                    } \
                    tr->n++; \
                } \
            free(w->sp.rgba); \
            w->have = 0; \
        } \
    } while (0)
    while ((got = fread(buf, SECTOR, CHUNK, f)) > 0)
        for (size_t k = 0; k < got; k++) {
            uint32_t pos = 0;
            ps_packet pk;
            while (pos < SECTOR && ps_next(buf + k * SECTOR, SECTOR, &pos, &pk) == PS_OK) {
                int s = pk.sub_id & 31;
                if (pk.stream_id != PS_STREAM_PRIVATE1 || (pk.sub_id & 0xE0) != 0x20 || pk.size < 2)
                    continue;
                if (pk.pts != PS_NO_TS) {
                    in[s].len = 0;
                    in[s].pts = pk.pts;
                    in[s].size = dvd_spu_size(pk.data + 1, pk.size - 1);
                }
                if (in[s].size == 0 || in[s].len + pk.size - 1 > sizeof(in[s].buf)) {
                    in[s].size = 0;
                    continue;
                }
                memcpy(in[s].buf + in[s].len, pk.data + 1, pk.size - 1);
                in[s].len += pk.size - 1;
                if (in[s].len >= in[s].size) {
                    dvd_spu sp;
                    if (dvd_spu_decode(in[s].buf, in[s].size, c->palette, &sp) == 0) {
                        FLUSH(s, in[s].pts + sp.start);
                        in[s].wait.sp = sp;
                        in[s].wait.start = in[s].pts + sp.start;
                        in[s].wait.stop = sp.stop == UINT32_MAX ? clip_end : in[s].pts + sp.stop;
                        in[s].wait.have = 1;
                    } else {
                        FLUSH(s, in[s].pts);      /* an empty unit clears the screen */
                    }
                    in[s].size = 0;
                }
            }
        }
    for (int s = 0; s < 32; s++)
        FLUSH(s, clip_end);
#undef FLUSH
    fclose(f);
}

void clip_drop_empty(job *j, clip *c)
{
    static sub_track tr[32];
    int n = 0;
    if (!c->nsub)
        return;
    memset(tr, 0, sizeof(tr));
    read_subs(j, c, tr, 1);
    for (int t = 0; t < c->nsub; t++) {
        /* A forced track is worth having only beside other units; without any, none. */
        if (tr[t].n > 0)
            c->sub[n++] = c->sub[t];
        free(tr[t].u);
    }
    c->nsub = n;
}

/* ---- mux ---- */

typedef struct au_meta {
    uint64_t pts, dts;
    uint32_t size;
    uint8_t pic_struct, ref, gop_start;
} au_meta;

/* Reads an Annex B file one access unit at a time: x264 starts each with a delimiter. */
typedef struct au_reader {
    FILE *f;
    uint8_t *buf;
    size_t len, cap, pos;
    int eof;
} au_reader;

static void ar_fill(au_reader *r)
{
    size_t got;
    if (r->eof)
        return;
    if (r->pos > 0) {
        memmove(r->buf, r->buf + r->pos, r->len - r->pos);
        r->len -= r->pos;
        r->pos = 0;
    }
    if (r->cap - r->len < (1 << 20)) {
        r->cap = r->cap ? r->cap * 2 : 4 << 20;
        r->buf = realloc(r->buf, r->cap);
    }
    got = fread(r->buf + r->len, 1, r->cap - r->len, r->f);
    r->len += got;
    if (got == 0)
        r->eof = 1;
}

/* Finds the next access unit delimiter (00 00 01 09, with a leading 00 if present) at or
   after from. */
static size_t ar_find(const au_reader *r, size_t from)
{
    for (size_t i = from; i + 3 < r->len; i++)
        if (r->buf[i] == 0 && r->buf[i + 1] == 0 && r->buf[i + 2] == 1 && (r->buf[i + 3] & 0x1F) == 9)
            return i > 0 && r->buf[i - 1] == 0 ? i - 1 : i;
    return SIZE_MAX;
}

static int ar_next(au_reader *r, const uint8_t **data, uint32_t *size)
{
    size_t end;
    for (;;) {
        end = ar_find(r, r->pos + 5);
        if (end != SIZE_MAX || r->eof)
            break;
        ar_fill(r);
    }
    if (r->pos >= r->len)
        return 0;
    if (end == SIZE_MAX)
        end = r->len;
    *data = r->buf + r->pos;
    *size = (uint32_t)(end - r->pos);
    r->pos = end;
    return 1;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

typedef struct poc_ix {
    int poc;
    uint32_t au;
} poc_ix;

static int cmp_poc(const void *a, const void *b)
{
    const poc_ix *x = a, *y = b;
    return x->poc < y->poc ? -1 : x->poc > y->poc;
}

/* Gives the access units from first to n-1 (one IDR period, closed GOPs) their display
   order: by picture order count, after the display positions before them. */
static void order_period(const clip *c, au_meta *m, const int *poc, uint32_t first, uint32_t n)
{
    poc_ix *ix = malloc((n - first + 1) * sizeof(*ix));
    for (uint32_t i = first; i < n; i++) {
        ix[i - first].poc = poc[i];
        ix[i - first].au = i;
    }
    qsort(ix, n - first, sizeof(*ix), cmp_poc);
    for (uint32_t i = first; i < n; i++)
        m[ix[i - first].au].pts = frame_pts(c, i);
    free(ix);
}

/* Pass 1: each access unit's size, display time, decode time and GOP start. x264 writes
   frame pictures only (pic_struct 0), so the times follow from the display order. */
static au_meta *scan_video(const clip *c, const char *path, uint32_t *count)
{
    static h264_parser h264;
    au_reader r = {0};
    au_meta *m = NULL;
    int *poc = NULL;
    uint32_t n = 0, cap = 0, period = 0;
    const uint8_t *d;
    uint32_t size;
    uint64_t *sorted;

    if ((r.f = fopen(path, "rb")) == NULL)
        die("cannot read", path);
    h264_parser_init(&h264);
    while (ar_next(&r, &d, &size)) {
        h264_au_info info;
        if (h264_parse_au(&h264, d, size, &info) != 0)
            die("an access unit without a slice in", path);
        if (info.field_pic || info.pic_struct > 0)
            die("x264 wrote a field picture or a pulldown flag in", path);
        if (n == cap) {
            cap = cap ? cap * 2 : 65536;
            m = realloc(m, cap * sizeof(*m));
            poc = realloc(poc, cap * sizeof(*poc));
        }
        if (info.is_idr && n > period) {
            order_period(c, m, poc, period, n);
            period = n;
        }
        memset(&m[n], 0, sizeof(m[n]));
        m[n].size = size;
        m[n].ref = info.nal_ref_idc != 0;
        m[n].gop_start = info.has_sps != 0;
        poc[n] = info.poc;
        n++;
    }
    if (n > period)
        order_period(c, m, poc, period, n);
    fclose(r.f);
    free(r.buf);
    free(poc);
    sorted = malloc((n ? n : 1) * sizeof(uint64_t));
    for (uint32_t i = 0; i < n; i++)
        sorted[i] = m[i].pts;
    qsort(sorted, n, sizeof(uint64_t), cmp_u64);
    for (uint32_t i = 0; i < n; i++)
        m[i].dts = sorted[i] - DTS_DELAY;
    free(sorted);
    *count = n;
    return m;
}

typedef struct gop_buf {
    uint8_t *data;
    uint32_t len, cap;
    umd_mux_au *aus;
    uint32_t count, cap_aus;
    uint64_t last_dts;
} gop_buf;

static void gop_add(gop_buf *g, const uint8_t *d, uint32_t size, const au_meta *m)
{
    while (g->len + size > g->cap) {
        g->cap = g->cap ? g->cap * 2 : 1 << 20;
        g->data = realloc(g->data, g->cap);
    }
    if (g->count == g->cap_aus) {
        g->cap_aus = g->cap_aus ? g->cap_aus * 2 : 128;
        g->aus = realloc(g->aus, g->cap_aus * sizeof(umd_mux_au));
    }
    memcpy(g->data + g->len, d, size);
    g->aus[g->count].data = (const uint8_t *)(uintptr_t)g->len;   /* an offset until flushed */
    g->aus[g->count].size = size;
    g->aus[g->count].pts = m->pts;
    g->aus[g->count].dts = m->dts;
    g->aus[g->count].pic_struct = m->pic_struct;
    g->aus[g->count].ref = m->ref;
    g->count++;
    g->len += size;
    g->last_dts = m->dts;
}

static int gop_flush(umd_mux *mx, gop_buf *g)
{
    int r;
    if (g->count == 0)
        return 0;
    for (uint32_t i = 0; i < g->count; i++)
        g->aus[i].data = g->data + (uintptr_t)g->aus[i].data;
    r = umd_mux_gop(mx, g->aus, (int)g->count);
    g->len = 0;
    g->count = 0;
    return r;
}

typedef struct audio_feed {
    FILE *f;
    uint64_t pts;
} audio_feed;

/* Gives the muxer every audio frame and subtitle that starts up to limit (and before the
   clip's end). */
static void feed(umd_mux *mx, clip *c, audio_feed *a, sub_track *subs, uint64_t limit)
{
    static const uint8_t hdr[8] = {0x0F, 0xD0, 0x48, 0x55, 0, 0, 0, 0};
    uint8_t frame[8 + AT3_FRAME];
    for (int t = 0; t < track_count(c); t++)
        while (a[t].f && a[t].pts <= limit) {
            if (a[t].pts >= c->end_pts || fread(frame + 8, 1, AT3_FRAME, a[t].f) != AT3_FRAME) {
                fclose(a[t].f);
                a[t].f = NULL;
                break;
            }
            memcpy(frame, hdr, 8);
            if (umd_mux_audio(mx, t, frame, sizeof(frame), a[t].pts) < 0)
                die("audio mux error", NULL);
            a[t].pts += (uint64_t)AT3_SAMPLES * 90000 / 48000;
        }
    for (int t = 0; t < c->nsub; t++)
        while (subs[t].next < subs[t].n && subs[t].u[subs[t].next].pts <= limit) {
            sub_unit *u = &subs[t].u[subs[t].next++];
            if (umd_mux_subtitle(mx, 0x80 + t, u->data, u->size, u->pts) < 0)
                die("subtitle mux error", NULL);
            free(u->data);
            u->data = NULL;
        }
}

typedef struct out_ctx {
    FILE *f;
} out_ctx;

static int write_pack(void *user, const uint8_t *pack)
{
    return fwrite(pack, 1, UMD_MUX_PACK, ((out_ctx *)user)->f) == UMD_MUX_PACK ? 0 : -1;
}

static void set_lang(umdv_stream *s, const char *lang)
{
    char l0 = lang[0] ? lang[0] : 'x', l1 = lang[0] ? lang[1] : 'x';    /* the DVD does not say */
    s->attr[0] = 0xF0;
    s->attr[2] = (uint8_t)l0;
    s->attr[3] = (uint8_t)l1;
    s->lang[0] = l0;
    s->lang[1] = l1;
}

void clip_mux(job *j, clip *c)
{
    static umd_mux mx;
    static sub_track subs[32];
    char h264[1200], mps[1200], part[1210];
    au_reader r = {0};
    gop_buf gops[2];
    audio_feed af[8];
    out_ctx oc;
    au_meta *meta;
    const uint8_t *d;
    uint32_t size, vi = 0, n;
    int cur = 0, ns = 0;
    umdv_stream streams[1 + 8 + 32];
    umd_clp_sub_map maps[32];

    clip_path(j, c, "video.264", h264, sizeof(h264));
    clip_path(j, c, "clip.MPS", mps, sizeof(mps));
    if (fix_timing(j, c))                   /* also a file that an earlier version left */
        remove(mps);
    meta = scan_video(c, h264, &n);
    if (n != c->frames)
        die("the video does not have the clip's picture count:", h264);
    c->end_pts = (uint32_t)frame_pts(c, n);

    memset(subs, 0, sizeof(subs));
    if (c->nsub)
        read_subs(j, c, subs, 0);
    snprintf(part, sizeof(part), "%s.part", mps);
    if ((oc.f = fopen(part, "wb")) == NULL || (r.f = fopen(h264, "rb")) == NULL)
        die("cannot open the mux files for", mps);
    memset(af, 0, sizeof(af));
    for (int t = 0; t < track_count(c); t++) {
        char file[32], at3[1200];
        snprintf(file, sizeof(file), "audio%d.at3", t);
        clip_path(j, c, file, at3, sizeof(at3));
        if ((af[t].f = fopen(at3, "rb")) == NULL || fseek(af[t].f, AT3_SKIP * AT3_FRAME, SEEK_SET) != 0)
            die("cannot read", at3);
        af[t].pts = CLIP_START;
    }
    umd_mux_init(&mx, write_pack, &oc);
    memset(gops, 0, sizeof(gops));
    /* A GOP is muxed once the next one is read and the sound 1 s past its end is given. */
    while (ar_next(&r, &d, &size)) {
        if (vi >= n)
            die("the stream changed after the scan:", h264);
        if (meta[vi].gop_start && gops[cur].count) {
            if (gops[cur ^ 1].count) {
                feed(&mx, c, af, subs, gops[cur ^ 1].last_dts + 90000);
                if (gop_flush(&mx, &gops[cur ^ 1]) < 0)
                    die("video mux error", NULL);
            }
            cur ^= 1;
        }
        gop_add(&gops[cur], d, size, &meta[vi]);
        vi++;
    }
    for (int k = 0; k < 2; k++) {
        gop_buf *g = &gops[cur ^ 1];
        if (g->count) {
            feed(&mx, c, af, subs, g->last_dts + 90000);
            if (gop_flush(&mx, g) < 0)
                die("video mux error", NULL);
        }
        cur ^= 1;
    }
    feed(&mx, c, af, subs, UINT64_MAX);
    if (umd_mux_finish(&mx) < 0 || fclose(oc.f) != 0)
        die("mux error in", part);
    fclose(r.f);
    free(r.buf);
    free(meta);
    for (int k = 0; k < 2; k++) {
        free(gops[k].data);
        free(gops[k].aus);
    }
    if (mx.stats.late_video || mx.stats.late_audio || mx.stats.late_sub)
        die("late packets: the stream would stall on a PSP:", mps);
    finish_file(part, mps);

    memset(streams, 0, sizeof(streams));
    streams[ns].stream_id = 0xE0;
    streams[ns].kind = UMDV_STREAM_VIDEO;
    streams[ns].attr[0] = c->rate == RATE_VIDEO ? 0x14 : 0x11;   /* 29.97 or 23.976 pictures a second */
    streams[ns++].attr[1] = c->wide ? 0x10 : 0x20;
    for (int t = 0; t < track_count(c); t++, ns++) {
        streams[ns].stream_id = 0xBD;
        streams[ns].sub_id = (uint8_t)t;
        streams[ns].kind = UMDV_STREAM_AUDIO;
        set_lang(&streams[ns], c->naudio ? c->audio[t].lang : "en");
        streams[ns].attr[4] = 0x02;
        streams[ns].attr[5] = 0x01;
    }
    for (int t = 0; t < c->nsub; t++, ns++) {
        streams[ns].stream_id = 0xBD;
        streams[ns].sub_id = (uint8_t)(0x80 + t);
        streams[ns].kind = UMDV_STREAM_SUBTITLE;
        set_lang(&streams[ns], c->sub[t].lang);
        streams[ns].attr[5] = 0x10;
        maps[t].sub_id = streams[ns].sub_id;
        maps[t].seek = &mx.sub_seek[t];
    }
    c->clp = umd_write_clp(CLIP_START, c->end_pts, streams, ns, &mx.video_seek, maps, c->nsub, &c->clp_size);
    if (!c->clp)
        die("cannot write the .CLP", NULL);
    for (int t = 0; t < 32; t++)
        free(subs[t].u);
    fprintf(stderr, "  %s: %.1f s, %.1f MB, %d audio, %d subtitle tracks (%u packets)%s\n", c->name,
            (double)(c->end_pts - CLIP_START) / 90000, (double)file_size(mps) / 1e6, track_count(c), c->nsub,
            mx.stats.sub_packs, c->interlaced ? ", deinterlaced" : c->rate == RATE_FILM ? ", NTSC film" :
            c->rate == RATE_TELECINE ? ", NTSC film from video" : c->rate == RATE_VIDEO ? ", NTSC video" : "");
    umd_mux_free(&mx);
}

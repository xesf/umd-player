/* dvdplay: plays one title of a DVD-Video image. See dvdplay.h for the threads. */
#include "dvdplay.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/ac3dec.h"
#include "../core/canvas.h"
#include "../core/dca/dts.h"
#include "../core/dvd_ifo.h"
#include "../core/dvd_lpcm.h"
#include "../core/dvd_nav.h"
#include "../core/dvd_pci.h"
#include "../core/dvd_spu.h"
#include "../core/icons.h"
#include "../core/iso9660.h"
#include "../core/mp2dec.h"
#include "../core/mpeg2dec.h"
#include "../core/mpeg_ps.h"
#include "../platform/platform.h"
#include "osd.h"
#include "resume.h"
#include "screen.h"
#include "volume.h"
#include "tempo.h"
#include "settings.h"

#define PCM_FRAMES   (48000 * 2)        /* 2 s of decoded sound */
#define VQ_MAX       6                  /* decoded frames waiting for display */
#define ES_MAX_BYTES (6u << 20)         /* compressed video queued, several seconds */
#define READ_SECTORS 16
#define WORKERS      3                  /* slice threads, the video thread included */
#define TOAST_US     2000000
#define BAR_US       3000000
#define SEEK_STEP    (10 * 90000)
#define QUIT_HOLD    1500000            /* us ○ is held to leave the disc, as for a UMD */
#define CATCH_UP     5400          /* 90 kHz: a picture this late is still shown, not dropped (60 ms) */
#define CLIP_MAX     (15ull * 60 * 90000)   /* longer titles are films or episodes: Skip clips leaves them */
#define NO_PTS       UINT64_MAX
#define UI_W         960

/* ---- worker pool for the MPEG-2 slices ---- */

typedef struct pool {
    plat_mutex *m;
    plat_cond *go, *done;
    plat_thread *t[WORKERS];
    int n, gen, left, count, quit;
    mpeg2dec_job job;
    void *arg;
} pool;

typedef struct worker_arg { pool *p; int k; } worker_arg;
static worker_arg worker_args[WORKERS];

static void pool_worker(void *user)
{
    worker_arg *a = user;
    pool *p = a->p;
    int seen = 0;
    for (;;) {
        plat_mutex_lock(p->m);
        while (p->gen == seen && !p->quit)
            plat_cond_wait(p->go, p->m);
        if (p->quit) {
            plat_mutex_unlock(p->m);
            return;
        }
        seen = p->gen;
        int run = a->k < p->count;
        plat_mutex_unlock(p->m);
        if (run)
            p->job(p->arg, a->k);
        plat_mutex_lock(p->m);
        if (--p->left == 0)
            plat_cond_broadcast(p->done);
        plat_mutex_unlock(p->m);
    }
}

static void pool_exec(void *user, mpeg2dec_job job, void *arg, int count)
{
    pool *p = user;
    plat_mutex_lock(p->m);
    p->job = job;
    p->arg = arg;
    p->count = count;
    p->left = p->n - 1;
    p->gen++;
    plat_cond_broadcast(p->go);
    plat_mutex_unlock(p->m);
    job(arg, 0);
    plat_mutex_lock(p->m);
    while (p->left > 0)
        plat_cond_wait(p->done, p->m);
    plat_mutex_unlock(p->m);
}

static int pool_start(pool *p)
{
    p->m = plat_mutex_create();
    p->go = plat_cond_create();
    p->done = plat_cond_create();
    if (!p->m || !p->go || !p->done)
        return -1;
    p->n = 1;
    for (int k = 1; k < WORKERS; k++) {
        worker_args[k].p = p;
        worker_args[k].k = k;
        if (!(p->t[k] = plat_thread_start(pool_worker, &worker_args[k], "mpeg2 slices")))
            break;
        p->n++;
    }
    return 0;
}

static void pool_stop(pool *p)
{
    if (!p->m)
        return;
    plat_mutex_lock(p->m);
    p->quit = 1;
    plat_cond_broadcast(p->go);
    plat_mutex_unlock(p->m);
    for (int k = 1; k < WORKERS; k++)
        plat_thread_join(p->t[k]);
    plat_cond_destroy(p->go);
    plat_cond_destroy(p->done);
    plat_mutex_destroy(p->m);
}

/* ---- the player ---- */

typedef struct sub_unit {
    struct sub_unit *next;
    uint64_t pts;
    uint32_t size;
    uint8_t data[];
} sub_unit;

enum { ROW_AUDIO, ROW_VOLUME, ROW_SUBTITLES, ROW_ANGLE, ROW_SPEED, ROW_SCREEN, ROW_CHAPTER, MENU_ROWS };   /* Angle only for titles with several */

typedef struct es_pkt {
    struct es_pkt *next;
    uint64_t pts;
    uint32_t size;
    uint8_t data[];
} es_pkt;

struct dvdplay {
    umd_source src;
    iso_volume vol;
    dvd_disc disc;
    int ti;
    const dvd_title *t;
    const dvd_vts *vts;
    uint64_t *cell_start;       /* title time of each cell, 90 kHz */
    uint64_t length;
    char key[128], name[64];
    crop_rect active;           /* the picture inside black borders found so far; w 0 for none */
    uint64_t looked_us;
    const plat_frame *looked_at;
    int sar_w, sar_h;

    plat_mutex *lock;
    plat_cond *cond;
    plat_thread *reader, *vthread;
    volatile int quit;
    pool pool;

    /* seeking: main sets target and bumps gen; the threads restart from it */
    uint32_t gen;
    uint64_t target;

    /* compressed video: reader -> video thread */
    es_pkt *es_head, *es_tail;
    uint32_t es_bytes, es_count;
    int eof;                    /* the reader passed the title's last sector */
    int video_done;             /* the video thread decoded everything after eof */

    /* decoded frames: video thread -> main */
    struct { plat_frame *f; uint64_t pts; int interlaced; } vq[VQ_MAX];
    int vq_n;
    int video_w, video_h;

    /* sound: reader -> audio callback */
    int audio_index;            /* logical stream, -1 for none */
    int16_t *pcm;
    uint32_t pcm_read, pcm_count;
    int pcm_timeline;           /* pcm_start_pts is set */
    uint64_t pcm_start_pts;     /* time of the first sample after the last seek */
    uint64_t pcm_written;       /* samples written since then */
    soundlog log;               /* what the callback gave since then: the clock reads it */
    tempo tempo;                /* the time stretch, on while the speed is not 1x */
    int speed;                  /* the speed the user chose (tempo_speed); the callback reads it */
    double wall_speed;          /* the speed the wall clock runs at */
    uint64_t played_base;       /* plat_audio_played() at the last seek */
    int audio_go;               /* the callback may play */
    int audio_ended;            /* the title's sound is over: the clock goes on by the wall clock */
    uint64_t last_clock;
    int has_audio;

    /* main thread */
    plat_frame *shown;
    uint64_t shown_pts;
    int shown_interlaced;
    int started;                /* a picture is out since the last seek */
    int paused, leave, next_title, finished;
    uint64_t circle_since;      /* when ○ was pressed and held (held 1.5 s, it leaves the disc) */
    uint64_t wall_base_us, wall_base_pts;
    screen_mode mode;
    canvas ui;
    osd_view osd_drawn;
    int osd_valid;
    uint32_t osd_id;
    plat_present_info present;
    int dirty;
    char toast[64];
    icon_id toast_icon;
    uint64_t toast_until, bar_until, last_awake;
    dvdplay_stats stats;
    /* subtitles: reader -> main */
    int sub_index;              /* logical stream, -1 for off */
    int forced_index;           /* with subtitles off: a forced stream (extension 9), shown all the same */
    sub_unit *sub_head, *sub_tail;
    int sub_count;
    dvd_spu sub;                /* the picture of the last unit, rgba NULL for none */
    uint64_t sub_start, sub_stop;
    uint32_t sub_overlay_id;
    int sub_shown;
    /* the options panel */
    int menu_open, menu_row, menu_chapter;
    int angle;                  /* camera angle, 1-based, of p->t->angles */
    /* what plays: a title (base_lba is its title set's VOB start), or with the disc's menus
       a program chain from the navigation machine (absolute sectors, base_lba 0) */
    uint32_t base_lba;
    dvd_nav *nav;
    nav_play np;
    dvd_title pl_title;
    dvd_vts pl_vts;
    uint8_t *cell_still, *cell_cmd;
    int cap;                    /* cells the playlist arrays hold */
    int audio_open;             /* plat_audio_open succeeded */
    volatile int reader_stop;   /* the reader thread is to end (a new program chain) */
    int eof_cell;               /* the cell the reader stopped after */
    int holding;                /* 1: a cell's still, 2: the program chain's still */
    uint64_t hold_until;        /* plat_time_us, UINT64_MAX for as long as it takes */
    int skip;                   /* × in a menu clip without buttons: end the cell now */
    struct hli_unit { struct hli_unit *next; uint64_t at, end; dvd_hli h; } *hli_head, *hli_tail;
    dvd_hli hli;                /* the buttons now */
    /* the VOBUs' prohibited operations (PCI vobu_uop_ctl), in the order they are due */
    struct { uint64_t at; uint32_t uops; } uq[32];
    int uq_n;
    uint32_t vobu_uops, uq_last;   /* now; the last one queued */
    int hli_on, button;         /* button: highlighted, 1-based */
    uint64_t hli_end;
    int menu_sub;               /* the menu domains' subpicture stream ID */
    uint64_t tick_at;
    uint64_t decode_us;         /* time in mpeg2dec_feed, for the timing log */
    uint32_t decode_n;
    uint64_t perf_at;
    dvdplay_stats perf_prev;
    int full_power;             /* the CPU went to full speed because pictures came late */
};

static int nav_next(dvdplay *p);
static void pick_forced(dvdplay *p);

static void toast(dvdplay *p, icon_id icon, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->toast, sizeof p->toast, fmt, ap);
    va_end(ap);
    plat_log("%s\n", p->toast);
    p->toast_icon = icon;
    p->toast_until = plat_time_us() + TOAST_US;
}

/* ---- reader thread ---- */

typedef struct reader_state {
    uint32_t gen;               /* the seek the reader is serving */
    ac3dec *ac3;
    mp2dec *mp2;
    dtsdec *dts;
    float dch[DTS_MAX_CHANNELS][DTS_MAX_SAMPLES];
    uint8_t abuf[16384];
    uint32_t alen;
    struct { uint32_t at; uint64_t pts; } apts[16];   /* frames that start at abuf offsets */
    int apts_n;
    uint64_t next_apts;
    float l[DTS_MAX_SAMPLES], r[DTS_MAX_SAMPLES];   /* the longest frame of the three codecs */
    float ch[AC3_MAX_CHANNELS][AC3_FRAME_SAMPLES];
    int16_t s16[DTS_MAX_SAMPLES * 2];
    dvd_lpcm lpcm;
    uint8_t sbuf[65536];        /* the subtitle unit being collected */
    uint32_t slen, ssize;
    uint64_t spts;
} reader_state;

static int sector_read(dvdplay *p, uint32_t lba, uint32_t n, uint8_t *dst)
{
    return p->src.read_sectors(p->src.user, lba, n, dst);
}

/* The VOBU start time from a navigation pack (the PCI packet), or NO_PTS. */
static uint64_t nav_start_uops(const uint8_t *s, uint32_t *uops);

static uint64_t nav_start(const uint8_t *s)
{
    return nav_start_uops(s, NULL);
}

/* The VOBU start time of a navigation pack, NO_PTS for other sectors; *uops gets the VOBU's
   prohibited operations. */
static uint64_t nav_start_uops(const uint8_t *s, uint32_t *uops)
{
    uint32_t q;
    if (memcmp(s, "\0\0\1\xBA", 4) != 0)
        return NO_PTS;
    q = 14 + (s[13] & 7);
    if (memcmp(s + q, "\0\0\1\xBB", 4) == 0)
        q += 6 + (uint32_t)(s[q + 4] << 8 | s[q + 5]);
    if (q + 0x20 > UMD_SECTOR_SIZE || memcmp(s + q, "\0\0\1\xBF", 4) != 0 || s[q + 6] != 0)
        return NO_PTS;
    const uint8_t *pci = s + q + 7;
    if (uops)
        *uops = (uint32_t)pci[8] << 24 | (uint32_t)pci[9] << 16 | (uint32_t)pci[10] << 8 | pci[11];
    return (uint64_t)pci[12] << 24 | (uint64_t)pci[13] << 16 | (uint64_t)pci[14] << 8 | pci[15];
}

/* The start and end times of the VOBU a navigation pack starts, NO_PTS for other sectors. */
static uint64_t nav_times(const uint8_t *s, uint64_t *end)
{
    uint64_t t = nav_start(s);
    if (t != NO_PTS) {
        uint32_t q = 14 + (s[13] & 7);
        if (memcmp(s + q, "\0\0\1\xBB", 4) == 0)
            q += 6 + (uint32_t)(s[q + 4] << 8 | s[q + 5]);
        const uint8_t *pci = s + q + 7;
        *end = (uint64_t)pci[16] << 24 | (uint64_t)pci[17] << 16 | (uint64_t)pci[18] << 8 | pci[19];
    }
    return t;
}

/* The interleaved unit a navigation pack starts (its DSI packet, sml_pbi): the unit's last
   sector and the start of the angle's next unit, relative to the pack. Returns 0 when the pack
   is not in an interleaved unit. */
static int nav_ilvu(const uint8_t *s, uint32_t *end_rel, uint32_t *next_rel)
{
    uint32_t q = 0;
    ps_packet pk;
    while (q < UMD_SECTOR_SIZE && ps_next(s, UMD_SECTOR_SIZE, &q, &pk) == PS_OK) {
        if (pk.stream_id != PS_STREAM_PRIVATE2 || pk.size < 0x30 || pk.data[0] != 1)
            continue;
        const uint8_t *dsi = pk.data + 1;
        if (!(dsi[0x20] & 0x40))
            return 0;
        *end_rel = (uint32_t)dsi[0x22] << 24 | (uint32_t)dsi[0x23] << 16 | (uint32_t)dsi[0x24] << 8 | dsi[0x25];
        *next_rel = (uint32_t)dsi[0x26] << 24 | (uint32_t)dsi[0x27] << 16 | (uint32_t)dsi[0x28] << 8 | dsi[0x29];
        return 1;
    }
    return 0;
}

/* Waits, with the lock held, until n more frames fit in the ring. A chunk of sectors can bring
   more sound than the reader's check before it left room for (a disc that packs its sound
   densely), and dropping it would put the sound clock behind the pictures. Only while the sound
   plays, so nothing waits for a ring that is not being emptied. */
static void pcm_wait_room(dvdplay *p, const reader_state *rs, uint32_t n)
{
    while (p->pcm_count + n > PCM_FRAMES && p->audio_open && p->started && !p->audio_ended &&
           rs->gen == p->gen && !p->quit && !p->reader_stop)
        plat_cond_wait(p->cond, p->lock);
}

/* Writes one decoded AC-3 frame to the ring, keeping the ring's timeline continuous: small gaps
   become silence and overlaps are dropped. Called with the lock held. */
static void pcm_put(dvdplay *p, const int16_t *s, uint32_t n, uint64_t pts)
{
    if (!p->pcm_timeline) {
        p->pcm_timeline = 1;
        p->pcm_start_pts = pts;
        p->pcm_written = 0;
    }
    int64_t expect = (int64_t)(p->pcm_start_pts + p->pcm_written * 15 / 8);
    int64_t diff = (int64_t)pts - expect;
    uint32_t skip = 0, pad = 0;
    if (diff > 2880 && diff < 90000)
        pad = (uint32_t)(diff * 8 / 15);
    else if (diff < -2880 && diff > -90000)
        skip = (uint32_t)(-diff * 8 / 15);
    if (skip >= n)
        return;
    for (uint32_t i = 0; i < pad + n - skip && p->pcm_count < PCM_FRAMES; i++) {
        uint32_t w = (p->pcm_read + p->pcm_count) % PCM_FRAMES;
        const int16_t *v = i < pad ? NULL : s + (i - pad + skip) * 2;
        p->pcm[w * 2] = v ? v[0] : 0;
        p->pcm[w * 2 + 1] = v ? v[1] : 0;
        p->pcm_count++;
        p->pcm_written++;
    }
}

enum { CODEC_AC3, CODEC_MP2, CODEC_DTS };

/* AC-3, MPEG-1 Layer II or DTS bytes: frames are cut from the stream and decoded into the
   ring. pts belongs to the first frame that starts at or after offset first. */
static void audio_bytes(dvdplay *p, reader_state *rs, const uint8_t *d, uint32_t n, uint64_t pts, uint32_t first, int codec)
{
    int mp2 = codec == CODEC_MP2;
    uint64_t frame_ticks = 0;
    int frame_samples = 0;
    if (rs->alen + n > sizeof rs->abuf)
        rs->alen = rs->apts_n = 0;            /* lost sync: start again */
    if (pts != NO_PTS && rs->apts_n < 16) {
        rs->apts[rs->apts_n].at = rs->alen + first;
        rs->apts[rs->apts_n].pts = pts;
        rs->apts_n++;
    }
    memcpy(rs->abuf + rs->alen, d, n);
    rs->alen += n;

    uint32_t pos = 0;
    for (;;) {
        uint32_t fsize = 0;
        for (; pos + 7 <= rs->alen; pos++) {
            ac3_info ai;
            mp2_info mi;
            dts_info di;
            if (codec == CODEC_MP2 && mp2_parse_info(rs->abuf + pos, rs->alen - pos, &mi) == 0 && mi.sample_rate == 48000) {
                fsize = mi.frame_size;
                frame_samples = MP2_FRAME_SAMPLES;
                break;
            }
            if (codec == CODEC_AC3 && ac3_parse_info(rs->abuf + pos, rs->alen - pos, &ai) == 0) {
                fsize = ai.frame_size;
                frame_samples = AC3_FRAME_SAMPLES;
                break;
            }
            if (codec == CODEC_DTS && dts_parse_info(rs->abuf + pos, rs->alen - pos, &di) == 0 && di.sample_rate == 48000 &&
                di.samples > 0 && di.samples <= DTS_MAX_SAMPLES) {
                fsize = di.frame_size;
                frame_samples = di.samples;
                break;
            }
        }
        if (!fsize || pos + fsize > rs->alen)
            break;
        frame_ticks = (uint64_t)frame_samples * 15 / 8;
        uint64_t fpts = rs->next_apts;
        for (int k = 0; k < rs->apts_n; k++)
            if (rs->apts[k].at <= pos)
                fpts = rs->apts[k].pts;
        int keep = 0;
        for (int k = 0; k < rs->apts_n; k++)
            if (rs->apts[k].at > pos)
                rs->apts[keep++] = rs->apts[k];
        rs->apts_n = keep;
        float *out[AC3_MAX_CHANNELS];
        for (int c = 0; c < AC3_MAX_CHANNELS; c++)
            out[c] = rs->ch[c];
        int ok;
        if (codec == CODEC_DTS) {
            float *dout[DTS_MAX_CHANNELS];
            for (int c = 0; c < DTS_MAX_CHANNELS; c++)
                dout[c] = rs->dch[c];
            ok = dtsdec_decode(rs->dts, rs->abuf + pos, fsize, dout) >= 0;
            if (ok)
                dtsdec_downmix(rs->dts, dout, rs->l, rs->r, frame_samples);
        } else {
            ok = mp2 ? mp2dec_decode(rs->mp2, rs->abuf + pos, fsize, rs->l, rs->r) == 0
                     : ac3dec_decode(rs->ac3, rs->abuf + pos, fsize, out) >= 0;
            if (ok && !mp2)
                ac3dec_downmix(rs->ac3, out, rs->l, rs->r);
        }
        if (ok && fpts != NO_PTS) {
            for (int i = 0; i < frame_samples; i++) {
                float a = rs->l[i] * 32768.0f, b = rs->r[i] * 32768.0f;
                rs->s16[2 * i] = (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a);
                rs->s16[2 * i + 1] = (int16_t)(b > 32767 ? 32767 : b < -32768 ? -32768 : b);
            }
            plat_mutex_lock(p->lock);
            pcm_wait_room(p, rs, (uint32_t)frame_samples);
            if (rs->gen == p->gen && fpts + frame_ticks >= p->target)
                pcm_put(p, rs->s16, (uint32_t)frame_samples, fpts);
            plat_mutex_unlock(p->lock);
        }
        if (fpts != NO_PTS)
            rs->next_apts = fpts + frame_ticks;
        pos += fsize;
    }
    memmove(rs->abuf, rs->abuf + pos, rs->alen - pos);
    rs->alen -= pos;
    for (int k = 0; k < rs->apts_n; k++)
        rs->apts[k].at -= pos;
}

/* LPCM: decoded straight into the ring (src/core/dvd_lpcm.c). */
static void lpcm_bytes(dvdplay *p, reader_state *rs, const uint8_t *d, uint32_t n, uint64_t pts)
{
    int out = dvd_lpcm_decode(&rs->lpcm, d + 1, n - 1, rs->s16, AC3_FRAME_SAMPLES);
    if (pts == NO_PTS)
        pts = rs->next_apts;
    if (pts != NO_PTS && out > 0) {
        plat_mutex_lock(p->lock);
        pcm_wait_room(p, rs, (uint32_t)out);
        if (rs->gen == p->gen && pts + (uint64_t)out * 15 / 8 >= p->target)
            pcm_put(p, rs->s16, (uint32_t)out, pts);
        plat_mutex_unlock(p->lock);
        rs->next_apts = pts + (uint64_t)out * 15 / 8;
    }
}

/* Cell and sector where title time t is: proportional inside the cell, then forward to the
   next VOBU (a navigation pack), where an I picture starts. */
/* The first navigation pack at or after sector s (up to limit): its sector, and its VOBU start
   time in *ptm. UINT32_MAX when there is none. */
static uint32_t nav_at_or_after(dvdplay *p, uint32_t s, uint32_t limit, uint64_t *ptm)
{
    uint8_t buf[32 * UMD_SECTOR_SIZE];
    while (s <= limit) {
        uint32_t n = limit + 1 - s < 32 ? limit + 1 - s : 32;
        if (sector_read(p, p->base_lba + s, n, buf) < 0)
            return UINT32_MAX;
        for (uint32_t k = 0; k < n; k++) {
            uint64_t t = nav_start(buf + k * UMD_SECTOR_SIZE);
            if (t != NO_PTS) {
                *ptm = t;
                return s + k;
            }
        }
        s += n;
    }
    return UINT32_MAX;
}

/* Cell and sector where title time t is: a binary search on the VOBU start times of the cell's
   navigation packs, so a seek lands on the VOBU that holds t (an I picture starts it). */
static void locate(dvdplay *p, uint64_t t, int *cell, uint32_t *sector)
{
    int c = 0;
    while (c + 1 < p->t->ncells && p->cell_start[c + 1] <= t)
        c++;
    const dvd_cell *cl = &p->t->cells[c];
    uint64_t into = t > p->cell_start[c] ? t - p->cell_start[c] : 0, first_ptm;
    *cell = c;
    *sector = cl->first;
    if (cl->interleaved) {
        /* An angle block: a sector found by searching could belong to another angle, so walk
           the angle's interleaved units from the first, through their links, to the last one
           that starts at or before t. */
        uint8_t s[UMD_SECTOR_SIZE];
        uint32_t at = cl->first;
        uint64_t first = NO_PTS;
        for (int units = 0; units < 4000 && into >= 45000 && at <= cl->last; units++) {
            uint32_t e, nx;
            uint64_t ptm;
            if (sector_read(p, p->base_lba + at, 1, s) < 0 || (ptm = nav_start(s)) == NO_PTS)
                break;
            if (first == NO_PTS)
                first = ptm;
            if (ptm < first || ptm - first > into)
                break;
            *sector = at;
            if (!nav_ilvu(s, &e, &nx) || nx == 0 || nx == 0x7FFFFFFF)
                break;
            at += nx;
        }
        plat_log("dvd: seek into angle block cell %d: unit at sector %u (cell %u..%u)\n", c + 1, (unsigned)*sector,
                 (unsigned)cl->first, (unsigned)cl->last);
        return;
    }
    if (into < 45000 || nav_at_or_after(p, cl->first, cl->first, &first_ptm) != cl->first)
        return;
    uint64_t want = first_ptm + into;
    uint32_t lo = cl->first, hi = cl->last_vobu;      /* lo: a VOBU that starts at or before want */
    for (int probes = 0; probes < 24 && hi > lo + 1; probes++) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint64_t ptm;
        uint32_t at = nav_at_or_after(p, mid, hi, &ptm);
        if (at == UINT32_MAX || at >= hi) {
            hi = mid;
            continue;
        }
        if (ptm <= want)
            lo = at;
        else
            hi = mid;
    }
    *sector = lo;
}

static void clear_queues(dvdplay *p)
{
    p->uq_n = 0;
    p->uq_last = UINT32_MAX;
    while (p->es_head) {
        es_pkt *n = p->es_head->next;
        free(p->es_head);
        p->es_head = n;
    }
    p->es_tail = NULL;
    p->es_bytes = p->es_count = 0;
    while (p->sub_head) {
        sub_unit *n = p->sub_head->next;
        free(p->sub_head);
        p->sub_head = n;
    }
    p->sub_tail = NULL;
    p->sub_count = 0;
    while (p->hli_head) {
        struct hli_unit *n = p->hli_head->next;
        free(p->hli_head);
        p->hli_head = n;
    }
    p->hli_tail = NULL;
    p->pcm_read = p->pcm_count = 0;
    p->pcm_timeline = 0;
    tempo_reset(&p->tempo);
    p->audio_go = 0;
    p->eof = 0;
    p->video_done = 0;
}

static void reader_main(void *user)
{
    dvdplay *p = user;
    reader_state *rs = calloc(1, sizeof *rs);
    uint8_t *buf = malloc(READ_SECTORS * UMD_SECTOR_SIZE);
    uint32_t gen = 0;
    int cell = 0, audio_id = -1, sub_id = -1;
    uint32_t sector = 0, ilvu_end = UINT32_MAX, ilvu_next = UINT32_MAX;
    int64_t offset = 0;
    uint64_t last_end = NO_PTS;   /* the end time of the last VOBU read, as on the disc */

    if (!rs || !buf || !(rs->ac3 = ac3dec_open()) || !(rs->mp2 = mp2dec_open()) || !(rs->dts = dtsdec_open()))
        goto out;
    plat_mutex_lock(p->lock);
    gen = p->gen - 1;           /* start with a "seek" to the target */
    for (;;) {
        if (p->quit || p->reader_stop)
            break;
        if (gen != p->gen) {
            gen = p->gen;
            rs->gen = gen;
            uint64_t target = p->target;
            audio_id = p->audio_index >= 0 ? p->t->audio_id[p->audio_index] : -1;
            sub_id = p->nav && p->np.domain != NAV_VTST ? p->menu_sub
                   : p->sub_index >= 0 ? p->t->subp_id[p->sub_index]
                   : p->forced_index >= 0 ? p->t->subp_id[p->forced_index] : -1;
            rs->slen = rs->ssize = 0;
            memset(&rs->lpcm, 0, sizeof rs->lpcm);
            clear_queues(p);
            plat_cond_broadcast(p->cond);
            plat_mutex_unlock(p->lock);
            locate(p, target, &cell, &sector);
            ilvu_end = ilvu_next = UINT32_MAX;
            rs->alen = 0;
            rs->apts_n = 0;
            rs->next_apts = NO_PTS;
            /* The cell's clock: its first VOBU starts at the cell's place on the title timeline. */
            uint8_t s[UMD_SECTOR_SIZE];
            uint64_t s_ptm = NO_PTS;
            if (sector_read(p, (p->base_lba + p->t->cells[cell].first), 1, s) == 0)
                s_ptm = nav_start(s);
            offset = s_ptm == NO_PTS ? 0 : (int64_t)p->cell_start[cell] - (int64_t)s_ptm;
            last_end = NO_PTS;
            plat_mutex_lock(p->lock);
            continue;
        }
        if (p->eof || p->es_bytes > ES_MAX_BYTES || (p->has_audio && p->pcm_count > PCM_FRAMES - 3 * AC3_FRAME_SAMPLES)) {
            plat_cond_wait(p->cond, p->lock);
            continue;
        }
        plat_mutex_unlock(p->lock);

        const dvd_cell *cl = &p->t->cells[cell];
        uint32_t n = cl->last + 1 - sector;
        if (n > READ_SECTORS)
            n = READ_SECTORS;
        if (cl->interleaved && ilvu_end != UINT32_MAX && ilvu_end >= sector && ilvu_end + 1 - sector < n)
            n = ilvu_end + 1 - sector;
        uint32_t jump = UINT32_MAX;     /* the next sector to read when a unit ends in this chunk */
        if (sector_read(p, (p->base_lba + sector), n, buf) < 0)
            n = 0;
        for (uint32_t k = 0; k < n; k++) {
            const uint8_t *s = buf + k * UMD_SECTOR_SIZE;
            uint32_t pos = 0;
            ps_packet pk;
            uint64_t v_end, v_start = nav_times(s, &v_end);
            if (sector + k == cl->first) {
                if (v_start != NO_PTS)
                    offset = (int64_t)p->cell_start[cell] - (int64_t)v_start;
            } else if (v_start != NO_PTS && last_end != NO_PTS && !cl->interleaved &&
                       ((int64_t)v_start - (int64_t)last_end > 45000 || (int64_t)last_end - (int64_t)v_start > 45000)) {
                /* The disc's clock jumps inside the cell (Ruin Explorers' menus start with the end
                   of their loop): keep the timeline going on from the VOBU before. */
                plat_log("dvd: time stamps jump from %.3f to %.3f s in cell %d\n", last_end / 90000.0,
                         v_start / 90000.0, cell + 1);
                offset += (int64_t)last_end - (int64_t)v_start;
            }
            if (v_start != NO_PTS)
                last_end = v_end;
            uint32_t vu;
            uint64_t vs = p->nav ? nav_start_uops(s, &vu) : NO_PTS;
            if (vs != NO_PTS && vu != p->uq_last) {
                /* the VOBU's prohibited operations, due when its first picture shows */
                plat_mutex_lock(p->lock);
                if (gen == p->gen && p->uq_n < (int)(sizeof p->uq / sizeof p->uq[0])) {
                    p->uq[p->uq_n].at = (uint64_t)((int64_t)vs + offset < 0 ? 0 : (int64_t)vs + offset);
                    p->uq[p->uq_n++].uops = vu;
                    p->uq_last = vu;
                }
                plat_mutex_unlock(p->lock);
            }
            if (p->nav && nav_start(s) != NO_PTS) {
                /* buttons: new highlight information, on the playlist's timeline */
                struct hli_unit *h = malloc(sizeof *h);
                if (h && dvd_pci_parse(s, &h->h) == 1 && (h->h.status == 1 || h->h.status == 3)) {
                    h->next = NULL;
                    h->at = (uint64_t)((int64_t)h->h.start + offset < 0 ? 0 : (int64_t)h->h.start + offset);
                    h->end = h->h.end > h->h.start ? (uint64_t)((int64_t)h->h.end + offset) : NO_PTS;
                    plat_mutex_lock(p->lock);
                    if (gen == p->gen && (!p->hli_tail || memcmp(&p->hli_tail->h, &h->h, sizeof h->h) != 0)) {
                        if (p->hli_tail)
                            p->hli_tail->next = h;
                        else
                            p->hli_head = h;
                        p->hli_tail = h;
                        h = NULL;
                    }
                    plat_mutex_unlock(p->lock);
                }
                free(h);
            }
            if (cl->interleaved) {
                uint32_t e, nx;
                if (nav_start(s) != NO_PTS && nav_ilvu(s, &e, &nx)) {
                    ilvu_end = sector + k + e;
                    ilvu_next = nx == 0x7FFFFFFF || nx == 0 ? UINT32_MAX : sector + k + nx;
                }
            }
            while (pos < UMD_SECTOR_SIZE && ps_next(s, UMD_SECTOR_SIZE, &pos, &pk) == PS_OK) {
                uint64_t pts = pk.pts == PS_NO_TS ? NO_PTS : (uint64_t)((int64_t)pk.pts + offset);
                if (pk.pts != PS_NO_TS && (int64_t)pk.pts + offset < 0)
                    pts = 0;
                if (pk.stream_id == PS_STREAM_VIDEO0 && pk.size > 0) {
                    es_pkt *e = malloc(sizeof *e + pk.size);
                    if (!e)
                        continue;
                    e->next = NULL;
                    e->pts = pts;
                    e->size = pk.size;
                    memcpy(e->data, pk.data, pk.size);
                    plat_mutex_lock(p->lock);
                    if (gen == p->gen) {
                        if (p->es_tail)
                            p->es_tail->next = e;
                        else
                            p->es_head = e;
                        p->es_tail = e;
                        p->es_bytes += pk.size;
                        p->es_count++;
                        plat_cond_broadcast(p->cond);
                        e = NULL;
                    }
                    plat_mutex_unlock(p->lock);
                    free(e);
                } else if (pk.stream_id == PS_STREAM_PRIVATE1 && sub_id >= 0 && pk.sub_id == sub_id && pk.size > 1) {
                    /* a subtitle unit spans packets; the first one has its time stamp */
                    const uint8_t *d = pk.data + 1;
                    uint32_t n = pk.size - 1;
                    if (rs->slen == 0) {
                        if (pts == NO_PTS)
                            continue;
                        rs->spts = pts;
                        rs->ssize = dvd_spu_size(d, n);
                    }
                    if (rs->ssize < 4 || rs->slen + n > sizeof rs->sbuf) {
                        rs->slen = rs->ssize = 0;
                        continue;
                    }
                    memcpy(rs->sbuf + rs->slen, d, n);
                    rs->slen += n;
                    if (rs->slen >= rs->ssize) {
                        sub_unit *u = malloc(sizeof *u + rs->ssize);
                        if (u) {
                            u->next = NULL;
                            u->pts = rs->spts;
                            u->size = rs->ssize;
                            memcpy(u->data, rs->sbuf, rs->ssize);
                            plat_mutex_lock(p->lock);
                            if (gen == p->gen && p->sub_count < 256) {
                                if (p->sub_tail)
                                    p->sub_tail->next = u;
                                else
                                    p->sub_head = u;
                                p->sub_tail = u;
                                p->sub_count++;
                                u = NULL;
                            }
                            plat_mutex_unlock(p->lock);
                            free(u);
                        }
                        rs->slen = rs->ssize = 0;
                    }
                } else if (pk.stream_id == PS_STREAM_PRIVATE1 && audio_id >= 0xA0 && audio_id < 0xA8 &&
                           pk.sub_id == audio_id && pk.size > 1) {
                    lpcm_bytes(p, rs, pk.data, pk.size, pts);
                } else if (pk.stream_id == PS_STREAM_PRIVATE1 && audio_id >= 0x80 && audio_id < 0x88 &&
                           pk.sub_id == audio_id && pk.size > 4) {
                    /* sub ID, frame count, offset of the first frame after these 4 bytes, plus 1 */
                    uint32_t first = (uint32_t)(pk.data[2] << 8 | pk.data[3]);
                    audio_bytes(p, rs, pk.data + 4, pk.size - 4, pts, first ? first - 1 : 0, CODEC_AC3);
                } else if (pk.stream_id == PS_STREAM_PRIVATE1 && audio_id >= 0x88 && audio_id < 0x90 &&
                           pk.sub_id == audio_id && pk.size > 4) {
                    uint32_t first = (uint32_t)(pk.data[2] << 8 | pk.data[3]);
                    audio_bytes(p, rs, pk.data + 4, pk.size - 4, pts, first ? first - 1 : 0, CODEC_DTS);
                } else if (pk.stream_id == audio_id && audio_id >= 0xC0 && audio_id < 0xC8 && pk.size > 0) {
                    audio_bytes(p, rs, pk.data, pk.size, pts, 0, CODEC_MP2);
                }
            }
            if (cl->interleaved && sector + k == ilvu_end) {
                /* the end of this angle's unit: the next one follows the other angles' units */
                /* only forward: the cell's last unit can point back, which would loop for ever */
                jump = ilvu_next != UINT32_MAX && ilvu_next > sector + k && ilvu_next <= cl->last ? ilvu_next : cl->last + 1;
                ilvu_end = UINT32_MAX;
                break;
            }
        }
        sector = jump != UINT32_MAX ? jump : sector + n;
        plat_mutex_lock(p->lock);
        if (gen != p->gen)
            continue;
        if (n == 0 || sector > cl->last) {
            p->eof_cell = cell;
            /* With menus, a cell with a still time or a command ends the reading: the
               navigation machine decides what follows it. */
            if (cell + 1 < p->t->ncells && !(p->nav && (p->cell_still[cell] || p->cell_cmd[cell]))) {
                cell++;
                sector = p->t->cells[cell].first;
                ilvu_end = ilvu_next = UINT32_MAX;
            } else {
                p->eof = 1;
                plat_cond_broadcast(p->cond);
            }
        }
    }
    plat_mutex_unlock(p->lock);
out:
    if (rs) {
        ac3dec_close(rs->ac3);
        mp2dec_close(rs->mp2);
        dtsdec_close(rs->dts);
    }
    free(rs);
    free(buf);
}

/* ---- video thread ---- */

static void video_main(void *user)
{
    dvdplay *p = user;
    mpeg2dec *dec = mpeg2dec_open();
    uint32_t gen = 0;
    uint64_t next_pts = NO_PTS;
    int flushed = 0;

    if (!dec)
        return;
    if (p->pool.n > 1)
        mpeg2dec_set_threads(dec, pool_exec, &p->pool, p->pool.n);
    plat_mutex_lock(p->lock);
    gen = p->gen;
    while (!p->quit) {
        if (gen != p->gen) {
            gen = p->gen;
            plat_mutex_unlock(p->lock);
            mpeg2dec_reset(dec);
            next_pts = NO_PTS;
            flushed = 0;
            plat_mutex_lock(p->lock);
            continue;
        }
        es_pkt *e = p->es_head;
        if (!e) {
            if (p->eof && !flushed) {
                flushed = 1;
                plat_mutex_unlock(p->lock);
                mpeg2dec_flush(dec);
                plat_mutex_lock(p->lock);
                /* fall through to take the last frames */
            } else {
                if (p->eof && flushed && !p->video_done) {
                    p->video_done = 1;
                    plat_cond_broadcast(p->cond);
                }
                plat_cond_wait(p->cond, p->lock);
                continue;
            }
        } else {
            p->es_head = e->next;
            if (!p->es_head)
                p->es_tail = NULL;
            p->es_bytes -= e->size;
            p->es_count--;
            plat_cond_broadcast(p->cond);     /* room for the reader */
            plat_mutex_unlock(p->lock);
            uint64_t t0 = plat_time_us();
            int r = mpeg2dec_feed(dec, e->data, e->size, e->pts == NO_PTS ? MPEG2_NO_PTS : e->pts);
            p->decode_us += plat_time_us() - t0;
            if (r < 0) {
                static int logs;
                if (logs++ < 10)
                    plat_log("MPEG-2: %s\n", mpeg2dec_error(dec));
            }
            free(e);
            plat_mutex_lock(p->lock);
        }

        mpeg2dec_frame fr;
        plat_mutex_unlock(p->lock);
        while (mpeg2dec_output(dec, &fr)) {
            int dur = fr.frame_rate_code == 3 ? 3600 : fr.frame_rate_code == 4 ? 3003 : fr.frame_rate_code == 5 ? 3000 : 3600;
            uint64_t pts = fr.pts != MPEG2_NO_PTS ? fr.pts : next_pts;
            if (pts == NO_PTS)
                continue;                      /* before the first time stamp after a seek */
            next_pts = pts + (uint64_t)(fr.repeat_first_field ? dur * 3 / 2 : dur);
            plat_mutex_lock(p->lock);
            p->stats.decoded++;
            p->decode_n++;
            if (gen != p->gen || pts + (uint64_t)dur < p->target) {
                plat_mutex_unlock(p->lock);
                continue;                      /* a seek came, or the picture is before its target */
            }
            while (p->vq_n >= VQ_MAX && gen == p->gen && !p->quit)
                plat_cond_wait(p->cond, p->lock);
            plat_mutex_unlock(p->lock);
            if (gen != p->gen || p->quit)
                continue;
            plat_frame *f = NULL;
            for (int tries = 0; !f && tries < 200 && !p->quit; tries++) {
                f = plat_frame_from_yuv(fr.plane, fr.stride, fr.width, fr.height, fr.interlaced);
                if (!f) {
                    plat_mutex_lock(p->lock);
                    plat_cond_wait(p->cond, p->lock);   /* a frame comes free when one is shown */
                    plat_mutex_unlock(p->lock);
                }
            }
            plat_mutex_lock(p->lock);
            if (f && gen == p->gen && p->vq_n < VQ_MAX) {
                p->vq[p->vq_n].f = f;
                p->vq[p->vq_n].pts = pts;
                p->vq[p->vq_n].interlaced = fr.interlaced;
                p->vq_n++;
                p->video_w = fr.width;
                p->video_h = fr.height;
                if (fr.aspect == 3 || fr.aspect == 2) {
                    int dw = fr.aspect == 3 ? 16 : 4, dh = fr.aspect == 3 ? 9 : 3;
                    p->sar_w = dw * fr.height;
                    p->sar_h = dh * fr.width;
                }
                plat_cond_broadcast(p->cond);
                f = NULL;
            }
            plat_mutex_unlock(p->lock);
            plat_frame_release(f);
        }
        plat_mutex_lock(p->lock);
    }
    plat_mutex_unlock(p->lock);
    mpeg2dec_close(dec);
}

/* ---- audio callback ---- */

/* Sound from the ring, as it is. Lock held. */
static int ring_read(void *user, int16_t *out, int frames)
{
    dvdplay *p = user;
    int n = frames < (int)p->pcm_count ? frames : (int)p->pcm_count;

    for (int i = 0; i < n; i++) {
        out[i * 2] = p->pcm[(p->pcm_read + (uint32_t)i) % PCM_FRAMES * 2];
        out[i * 2 + 1] = p->pcm[(p->pcm_read + (uint32_t)i) % PCM_FRAMES * 2 + 1];
    }
    p->pcm_read = (p->pcm_read + (uint32_t)n) % PCM_FRAMES;
    p->pcm_count -= (uint32_t)n;
    return n;
}

static void audio_fill(void *user, int16_t *out, int frames)
{
    dvdplay *p = user;
    double speed;
    int n = 0;

    plat_mutex_lock(p->lock);
    speed = tempo_speed(p->speed);
    if (p->audio_go) {
        if (speed != 1.0 || p->tempo.on)
            n = tempo_read(&p->tempo, &p->log, out, frames, speed, 1.0, p->eof, ring_read, p);
        if (n < frames && !p->tempo.on) {
            int k = ring_read(p, out + n * 2, frames - n);
            soundlog_add(&p->log, k, 1.0, 1.0);
            n += k;
        }
        if (n < frames && !p->eof && !p->audio_ended)
            p->stats.underruns++;
    }
    soundlog_add(&p->log, frames - n, 0, speed);
    plat_cond_broadcast(p->cond);
    plat_mutex_unlock(p->lock);
    memset(out + n * 2, 0, (size_t)(frames - n) * 4);
    volume_apply(out, frames);
}

/* ---- main thread ---- */

/* All the sound decoded has gone to the sound card. Lock held. */
static int sound_out(const dvdplay *p)
{
    return p->pcm_count == 0 && !tempo_left(&p->tempo);
}

/* The wall clock runs from here: pts now, at the user's speed. */
static void wall_start(dvdplay *p, uint64_t pts)
{
    p->wall_base_us = plat_time_us();
    p->wall_base_pts = pts;
    p->wall_speed = tempo_speed(p->speed);
}

static uint64_t wall_now(const dvdplay *p)
{
    return p->wall_base_pts + (uint64_t)((double)(plat_time_us() - p->wall_base_us) * 0.09 * p->wall_speed);
}

/* The time on the title's timeline now, from the sound played, or the wall clock without
   sound. Returns 0 while the clock does not run (before the first picture after a seek). */
static int clock_now(dvdplay *p, uint64_t *now)
{
    if (!p->started)
        return 0;
    if (p->has_audio && !p->audio_ended) {
        int ok = 0;
        plat_mutex_lock(p->lock);
        if (p->eof && sound_out(p) && p->pcm_timeline && !p->paused) {
            /* The video can run a little past the sound at the end of a title. */
            p->audio_ended = 1;
            wall_start(p, p->last_clock);
            plat_mutex_unlock(p->lock);
            *now = p->last_clock;
            return 1;
        }
        if (p->audio_go && !p->pcm_timeline && (p->eof || p->es_bytes > ES_MAX_BYTES)) {
            /* The reader is full or done and no sound came: the stream is named in the program
               chain but not on the disc (a rip that dropped a DTS track). Go on without it. */
            p->audio_ended = 1;
            wall_start(p, p->shown_pts);
            plat_mutex_unlock(p->lock);
            plat_log("dvd: no sound in audio stream %d here, playing on without it\n", p->audio_index);
            *now = p->shown_pts;
            return 1;
        }
        if (p->audio_go && p->pcm_timeline) {
            uint64_t played = plat_audio_played() - p->played_base;
            *now = p->pcm_start_pts + (uint64_t)(soundlog_at(&p->log, played, NULL) * 15 / 8);
            p->last_clock = *now;
            ok = 1;
        }
        plat_mutex_unlock(p->lock);
        return ok;
    }
    if (p->paused)
        return 0;
    if (p->wall_speed != tempo_speed(p->speed))
        wall_start(p, wall_now(p));
    *now = wall_now(p);
    return 1;
}

static void seek_to(dvdplay *p, int64_t t)
{
    if (t < 0)
        t = 0;
    if ((uint64_t)t > p->length)
        t = (int64_t)(p->length > 90000 ? p->length - 90000 : 0);
    plat_mutex_lock(p->lock);
    p->target = (uint64_t)t;
    p->gen++;
    for (int i = 0; i < p->vq_n; i++)
        plat_frame_release(p->vq[i].f);
    p->vq_n = 0;
    clear_queues(p);
    /* The record starts before the reset below: the silence that some platforms ask for inside it
       is heard, so it counts. Not in clear_queues, which the reader calls again, later. */
    soundlog_reset(&p->log);
    plat_cond_broadcast(p->cond);
    plat_mutex_unlock(p->lock);
    if (p->audio_open) {
        plat_audio_reset();
        plat_mutex_lock(p->lock);
        p->played_base = plat_audio_played();   /* not every platform returns it to 0 */
        plat_mutex_unlock(p->lock);
    }
    p->started = 0;
    p->audio_ended = 0;
    free(p->sub.rgba);
    p->sub.rgba = NULL;
    p->sub_shown = 0;
    p->shown_pts = (uint64_t)t;
}

static int current_cell(const dvdplay *p)
{
    int c = 0;
    while (c + 1 < p->t->ncells && p->cell_start[c + 1] <= p->shown_pts)
        c++;
    return c;
}

static uint32_t current_cell_ms(const dvdplay *p)
{
    int c = current_cell(p);
    return p->shown_pts > p->cell_start[c] ? (uint32_t)((p->shown_pts - p->cell_start[c]) / 90) : 0;
}

static int current_chapter(const dvdplay *p)
{
    int c = 0;
    for (int i = 0; i < p->t->nchapters; i++)
        if ((uint64_t)p->t->chapter_ms[i] * 90 <= p->shown_pts + 45000)
            c = i;
    return c;
}

static void seek_chapter(dvdplay *p, int step)
{
    int c = current_chapter(p) + step;
    if (step < 0 && p->shown_pts > (uint64_t)p->t->chapter_ms[current_chapter(p)] * 90 + 3 * 90000)
        c = current_chapter(p);                /* back to the start of this chapter first */
    if (c < 0)
        c = 0;
    if (c >= p->t->nchapters) {
        toast(p, ICON_NONE, "Last chapter");
        return;
    }
    seek_to(p, (int64_t)p->t->chapter_ms[c] * 90);
    toast(p, ICON_CHAPTERS, "Chapter %d", c + 1);
}

/* Whether the disc lets the user do this now (its prohibited user operations), as a DVD player
   would; Skip clips lifts them, as it lifts a UMD's locked keys. Says so when it does not. */
static int allowed(dvdplay *p, uint32_t uop)
{
    uint32_t no = p->np.uops | p->vobu_uops;
    if (!p->nav || !(no & uop) || settings_get()->skip_clips)
        return 1;
    toast(p, ICON_NONE, "Not allowed by the disc");
    plat_log("dvd: the disc does not allow this now (operations %08x prohibited)\n", (unsigned)no);
    return 0;
}

/* Another camera angle, from where the picture is: the disc's menus pick the angle's cells
   again; a title read straight points its angle-block cells at the angle's sectors. */
static void cycle_angle(dvdplay *p, int dir)
{
    if (p->t->angles < 2 || !allowed(p, DVD_UOP_ANGLE_CHANGE))
        return;
    int a = (p->angle - 1 + dir + p->t->angles) % p->t->angles + 1;
    if (p->nav) {
        dvd_nav_set_angle(p->nav, a, current_cell(p), current_cell_ms(p));
        int row = p->menu_row, chapter = p->menu_chapter;
        if (!nav_next(p))
            p->leave = 1;
        p->menu_open = 1;           /* nav_next closes the panel; the choice was made in it */
        p->menu_row = row;
        p->menu_chapter = chapter;
    } else {
        p->angle = a;
        dvd_title_set_angle(&p->disc.titles[p->ti], a);   /* p->t points at it */
        seek_to(p, (int64_t)p->shown_pts);
    }
    toast(p, ICON_SCREEN, "Angle %d of %d", p->angle, p->t->angles);
}

static void audio_label(const dvdplay *p, int i, char *out, size_t size)
{
    const dvd_audio *a = &p->vts->audio[i];
    static const char *codings[] = { "AC-3", "MPEG", "MPEG", "LPCM", "DTS", "other" };
    snprintf(out, size, "%s %s %d.%d%s", lang_name(a->lang), codings[a->coding], a->channels > 5 ? 5 : a->channels,
             a->channels > 5 ? 1 : 0, a->ext == 3 || a->ext == 4 ? " comments" : "");
}

static int playable_audio(const dvdplay *p, int i)
{
    int id = i < p->vts->naudio ? p->t->audio_id[i] : -1;
    return id >= 0x80 && (id < 0x90 || (id >= 0xA0 && id < 0xA8) || (id >= 0xC0 && id < 0xC8));   /* AC-3, DTS, LPCM, MPEG */
}

static void cycle_audio(dvdplay *p, int dir)
{
    char name[48];
    for (int k = 1; k <= DVD_MAX_AUDIO; k++) {
        int i = ((p->audio_index < 0 ? 0 : p->audio_index) + dir * k + DVD_MAX_AUDIO * 2) % DVD_MAX_AUDIO;
        if (playable_audio(p, i)) {
            if (i != p->audio_index) {
                p->audio_index = i;
                if (p->nav)
                    dvd_nav_set_streams(p->nav, i, -2);   /* the disc's commands and later parts see it */
                seek_to(p, (int64_t)p->shown_pts);   /* the reader starts the new track from here */
            }
            audio_label(p, i, name, sizeof name);
            toast(p, ICON_AUDIO, "%s", name);
            return;
        }
    }
}

static void sub_label(const dvdplay *p, int i, char *out, size_t size)
{
    if (i < 0) {
        snprintf(out, size, "Off");
        return;
    }
    const dvd_subp *s = &p->vts->subp[i];
    const char *kind = s->ext == 2 ? " large" : s->ext == 3 ? " children" : s->ext >= 5 && s->ext <= 7 ? " captions"
                     : s->ext == 9 ? " forced" : s->ext >= 13 ? " comments" : "";
    snprintf(out, size, "%s%s", lang_name(s->lang), kind);
}

/* Off, then each subtitle stream the title has. */
static void cycle_subtitles(dvdplay *p, int dir)
{
    char name[48];
    int n = DVD_MAX_SUBP + 1, cur = p->sub_index + 1;
    for (int k = 1; k <= n; k++) {
        int c = (cur + dir * k + n * 2) % n, i = c - 1;
        if (i < 0 || (i < p->vts->nsubp && p->t->subp_id[i] >= 0)) {
            p->sub_index = i;
            if (p->nav)
                dvd_nav_set_streams(p->nav, -1, i);
            seek_to(p, (int64_t)p->shown_pts);       /* the reader collects the new stream from here */
            sub_label(p, i, name, sizeof name);
            toast(p, ICON_SUBTITLES, "Subtitles: %s", name);
            return;
        }
    }
}

/* Only a film or an episode changes speed: not the disc's menus and its short clips. */
static int speed_allowed(const dvdplay *p)
{
    return !p->nav || (p->np.domain == NAV_VTST && p->length >= CLIP_MAX);
}

/* Another speed, from the next sound the callback asks for; the pictures follow it. It is not
   kept: the next film starts at 1x. */
static void set_speed(dvdplay *p, int speed)
{
    if (!speed_allowed(p))
        speed = TEMPO_NORMAL;
    if (speed < 0 || speed >= TEMPO_SPEEDS || speed == p->speed)
        return;
    plat_mutex_lock(p->lock);
    p->speed = speed;
    plat_mutex_unlock(p->lock);
    /* more pictures a second to decode: all the speed the CPU has */
    plat_set_power(p->full_power || tempo_speed(speed) > 1 ? PLAT_POWER_FULL : PLAT_POWER_PLAYBACK);
    plat_log("speed: %s\n", tempo_name(speed));
}

static void draw_highlight(dvdplay *p);

/* The subtitle unit whose time has come, and hiding the one shown when its time is over. */
static void update_subtitle(dvdplay *p, uint64_t now)
{
    for (;;) {
        sub_unit *u = NULL;
        plat_mutex_lock(p->lock);
        if (p->sub_head && p->sub_head->pts <= now) {
            u = p->sub_head;
            p->sub_head = u->next;
            if (!p->sub_head)
                p->sub_tail = NULL;
            p->sub_count--;
        }
        plat_mutex_unlock(p->lock);
        if (!u)
            break;
        free(p->sub.rgba);
        p->sub.rgba = NULL;
        free(p->sub.index);
        p->sub.index = NULL;
        int menu = p->nav && p->np.domain != NAV_VTST;
        if ((menu ? dvd_spu_decode_menu(u->data, u->size, p->t->palette, &p->sub)
                  : dvd_spu_decode(u->data, u->size, p->t->palette, &p->sub)) == 0) {
            p->sub_start = u->pts + p->sub.start;
            p->sub_stop = p->sub.stop == UINT32_MAX ? NO_PTS : u->pts + p->sub.stop;
            p->sub_overlay_id++;
            p->stats.subtitles++;
            if (menu)
                draw_highlight(p);
        }
        free(u);
    }
    int show = p->sub.rgba && now >= p->sub_start && (p->sub_stop == NO_PTS || now < p->sub_stop);
    if (show != p->sub_shown || (show && p->present.overlay_id != (0x20000000u | p->sub_overlay_id)))
        p->dirty = 1;
    p->sub_shown = show;
    if (show) {
        p->present.overlay_rgba = p->sub.rgba;
        p->present.overlay_w = p->sub.w;
        p->present.overlay_h = p->sub.h;
        p->present.overlay_stride = p->sub.w * 4;
        p->present.overlay_id = 0x20000000u | p->sub_overlay_id;
    } else {
        p->present.overlay_rgba = NULL;
    }
}

static void menu_input(dvdplay *p, uint32_t pressed)
{
    int dir = (pressed & PLAT_BTN_RIGHT) ? 1 : (pressed & PLAT_BTN_LEFT) ? -1 : 0;
    if (pressed & (PLAT_BTN_CIRCLE | PLAT_BTN_TRIANGLE)) {
        p->menu_open = 0;
        return;
    }
    int step = (pressed & PLAT_BTN_UP) ? -1 : (pressed & PLAT_BTN_DOWN) ? 1 : 0;
    if (step) {
        p->menu_row = (p->menu_row + MENU_ROWS + step) % MENU_ROWS;
        if (p->menu_row == ROW_ANGLE && p->t->angles < 2)
            p->menu_row = (p->menu_row + MENU_ROWS + step) % MENU_ROWS;
    }
    if (dir) {
        switch (p->menu_row) {
        case ROW_AUDIO:
            if (allowed(p, DVD_UOP_AUDIO_CHANGE))
                cycle_audio(p, dir);
            break;
        case ROW_SUBTITLES:
            if (allowed(p, DVD_UOP_SUBP_CHANGE))
                cycle_subtitles(p, dir);
            break;
        case ROW_VOLUME:
            settings_get()->volume_boost = (settings_get()->volume_boost + VOLUME_BOOSTS + dir) % VOLUME_BOOSTS;
            settings_save();            /* for every disc, kept */
            break;
        case ROW_ANGLE: cycle_angle(p, dir); break;
        case ROW_SPEED: set_speed(p, p->speed + dir); break;   /* stops at the slowest and the fastest */
        case ROW_SCREEN:
            p->mode = (screen_mode)((p->mode + SCREEN_MODES + dir) % SCREEN_MODES);
            p->dirty = 1;
            break;
        default:
            p->menu_chapter = (p->menu_chapter + dir + p->t->nchapters) % p->t->nchapters;
            break;
        }
        p->toast[0] = 0;                /* the panel shows the value */
    }
    if ((pressed & PLAT_BTN_CROSS) && p->menu_row == ROW_CHAPTER && allowed(p, DVD_UOP_CHAPTER_PLAY)) {
        seek_to(p, (int64_t)p->t->chapter_ms[p->menu_chapter] * 90);
        p->menu_open = 0;
        toast(p, ICON_CHAPTERS, "Chapter %d of %d", p->menu_chapter + 1, p->t->nchapters);
    }
}

static void format_time(char *buf, size_t size, uint64_t ticks)
{
    uint64_t s = ticks / 90000;
    snprintf(buf, size, "%u:%02u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
}

static int update_osd(dvdplay *p)
{
    osd_view v;
    char a[24], b[24];
    int from, to;
    uint64_t t = plat_time_us();

    memset(&v, 0, sizeof v);
    v.toast_icon = ICON_NONE;
    if (p->toast[0] && t < p->toast_until) {
        snprintf(v.toast, sizeof v.toast, "%s", p->toast);
        v.toast_icon = p->toast_icon;
    }
    v.menu_open = p->menu_open;
    if (p->menu_open) {
        plat_status st;
        int angle_row = p->t->angles > 1;
        v.row_count = angle_row ? MENU_ROWS : MENU_ROWS - 1;
        v.menu_row = p->menu_row - (!angle_row && p->menu_row > ROW_ANGLE);
        snprintf(v.header, sizeof v.header, "SETTINGS");
        snprintf(v.cross_hint, sizeof v.cross_hint, "Go to chapter");
        v.rows[ROW_AUDIO].icon = ICON_AUDIO;
        v.rows[ROW_VOLUME].icon = ICON_AUDIO;
        snprintf(v.rows[ROW_VOLUME].label, sizeof v.rows[0].label, "Volume boost");
        snprintf(v.rows[ROW_VOLUME].value, sizeof v.rows[0].value, "%s", volume_boost_name(settings_get()->volume_boost));
        v.rows[ROW_SUBTITLES].icon = ICON_SUBTITLES;
        v.rows[ROW_ANGLE].icon = ICON_SCREEN;
        v.rows[ROW_SPEED].icon = ICON_FORWARD;
        snprintf(v.rows[ROW_SPEED].label, sizeof v.rows[0].label, "Speed");
        snprintf(v.rows[ROW_SPEED].value, sizeof v.rows[0].value, "%s", tempo_name(p->speed));
        v.rows[ROW_SCREEN].icon = ICON_SCREEN;
        v.rows[ROW_CHAPTER].icon = ICON_CHAPTERS;
        snprintf(v.rows[ROW_AUDIO].label, sizeof v.rows[0].label, "Audio");
        if (p->audio_index >= 0)
            audio_label(p, p->audio_index, v.rows[ROW_AUDIO].value, sizeof v.rows[0].value);
        else
            snprintf(v.rows[ROW_AUDIO].value, sizeof v.rows[0].value, "None");
        snprintf(v.rows[ROW_SUBTITLES].label, sizeof v.rows[0].label, "Subtitles");
        sub_label(p, p->sub_index, v.rows[ROW_SUBTITLES].value, sizeof v.rows[0].value);
        snprintf(v.rows[ROW_SCREEN].label, sizeof v.rows[0].label, "Screen");
        snprintf(v.rows[ROW_SCREEN].value, sizeof v.rows[0].value, "%s", screen_mode_name(p->mode));
        snprintf(v.rows[ROW_CHAPTER].label, sizeof v.rows[0].label, "Chapter");
        format_time(a, sizeof a, (uint64_t)p->t->chapter_ms[p->menu_chapter] * 90);
        snprintf(v.rows[ROW_CHAPTER].value, sizeof v.rows[0].value, "%d  %s", p->menu_chapter + 1, a);
        snprintf(v.rows[ROW_ANGLE].label, sizeof v.rows[0].label, "Angle");
        snprintf(v.rows[ROW_ANGLE].value, sizeof v.rows[0].value, "%d of %d", p->angle, p->t->angles);
        if (!angle_row)
            memmove(&v.rows[ROW_ANGLE], &v.rows[ROW_ANGLE + 1], sizeof v.rows[0] * (MENU_ROWS - 1 - ROW_ANGLE));
        plat_get_status(&st);
        snprintf(v.clock, sizeof v.clock, "%02d:%02d", st.hour, st.minute);
        v.battery = st.battery;
        v.charging = st.charging;
        v.show_status = 1;
    }
    v.show_bar = p->menu_open || p->paused || t < p->bar_until;
    if (v.show_bar) {
        v.paused = p->paused;
        canvas_text_fit(v.title, sizeof v.title, p->name, 2, p->speed == TEMPO_NORMAL ? 520 : 400);
        format_time(a, sizeof a, p->shown_pts);
        format_time(b, sizeof b, p->length);
        snprintf(v.time_text, sizeof v.time_text, "%s%s%.16s / %.16s", p->speed == TEMPO_NORMAL ? "" : tempo_name(p->speed),
                 p->speed == TEMPO_NORMAL ? "" : "  ", a, b);
        v.progress = p->length ? (float)p->shown_pts / (float)p->length : 0;
    }
    if (p->ui.h != ui_height()) {     /* the window changed shape */
        p->ui.h = ui_height();
        p->osd_valid = 0;
    }
    int vis = osd_visible(&v);
    if (osd_redraw(&v, p->osd_valid ? &p->osd_drawn : NULL, &p->ui, &from, &to)) {
        p->osd_id = 0x10000000u | ((p->osd_id + 1) & 0x0FFFFFFFu);
    } else if ((p->present.ui_rgba != NULL) == vis) {
        return 0;
    }
    p->osd_drawn = v;
    p->osd_valid = 1;
    p->present.ui_rgba = vis ? p->ui.rgba : NULL;
    p->present.ui_w = p->ui.w;
    p->present.ui_h = p->ui.h;
    p->present.ui_stride = p->ui.stride;
    p->present.ui_id = p->osd_id;
    p->present.ui_prev_id = 0;
    p->present.ui_rows_from = p->present.ui_rows_to = 0;
    return 1;
}

/* Looks for black borders in the picture shown, once a second: the area only grows, so a dark
   scene does not zoom in further. */
static void detect_borders(dvdplay *p)
{
    const uint8_t *pixels;
    int stride;
    crop_rect r;
    if (p->mode != SCREEN_ZOOM || p->shown == p->looked_at || plat_time_us() - p->looked_us < 1000000)
        return;
    p->looked_us = plat_time_us();
    p->looked_at = p->shown;
    if (plat_frame_lock(p->shown, &pixels, &stride) < 0)
        return;
    if (crop_detect(pixels, p->video_w, p->video_h, stride, &r) == 0) {
        if (p->active.w == 0) {
            p->active = r;
        } else {
            int x1 = p->active.x + p->active.w, y1 = p->active.y + p->active.h;
            x1 = r.x + r.w > x1 ? r.x + r.w : x1;
            y1 = r.y + r.h > y1 ? r.y + r.h : y1;
            p->active.x = r.x < p->active.x ? r.x : p->active.x;
            p->active.y = r.y < p->active.y ? r.y : p->active.y;
            p->active.w = x1 - p->active.x;
            p->active.h = y1 - p->active.y;
        }
    }
    plat_frame_unlock(p->shown);
}

/* The picture inside its black borders, or NULL for all of it: in a menu, and while the area is
   too small to be a film's, as with titles on black. */
static const crop_rect *picture_area(const dvdplay *p)
{
    if ((p->nav && p->np.domain != NAV_VTST) || p->active.w * 10 < p->video_w * 7 || p->active.h * 2 < p->video_h)
        return NULL;
    return &p->active;
}

static void present(dvdplay *p)
{
    screen_geom g;
    plat_rect area;
    int sw, sh, menu = p->nav && p->np.domain != NAV_VTST;
    if (!p->shown)
        return;
    plat_screen_size(&sw, &sh);
    plat_video_area(&area);
    detect_borders(p);
    screen_layout(p->mode, p->video_w, p->video_h, p->sar_w, p->sar_h, picture_area(p), (float)sw / (float)sh, menu ? NULL : &area, &g);
    p->present.video_w = p->video_w;
    p->present.video_h = p->video_h;
    p->present.src_x = g.src_x;
    p->present.src_y = g.src_y;
    p->present.src_w = g.src_w;
    p->present.src_h = g.src_h;
    p->present.dst = g.dst;
    p->present.deinterlace = p->shown_interlaced;
    if (p->present.overlay_rgba)
        p->present.overlay_dst = screen_map(&g, p->sub.x, p->sub.y, p->sub.w, p->sub.h);
    plat_present(p->shown, &p->present);
    p->dirty = 0;
}

static void save_resume(dvdplay *p)
{
    resume_entry e;
    if (!p->key[0] || p->nav)
        return;                     /* with menus, the disc decides where to start */
    memset(&e, 0, sizeof e);
    snprintf(e.key, sizeof e.key, "%s", p->key);
    e.title = p->ti;
    e.pos = p->finished ? 0 : p->shown_pts;
    e.audio = p->audio_index;
    e.sub = p->sub_index;
    e.screen = p->mode;
    e.start = 0;
    e.end = p->length;
    resume_save(&e);
}

/* One picture at title time t: the VOBU there, its video decoded until the first frame. */
static int cover_frame(iso_volume *vol, const dvd_disc *d, const dvd_title *t, uint64_t t90,
                       uint8_t *out, int w, int h)
{
    int c = 0;
    uint64_t start = 0;
    while (c + 1 < t->ncells && start + (uint64_t)t->cells[c].ms * 90 <= t90)
        start += (uint64_t)t->cells[c++].ms * 90;
    const dvd_cell *cl = &t->cells[c];
    if (cl->interleaved)
        return -1;
    uint64_t len = (uint64_t)cl->ms * 90;
    uint32_t s = cl->first + (len ? (uint32_t)((uint64_t)(cl->last_vobu - cl->first) * (t90 - start) / len) : 0);
    uint8_t sec[UMD_SECTOR_SIZE];
    const umd_source *src = vol->src;
    mpeg2dec *dec = mpeg2dec_open();
    mpeg2dec_frame fr;
    int got = -1, nav = 0;

    if (!dec)
        return -1;
    for (uint32_t k = s; k <= cl->last && k < s + 600 && got < 0; k++) {
        if (src->read_sectors(src->user, dvd_sector(d, t, k), 1, sec) < 0)
            break;
        if (!nav) {
            nav = nav_start(sec) != NO_PTS;   /* start at a VOBU, where an I picture begins */
            if (!nav)
                continue;
        }
        uint32_t pos = 0;
        ps_packet pk;
        while (pos < UMD_SECTOR_SIZE && ps_next(sec, UMD_SECTOR_SIZE, &pos, &pk) == PS_OK)
            if (pk.stream_id == PS_STREAM_VIDEO0)
                mpeg2dec_feed(dec, pk.data, pk.size, MPEG2_NO_PTS);
        if (mpeg2dec_output(dec, &fr))
            got = 0;
    }
    if (got < 0) {
        mpeg2dec_flush(dec);
        if (mpeg2dec_output(dec, &fr))
            got = 0;
    }
    if (got == 0) {
        /* the part of the frame with the box's shape, at the picture's display aspect */
        float dar = fr.aspect == 3 ? 16.0f / 9.0f : 4.0f / 3.0f, box = (float)w / (float)h;
        float sw = (float)fr.width, sh = (float)fr.height, x0 = 0, y0 = 0;
        if (dar > box) {                       /* wider: crop the sides */
            sw = fr.width * box / dar;
            x0 = (fr.width - sw) / 2;
        } else {
            sh = fr.height * dar / box;
            y0 = (fr.height - sh) / 2;
        }
        long luma = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int sx = (int)(x0 + (x + 0.5f) * sw / w), sy = (int)(y0 + (y + 0.5f) * sh / h);
                int Y = fr.plane[0][sy * fr.stride[0] + sx] - 16;
                int U = fr.plane[1][(sy / 2) * fr.stride[1] + sx / 2] - 128;
                int V = fr.plane[2][(sy / 2) * fr.stride[2] + sx / 2] - 128;
                int r = (298 * Y + 409 * V + 128) >> 8, g = (298 * Y - 100 * U - 208 * V + 128) >> 8,
                    b = (298 * Y + 516 * U + 128) >> 8;
                uint8_t *o = out + ((size_t)y * (size_t)w + (size_t)x) * 4;
                o[0] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255 : r);
                o[1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255 : g);
                o[2] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255 : b);
                o[3] = 255;
                luma += Y + 16;
            }
        got = luma / ((long)w * h) >= 48 ? 0 : 1;   /* 1: too dark, try another point */
    }
    mpeg2dec_close(dec);
    return got;
}

uint8_t *dvdplay_cover(iso_volume *vol, int w, int h)
{
    static const int at[3] = { 10, 25, 40 };   /* percent of the title */
    dvd_disc d;
    uint8_t *rgba = malloc((size_t)w * (size_t)h * 4);
    int ok = 0;

    if (!rgba || dvd_open(&d, vol) < 0) {
        free(rgba);
        return NULL;
    }
    int ti = dvd_longest_title(&d);
    const dvd_title *t = &d.titles[ti];
    for (int i = 0; i < 3 && !ok; i++) {
        int r = cover_frame(vol, &d, t, (uint64_t)t->ms * 90 * (uint64_t)at[i] / 100, rgba, w, h);
        ok = r == 0 || (r == 1 && i == 2);    /* a dark picture is better than none */
    }
    dvd_close(&d);
    if (!ok) {
        free(rgba);
        return NULL;
    }
    return rgba;
}

int dvdplay_is_dvd(const char *iso_path)
{
    umd_source src;
    iso_volume vol;
    int r = 0;
    if (plat_iso_open(iso_path, &src) < 0)
        return 0;
    if (iso_open(&vol, &src) == 0)
        r = dvd_detect(&vol);
    plat_iso_close(&src);
    return r;
}

dvdplay *dvdplay_open(const dvdplay_options *opt)
{
    dvdplay *p = calloc(1, sizeof *p);
    resume_entry re;
    int have_resume = 0;

    if (!p)
        return NULL;
    p->next_title = -1;
    p->audio_index = -1;
    if (plat_iso_open(opt->iso_path, &p->src) < 0) {
        free(p);
        return NULL;
    }
    if (iso_open(&p->vol, &p->src) < 0 || dvd_open(&p->disc, &p->vol) < 0) {
        plat_log("dvd: %s is not a DVD-Video image\n", opt->iso_path);
        plat_iso_close(&p->src);
        free(p);
        return NULL;
    }
    if (opt->resume_key) {
        snprintf(p->key, sizeof p->key, "%s", opt->resume_key);
        have_resume = resume_load(p->key, &re) == 0;
    }
    p->ti = opt->title >= 0 && opt->title < p->disc.ntitles ? opt->title
          : have_resume && re.title >= 0 && re.title < p->disc.ntitles ? re.title : dvd_longest_title(&p->disc);
    p->t = &p->disc.titles[p->ti];
    p->angle = 1;
    p->vts = &p->disc.vts[p->t->vts];
    snprintf(p->name, sizeof p->name, "%s", p->vol.volume_id[0] ? p->vol.volume_id : "DVD");
    for (char *c = p->name; *c; c++)
        if (*c == '_')
            *c = ' ';
    p->cell_start = calloc((size_t)p->t->ncells + 1, sizeof *p->cell_start);
    for (int c = 0; c < p->t->ncells; c++)
        p->cell_start[c + 1] = p->cell_start[c] + (uint64_t)p->t->cells[c].ms * 90;
    p->length = p->cell_start[p->t->ncells];
    memset(&p->active, 0, sizeof(p->active));
    p->video_w = p->vts->width;
    p->video_h = p->vts->height;
    p->sar_w = (p->vts->wide ? 16 : 4) * p->video_h;
    p->sar_h = (p->vts->wide ? 9 : 3) * p->video_w;
    p->sub_index = -1;
    p->speed = TEMPO_NORMAL;
    p->mode = (screen_mode)settings_get()->screen;
    for (int i = 0; i < DVD_MAX_AUDIO; i++)
        if (playable_audio(p, i) && (p->audio_index < 0 || (strncmp(p->vts->audio[i].lang, settings_get()->audio, 2) == 0 &&
                                                           strncmp(p->vts->audio[p->audio_index].lang, settings_get()->audio, 2) != 0)))
            p->audio_index = i;
    {
        /* subtitles in the preferred language: a normal stream before captions or comments */
        const char *want = settings_subtitle_language();
        for (int i = 0; want[0] && i < p->vts->nsubp; i++)
            if (p->t->subp_id[i] >= 0 && strncmp(p->vts->subp[i].lang, want, 2) == 0 &&
                (p->sub_index < 0 || (p->vts->subp[i].ext <= 1 && p->vts->subp[p->sub_index].ext > 1)))
                p->sub_index = i;
    }
    p->base_lba = p->vts->vob_lba;
    if (have_resume && re.title == p->ti && !opt->menus) {
        if (re.audio >= 0 && re.audio < DVD_MAX_AUDIO && playable_audio(p, re.audio))
            p->audio_index = re.audio;
        if (re.screen >= 0 && re.screen < SCREEN_MODES)
            p->mode = (screen_mode)re.screen;
        p->sub_index = re.sub >= 0 && re.sub < p->vts->nsubp && p->t->subp_id[re.sub] >= 0 ? re.sub : -1;
        if (re.pos > 0 && re.pos + 90000 * 30 < p->length)
            p->target = re.pos;
    }
    if (opt->start)
        p->target = opt->start < p->length ? opt->start : 0;
    if (opt->subtitle >= -1)
        p->sub_index = opt->subtitle >= 0 && opt->subtitle < p->vts->nsubp && p->t->subp_id[opt->subtitle] >= 0 ? opt->subtitle : -1;
    p->has_audio = p->audio_index >= 0;
    pick_forced(p);
    p->pcm = calloc(PCM_FRAMES * 2, sizeof *p->pcm);
    p->ui.w = UI_W;
    p->ui.h = ui_height();
    p->ui.stride = UI_W * 4;
    p->ui.rgba = calloc(UI_W * UI_MAX_H, 4);
    p->lock = plat_mutex_create();
    p->cond = plat_cond_create();
    if (!p->cell_start || !p->pcm || !p->ui.rgba || !p->lock || !p->cond || pool_start(&p->pool) < 0) {
        dvdplay_close(p);
        return NULL;
    }
    plat_log("dvd: \"%s\" title %d of %d, %d chapters, %d cells, %ux%u %s, audio %d\n", p->name, p->ti + 1,
             p->disc.ntitles, p->t->nchapters, p->t->ncells, p->vts->width, p->vts->height, p->vts->pal ? "PAL" : "NTSC",
             p->audio_index);
    /* Software decoding fits the playback clock for most discs; dvdplay_update goes to full
       speed if pictures come late. */
    plat_set_power(PLAT_POWER_PLAYBACK);
    if (opt->menus) {
        /* The disc's own menus: the navigation machine starts at First Play. The sound
           device stays open; each program chain says whether it has sound. */
        p->nav = dvd_nav_open(&p->vol);
        if (p->nav) {
            p->audio_open = plat_audio_open(48000, audio_fill, p) == 0;
            p->base_lba = 0;
            p->t = NULL;
            dvd_nav_start(p->nav);
            dvd_nav_seed(p->nav, (uint32_t)plat_time_us());
            p->vthread = plat_thread_start(video_main, p, "dvd video");
            if (!p->vthread || !nav_next(p)) {
                dvdplay_close(p);
                return NULL;
            }
            p->bar_until = 0;
            return p;
        }
        plat_log("dvd: no menus: the longest title plays\n");
    }
    p->audio_open = p->has_audio && plat_audio_open(48000, audio_fill, p) == 0;
    p->has_audio = p->audio_open;
    p->reader = plat_thread_start(reader_main, p, "dvd reader");
    p->vthread = plat_thread_start(video_main, p, "dvd video");
    if (!p->reader || !p->vthread) {
        dvdplay_close(p);
        return NULL;
    }
    if (p->target)
        toast(p, ICON_PLAY, "Resuming");
    p->bar_until = plat_time_us() + BAR_US;
    return p;
}

/* ---- the disc's menus ---- */

static void threads_start_reader(dvdplay *p)
{
    p->reader_stop = 0;
    p->reader = plat_thread_start(reader_main, p, "dvd reader");
}

static void reader_end(dvdplay *p)
{
    plat_mutex_lock(p->lock);
    p->reader_stop = 1;
    plat_cond_broadcast(p->cond);
    plat_mutex_unlock(p->lock);
    plat_thread_join(p->reader);
    p->reader = NULL;
}

/* The program chain the navigation machine gave, as the playlist: its cells (absolute
   sectors), programs as chapters, streams and palette. */
static int build_playlist(dvdplay *p)
{
    const nav_play *np = &p->np;
    int n = np->ncells;
    if (n <= 0)
        return -1;
    if (n > p->cap) {
        dvd_cell *c = realloc(p->pl_title.cells, sizeof *c * (size_t)n);
        uint8_t *st = realloc(p->cell_still, (size_t)n), *cm = realloc(p->cell_cmd, (size_t)n);
        uint64_t *cs = realloc(p->cell_start, sizeof *cs * (size_t)(n + 1));
        if (c) p->pl_title.cells = c;
        if (st) p->cell_still = st;
        if (cm) p->cell_cmd = cm;
        if (cs) p->cell_start = cs;
        if (!c || !st || !cm || !cs)
            return -1;
        p->cap = n;
    }
    dvd_title *t = &p->pl_title;
    t->ncells = n;
    t->angles = np->angles;
    p->angle = np->angle;
    for (int i = 0; i < n; i++) {
        t->cells[i].first = np->cells[i].first;
        t->cells[i].last = np->cells[i].last;
        t->cells[i].last_vobu = np->cells[i].last_vobu;
        t->cells[i].ms = np->cells[i].ms;
        t->cells[i].interleaved = np->cells[i].interleaved;
        t->cells[i].angles = 1;      /* the navigation machine gives the angle's own cells */
        p->cell_still[i] = np->cells[i].still;
        p->cell_cmd[i] = np->cells[i].cmd;
    }
    free(t->chapter_ms);
    free(t->chapter_cell);
    t->nchapters = np->nprograms > 0 ? np->nprograms : 1;
    t->chapter_ms = calloc((size_t)t->nchapters, sizeof *t->chapter_ms);
    t->chapter_cell = calloc((size_t)t->nchapters, sizeof *t->chapter_cell);
    if (!t->chapter_ms || !t->chapter_cell)
        return -1;
    p->cell_start[0] = 0;
    for (int i = 0; i < n; i++)
        p->cell_start[i + 1] = p->cell_start[i] + (uint64_t)t->cells[i].ms * 90;
    for (int c = 0; c < t->nchapters; c++) {
        int cell = np->nprograms > 0 ? np->program_cell[c] : 0;
        t->chapter_cell[c] = (uint32_t)cell;
        t->chapter_ms[c] = (uint32_t)(p->cell_start[cell < n ? cell : 0] / 90);
    }
    t->ms = (uint32_t)(p->cell_start[n] / 90);
    memcpy(t->audio_id, np->audio_id, sizeof t->audio_id);
    memcpy(t->subp_id, np->subp_id, sizeof t->subp_id);
    memcpy(t->palette, np->palette, sizeof t->palette);
    /* stream attributes: the title set's for titles; menus only need the stream IDs */
    if (np->domain == NAV_VTST && np->vtsn >= 1 && np->vtsn <= p->disc.nvts)
        p->pl_vts = p->disc.vts[np->vtsn - 1];
    else
        memset(&p->pl_vts, 0, sizeof p->pl_vts);
    p->pl_vts.wide = (uint8_t)np->wide;
    p->pl_vts.pal = (uint8_t)np->pal;
    p->pl_vts.width = (uint16_t)np->width;
    p->pl_vts.height = (uint16_t)np->height;
    if (np->domain != NAV_VTST) {
        p->pl_vts.naudio = DVD_MAX_AUDIO;
        p->pl_vts.nsubp = DVD_MAX_SUBP;
    }
    p->t = t;
    p->vts = &p->pl_vts;
    p->length = p->cell_start[n];
    return 0;
}

static int playable_audio(const dvdplay *p, int i);

/* With subtitles off, a forced subtitle stream (extension 9: the lines in another language
   that are part of the film, such as Star Wars' cantina scene) still shows: the one in the
   audio's language, else the first. Its units are ordinary ones; the stream is what is forced. */
static void pick_forced(dvdplay *p)
{
    const char *lang = p->audio_index >= 0 ? p->vts->audio[p->audio_index].lang : "";
    p->forced_index = -1;
    for (int i = 0; i < p->vts->nsubp && i < DVD_MAX_SUBP; i++)
        if (p->t->subp_id[i] >= 0 && p->vts->subp[i].ext == 9 &&
            (p->forced_index < 0 || (lang[0] && strncmp(p->vts->subp[i].lang, lang, 2) == 0)))
            p->forced_index = i;
}

/* Plays what the navigation machine gives next. Returns 0 when the disc stopped. */
static int nav_next(dvdplay *p)
{
    int r = dvd_nav_play(p->nav, &p->np);
    if (r <= 0) {
        if (r < 0)
            plat_log("dvd: menus: %s\n", dvd_nav_error(p->nav));
        return 0;
    }
    if (p->reader)
        reader_end(p);
    if (build_playlist(p) < 0)
        return 0;
    const nav_play *np = &p->np;
    plat_log("dvd: %s vts %d pgc %d: %d cells, start cell %d%s",
             np->domain == NAV_FP ? "first play" : np->domain == NAV_VMGM ? "VMG menu" : np->domain == NAV_VTSM ? "VTS menu" : "title",
             np->vtsn, np->pgcn, np->ncells, np->start_cell + 1, np->angles > 1 ? "" : "\n");
    if (np->angles > 1)
        plat_log(", angle %d of %d\n", np->angle, np->angles);
    if (np->uops)
        plat_log("dvd: the disc prohibits operations %08x here\n", (unsigned)np->uops);
    memset(&p->active, 0, sizeof(p->active));
    p->video_w = np->width;
    p->video_h = np->height;
    p->sar_w = (np->wide ? 16 : 4) * np->height;
    p->sar_h = (np->wide ? 9 : 3) * np->width;
    p->audio_index = np->audio >= 0 && playable_audio(p, np->audio) ? np->audio : -1;
    for (int i = 0; p->audio_index < 0 && i < DVD_MAX_AUDIO; i++)
        if (playable_audio(p, i))
            p->audio_index = i;
    p->has_audio = p->audio_open && p->audio_index >= 0;
    p->sub_index = np->domain == NAV_VTST && np->subp_shown && np->subp >= 0 && np->subp_id[np->subp] >= 0 ? np->subp : -1;
    p->menu_sub = np->subp >= 0 && np->subp_id[np->subp] >= 0 ? np->subp_id[np->subp] : np->subp_id[0] >= 0 ? np->subp_id[0] : 0x20;
    pick_forced(p);
    p->hli_on = 0;
    p->holding = 0;
    p->skip = 0;
    p->menu_open = 0;
    p->vobu_uops = 0;
    if (p->paused) {
        p->paused = 0;              /* a menu, or the film again, plays: a pause does not carry over */
        if (p->audio_open)
            plat_audio_pause(0);
    }
    if (!speed_allowed(p))
        set_speed(p, TEMPO_NORMAL);  /* from the film to a menu */
    seek_to(p, (int64_t)(p->cell_start[np->start_cell] + (uint64_t)np->start_ms * 90));
    threads_start_reader(p);
    return p->reader != NULL;
}

/* Ends the program chain now, as if it had played through: its post commands say what is next.
   Returns 0 when the disc stopped. */
static int skip_clip(dvdplay *p)
{
    plat_log("dvd: skipping %s pgc %d\n", p->np.domain == NAV_VTST ? "title" : "menu", p->np.pgcn);
    p->holding = 0;
    p->skip = 0;
    dvd_nav_pgc_done(p->nav);
    return nav_next(p);
}

/* The cell the reader stopped after has been shown (and its still time is over). */
static int nav_cell_end(dvdplay *p)
{
    int next = -1, cell = p->eof_cell;
    int r = p->holding == 2 ? 2 : dvd_nav_cell_done(p->nav, cell, &next);
    if (r == 1 && next >= 0 && next < p->t->ncells) {
        p->holding = 0;
        seek_to(p, (int64_t)p->cell_start[next]);
        return 1;
    }
    if (r == 2) {
        /* the program chain is over: its still time first, then its post commands */
        if (p->holding != 2 && p->np.pgc_still) {
            p->holding = 2;
            p->hold_until = p->np.pgc_still == 255 ? UINT64_MAX : plat_time_us() + (uint64_t)p->np.pgc_still * 1000000;
            return 1;
        }
        p->holding = 0;
        dvd_nav_pgc_done(p->nav);
        return nav_next(p);
    }
    p->holding = 0;
    return r < 0 ? 0 : nav_next(p);
}

/* Buttons whose time has come, and the highlight drawn into the menu's subpicture. */
static void update_buttons(dvdplay *p, uint64_t now)
{
    int changed = 0;
    for (;;) {
        struct hli_unit *u = NULL;
        plat_mutex_lock(p->lock);
        if (p->hli_head && p->hli_head->at <= now) {
            u = p->hli_head;
            p->hli_head = u->next;
            if (!p->hli_head)
                p->hli_tail = NULL;
        }
        plat_mutex_unlock(p->lock);
        if (!u)
            break;
        p->hli = u->h;
        p->hli_end = u->end;
        p->hli_on = p->hli.count > 0;
        int b = dvd_nav_sprm(p->nav, 8) >> 10;
        if (p->hli.force_select)
            b = p->hli.force_select;
        p->button = b >= 1 && b <= p->hli.count ? b : 1;
        dvd_nav_set_button(p->nav, p->button);
        changed = 1;
        free(u);
    }
    if (changed) {
        if (p->hli_on)
            plat_log("dvd: %d buttons, button %d highlighted%s\n", p->hli.count, p->button,
                     p->sub.index ? "" : " (no menu picture yet)");
        draw_highlight(p);
    }
    if (p->hli_on && p->hli_end != NO_PTS && now >= p->hli_end) {
        p->hli_on = 0;
        changed = 1;
    }
    if (changed)
        p->dirty = 1;
}

static void draw_highlight(dvdplay *p)
{
    if (!p->hli_on || !p->sub.index || p->button < 1 || p->button > p->hli.count)
        return;
    const dvd_button *b = &p->hli.button[p->button - 1];
    int k = b->scheme >= 1 && b->scheme <= 3 ? b->scheme - 1 : 0;
    dvd_spu_highlight(&p->sub, p->t->palette, b->x0, b->y0, b->x1, b->y1, p->hli.sel_color[k], p->hli.sel_alpha[k]);
    p->sub_overlay_id++;
    p->sub_shown = -1;          /* make update_subtitle hand it over again */
}

static void activate_button(dvdplay *p)
{
    int next = -1;
    if (p->button < 1 || p->button > p->hli.count)
        return;
    int r = dvd_nav_button(p->nav, p->hli.button[p->button - 1].cmd, p->button, &next);
    if (r == 1) {
        if (!nav_next(p))
            p->leave = 1;
    } else if (r == 2 && next >= 0 && next < p->t->ncells) {
        seek_to(p, (int64_t)p->cell_start[next]);
    } else {
        int b = dvd_nav_sprm(p->nav, 8) >> 10;   /* the command may have moved the highlight */
        if (b >= 1 && b <= p->hli.count && b != p->button) {
            p->button = b;
            draw_highlight(p);
        }
    }
}

static void button_input(dvdplay *p, uint32_t pressed)
{
    const dvd_button *b = &p->hli.button[p->button - 1];
    int to = (pressed & PLAT_BTN_UP) ? b->up : (pressed & PLAT_BTN_DOWN) ? b->down
           : (pressed & PLAT_BTN_LEFT) ? b->left : (pressed & PLAT_BTN_RIGHT) ? b->right : 0;
    if (to >= 1 && to <= p->hli.count && to != p->button) {
        p->button = to;
        dvd_nav_set_button(p->nav, to);
        draw_highlight(p);
        if (p->hli.button[to - 1].auto_action)
            activate_button(p);
        return;
    }
    if (pressed & (PLAT_BTN_CROSS | PLAT_BTN_START))
        activate_button(p);
}

static void play_input(dvdplay *p, uint32_t pressed)
{
    if (pressed)
        p->bar_until = plat_time_us() + BAR_US;
    if ((pressed & (PLAT_BTN_CROSS | PLAT_BTN_START)) && (p->paused || allowed(p, DVD_UOP_PAUSE))) {
        p->paused = !p->paused;
        toast(p, p->paused ? ICON_PAUSE : ICON_PLAY, p->paused ? "Paused" : "Play");
        if (p->has_audio)
            plat_audio_pause(p->paused);
        else if (!p->paused) {
            wall_start(p, p->shown_pts);
        }
    }
    if ((pressed & (PLAT_BTN_RIGHT | PLAT_BTN_LEFT)) &&
        allowed(p, DVD_UOP_TIME_SEARCH | ((pressed & PLAT_BTN_RIGHT) ? DVD_UOP_FORWARD_SCAN : DVD_UOP_BACKWARD_SCAN))) {
        int dir = (pressed & PLAT_BTN_RIGHT) ? 1 : -1;
        seek_to(p, (int64_t)p->shown_pts + dir * SEEK_STEP);
        toast(p, dir > 0 ? ICON_FORWARD : ICON_BACK, dir > 0 ? "+10 s" : "-10 s");
    }
    if ((pressed & PLAT_BTN_UP) && allowed(p, DVD_UOP_NEXT_PG))
        seek_chapter(p, 1);
    if ((pressed & PLAT_BTN_DOWN) && allowed(p, DVD_UOP_PREV_PG))
        seek_chapter(p, -1);
    if (pressed & PLAT_BTN_TRIANGLE) {
        p->menu_open = 1;
        p->menu_row = ROW_AUDIO;
        p->menu_chapter = current_chapter(p);
        return;
    }
    if (pressed & PLAT_BTN_SQUARE) {
        p->mode = (screen_mode)((p->mode + 1) % SCREEN_MODES);
        toast(p, ICON_SCREEN, "%s", screen_mode_name(p->mode));
        p->dirty = 1;
    }
    if (pressed & (PLAT_BTN_L | PLAT_BTN_R)) {
        /* another title of at least a minute */
        int dir = (pressed & PLAT_BTN_R) ? 1 : -1;
        for (int k = 1; k < p->disc.ntitles; k++) {
            int i = (p->ti + dir * k + p->disc.ntitles * 2) % p->disc.ntitles;
            if (p->disc.titles[i].ms >= 60000) {
                if (i != p->ti) {
                    p->next_title = i;
                    p->leave = 1;
                }
                break;
            }
        }
    }
    if (pressed & PLAT_BTN_CIRCLE)
        p->leave = 1;
}

int dvdplay_update(dvdplay *p, uint32_t pressed)
{
    uint64_t now = 0, t = plat_time_us();
    int new_frame = 0;

    /* Select, or holding ○, leaves the disc, as for a UMD (○ alone can loop: a disc's menu
       resumes a clip that calls the menu again) */
    if (pressed & PLAT_BTN_SELECT)
        p->leave = 1;
    if (plat_buttons() & PLAT_BTN_CIRCLE) {
        if (!p->circle_since)
            p->circle_since = t;
        else if (t - p->circle_since > QUIT_HOLD)
            p->leave = 1;
    } else {
        p->circle_since = 0;
    }
    if (p->leave) {
        save_resume(p);
        return 0;
    }

    if (p->nav && p->np.domain != NAV_VTST && !p->menu_open) {
        /* a menu: buttons, or × to skip a clip without them; ○ goes back to the film */
        if (p->hli_on)
            button_input(p, pressed);
        else if ((pressed & (PLAT_BTN_CROSS | PLAT_BTN_START)) && p->holding)
            p->skip = 1;             /* a still picture: go on to the next cell */
        else if ((pressed & (PLAT_BTN_CROSS | PLAT_BTN_START)) && allowed(p, DVD_UOP_NEXT_PG) && !skip_clip(p))
            p->leave = 1;            /* a clip: skip all of it */
        if (pressed & PLAT_BTN_CIRCLE) {
            /* ○ never traps: where the disc does not allow a resume, it leaves the disc */
            if ((!((p->np.uops | p->vobu_uops) & DVD_UOP_RESUME) || settings_get()->skip_clips) && dvd_nav_resume(p->nav)) {
                if (!nav_next(p))
                    p->leave = 1;
            } else {
                p->leave = 1;
            }
        }
        if (pressed & PLAT_BTN_SQUARE) {
            p->mode = (screen_mode)((p->mode + 1) % SCREEN_MODES);
            toast(p, ICON_SCREEN, "%s", screen_mode_name(p->mode));
            p->dirty = 1;
        }
    } else if (p->menu_open) {
        menu_input(p, pressed);
    } else if (p->nav && (pressed & PLAT_BTN_CIRCLE) && ((p->np.uops | p->vobu_uops) & (DVD_UOP_ROOT_MENU | DVD_UOP_TITLE_MENU)) &&
               !settings_get()->skip_clips) {
        p->leave = 1;                /* the disc does not allow its menu here: ○ leaves the disc */
    } else if (p->nav && (pressed & PLAT_BTN_CIRCLE)) {
        /* in a film: ○ calls the disc's menu (the root menu, else the title menu) */
        dvd_nav_set_position(p->nav, current_cell(p), current_cell_ms(p));
        if (dvd_nav_menu(p->nav, 3) || dvd_nav_menu(p->nav, 2)) {
            if (!nav_next(p))
                p->leave = 1;
        } else {
            p->leave = 1;
        }
    } else if (p->nav && p->hli_on) {
        button_input(p, pressed);    /* buttons over a film */
    } else if (p->nav && settings_get()->skip_clips && (pressed & (PLAT_BTN_CROSS | PLAT_BTN_START)) &&
               p->cell_start[p->t->ncells] < CLIP_MAX) {
        /* the Skip clips setting, as on a UMD: × or START ends a title that is not a film
           (a warning, a logo, a trailer); the disc goes on as if it had played to its end */
        if (!skip_clip(p))
            p->leave = 1;
    } else {
        if (p->nav)
            pressed &= ~(uint32_t)(PLAT_BTN_L | PLAT_BTN_R);   /* titles change through the menus */
        play_input(p, pressed);
    }
    if (p->leave) {
        save_resume(p);
        return 0;
    }
    int running = clock_now(p, &now);

    plat_mutex_lock(p->lock);
    if (!p->started) {
        /* The first picture after a seek: show it, then let the sound go from there. */
        if (p->vq_n > 0) {
            plat_frame_release(p->shown);
            p->shown = p->vq[0].f;
            p->shown_pts = p->vq[0].pts;
            p->shown_interlaced = p->vq[0].interlaced;
            memmove(p->vq, p->vq + 1, sizeof p->vq[0] * (size_t)(p->vq_n - 1));
            p->vq_n--;
            p->started = 1;
            p->audio_go = 1;
            wall_start(p, p->shown_pts);
            new_frame = 1;
            p->stats.shown++;
            plat_cond_broadcast(p->cond);
        } else if (p->has_audio && p->pcm_timeline && p->pcm_count > PCM_FRAMES - 3 * AC3_FRAME_SAMPLES) {
            /* The sound has filled its ring before any picture came (a menu that starts with
               its music alone): let the sound go, the picture shows when its time comes. */
            p->started = 1;
            p->audio_go = 1;
            p->shown_pts = p->pcm_start_pts;
            wall_start(p, p->shown_pts);
            plat_log("dvd: sound before the first picture, starting with the sound\n");
            plat_cond_broadcast(p->cond);
        }
    } else if (running && !p->paused) {
        /* A picture up to CATCH_UP late is shown, in order, as in the UMD player: the clock moves
           in steps of the sound card's buffers, two of which can come between two updates. */
        while (p->vq_n >= 2 && p->vq[1].pts <= now && now - p->vq[0].pts > CATCH_UP) {
            plat_frame_release(p->vq[0].f);
            memmove(p->vq, p->vq + 1, sizeof p->vq[0] * (size_t)(p->vq_n - 1));
            p->vq_n--;
            p->stats.dropped++;
        }
        if (p->vq_n > 0 && p->vq[0].pts <= now) {
            if (now - p->vq[0].pts > 9000)
                p->stats.late++;
            plat_frame_release(p->shown);
            p->shown = p->vq[0].f;
            p->shown_pts = p->vq[0].pts;
            p->shown_interlaced = p->vq[0].interlaced;
            memmove(p->vq, p->vq + 1, sizeof p->vq[0] * (size_t)(p->vq_n - 1));
            p->vq_n--;
            new_frame = 1;
            p->stats.shown++;
            plat_cond_broadcast(p->cond);
        }
    }
    int done = p->video_done && p->vq_n == 0 && (!p->has_audio || sound_out(p));
    plat_mutex_unlock(p->lock);
    if (running)
        p->stats.now = now;

    if (p->nav) {
        /* the end of the cells read: a still, then the navigation machine */
        if (p->holding && p->hold_until != UINT64_MAX && t >= p->hold_until)
            p->hold_until = 0;
        if (((done && p->started) || p->skip) && !p->holding) {
            p->skip = 0;
            int cell = p->eof_cell, still = p->cell_still && cell < p->t->ncells ? p->cell_still[cell] : 0;
            if (still) {
                p->holding = 1;
                p->hold_until = still == 255 ? UINT64_MAX : t + (uint64_t)still * 1000000;
            } else if (!nav_cell_end(p)) {
                p->finished = 1;
                return 0;
            }
        } else if (p->holding && (p->hold_until == 0 || p->skip)) {
            p->skip = 0;
            if (!nav_cell_end(p)) {
                p->finished = 1;
                return 0;
            }
        }
        if (t - p->tick_at >= 1000000 && !p->paused) {
            if (p->tick_at && dvd_nav_tick(p->nav, 1) && !nav_next(p))
                return 0;
            p->tick_at = t;
            if (p->np.domain == NAV_VTST)
                dvd_nav_set_position(p->nav, current_cell(p), current_cell_ms(p));
        }
    } else if (done && p->started) {
        p->finished = 1;
        save_resume(p);
        return 0;
    }
    if (t - p->perf_at >= 10000000) {
        /* Timing log, every 10 s: as the UMD player's "perf" lines. */
        dvdplay_stats *a = &p->perf_prev, b = p->stats;
        double secs = p->perf_at ? (t - p->perf_at) / 1e6 : 0;
        if (secs > 0)
            plat_log("perf: dvd %.1f frames/s shown, %u dropped, %u late, %u underruns; decode %.1f ms a frame; "
                     "queued %.1f MB video, %.2f s sound, %d frames\n",
                     (b.shown - a->shown) / secs, b.dropped - a->dropped, b.late - a->late, b.underruns - a->underruns,
                     p->decode_n ? p->decode_us / 1000.0 / p->decode_n : 0.0, p->es_bytes / 1048576.0,
                     p->pcm_count / 48000.0, p->vq_n);
        if (!p->full_power && secs > 0 && (b.late - a->late > 2 || b.dropped - a->dropped > 4) && !p->paused) {
            p->full_power = 1;
            plat_set_power(PLAT_POWER_FULL);
            plat_log("dvd: pictures came late: full CPU speed from now on\n");
        }
        p->decode_us = 0;
        p->decode_n = 0;
        p->perf_prev = b;
        p->perf_at = t;
    }
    if (t - p->last_awake > 1000000) {
        plat_keep_awake();
        p->last_awake = t;
    }
    if (p->nav) {
        uint64_t at = running ? now : p->shown_pts;
        plat_mutex_lock(p->lock);
        int k = 0;
        while (k < p->uq_n && p->uq[k].at <= at)
            k++;
        if (k) {
            if (p->vobu_uops != p->uq[k - 1].uops)
                plat_log("dvd: the disc prohibits operations %08x in this part\n", (unsigned)p->uq[k - 1].uops);
            p->vobu_uops = p->uq[k - 1].uops;
            memmove(p->uq, p->uq + k, sizeof p->uq[0] * (size_t)(p->uq_n - k));
            p->uq_n -= k;
        }
        plat_mutex_unlock(p->lock);
        update_buttons(p, at);
    }
    update_subtitle(p, running ? now : p->shown_pts);
    if (update_osd(p) || new_frame || p->dirty)
        present(p);
    return 1;
}

int dvdplay_next_title(const dvdplay *p)
{
    return p->next_title;
}

void dvdplay_get_stats(const dvdplay *p, dvdplay_stats *out)
{
    *out = p->stats;
    out->es_bytes = p->es_bytes;
    out->pcm_frames = p->pcm_count;
    out->queued = (uint32_t)p->vq_n;
    out->title = p->ti;
    out->titles = p->disc.ntitles;
}

void dvdplay_close(dvdplay *p)
{
    if (!p)
        return;
    if (p->lock) {
        plat_mutex_lock(p->lock);
        p->quit = 1;
        plat_cond_broadcast(p->cond);
        plat_mutex_unlock(p->lock);
    }
    plat_thread_join(p->reader);
    plat_thread_join(p->vthread);
    if (p->audio_open)
        plat_audio_close();
    pool_stop(&p->pool);
    if (p->lock) {
        for (int i = 0; i < p->vq_n; i++)
            plat_frame_release(p->vq[i].f);
        clear_queues(p);
    }
    plat_frame_release(p->shown);
    plat_set_power(PLAT_POWER_PLAYBACK);
    if (p->cond)
        plat_cond_destroy(p->cond);
    if (p->lock)
        plat_mutex_destroy(p->lock);
    free(p->sub.rgba);
    free(p->sub.index);
    if (p->nav) {
        dvd_nav_close(p->nav);
        free(p->pl_title.cells);
        free(p->pl_title.chapter_ms);
        free(p->pl_title.chapter_cell);
        free(p->cell_still);
        free(p->cell_cmd);
    }
    free(p->ui.rgba);
    free(p->pcm);
    free(p->cell_start);
    dvd_close(&p->disc);
    plat_iso_close(&p->src);
    free(p);
}

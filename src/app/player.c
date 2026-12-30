#include "player.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/atrac3p/at3p.h"
#include "../core/demux.h"
#include "../core/h264.h"
#include "../core/iso9660.h"
#include "../core/png.h"
#include "../core/sfo.h"
#include "../core/umdv.h"
#include "../core/vtiming.h"
#include "../platform/platform.h"
#include "osd.h"
#include "resume.h"
#include "volume.h"
#include "settings.h"
#include "screen.h"
#include "sfx.h"
#include "tempo.h"

#define VQ_BYTES      (4 * 1024 * 1024)  /* queued video access units */
#define VQ_MAX        512
#define PCM_FRAMES    (48000 / 2 + 2048) /* about 0.5 s of decoded audio; a track switch drops it */
#define AQ_FRAMES     96                 /* compressed frames queued per audio track (4 s) */
#define AQ_SLOT       2048               /* largest ATRAC3plus frame with its header */
#define AQ_TARGET     48                 /* the reader pauses when the playing track has 2 s queued */
#define AUDIO_RATE    48000
#define START_AUDIO   (AUDIO_RATE / 5)   /* audio buffered before playback starts */
#define STALL_RESTART 3000000            /* us without a new frame before the player restarts reading */
#define FRAMES_AHEAD  6                  /* decoded frames kept ahead of the clock: slack for busy scenes */
#define MAX_DECODED   8
#define RESOLVE_SPAN  (3 * VTIMING_SETTLE + 2)
#define AT3P_FRAME_TICKS (AT3P_FRAME_SAMPLES * 90000 / AUDIO_RATE)
#define SEEK_STEP     (10 * 90000)       /* left and right */
#define CHAPTER_BACK  (3 * 90000)        /* "previous chapter" within this of a chapter start restarts it */
#define CLOCK_LEAD    (2 * 1024 * 90000 / AUDIO_RATE)  /* two audio buffers, in 90 kHz */

#define SUBQ          128                /* queued subtitle units, all tracks together */
#define SUB_PNG_MAX   (256 * 1024)
#define SUB_HEADER    18                 /* size, "0088", duration, ?, x, y, 0; then the PNG */
#define VIDEO_W       720
#define VIDEO_H       480
#define UI_W          960                /* the UI layer is drawn at Vita screen size */
#define TOAST_US      2500000
#define SCRUB_DELAY   400000             /* us left or right is held before scrubbing starts */
#define DETECT_US     5000000            /* border detection interval */
#define CATCH_UP      5400               /* 90 kHz: a picture this late is still shown, not dropped (60 ms) */
#define LATE_TICKS    4050               /* a picture shown this late counts as running late (45 ms) */
#define CALM_US       30000000           /* clean playback before going back to the lower CPU speed */
#define SAVE_US       10000000           /* save the resume point every 10 s while playing */
#define MIN_TITLE     (60 * 90000)       /* L and R skip shorter titles: menus, logos, warnings */
#define RESUME_TAIL   (30 * 90000)       /* within 30 s of the end, start over next time */
#define PTS_REORDER   90000              /* the reader stops this far past a title's end */
/* The options panel, and the list its Picture row opens. */
enum { ROW_AUDIO, ROW_VOLUME, ROW_SUBTITLES, ROW_SPEED, ROW_PICTURE, ROW_CHAPTER, MENU_ROWS };
enum { PIC_SCREEN, PIC_SCANLINES, PIC_SYNC, PIC_ROWS };

enum { AU_PENDING, AU_READY, AU_DROP };

typedef struct sub_unit {
    uint64_t pts;
    uint32_t duration;               /* 90 kHz */
    int x, y;
    uint32_t size, seq;
    int track;                       /* substream 0x80-0x9F */
    uint8_t *png;                    /* malloc'd, size bytes */
} sub_unit;

typedef struct aq_frame {
    uint64_t pts;
    uint32_t size;                   /* including the 8-byte frame header */
    uint8_t data[AQ_SLOT];
} aq_frame;

/* Compressed frames of one audio track, oldest first. Every track of the clip is demuxed so a
   switch can continue from the same moment without reading the clip again. */
typedef struct audio_queue {
    aq_frame *frames;                /* AQ_FRAMES, NULL if the clip has no such track */
    uint32_t first, count;
} audio_queue;

typedef struct vq_entry {
    uint32_t off, size, id;
    uint64_t pts;
    uint8_t state, ref, field;
} vq_entry;

typedef struct decoded {
    plat_frame *frame;
    uint64_t pts;
} decoded;

struct player {
    /* Disc, read-only after open. */
    umd_source src;
    iso_volume vol;
    umdv_playlist playlist;
    umdv_clip clip;
    uint8_t *clp_buf;
    iso_entry mps;
    const umdv_title *title;         /* &cur */
    umdv_title cur;                  /* the title, narrowed to the item that plays */
    int title_index, item;
    int has_audio;

    /* Shared between threads, guarded by lock. */
    plat_mutex *lock;
    plat_cond *cond;
    plat_mutex *io_lock;             /* ISO reads: the reader and the border probe share the source */
    int quit, eof;
    int stop;                        /* the reader should stop for a seek */
    uint64_t min_pts;                /* frames and audio before this time are dropped (after a seek) */
    int seeking;                     /* no frame shown since the last seek: the position is min_pts */
    int64_t events_done;             /* event marks up to this time have been reported */
    int missing_logged;              /* said once that the title's stream has no video */
    uint64_t entry_pts;              /* the seek table's time for the picture reading starts at, or 0 */
    uint8_t *vq_data;
    uint32_t vq_write;               /* next free byte when the ring is not empty */
    vq_entry vq[VQ_MAX];
    uint32_t vq_first, vq_count;
    int have_sps, field_coded;
    h264_sps sps;
    uint8_t sps_nal[H264_MAX_PARAM_SET], pps_nal[H264_MAX_PARAM_SET];
    uint32_t sps_size, pps_size;
    int16_t *pcm;
    uint32_t pcm_read, pcm_count;    /* in sample frames */
    uint64_t pcm_base_pts;           /* time of the sample at pcm_read is base + consumed samples */
    uint64_t pcm_consumed;
    int want_audio;                  /* the track the user picked; the reader switches to it */
    audio_queue aq[DEMUX_AUDIO_TRACKS];
    sub_unit subs[SUBQ];
    uint32_t sub_first, sub_count, sub_seq;
    uint64_t pcm_first_pts;
    int have_audio_pts, audio_started;
    uint32_t underruns;              /* audio callbacks the PCM ring could not fill while playing */
    uint32_t underruns_seen;         /* the count when the main thread last checked */
    int power_full;                  /* stay at full CPU speed: playback ran short or late at the lower one */
    uint64_t late_us;                /* when playback last ran late or short */
    uint64_t calm_us;                /* clean playback needed to drop back to the lower speed */
    soundlog log;                    /* what the callback gave since the clock's start: the clock reads it */
    tempo tempo;                     /* the time stretch, on while the speed is not 1x */
    /* Screen sync (display_clock): the callback reads the sound at ds_ratio frames per frame
       it plays, between samples where it falls (rs_frac past pcm_read, rs_prev before it). */
    int ds_on;
    double ds_ratio, rs_frac;
    int16_t rs_prev[2];

    /* Reader thread only. */
    plat_thread *reader;
    demux *dmx;
    h264_parser h264;
    vtiming vt;
    at3p_decoder *at3p;
    int at3p_channels;
    int audio_sub;                   /* the track being decoded */
    int resync;                      /* after a switch: drop frames before resync_pts */
    uint64_t resync_pts;
    int sub_sub;                     /* subtitle substream or DEMUX_NONE */

    /* Main thread only. */
    plat_video *video;
    int video_disabled;              /* this platform cannot decode the stream: audio only */
    decoded frames[MAX_DECODED];
    int frame_count;
    plat_frame *shown;
    uint64_t shown_pts;
    plat_present_info present;
    uint8_t *sub_rgba, *sub_work;    /* decoded subtitle image and PNG scratch */
    uint32_t sub_shown_seq;          /* seq of the unit in sub_rgba, 0 for none */
    int sub_x, sub_y;                /* its place in video pixels */
    int dirty;                       /* the shown frame must be presented again */

    /* Screen mode and the picture area found inside black borders (grows, never shrinks). */
    screen_mode mode;
    crop_rect active;
    int have_active;
    uint64_t last_detect_us;

    /* On-screen display. */
    canvas ui;
    osd_view osd_drawn;              /* what the UI canvas holds, when osd_valid */
    int osd_valid;
    /* Each change to the canvas gets an id; the rows changed since the last one handed to the
       platform go with the next, so a second's tick of the time bar copies 82 rows, not 544. */
    uint32_t osd_id, osd_shown_id;
    int osd_dirty_from, osd_dirty_to;
    int menu_open, menu_row, menu_chapter;
    int menu_picture, menu_pic_row;  /* the Picture list is open in the panel's place; its row */
    char toast[64];
    icon_id toast_icon;
    uint64_t toast_until;
    int paused, audio_open;
    int leave;                       /* circle: back to the library */
    int intro, skipped;              /* player_options.intro; × skipped it */
    int menu_mode, menu_request;     /* player_options.menu; Circle asked for the disc menu */
    int interactive;                 /* player_options.interactive */
    int menu_short;                  /* a short title in menu mode: always Fit */
    int menu_wide;                   /* player_set_menu_wide */
    float menu_scale;                /* player_menu_scale, from the last present */
    int video_drained;               /* the decoder gave up its last pictures at the stream's end */
    int hold;                        /* player_set_hold: nothing is presented */
    int window_on;                   /* player_set_window */
    float window[4];
    const uint8_t *layer;            /* player_set_layer */
    int layer_w, layer_h, layer_stride;
    uint32_t layer_id;
    const plat_sprite *layer_sprites;  /* drawn by the GPU instead of the layer (plat_draws_sprites) */
    int layer_sprite_count;
    char resume_key[128];            /* empty: do not remember */
    char disc_title[96];             /* PARAM.SFO TITLE */
    int next_title;                  /* L or R: the title to switch to, or -1 */
    int scrub_dir;                   /* left or right held: -1 or 1, else 0 */
    int scrubbing;                   /* held long enough to scrub; the seek happens on release */
    uint64_t scrub_start_us, scrub_last_us;
    int touch_down, touch_drag, touch_x, touch_y;   /* a finger on the screen, where it went down */
    int touch_off;                   /* player_set_touch(0): the disc's menus have the screen */
    int touch_moved;                 /* it moved too far to count as a tap */
    uint64_t touch_us;
    uint64_t tap_us;                 /* when the last tap lifted, for a double tap */
    int tap_x;
    int64_t scrub_target;
    uint64_t bar_until;              /* the time bar shows until then after a chapter change */
    uint64_t last_save_us;
    int ended;
    int held;                        /* the title ends at a one-chapter play's next chapter, not its own end */
    uint64_t audio_base_played;      /* plat_audio_played() when playback started */
    uint64_t clk_raw, clk_us, clk_last;  /* last audio clock reading, when it changed, last value given */
    uint64_t clk_base;                   /* the steered clock at clk_us */
    int speed;                           /* the speed the user chose (tempo_speed); the callback reads it */
    double clk_speed;                    /* the speed of what is heard now: the pictures follow it */
    uint64_t drain_us, drain_pts;        /* when the title's audio ran out, and the clock then */
    uint64_t wall_base_us, wall_base_pts;
    /* Screen sync: the clock moves ds_tick (90 kHz) a refresh from ds_base_pts at refresh
       ds_base_v, the sound at ds_speed (corrected by ds_err, the sound ahead of the clock). */
    int ds_base_set;
    uint64_t ds_base_v, ds_last_v;
    double ds_base_pts, ds_tick, ds_speed, ds_err;
    uint64_t last_report_us;
    /* Playback timing for the log, one line every 2 s (see report_timing). */
    struct {
        uint64_t since, last_shown_us, last_update_us;
        uint64_t decode_us, present_us, update_us;     /* time spent in decode_ahead, present, player_update */
        uint32_t intervals[256], n;                    /* us between pictures shown */
        uint32_t worst_update_us, late_at_start;
        uint32_t worst_detect_us, worst_osd_us;        /* border detection, the on-screen display */
        uint32_t worst_decode_us, worst_present_us, worst_save_us, caught_up;   /* slowest single calls; pictures shown late, in order */
        uint32_t shown_at_start;
    } tm;
    uint64_t last_awake_us;
    uint64_t last_frame_us, last_stall_log_us;   /* for the stall log */
    int stall_retries;               /* stall restarts since the last frame shown */
    uint32_t frames_shown, frames_late;
    uint32_t wait_pending, wait_empty;  /* decode_ahead found the queue head unresolved or empty */
    uint32_t reader_wait_pcm, reader_wait_vq;
};

/* ---- disc ---- */

static uint8_t *read_file(player *p, const char *path, uint32_t *size)
{
    iso_entry e;
    uint8_t *buf;

    if (iso_find(&p->vol, path, &e) < 0 || e.is_dir || !(buf = malloc(e.size)))
        return NULL;
    if (iso_read(&p->vol, &e, 0, buf, e.size) != (int64_t)e.size) {
        free(buf);
        return NULL;
    }
    *size = e.size;
    return buf;
}

static int64_t read_mps(void *user, uint64_t off, void *dst, uint32_t len)
{
    player *p = (player *)user;
    int64_t n;

    plat_mutex_lock(p->io_lock);
    n = iso_read(&p->vol, &p->mps, off, dst, len);
    plat_mutex_unlock(p->io_lock);
    return n;
}

/* ---- video queue (lock held) ---- */

/* Finds room for size contiguous bytes, or returns -1 if the ring is full. */
static int64_t vq_alloc(player *p, uint32_t size)
{
    uint32_t oldest;

    if (p->vq_count == VQ_MAX)
        return -1;
    if (p->vq_count == 0)
        return size <= VQ_BYTES ? 0 : -1;
    oldest = p->vq[p->vq_first].off;
    if (p->vq_write >= oldest) {
        if (VQ_BYTES - p->vq_write >= size)
            return p->vq_write;
        return size < oldest ? 0 : -1;
    }
    return oldest - p->vq_write > size ? (int64_t)p->vq_write : -1;
}

static void vq_resolve(player *p, int at_end)
{
    uint32_t n = p->vq_count < RESOLVE_SPAN ? p->vq_count : RESOLVE_SPAN;

    for (uint32_t k = p->vq_count - n; k < p->vq_count; k++) {
        vq_entry *e = &p->vq[(p->vq_first + k) % VQ_MAX];
        uint64_t pts;
        int r;

        if (e->state != AU_PENDING)
            continue;
        r = vtiming_get(&p->vt, e->id, &pts);
        if (r > 0) {
            e->state = AU_READY;
            e->pts = pts;
        } else if (r < 0 || at_end) {
            e->state = AU_DROP;
        }
    }
}

/* ---- reader thread ---- */

static int stopping(const player *p)
{
    return p->quit || p->stop;
}

/* A title can use part of a clip: Harry Potter's "5Blank" is the first second of a 20 s clip,
   and its chapter titles are slices of the movie. Nothing at or after the title's end plays. */
static int past_title(const player *p, uint64_t pts)
{
    return pts >= p->title->end_pts;
}

static void push_video(player *p, const demux_unit *u)
{
    uint64_t pts = u->pts;
    h264_au_info info;
    uint32_t id;
    int64_t off = 0;
    vq_entry *e;

    if (h264_parse_au(&p->h264, u->data, u->size, &info) < 0)
        return;
    /* The entry point's I picture often has no PES PTS, and without one no picture can be timed
       until the next PTS, up to a second later. The seek table has its time. */
    if (p->entry_pts) {
        if (u->pts == PS_NO_TS && info.slice_type == H264_SLICE_I)
            pts = p->entry_pts;
        p->entry_pts = 0;
    }
    if (!p->have_sps) {
        if (!p->h264.sps.valid || !p->h264.pps_size)
            return;
        vtiming_reset(&p->vt, &p->h264.sps);
    }
    id = vtiming_push(&p->vt, &info, pts);

    plat_mutex_lock(p->lock);
    if (!p->have_sps) {
        p->sps = p->h264.sps;
        memcpy(p->sps_nal, p->h264.sps_nal, p->h264.sps_size);
        memcpy(p->pps_nal, p->h264.pps_nal, p->h264.pps_size);
        p->sps_size = p->h264.sps_size;
        p->pps_size = p->h264.pps_size;
        p->field_coded = info.field_pic;
        p->have_sps = 1;
    }
    if (!stopping(p) && vq_alloc(p, u->size) < 0)
        p->reader_wait_vq++;
    while (!stopping(p) && (off = vq_alloc(p, u->size)) < 0)
        plat_cond_wait(p->cond, p->lock);
    if (!stopping(p)) {
        memcpy(p->vq_data + off, u->data, u->size);
        p->vq_write = (uint32_t)off + u->size;
        e = &p->vq[(p->vq_first + p->vq_count++) % VQ_MAX];
        e->off = (uint32_t)off;
        e->size = u->size;
        e->id = id;
        e->state = AU_PENDING;
        e->ref = info.nal_ref_idc != 0;
        e->field = (uint8_t)info.field_pic;
        e->pts = 0;
        vq_resolve(p, 0);
        plat_cond_broadcast(p->cond);
    }
    plat_mutex_unlock(p->lock);
}

static void push_audio(player *p, const demux_unit *u)
{
    audio_queue *q = &p->aq[u->sub_id % DEMUX_AUDIO_TRACKS];
    aq_frame *f;

    if (u->size > AQ_SLOT || u->pts == PS_NO_TS || past_title(p, u->pts))
        return;
    plat_mutex_lock(p->lock);
    if (q->frames) {
        if (q->count == AQ_FRAMES) {      /* a track nobody plays: keep only the newest */
            q->first = (q->first + 1) % AQ_FRAMES;
            q->count--;
        }
        f = &q->frames[(q->first + q->count++) % AQ_FRAMES];
        f->pts = u->pts;
        f->size = u->size;
        memcpy(f->data, u->data, u->size);
        plat_cond_broadcast(p->cond);
    }
    plat_mutex_unlock(p->lock);
}

/* Writes samples to the PCM ring (lock held). Silence when pcm is NULL. */
static void pcm_write(player *p, const int16_t *pcm, uint32_t frames)
{
    uint32_t write = (p->pcm_read + p->pcm_count) % PCM_FRAMES;

    for (uint32_t i = 0; i < frames; i++) {
        p->pcm[(write + i) % PCM_FRAMES * 2] = pcm ? pcm[i * 2] : 0;
        p->pcm[(write + i) % PCM_FRAMES * 2 + 1] = pcm ? pcm[i * 2 + 1] : 0;
    }
    p->pcm_count += frames;
}

/* Decodes frames of the playing track into the PCM ring while it has room. Also performs a
   track switch: the decoded audio not yet played is dropped, and the new track continues from
   the time of the next sample to play, so the clock and the video carry on. */
static void decode_audio(player *p)
{
    static aq_frame f;
    static float left[AT3P_FRAME_SAMPLES], right[AT3P_FRAME_SAMPLES];
    static int16_t pcm[AT3P_FRAME_SAMPLES * 2];
    float *out[2] = {left, right};

    for (;;) {
        audio_queue *q;
        int prime = 0, ok;

        plat_mutex_lock(p->lock);
        if (stopping(p)) {
            plat_mutex_unlock(p->lock);
            return;
        }
        if (p->want_audio != p->audio_sub) {
            p->resync_pts = p->have_audio_pts ? p->pcm_base_pts + p->pcm_consumed * 90000 / AUDIO_RATE : p->min_pts;
            p->resync = p->have_audio_pts;
            p->pcm_count = 0;
            p->pcm_base_pts = p->resync_pts;
            p->pcm_consumed = 0;
            plat_log("audio: track 0x%02x from %.2f s (decoded audio dropped)\n", p->want_audio,
                     (double)(p->resync_pts - p->title->start_pts) / 90000.0);
            p->audio_sub = p->want_audio;
            p->at3p_channels = 0;
        }
        q = &p->aq[p->audio_sub % DEMUX_AUDIO_TRACKS];
        if (!q->frames || q->count == 0 || PCM_FRAMES - p->pcm_count < 2 * AT3P_FRAME_SAMPLES) {
            plat_mutex_unlock(p->lock);
            return;
        }
        f = q->frames[q->first];
        q->first = (q->first + 1) % AQ_FRAMES;
        q->count--;
        plat_cond_broadcast(p->cond);
        plat_mutex_unlock(p->lock);

        if (f.pts + AT3P_FRAME_TICKS < p->min_pts)
            continue;   /* before the seek target */
        if (p->resync) {
            if (f.pts + 2 * AT3P_FRAME_TICKS <= p->resync_pts)
                continue;
            prime = f.pts < p->resync_pts;   /* decode it to warm the decoder up, but do not play it */
        }
        if (!p->at3p_channels) {
            p->at3p_channels = (f.data[2] >> 2) & 7;
            if (at3p_init(p->at3p, p->at3p_channels) < 0) {
                plat_log("unsupported audio channel mode %d\n", p->at3p_channels);
                p->at3p_channels = -1;
            }
        }
        if (p->at3p_channels < 0)
            continue;
        ok = at3p_decode(p->at3p, f.data + AT3P_HEADER_SIZE, f.size - AT3P_HEADER_SIZE, out) == 0;
        if (prime)
            continue;
        if (!ok) {
            memset(left, 0, sizeof(left));
            memset(right, 0, sizeof(right));
        }
        if (p->at3p_channels == 1)
            memcpy(right, left, sizeof(left));
        at3p_to_s16(out, 2, pcm);

        plat_mutex_lock(p->lock);
        if (!stopping(p)) {
            if (p->resync) {
                /* Line the new track up with the old timeline. Tracks share a frame grid, so the gap is
                   normally 0; it is never more than one frame. */
                uint64_t gap = f.pts > p->resync_pts ? (f.pts - p->resync_pts) * AUDIO_RATE / 90000 : 0;
                if (gap > AT3P_FRAME_SAMPLES)
                    gap = AT3P_FRAME_SAMPLES;
                pcm_write(p, NULL, (uint32_t)gap);
                p->resync = 0;
            }
            if (!p->have_audio_pts) {
                p->pcm_first_pts = f.pts;
                p->pcm_base_pts = f.pts;
                p->pcm_consumed = 0;
                p->have_audio_pts = 1;
            }
            pcm_write(p, pcm, AT3P_FRAME_SAMPLES);
        }
        plat_mutex_unlock(p->lock);
    }
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void drop_sub(player *p)
{
    free(p->subs[p->sub_first].png);
    p->subs[p->sub_first].png = NULL;
    p->sub_first = (p->sub_first + 1) % SUBQ;
    p->sub_count--;
}

static void push_sub(player *p, const demux_unit *u)
{
    sub_unit *s;
    uint32_t size;
    uint8_t *png;

    if (u->size <= SUB_HEADER || u->pts == PS_NO_TS)
        return;
    size = u->size - SUB_HEADER;
    if (size > SUB_PNG_MAX || !(png = malloc(size)))
        return;
    memcpy(png, u->data + SUB_HEADER, size);
    plat_mutex_lock(p->lock);
    if (p->sub_count == SUBQ)        /* subtitles are sparse; drop the oldest rather than wait */
        drop_sub(p);
    s = &p->subs[(p->sub_first + p->sub_count++) % SUBQ];
    s->pts = u->pts;
    s->duration = be32(u->data + 6);
    s->x = u->data[12] << 8 | u->data[13];
    s->y = u->data[14] << 8 | u->data[15];
    s->size = size;
    s->seq = ++p->sub_seq;
    s->track = u->sub_id;
    s->png = png;
    plat_mutex_unlock(p->lock);
}

/* True when the reader should read more: the playing track's queue is short and video has room. */
static int reader_needs_data(player *p)
{
    const audio_queue *q = &p->aq[p->want_audio % DEMUX_AUDIO_TRACKS];
    int audio_short = !p->has_audio || !q->frames || q->count < AQ_TARGET;
    /* Video that cannot be timed yet needs the next PTS further on in the stream. Without this,
       a full audio queue (audio not started, so not drained) would wait for video forever. */
    int video_starved = p->vq_count == 0 || p->vq[p->vq_first].state == AU_PENDING;
    if (video_starved && (!q->frames || q->count < AQ_FRAMES - 8))
        audio_short = 1;
    return audio_short && p->vq_count < VQ_MAX / 2;
}

static void reader_main(void *user)
{
    player *p = (player *)user;
    demux_unit u;
    int more = 1;

    while (!stopping(p) && more) {
        decode_audio(p);
        plat_mutex_lock(p->lock);
        if (!stopping(p) && !reader_needs_data(p)) {
            plat_cond_wait(p->cond, p->lock);
            plat_mutex_unlock(p->lock);
            continue;
        }
        plat_mutex_unlock(p->lock);
        if (demux_next(p->dmx, &u) <= 0) {
            more = 0;
        } else if (u.type != DEMUX_SUBTITLE && u.pts != PS_NO_TS && u.pts > (uint64_t)p->title->end_pts + PTS_REORDER) {
            more = 0;         /* well past the title's end, beyond any reordered picture before it */
        } else if (u.type == DEMUX_VIDEO) {
            push_video(p, &u);
        } else if (u.type == DEMUX_AUDIO) {
            push_audio(p, &u);
        } else if (u.type == DEMUX_SUBTITLE) {
            push_sub(p, &u);
        }
    }
    plat_mutex_lock(p->lock);
    vtiming_finish(&p->vt);
    vq_resolve(p, 1);
    plat_mutex_unlock(p->lock);
    /* End of the clip: decode what is still queued, then report the end. */
    for (;;) {
        const audio_queue *q = &p->aq[p->audio_sub % DEMUX_AUDIO_TRACKS];
        decode_audio(p);
        plat_mutex_lock(p->lock);
        if (stopping(p) || !q->frames || q->count == 0) {
            p->eof = 1;
            plat_cond_broadcast(p->cond);
            plat_mutex_unlock(p->lock);
            break;
        }
        plat_cond_wait(p->cond, p->lock);
        plat_mutex_unlock(p->lock);
    }
}

/* ---- audio callback (platform thread) ---- */

/* Screen sync: frames of sound at ds_ratio sound frames each, read between samples with a
   4-point (Catmull-Rom) curve. A ratio within 1% of 1 changes the pitch by under a sixth of a
   semitone. Lock held. Returns the frames written. */
static int stretch(player *p, int16_t *out, int frames)
{
    double fr = p->rs_frac, r = p->ds_ratio;
    int n = 0;

    while (n < frames) {
        const int16_t *a, *b, *c;
        if (p->pcm_count < 3) {
            if (!p->eof || p->pcm_count == 0)
                break;
            /* the last samples of the title, as they are, so the sound ends */
            out[n * 2] = p->pcm[p->pcm_read * 2];
            out[n * 2 + 1] = p->pcm[p->pcm_read * 2 + 1];
            p->pcm_read = (p->pcm_read + 1) % PCM_FRAMES;
            p->pcm_count--;
            p->pcm_consumed++;
            n++;
            continue;
        }
        a = &p->pcm[p->pcm_read * 2];
        b = &p->pcm[(p->pcm_read + 1) % PCM_FRAMES * 2];
        c = &p->pcm[(p->pcm_read + 2) % PCM_FRAMES * 2];
        for (int ch = 0; ch < 2; ch++) {
            double x0 = p->rs_prev[ch], x1 = a[ch], x2 = b[ch], x3 = c[ch];
            double y = x1 + 0.5 * fr * (x2 - x0 + fr * (2 * x0 - 5 * x1 + 4 * x2 - x3 + fr * (3 * (x1 - x2) + x3 - x0)));
            out[n * 2 + ch] = (int16_t)(y > 32767 ? 32767 : y < -32768 ? -32768 : lrint(y));
        }
        n++;
        for (fr += r; fr >= 1.0 && p->pcm_count >= 3; fr -= 1.0) {
            p->rs_prev[0] = p->pcm[p->pcm_read * 2];
            p->rs_prev[1] = p->pcm[p->pcm_read * 2 + 1];
            p->pcm_read = (p->pcm_read + 1) % PCM_FRAMES;
            p->pcm_count--;
            p->pcm_consumed++;
        }
    }
    p->rs_frac = fr < 1.0 ? fr : 0.0;
    return n;
}

/* Sound from the ring, as it is. Lock held. */
static int ring_read(void *user, int16_t *out, int frames)
{
    player *p = (player *)user;
    int n = frames < (int)p->pcm_count ? frames : (int)p->pcm_count;

    for (int i = 0; i < n; i++) {
        out[i * 2] = p->pcm[(p->pcm_read + i) % PCM_FRAMES * 2];
        out[i * 2 + 1] = p->pcm[(p->pcm_read + i) % PCM_FRAMES * 2 + 1];
    }
    p->pcm_read = (p->pcm_read + n) % PCM_FRAMES;
    p->pcm_count -= n;
    p->pcm_consumed += (uint64_t)n;
    return n;
}

static void audio_fill(void *user, int16_t *out, int frames)
{
    player *p = (player *)user;
    int n = 0;

    plat_mutex_lock(p->lock);
    if (p->audio_started) {
        double speed = tempo_speed(p->speed), ratio = p->ds_on ? p->ds_ratio : 1.0;
        int k;

        if (speed != 1.0 || p->tempo.on) {
            n = tempo_read(&p->tempo, &p->log, out, frames, speed, ratio, p->eof, ring_read, p);
            if (n > 0) {                          /* stretch goes on from this sound */
                p->rs_prev[0] = out[n * 2 - 2];
                p->rs_prev[1] = out[n * 2 - 1];
            }
            p->rs_frac = 0;
        }
        if (n < frames && !p->tempo.on) {
            k = p->ds_on ? stretch(p, out + n * 2, frames - n) : ring_read(p, out + n * 2, frames - n);
            soundlog_add(&p->log, k, ratio, 1.0);
            n += k;
        }
        soundlog_add(&p->log, frames - n, 0, speed);
    }
    if (p->audio_started && n < frames && !p->eof)
        p->underruns++;
    plat_cond_broadcast(p->cond);
    plat_mutex_unlock(p->lock);
    memset(out + n * 2, 0, (size_t)(frames - n) * 4);
    volume_apply(out, frames);
    sfx_mix(out, frames);         /* the menus' sound effects over the title's sound */
}

/* ---- main thread ---- */

static int open_video(player *p)
{
    plat_video_config cfg;

    memset(&cfg, 0, sizeof(cfg));
    cfg.width = p->sps.width;
    cfg.height = p->sps.height;
    cfg.interlaced = p->field_coded;
    cfg.sps = p->sps_nal;
    cfg.sps_size = p->sps_size;
    cfg.pps = p->pps_nal;
    cfg.pps_size = p->pps_size;
    if ((p->video = plat_video_open(&cfg)) == NULL) {
        plat_log("this platform cannot decode the video (%s); playing audio only\n",
                p->field_coded ? "field pictures" : "decoder error");
        p->video_disabled = 1;
        return -1;
    }
    p->present.video_w = p->sps.width;
    p->present.video_h = p->sps.height;
    p->present.deinterlace = p->field_coded;
    plat_log("video: %dx%d, sample aspect %d:%d, %s\n", p->sps.width, p->sps.height, p->sps.sar_w, p->sps.sar_h,
           p->field_coded ? "field pictures (deinterlaced)" : "frame pictures");
    return 0;
}

static void keep_frame(player *p, plat_frame *f, uint64_t pts)
{
    int i;

    if (pts == PLAT_PTS_HIDDEN || pts < p->min_pts || past_title(p, pts)) {
        plat_frame_release(f);
        return;
    }
    if (p->frame_count == MAX_DECODED) {
        plat_frame_release(p->frames[0].frame);
        memmove(&p->frames[0], &p->frames[1], (MAX_DECODED - 1) * sizeof(p->frames[0]));
        p->frame_count--;
    }
    for (i = p->frame_count; i > 0 && p->frames[i - 1].pts > pts; i--)
        p->frames[i] = p->frames[i - 1];
    p->frames[i].frame = f;
    p->frames[i].pts = pts;
    p->frame_count++;
}

static void decode_ahead(player *p)
{
    plat_frame *g;
    uint64_t gpts;

    /* pictures a decoding thread finished since the last frame */
    while (plat_video_frame(p->video, &g, &gpts))
        keep_frame(p, g, gpts);
    while (p->frame_count + plat_video_pending(p->video) < FRAMES_AHEAD) {
        vq_entry e;
        plat_frame *f;
        uint64_t pts;

        plat_mutex_lock(p->lock);
        /* Every access unit decoded at the end of the stream: the pictures the decoder holds
           for reordering come out. Kill Bill Vol. 2's set-up transition ends on four pictures
           of its background after a white flash, and the flash stayed on screen. */
        if (p->vq_count == 0 && p->eof && !p->video_drained) {
            p->video_drained = 1;
            plat_mutex_unlock(p->lock);
            plat_video_drain(p->video);
            while (plat_video_frame(p->video, &f, &pts))
                keep_frame(p, f, pts);
            return;
        }
        if (p->vq_count == 0 || p->vq[p->vq_first].state == AU_PENDING) {
            if (p->frame_count < 2) {
                if (p->vq_count == 0)
                    p->wait_empty++;
                else
                    p->wait_pending++;
            }
            plat_mutex_unlock(p->lock);
            return;
        }
        e = p->vq[p->vq_first];
        plat_mutex_unlock(p->lock);

        if (e.state == AU_READY || e.ref) {
            uint64_t t = plat_time_us();
            plat_video_submit(p->video, p->vq_data + e.off, e.size, e.state == AU_READY ? e.pts : PLAT_PTS_HIDDEN,
                              e.field ? PLAT_AU_FIELD : 0);
            t = plat_time_us() - t;
            if (t > p->tm.worst_decode_us)
                p->tm.worst_decode_us = (uint32_t)t;
        }

        plat_mutex_lock(p->lock);
        p->vq_first = (p->vq_first + 1) % VQ_MAX;
        p->vq_count--;
        plat_cond_broadcast(p->cond);
        plat_mutex_unlock(p->lock);

        while (plat_video_frame(p->video, &f, &pts))
            keep_frame(p, f, pts);
    }
}

/* Without a decoder, video access units are dropped so the reader never blocks on them. */
static void drain_video(player *p)
{
    plat_mutex_lock(p->lock);
    while (p->vq_count > 0 && p->vq[p->vq_first].state != AU_PENDING) {
        p->vq_first = (p->vq_first + 1) % VQ_MAX;
        p->vq_count--;
    }
    plat_cond_broadcast(p->cond);
    plat_mutex_unlock(p->lock);
}

/* Screen sync: whether the screen paces this play, and how. The disc's pictures are timed on a
   grid of fps / 2 steps (59.94 a second for NTSC, so 24 and 30 frames a second both fit); the
   grid step nearest a refresh plays each refresh, the movie and its sound speeded up or slowed
   to match. More than 1% from the disc's own speed, the sound paces it as before. */
static int display_sync_choice(const player *p, double *tick, double *speed)
{
    uint64_t vc;
    double per, fps, hz, grid;
    long k;

    if (!settings_get()->sync_display || !plat_display_clock(&vc, &per) || per <= 0)
        return 0;
    fps = p->sps.num_units_in_tick ? (double)p->sps.time_scale / (2.0 * p->sps.num_units_in_tick) : 30000.0 / 1001.0;
    if (fps < 10 || fps > 120)
        fps = 30000.0 / 1001.0;
    hz = 1e6 / per;
    k = lround(2.0 * hz / fps);
    if (k < 1)
        return 0;
    grid = fps * (double)k / 2.0;
    *tick = 90000.0 / grid;
    *speed = hz / grid;
    plat_log("sync: screen %.3f Hz, movie steps %.3f a second: %s\n", hz, grid,
             fabs(*speed - 1.0) <= 0.01 ? "the screen paces it" : "too far apart, the sound paces it");
    return fabs(*speed - 1.0) <= 0.01;
}

/* The clock with screen sync: refreshes since the play started, ds_tick each; video pictures
   then change on a steady cadence. The sound is stretched to the same speed, and its position
   (what has been heard) pulls the stretch slowly (0.3% at most) so it stays with the pictures. */
static int display_clock(player *p, uint64_t *now)
{
    uint64_t played, vc;
    double per, content, raw, est, err, adj, speed;

    if (!p->audio_started || !plat_display_clock(&vc, &per))
        return 0;
    played = plat_audio_played();
    played = played > p->audio_base_played ? played - p->audio_base_played : 0;
    plat_mutex_lock(p->lock);
    content = soundlog_at(&p->log, played, &speed);
    plat_mutex_unlock(p->lock);
    raw = (double)p->pcm_first_pts + content * 90000.0 / AUDIO_RATE;
    if (!p->ds_base_set && played < AUDIO_RATE / 4) {
        /* the sound is starting (an output takes 50 to 150 ms, and its count moves in steps
           meanwhile): the pictures follow it for a quarter second played, then the refreshes
           count from there, or the pictures would run that far ahead */
        *now = p->clk_last = (uint64_t)raw;
        return 1;
    }
    if (!p->ds_base_set) {
        /* the pictures due half a refresh after the refresh that shows them: far from either */
        double base = raw;
        if (p->frame_count > 0) {
            double step = p->ds_tick * speed, ph = fmod((double)p->frames[0].pts - raw, step);
            if (ph < 0)
                ph += step;
            base = raw + ph - step / 2;
        }
        p->ds_base_pts = base;
        p->ds_base_v = p->ds_last_v = vc;
        p->ds_err = 0;
        p->ds_base_set = 1;
        p->clk_speed = speed;
    }
    est = p->ds_base_pts + (double)(vc - p->ds_base_v) * p->ds_tick * p->clk_speed;
    if (speed != p->clk_speed) {             /* the sound heard has changed speed: so do the pictures */
        p->ds_base_pts = est;
        p->ds_base_v = vc;
        p->clk_speed = speed;
    }
    if (vc != p->ds_last_v) {
        /* once a refresh: the speed from the measured period, and the pull */
        p->ds_last_v = vc;
        err = raw - est;
        if (fabs(err) > 9000) {
            plat_log("sync: sound %.0f ms from the pictures, starting again from the sound\n", err / 90.0);
            p->ds_base_pts = est = raw;
            p->ds_base_v = vc;
            err = 0;
            p->ds_err = 0;
        }
        p->ds_err += (err - p->ds_err) * 0.05;
        p->ds_speed = p->ds_tick / 90000.0 / (per / 1e6);
        adj = -p->ds_err / 90000.0 * 0.25;
        adj = adj > 0.003 ? 0.003 : adj < -0.003 ? -0.003 : adj;
        plat_mutex_lock(p->lock);
        p->ds_ratio = p->ds_speed * (1.0 + adj);
        plat_mutex_unlock(p->lock);
    }
    if (est < (double)p->clk_last)
        est = (double)p->clk_last;
    p->clk_last = (uint64_t)est;
    *now = p->clk_last;
    return 1;
}

/* What us microseconds are on the movie's time (90 kHz) at the speed heard. */
static uint64_t movie_ticks(const player *p, uint64_t us)
{
    return p->clk_speed == 1.0 ? us * 9 / 100 : (uint64_t)((double)us * 0.09 * p->clk_speed);
}

/* The playback clock in 90 kHz. Audio drives it; without audio, wall time does. */
static int clock_now(player *p, uint64_t *now)
{
    uint64_t played, raw, est, t;
    double speed;
    int drained;

    if (p->has_audio && p->ds_on)
        return display_clock(p, now);
    if (p->has_audio) {
        if (!p->audio_started)
            return 0;
        played = plat_audio_played();
        played = played > p->audio_base_played ? played - p->audio_base_played : 0;
        plat_mutex_lock(p->lock);
        raw = p->pcm_first_pts + (uint64_t)(soundlog_at(&p->log, played, &speed) * 90000 / AUDIO_RATE);
        drained = p->eof && p->pcm_count == 0 && !tempo_left(&p->tempo);
        plat_mutex_unlock(p->lock);
        /* The platform reports played audio in buffer-sized steps (about 21 ms on the Vita).
           The clock runs on the system timer and is steered toward each step by a sixteenth
           of the difference, so frames come due at an even pace: restarting it at every step
           moved it by up to a step, and 24 frames a second came out at an uneven 2 or 3
           vblanks each. A difference over 100 ms (a start, a pause) restarts it, and it runs
           at most 2 CLOCK_LEAD ahead of the sound, should the sound stop. */
        t = plat_time_us();
        if (speed != p->clk_speed) {         /* the sound heard has changed speed: so do the pictures */
            p->clk_base += movie_ticks(p, t - p->clk_us);
            p->clk_us = t;
            p->clk_speed = speed;
        }
        if (!p->clk_raw || raw != p->clk_raw) {
            int64_t err = p->clk_raw ? (int64_t)raw - (int64_t)(p->clk_base + movie_ticks(p, t - p->clk_us)) : 0;
            if (!p->clk_raw || err > 9000 || err < -9000)
                p->clk_base = raw;
            else
                p->clk_base = (uint64_t)((int64_t)(p->clk_base + movie_ticks(p, t - p->clk_us)) + err / 16);
            p->clk_us = t;
            p->clk_raw = raw;
        }
        est = p->clk_base + movie_ticks(p, t - p->clk_us);
        if (est > raw + 2 * CLOCK_LEAD)
            est = raw + 2 * CLOCK_LEAD;
        /* Once the title's audio has all played, the system timer runs the clock on: the last
           video frames can end after the sound (Akira's logo by half a frame), and a clock held
           at the end of the sound would never show them or reach the end of the title. */
        if (!drained) {
            p->drain_us = 0;
        } else if (!p->drain_us) {
            p->drain_us = t;
            p->drain_pts = p->clk_last > est ? p->clk_last : est;
        } else {
            est = p->drain_pts + movie_ticks(p, t - p->drain_us);
        }
        if (est < p->clk_last)
            est = p->clk_last;
        p->clk_last = est;
        *now = est;
        return 1;
    }
    if (!p->wall_base_us)
        return 0;
    t = plat_time_us();
    if (tempo_speed(p->speed) != p->clk_speed) {
        p->wall_base_pts += movie_ticks(p, t - p->wall_base_us);
        p->wall_base_us = t;
        p->clk_speed = tempo_speed(p->speed);
    }
    *now = p->wall_base_pts + movie_ticks(p, t - p->wall_base_us);
    return 1;
}

static void maybe_start(player *p)
{
    int ready;

    if ((p->frame_count == 0 && !p->video_disabled) || (p->has_audio ? p->audio_started : p->wall_base_us != 0))
        return;
    if (!p->has_audio) {
        p->wall_base_us = plat_time_us();
        p->wall_base_pts = p->frames[0].pts;
        p->clk_speed = tempo_speed(p->speed);
        return;
    }
    plat_mutex_lock(p->lock);
    ready = p->have_audio_pts && (p->pcm_count >= START_AUDIO || p->eof);
    if (ready) {
        double tick = 0, speed = 1;
        p->ds_on = display_sync_choice(p, &tick, &speed);
        p->ds_tick = tick;
        p->ds_speed = p->ds_ratio = speed;
        p->ds_base_set = 0;
        p->rs_frac = 0;
        p->rs_prev[0] = p->rs_prev[1] = 0;
        /* The clock starts here, as the played count does below. The record starts before the
           reset, whose first buffers can be filled inside it. */
        soundlog_reset(&p->log);
        p->clk_speed = tempo_speed(p->speed);
        p->audio_started = 1;
    }
    plat_mutex_unlock(p->lock);
    if (ready && !p->audio_open) {
        plat_audio_reset();
        p->audio_base_played = plat_audio_played();
        p->audio_open = 1;
    }
}

/* Stops the reader, drops everything queued, and restarts reading at the seek point at or
   before target (90 kHz) with the given audio track. */
static void stop_reader(player *p)
{
    if (p->reader) {
        plat_mutex_lock(p->lock);
        p->stop = 1;
        plat_cond_broadcast(p->cond);
        plat_mutex_unlock(p->lock);
        plat_thread_join(p->reader);
        p->reader = NULL;
    }
}

static void restart_reader(player *p, uint64_t target, int audio, int sub)
{
    umdv_ep ep;
    uint32_t index;

    p->events_done = (int64_t)target - 1;    /* a mark right at the target still counts */

    stop_reader(p);
    for (int i = 0; i < p->frame_count; i++)
        plat_frame_release(p->frames[i].frame);
    p->frame_count = 0;
    if (p->video)
        plat_video_flush(p->video);
    p->video_drained = 0;

    plat_mutex_lock(p->lock);
    p->stop = 0;
    p->eof = 0;
    p->vq_first = p->vq_count = 0;
    p->vq_write = 0;
    p->pcm_read = p->pcm_count = 0;
    p->pcm_consumed = 0;
    p->have_audio_pts = 0;
    for (int i = 0; i < DEMUX_AUDIO_TRACKS; i++)
        p->aq[i].first = p->aq[i].count = 0;
    p->audio_started = 0;
    p->ds_on = 0;
    tempo_reset(&p->tempo);
    soundlog_reset(&p->log);
    p->min_pts = target;
    while (p->sub_count > 0)
        drop_sub(p);
    p->sub_first = 0;
    plat_mutex_unlock(p->lock);
    p->sub_sub = sub;
    p->seeking = 1;

    p->audio_open = 0;               /* re-measure the audio clock base at the next start */
    p->clk_raw = p->clk_last = 0;
    p->drain_us = 0;
    p->wall_base_us = 0;
    p->audio_sub = p->want_audio = audio;
    p->resync = 0;
    p->at3p_channels = 0;            /* fresh decoder state: the old overlap is from elsewhere */
    h264_parser_init(&p->h264);      /* the seek point starts with an SPS */
    if (p->have_sps)
        vtiming_reset(&p->vt, &p->sps);

    index = p->clip.ep_count ? umdv_clip_find(&p->clip, (uint32_t)target) : 0;
    ep.sector = 0;
    if (p->clip.ep_count)
        umdv_clip_ep(&p->clip, index, &ep);
    demux_free(p->dmx);
    demux_init(p->dmx, read_mps, p);
    /* Every audio and subtitle track, so switching never has to read the clip again. */
    {
        uint32_t amask = 0, smask = 0;
        for (int i = 0; i < p->clip.stream_count; i++) {
            const umdv_stream *st = &p->clip.streams[i];
            if (st->kind == UMDV_STREAM_AUDIO && st->sub_id < DEMUX_AUDIO_TRACKS && p->has_audio)
                amask |= 1u << st->sub_id;
            if (st->kind == UMDV_STREAM_SUBTITLE && st->sub_id >= DEMUX_SUB_FIRST)
                smask |= 1u << (st->sub_id - DEMUX_SUB_FIRST);
        }
        if (demux_select_mask(p->dmx, amask, smask) < 0)
            plat_log("not enough memory for all subtitle tracks\n");
    }
    p->entry_pts = p->clip.ep_count ? ep.pts : 0;
    demux_seek(p->dmx, ep.sector);
    p->reader = plat_thread_start(reader_main, p, "reader");
}

/* The current position: the seek target until a frame from after the seek is on screen. */
static void toast(player *p, icon_id icon, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static int has_stream(const player *p, int kind, int sub_id);
static int load_item(player *p, int item);
static int alloc_audio_queues(player *p);
static int count_long_titles(const player *p);

static uint64_t now_or_shown(player *p)
{
    uint64_t now;
    if (p->seeking)
        return p->min_pts;
    now = p->clk_last ? p->clk_last : (p->shown_pts ? p->shown_pts : p->title->start_pts);
    /* A one-chapter play holds its picture in its chapter: the clock runs on, and Temptation
       reopened its still page at every chapter mark it passed. */
    if (p->held && now >= p->title->end_pts)
        now = p->title->end_pts - 1;
    return now;
}

static void seek_to(player *p, int64_t target, const char *why)
{
    int64_t first = p->title->start_pts, last = (int64_t)p->title->end_pts - 90000, done = p->events_done;

    if (target < first)
        target = first;
    if (target > last)
        target = last;
    plat_log("%s: seek to %.1f s\n", why, (double)(target - first) / 90000.0);
    restart_reader(p, (uint64_t)target, p->audio_sub, p->sub_sub);
    /* A skip forward still reports the marks it passed, one a frame, as playing through would:
       The Island enables its main menu at a mark 8.9 s into the menu video, and a skip over
       it left the menu without input. */
    if ((int64_t)target - 1 > done)
        p->events_done = done;
}

static void seek_chapter(player *p, int step)
{
    const umdv_chapter *ch = &p->playlist.chapters[p->title->first_chapter];
    uint64_t now = now_or_shown(p);
    int n = p->title->chapter_count, cur = 0;

    for (int i = 0; i < n; i++)
        if (ch[i].pts <= now)
            cur = i;
    if (step < 0 && now - ch[cur].pts > CHAPTER_BACK)
        step = 0;                    /* "previous" first goes back to the start of this chapter */
    cur += step;
    if (cur < 0)
        cur = 0;
    if (cur >= n) {
        toast(p, ICON_NEXT_CHAPTER, "Last chapter");
        return;
    }
    seek_to(p, ch[cur].pts, "chapter");
    toast(p, step < 0 ? ICON_PREV_CHAPTER : ICON_NEXT_CHAPTER, "Chapter %d of %d", cur + 1, n);
    p->bar_until = p->toast_until;
}

static void toast(player *p, icon_id icon, const char *fmt, ...)
{
    va_list ap;
    char text[sizeof(p->toast)];

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (strcmp(text, p->toast) != 0 || icon != p->toast_icon || plat_time_us() >= p->toast_until)
        plat_log("%s\n", text);
    p->toast_icon = icon;
    memcpy(p->toast, text, sizeof(text));
    p->toast_until = plat_time_us() + TOAST_US;
}

/* The streams of one kind in the clip, as indexes into clip.streams. */
static int list_streams(const player *p, int kind, int *out)
{
    int n = 0;
    for (int i = 0; i < p->clip.stream_count && n < UMDV_MAX_STREAMS; i++)
        if (p->clip.streams[i].kind == kind)
            out[n++] = i;
    return n;
}

/* "English", or "French 2" when a language has more than one track. */
static const char *stream_name(const player *p, int kind, int sub_id, char *buf, size_t size)
{
    int list[UMDV_MAX_STREAMS], n = list_streams(p, kind, list), nth = 0, total = 0;
    const umdv_stream *found = NULL;

    if (sub_id == DEMUX_NONE)
        return "Off";
    for (int i = 0; i < n; i++)
        if (p->clip.streams[list[i]].sub_id == sub_id)
            found = &p->clip.streams[list[i]];
    if (!found)
        return "?";
    for (int i = 0; i < n; i++) {
        const umdv_stream *st = &p->clip.streams[list[i]];
        if (st->lang[0] != found->lang[0] || st->lang[1] != found->lang[1])
            continue;
        if (st == found)
            nth = total;
        total++;
    }
    if (total > 1)
        snprintf(buf, size, "%s %d", lang_name(found->lang), nth + 1);
    else
        snprintf(buf, size, "%s", lang_name(found->lang));
    return buf;
}

/* Moves dir steps through the audio tracks (wrapping) and restarts reading with it. */
static void cycle_audio(player *p, int dir)
{
    int list[UMDV_MAX_STREAMS], n = list_streams(p, UMDV_STREAM_AUDIO, list), cur = 0;
    char name[32];

    if (n < 2) {
        toast(p, ICON_AUDIO, "Only one audio track");
        return;
    }
    for (int i = 0; i < n; i++)
        if (p->clip.streams[list[i]].sub_id == p->want_audio)
            cur = i;
    cur = (cur + dir + n) % n;
    plat_mutex_lock(p->lock);
    p->want_audio = p->clip.streams[list[cur]].sub_id;   /* the reader switches without stopping */
    plat_cond_broadcast(p->cond);
    plat_mutex_unlock(p->lock);
    toast(p, ICON_AUDIO, "%s", stream_name(p, UMDV_STREAM_AUDIO, p->want_audio, name, sizeof(name)));
}

/* Moves through off and the subtitle tracks (wrapping) and restarts reading with it. */
static void cycle_subtitles(player *p, int dir)
{
    int list[UMDV_MAX_STREAMS], n = list_streams(p, UMDV_STREAM_SUBTITLE, list), cur = 0;
    char name[32];

    if (n == 0) {
        toast(p, ICON_SUBTITLES, "No subtitles");
        return;
    }
    for (int i = 0; i < n; i++)
        if (p->clip.streams[list[i]].sub_id == p->sub_sub)
            cur = i + 1;
    cur = (cur + dir + n + 1) % (n + 1);    /* position 0 is off */
    p->sub_sub = cur ? p->clip.streams[list[cur - 1]].sub_id : DEMUX_NONE;   /* every track is queued */
    p->dirty = 1;
    toast(p, ICON_SUBTITLES, "%s", stream_name(p, UMDV_STREAM_SUBTITLE, p->sub_sub, name, sizeof(name)));
}

static void cycle_screen(player *p, int dir)
{
    p->mode = (screen_mode)(((int)p->mode + dir + SCREEN_MODES) % SCREEN_MODES);
    p->dirty = 1;
    toast(p, ICON_SCREEN, "%s", screen_mode_name(p->mode));
}

static int current_chapter(player *p)
{
    const umdv_chapter *ch = &p->playlist.chapters[p->title->first_chapter];
    uint64_t now = now_or_shown(p);
    int cur = 0;

    for (int i = 0; i < p->title->chapter_count; i++)
        if (ch[i].pts <= now)
            cur = i;
    return cur;
}

static void format_time(char *buf, size_t size, uint64_t ticks)
{
    unsigned s = (unsigned)(ticks / 90000);
    snprintf(buf, size, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
}

/* Picks the subtitle unit active at now and decodes it if it changed. Returns 1 if the overlay
   changed, so the frame has to be presented again. */
static int update_subtitle(player *p, uint64_t now)
{
    const sub_unit *active = NULL;
    uint32_t seq = 0;
    int changed;

    plat_mutex_lock(p->lock);
    /* Expired units go, except the newest, which may still be on screen. */
    while (p->sub_count > 0 && p->subs[p->sub_first].pts + p->subs[p->sub_first].duration < now)
        drop_sub(p);
    for (uint32_t k = 0; k < p->sub_count; k++) {
        const sub_unit *s = &p->subs[(p->sub_first + k) % SUBQ];
        if (s->track == p->sub_sub && s->pts <= now && now < s->pts + s->duration)
            active = s;
    }
    if (p->sub_sub != DEMUX_NONE && active)
        seq = active->seq;
    changed = seq != p->sub_shown_seq;
    if (changed && seq) {
        int w, h;
        if (png_info(active->png, active->size, &w, &h) == 0 && w <= VIDEO_W && h <= VIDEO_H &&
            png_decode(active->png, active->size, p->sub_rgba, w * 4, p->sub_work, (uint32_t)(VIDEO_W * 8 + 1) * VIDEO_H) == 0) {
            p->present.overlay_rgba = p->sub_rgba;
            p->present.overlay_w = w;
            p->present.overlay_h = h;
            p->present.overlay_stride = w * 4;
            p->present.overlay_id = seq;
            p->sub_x = active->x;
            p->sub_y = active->y;
        } else {
            seq = 0;
        }
    }
    plat_mutex_unlock(p->lock);
    if (changed && !seq) {
        p->present.overlay_rgba = NULL;
        p->present.overlay_id = 0;
    }
    p->sub_shown_seq = seq;
    return changed;
}

static void set_row(osd_row *r, icon_id icon, const char *label, const char *value)
{
    r->icon = icon;
    snprintf(r->label, sizeof(r->label), "%s", label);
    snprintf(r->value, sizeof(r->value), "%s", value);
}

/* Builds what the OSD should show now. */
static void build_osd(player *p, osd_view *v)
{
    uint64_t now = p->scrubbing ? (uint64_t)p->scrub_target : now_or_shown(p), len = p->title->end_pts - p->title->start_pts;

    /* While choosing a chapter, the time bar shows where it starts. */
    if (p->menu_open && !p->menu_picture && p->menu_row == ROW_CHAPTER && p->menu_chapter != current_chapter(p))
        now = p->playlist.chapters[p->title->first_chapter + p->menu_chapter].pts;
    char a[24], b[24];

    memset(v, 0, sizeof(*v));
    v->toast_icon = ICON_NONE;
    if (p->toast[0] && plat_time_us() < p->toast_until) {
        snprintf(v->toast, sizeof(v->toast), "%s", p->toast);
        v->toast_icon = p->toast_icon;
    }
    v->menu_open = p->menu_open;
    if (p->menu_open && p->menu_picture) {
        v->row_count = PIC_ROWS;
        v->menu_row = p->menu_pic_row;
        snprintf(v->close_hint, sizeof(v->close_hint), "Back");
        set_row(&v->rows[PIC_SCREEN], ICON_SCREEN, "Screen", screen_mode_name(p->mode));
        set_row(&v->rows[PIC_SCANLINES], ICON_SCREEN, "Scanlines", settings_get()->scanlines ? "On" : "Off");
        set_row(&v->rows[PIC_SYNC], ICON_PLAY, "Screen sync",
                !settings_get()->sync_display ? "Audio" : p->ds_on ? "Display" : "Display (off)");
    } else if (p->menu_open) {
        v->row_count = MENU_ROWS;
        snprintf(v->cross_hint, sizeof(v->cross_hint), p->menu_row == ROW_PICTURE ? "Open" : "Go to chapter");
        v->menu_row = p->menu_row;
        set_row(&v->rows[ROW_AUDIO], ICON_AUDIO, "Audio",
                p->has_audio ? stream_name(p, UMDV_STREAM_AUDIO, p->want_audio, a, sizeof(a)) : "None");
        set_row(&v->rows[ROW_VOLUME], ICON_AUDIO, "Volume boost", volume_boost_name(settings_get()->volume_boost));
        set_row(&v->rows[ROW_SUBTITLES], ICON_SUBTITLES, "Subtitles",
                stream_name(p, UMDV_STREAM_SUBTITLE, p->sub_sub, a, sizeof(a)));
        set_row(&v->rows[ROW_SPEED], ICON_FORWARD, "Speed", tempo_name(p->speed));
        set_row(&v->rows[ROW_PICTURE], ICON_SCREEN, "Picture", screen_mode_name(p->mode));
        v->rows[ROW_PICTURE].opens = 1;
        set_row(&v->rows[ROW_CHAPTER], ICON_CHAPTERS, "Chapter", "");
        {
            uint64_t at = p->playlist.chapters[p->title->first_chapter + p->menu_chapter].pts;
            format_time(b, sizeof(b), at > p->title->start_pts ? at - p->title->start_pts : 0);
            snprintf(v->rows[ROW_CHAPTER].value, sizeof(v->rows[0].value), "%d  %s", p->menu_chapter + 1, b);
        }
    }
    if (p->menu_open) {
        static const char *days[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        static const char *months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        static const int offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
        plat_status st;
        int y, wd, m;

        plat_get_status(&st);
        m = st.month >= 1 && st.month <= 12 ? st.month : 1;
        y = st.year - (m < 3);
        wd = (y + y / 4 - y / 100 + y / 400 + offsets[m - 1] + st.day) % 7;   /* Sakamoto's method */
        snprintf(v->clock, sizeof(v->clock), "%s %d %s  %02d:%02d", days[wd], st.day, months[m - 1], st.hour, st.minute);
        v->battery = st.battery;
        v->charging = st.charging;
        v->show_status = 1;
    }
    v->show_bar = p->menu_open || plat_time_us() < p->bar_until;
    v->show_options = plat_touch_ui() && !p->menu_open && !p->touch_off && !p->intro && plat_time_us() < p->bar_until;
    if (p->menu_open) {
        snprintf(v->header, sizeof(v->header), "%s", p->menu_picture ? "PICTURE" : "SETTINGS");   /* as in the library; the time bar names the disc */
    }
    if (v->show_bar) {
        v->paused = p->paused;
        /* The disc's name, not the playlist entry's ("Trailer01", "Feature"). */
        canvas_text_fit(v->title, sizeof(v->title), p->disc_title[0] ? p->disc_title : p->title->name, 2,
                        p->speed == TEMPO_NORMAL ? 520 : 400);
        format_time(a, sizeof(a), now > p->title->start_pts ? now - p->title->start_pts : 0);
        format_time(b, sizeof(b), len);
        snprintf(v->time_text, sizeof(v->time_text), "%s%s%.16s / %.16s", p->speed == TEMPO_NORMAL ? "" : tempo_name(p->speed),
                 p->speed == TEMPO_NORMAL ? "" : "  ", a, b);
        v->progress = len ? (float)(now - p->title->start_pts) / (float)len : 0;
    }
}

/* Redraws the UI layer when the OSD changed. Returns 1 if it changed. */
static int update_osd(player *p)
{
    osd_view v;

    if (p->layer) {           /* the disc menus draw instead */
        int changed = p->present.ui_id != (p->layer_id | 0x40000000u) || p->present.ui_sprites != p->layer_sprites ||
                      p->present.ui_rgba != (p->layer_sprites ? NULL : p->layer);
        p->present.ui_rgba = p->layer_sprites ? NULL : p->layer;   /* the sprites draw the menus */
        p->present.ui_w = p->layer_w;
        p->present.ui_h = p->layer_h;
        p->present.ui_stride = p->layer_stride;
        p->present.ui_id = p->layer_id | 0x40000000u;
        p->present.ui_sprites = p->layer_sprites;
        p->present.ui_sprite_count = p->layer_sprite_count;
        p->present.ui_prev_id = 0;
        p->present.ui_rows_from = p->present.ui_rows_to = 0;
        return changed;
    }

    if (p->ui.h != ui_height()) {     /* the window changed shape */
        p->ui.h = ui_height();
        p->osd_valid = 0;
        p->osd_shown_id = 0;
    }
    build_osd(p, &v);
    {
        int from, to, vis = osd_visible(&v);
        const uint8_t *want = vis ? p->ui.rgba : NULL;

        if (osd_redraw(&v, p->osd_valid ? &p->osd_drawn : NULL, &p->ui, &from, &to)) {
            p->osd_id = 0x08000000u | ((p->osd_id + 1) & 0x07FFFFFFu);   /* apart from the menu layer's ids */
            if (p->osd_dirty_to <= p->osd_dirty_from) {
                p->osd_dirty_from = from;
                p->osd_dirty_to = to;
            } else {
                p->osd_dirty_from = from < p->osd_dirty_from ? from : p->osd_dirty_from;
                p->osd_dirty_to = to > p->osd_dirty_to ? to : p->osd_dirty_to;
            }
        } else if (p->present.ui_rgba == want && !p->present.ui_sprites && (!vis || p->present.ui_id == p->osd_id)) {
            return 0;
        }
        p->osd_drawn = v;
        p->osd_valid = 1;
        p->present.ui_sprites = NULL;
        p->present.ui_rgba = want;
        if (vis) {
            p->present.ui_w = p->ui.w;
            p->present.ui_h = p->ui.h;
            p->present.ui_stride = p->ui.stride;
            p->present.ui_prev_id = p->osd_shown_id;
            p->present.ui_rows_from = p->osd_shown_id ? p->osd_dirty_from : 0;
            p->present.ui_rows_to = p->osd_shown_id ? p->osd_dirty_to : 0;
            p->present.ui_id = p->osd_shown_id = p->osd_id;
            p->osd_dirty_from = p->osd_dirty_to = 0;
        }
        return 1;
    }
}

/* Looks for black borders in the shown frame and grows the known picture area. */
static void detect_borders(player *p)
{
    const uint8_t *pixels;
    int stride;
    crop_rect r;

    if (!p->shown || plat_time_us() - p->last_detect_us < DETECT_US)
        return;
    p->last_detect_us = plat_time_us();
    if (plat_frame_lock(p->shown, &pixels, &stride) < 0)
        return;
    if (crop_detect(pixels, p->present.video_w, p->present.video_h, stride, &r) == 0) {
        if (!p->have_active) {
            p->active = r;
            p->have_active = 1;
            p->dirty |= p->mode == SCREEN_ZOOM;
        } else {
            int x0 = r.x < p->active.x ? r.x : p->active.x, y0 = r.y < p->active.y ? r.y : p->active.y;
            int x1 = r.x + r.w > p->active.x + p->active.w ? r.x + r.w : p->active.x + p->active.w;
            int y1 = r.y + r.h > p->active.y + p->active.h ? r.y + r.h : p->active.y + p->active.h;
            if (x0 != p->active.x || y0 != p->active.y || x1 - x0 != p->active.w || y1 - y0 != p->active.h) {
                p->active = (crop_rect){x0, y0, x1 - x0, y1 - y0};
                p->dirty |= p->mode == SCREEN_ZOOM;
                plat_log("picture area %dx%d at %d,%d\n", p->active.w, p->active.h, p->active.x, p->active.y);
            }
        }
    }
    plat_frame_unlock(p->shown);
}

static plat_rect scaled(plat_rect r, float k)
{
    return (plat_rect){0.5f + (r.x - 0.5f) * k, 0.5f + (r.y - 0.5f) * k, r.w * k, r.h * k};
}

static void present(player *p)
{
    screen_geom g;
    plat_rect area;
    int sw, sh, menus = p->layer || p->menu_short;

    if (!p->shown || p->hold)
        return;
    plat_screen_size(&sw, &sh);
    plat_video_area(&area);
    /* Disc menus are drawn for the whole 16:9 frame: while they show, and for the short titles
       of a disc's menus (logos, warnings, menu videos), the picture is Fit, so it never
       switches mode as menus come and go. */
    screen_layout(menus ? SCREEN_FIT : p->mode, p->present.video_w, p->present.video_h, p->sps.sar_w, p->sps.sar_h,
                  p->have_active ? &p->active : NULL, (float)sw / (float)sh, menus ? NULL : &area, &g);
    p->present.src_x = g.src_x;
    p->present.src_y = g.src_y;
    p->present.src_w = g.src_w;
    p->present.src_h = g.src_h;
    p->present.dst = g.dst;
    if (p->window_on)
        p->present.dst = (plat_rect){p->window[0], p->window[1], p->window[2], p->window[3]};
    /* Menus and intros keep their place over the video, so both grow about the middle until the
       video meets the window's edge. */
    p->menu_scale = 1;
    if (menus && !p->window_on && !p->menu_wide) {
        float kx = area.w / g.dst.w, ky = area.h / g.dst.h, k = kx < ky ? kx : ky;
        p->menu_scale = k > 1.001f ? k : 1;
    }
    p->present.dst = scaled(p->present.dst, p->menu_scale);
    p->present.ui_scale = p->layer ? p->menu_scale : 1;
    if (p->present.overlay_rgba)
        p->present.overlay_dst = scaled(screen_map(&g, p->sub_x, p->sub_y, p->present.overlay_w, p->present.overlay_h), p->menu_scale);
    p->present.scanlines = settings_get()->scanlines;
    plat_present(p->shown, &p->present);
    p->dirty = 0;
}

#define PROBES 6

/* Before the first frame: decodes one picture at PROBES seek points across the title and
   combines their detected picture areas, so Zoom has its final geometry from the start
   instead of growing it during playback. Uses its own demuxer and leaves the decoder flushed.
   Every seek point starts with an I picture, so the decoder is not reset between probes (on the
   Vita a reset recreates the decoder, which made 8 probes take 1.2 s); a picture left over from
   the previous probe is still a picture of this title, so it is as good for the area. */
static void probe_borders(player *p)
{
    demux *d = calloc(1, sizeof(demux));
    uint64_t t0 = plat_time_us();
    int found = 0;

    if (!d || !p->clip.ep_count) {
        free(d);
        return;
    }
    demux_init(d, read_mps, p);
    demux_select_mask(d, 0, 0);
    for (int k = 1; k <= PROBES; k++) {
        umdv_ep ep;
        demux_unit u;
        plat_frame *f = NULL, *g;
        uint64_t pts;

        umdv_clip_ep(&p->clip, (uint32_t)((uint64_t)p->clip.ep_count * k / (PROBES + 1)), &ep);
        demux_seek(d, ep.sector);
        for (int n = 0; n < 16 && !f; n++) {
            if (demux_next(d, &u) <= 0)
                break;
            if (u.type != DEMUX_VIDEO)
                continue;
            plat_video_decode(p->video, u.data, u.size, (uint64_t)k * 90000 + (uint64_t)n, p->field_coded ? PLAT_AU_FIELD : 0);
            while (plat_video_frame(p->video, &g, &pts)) {
                if (!f && pts != PLAT_PTS_HIDDEN)
                    f = g;
                else
                    plat_frame_release(g);
            }
        }
        if (f) {
            const uint8_t *pixels;
            int stride;
            crop_rect r;
            if (plat_frame_lock(f, &pixels, &stride) == 0) {
                if (crop_detect(pixels, p->present.video_w, p->present.video_h, stride, &r) == 0) {
                    if (!p->have_active) {
                        p->active = r;
                        p->have_active = 1;
                    } else {
                        int x0 = r.x < p->active.x ? r.x : p->active.x, y0 = r.y < p->active.y ? r.y : p->active.y;
                        int x1 = r.x + r.w > p->active.x + p->active.w ? r.x + r.w : p->active.x + p->active.w;
                        int y1 = r.y + r.h > p->active.y + p->active.h ? r.y + r.h : p->active.y + p->active.h;
                        p->active = (crop_rect){x0, y0, x1 - x0, y1 - y0};
                    }
                    found++;
                }
                plat_frame_unlock(f);
            }
            plat_frame_release(f);
        }
    }
    plat_video_flush(p->video);
    demux_free(d);
    free(d);
    if (p->have_active)
        plat_log("picture area %dx%d at %d,%d from %d of %d probes in %u ms\n", p->active.w, p->active.h, p->active.x,
                 p->active.y, found, PROBES, (unsigned)((plat_time_us() - t0) / 1000));
}

/* Only the movie changes speed: not the intros, the disc's menus and short clips, nor an
   interactive disc, whose script counts on the time its videos take. */
static int speed_allowed(const player *p)
{
    return !p->intro && !p->interactive && !p->menu_short;
}

/* Another speed, from the next sound the callback asks for; the pictures follow once it is
   heard. It is not kept: the next movie starts at 1x. */
static void set_speed(player *p, int speed)
{
    if (!speed_allowed(p))
        speed = TEMPO_NORMAL;
    if (speed < 0 || speed >= TEMPO_SPEEDS || speed == p->speed)
        return;
    plat_mutex_lock(p->lock);
    p->speed = speed;
    plat_mutex_unlock(p->lock);
    plat_log("speed: %s\n", tempo_name(speed));
}

static void open_menu(player *p)
{
    p->menu_open = 1;
    p->menu_picture = 0;
    p->menu_row = ROW_AUDIO;
    p->menu_chapter = current_chapter(p);
}

/* Buttons while the Picture list is open: ○ goes back to the panel, △ closes both. */
static void picture_input(player *p, uint32_t pressed, int dir)
{
    if (pressed & (PLAT_BTN_CIRCLE | PLAT_BTN_TRIANGLE)) {
        p->menu_picture = 0;
        p->menu_open = !(pressed & PLAT_BTN_TRIANGLE);
        return;
    }
    if (pressed & PLAT_BTN_UP)
        p->menu_pic_row = (p->menu_pic_row + PIC_ROWS - 1) % PIC_ROWS;
    if (pressed & PLAT_BTN_DOWN)
        p->menu_pic_row = (p->menu_pic_row + 1) % PIC_ROWS;
    if (!dir)
        return;
    switch (p->menu_pic_row) {
    case PIC_SCREEN: cycle_screen(p, dir); break;
    case PIC_SCANLINES:
        settings_get()->scanlines = !settings_get()->scanlines;   /* for every disc, kept */
        settings_save();
        p->dirty = 1;
        break;
    default:
        settings_get()->sync_display = !settings_get()->sync_display;   /* for every disc, kept */
        settings_save();
        seek_to(p, (int64_t)now_or_shown(p), "sync");     /* the clock starts again the new way */
        break;
    }
    p->toast[0] = 0;        /* the list shows the value already */
}

/* Buttons while the options panel is open. */
static void menu_input(player *p, uint32_t pressed)
{
    int dir = (pressed & PLAT_BTN_RIGHT) ? 1 : (pressed & PLAT_BTN_LEFT) ? -1 : 0;

    if (p->menu_picture) {
        picture_input(p, pressed, dir);
        return;
    }
    if (pressed & (PLAT_BTN_CIRCLE | PLAT_BTN_TRIANGLE)) {
        p->menu_open = 0;
        return;
    }
    if (pressed & PLAT_BTN_UP)
        p->menu_row = (p->menu_row + MENU_ROWS - 1) % MENU_ROWS;
    if (pressed & PLAT_BTN_DOWN)
        p->menu_row = (p->menu_row + 1) % MENU_ROWS;
    if (p->menu_row == ROW_PICTURE && (dir > 0 || (pressed & PLAT_BTN_CROSS))) {
        p->menu_picture = 1;
        p->menu_pic_row = PIC_SCREEN;
        return;
    }
    if (dir) {
        switch (p->menu_row) {
        case ROW_AUDIO: cycle_audio(p, dir); break;
        case ROW_SUBTITLES: cycle_subtitles(p, dir); break;
        case ROW_VOLUME:
            settings_get()->volume_boost = (settings_get()->volume_boost + VOLUME_BOOSTS + dir) % VOLUME_BOOSTS;
            settings_save();                  /* for every disc, kept */
            break;
        case ROW_SPEED: set_speed(p, p->speed + dir); break;   /* stops at the slowest and the fastest */
        case ROW_PICTURE: break;
        default:
            p->menu_chapter = (p->menu_chapter + dir + p->title->chapter_count) % p->title->chapter_count;
            break;
        }
        p->toast[0] = 0;    /* the panel shows the value already */
    }
    if ((pressed & PLAT_BTN_CROSS) && p->menu_row == ROW_CHAPTER) {
        seek_to(p, p->playlist.chapters[p->title->first_chapter + p->menu_chapter].pts, "chapter");
        p->menu_open = 0;
        toast(p, ICON_CHAPTERS, "Chapter %d of %d", p->menu_chapter + 1, p->title->chapter_count);
        p->bar_until = p->toast_until;
    }
}

static int count_long_titles(const player *p)
{
    int n = 0;
    for (int i = 0; i < p->playlist.title_count; i++)
        n += p->playlist.titles[i].end_pts - p->playlist.titles[i].start_pts >= MIN_TITLE;
    return n;
}

/* L and R: the previous or next title of the disc that is at least MIN_TITLE long (episodes,
   extras). The app reopens the player on it. */
static void switch_title(player *p, int dir)
{
    int cur = p->title_index, n = p->playlist.title_count;

    for (int k = 1; k < n; k++) {
        int i = ((cur + dir * k) % n + n) % n;
        const umdv_title *t = &p->playlist.titles[i];
        if (t->end_pts - t->start_pts >= MIN_TITLE) {
            p->next_title = i;
            p->leave = 1;
            return;
        }
    }
    toast(p, ICON_CHAPTERS, "This disc has one title");
}

int player_title_ended(const player *p) { return p->ended; }
int player_title_held(const player *p) { return p->ended && p->held; }
int player_started(const player *p) { return !p->seeking || p->ended || (!p->video && p->audio_started); }
uint64_t player_title_end(const player *p) { return p->title->end_pts; }
uint64_t player_title_start(const player *p) { return p->title->start_pts; }
int player_paused(const player *p) { return p->paused; }
int player_has_picture(const player *p) { return p->shown != NULL && !p->hold; }
int player_picture_ready(const player *p) { return p->shown != NULL; }
void player_set_hold(player *p, int hold)
{
    if (p->hold != !!hold)
        p->dirty = 1;
    p->hold = !!hold;
}
int player_audio(const player *p) { return p->want_audio; }
int player_subtitle(const player *p) { return p->sub_sub == DEMUX_NONE ? -1 : p->sub_sub; }
uint64_t player_position(const player *p) { return now_or_shown((player *)p); }

int player_menu_requested(player *p)
{
    int r = p->menu_request;
    p->menu_request = 0;
    return r;
}

int player_chapter(const player *p)
{
    return current_chapter((player *)p) + 1;
}

const char *player_chapter_mark(const player *p, uint32_t *data)
{
    const umdv_chapter *c = &p->playlist.chapters[p->title->first_chapter + current_chapter((player *)p)];
    *data = c->data;
    return c->name;
}

const char *player_next_event(player *p, uint32_t *data)
{
    const umdv_chapter *ev = &p->playlist.events[p->title->first_event];
    int64_t now;

    if (p->seeking)
        return NULL;
    now = (int64_t)now_or_shown(p);
    for (int i = 0; i < p->title->event_count; i++)
        if ((int64_t)ev[i].pts > p->events_done && (int64_t)ev[i].pts <= now) {
            p->events_done = ev[i].pts;
            *data = ev[i].data;
            return ev[i].name;
        }
    return NULL;
}

/* A menu playing one chapter (play's first argument 1): the title ends where the next
   chapter starts and holds that picture. The Animatrix keeps the backgrounds of its four
   menu pages as one-second chapters of a 4 s title and plays the page's chapter; played on,
   its menu showed all four in turn. */
static void end_at_chapter(player *p, int chapter, int one)
{
    const umdv_title *t = &p->playlist.titles[p->title_index];
    int c = chapter < 1 ? 1 : chapter;

    p->cur.end_pts = p->playlist.items[t->first_item + p->item].end_pts;
    p->held = 0;
    if (one && c < t->chapter_count) {
        const umdv_chapter *next = &p->playlist.chapters[t->first_chapter + c];
        if (next->item == p->item && next->pts > p->cur.start_pts && next->pts < p->cur.end_pts) {
            p->cur.end_pts = next->pts;
            p->held = 1;
        }
    }
}

/* Beavis and Butt-Head, Viva La Bam and In Just One Play start each intro with play(1, 1,
   title, 1), then ask for the rest of it with play(1, 1, title): the title plays to its end
   and its onPlayListEnd opens the menu. */
void player_play_on(player *p)
{
    const umdv_title *t = &p->playlist.titles[p->title_index];
    int eof;

    if (!p->held)
        return;
    p->held = 0;
    plat_mutex_lock(p->lock);
    p->cur.end_pts = p->playlist.items[t->first_item + p->item].end_pts;
    eof = p->eof;
    plat_mutex_unlock(p->lock);
    if (eof || p->ended) {    /* the reader stopped at the old end: read on from the picture shown */
        uint64_t at = player_position(p);
        p->ended = 0;
        restart_reader(p, at, p->want_audio, p->sub_sub);
    }
}

uint64_t player_restart(player *p, int chapter, int one_chapter)
{
    uint64_t start, from = player_position(p);

    if (chapter <= 1 && p->item != 0) {
        stop_reader(p);
        if (load_item(p, 0) < 0 || alloc_audio_queues(p) < 0)
            return UINT64_MAX;
    }
    start = p->title->start_pts;

    if (chapter > 1 && chapter <= p->title->chapter_count)
        start = p->playlist.chapters[p->title->first_chapter + chapter - 1].pts;
    end_at_chapter(p, chapter, one_chapter);
    p->ended = 0;
    restart_reader(p, start, p->want_audio, p->sub_sub);
    return start > from ? start - from : from - start;
}

uint64_t player_switch_title(player *p, int title, int chapter, int audio, int subtitle, int one_chapter)
{
    const umdv_title *t;
    uint64_t start, from;
    int item = 0;

    if (title < 0 || title >= p->playlist.title_count)
        return UINT64_MAX;
    t = &p->playlist.titles[title];
    if (t->item_count > 1 && chapter > 1 && chapter <= t->chapter_count)
        item = p->playlist.chapters[t->first_chapter + chapter - 1].item;
    if (strcmp(p->playlist.items[t->first_item + item].clip, p->cur.clip) != 0)
        return UINT64_MAX;
    from = player_position(p);
    stop_reader(p);
    p->title_index = title;
    if (load_item(p, item) < 0)
        return UINT64_MAX;
    p->menu_short = p->menu_mode && p->title->end_pts - p->title->start_pts < 10u * 60 * 90000;
    start = p->title->start_pts;
    if (chapter > 1 && chapter <= t->chapter_count)
        start = p->playlist.chapters[t->first_chapter + chapter - 1].pts;
    end_at_chapter(p, chapter, one_chapter);
    p->ended = 0;
    if (!has_stream(p, UMDV_STREAM_AUDIO, audio))
        audio = p->want_audio;
    subtitle = subtitle >= 0 && has_stream(p, UMDV_STREAM_SUBTITLE, subtitle) ? subtitle : DEMUX_NONE;
    if (!speed_allowed(p))
        set_speed(p, TEMPO_NORMAL);          /* from the film to a menu */
    plat_log("title \"%s\" (clip %s), in place\n", p->title->name, p->title->clip);
    restart_reader(p, start, audio, subtitle);
    return start > from ? start - from : from - start;
}

void player_set_audio(player *p, int audio)
{
    if (has_stream(p, UMDV_STREAM_AUDIO, audio)) {
        plat_mutex_lock(p->lock);
        p->want_audio = audio;
        plat_cond_broadcast(p->cond);
        plat_mutex_unlock(p->lock);
    }
}

void player_set_subtitle(player *p, int subtitle)
{
    p->sub_sub = subtitle >= 0 && has_stream(p, UMDV_STREAM_SUBTITLE, subtitle) ? subtitle : DEMUX_NONE;
    p->dirty = 1;
}

void player_set_window(player *p, const float *dst)
{
    p->window_on = dst != NULL;
    if (dst)
        memcpy(p->window, dst, sizeof(p->window));
    p->dirty = 1;
}

void player_set_layer(player *p, const uint8_t *rgba, int w, int h, int stride, uint32_t id)
{
    if (rgba == p->layer && id == p->layer_id)
        return;
    p->layer = rgba;
    p->layer_w = w;
    p->layer_h = h;
    p->layer_stride = stride;
    p->layer_id = id;
    p->osd_shown_id = 0;      /* the layer may have taken the platform's copy: the next OSD goes whole */
    p->dirty = 1;
}

void player_set_sprites(player *p, const plat_sprite *sprites, int count)
{
    p->layer_sprites = sprites;
    p->layer_sprite_count = count;
}

int player_finished(const player *p)
{
    return p->ended || p->skipped;
}

int player_next_title(const player *p)
{
    return p ? p->next_title : -1;
}

static void toggle_pause(player *p)
{
    p->paused = !p->paused;
    toast(p, p->paused ? ICON_PAUSE : ICON_PLAY, p->paused ? "Paused" : "Play");
    p->clk_raw = 0;   /* restart the extrapolation after a pause */
    p->ds_base_set = 0;
    p->last_frame_us = plat_time_us();   /* time paused is not a stall */
    if (p->has_audio)
        plat_audio_pause(p->paused);
    else if (p->wall_base_us && !p->paused)
        p->wall_base_us = plat_time_us() - (uint64_t)((double)(p->shown_pts - p->wall_base_pts) / 0.09 / p->clk_speed);
}

/* Buttons during playback. */
static void play_input(player *p, uint32_t pressed)
{
    if (p->menu_mode && (pressed & PLAT_BTN_CIRCLE)) {
        p->menu_request = 1;
        return;
    }
    /* With the disc's menus, L and R step through chapters, as Down and Up do: switching
       titles would leave the menus behind. */
    if (p->menu_mode && (pressed & (PLAT_BTN_L | PLAT_BTN_R))) {
        seek_chapter(p, (pressed & PLAT_BTN_R) ? 1 : -1);
        pressed &= ~(PLAT_BTN_L | PLAT_BTN_R);
    }
    if (p->intro) {
        if (pressed & (PLAT_BTN_CROSS | PLAT_BTN_START)) {
            p->skipped = 1;
            p->leave = 1;
        }
        if (pressed & PLAT_BTN_CIRCLE)
            p->leave = 1;
        return;
    }
    if (pressed & PLAT_BTN_TRIANGLE) {
        open_menu(p);
        return;
    }
    if (pressed & (PLAT_BTN_RIGHT | PLAT_BTN_LEFT)) {
        int dir = (pressed & PLAT_BTN_RIGHT) ? 1 : -1;
        seek_to(p, (int64_t)now_or_shown(p) + dir * SEEK_STEP, dir > 0 ? "forward" : "back");
        toast(p, dir > 0 ? ICON_FORWARD : ICON_BACK, dir > 0 ? "+10 s" : "-10 s");
        p->scrub_dir = dir;
        p->scrubbing = 0;
        p->scrub_start_us = p->scrub_last_us = plat_time_us();
        p->scrub_target = (int64_t)p->min_pts;
    }
    if (pressed & PLAT_BTN_UP)
        seek_chapter(p, 1);
    if (pressed & PLAT_BTN_DOWN)
        seek_chapter(p, -1);
    if (pressed & (PLAT_BTN_L | PLAT_BTN_R))
        switch_title(p, (pressed & PLAT_BTN_R) ? 1 : -1);
    if (pressed & PLAT_BTN_SQUARE)
        cycle_screen(p, 1);
    if (pressed & PLAT_BTN_SELECT)
        toast(p, ICON_NONE, "%s", p->title->name);
    if (pressed & (PLAT_BTN_CROSS | PLAT_BTN_START))
        toggle_pause(p);
    if (pressed & PLAT_BTN_CIRCLE)
        p->leave = 1;
}

/* Left or right held: the target moves faster the longer the button is held, and the bar
   shows it. The player seeks once, on release, since every seek restarts the decoder. */
static void scrub(player *p)
{
    uint32_t held = plat_buttons();
    uint64_t t = plat_time_us(), elapsed = t - p->scrub_start_us;
    int64_t first = p->title->start_pts, last = (int64_t)p->title->end_pts - 90000;
    int speed;

    if (!p->scrub_dir)
        return;
    if (!(held & (p->scrub_dir > 0 ? PLAT_BTN_RIGHT : PLAT_BTN_LEFT)) || p->menu_open) {
        if (p->scrubbing)
            seek_to(p, p->scrub_target, "scrub");
        p->scrub_dir = 0;
        p->scrubbing = 0;
        return;
    }
    if (elapsed < SCRUB_DELAY)
        return;
    speed = elapsed < 2500000 ? 30 : elapsed < 5000000 ? 90 : 240;   /* movie seconds per second */
    p->scrubbing = 1;
    p->scrub_target += (int64_t)p->scrub_dir * speed * (int64_t)(t - p->scrub_last_us) * 9 / 100;
    if (p->scrub_target < first)
        p->scrub_target = first;
    if (p->scrub_target > last)
        p->scrub_target = last;
    p->scrub_last_us = t;
    toast(p, p->scrub_dir > 0 ? ICON_FORWARD : ICON_BACK, "%dx", speed);
    p->bar_until = p->toast_until;
}

/* The touch screen:
   - a tap shows the time bar, or hides it; the Options button shows with it;
   - while the bar shows, a finger on its track picks a position, and the player seeks there
     when the finger lifts; a tap on the pause icon pauses or plays;
   - a double tap on the left or right third of the screen goes 10 s back or forward, and in the
     middle it pauses or plays;
   - in the options panel, a tap on a row chooses it, a tap on its value changes it (left half
     back, right half forward), and a tap outside the panel closes it. */
static void touch_menu(player *p, int x, int y)
{
    osd_view v;
    int dir, hit;

    build_osd(p, &v);
    hit = osd_menu_hit(&v, UI_W, p->ui.h, x, y, &dir);
    if (hit >= 0) {
        if (p->menu_picture)
            p->menu_pic_row = hit;
        else
            p->menu_row = hit;
        if (dir)
            menu_input(p, dir > 0 ? PLAT_BTN_RIGHT : PLAT_BTN_LEFT);
    } else if (hit == OSD_HIT_CROSS) {
        menu_input(p, PLAT_BTN_CROSS);
    } else if (hit == OSD_HIT_CLOSE) {
        menu_input(p, PLAT_BTN_CIRCLE);
    } else if (hit != OSD_HIT_PANEL) {
        p->menu_open = 0;
    }
}

static void touch_input(player *p)
{
    int x, y, down = ui_touch(&x, &y, p->ui.h), top, x0, x1, track;
    uint64_t t = plat_time_us(), len = p->title->end_pts - p->title->start_pts;
    int bar_visible = p->menu_open || t < p->bar_until;

    osd_bar_area(UI_W, p->ui.h, &top, &x0, &x1);
    track = top + 42;                     /* below the pause icon and the title: the time track */
    if (down && !p->touch_down) {
        p->touch_down = 1;
        p->touch_x = x;
        p->touch_y = y;
        p->touch_us = t;
        p->touch_moved = 0;
        p->touch_drag = bar_visible && !p->menu_open && y >= track;
    }
    if (down && abs(p->touch_x - x) + abs(p->touch_y - y) > 30)
        p->touch_moved = 1;
    if (down && p->touch_drag) {
        int64_t at = x < x0 ? 0 : x > x1 ? x1 - x0 : x - x0;
        p->scrub_dir = 0;
        p->scrubbing = 1;
        p->scrub_target = (int64_t)p->title->start_pts + (int64_t)(len * (uint64_t)at / (uint64_t)(x1 - x0));
        p->bar_until = t + TOAST_US;
    }
    if (!down && p->touch_down) {
        int tx = p->touch_x, ty = p->touch_y;

        p->touch_down = 0;
        if (p->touch_drag) {
            seek_to(p, p->scrub_target, "touch");
            p->scrubbing = 0;
            p->touch_drag = 0;
            p->bar_until = t + TOAST_US;
        } else if (!p->touch_moved && t - p->touch_us < 600000) {
            if (p->menu_open) {
                touch_menu(p, tx, ty);
            } else if (bar_visible && plat_touch_ui() && osd_options_hit(UI_W, tx, ty)) {
                open_menu(p);
            } else if (bar_visible && ty >= top && tx < 132) {
                toggle_pause(p);                  /* the pause icon, a wide target */
                p->bar_until = t + TOAST_US;
            } else if (p->tap_us && t - p->tap_us < 350000) {
                p->tap_us = 0;                    /* the second tap of a double tap */
                if (tx < UI_W / 3 || tx >= UI_W - UI_W / 3) {
                    int dir = tx < UI_W / 2 ? -1 : 1;
                    seek_to(p, (int64_t)now_or_shown(p) + dir * SEEK_STEP, dir > 0 ? "forward" : "back");
                    toast(p, dir > 0 ? ICON_FORWARD : ICON_BACK, dir > 0 ? "+10 s" : "-10 s");
                    p->bar_until = p->toast_until;
                } else {
                    toggle_pause(p);
                    p->bar_until = t + TOAST_US;
                }
            } else {
                p->bar_until = bar_visible ? 0 : t + 2 * TOAST_US;
                p->tap_us = t;
            }
        }
    }
}

static void save_resume(player *p)
{
    resume_entry e;

    /* Resume points are times in the title's main clip. */
    if (!p->resume_key[0] || !p->title || p->item != p->playlist.titles[p->title_index].main_item)
        return;
    memset(&e, 0, sizeof(e));
    snprintf(e.key, sizeof(e.key), "%s", p->resume_key);
    e.title = p->title_index;
    e.pos = p->ended ? p->title->start_pts : now_or_shown(p);
    e.audio = p->want_audio;
    e.sub = p->sub_sub;
    e.screen = (int)p->mode;
    e.start = p->title->start_pts;
    e.end = p->title->end_pts;
    resume_save(&e);
    p->last_save_us = plat_time_us();
    p->last_frame_us = plat_time_us();
}

/* The first stream of a kind in a language, as its substream id, or -1. */
static int stream_in_language(const player *p, int kind, const char *lang)
{
    for (int i = 0; i < p->clip.stream_count; i++)
        if (p->clip.streams[i].kind == kind && p->clip.streams[i].lang[0] == lang[0] &&
            p->clip.streams[i].lang[1] == lang[1])
            return p->clip.streams[i].sub_id;
    return -1;
}

static int has_stream(const player *p, int kind, int sub_id)
{
    for (int i = 0; i < p->clip.stream_count; i++)
        if (p->clip.streams[i].kind == kind && p->clip.streams[i].sub_id == sub_id)
            return 1;
    return 0;
}

/* Makes item the part of the title that plays: its clip, times, chapters, and events. The
   reader must be stopped. */
static int load_item(player *p, int item)
{
    const umdv_title *t = &p->playlist.titles[p->title_index];
    const umdv_item *it = &p->playlist.items[t->first_item + item];
    char path[64];
    uint32_t size;
    int i, same = p->clp_buf && strcmp(p->cur.clip, it->clip) == 0;

    p->cur = *t;
    p->item = item;
    memcpy(p->cur.clip, it->clip, sizeof(p->cur.clip));
    p->cur.start_pts = it->start_pts;
    p->cur.end_pts = it->end_pts;
    if (t->item_count > 1) {
        /* The marks of each item are together, in item order. */
        for (i = 0; i < t->chapter_count && p->playlist.chapters[t->first_chapter + i].item != item; i++)
            ;
        p->cur.first_chapter = (uint16_t)(t->first_chapter + i);
        for (p->cur.chapter_count = 0; i < t->chapter_count && p->playlist.chapters[t->first_chapter + i].item == item; i++)
            p->cur.chapter_count++;
        if (!p->cur.chapter_count) {
            p->cur.first_chapter = t->first_chapter;
            p->cur.chapter_count = t->chapter_count;
        }
        for (i = 0; i < t->event_count && p->playlist.events[t->first_event + i].item != item; i++)
            ;
        p->cur.first_event = (uint16_t)(t->first_event + i);
        for (p->cur.event_count = 0; i < t->event_count && p->playlist.events[t->first_event + i].item == item; i++)
            p->cur.event_count++;
    }
    if (same)                 /* the clip already read: its file and entry points stay */
        return 0;
    free(p->clp_buf);
    snprintf(path, sizeof(path), "UMD_VIDEO/CLIPINF/%s.CLP", it->clip);
    if ((p->clp_buf = read_file(p, path, &size)) == NULL || umdv_clip_parse(p->clp_buf, size, &p->clip) < 0) {
        plat_log("cannot read %s\n", path);
        return -1;
    }
    snprintf(path, sizeof(path), "UMD_VIDEO/STREAM/%s.MPS", it->clip);
    if (iso_find(&p->vol, path, &p->mps) < 0) {
        plat_log("cannot find %s\n", path);
        return -1;
    }
    return 0;
}

/* Queues for the clip's audio tracks. */
static int alloc_audio_queues(player *p)
{
    for (int i = 0; i < p->clip.stream_count; i++) {
        const umdv_stream *st = &p->clip.streams[i];
        if (st->kind == UMDV_STREAM_AUDIO && st->sub_id < DEMUX_AUDIO_TRACKS && !p->aq[st->sub_id].frames &&
            !(p->aq[st->sub_id].frames = malloc(AQ_FRAMES * sizeof(aq_frame))))
            return -1;
    }
    return 0;
}

/* The end of an item that is not the title's last: the next item plays, with the same tracks
   when its clip has them. */
static int next_item(player *p)
{
    int audio = p->want_audio, sub = p->sub_sub;

    if (p->item + 1 >= p->playlist.titles[p->title_index].item_count)
        return 0;
    stop_reader(p);
    if (load_item(p, p->item + 1) < 0 || alloc_audio_queues(p) < 0)
        return 0;
    if (!has_stream(p, UMDV_STREAM_AUDIO, audio))
        for (int i = 0; i < p->clip.stream_count; i++)
            if (p->clip.streams[i].kind == UMDV_STREAM_AUDIO) {
                audio = p->clip.streams[i].sub_id;
                break;
            }
    if (sub != DEMUX_NONE && !has_stream(p, UMDV_STREAM_SUBTITLE, sub))
        sub = DEMUX_NONE;
    plat_log("title \"%s\": next clip %s\n", p->title->name, p->title->clip);
    restart_reader(p, p->title->start_pts, audio, sub);
    return p->reader != NULL;
}

player *player_open(const player_options *opt)
{
    player *p = calloc(1, sizeof(*p));
    uint8_t *buf;
    uint32_t size, best = 0;
    int i, have_resume = 0, sub = DEMUX_NONE, audio;
    resume_entry resume;
    uint64_t start, chapter_start;

    if (!p)
        return NULL;
    if (plat_iso_open(opt->iso_path, &p->src) < 0 || iso_open(&p->vol, &p->src) < 0) {
        plat_log("cannot open %s\n", opt->iso_path);
        goto fail;
    }
    if ((buf = read_file(p, "UMD_VIDEO/PLAYLIST.UMD", &size)) == NULL || umdv_playlist_parse(buf, size, &p->playlist) < 0) {
        free(buf);
        plat_log("cannot read PLAYLIST.UMD\n");
        goto fail;
    }
    free(buf);
    p->next_title = -1;
    if ((buf = read_file(p, "UMD_VIDEO/PARAM.SFO", &size)) != NULL) {
        sfo_get_string(buf, size, "TITLE", p->disc_title, sizeof(p->disc_title));
        free(buf);
    }
    p->intro = opt->intro;
    p->menu_mode = opt->menu;
    p->interactive = opt->interactive;
    p->speed = TEMPO_NORMAL;
    if (opt->resume_key) {
        snprintf(p->resume_key, sizeof(p->resume_key), "%s", opt->resume_key);
        have_resume = resume_load(opt->resume_key, &resume) == 0;
    }
    i = opt->title;
    if (i < 0 && have_resume && resume.title >= 0 && resume.title < p->playlist.title_count)
        i = resume.title;
    if (i < 0)
        for (int t = 0; t < p->playlist.title_count; t++)
            if (umdv_title_length(&p->playlist, &p->playlist.titles[t]) > best) {
                best = umdv_title_length(&p->playlist, &p->playlist.titles[t]);
                i = t;
            }
    if (i < 0 || i >= p->playlist.title_count) {
        plat_log("no title %d\n", opt->title);
        goto fail;
    }
    p->title_index = i;
    p->title = &p->cur;
    {
        /* A title of several items starts at its first, unless a resume point, a chapter, or
           a start time picks a place in the main item. */
        const umdv_title *t = &p->playlist.titles[i];
        int item = 0;
        if (t->item_count > 1) {
            if ((have_resume && resume.title == i && resume.pos > t->start_pts && resume.pos + RESUME_TAIL < t->end_pts) ||
                (opt->menu && opt->start_pts > t->start_pts && opt->start_pts < t->end_pts))
                item = t->main_item;
            if (opt->menu && opt->chapter > 1 && opt->chapter <= t->chapter_count)
                item = p->playlist.chapters[t->first_chapter + opt->chapter - 1].item;
        }
        if (load_item(p, item) < 0)
            goto fail;
        chapter_start = 0;
        if (opt->menu && opt->chapter > 1 && opt->chapter <= t->chapter_count)
            chapter_start = p->playlist.chapters[t->first_chapter + opt->chapter - 1].pts;
        if (opt->menu)
            end_at_chapter(p, opt->chapter, opt->one_chapter);
    }
    p->menu_short = opt->menu && p->title->end_pts - p->title->start_pts < 10u * 60 * 90000;
    /* Audio: the asked-for track, else the remembered one, else the first in the language from
       the settings, else the first. */
    audio = opt->audio;
    if (audio < 0 && have_resume && has_stream(p, UMDV_STREAM_AUDIO, resume.audio))
        audio = resume.audio;
    if (audio < 0 && !have_resume)
        audio = stream_in_language(p, UMDV_STREAM_AUDIO, settings_get()->audio);
    for (i = 0; audio < 0 && i < p->clip.stream_count; i++)
        if (p->clip.streams[i].kind == UMDV_STREAM_AUDIO)
            audio = p->clip.streams[i].sub_id;
    p->audio_sub = audio < 0 ? 0 : audio;
    p->has_audio = has_stream(p, UMDV_STREAM_AUDIO, p->audio_sub);
    /* A track the title lacks (16 Blocks' menus ask for track 1 of a disc with one): the
       first track the title has, as a PSP keeps playing sound. */
    for (int i = 0; !p->has_audio && i < p->clip.stream_count; i++)
        if (p->clip.streams[i].kind == UMDV_STREAM_AUDIO) {
            p->audio_sub = p->clip.streams[i].sub_id;
            p->has_audio = 1;
        }
    if (have_resume && resume.sub >= 0 && has_stream(p, UMDV_STREAM_SUBTITLE, resume.sub))
        sub = resume.sub;
    if (opt->menu && opt->subtitle != -2) {
        sub = opt->subtitle >= 0 && has_stream(p, UMDV_STREAM_SUBTITLE, opt->subtitle) ? opt->subtitle : DEMUX_NONE;
    } else if (!have_resume && settings_subtitle_language()[0]) {
        int s = stream_in_language(p, UMDV_STREAM_SUBTITLE, settings_subtitle_language());
        if (s >= 0)
            sub = s;
    }
    plat_log("title \"%s\" (clip %s), audio track 0x%02x%s\n", p->title->name, p->title->clip, p->audio_sub,
           p->has_audio ? "" : " not found: playing without audio");

    p->lock = plat_mutex_create();
    p->cond = plat_cond_create();
    p->vq_data = malloc(VQ_BYTES);
    p->pcm = malloc(PCM_FRAMES * 4);
    p->dmx = calloc(1, sizeof(demux));
    p->io_lock = plat_mutex_create();
    p->at3p = malloc(at3p_decoder_size());
    p->sub_rgba = malloc(VIDEO_W * VIDEO_H * 4);
    p->sub_work = malloc((VIDEO_W * 8 + 1) * VIDEO_H);
    p->ui.w = UI_W;
    p->ui.h = ui_height();
    p->ui.stride = UI_W * 4;
    p->ui.rgba = malloc(UI_W * UI_MAX_H * 4);
    p->mode = (screen_mode)settings_get()->screen;
    if (have_resume && resume.screen >= 0 && resume.screen < SCREEN_MODES)
        p->mode = (screen_mode)resume.screen;
    if (alloc_audio_queues(p) < 0)
        goto fail;
    if (!p->lock || !p->cond || !p->io_lock || !p->vq_data || !p->pcm || !p->dmx || !p->at3p || !p->sub_rgba || !p->sub_work || !p->ui.rgba)
        goto fail;
    at3p_init_tables();
    if (p->has_audio && plat_audio_open(AUDIO_RATE, audio_fill, p) < 0) {
        plat_log("cannot open audio output\n");
        p->has_audio = 0;
    }
    start = p->title->start_pts;
    if (have_resume && resume.title == p->title_index && resume.pos > start &&
        resume.pos + RESUME_TAIL < p->title->end_pts)
        start = resume.pos;
    if (chapter_start)
        start = chapter_start;
    if (opt->menu && opt->start_pts > start && opt->start_pts < p->title->end_pts)
        start = opt->start_pts;
    restart_reader(p, start, p->audio_sub, sub);
    if (!p->reader)
        goto fail;
    if (opt->title >= 0 && count_long_titles(p) > 1 && !opt->menu)
        toast(p, ICON_CHAPTERS, "%.40s", p->title->name);
    if (start != p->title->start_pts) {
        char t[24];
        format_time(t, sizeof(t), start - p->title->start_pts);
        toast(p, ICON_PLAY, "Resume from %s", t);
    }
    p->last_save_us = plat_time_us();
    return p;

fail:
    player_close(p);
    return NULL;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* One line for each 2 s of playback: how fast pictures reached the screen (rate, and the spread
   of the time between them), where player_update spent its time, and the state that changes the
   speed. A film played through on the Vita leaves a log to read as a graph. */
static void report_timing(player *p)
{
    uint64_t now = plat_time_us(), span = p->tm.since ? now - p->tm.since : 0;
    uint32_t n = p->tm.n, avg = 0, p95 = 0, worst = 0, late = p->frames_late - p->tm.late_at_start;
    double nominal = p->sps.num_units_in_tick ? (double)p->sps.time_scale / (2.0 * p->sps.num_units_in_tick) : 0;

    nominal *= tempo_speed(p->speed);
    if (n) {
        uint64_t sum = 0;
        for (uint32_t i = 0; i < n; i++)
            sum += p->tm.intervals[i];
        avg = (uint32_t)(sum / n);
        qsort(p->tm.intervals, n, sizeof(p->tm.intervals[0]), cmp_u32);
        p95 = p->tm.intervals[(n * 95 + 99) / 100 - 1];
        worst = p->tm.intervals[n - 1];
    }
    if (span)
        plat_log("fps: %.1f of %.2f  picture every %.1f ms (95%% %.1f, worst %.1f)  skipped %u  "
                 "per second: decode %.0f ms, present %.0f ms, update %.0f ms, slowest update %.1f ms  "
                 "worst call: decode %.1f ms, present %.1f ms, save %.1f ms, borders %.1f ms, osd %.1f ms  caught up %u  "
                 "cpu %s  audio %s  t %.1f s\n",
                 span ? (double)(p->frames_shown - p->tm.shown_at_start) * 1e6 / (double)span : 0.0, nominal,
                 avg / 1000.0, p95 / 1000.0, worst / 1000.0, late,
                 (double)p->tm.decode_us * 1e6 / (double)span / 1000.0, (double)p->tm.present_us * 1e6 / (double)span / 1000.0,
                 (double)p->tm.update_us * 1e6 / (double)span / 1000.0, p->tm.worst_update_us / 1000.0,
                 p->tm.worst_decode_us / 1000.0, p->tm.worst_present_us / 1000.0, p->tm.worst_save_us / 1000.0, p->tm.worst_detect_us / 1000.0, p->tm.worst_osd_us / 1000.0, p->tm.caught_up,
                 p->power_full || p->layer || tempo_speed(p->speed) > 1 ? "full" : "playback", p->has_audio ? "on" : "none",
                 (double)(p->shown_pts - p->title->start_pts) / 90000.0);
    if (p->speed != TEMPO_NORMAL)
        plat_log("speed: %s\n", tempo_name(p->speed));
    if (span && p->ds_on)
        plat_log("sync: sound at %.3f%% speed, %.1f ms from the pictures\n", (p->ds_ratio - 1.0) * 100.0, p->ds_err / 90.0);
    p->tm.since = now;
    p->tm.n = 0;
    p->tm.decode_us = p->tm.present_us = p->tm.update_us = 0;
    p->tm.worst_update_us = p->tm.worst_decode_us = p->tm.worst_present_us = p->tm.worst_save_us = p->tm.caught_up = p->tm.worst_detect_us = p->tm.worst_osd_us = 0;
    p->tm.late_at_start = p->frames_late;
    p->tm.shown_at_start = p->frames_shown;
}

int player_update(player *p, uint32_t pressed)
{
    uint64_t now;
    int best = -1, done;
    uint64_t update_start = plat_time_us();

    if (!p->video && !p->video_disabled) {
        int have, eof;
        plat_mutex_lock(p->lock);
        have = p->have_sps;
        eof = p->eof;
        plat_mutex_unlock(p->lock);
        /* The stream ended without a picture: an unreadable or missing stream file (an
           incomplete image). The title is over, so the menus can move on instead of waiting. */
        if (!have && eof) {
            if (!p->missing_logged)
                plat_log("end of title: no video in %s.MPS (is the image complete?)\n", p->title->clip);
            p->missing_logged = 1;
            p->ended = 1;
            return p->menu_mode;
        }
        if (!have)
            return 1;
        if (open_video(p) < 0 && !p->has_audio)
            return 0;
        /* Menu videos and logos are short; probing them would only delay the menus. */
        if (p->video && !(p->menu_mode && p->title->end_pts - p->title->start_pts < 10u * 60 * 90000))
            probe_borders(p);
        p->last_frame_us = plat_time_us();   /* the probe's time is not a stall */
    }
    if (p->menu_open)
        menu_input(p, pressed);
    else
        play_input(p, pressed);
    scrub(p);
    if (!p->touch_off)
        touch_input(p);
    else
        p->touch_down = 0;
    if (p->leave)
        return 0;
    if (!p->paused && plat_time_us() - p->last_awake_us > 1000000) {
        p->last_awake_us = plat_time_us();
        plat_keep_awake();
    }
    if (p->video_disabled) {
        drain_video(p);
    } else {
        uint64_t t = plat_time_us();
        decode_ahead(p);
        p->tm.decode_us += plat_time_us() - t;
    }
    maybe_start(p);
    {
        uint32_t underruns;
        plat_mutex_lock(p->lock);
        underruns = p->underruns;
        plat_mutex_unlock(p->lock);
        if (underruns != p->underruns_seen) {
            p->underruns_seen = underruns;
            p->late_us = plat_time_us();
            if (!p->power_full) {
                plat_log("audio ran short: staying at full CPU speed\n");
                p->power_full = 1;
                plat_set_power(PLAT_POWER_FULL);
            }
        }
    }

    if (!p->paused && clock_now(p, &now)) {
        for (int i = 0; i < p->frame_count && p->frames[i].pts <= now; i++)
            best = i;
        /* A picture up to CATCH_UP late is shown, in order, and the ones behind it on the next
           updates, 16 ms apart: a stall of one or two pictures (a slow decode or present, 40 to
           90 ms on the Vita) cost a dropped picture each. Later than that, the newest due
           picture shows and the older ones are dropped. */
        if (best > 0 && now - p->frames[0].pts <= CATCH_UP && !p->seeking)
            best = 0;
        if (best >= 0 && now - p->frames[best].pts > LATE_TICKS && !p->seeking) {
            p->tm.caught_up++;
            p->late_us = plat_time_us();
            if (!p->power_full) {
                plat_log("video ran late: staying at full CPU speed\n");
                p->power_full = 1;
            }
        }
        if (best >= 0) {
            for (int i = 0; i < best; i++) {
                plat_frame_release(p->frames[i].frame);
                p->frames_late++;
            }
            /* A frame dropped for lateness (Spider-Man's action scenes at 333 MHz): full speed
               from here on, as for audio that runs short. */
            if (best > 0 && !p->seeking) {
                p->late_us = plat_time_us();
                if (!p->power_full) {
                    plat_log("video ran late: staying at full CPU speed\n");
                    p->power_full = 1;
                }
            }
            if (p->shown)
                plat_frame_release(p->shown);
            p->shown = p->frames[best].frame;
            p->shown_pts = p->frames[best].pts;
            p->seeking = 0;
            p->last_frame_us = plat_time_us();
            p->frames_shown++;
            if (p->tm.last_shown_us && p->tm.n < 256)
                p->tm.intervals[p->tm.n++] = (uint32_t)(p->last_frame_us - p->tm.last_shown_us);
            p->tm.last_shown_us = p->last_frame_us;
            p->stall_retries = 0;
            /* The disc menus draw in software: full speed while they show. */
            /* Full speed holds until playback has run clean for a while, then back to the lower
               one: a late picture while the film started latched it for the whole film. Each
               time it is needed again the wait doubles, so it cannot flap. */
            if (p->power_full && !p->layer && plat_time_us() - p->late_us > (p->calm_us ? p->calm_us : CALM_US)) {
                p->power_full = 0;
                p->calm_us = (p->calm_us ? p->calm_us : CALM_US) * 2;
                if (p->calm_us > 20 * CALM_US)
                    p->calm_us = 20 * CALM_US;
                plat_log("playback ran clean: back to the lower CPU speed\n");
            }
            plat_set_power(p->power_full || p->layer || tempo_speed(p->speed) > 1 ? PLAT_POWER_FULL : PLAT_POWER_PLAYBACK);
            memmove(&p->frames[0], &p->frames[best + 1], (size_t)(p->frame_count - best - 1) * sizeof(p->frames[0]));
            p->frame_count -= best + 1;
            update_subtitle(p, now);
            p->dirty = 1;
        } else if (p->shown && update_subtitle(p, now)) {
            p->dirty = 1;
        }
        if (p->frames_shown > 0 && plat_time_us() - p->last_report_us > 2000000) {
            p->last_report_us = plat_time_us();
            plat_mutex_lock(p->lock);
            plat_log("t %7.2f s  frame-clock %+6.1f ms  shown %u  skipped %u  queued %d  au %u  pcm %.2f s  "
                   "starved %u/%u  reader waits pcm %u vq %u\n",
                   (double)(now - p->title->start_pts) / 90000.0, ((double)p->shown_pts - (double)now) / 90.0,
                   p->frames_shown, p->frames_late, p->frame_count, p->vq_count, p->pcm_count / 48000.0,
                   p->wait_empty, p->wait_pending, p->reader_wait_pcm, p->reader_wait_vq);
            plat_mutex_unlock(p->lock);
            report_timing(p);
        }
    }
    /* Stall log: while playing, if no new frame has been shown for a second, say why once a
       second (queues, audio, clock) so a freeze on hardware can be diagnosed from the log. */
    if (!p->paused && !p->ended && p->video && plat_time_us() - p->last_frame_us > 1000000 &&
        plat_time_us() - p->last_stall_log_us > 1000000) {
        uint64_t c = 0;
        int have_clock = clock_now(p, &c);
        p->last_stall_log_us = plat_time_us();
        plat_mutex_lock(p->lock);
        plat_log("stall: frames %d, au %u (head %s), pcm %u, audio %s%s, eof %d, seeking %d, clock %s %.2f s, "
                 "shown %.2f s\n", p->frame_count, p->vq_count,
                 p->vq_count ? (p->vq[p->vq_first].state == AU_PENDING ? "pending" : "ready") : "-", p->pcm_count,
                 p->audio_started ? "started" : "waiting", p->have_audio_pts ? "" : " (no audio yet)", p->eof, p->seeking,
                 have_clock ? "on" : "off", (double)c / 90000.0, (double)p->shown_pts / 90000.0);
        plat_log("stall: audio queue %u, reader waits pcm %u vq %u, want 0x%02x\n", p->aq[p->want_audio % DEMUX_AUDIO_TRACKS].count,
                 p->reader_wait_pcm, p->reader_wait_vq, p->want_audio);
        plat_mutex_unlock(p->lock);
        if (p->frame_count)
            plat_log("stall: queued frames at %.2f .. %.2f s\n", (double)p->frames[0].pts / 90000.0,
                     (double)p->frames[p->frame_count - 1].pts / 90000.0);
        plat_log("stall: played %llu, base %llu, given %llu, first pts %.2f s, clk_last %.2f s\n",
                 (unsigned long long)plat_audio_played(), (unsigned long long)p->audio_base_played,
                 (unsigned long long)p->log.out, (double)p->pcm_first_pts / 90000.0, (double)p->clk_last / 90000.0);
        /* Still frozen after STALL_RESTART: restart reading a little further on, as a seek would. */
        if (plat_time_us() - p->last_frame_us > STALL_RESTART) {
            p->stall_retries++;
            seek_to(p, (int64_t)now_or_shown(p) + (int64_t)p->stall_retries * 90000, "stall");
            p->last_frame_us = plat_time_us();
        }
    }
    {
        uint64_t t = plat_time_us(), u;
        detect_borders(p);
        u = plat_time_us();
        if (u - t > p->tm.worst_detect_us)
            p->tm.worst_detect_us = (uint32_t)(u - t);
        if (update_osd(p))
            p->dirty = 1;
        if (plat_time_us() - u > p->tm.worst_osd_us)
            p->tm.worst_osd_us = (uint32_t)(plat_time_us() - u);
    }
    if (p->dirty) {
        uint64_t t = plat_time_us();
        present(p);
        t = plat_time_us() - t;
        p->tm.present_us += t;
        if (t > p->tm.worst_present_us)
            p->tm.worst_present_us = (uint32_t)t;
    }

    plat_mutex_lock(p->lock);
    done = p->eof && p->vq_count == 0 && p->pcm_count == 0 && !tempo_left(&p->tempo);
    plat_mutex_unlock(p->lock);
    if (done && p->frame_count == 0) {
        if (!p->ended && next_item(p))
            return 1;
        if (!p->ended)
            plat_log("end of title\n");
        p->ended = 1;
        if (p->menu_mode)
            return 1;         /* hold the last frame; the menus decide what plays next */
        save_resume(p);
        return 0;
    }
    if (!p->paused && !p->seeking && p->shown && plat_time_us() - p->last_save_us > SAVE_US) {
        uint64_t t = plat_time_us();
        save_resume(p);
        t = plat_time_us() - t;
        if (t > p->tm.worst_save_us)
            p->tm.worst_save_us = (uint32_t)t;
    }
    {
        uint64_t spent = plat_time_us() - update_start;
        p->tm.update_us += spent;
        if (spent > p->tm.worst_update_us)
            p->tm.worst_update_us = (uint32_t)spent;
    }
    return 1;
}

void player_close(player *p)
{
    if (!p)
        return;
    plat_set_power(PLAT_POWER_FULL);
    if (p->reader && p->shown && !p->ended)
        save_resume(p);
    if (p->lock) {
        plat_mutex_lock(p->lock);
        p->quit = 1;
        plat_cond_broadcast(p->cond);
        plat_mutex_unlock(p->lock);
    }
    plat_thread_join(p->reader);
    if (p->has_audio)
        plat_audio_close();
    for (int i = 0; i < p->frame_count; i++)
        plat_frame_release(p->frames[i].frame);
    plat_frame_release(p->shown);
    if (p->video)
        plat_video_close(p->video);
    /* what the demuxer and the subtitle queue own, before their memory goes */
    while (p->sub_count > 0)
        drop_sub(p);
    if (p->dmx)
        demux_free(p->dmx);
    plat_cond_destroy(p->cond);
    plat_mutex_destroy(p->lock);
    plat_mutex_destroy(p->io_lock);
    free(p->vq_data);
    free(p->pcm);
    free(p->dmx);
    free(p->at3p);
    free(p->sub_rgba);
    free(p->sub_work);
    free(p->ui.rgba);
    for (int i = 0; i < DEMUX_AUDIO_TRACKS; i++)
        free(p->aq[i].frames);
    free(p->clp_buf);
    plat_iso_close(&p->src);
    free(p);
}

void player_set_touch(player *p, int on)
{
    p->touch_off = !on;
}

float player_menu_scale(const player *p) { return p->menu_scale > 1 ? p->menu_scale : 1; }

void player_set_menu_wide(player *p, int wide)
{
    p->dirty |= p->menu_wide != wide;
    p->menu_wide = wide;
}

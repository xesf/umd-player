#include "library.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/atrac3p/at3p.h"
#include "../core/canvas.h"
#include "../core/disc_image.h"
#include "../core/dvd_ifo.h"
#include "../core/demux.h"
#include "../core/h264.h"
#include "../core/h264dec.h"
#include "../core/icons.h"
#include "../core/iso9660.h"
#include "../core/png.h"
#include "../core/sfo.h"
#include "../core/umdv.h"
#include "../core/vtiming.h"
#include "../core/yuv.h"
#include "../platform/platform.h"
#include "backdrop.h"
#include "dvdplay.h"
#include "infosheet.h"
#include "osd.h"
#include "resume.h"
#include "screen.h"
#include "settings.h"
#include "version.h"

#define UI_W           960
#define UI_H           (l->ui.h)       /* 544, or more in a window taller than 16:9: ui_height */
#define UI_OFF         ((UI_H - UI_BASE_H) / 2)
#define ICON_W         144             /* ICON0.PNG and ICON1.PMF size on every disc */
#define ICON_H         80
/* The selected disc's icon, drawn at twice the size where the PSP draws it, so it covers the
   place PIC1 backgrounds leave for it (144x80 at 0,106 on the PSP's 480x272 screen); the
   panel goes beside it. */
#define BIG_X          2
#define BIG_Y          (212 + UI_OFF)
#define BIG_R          16              /* corner radius of the selected icon */
#define PANEL_GAP      24
#define PANEL_X        (BIG_X + 2 * ICON_W + PANEL_GAP)
#define PANEL_W        504
#define SMALL_X        (BIG_X + ICON_W / 2)   /* the other discs, centred under the selected one */
#define CACHE_N        6               /* discs whose art and sound are kept in memory */
#define FRAMES_AHEAD   3
#define SETTLE_US      150000          /* a selection shows its media once it rests this long */
#define STICK_DEAD     40              /* left stick travel (of 127) that does nothing */
#define STICK_SLOW     3.0f            /* discs a second just past the dead zone */
#define STICK_FAST     25.0f           /* and with the stick pushed all the way */
#define HOLD_DELAY     350000          /* Up or Down held this long starts repeating */
#define HOLD_SLOW      6.0f            /* discs a second as it starts */
#define HOLD_RAMP      2.0f            /* seconds to reach STICK_FAST */
#define LETTER_REPEAT  250000          /* L or R held: another letter this often, after HOLD_DELAY */
#define LETTER_SHOW    700000          /* how long a jump's letter stays on screen */
#define STRIP_W        44              /* the alphabet strip on the right edge: width, */
#define STRIP_TOP      70              /* top and bottom (above the hints) */
#define STRIP_BOTTOM   (UI_H - 96)
#define STRIP_SHOW     1500000         /* how long it stays after the last jump or scroll */
#define AU_MAX         4096
#define PMF_MAX        (2 * 1024 * 1024)
#define SND_MAX        (4 * 1024 * 1024)
#define PIC_MAX_W      960
#define PIC_MAX_H      544

#define DRAG_STEP      90              /* finger travel per disc when dragging the list: its spacing */
#define TAP_MOVE       24              /* at most this much movement for a tap */
#define TEXT_DIM  RGBA(180, 190, 210, 255)

typedef struct lib_disc {
    char path[512];
    char title[96];
    uint8_t *icon0;                  /* RGBA, or NULL */
    int icon_w, icon_h;
    int has_resume;                  /* a saved position past the start, or a saved disc state */
    int resume_disc;                 /* played through its menus: has_resume is the disc state */
    int interactive;                 /* UMD-PG: an interactive movie, played through its menus */
    int incomplete;                  /* the image ends before the disc's files do */
    int no_movie;                    /* no UMD_VIDEO/PLAYLIST.UMD: nothing to play */
    int dvd;                         /* a DVD-Video image (VIDEO_TS), played by dvdplay.c */
    int folder;                      /* a subfolder (Folders: Grouped): path is the folder, icon0 its first disc's */
    int folder_count;                /* the discs in it and in its subfolders */
    uint64_t resume_pos, resume_start, resume_end;   /* 90 kHz; start and end are 0 for 0.1.0 entries */
    uint32_t icon_id;                /* icon0's id for the GPU (plat_sprite), 0 until drawn */
} lib_disc;

typedef struct icon_au {
    uint32_t off, size;
    uint64_t pts;
} icon_au;

/* ICON1.PMF, demuxed and timed by the worker so a switch only starts the decoder. */
typedef struct icon_video icon_video;
struct icon_video {
    uint8_t *es;
    icon_au *aus;
    int au_count;
    uint64_t first_pts, loop_len;
    h264_sps sps;
    uint8_t sps_nal[H264_MAX_PARAM_SET], pps_nal[H264_MAX_PARAM_SET];
    uint32_t sps_size, pps_size;
};

typedef struct decoded {
    plat_frame *frame;
    uint64_t pts;
} decoded;

/* A disc's media as the worker prepared it: the finished background, the timed icon video,
   and the sound file. The worker never replaces the entry of the disc on screen. */
enum { MEDIA_EMPTY, MEDIA_LOADING, MEDIA_READY };
typedef struct media {
    int disc, state;
    uint64_t used;
    uint8_t *bg;                     /* UI_W x UI_H RGBA, darkened and opaque, or NULL */
    uint8_t *pic0;                   /* PIC0.PNG, RGBA pic0_w x pic0_h, or NULL */
    int pic0_w, pic0_h;
    icon_video *icon;                /* or NULL */
    uint32_t bg_id, pic0_id;         /* the pictures' ids for the GPU while this entry lives */
    uint8_t *snd;
    uint32_t snd_size;
} media;

enum { LIB_RELOAD = 1, LIB_REGROUP = 2 };
#define LIB_TRAIL 4                  /* folders open inside each other: LIB_DEPTH, plus one */

struct library {
    char dirs[512];                  /* the folders to list, separated by ';' */
    lib_disc *discs;                 /* every disc found; the first count are read and shown */
    int count, sel;
    /* The scan thread reads the discs in list order; scan_read of scan_total are done (under
       cache_lock), and library_update shows them as they come. */
    plat_thread *scanner;
    int scanning, scan_total, scan_read, scan_quit;
    uint64_t scan_start_us, last_loading_us;
    int loaded;                      /* disc whose media is in use, or -1 */

    /* Cache filled by the worker thread, guarded by cache_lock. */
    media cache[CACHE_N];
    plat_mutex *cache_lock;
    plat_cond *cache_cond;
    plat_thread *worker;
    int worker_quit, worker_paused, want_sel;
    uint64_t use_clock;

    /* The info sheet thread writes the missing sheets once the scan is done, while the setting
       is on: sheet_done of sheet_total, the current one sheet_permille through its checksums.
       sheet_stop (under cache_lock) is set while a movie plays and to quit; a sheet stopped
       half-way starts over. */
    plat_thread *sheeter;
    int sheet_quit, sheet_ended, sheet_total, sheet_done, sheet_finished, sheet_shown;
    volatile int sheet_stop, sheet_permille;

    const uint8_t *bg;
    const uint8_t *pic0;             /* the shown disc's title image, and its size */
    int pic0_w, pic0_h;
    const icon_video *icon;

    uint64_t moved_us;               /* when the selection last moved */
    int stick_on;                    /* the left stick is pushed past its dead zone */
    uint32_t hold_dir;               /* PLAT_BTN_UP or PLAT_BTN_DOWN held, or 0 */
    uint64_t hold_since, hold_us;
    float hold_acc;
    float stick_acc;                 /* discs owed to the stick, a fraction of one */
    uint64_t stick_us;
    uint32_t letter_dir;             /* PLAT_BTN_L or PLAT_BTN_R held, or 0 */
    uint64_t letter_next_us;         /* when a held L or R jumps again */
    uint64_t letter_us;              /* when the last jump by letter showed its letter */
    int letter_shown;                /* the jump's letter is on screen */
    uint64_t strip_us;               /* when the alphabet strip was last wanted */
    int strip_shown;                 /* it is on screen */
    int strip_touch;                 /* a finger is on it */
    int strip_target;                /* the disc the finger points at, or -1 */
    /* Where the GPU draws (plat_draws_sprites): the pictures as sprites, the background first
       and under the icon video, and the text, panels and icon corners on the transparent ui
       layer, redrawn only when what it shows changes (front_key). */
    plat_sprite sprites[8];
    uint32_t bg_id, pic0_id;
    unsigned char front_key[2048];
    uint8_t *front_prev;             /* the front layer as last handed over, for its changed rows */
    int front_valid;                 /* front_prev is what the platform was last given */
    /* Where a browsing frame's time goes, logged every 5 s (see library_update). */
    struct {
        uint64_t since, draw, media, icon, present;
        int frames, draws;
    } perf;

    /* The icon decoder stays open while browsing; a switch only flushes it. */
    plat_video *video;
    int video_w, video_h;
    int au_next;
    uint64_t loop_us, last_t, clk_raw, clk_us, snd_start;
    decoded frames[8];
    int frame_count;
    plat_frame *shown;

    /* The sound port stays open while browsing; a switch only changes what it decodes. */
    plat_mutex *lock;
    const uint8_t *snd;
    uint32_t snd_data, snd_frames, snd_block, snd_pos;
    int snd_channels, snd_rate, audio_open, audio_rate;
    at3p_decoder *at3p;
    float left[AT3P_FRAME_SAMPLES], right[AT3P_FRAME_SAMPLES];
    int16_t pcm[AT3P_FRAME_SAMPLES * 2];
    int pcm_len, pcm_pos;

    canvas ui;
    plat_present_info info;
    int ui_dirty;
    int reload;                      /* set from the settings (LIB_RELOAD or LIB_REGROUP): library_update asks the app to open the library again */
    int regroup;                     /* the Folders setting changed while the panel is open */
    /* Folders: Grouped. The folders opened to reach this one, each with the folder that was
       selected in it, and the folder to select once the list is read. */
    int trail_n;
    char trail[LIB_TRAIL][512], trail_sel[LIB_TRAIL][512];
    char want[512];
    int show_info;                   /* SELECT toggles the title and resume panel */
    char notice[64];                 /* a message above the hints, until notice_until */
    uint64_t notice_until;
    unsigned notice_seq;
    int touch_down, touch_x0, touch_y0, touch_step_y, touch_moved;   /* a finger on the screen */
    int scroll;                      /* mouse wheel steps not yet taken, positive down the list */
    uint64_t scroll_us;              /* when the wheel was last read */
    int settings_open, settings_row; /* △: the defaults for new discs */
    int keys_shown;                  /* the hints name keyboard keys (plat_keyboard_ui) */
    int marks_stale;                 /* reread the resume points: a movie was played */
};

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* ---- reading discs ---- */

typedef struct disc_file {
    umd_source src;
    iso_volume vol;
} disc_file;

static int disc_open(disc_file *d, const char *path)
{
    if (plat_iso_open(path, &d->src) < 0)
        return -1;
    if (iso_open(&d->vol, &d->src) < 0) {
        plat_iso_close(&d->src);
        return -1;
    }
    return 0;
}

static uint8_t *disc_read(disc_file *d, const char *path, uint32_t *size, uint32_t max)
{
    iso_entry e;
    uint8_t *buf;

    if (iso_find(&d->vol, path, &e) < 0 || e.is_dir || e.size == 0 || e.size > max || !(buf = malloc(e.size)))
        return NULL;
    if (iso_read(&d->vol, &e, 0, buf, e.size) != (int64_t)e.size) {
        free(buf);
        return NULL;
    }
    *size = e.size;
    return buf;
}

static uint8_t *decode_png(const uint8_t *png, uint32_t size, int *w, int *h, int max_w, int max_h)
{
    uint8_t *rgba, *work;

    if (png_info(png, size, w, h) < 0 || *w > max_w || *h > max_h)
        return NULL;
    rgba = malloc((size_t)*w * *h * 4);
    work = malloc((size_t)(*w * 8 + 1) * *h);
    if (!rgba || !work || png_decode(png, size, rgba, *w * 4, work, (uint32_t)(*w * 8 + 1) * *h) < 0) {
        free(rgba);
        rgba = NULL;
    }
    free(work);
    return rgba;
}

typedef struct list_ctx {
    lib_disc *discs;
    int count, cap;
    const char *dir;
    int depth;                       /* subfolders below the listed folder */
    int group;                       /* Folders: Grouped: a subfolder with discs is one entry */
} list_ctx;

/* Movies sorted in folders (by genre, by country, then by decade) are found down to three
   levels below each library folder. macOS app bundles are folders too; they hold no movies. */
#define LIB_DEPTH 3

static int is_bundle(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && strcmp(name + n - 4, ".app") == 0;
}

static const char *file_name(const char *path)
{
    /* after the last '/', or '\\' on Windows */
    const char *slash = strrchr(path, '/'), *back = strrchr(path, '\\');
    if (back > slash)
        slash = back;
    return slash ? slash + 1 : path;
}

static lib_disc *add_entry(list_ctx *c, const char *name)
{
    if (c->count == c->cap) {
        int cap = c->cap ? c->cap * 2 : 64;
        lib_disc *more = realloc(c->discs, (size_t)cap * sizeof(*more));
        if (!more) {
            plat_log("library: no memory for %s/%s\n", c->dir, name);
            return NULL;
        }
        c->discs = more;
        c->cap = cap;
    }
    memset(&c->discs[c->count], 0, sizeof(c->discs[0]));
    snprintf(c->discs[c->count].path, sizeof(c->discs[0].path), "%s/%s", c->dir, name);
    return &c->discs[c->count++];
}

static void on_entry(void *user, const char *name, int is_dir)
{
    list_ctx *c = (list_ctx *)user;
    size_t n = strlen(name);

    if (is_dir) {
        char sub[512];
        const char *dir = c->dir;
        lib_disc *f;
        if (c->depth >= LIB_DEPTH || is_bundle(name) || snprintf(sub, sizeof(sub), "%s/%s", dir, name) >= (int)sizeof(sub))
            return;
        if (c->group) {
            /* one entry for the folder, opened with ✕; a folder without discs is left out */
            if (library_has_discs(sub) && (f = add_entry(c, name)) != NULL)
                f->folder = 1;
            return;
        }
        c->dir = sub;
        c->depth++;
        plat_list_dir(sub, on_entry, c);
        c->depth--;
        c->dir = dir;
        return;
    }
    if (n <= 4 || !image_name_supported(name)) {
        plat_log("library: skipped %s/%s\n", c->dir, name);
        return;
    }
    /* The same file in two folders shows once; resume data is keyed by the file name. */
    for (int i = 0; i < c->count; i++)
        if (!c->discs[i].folder && strcmp(file_name(c->discs[i].path), name) == 0)
            return;
    add_entry(c, name);
}

/* The name a disc sorts by: its file name without leading spaces and punctuation ("...As
   If") and without a leading "The ", "A " or "An ", so "The Matrix" sorts with "Matrix
   Revolutions, The". */
static const char *sort_name(const char *name)
{
    static const char *const articles[] = {"the ", "a ", "an "};

    while (*name && !((*name >= '0' && *name <= '9') || ((*name | 0x20) >= 'a' && (*name | 0x20) <= 'z')) &&
           (unsigned char)*name < 0x80)
        name++;
    for (unsigned i = 0; i < sizeof(articles) / sizeof(articles[0]); i++) {
        size_t n = strlen(articles[i]), k = 0;
        while (k < n && (name[k] | 0x20) == articles[i][k])
            k++;
        if (k == n && name[n])
            return name + n;
    }
    return name;
}

/* The letter a disc is listed under: A to Z, or # for a digit or anything else. */
static char disc_letter(const lib_disc *d)
{
    char c = (char)(*sort_name(file_name(d->path)) | 0x20);
    return c >= 'a' && c <= 'z' ? (char)(c - 0x20) : '#';
}

static int compare_discs(const void *a, const void *b)
{
    const lib_disc *da = a, *db = b;
    char la = disc_letter(da), lb = disc_letter(db);
    const char *sa = sort_name(file_name(da->path)), *sb = sort_name(file_name(db->path));
    const char *ea = strrchr(sa, '.'), *eb = strrchr(sb, '.');   /* the extension does not count */

    if (la != lb)
        return la == '#' ? -1 : lb == '#' ? 1 : la - lb;
    if (!ea)
        ea = sa + strlen(sa);
    if (!eb)
        eb = sb + strlen(sb);
    for (; sa < ea && sb < eb; sa++, sb++) {
        int ca = *sa >= 'A' && *sa <= 'Z' ? *sa | 0x20 : (unsigned char)*sa;
        int cb = *sb >= 'A' && *sb <= 'Z' ? *sb | 0x20 : (unsigned char)*sb;
        if (ca != cb)
            return ca - cb;
    }
    if ((sa < ea) != (sb < eb))
        return sa < ea ? 1 : -1;
    return strcmp(file_name(da->path), file_name(db->path));
}

/* Reads the title and ICON0.PNG of every disc; the rest loads when a disc is selected. */
/* UMD-PG discs (interactive movies, like Summer Days) carry no flag of their own. They are
   UMD Video with menus whose scripts pick the next clip: many unnamed titles, none of which
   plays much of the disc's video (5 to 21% on the test discs, against 61 to 99% for the
   longest title of a movie disc, Jackass included). Such a disc only makes sense played
   through its menus. */
static int is_interactive(disc_file *d)
{
    iso_entry dir;
    umdv_playlist *pl;
    uint8_t *buf;
    uint32_t size;
    uint64_t longest = 0, total = 0;
    int named = 0, result = 0;

    if (iso_find(&d->vol, "UMD_VIDEO/RESOURCE", &dir) < 0 || !dir.is_dir)
        return 0;
    if ((buf = disc_read(d, "UMD_VIDEO/PLAYLIST.UMD", &size, 1024 * 1024)) == NULL)
        return 0;
    if ((pl = malloc(sizeof(umdv_playlist))) != NULL && umdv_playlist_parse(buf, size, pl) == 0) {
        for (int i = 0; i < pl->title_count; i++) {
            uint32_t len = umdv_title_length(pl, &pl->titles[i]);   /* Jackass plays 96 clips as one */
            if (len > longest)
                longest = len;
            named += pl->titles[i].name[0] != 0;
        }
        /* The disc's video: each clip once, by the longest part of it a title plays. */
        for (int i = 0; i < pl->item_count; i++) {
            uint32_t len = pl->items[i].end_pts - pl->items[i].start_pts;
            int seen = 0;
            for (int j = 0; j < pl->item_count && !seen; j++)
                seen = j != i && strcmp(pl->items[j].clip, pl->items[i].clip) == 0 &&
                       (pl->items[j].end_pts - pl->items[j].start_pts > len || (pl->items[j].end_pts - pl->items[j].start_pts == len && j < i));
            if (!seen)
                total += len;
        }
        result = pl->title_count >= 20 && named == 0 && longest * 3 < total;
    }
    free(pl);
    free(buf);
    return result;
}

static icon_video *parse_icon(const uint8_t *pmf, uint32_t size);
static void free_icon(icon_video *v);
static uint8_t *first_icon_frame(const uint8_t *pmf, uint32_t size, int *w, int *h);

static int file_end(void *user, const char *path, const iso_entry *e)
{
    uint32_t *end = user, last = e->lba + (e->size + 2047) / 2048;
    (void)path;
    if (!e->is_dir && last > *end)
        *end = last;
    return 0;
}

/* What the scan read of each disc (title, icon, flags), kept when a library closes so that
   opening a folder, or going back, does not read every disc again. Only one library is open
   at a time and its scan thread is the only one that reads or adds entries while it runs;
   library_close adds its discs after that thread has ended. Reload movies empties it. */
static lib_disc *info_cache;
static int info_count, info_cap;

static int info_find(const char *path)
{
    for (int i = 0; i < info_count; i++)
        if (strcmp(info_cache[i].path, path) == 0)
            return i;
    return -1;
}

/* Hands the disc's info, and its icon, to the cache. */
static void info_put(lib_disc *d)
{
    int i = info_find(d->path);

    if (i >= 0) {
        free(info_cache[i].icon0);
    } else {
        if (info_count == info_cap) {
            int cap = info_cap ? info_cap * 2 : 64;
            lib_disc *more = realloc(info_cache, (size_t)cap * sizeof(*more));
            if (!more) {
                free(d->icon0);
                d->icon0 = NULL;
                return;
            }
            info_cache = more;
            info_cap = cap;
        }
        i = info_count++;
    }
    info_cache[i] = *d;
    info_cache[i].icon_id = 0;   /* a new id for the GPU in the next library */
    d->icon0 = NULL;
}

/* Takes the disc's info, and its icon, from the cache: 1 if it was there. */
static int info_take(lib_disc *d)
{
    int i = info_find(d->path);

    if (i < 0)
        return 0;
    *d = info_cache[i];
    info_cache[i] = info_cache[--info_count];
    return 1;
}

static void info_clear(void)
{
    for (int i = 0; i < info_count; i++)
        free(info_cache[i].icon0);
    free(info_cache);
    info_cache = NULL;
    info_count = info_cap = 0;
}

static void read_disc_info(lib_disc *disc);

/* A folder's icon, 2 * ICON_W x 2 * ICON_H: a folder with a tab, its first disc's icon inside
   (or the app's backdrop), so a folder does not pass for a disc. */
#define FOLDER_TAB_W   104
#define FOLDER_TAB_H   16
#define FOLDER_MARGIN  10
static uint8_t *make_folder_icon(const uint8_t *cover, int cw, int ch)
{
    const uint32_t back = RGBA(196, 140, 44, 255), front = RGBA(240, 184, 72, 255);
    int w = 2 * ICON_W, h = 2 * ICON_H, top = FOLDER_TAB_H - 4;
    int ih = h - top - 2 * FOLDER_MARGIN, iw = cover ? ih * cw / ch : w - 2 * FOLDER_MARGIN;
    canvas c = {NULL, w, h, w * 4};

    if (!(c.rgba = calloc((size_t)w * h, 4)))
        return NULL;
    if (iw > w - 2 * FOLDER_MARGIN)
        iw = w - 2 * FOLDER_MARGIN;
    canvas_round_rect(&c, 0, 0, FOLDER_TAB_W, 2 * FOLDER_TAB_H, 8, back);   /* the tab, behind */
    canvas_round_rect(&c, 0, top, w, h - top, 12, front);
    if (cover)
        canvas_blit(&c, cover, cw, ch, cw * 4, (w - iw) / 2, top + FOLDER_MARGIN, iw, ih);
    else if (backdrop_rgba())
        canvas_blit(&c, backdrop_rgba(), BACKDROP_W, BACKDROP_H, BACKDROP_W * 4, (w - iw) / 2, top + FOLDER_MARGIN, iw, ih);
    return c.rgba;
}

/* A folder (Folders: Grouped): its name, how many discs it holds, and its first disc's icon. */
static void read_folder_info(lib_disc *folder)
{
    list_ctx ctx;

    snprintf(folder->title, sizeof(folder->title), "%.95s", file_name(folder->path));
    memset(&ctx, 0, sizeof(ctx));
    ctx.dir = folder->path;
    plat_list_dir(folder->path, on_entry, &ctx);
    folder->folder_count = ctx.count;
    if (ctx.count) {
        lib_disc *first = &ctx.discs[0];
        qsort(ctx.discs, (size_t)ctx.count, sizeof(ctx.discs[0]), compare_discs);
        read_disc_info(first);
        if ((folder->icon0 = make_folder_icon(first->icon0, first->icon_w, first->icon_h)) != NULL) {
            folder->icon_w = 2 * ICON_W;
            folder->icon_h = 2 * ICON_H;
        }
        info_put(first);             /* read already, for when the folder is opened */
    }
    free(ctx.discs);
}

static void read_disc_info(lib_disc *disc)
{
    disc_file d;
    uint8_t *buf;
    uint32_t size;

    if (info_take(disc))
        return;
    if (disc->folder) {
        read_folder_info(disc);
        return;
    }
    snprintf(disc->title, sizeof(disc->title), "%.95s", file_name(disc->path));
    if (strlen(disc->title) > 4 && disc->title[strlen(disc->title) - 4] == '.')
        disc->title[strlen(disc->title) - 4] = 0;   /* the file name, without .iso */
    if (disc_open(&d, disc->path) < 0)
        return;
    {
        /* A DVD: its volume name ("STAR_WARS_EPISODE_IV") as the title, and none of the UMD
           checks below. */
        iso_entry e;
        if (iso_find(&d.vol, "UMD_VIDEO", &e) < 0 && dvd_detect(&d.vol)) {
            disc->dvd = 1;
            if (d.vol.volume_id[0]) {
                snprintf(disc->title, sizeof(disc->title), "%s", d.vol.volume_id);
                for (char *c = disc->title; *c; c++)
                    if (*c == '_')
                        *c = ' ';
            }
            /* A DVD has no cover image: a picture from the film stands in. */
            if ((disc->icon0 = dvdplay_cover(&d.vol, 288, 160)) != NULL) {
                disc->icon_w = 288;
                disc->icon_h = 160;
            }
            plat_log("library: %s is a DVD\n", disc->title);
            plat_iso_close(&d.src);
            return;
        }
    }
    if ((buf = disc_read(&d, "UMD_VIDEO/PARAM.SFO", &size, 64 * 1024)) != NULL) {
        char title[96];
        if (sfo_get_string(buf, size, "TITLE", title, sizeof(title)) == 0 && title[0])
            snprintf(disc->title, sizeof(disc->title), "%s", title);
        free(buf);
    }
    if ((buf = disc_read(&d, "UMD_VIDEO/ICON0.PNG", &size, 256 * 1024)) != NULL) {
        disc->icon0 = decode_png(buf, size, &disc->icon_w, &disc->icon_h, 512, 512);
        free(buf);
    }
    /* Some discs have only the animated icon: its first frame stands in for the still one. */
    if (!disc->icon0 && (buf = disc_read(&d, "UMD_VIDEO/ICON1.PMF", &size, PMF_MAX)) != NULL) {
        disc->icon0 = first_icon_frame(buf, size, &disc->icon_w, &disc->icon_h);
        free(buf);
    }
    {
        /* A cut-short image (a bad dump or download) plays until the missing part, then
           waits for pictures that never come: say so in the library. */
        uint32_t end = 0;
        iso_walk(&d.vol, "UMD_VIDEO", file_end, &end);
        if (end > d.src.sector_count) {
            disc->incomplete = 1;
            plat_log("library: %s is incomplete: its files need %u sectors, the image has %u\n", disc->title,
                     end, d.src.sector_count);
        }
    }
    {
        iso_entry e;
        if (iso_find(&d.vol, "UMD_VIDEO/PLAYLIST.UMD", &e) < 0) {
            disc->no_movie = 1;
            plat_log("library: %s has no UMD_VIDEO/PLAYLIST.UMD: no movie to play\n", disc->title);
        }
    }
    disc->interactive = is_interactive(&d);
    if (disc->interactive)
        plat_log("library: %s is an interactive movie (UMD-PG)\n", disc->title);
    plat_iso_close(&d.src);
}

/* ---- ICON1.PMF: a PSMF header, then an MPEG program stream with H.264 ---- */

typedef struct mem_reader {
    const uint8_t *data;
    uint32_t size;
} mem_reader;

static int64_t read_mem(void *user, uint64_t off, void *dst, uint32_t len)
{
    mem_reader *m = (mem_reader *)user;
    if (off >= m->size)
        return 0;
    if (len > m->size - off)
        len = (uint32_t)(m->size - off);
    memcpy(dst, m->data + off, len);
    return len;
}

static void free_icon(icon_video *v)
{
    if (!v)
        return;
    free(v->es);
    free(v->aus);
    free(v);
}

/* The demuxer, parser, and timing state of one parse: too big for a thread's stack, and the
   worker and the scan thread both parse icons. */
typedef struct icon_parse {
    demux dmx;
    h264_parser parser;
    vtiming vt;
} icon_parse;

static icon_video *parse_icon_with(icon_parse *st, const uint8_t *pmf, uint32_t size)
{
    icon_video *v;
    mem_reader m;
    demux_unit u;
    uint32_t es_len = 0, offset;
    int resolved = 0, started = 0;
    uint64_t last = 0;

    if (size < 16 || memcmp(pmf, "PSMF", 4) != 0 || (offset = be32(pmf + 8)) >= size)
        return NULL;
    if (!(v = calloc(1, sizeof(*v))) || !(v->es = malloc(size)) || !(v->aus = malloc(AU_MAX * sizeof(icon_au)))) {
        free_icon(v);
        return NULL;
    }
    m.data = pmf + offset;
    m.size = size - offset;
    demux_init(&st->dmx, read_mem, &m);
    demux_select_mask(&st->dmx, 0, 0);
    h264_parser_init(&st->parser);
    while (demux_next(&st->dmx, &u) > 0 && v->au_count < AU_MAX) {
        h264_au_info info;
        if (u.type != DEMUX_VIDEO || h264_parse_au(&st->parser, u.data, u.size, &info) < 0)
            continue;
        if (!started) {
            if (!st->parser.sps.valid || !st->parser.pps_size)
                continue;
            vtiming_reset(&st->vt, &st->parser.sps);
            started = 1;
        }
        memcpy(v->es + es_len, u.data, u.size);
        v->aus[v->au_count].off = es_len;
        v->aus[v->au_count].size = u.size;
        v->aus[v->au_count].pts = PS_NO_TS;
        es_len += u.size;
        vtiming_push(&st->vt, &info, u.pts);
        v->au_count++;
        /* Collect times while their entries are still in the timing window. */
        for (uint64_t pts; resolved < v->au_count && vtiming_get(&st->vt, (uint32_t)resolved, &pts) != 0; resolved++)
            if (vtiming_get(&st->vt, (uint32_t)resolved, &pts) > 0)
                v->aus[resolved].pts = pts;
    }
    demux_free(&st->dmx);
    if (!started || v->au_count == 0) {
        free_icon(v);
        return NULL;
    }
    /* The last few never settle: continue them one frame apart. */
    for (int i = 0; i < v->au_count; i++) {
        if (v->aus[i].pts == PS_NO_TS)
            v->aus[i].pts = last + 3003;
        last = v->aus[i].pts;
    }
    v->first_pts = UINT64_MAX;
    for (int i = 0; i < v->au_count; i++)
        if (v->aus[i].pts < v->first_pts)
            v->first_pts = v->aus[i].pts;
    for (int i = 0; i < v->au_count; i++)
        if (v->aus[i].pts - v->first_pts + 3003 > v->loop_len)
            v->loop_len = v->aus[i].pts - v->first_pts + 3003;
    v->sps = st->parser.sps;
    memcpy(v->sps_nal, st->parser.sps_nal, st->parser.sps_size);
    memcpy(v->pps_nal, st->parser.pps_nal, st->parser.pps_size);
    v->sps_size = st->parser.sps_size;
    v->pps_size = st->parser.pps_size;
    return v;
}

static icon_video *parse_icon(const uint8_t *pmf, uint32_t size)
{
    icon_parse *st = malloc(sizeof(*st));
    icon_video *v = st ? parse_icon_with(st, pmf, size) : NULL;
    free(st);
    return v;
}

#define ICON_FRAMES_MAX 60           /* frames looked at for a still icon: 2 s */
#define ICON_LUMA_MIN   48           /* mean Y of a frame that is not a fade from black */

static int mean_luma(const h264dec_frame *f)
{
    uint64_t sum = 0;
    for (int y = 0; y < f->height; y++)
        for (int x = 0; x < f->width; x++)
            sum += f->plane[0][(size_t)y * (size_t)f->stride[0] + (size_t)x];
    return (int)(sum / ((uint64_t)f->width * (uint64_t)f->height));
}

/* Keeps the frame as RGBA if it is brighter than the one kept so far. */
static void keep_brighter(const h264dec_frame *f, uint8_t **rgba, int *best, int *w, int *h)
{
    int luma = mean_luma(f);
    uint8_t *out;

    if (luma <= *best || f->width <= 0 || f->height <= 0 ||
        (out = malloc((size_t)f->width * (size_t)f->height * 4)) == NULL)
        return;
    yuv420_to_bgra(f->plane, f->stride, f->width, f->height, out, f->width * 4);
    for (size_t k = 0; k < (size_t)f->width * (size_t)f->height * 4; k += 4) {   /* BGRA to RGBA */
        uint8_t b = out[k];
        out[k] = out[k + 2];
        out[k + 2] = b;
    }
    free(*rgba);
    *rgba = out;
    *best = luma;
    *w = f->width;
    *h = f->height;
}

/* A still picture from ICON1.PMF, decoded in software (the platform's decoder may be busy with
   the selected disc's icon): the first frame that is not dark, as many icons fade in from
   black, or the brightest of the first two seconds. */
static uint8_t *first_icon_frame(const uint8_t *pmf, uint32_t size, int *w, int *h)
{
    icon_video *v = parse_icon(pmf, size);
    h264dec *dec = v ? h264dec_open() : NULL;
    h264dec_frame f;
    uint8_t *rgba = NULL;
    int best = -1, seen = 0;

    for (int i = 0; dec && i < v->au_count && seen < ICON_FRAMES_MAX && best < ICON_LUMA_MIN; i++) {
        if (h264dec_decode(dec, v->es + v->aus[i].off, v->aus[i].size, (uint64_t)i) < 0)
            break;
        while (best < ICON_LUMA_MIN && h264dec_output(dec, &f)) {
            keep_brighter(&f, &rgba, &best, w, h);
            seen++;
        }
    }
    if (dec && best < ICON_LUMA_MIN) {
        h264dec_flush(dec);
        while (seen++ < ICON_FRAMES_MAX && h264dec_output(dec, &f))
            keep_brighter(&f, &rgba, &best, w, h);
    }
    if (dec)
        h264dec_close(dec);
    if (v)
        free_icon(v);
    return rgba;
}

/* PIC1.PNG scaled to the screen, darkened a little, opaque. */
static uint8_t *make_background(const uint8_t *png, uint32_t size)
{
    int w, h;
    uint8_t *pic = decode_png(png, size, &w, &h, PIC_MAX_W, PIC_MAX_H), *bg;
    canvas c;

    if (!pic)
        return NULL;
    if ((bg = malloc(UI_W * UI_BASE_H * 4)) != NULL) {
        c.rgba = bg;
        c.w = UI_W;
        c.h = UI_BASE_H;
        c.stride = UI_W * 4;
        canvas_rect(&c, 0, 0, UI_W, UI_BASE_H, RGBA(0, 0, 0, 255));
        canvas_blit(&c, pic, w, h, w * 4, 0, 0, UI_W, UI_BASE_H);
        for (int i = 0; i < UI_W * UI_BASE_H; i++)
            bg[i * 4 + 3] = 255;
        canvas_darken(&c, 0, 0, UI_W, UI_BASE_H, 215);
    }
    free(pic);
    return bg;
}

/* ---- SND0.AT3: RIFF WAVE with ATRAC3plus frames of block_align bytes ---- */

/* Points the sound at at3 (lock held), or at silence when at3 is NULL or unusable. */
static void set_sound(library *l, const uint8_t *at3, uint32_t size)
{
    uint32_t o = 12, block = 0, data = 0, frames = 0;
    int channels = 0, rate = 0;

    l->snd = NULL;
    if (!at3 || size < 12 || memcmp(at3, "RIFF", 4) != 0 || memcmp(at3 + 8, "WAVE", 4) != 0)
        return;
    while (o + 8 <= size) {
        uint32_t len = le32(at3 + o + 4);
        if (o + 8 + len > size)
            len = size - o - 8;
        if (memcmp(at3 + o, "fmt ", 4) == 0 && len >= 16) {
            channels = (int)le16(at3 + o + 10);
            rate = (int)le32(at3 + o + 12);
            block = le16(at3 + o + 20);
        } else if (memcmp(at3 + o, "data", 4) == 0 && block) {
            data = o + 8;
            frames = len / block;
        }
        o += 8 + len + (len & 1);
    }
    if (!frames || (channels != 1 && channels != 2) || at3p_init(l->at3p, channels) < 0)
        return;
    l->snd = at3;
    l->snd_data = data;
    l->snd_frames = frames;
    l->snd_block = block;
    l->snd_channels = channels;
    l->snd_rate = rate;
    l->snd_pos = 0;
    l->pcm_len = l->pcm_pos = 0;
}

static void sound_fill(void *user, int16_t *out, int frames)
{
    library *l = (library *)user;
    float *planes[2] = {l->left, l->right};

    plat_mutex_lock(l->lock);
    while (frames > 0) {
        int n;
        if (!l->snd) {
            memset(out, 0, (size_t)frames * 4);
            break;
        }
        if (l->pcm_pos == l->pcm_len) {
            const uint8_t *f = l->snd + l->snd_data + (size_t)l->snd_pos * l->snd_block;
            if (at3p_decode(l->at3p, f, l->snd_block, planes) < 0) {
                memset(l->left, 0, sizeof(l->left));
                memset(l->right, 0, sizeof(l->right));
            }
            if (l->snd_channels == 1)
                memcpy(l->right, l->left, sizeof(l->left));
            at3p_to_s16(planes, 2, l->pcm);
            l->pcm_len = AT3P_FRAME_SAMPLES;
            l->pcm_pos = 0;
            l->snd_pos = (l->snd_pos + 1) % l->snd_frames;   /* loop */
        }
        n = l->pcm_len - l->pcm_pos < frames ? l->pcm_len - l->pcm_pos : frames;
        memcpy(out, l->pcm + l->pcm_pos * 2, (size_t)n * 4);
        l->pcm_pos += n;
        out += n * 2;
        frames -= n;
    }
    plat_mutex_unlock(l->lock);
}

/* ---- the media cache ---- */

static media *find_media(library *l, int disc)
{
    for (int i = 0; i < CACHE_N; i++)
        if (l->cache[i].disc == disc && l->cache[i].state != MEDIA_EMPTY)
            return &l->cache[i];
    return NULL;
}

static uint32_t lib_id(void);

static void free_media(media *m)
{
    free(m->bg);
    free(m->pic0);
    free_icon(m->icon);
    free(m->snd);
    memset(m, 0, sizeof(*m));
    m->disc = -1;
}

/* Reads and prepares one disc's media (no lock held: the disc has its own file handle). */
static void read_media(const lib_disc *disc, media *m)
{
    disc_file d;
    uint8_t *buf;
    uint32_t size;

    if (disc->folder || disc_open(&d, disc->path) < 0)
        return;
    if ((buf = disc_read(&d, "UMD_VIDEO/PIC1.PNG", &size, 2 * 1024 * 1024)) != NULL) {
        m->bg = make_background(buf, size);
        free(buf);
    }
    /* The title image the PSP draws over PIC1 beside the selected disc: Bobbito's Basics to
       Boogie and Jamie Foxx keep their titles out of PIC1 and put them here. */
    if ((buf = disc_read(&d, "UMD_VIDEO/PIC0.PNG", &size, 512 * 1024)) != NULL) {
        m->pic0 = decode_png(buf, size, &m->pic0_w, &m->pic0_h, 512, 512);
        free(buf);
    }
    if ((buf = disc_read(&d, "UMD_VIDEO/ICON1.PMF", &size, PMF_MAX)) != NULL) {
        m->icon = parse_icon(buf, size);
        free(buf);
    }
    m->snd = disc_read(&d, "UMD_VIDEO/SND0.AT3", &m->snd_size, SND_MAX);
    plat_iso_close(&d.src);
}

/* Prepares the selected disc first, then its neighbours, into free or least recently used slots. */
static void worker_main(void *user)
{
    static const int order[5] = {0, 1, -1, 2, -2};
    library *l = (library *)user;

    plat_mutex_lock(l->cache_lock);
    while (!l->worker_quit) {
        int target = -1, slot = -1;
        media ready;

        if (!l->worker_paused)
            for (int k = 0; k < 5 && target < 0; k++) {
                int d = l->want_sel + order[k];
                if (d >= 0 && d < l->count && !find_media(l, d))
                    target = d;
            }
        if (target >= 0) {
            for (int i = 0; i < CACHE_N; i++) {
                media *m = &l->cache[i];
                int near = m->disc >= l->want_sel - 2 && m->disc <= l->want_sel + 2;
                if (m->state == MEDIA_EMPTY) {
                    slot = i;
                    break;
                }
                if (m->state == MEDIA_READY && m->disc != l->loaded && !near &&
                    (slot < 0 || m->used < l->cache[slot].used))
                    slot = i;
            }
        }
        if (slot < 0) {
            plat_cond_wait(l->cache_cond, l->cache_lock);
            continue;
        }
        free_media(&l->cache[slot]);
        l->cache[slot].disc = target;
        l->cache[slot].state = MEDIA_LOADING;
        plat_mutex_unlock(l->cache_lock);

        memset(&ready, 0, sizeof(ready));
        read_media(&l->discs[target], &ready);

        plat_mutex_lock(l->cache_lock);
        ready.disc = target;
        ready.state = MEDIA_READY;
        ready.used = ++l->use_clock;
        l->cache[slot] = ready;
    }
    plat_mutex_unlock(l->cache_lock);
}

static void tell_worker(library *l, int paused)
{
    plat_mutex_lock(l->cache_lock);
    l->want_sel = l->sel;
    l->worker_paused = paused;
    l->sheet_stop = paused || l->sheet_quit;
    plat_cond_broadcast(l->cache_cond);
    plat_mutex_unlock(l->cache_lock);
}

/* Reads each disc's resume point for the progress mark under its icon. */
static void load_resume_mark(lib_disc *d)
{
    resume_entry e;
    static char state[4096];

    d->resume_disc = settings_get()->start_disc || d->interactive;
    if (d->resume_disc) {
        d->has_resume = disc_state_load(file_name(d->path), state, sizeof(state)) == 0;
        return;
    }
    d->has_resume = resume_load(file_name(d->path), &e) == 0 && e.pos > e.start && e.pos > 0;
    d->resume_pos = e.pos;
    d->resume_start = e.start;
    d->resume_end = e.end;
}

static void load_resume_marks(library *l)
{
    for (int i = 0; i < l->count; i++)
        load_resume_mark(&l->discs[i]);
    l->marks_stale = 0;
}

static void format_time(char *out, size_t size, uint64_t ticks)
{
    unsigned s = (unsigned)(ticks / 90000);
    snprintf(out, size, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
}

/* The title on up to two lines of max_w pixels, broken at a space; a second line that is still
   too long ends with "...". Returns the number of lines. */
static int wrap_title(const char *s, char *l1, char *l2, int size, int max_w)
{
    const char *rest;
    int n;

    canvas_text_fit(l1, size, s, 2, max_w);
    l2[0] = 0;
    n = (int)strlen(l1);
    if (!s[n])
        return 1;
    if (s[n] != ' ') {                       /* back up to the last space, if the line keeps a third */
        char *sp = strrchr(l1, ' ');
        if (sp && canvas_text_width(sp, 2) * 3 <= canvas_text_width(l1, 2) * 2) {
            *sp = 0;
            n = (int)(sp - l1);
        }
    }
    l1[n] = 0;
    while (n > 0 && l1[n - 1] == ' ')
        l1[--n] = 0;
    for (rest = s + n; *rest == ' '; rest++)
        ;
    canvas_text_fit(l2, size, rest, 2, max_w);
    if (rest[strlen(l2)]) {
        canvas_text_fit(l2, size - 3, rest, 2, max_w - canvas_text_width("...", 2));
        n = (int)strlen(l2);
        while (n > 0 && l2[n - 1] == ' ')
            l2[--n] = 0;
        strcat(l2, "...");
    }
    return 2;
}

/* Right of the selected icon, while △ has it on: the disc's title and, for a disc with a saved
   position, how far it was played with × to resume and □ to start over. */
static void draw_info(library *l)
{
    const lib_disc *d = &l->discs[l->sel];
    canvas *c = &l->ui;
    int x = PANEL_X + 16, y = BIG_Y, tx = x + 2 * ICON_SIZE + 8, w = 300;
    char title[96], title2[96], at[16], total[16], line[48];
    int bw = osd_button_width(ICON_BUTTON_CROSS, 2), lines;
    /* A disc with no icon and no PIC0 (Monster Hunter Portable Rookie's Guide) would show only
       the backdrop: its title stands beside the icon, as the Select panel shows it. */
    int bare = !d->icon0 && !l->icon && !l->pic0 && !l->settings_open;

    if (d->folder) {
        /* always named, so it does not pass for its first disc */
        int ty;
        if (l->settings_open)
            return;
        lines = wrap_title(d->title, title, title2, sizeof(title), PANEL_W - 32);
        ty = y + ICON_H - 8 - (lines - 1) * 11 - 14;
        canvas_round_darken(c, PANEL_X, BIG_Y, PANEL_W, 2 * ICON_H, BIG_R, 90);
        canvas_text(c, x, ty, 2, RGBA(255, 255, 255, 255), title);
        if (lines > 1)
            canvas_text(c, x, ty + 22, 2, RGBA(255, 255, 255, 255), title2);
        snprintf(line, sizeof(line), "Folder: %d movie%s", d->folder_count, d->folder_count == 1 ? "" : "s");
        canvas_text(c, x, ty + lines * 22 + 6, 2, TEXT_DIM, line);
        return;
    }
    if (!l->show_info && !bare)
        return;
    if (!l->show_info) {
        lines = wrap_title(d->title, title, title2, sizeof(title), PANEL_W - 32);
        canvas_round_darken(c, PANEL_X, BIG_Y, PANEL_W, 2 * ICON_H, BIG_R, 90);
        canvas_text(c, x, y + ICON_H - 8 - (lines - 1) * 11, 2, RGBA(255, 255, 255, 255), title);
        if (lines > 1)
            canvas_text(c, x, y + ICON_H - 8 - (lines - 1) * 11 + 22, 2, RGBA(255, 255, 255, 255), title2);
        return;
    }
    if (d->no_movie)
        canvas_text(&l->ui, x, y + 2 * ICON_H - 16, 1, RGBA(255, 120, 100, 255),
                    "No movie in this image: PLAYLIST.UMD is missing");
    else if (d->incomplete)
        canvas_text(&l->ui, x, y + 2 * ICON_H - 16, 1, RGBA(255, 120, 100, 255),
                    "Incomplete image: some videos are missing");
    if (osd_button_width(ICON_BUTTON_SQUARE, 2) > bw)
        bw = osd_button_width(ICON_BUTTON_SQUARE, 2);
    tx = x + bw + 8;
    lines = wrap_title(d->title, title, title2, sizeof(title), PANEL_W - 32);
    canvas_round_darken(c, PANEL_X, BIG_Y, PANEL_W, 2 * ICON_H, BIG_R, 90);   /* as tall as the icon */
    if (!d->has_resume) {
        /* centred: lines 22 pixels apart, a little more before the UMD-PG line */
        int ty = y + ICON_H - 8 - (lines - 1) * 11 - (d->interactive ? 14 : 0);
        canvas_text(c, x, ty, 2, RGBA(255, 255, 255, 255), title);
        if (lines > 1)
            canvas_text(c, x, ty + 22, 2, RGBA(255, 255, 255, 255), title2);
        if (d->interactive)
            canvas_text(c, x, ty + lines * 22 + 6, 2, TEXT_DIM, "Interactive movie (UMD-PG)");
        return;
    }
    format_time(at, sizeof(at), d->resume_pos - d->resume_start);
    canvas_text(c, x, lines > 1 ? y + 4 : y + 18, 2, RGBA(255, 255, 255, 255), title);
    if (lines > 1)
        canvas_text(c, x, y + 26, 2, RGBA(255, 255, 255, 255), title2);
    osd_button(c, x, y + 46, 2, ICON_BUTTON_CROSS);
    if (d->resume_disc) {
        snprintf(line, sizeof(line), "Continue where you left off");
    } else if (d->resume_end > d->resume_start) {
        uint64_t len = d->resume_end - d->resume_start, done = d->resume_pos - d->resume_start;
        int fill = done >= len ? w : (int)(done * (uint64_t)w / len);
        format_time(total, sizeof(total), len);
        snprintf(line, sizeof(line), "Resume at %s of %s", at, total);
        canvas_rect(c, tx, y + 84, w, 6, RGBA(70, 80, 100, 255));
        canvas_rect(c, tx, y + 84, fill, 6, RGBA(255, 255, 255, 230));
    } else {
        snprintf(line, sizeof(line), "Resume at %s", at);
    }
    /* A wide key name ("Space") leaves less room: the short form, the bar shows the rest. */
    if (canvas_text_width(line, 2) > PANEL_X + PANEL_W - 16 - tx) {
        if (d->resume_disc)
            snprintf(line, sizeof(line), "Continue");
        else
            snprintf(line, sizeof(line), "Resume at %s", at);
    }
    canvas_text(c, tx, y + 54, 2, RGBA(255, 255, 255, 255), line);
    osd_button(c, x, y + 106, 2, ICON_BUTTON_SQUARE);
    canvas_text(c, tx, y + 114, 2, TEXT_DIM, "Play from Beginning");
}

/* ---- the disc on screen ---- */

static void drop_frames(library *l)
{
    for (int i = 0; i < l->frame_count; i++)
        plat_frame_release(l->frames[i].frame);
    l->frame_count = 0;
    plat_frame_release(l->shown);
    l->shown = NULL;
}

/* Stops showing the current disc's media; the decoder and sound port stay open. */
static void clear_media(library *l)
{
    drop_frames(l);
    l->icon = NULL;
    l->bg = NULL;
    l->pic0 = NULL;
    plat_mutex_lock(l->lock);
    l->snd = NULL;
    plat_mutex_unlock(l->lock);
    plat_mutex_lock(l->cache_lock);
    l->loaded = -1;
    plat_mutex_unlock(l->cache_lock);
}

/* Closes the decoder and the sound port: before a movie plays or on close. */
static void release_devices(library *l)
{
    clear_media(l);
    if (l->video) {
        plat_video_close(l->video);
        l->video = NULL;
    }
    if (l->audio_open) {
        plat_audio_close();
        l->audio_open = 0;
    }
}

/* Starts the selected disc's media if the worker has it ready. All the heavy work is done,
   so this is quick: point at the background, flush the decoder, and switch the sound. */
static int load_media(library *l)
{
    media *m;
    const icon_video *icon;
    uint64_t t0 = plat_time_us();

    plat_mutex_lock(l->cache_lock);
    m = find_media(l, l->sel);
    if (!m || m->state != MEDIA_READY) {
        plat_mutex_unlock(l->cache_lock);
        return 0;
    }
    l->loaded = l->sel;              /* from now on the worker keeps this entry */
    m->used = ++l->use_clock;
    plat_mutex_unlock(l->cache_lock);

    l->ui_dirty = 1;
    l->bg = m->bg;
    l->pic0 = m->pic0;
    /* The GPU's copies stay with the cache entry: back on a disc, nothing is copied again. */
    if (m->bg && !m->bg_id)
        m->bg_id = lib_id();
    if (m->pic0 && !m->pic0_id)
        m->pic0_id = lib_id();
    l->bg_id = m->bg_id;
    l->pic0_id = m->pic0_id;
    l->pic0_w = m->pic0_w;
    l->pic0_h = m->pic0_h;
    icon = m->icon;
    if (icon && l->video && (l->video_w != icon->sps.width || l->video_h != icon->sps.height)) {
        plat_video_close(l->video);
        l->video = NULL;
    }
    if (icon && !l->video) {
        plat_video_config cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.width = icon->sps.width;
        cfg.height = icon->sps.height;
        cfg.sps = icon->sps_nal;
        cfg.sps_size = icon->sps_size;
        cfg.pps = icon->pps_nal;
        cfg.pps_size = icon->pps_size;
        l->video = plat_video_open(&cfg);
        l->video_w = icon->sps.width;
        l->video_h = icon->sps.height;
    } else if (icon) {
        plat_video_flush(l->video);
    }
    l->icon = l->video ? icon : NULL;
    l->au_next = 0;
    l->loop_us = plat_time_us();
    l->last_t = 0;
    l->clk_raw = 0;

    plat_mutex_lock(l->lock);
    set_sound(l, m->snd, m->snd_size);
    plat_mutex_unlock(l->lock);
    if (l->snd && l->audio_open && l->audio_rate != l->snd_rate) {
        plat_audio_close();
        l->audio_open = 0;
    }
    if (l->snd && !l->audio_open && plat_audio_open(l->snd_rate, sound_fill, l) == 0) {
        l->audio_open = 1;
        l->audio_rate = l->snd_rate;
    }
    l->snd_start = l->audio_open ? plat_audio_played() : 0;
    plat_log("library: disc %d shown in %.1f ms\n", l->sel, (plat_time_us() - t0) / 1000.0);
    return 1;
}

/* ---- drawing ---- */

/* A disc's 16:9 picture on a taller canvas: whole, in the middle, where its art leaves room for
   the icon, and fading at its top and bottom into a blurred copy that covers the canvas. */
#define BLUR_W 32
#define BLUR_H 18
#define FADE   56

static void tall_background(library *l, const uint8_t *bg)
{
    static float small[BLUR_H][BLUR_W][3];
    int bw = UI_W / BLUR_W, bh = UI_BASE_H / BLUR_H;
    float zoom = (float)UI_BASE_H / (float)UI_H;       /* the copy's rows and columns per canvas pixel */

    for (int y = 0; y < BLUR_H; y++)
        for (int x = 0; x < BLUR_W; x++) {
            int sum[3] = {0, 0, 0}, n = 0;
            for (int v = 0; v < bh; v += 2)
                for (int u = 0; u < bw; u += 2, n++)
                    for (int k = 0; k < 3; k++)
                        sum[k] += bg[((size_t)(y * bh + v) * UI_W + (size_t)(x * bw + u)) * 4 + k];
            for (int k = 0; k < 3; k++)
                small[y][x][k] = (float)sum[k] / (float)n * 0.5f;   /* darker: the name and the hints go on it */
        }
    for (int y = 0; y < UI_H; y++) {
        uint8_t *o = l->ui.rgba + (size_t)y * UI_W * 4;
        int from = y - UI_OFF, edge = from < UI_BASE_H - 1 - from ? from : UI_BASE_H - 1 - from;
        const uint8_t *in = edge >= 0 ? bg + (size_t)from * UI_W * 4 : NULL;
        float keep = edge < 0 ? 0 : edge >= FADE ? 1 : (float)edge / FADE;
        float fy = (float)y * zoom / (float)bh - 0.5f, wy;
        int y0;
        if (keep >= 1) {
            memcpy(o, in, UI_W * 4);
            continue;
        }
        fy = fy < 0 ? 0 : fy > BLUR_H - 1.001f ? BLUR_H - 1.001f : fy;
        y0 = (int)fy;
        wy = fy - (float)y0;
        for (int x = 0; x < UI_W; x++, o += 4) {
            float fx = (UI_W / 2 + (float)(x - UI_W / 2) * zoom) / (float)bw - 0.5f, wx;
            int x0;
            fx = fx < 0 ? 0 : fx > BLUR_W - 1.001f ? BLUR_W - 1.001f : fx;
            x0 = (int)fx;
            wx = fx - (float)x0;
            for (int k = 0; k < 3; k++) {
                float a = small[y0][x0][k] * (1 - wx) + small[y0][x0 + 1][k] * wx;
                float b = small[y0 + 1][x0][k] * (1 - wx) + small[y0 + 1][x0 + 1][k] * wx;
                float c = a * (1 - wy) + b * wy;
                o[k] = (uint8_t)(in ? c + ((float)in[x * 4 + k] - c) * keep : c);
            }
            o[3] = 255;
        }
    }
}

/* The disc's PIC1, or the app's backdrop for discs without one. */
static void draw_background(library *l)
{
    const uint8_t *bg = l->bg ? l->bg : backdrop_rgba();

    if (bg) {
        if (UI_H == UI_BASE_H)
            memcpy(l->ui.rgba, bg, UI_W * UI_BASE_H * 4);
        else if (l->bg)
            tall_background(l, bg);
        else
            ui_strips(l->ui.rgba, UI_H, bg);
        return;
    }
    for (int y = 0; y < UI_H; y++)
        canvas_rect(&l->ui, 0, y, UI_W, 1, RGBA(12 + y * 20 / UI_H, 18 + y * 30 / UI_H, 40 + y * 60 / UI_H, 255));
}

/* Fills the area outside the selected icon's rounded corners. PIC1 backgrounds often have a
   placeholder box exactly where the icon goes, so the corners take the background mirrored
   from just above or below the icon rather than what is behind them. */
static void fill_icon_corners(library *l)
{
    const uint8_t *bg = l->bg ? l->bg : backdrop_rgba();
    int h = 2 * ICON_H;

    if (!bg)
        return;
    for (int yy = 0; yy < h; yy++) {
        int in = canvas_round_inset(BIG_R, h, yy);
        int src = yy < h / 2 ? BIG_Y - 1 - yy : BIG_Y + h + (h - 1 - yy);
        const uint8_t *row = UI_OFF ? l->ui.rgba + (size_t)src * UI_W * 4 : bg + (size_t)src * UI_W * 4;
        if (!in)
            continue;
        for (int side = 0; side < 2; side++) {
            int x = side ? BIG_X + 2 * ICON_W - in : BIG_X;
            memcpy(l->ui.rgba + ((size_t)(BIG_Y + yy) * UI_W + x) * 4, row + (size_t)x * 4, (size_t)in * 4);
        }
    }
}

/* ---- the settings panel (△) ---- */

enum { SET_START, SET_SCREEN, SET_AUDIO, SET_SUBS, SET_FOLDERS, SET_SHEETS, SET_LOGS, SET_SKIP, SET_RELOAD, SET_ROWS };

static int lang_index(const char *code)
{
    for (int i = 0; i < LANG_CHOICES; i++)
        if (strcmp(lang_choices[i], code) == 0)
            return i;
    return -1;
}

static void settings_input(library *l, uint32_t pressed)
{
    app_settings *s = settings_get();
    int dir = (pressed & PLAT_BTN_RIGHT) ? 1 : (pressed & PLAT_BTN_LEFT) ? -1 : 0;

    if (pressed & (PLAT_BTN_CIRCLE | PLAT_BTN_TRIANGLE)) {
        l->settings_open = 0;
        l->ui_dirty = 1;
        l->marks_stale = 1;           /* "Start with" decides which resume point a disc shows */
        if (l->regroup)
            l->reload = LIB_REGROUP;  /* list the folders again, grouped or not */
        settings_save();
        return;
    }
    if ((pressed & PLAT_BTN_CROSS) && l->settings_row == SET_RELOAD) {
        l->settings_open = 0;
        l->reload = LIB_RELOAD;
        settings_save();
        return;
    }
    if (pressed & PLAT_BTN_UP)
        l->settings_row = (l->settings_row + SET_ROWS - 1) % SET_ROWS;
    if (pressed & PLAT_BTN_DOWN)
        l->settings_row = (l->settings_row + 1) % SET_ROWS;
    if (dir && l->settings_row == SET_START) {
        s->start_disc = !s->start_disc;
    } else if (dir && l->settings_row == SET_SCREEN) {
        s->screen = (s->screen + dir + SCREEN_MODES) % SCREEN_MODES;
    } else if (dir && l->settings_row == SET_AUDIO) {
        int i = lang_index(s->audio);
        i = i < 0 ? 0 : (i + dir + LANG_CHOICES) % LANG_CHOICES;
        snprintf(s->audio, sizeof(s->audio), "%s", lang_choices[i]);
    } else if (dir && l->settings_row == SET_SUBS) {
        /* Off, System, then each language. */
        int n = LANG_CHOICES + 2, i = strcmp(s->subs, SUBS_OFF) == 0 ? 0 : strcmp(s->subs, SUBS_SYSTEM) == 0 ? 1
                                                                       : 2 + lang_index(s->subs);
        if (i < 0 || i >= n)
            i = 1;
        i = (i + dir + n) % n;
        snprintf(s->subs, sizeof(s->subs), "%s", i == 0 ? SUBS_OFF : i == 1 ? SUBS_SYSTEM : lang_choices[i - 2]);
    } else if (dir && l->settings_row == SET_SHEETS) {
        s->info_sheets = !s->info_sheets;
        l->sheet_finished = 0;        /* on again: look for discs added since */
    } else if (dir && l->settings_row == SET_LOGS) {
        s->logs = !s->logs;
        plat_set_log_file(s->logs);
    } else if (dir && l->settings_row == SET_SKIP) {
        s->skip_clips = !s->skip_clips;
    } else if (dir && l->settings_row == SET_FOLDERS) {
        s->group_folders = !s->group_folders;
        l->regroup = !l->regroup;
    }
    if (pressed)
        l->ui_dirty = 1;
}

static void settings_view(const library *l, osd_view *vp)
{
    const app_settings *s = settings_get();
    osd_view v;
    char sys[3];

    memset(&v, 0, sizeof(v));
    v.menu_open = 1;
    v.row_count = SET_ROWS;
    v.compact = !plat_touch_ui();     /* a finger needs the taller rows */
    v.menu_row = l->settings_row;
    plat_language(sys);
    snprintf(v.header, sizeof(v.header), "SETTINGS");
    snprintf(v.subheader, sizeof(v.subheader), "For new discs. System: %s", lang_name(sys));
    v.rows[SET_START].icon = ICON_PLAY;
    snprintf(v.rows[SET_START].label, sizeof(v.rows[0].label), "Start with");
    snprintf(v.rows[SET_START].value, sizeof(v.rows[0].value), "%s", s->start_disc ? "Disc" : "Movie");
    v.rows[SET_SCREEN].icon = ICON_SCREEN;
    snprintf(v.rows[SET_SCREEN].label, sizeof(v.rows[0].label), "Screen");
    snprintf(v.rows[SET_SCREEN].value, sizeof(v.rows[0].value), "%s", screen_mode_name((screen_mode)s->screen));
    v.rows[SET_AUDIO].icon = ICON_AUDIO;
    snprintf(v.rows[SET_AUDIO].label, sizeof(v.rows[0].label), "Audio");
    snprintf(v.rows[SET_AUDIO].value, sizeof(v.rows[0].value), "%s", lang_name(s->audio));
    v.rows[SET_SUBS].icon = ICON_SUBTITLES;
    snprintf(v.rows[SET_SUBS].label, sizeof(v.rows[0].label), "Subtitles");
    snprintf(v.rows[SET_SUBS].value, sizeof(v.rows[0].value), "%s",
             strcmp(s->subs, SUBS_OFF) == 0 ? "Off" : strcmp(s->subs, SUBS_SYSTEM) == 0 ? "System" : lang_name(s->subs));
    v.rows[SET_FOLDERS].icon = ICON_CHAPTERS;
    snprintf(v.rows[SET_FOLDERS].label, sizeof(v.rows[0].label), "Folders");
    snprintf(v.rows[SET_FOLDERS].value, sizeof(v.rows[0].value), "%s", s->group_folders ? "Grouped" : "All movies");
    v.rows[SET_SHEETS].icon = ICON_CHAPTERS;
    snprintf(v.rows[SET_SHEETS].label, sizeof(v.rows[0].label), "Info sheets");
    snprintf(v.rows[SET_SHEETS].value, sizeof(v.rows[0].value), "%s", s->info_sheets ? "On" : "Off");
    v.rows[SET_LOGS].icon = ICON_CHAPTERS;
    snprintf(v.rows[SET_LOGS].label, sizeof(v.rows[0].label), "Logs");
    snprintf(v.rows[SET_LOGS].value, sizeof(v.rows[0].value), "%s", s->logs ? "On" : "Off");
    v.rows[SET_SKIP].icon = ICON_FORWARD;
    snprintf(v.rows[SET_SKIP].label, sizeof(v.rows[0].label), "Skip clips");
    snprintf(v.rows[SET_SKIP].value, sizeof(v.rows[0].value), "%s", s->skip_clips ? "On" : "Off");
    v.rows[SET_RELOAD].icon = ICON_PLAY;
    snprintf(v.rows[SET_RELOAD].label, sizeof(v.rows[0].label), "Reload movies");
    snprintf(v.rows[SET_RELOAD].value, sizeof(v.rows[0].value), "%s", "Go");
    *vp = v;
}

static void draw_settings(library *l)
{
    osd_view v;

    if (!l->settings_open)
        return;
    settings_view(l, &v);
    osd_draw_menu(&v, &l->ui);
}

/* "UMD Player" at the top left, with "by xesf - v0.6.8" below it in small text. */
static void draw_app_name(canvas *c, int y)
{
    canvas_text(c, 20, y, 2, RGBA(255, 255, 255, 220), "UMD Player");
    canvas_text(c, 20, y + 22, 1, TEXT_DIM, "by xesf - v" UMDPLAYER_VERSION);
}

/* The hints at the bottom right, from the right: Settings, Manual, Info (Select: the disc's
   name and resume point), Letter, and Back inside a folder. hint_layout places them for
   draw_hints and for taps: on a touch screen with no buttons, a tap on a hint presses its
   button (Letter excepted: the strip on the right edge does that). */
typedef struct hint {
    int x, w;                        /* w: from the key to the end of the text */
    icon_id icon;                    /* a button icon, or 0 for a key cap */
    const char *key, *text;
    uint32_t button;
} hint;

static int hint_layout(hint *h, int back)
{
    int keys = plat_keyboard_ui(), n = 0, x = UI_W - 20;
    const hint all[] = {
        {0, 0, ICON_BUTTON_TRIANGLE, NULL, "Settings", PLAT_BTN_TRIANGLE},
        {0, 0, 0, keys ? "F1" : "START", "Manual", PLAT_BTN_START},
        {0, 0, 0, keys ? "Tab" : "SELECT", "Info", PLAT_BTN_SELECT},
        {0, 0, 0, keys ? "Q/E" : "L/R", "Letter", 0},
        {0, 0, ICON_BUTTON_CIRCLE, NULL, "Back", PLAT_BTN_CIRCLE},
    };

    for (int i = 0; i < 5; i++) {
        if (i == 4 && !back)
            break;
        h[n] = all[i];
        h[n].w = (h[n].key ? osd_key_width(h[n].key) : osd_button_width(h[n].icon, 1)) + 6 +
                 canvas_text_width(h[n].text, 1);
        x -= h[n].w;
        h[n].x = x;
        x -= 24;
        n++;
    }
    return n;
}

/* The button of the hint under a tap at the bottom right, or 0. Settings works with any
   touch screen; the others only where there are no buttons (plat_touch_ui). */
static uint32_t hint_hit(const library *l, int x, int y)
{
    hint h[5];
    int n = hint_layout(h, l->trail_n > 0);

    if (y < UI_H - 80)
        return 0;
    if (x >= h[0].x - 24)
        return h[0].button;
    for (int i = 1; i < n && plat_touch_ui(); i++)
        if (x >= h[i].x - 12 && x < h[i].x + h[i].w + 12)
            return h[i].button;
    return 0;
}

static void draw_hints(canvas *c, int y, int back)
{
    hint h[5];
    int n = hint_layout(h, back);

    for (int i = 0; i < n; i++) {
        if (h[i].key)
            osd_draw_key_hint(c, h[i].x, y - 4, h[i].key, h[i].text);
        else
            osd_draw_hint(c, h[i].x, y - 4, h[i].icon, h[i].text);
    }
}

/* A disc without ICON0 or ICON1 (Monster Hunter Portable Rookie's Guide, which shows none on a
   PSP either): the app's backdrop as its icon, or a plain box if that cannot be decoded. */
static void draw_no_icon(canvas *c, int x, int y, int w, int h)
{
    const uint8_t *bg = backdrop_rgba();

    if (bg)
        canvas_blit(c, bg, BACKDROP_W, BACKDROP_H, BACKDROP_W * 4, x, y, w, h);
    else
        canvas_rect(c, x, y, w, h, RGBA(60, 70, 90, 255));
}

/* Everything over the pictures: the selected icon's corners, the panels, the name, the hints
   and the progress. */
static void draw_letter(library *l);
static void draw_strip(library *l);
static int strip_disc(const library *l, int y);

static void draw_front(library *l)
{
    canvas *c = &l->ui;

    fill_icon_corners(l);
    draw_info(l);
    draw_settings(l);
    if (!l->settings_open) {
        draw_letter(l);
        draw_strip(l);
    }
    /* On the backdrop (a disc without PIC1), keep clear of its film strips. */
    draw_app_name(c, l->bg ? 18 : 72);
    if (l->trail_n > 0) {
        /* the open folder, under the app name */
        char name[64];
        snprintf(name, sizeof(name), "%.63s", file_name(l->dirs));
        canvas_text(c, 20, (l->bg ? 18 : 72) + 40, 2, RGBA(255, 255, 255, 220), name);
    }
    if (!l->settings_open)
        draw_hints(c, l->bg ? UI_H - 18 : UI_H - 72, l->trail_n > 0);
    if (l->notice[0] && !l->settings_open) {
        int y = (l->bg ? UI_H - 18 : UI_H - 72) - 30 - (l->scanning || l->sheet_shown >= 0 ? 34 : 0);
        int w = canvas_text_width(l->notice, 1);
        canvas_round_darken(c, UI_W - 28 - w, y - 6, w + 16, 22, 6, 160);
        canvas_text(c, UI_W - 20 - w, y, 1, RGBA(255, 120, 100, 255), l->notice);
    }
    if (l->scanning || l->sheet_shown >= 0) {
        /* above the hints: discs still being read or sheets being written, with a bar under
           the count */
        char line[48];
        int y = (l->bg ? UI_H - 18 : UI_H - 72) - 30, w, fill;
        if (l->scanning) {
            snprintf(line, sizeof(line), "Reading movies %d of %d", l->count, l->scan_total);
            fill = l->scan_total ? l->count * 1000 / l->scan_total : 0;
        } else {
            snprintf(line, sizeof(line), "Writing info sheets %d of %d", l->sheet_done + 1, l->sheet_total);
            fill = l->sheet_shown;
        }
        w = canvas_text_width(line, 1);
        canvas_round_darken(c, UI_W - 28 - w, y - 6, w + 16, 26, 6, 140);
        canvas_text(c, UI_W - 20 - w, y, 1, TEXT_DIM, line);
        canvas_rect(c, UI_W - 20 - w, y + 12, w, 3, RGBA(70, 80, 100, 255));
        canvas_rect(c, UI_W - 20 - w, y + 12, w * fill / 1000, 3, RGBA(255, 255, 255, 230));
    }
}

/* Ids of the library's pictures for the GPU, above those of the disc menus. */
static uint32_t lib_id(void)
{
    static uint32_t next = 0x80000000u;
    return ++next;
}

static void add_sprite(library *l, const uint8_t *rgba, int w, int h, uint32_t id, int x, int y, int dw, int dh)
{
    plat_sprite *s = &l->sprites[l->info.ui_sprite_count++];

    s->rgba = rgba;
    s->w = w;
    s->h = h;
    s->id = id;
    s->x[0] = s->x[2] = (float)x;
    s->x[1] = s->x[3] = (float)(x + dw);
    s->y[0] = s->y[1] = (float)y;
    s->y[2] = s->y[3] = (float)(y + dh);
    s->u0 = s->v0 = 0;
    s->u1 = s->v1 = 1;
    for (int k = 0; k < 4; k++)
        s->color[k] = 1;
}

/* The k-th disc after the selected one (before it, if negative): 1 if it is on screen, with its
   top. One above and two below, and one more of each on a 4:3 screen, clear of the app's name. */
#define NEAR 3
static int near_disc(const library *l, int k, int *y)
{
    int i = l->sel + k;

    *y = k < 0 ? BIG_Y - 100 + (k + 1) * 90 : BIG_Y + 2 * ICON_H + 20 + (k - 1) * 90;
    return k != 0 && i >= 0 && i < l->count && *y < UI_H && *y >= (l->bg && l->trail_n == 0 ? 60 : 108);
}

static void add_icon(library *l, lib_disc *d, int x, int y, int w, int h)
{
    static uint32_t backdrop_id;

    if (d && d->icon0) {
        if (!d->icon_id)
            d->icon_id = lib_id();
        add_sprite(l, d->icon0, d->icon_w, d->icon_h, d->icon_id, x, y, w, h);
    } else if (backdrop_rgba()) {
        if (!backdrop_id)
            backdrop_id = lib_id();
        add_sprite(l, backdrop_rgba(), BACKDROP_W, BACKDROP_H, backdrop_id, x, y, w, h);
    }
}

/* What draw_front shows depends on: a copy of each, compared to redraw only on a change. */
static void front_key(library *l, unsigned char *key, size_t size)
{
    struct {
        const void *bg;
        int show_info, bare, settings_open, settings_row, keys, scanning, count, scan_total;
        int sheet_shown, sheet_done, sheet_total, letter_shown, strip_shown;
        unsigned notice_seq;
        app_settings settings;
        const lib_disc *disc;
        lib_disc shown;
    } k;
    const lib_disc *d = &l->discs[l->sel];
    typedef char fits[sizeof(k) <= sizeof(l->front_key) ? 1 : -1];

    (void)sizeof(fits);
    memset(&k, 0, sizeof(k));
    k.bg = l->bg;
    k.show_info = l->show_info;
    k.bare = (!d->icon0 && !l->icon && !l->pic0 && !l->settings_open) || d->folder;
    k.settings_open = l->settings_open;
    k.settings_row = l->settings_row;
    k.keys = plat_keyboard_ui();
    k.scanning = l->scanning;
    k.count = l->count;
    k.scan_total = l->scan_total;
    k.sheet_shown = l->sheet_shown;
    k.letter_shown = l->letter_shown;
    k.strip_shown = l->strip_shown;
    k.sheet_done = l->sheet_done;
    k.sheet_total = l->sheet_total;
    k.notice_seq = l->notice[0] ? l->notice_seq : 0;
    k.settings = *settings_get();
    if (k.show_info || k.bare) {
        k.disc = d;
        k.shown = *d;
    }
    memset(key, 0, size);
    memcpy(key, &k, sizeof(k) < size ? sizeof(k) : size);
}

/* The library on the GPU: pictures as sprites, and the front layer only when it changed.
   Drawing and uploading the whole screen took about 40 ms a step on the Vita. */
static void draw_ui_sprites(library *l)
{
    static uint32_t backdrop_bg_id;
    unsigned char key[sizeof(l->front_key)];

    l->info.ui_sprites = l->sprites;
    l->info.ui_sprite_count = 0;
    if (l->bg) {
        if (!l->bg_id)
            l->bg_id = lib_id();
        add_sprite(l, l->bg, UI_W, UI_H, l->bg_id, 0, 0, UI_W, UI_H);
    } else if (backdrop_rgba()) {
        if (!backdrop_bg_id)
            backdrop_bg_id = lib_id();
        add_sprite(l, backdrop_rgba(), BACKDROP_W, BACKDROP_H, backdrop_bg_id, 0, 0, UI_W, UI_H);
    }
    l->info.ui_sprites_below = l->info.ui_sprite_count;
    if (l->pic0 && !l->show_info && !l->settings_open) {
        if (!l->pic0_id)
            l->pic0_id = lib_id();
        add_sprite(l, l->pic0, l->pic0_w, l->pic0_h, l->pic0_id, UI_W - 2 * l->pic0_w - 10, (UI_H - 2 * l->pic0_h) / 2,
                   2 * l->pic0_w, 2 * l->pic0_h);
    }
    for (int k = -NEAR; k <= NEAR; k++) {
        int y;
        if (near_disc(l, k, &y))
            add_icon(l, &l->discs[l->sel + k], SMALL_X, y, ICON_W, ICON_H);
    }
    if (!l->icon || !l->shown)
        add_icon(l, &l->discs[l->sel], BIG_X, BIG_Y, 2 * ICON_W, 2 * ICON_H);

    front_key(l, key, sizeof(key));
    if (memcmp(key, l->front_key, sizeof(key)) != 0 || !l->info.ui_rgba) {
        size_t row = (size_t)l->ui.stride;
        int from = 0, to = 0;
        memcpy(l->front_key, key, sizeof(key));
        memset(l->ui.rgba, 0, row * l->ui.h);
        draw_front(l);
        /* the rows that changed since the last version handed over */
        if (!l->front_prev)
            l->front_prev = calloc(row, (size_t)l->ui.h);
        if (l->front_prev && l->front_valid) {
            from = l->ui.h;
            for (int y = 0; y < l->ui.h; y++)
                if (memcmp(l->ui.rgba + y * row, l->front_prev + y * row, row) != 0) {
                    if (from > y)
                        from = y;
                    to = y + 1;
                }
        } else {
            to = l->ui.h;
        }
        if (to > from) {
            if (l->front_prev)
                memcpy(l->front_prev + from * row, l->ui.rgba + from * row, (size_t)(to - from) * row);
            l->info.ui_prev_id = l->front_valid ? l->info.ui_id : 0;
            l->front_valid = l->front_prev != NULL;
            l->info.ui_rows_from = from;
            l->info.ui_rows_to = to;
            l->info.ui_rgba = l->ui.rgba;
            l->info.ui_w = l->ui.w;
            l->info.ui_h = l->ui.h;
            l->info.ui_stride = l->ui.stride;
            l->info.ui_id++;
        }
    }
    l->ui_dirty = 0;
}

static void draw_ui(library *l)
{
    canvas *c = &l->ui;

    if (plat_draws_sprites()) {
        draw_ui_sprites(l);
        return;
    }
    l->info.ui_sprites = NULL;
    l->info.ui_prev_id = 0;
    draw_background(l);
    /* PIC0 at twice its size (the PSP's 480x272 screen doubled), right of the icon; the info
       panel and the settings take its place when open. */
    if (l->pic0 && !l->show_info && !l->settings_open)
        canvas_blit(c, l->pic0, l->pic0_w, l->pic0_h, l->pic0_w * 4, UI_W - 2 * l->pic0_w - 10,
                    (UI_H - 2 * l->pic0_h) / 2, 2 * l->pic0_w, 2 * l->pic0_h);

    /* Neighbours: icons only. */
    for (int k = -NEAR; k <= NEAR; k++) {
        const lib_disc *d;
        int y;
        if (!near_disc(l, k, &y))
            continue;
        d = &l->discs[l->sel + k];
        if (d->icon0)
            canvas_blit(c, d->icon0, d->icon_w, d->icon_h, d->icon_w * 4, SMALL_X, y, ICON_W, ICON_H);
        else
            draw_no_icon(c, SMALL_X, y, ICON_W, ICON_H);
    }

    /* The selected disc: its ICON1 animation shows through a transparent hole, else ICON0, with
       rounded corners. */
    if (l->icon) {
        canvas_round_rect(c, BIG_X, BIG_Y, 2 * ICON_W, 2 * ICON_H, BIG_R, RGBA(0, 0, 0, 0));
    } else if (l->discs[l->sel].icon0) {
        const lib_disc *d = &l->discs[l->sel];
        canvas_blit(c, d->icon0, d->icon_w, d->icon_h, d->icon_w * 4, BIG_X, BIG_Y, 2 * ICON_W, 2 * ICON_H);
    } else {
        draw_no_icon(c, BIG_X, BIG_Y, 2 * ICON_W, 2 * ICON_H);
    }
    draw_front(l);

    l->info.ui_rgba = c->rgba;
    l->info.ui_w = c->w;
    l->info.ui_h = c->h;
    l->info.ui_stride = c->stride;
    l->info.ui_id++;
    l->ui_dirty = 0;
}

/* The icon's time in 90 kHz. With sound, it follows the audio actually played since this
   disc's sound started, within the sound's loop, so picture and sound restart together (as on
   the PSP). Without sound, it runs on the system clock and loops at its own length. */
static uint64_t icon_time(library *l)
{
    if (l->audio_open && l->snd) {
        uint64_t loop = (uint64_t)l->snd_frames * AT3P_FRAME_SAMPLES, now = plat_time_us();
        uint64_t played = plat_audio_played(), lead;
        played = played > l->snd_start ? played - l->snd_start : 0;
        /* Played audio moves in buffer-sized steps; run on the system clock in between,
           at most two buffers ahead, like the player's clock. */
        if (played != l->clk_raw) {
            l->clk_raw = played;
            l->clk_us = now;
        }
        lead = (now - l->clk_us) * (uint64_t)l->snd_rate / 1000000;
        if (lead > 2048)
            lead = 2048;
        return (played + lead) % loop * 90000 / (uint64_t)l->snd_rate;
    }
    return (plat_time_us() - l->loop_us) * 9 / 100;
}

static void restart_icon(library *l)
{
    drop_frames(l);
    plat_video_flush(l->video);
    l->au_next = 0;
    l->loop_us = plat_time_us();
}

/* Decodes the icon animation ahead and returns 1 if a new frame is due now. */
static int advance_icon(library *l)
{
    static uint64_t window_us;
    static int shown_in_window;
    const icon_video *v = l->icon;
    uint64_t t = icon_time(l);
    int best = -1, changed = 0;

    if (t + v->loop_len / 2 < l->last_t || (l->snd && t + 45000 < l->last_t))
        restart_icon(l);                     /* the sound looped (small backward steps are jitter) */
    else if (t < l->last_t)
        t = l->last_t;
    else if (!l->snd && l->au_next == v->au_count && l->frame_count == 0 && t >= v->loop_len) {
        restart_icon(l);                     /* no sound: loop on the icon's own length */
        t = 0;
    }
    l->last_t = t;
    /* Two access units an update (a field-coded icon needs two a picture), the first picture
       too: decoding up to it at once took 50 ms on the Vita. Until it comes, the library shows
       the still icon. */
    for (int budget = 2; budget > 0 && l->frame_count < FRAMES_AHEAD && l->au_next < v->au_count;
         budget--) {
        const icon_au *a = &v->aus[l->au_next++];
        plat_frame *f;
        uint64_t pts;
        plat_video_decode(l->video, v->es + a->off, a->size, a->pts, 0);
        while (plat_video_frame(l->video, &f, &pts)) {
            int i = l->frame_count;
            if (pts == PLAT_PTS_HIDDEN || i == 8) {
                plat_frame_release(f);
                continue;
            }
            for (; i > 0 && l->frames[i - 1].pts > pts; i--)
                l->frames[i] = l->frames[i - 1];
            l->frames[i].frame = f;
            l->frames[i].pts = pts;
            l->frame_count++;
        }
    }
    for (int i = 0; i < l->frame_count && l->frames[i].pts - v->first_pts <= t; i++)
        best = i;
    if (best >= 0) {
        for (int i = 0; i < best; i++)
            plat_frame_release(l->frames[i].frame);
        plat_frame_release(l->shown);
        if (!l->shown)
            l->ui_dirty = 1;           /* the still icon makes way for the video */
        l->shown = l->frames[best].frame;
        memmove(&l->frames[0], &l->frames[best + 1], (size_t)(l->frame_count - best - 1) * sizeof(l->frames[0]));
        l->frame_count -= best + 1;
        changed = 1;
        shown_in_window++;
    }
    if (plat_time_us() - window_us > 4000000) {
        if (window_us)
            plat_log("icon: %.1f frames/s, at %.2f s of %.2f s (%s clock)\n",
                     shown_in_window * 1e6 / (double)(plat_time_us() - window_us), t / 90000.0, v->loop_len / 90000.0,
                     l->snd ? "sound" : "system");
        window_us = plat_time_us();
        shown_in_window = 0;
    }
    return changed;
}

/* ---- public ---- */

/* The scan thread: reads every disc in list order and publishes each as it is done. It waits
   while a movie plays, as the worker does, so the movie has the memory card to itself. */
static void scan_main(void *user)
{
    library *l = user;

    for (int i = 0; i < l->scan_total; i++) {
        plat_mutex_lock(l->cache_lock);
        while (l->worker_paused && !l->scan_quit)
            plat_cond_wait(l->cache_cond, l->cache_lock);
        plat_mutex_unlock(l->cache_lock);
        if (l->scan_quit)
            return;
        read_disc_info(&l->discs[i]);     /* not shown yet: only this thread touches it */
        plat_mutex_lock(l->cache_lock);
        l->scan_read = i + 1;
        plat_mutex_unlock(l->cache_lock);
    }
}

/* The info sheet thread: counts the discs without a sheet, then writes theirs in list order.
   Runs only after the scan, so the list does not change under it. */
static void write_sheets(library *l)
{
    char sheet[1024];
    int total = 0;

    for (int i = 0; i < l->count; i++) {
        if (l->discs[i].folder)
            continue;
        infosheet_path(l->discs[i].path, sheet, sizeof(sheet));
        total += !plat_file_exists(sheet);
    }
    plat_mutex_lock(l->cache_lock);
    l->sheet_total = total;
    l->sheet_done = 0;
    plat_mutex_unlock(l->cache_lock);
    for (int i = 0; i < l->count && total; i++) {
        if (l->discs[i].folder)
            continue;
        infosheet_path(l->discs[i].path, sheet, sizeof(sheet));
        if (plat_file_exists(sheet))
            continue;
        for (;;) {
            plat_mutex_lock(l->cache_lock);
            while (l->worker_paused && !l->sheet_quit)
                plat_cond_wait(l->cache_cond, l->cache_lock);
            l->sheet_stop = l->sheet_quit;
            plat_mutex_unlock(l->cache_lock);
            if (l->sheet_quit)
                return;
            if (infosheet_write(l->discs[i].path, &l->sheet_stop, &l->sheet_permille) == 0 || !l->sheet_stop)
                break;                    /* written, or a disc that cannot be read: skip it */
        }
        plat_mutex_lock(l->cache_lock);
        l->sheet_done++;
        plat_mutex_unlock(l->cache_lock);
    }
}

static void sheet_main(void *user)
{
    library *l = user;

    write_sheets(l);
    plat_mutex_lock(l->cache_lock);
    l->sheet_ended = 1;
    plat_mutex_unlock(l->cache_lock);
}

static void stop_sheets(library *l)
{
    if (!l->sheeter)
        return;
    plat_mutex_lock(l->cache_lock);
    l->sheet_quit = 1;
    l->sheet_stop = 1;
    plat_cond_broadcast(l->cache_cond);
    plat_mutex_unlock(l->cache_lock);
    plat_thread_join(l->sheeter);
    l->sheeter = NULL;
    l->ui_dirty = 1;
}

/* Starts the info sheet thread when the setting turns on after the scan, stops it when the
   setting turns off, and moves its progress bar. */
static void sheets_update(library *l)
{
    int on = settings_get()->info_sheets, ended, shown;

    if (!on || l->scanning) {
        stop_sheets(l);
        return;
    }
    if (!l->sheeter && !l->sheet_finished && l->count) {
        l->sheet_quit = l->sheet_ended = 0;
        l->sheet_stop = 0;
        l->sheet_total = l->sheet_done = 0;
        l->sheet_permille = 0;
        l->sheeter = plat_thread_start(sheet_main, l, "sheets");
        l->sheet_finished = 1;        /* once per library, or until turned on again */
        if (!l->sheeter)
            plat_log("library: cannot start the info sheet thread\n");
        return;
    }
    if (!l->sheeter)
        return;
    plat_mutex_lock(l->cache_lock);
    ended = l->sheet_ended;
    shown = l->sheet_done < l->sheet_total ? l->sheet_permille / 10 * 10 : -1;   /* redraw each percent */
    plat_mutex_unlock(l->cache_lock);
    if (ended) {
        plat_thread_join(l->sheeter);
        l->sheeter = NULL;
        shown = -1;
    }
    if (shown != l->sheet_shown) {
        l->sheet_shown = shown;
        l->ui_dirty = 1;
    }
}

/* Lists the disc images in every folder and starts the scan thread on them. Only called
   while the library is empty, so the worker has nothing to read. */
static void start_scan(library *l)
{
    list_ctx ctx;

    memset(&ctx, 0, sizeof(ctx));
    ctx.group = settings_get()->group_folders;
    for (const char *p = l->dirs; *p;) {
        char one[256];
        size_t n = strcspn(p, ";");
        snprintf(one, sizeof(one), "%.*s", (int)(n < sizeof(one) ? n : sizeof(one) - 1), p);
        ctx.dir = one;
        if (n) {
            int before = ctx.count;
            if (plat_list_dir(one, on_entry, &ctx) < 0)
                plat_log("library: cannot open %s\n", one);
            else
                plat_log("library: %d discs in %s\n", ctx.count - before, one);
        }
        p += n + (p[n] == ';');
    }
    if (ctx.count)
        qsort(ctx.discs, (size_t)ctx.count, sizeof(ctx.discs[0]), compare_discs);
    plat_mutex_lock(l->cache_lock);
    free(l->discs);
    l->discs = ctx.discs;
    l->count = 0;
    l->sel = 0;
    l->scan_total = ctx.count;
    l->scan_read = 0;
    l->scan_quit = 0;
    plat_mutex_unlock(l->cache_lock);
    l->scanning = 1;
    l->scan_start_us = plat_time_us();
    l->scanner = plat_thread_start(scan_main, l, "scan");
    if (!l->scanner)
        scan_main(l);
}

/* Shows the discs the scan thread has read since the last frame; at the end, joins it. */
static void scan_update(library *l)
{
    int read, old = l->count;

    plat_mutex_lock(l->cache_lock);
    read = l->scan_read;
    if (read > old)
        l->count = read;
    plat_mutex_unlock(l->cache_lock);
    for (int i = old; i < read; i++)
        load_resume_mark(&l->discs[i]);
    if (read > old)
        l->ui_dirty = 1;
    if (l->want[0]) {
        /* back from a folder: select it again once it is listed */
        int at = -1;
        for (int i = 0; i < l->scan_total && at < 0; i++)
            if (strcmp(l->discs[i].path, l->want) == 0)
                at = i;
        if (at < 0)
            l->want[0] = 0;
        else if (at < l->count) {
            l->sel = at;
            l->want[0] = 0;
            l->moved_us = plat_time_us();
            tell_worker(l, 0);
        }
    }
    if (old == 0 && read > 0) {
        l->loaded = -1;
        tell_worker(l, 0);
    }
    if (read < l->scan_total)
        return;
    plat_thread_join(l->scanner);
    l->scanner = NULL;
    l->scanning = 0;
    l->ui_dirty = 1;
    plat_log("library: %d discs in total, read in %.1f s\n", l->count, (plat_time_us() - l->scan_start_us) / 1e6);
}

int library_is_folder(const library *l, int index)
{
    return index >= 0 && index < l->count && l->discs[index].folder;
}

/* Closes l and opens dirs in its place, with the trail given and want selected once listed;
   forget empties the info cache first. */
static library *reopen(library *l, const char *dirs, int trail_n, char (*trail)[512], char (*trail_sel)[512],
                       const char *want, int forget)
{
    static char d[512], t[LIB_TRAIL][512], ts[LIB_TRAIL][512], w[512];
    library *n;

    snprintf(d, sizeof(d), "%s", dirs);
    snprintf(w, sizeof(w), "%s", want ? want : "");
    memcpy(t, trail, sizeof(t));
    memcpy(ts, trail_sel, sizeof(ts));
    library_close(l);
    if (forget)
        info_clear();                 /* Reload movies: every disc read again, for discs changed on the card */
    if ((n = library_open(d)) == NULL)
        return NULL;
    n->trail_n = trail_n;
    memcpy(n->trail, t, sizeof(t));
    memcpy(n->trail_sel, ts, sizeof(ts));
    snprintf(n->want, sizeof(n->want), "%s", w);
    return n;
}

library *library_enter(library *l, int index)
{
    char folder[512];

    if (!library_is_folder(l, index) || l->trail_n >= LIB_TRAIL)
        return l;
    snprintf(folder, sizeof(folder), "%s", l->discs[index].path);
    memcpy(l->trail[l->trail_n], l->dirs, sizeof(l->dirs));   /* both 512 bytes, 0-terminated */
    snprintf(l->trail_sel[l->trail_n], sizeof(l->trail_sel[0]), "%s", folder);
    plat_log("library: open folder %s\n", folder);
    return reopen(l, folder, l->trail_n + 1, l->trail, l->trail_sel, NULL, 0);
}

library *library_back(library *l)
{
    int n = l->trail_n - 1;

    if (n < 0)
        return l;
    return reopen(l, l->trail[n], n, l->trail, l->trail_sel, l->trail_sel[n], 0);
}

library *library_reload(library *l)
{
    char sel[512] = "";

    if (l->count > 0)
        snprintf(sel, sizeof(sel), "%s", l->discs[l->sel].path);
    if (l->reload == LIB_REGROUP && l->trail_n > 0) {
        /* the folders change shape: back to the top, on the folder that was open */
        snprintf(sel, sizeof(sel), "%s", l->trail_sel[0]);
        snprintf(l->dirs, sizeof(l->dirs), "%s", l->trail[0]);
        l->trail_n = 0;
    }
    return reopen(l, l->dirs, l->trail_n, l->trail, l->trail_sel, sel, l->reload == LIB_RELOAD);
}

library *library_open(const char *dir)
{
    library *l = calloc(1, sizeof(*l));

    if (!l)
        return NULL;
    snprintf(l->dirs, sizeof(l->dirs), "%s", dir);
    l->strip_target = -1;
    l->lock = plat_mutex_create();
    l->at3p = malloc(at3p_decoder_size());
    l->ui.w = UI_W;
    l->ui.h = ui_height();
    l->ui.stride = UI_W * 4;
    l->ui.rgba = malloc(UI_W * UI_MAX_H * 4);
    l->cache_lock = plat_mutex_create();
    l->cache_cond = plat_cond_create();
    for (int i = 0; i < CACHE_N; i++)
        l->cache[i].disc = -1;
    if (!l->lock || !l->at3p || !l->ui.rgba || !l->cache_lock || !l->cache_cond) {
        library_close(l);
        return NULL;
    }
    at3p_init_tables();
    l->loaded = -1;
    l->sheet_shown = -1;
    l->ui_dirty = 1;
    l->info.video_w = ICON_W;
    l->info.video_h = ICON_H;
    l->info.dst = (plat_rect){(float)BIG_X / UI_W, (float)(BIG_Y - UI_OFF) / UI_BASE_H, 2.0f * ICON_W / UI_W, 2.0f * ICON_H / UI_BASE_H};
    l->worker = plat_thread_start(worker_main, l, "library");
    start_scan(l);
    return l;
}

/* Before the first disc is read: the backdrop, how many are done, and the one being read. */
static void draw_loading(library *l)
{
    canvas *c = &l->ui;
    const uint8_t *bg = backdrop_rgba();
    const char *title = "Reading your movies";
    char line[64], name[128];
    int bw = 400, bx = (UI_W - bw) / 2, y = 220 + UI_OFF;

    if (bg)
        ui_strips(c->rgba, UI_H, bg);
    else
        canvas_rect(c, 0, 0, UI_W, UI_H, RGBA(12, 22, 52, 255));
    draw_app_name(c, 72);   /* below the film strip */
    canvas_text(c, (UI_W - canvas_text_width(title, 3)) / 2, y, 3, RGBA(255, 255, 255, 255), title);
    y += 50;
    snprintf(line, sizeof(line), "%d of %d", l->count + 1, l->scan_total);
    canvas_text(c, (UI_W - canvas_text_width(line, 2)) / 2, y, 2, TEXT_DIM, line);
    y += 34;
    canvas_rect(c, bx, y, bw, 6, RGBA(70, 80, 100, 255));
    y += 24;
    canvas_text_fit(name, sizeof(name), file_name(l->discs[l->count].path), 1, UI_W - 80);
    canvas_text(c, (UI_W - canvas_text_width(name, 1)) / 2, y, 1, TEXT_DIM, name);
    l->info.ui_rgba = c->rgba;
    l->info.ui_w = c->w;
    l->info.ui_h = c->h;
    l->info.ui_stride = c->stride;
    l->info.ui_id++;
    l->info.ui_sprites = NULL;                /* the whole screen, drawn here */
    l->info.ui_prev_id = 0;
    l->front_valid = 0;
    memset(l->front_key, 0xFF, sizeof(l->front_key));
    plat_present(NULL, &l->info);
}

/* No discs: say where to put them. × lists the folders again. */
static void ignore_entry(void *user, const char *name, int is_dir)
{
    (void)user;
    (void)name;
    (void)is_dir;
}

/* Whether the empty library names a folder: on the Vita, only folders on partitions that are
   mounted (uma0 needs an SD2Vita, imc0 a Vita Slim or PS TV). A path without a device name, or
   with a Windows drive letter, is always named. */
static int folder_named(const char *dir)
{
    char root[16];
    const char *colon = strchr(dir, ':');
    size_t n = colon ? (size_t)(colon - dir) + 1 : 0;

    if (n <= 2 || n >= sizeof(root))
        return 1;
    memcpy(root, dir, n);
    root[n] = 0;
    return plat_list_dir(root, ignore_entry, NULL) == 0;
}

static void draw_empty(library *l)
{
    canvas *c = &l->ui;
    const char *title = "No movies found";
    const uint8_t *bg = backdrop_rgba();
    int y = 150 + UI_OFF;

    if (bg)
        ui_strips(c->rgba, UI_H, bg);
    else
        canvas_rect(c, 0, 0, UI_W, UI_H, RGBA(12, 22, 52, 255));
    draw_app_name(c, 72);   /* below the film strip */
    canvas_text(c, (UI_W - canvas_text_width(title, 3)) / 2, y, 3, RGBA(255, 255, 255, 255), title);
    y += 60;
    canvas_text(c, (UI_W - canvas_text_width("Copy .iso, .cso or .zso UMD Video images to:", 2)) / 2, y, 2, TEXT_DIM,
                "Copy .iso, .cso or .zso UMD Video images to:");
    y += 40;
    for (const char *p = l->dirs; *p;) {
        char one[256];
        size_t n = strcspn(p, ";");
        snprintf(one, sizeof(one), "%.*s/", (int)(n < sizeof(one) - 1 ? n : sizeof(one) - 2), p);
        if (n && folder_named(one)) {
            canvas_text(c, (UI_W - canvas_text_width(one, 2)) / 2, y, 2, RGBA(255, 255, 255, 255), one);
            y += 28;
        }
        p += n + (p[n] == ';');
    }
    y += 40;
    {
        const char *again = "Look again";
        int bw = osd_button_width(ICON_BUTTON_CROSS, 2);
        int x = (UI_W - (bw + 10 + canvas_text_width(again, 2))) / 2;
        osd_button(c, x, y - 8, 2, ICON_BUTTON_CROSS);
        canvas_text(c, x + bw + 10, y, 2, TEXT_DIM, again);
    }
    l->info.ui_rgba = c->rgba;
    l->info.ui_w = c->w;
    l->info.ui_h = c->h;
    l->info.ui_stride = c->stride;
    l->info.ui_id++;
    l->info.ui_sprites = NULL;                /* the whole screen, drawn here */
    l->info.ui_prev_id = 0;
    l->front_valid = 0;
    memset(l->front_key, 0xFF, sizeof(l->front_key));
    l->ui_dirty = 0;
}

/* A tap anywhere on the empty library looks again, as ✕ does: a phone may have no buttons. */
static int empty_tapped(library *l)
{
    int x, y, down = ui_touch(&x, &y, UI_H), tapped = !down && l->touch_down;
    l->touch_down = down;
    return tapped;
}

/* The touch screen, as buttons. Dragging up or down moves through the list, a disc per
   DRAG_STEP; a tap on the selected disc plays it, and a tap on one above or below selects it. */
static uint32_t touch_buttons(library *l)
{
    int x, y, down = ui_touch(&x, &y, UI_H);
    uint32_t b = 0;

    if (down && !l->touch_down) {
        l->touch_down = 1;
        l->touch_x0 = x;
        l->touch_y0 = l->touch_step_y = y;
        l->touch_moved = 0;
        l->strip_touch = !l->settings_open && x >= UI_W - STRIP_W - 16 && y >= STRIP_TOP - 20 && y < STRIP_BOTTOM + 20;
    }
    if (down && l->strip_touch) {                /* on the alphabet strip: the letter under the finger */
        l->strip_target = strip_disc(l, y);
        return 0;
    }
    if (!down && l->strip_touch) {
        l->strip_touch = 0;
        l->touch_down = 0;
        return 0;
    }
    if (down) {
        if (abs(x - l->touch_x0) > TAP_MOVE || abs(y - l->touch_y0) > TAP_MOVE)
            l->touch_moved = 1;
        if (y - l->touch_step_y <= -DRAG_STEP) {     /* the list follows the finger up: next disc */
            l->touch_step_y -= DRAG_STEP;
            b |= PLAT_BTN_DOWN;
        } else if (y - l->touch_step_y >= DRAG_STEP) {
            l->touch_step_y += DRAG_STEP;
            b |= PLAT_BTN_UP;
        }
        return b;
    }
    if (!l->touch_down)
        return 0;
    l->touch_down = 0;
    if (l->touch_moved)
        return 0;
    x = l->touch_x0;
    y = l->touch_y0;
    if (l->settings_open) {
        /* A tap on a row chooses it, on its value changes it, and outside the panel closes it. */
        osd_view v;
        int dir, hit;

        settings_view(l, &v);
        hit = osd_menu_hit(&v, UI_W, UI_H, x, y, &dir);
        if (hit >= 0) {
            l->settings_row = hit;
            l->ui_dirty = 1;
            if (hit == SET_RELOAD)
                return PLAT_BTN_CROSS;
            return dir > 0 ? PLAT_BTN_RIGHT : dir < 0 ? PLAT_BTN_LEFT : 0;
        }
        return hit == OSD_HIT_PANEL ? 0 : PLAT_BTN_CIRCLE;
    }
    if (hint_hit(l, x, y))
        return hint_hit(l, x, y);
    /* The Select panel of a disc with a saved place: its rows, as draw_info places them */
    if (l->show_info && !l->discs[l->sel].folder && l->discs[l->sel].has_resume && x >= PANEL_X &&
        x < PANEL_X + PANEL_W && y >= BIG_Y + 40 && y < BIG_Y + 2 * ICON_H)
        return y < BIG_Y + 98 ? PLAT_BTN_CROSS : PLAT_BTN_SQUARE;
    if (x >= BIG_X && x < BIG_X + 2 * ICON_W && y >= BIG_Y && y < BIG_Y + 2 * ICON_H)
        return PLAT_BTN_CROSS;
    if (x < SMALL_X - 16 || x >= SMALL_X + ICON_W + 16)
        return 0;
    for (int k = -NEAR; k <= NEAR; k++) {        /* the other discs, as draw_ui places them */
        int top;
        if (near_disc(l, k, &top) && y >= top && y < top + ICON_H) {
            l->sel += k < 0 ? k + 1 : k - 1;     /* the Up or Down below makes it k */
            return k < 0 ? PLAT_BTN_UP : PLAT_BTN_DOWN;
        }
    }
    return 0;
}

/* The mouse wheel, as Up and Down: a disc per step, one step a frame. Steps from while the
   library was not on screen (a movie playing) are dropped. */
static uint32_t scroll_buttons(library *l)
{
    uint64_t now = plat_time_us();
    int steps = plat_scroll();

    if (now - l->scroll_us > 500000)
        l->scroll = 0;
    else
        l->scroll += steps;
    l->scroll_us = now;
    if (l->scroll > 8) l->scroll = 8;
    if (l->scroll < -8) l->scroll = -8;
    if (l->scroll > 0) {
        l->scroll--;
        return PLAT_BTN_DOWN;
    }
    if (l->scroll < 0) {
        l->scroll++;
        return PLAT_BTN_UP;
    }
    return 0;
}

/* Discs to move for the left stick this frame: one as it is pushed, then a rate that grows
   with how far, from STICK_SLOW to STICK_FAST a second. Negative is up. */
static int stick_steps(library *l)
{
    int y = plat_stick_y(), a = y < 0 ? -y : y, n;
    uint64_t now = plat_time_us();
    float f, rate;

    if (a <= STICK_DEAD) {
        l->stick_on = 0;
        return 0;
    }
    if (!l->stick_on) {
        l->stick_on = 1;
        l->stick_acc = 0;
        l->stick_us = now;
        return y < 0 ? -1 : 1;
    }
    f = (float)(a - STICK_DEAD) / (127 - STICK_DEAD);
    rate = STICK_SLOW + (STICK_FAST - STICK_SLOW) * f * f;
    l->stick_acc += rate * (float)(now - l->stick_us) / 1e6f;
    l->stick_us = now;
    n = (int)l->stick_acc;
    l->stick_acc -= (float)n;
    return y < 0 ? -n : n;
}

/* Discs to move for Up or Down held (the keyboard's arrows, the D-pad): after HOLD_DELAY, a
   rate from HOLD_SLOW up to STICK_FAST over HOLD_RAMP seconds, as the stick scrolls. The press
   itself moves one, as before. Negative is up. */
static int hold_steps(library *l, uint32_t pressed)
{
    uint32_t held = plat_buttons() & (PLAT_BTN_UP | PLAT_BTN_DOWN);
    uint64_t now = plat_time_us();
    float t, rate;
    int n;

    if (held != PLAT_BTN_UP && held != PLAT_BTN_DOWN) {
        l->hold_dir = 0;
        return 0;
    }
    if (held != l->hold_dir || (pressed & held)) {
        l->hold_dir = held;
        l->hold_since = l->hold_us = now;
        l->hold_acc = 0;
        return 0;
    }
    if (now - l->hold_since < HOLD_DELAY) {
        l->hold_us = now;
        return 0;
    }
    t = (float)(now - l->hold_since - HOLD_DELAY) / 1e6f;
    rate = t >= HOLD_RAMP ? STICK_FAST : HOLD_SLOW + (STICK_FAST - HOLD_SLOW) * t / HOLD_RAMP;
    l->hold_acc += rate * (float)(now - l->hold_us) / 1e6f;
    l->hold_us = now;
    n = (int)l->hold_acc;
    l->hold_acc -= (float)n;
    return held == PLAT_BTN_UP ? -n : n;
}

/* L and R jump a letter: R to the first disc of the next letter, L to the first disc of this
   letter, or of the one before when already there. Held, they go on after HOLD_DELAY, a letter
   every LETTER_REPEAT. */
static int letter_jump(library *l, uint32_t pressed)
{
    uint32_t held = plat_buttons() & (PLAT_BTN_L | PLAT_BTN_R);
    uint64_t now = plat_time_us();
    uint32_t dir = 0;
    int i = l->sel;

    if (pressed & (PLAT_BTN_L | PLAT_BTN_R)) {
        dir = pressed & PLAT_BTN_R ? PLAT_BTN_R : PLAT_BTN_L;
        l->letter_dir = dir;
        l->letter_next_us = now + HOLD_DELAY;
    } else if (held && held == l->letter_dir && now >= l->letter_next_us) {
        dir = held;
        l->letter_next_us = now + LETTER_REPEAT;
    } else if (held != l->letter_dir) {
        l->letter_dir = 0;
    }
    if (!dir || l->count == 0)
        return l->sel;
    if (dir == PLAT_BTN_R) {
        char at = disc_letter(&l->discs[i]);
        while (i < l->count - 1 && disc_letter(&l->discs[i]) == at)
            i++;
    } else {
        if (i > 0 && disc_letter(&l->discs[i - 1]) == disc_letter(&l->discs[i])) {
            char at = disc_letter(&l->discs[i]);
            while (i > 0 && disc_letter(&l->discs[i - 1]) == at)
                i--;
        } else if (i > 0) {
            char at = disc_letter(&l->discs[i - 1]);
            i--;
            while (i > 0 && disc_letter(&l->discs[i - 1]) == at)
                i--;
        }
    }
    l->letter_us = now;
    l->letter_shown = 1;
    l->ui_dirty = 1;
    return i;
}

/* The letter of the selected disc, large over its icon, while a jump by letter is recent. */
static void draw_letter(library *l)
{
    canvas *c = &l->ui;
    char s[2] = {disc_letter(&l->discs[l->sel]), 0};
    int scale = 10, w = canvas_text_width(s, scale), x = BIG_X + ICON_W, y = BIG_Y + ICON_H;

    if (!l->letter_shown)
        return;
    canvas_round_darken(c, x - 70, y - 70, 140, 140, 16, 160);
    canvas_text(c, x - w / 2, y - 4 * scale, scale, RGBA(255, 255, 255, 255), s);
}

/* The letters the discs are listed under, in order, with the first disc of each. */
static int disc_letters(const library *l, char *letters, int *first)
{
    int n = 0;

    for (int i = 0; i < l->count; i++) {
        char c = disc_letter(&l->discs[i]);
        if (n == 0 || letters[n - 1] != c) {
            letters[n] = c;
            first[n++] = i;
        }
    }
    return n;
}

/* The alphabet strip: the letters that have discs, down the right edge, the selected disc's
   letter brighter. A finger on it (or the mouse) jumps to the letter under it. */
static void draw_strip(library *l)
{
    canvas *c = &l->ui;
    char letters[27];
    int first[27], n = disc_letters(l, letters, first), row, scale;
    char at = disc_letter(&l->discs[l->sel]);

    if (!l->strip_shown || n == 0)
        return;
    row = (STRIP_BOTTOM - STRIP_TOP) / n;
    scale = row >= 18 ? 2 : 1;
    canvas_round_darken(c, UI_W - STRIP_W, STRIP_TOP - 6, STRIP_W - 6, row * n + 12, 10, 150);
    for (int k = 0; k < n; k++) {
        char s[2] = {letters[k], 0};
        int w = canvas_text_width(s, scale);
        canvas_text(c, UI_W - STRIP_W / 2 - 3 - w / 2, STRIP_TOP + k * row + (row - 8 * scale) / 2, scale,
                    letters[k] == at ? RGBA(255, 255, 255, 255) : TEXT_DIM, s);
    }
}

/* The disc whose letter is at height y on the strip. */
static int strip_disc(const library *l, int y)
{
    char letters[27];
    int first[27], n = disc_letters(l, letters, first), k;

    if (n == 0)
        return -1;
    k = (y - STRIP_TOP) / ((STRIP_BOTTOM - STRIP_TOP) / n);
    k = k < 0 ? 0 : k >= n ? n - 1 : k;
    return first[k];
}

void library_notice(library *l, const char *text)
{
    snprintf(l->notice, sizeof(l->notice), "%s", text);
    l->notice_until = plat_time_us() + 5000000;
    l->notice_seq++;
    l->ui_dirty = 1;
}

int library_update(library *l, uint32_t pressed)
{
    int present = 0;

    if (l->notice[0] && plat_time_us() >= l->notice_until) {
        l->notice[0] = 0;
        l->ui_dirty = 1;
    }

    if (plat_keyboard_ui() != l->keys_shown) {   /* keys or a gamepad: redraw the hints */
        l->keys_shown = plat_keyboard_ui();
        l->ui_dirty = 1;
    }

    if (l->ui.h != ui_height()) {     /* the window changed shape */
        l->ui.h = ui_height();
        l->touch_down = 0;
        l->ui_dirty = 1;
    }

    if (l->scanning) {
        scan_update(l);
        if (l->scanning && l->count == 0) {
            if (plat_time_us() - l->last_loading_us > 100000) {   /* ten times a second is enough */
                l->last_loading_us = plat_time_us();
                draw_loading(l);
            }
            return -1;
        }
    }
    if (l->count == 0) {
        if ((pressed & PLAT_BTN_CROSS) || empty_tapped(l)) {
            start_scan(l);
            return -1;
        }
        if (l->count == 0) {
            if (l->ui_dirty) {
                draw_empty(l);
                plat_present(NULL, &l->info);
            }
            return -1;
        }
    }
    sheets_update(l);
    if (l->marks_stale) {
        load_resume_marks(l);
        l->ui_dirty = 1;
    }
    pressed |= touch_buttons(l) | scroll_buttons(l);
    if ((pressed & PLAT_BTN_START) && !l->settings_open)
        return -5;            /* a tap on Manual; the Start button itself opens it in main.c */
    if (l->settings_open) {
        settings_input(l, pressed);
        pressed = 0;
        if (l->reload)
            return -3;
    }
    if (pressed & PLAT_BTN_TRIANGLE) {
        l->settings_open = 1;
        l->settings_row = 0;
        l->ui_dirty = 1;
        pressed = 0;
    }
    if ((pressed & PLAT_BTN_CIRCLE) && l->trail_n > 0)
        return -4;                    /* back to the folder this one is in */
    if ((pressed & PLAT_BTN_CROSS) && l->discs[l->sel].no_movie) {
        library_notice(l, "No movie in this image: UMD_VIDEO/PLAYLIST.UMD is missing");
        pressed &= ~PLAT_BTN_CROSS;
    }
    if (pressed & PLAT_BTN_CROSS)
        return l->sel;
    if (pressed & PLAT_BTN_SELECT) {
        l->show_info = !l->show_info;
        l->ui_dirty = 1;
    }
    if ((pressed & PLAT_BTN_SQUARE) && l->discs[l->sel].has_resume) {
        resume_forget_position(file_name(l->discs[l->sel].path));
        disc_state_save(file_name(l->discs[l->sel].path), NULL);
        l->discs[l->sel].has_resume = 0;   /* forgotten, so the disc plays from the start */
        l->marks_stale = 1;
        l->ui_dirty = 1;
        return l->sel;
    }
    {
        /* Up and Down a disc each, and the left stick as many as stick_steps says; on Windows
           and Linux the stick is the D-pad too, so its presses are left out. */
        int to = l->settings_open ? l->sel : letter_jump(l, pressed);
        if (l->strip_target >= 0 && l->strip_target != to) {
            to = l->strip_target;
            l->letter_us = plat_time_us();
            l->letter_shown = 1;
        }
        l->strip_target = -1;
        to += l->settings_open ? 0 : stick_steps(l) + hold_steps(l, pressed);
        if (l->stick_on)
            pressed &= ~(uint32_t)(PLAT_BTN_UP | PLAT_BTN_DOWN);
        if (pressed & PLAT_BTN_UP)
            to--;
        else if (pressed & PLAT_BTN_DOWN)
            to++;
        if (to > l->count - 1)
            to = l->count - 1;
        if (to < 0)
            to = 0;
        pressed = to != l->sel;
        l->sel = to;
    }
    if (pressed) {
        clear_media(l);
        l->ui_dirty = 1;
        l->moved_us = plat_time_us();
    }
    if (pressed || l->worker_paused)
        tell_worker(l, 0);
    if (l->letter_shown && plat_time_us() - l->letter_us >= LETTER_SHOW && !l->strip_touch) {
        l->letter_shown = 0;
        l->ui_dirty = 1;
    }
    /* The strip shows with a jump by letter, a finger on it, and fast scrolling (a held
       direction or the stick), and stays STRIP_SHOW after. */
    if (l->letter_shown || l->strip_touch || l->stick_on || (l->hold_dir && plat_time_us() - l->hold_since > HOLD_DELAY))
        l->strip_us = plat_time_us();
    {
        int shown = l->count > 0 && !l->settings_open && plat_time_us() - l->strip_us < STRIP_SHOW;
        if (shown != l->strip_shown) {
            l->strip_shown = shown;
            l->ui_dirty = 1;
        }
    }
    uint64_t t0 = plat_time_us(), t1, t2, t3, t4;
    if (!l->perf.since)
        l->perf.since = t0;
    /* Scrolling through the list, each disc's background, icon video and sound wait until the
       selection rests: starting them took a frame or more each, on the Vita. */
    if (l->loaded != l->sel && t0 - l->moved_us >= SETTLE_US)
        load_media(l);
    t1 = plat_time_us();
    if (l->icon) {
        present |= advance_icon(l);
        l->info.src_w = l->icon->sps.width;
        l->info.src_h = l->icon->sps.height;
        l->info.video_w = l->icon->sps.width;
        l->info.video_h = l->icon->sps.height;
    }
    t2 = plat_time_us();
    if (l->ui_dirty) {
        draw_ui(l);
        present = 1;
        l->perf.draws++;
    }
    t3 = plat_time_us();
    if (present)
        plat_present(l->icon ? l->shown : NULL, &l->info);
    t4 = plat_time_us();
    l->perf.media += t1 - t0;
    l->perf.icon += t2 - t1;
    l->perf.draw += t3 - t2;
    l->perf.present += t4 - t3;
    if (t4 - t0 > 40000)
        plat_log("perf: slow library frame %.0f ms: %.0f ms media, %.0f ms icon, %.0f ms drawing, %.0f ms present\n",
                 (t4 - t0) / 1000.0, (t1 - t0) / 1000.0, (t2 - t1) / 1000.0, (t3 - t2) / 1000.0, (t4 - t3) / 1000.0);
    if (++l->perf.frames, t4 - l->perf.since >= 5000000) {
        double n = l->perf.frames;
        plat_log("perf: library %.1f frames/s, %d redraws; per frame %.1f ms media, %.1f ms icon, %.1f ms drawing, "
                 "%.1f ms present\n", n / ((t4 - l->perf.since) / 1e6), l->perf.draws, l->perf.media / n / 1000,
                 l->perf.icon / n / 1000, l->perf.draw / n / 1000, l->perf.present / n / 1000);
        memset(&l->perf, 0, sizeof(l->perf));
    }
    return -1;
}

int library_interactive(const library *l, int index)
{
    return index >= 0 && index < l->count && l->discs[index].interactive;
}

int library_is_dvd(const library *l, int index)
{
    return index >= 0 && index < l->count && l->discs[index].dvd;
}

const char *library_path(const library *l, int index)
{
    return index >= 0 && index < l->count ? l->discs[index].path : NULL;
}

void library_suspend(library *l)
{
    release_devices(l);
    tell_worker(l, 1);   /* no memory card reads while a movie plays */
    l->ui_dirty = 1;
    l->marks_stale = 1;
}

void library_close(library *l)
{
    if (!l)
        return;
    if (l->scanner) {
        plat_mutex_lock(l->cache_lock);
        l->scan_quit = 1;
        plat_cond_broadcast(l->cache_cond);
        plat_mutex_unlock(l->cache_lock);
        plat_thread_join(l->scanner);
    }
    stop_sheets(l);
    if (l->worker) {
        plat_mutex_lock(l->cache_lock);
        l->worker_quit = 1;
        plat_cond_broadcast(l->cache_cond);
        plat_mutex_unlock(l->cache_lock);
        plat_thread_join(l->worker);
    }
    if (l->lock && l->cache_lock)
        release_devices(l);
    for (int i = 0; i < CACHE_N; i++)
        free_media(&l->cache[i]);
    for (int i = 0; i < l->scan_total; i++) {
        if (i < l->scan_read)
            info_put(&l->discs[i]);   /* read: kept for the next library */
        free(l->discs[i].icon0);
    }
    free(l->discs);
    plat_cond_destroy(l->cache_cond);
    plat_mutex_destroy(l->cache_lock);
    plat_mutex_destroy(l->lock);
    free(l->at3p);
    free(l->ui.rgba);
    free(l->front_prev);
    free(l);
}

typedef struct count_ctx {
    const char *dir;
    int depth, found;
} count_ctx;

static void count_disc(void *user, const char *name, int is_dir)
{
    count_ctx *c = user;
    char sub[512];
    const char *dir = c->dir;

    if (c->found)
        return;
    if (!is_dir) {
        c->found = image_name_supported(name);
        return;
    }
    if (c->depth >= LIB_DEPTH || is_bundle(name) || snprintf(sub, sizeof(sub), "%s/%s", dir, name) >= (int)sizeof(sub))
        return;
    c->dir = sub;
    c->depth++;
    plat_list_dir(sub, count_disc, c);
    c->depth--;
    c->dir = dir;
}

/* Whether the folder or one of its subfolders (LIB_DEPTH deep) holds a disc image. */
int library_has_discs(const char *dir)
{
    count_ctx c = {dir, 0, 0};
    return plat_list_dir(dir, count_disc, &c) == 0 && c.found;
}

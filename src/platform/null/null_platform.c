/* A headless platform for automated tests on a PC: no window and no sound card. Video
   decoding returns a black frame per picture with its timestamp, and a thread pulls audio
   at 48 kHz in real time, so the player's threads, queues, and clock run as on hardware. */
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "../platform.h"
#include "../../core/disc_image.h"

#include <dirent.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ---- files, threads, time ---- */

static int read_bytes(void *user, uint64_t off, uint32_t len, void *dst)
{
    FILE *f = (FILE *)user;
    if (fseeko(f, (off_t)off, SEEK_SET) != 0)
        return -1;
    return fread(dst, 1, len, f) == len ? 0 : -1;
}

int plat_iso_open(const char *path, umd_source *out)
{
    FILE *f = fopen(path, "rb");
    image_file file;

    if (!f)
        return -1;
    fseeko(f, 0, SEEK_END);
    file.user = f;
    file.read = read_bytes;
    file.size = (uint64_t)ftello(f);
    if (image_open(out, &file) < 0) {
        fclose(f);
        return -1;
    }
    return 0;
}

void plat_iso_close(umd_source *src)
{
    image_file file;

    if (!src->read_sectors)
        return;
    image_close(src, &file);
    fclose((FILE *)file.user);
}

void plat_set_log_file(int on) { (void)on; }

void plat_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

struct plat_thread { pthread_t t; void (*fn)(void *); void *user; };
struct plat_mutex { pthread_mutex_t m; };
struct plat_cond { pthread_cond_t c; };

static void *thread_main(void *arg)
{
    plat_thread *t = (plat_thread *)arg;
    t->fn(t->user);
    return NULL;
}

plat_thread *plat_thread_start(void (*fn)(void *), void *user, const char *name)
{
    plat_thread *t = calloc(1, sizeof(*t));
    (void)name;
    if (!t)
        return NULL;
    t->fn = fn;
    t->user = user;
    if (pthread_create(&t->t, NULL, thread_main, t) != 0) {
        free(t);
        return NULL;
    }
    return t;
}

void plat_thread_join(plat_thread *t)
{
    if (!t)
        return;
    pthread_join(t->t, NULL);
    free(t);
}

plat_mutex *plat_mutex_create(void)
{
    plat_mutex *m = calloc(1, sizeof(*m));
    if (m)
        pthread_mutex_init(&m->m, NULL);
    return m;
}
void plat_mutex_lock(plat_mutex *m) { pthread_mutex_lock(&m->m); }
void plat_mutex_unlock(plat_mutex *m) { pthread_mutex_unlock(&m->m); }
void plat_mutex_destroy(plat_mutex *m) { if (m) { pthread_mutex_destroy(&m->m); free(m); } }

plat_cond *plat_cond_create(void)
{
    plat_cond *c = calloc(1, sizeof(*c));
    if (c)
        pthread_cond_init(&c->c, NULL);
    return c;
}
void plat_cond_wait(plat_cond *c, plat_mutex *m) { pthread_cond_wait(&c->c, &m->m); }
void plat_cond_broadcast(plat_cond *c) { pthread_cond_broadcast(&c->c); }
void plat_cond_destroy(plat_cond *c) { if (c) { pthread_cond_destroy(&c->c); free(c); } }

uint64_t plat_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* ---- video: one black frame per picture ---- */

#define NULL_W 720
#define NULL_H 480
#define MAX_OUT 16

struct plat_frame { int dummy; };
struct plat_video { int fields; uint64_t pair_pts; uint64_t out_pts[MAX_OUT]; int out_count; };

static uint8_t black[NULL_W * NULL_H * 4];
static plat_frame frame_obj;

plat_video *plat_video_open(const plat_video_config *cfg)
{
    static plat_video v;
    (void)cfg;
    memset(&v, 0, sizeof(v));
    return &v;
}

int plat_video_decode(plat_video *v, const uint8_t *au, uint32_t size, uint64_t pts, unsigned flags)
{
    (void)au;
    (void)size;
    if (flags & PLAT_AU_FIELD) {
        if (v->fields++ == 0) {
            v->pair_pts = pts;
            return 0;
        }
        v->fields = 0;
        if (pts > v->pair_pts)
            pts = v->pair_pts;
    }
    if (v->out_count < MAX_OUT)
        v->out_pts[v->out_count++] = pts;
    return 0;
}

int plat_video_frame(plat_video *v, plat_frame **frame, uint64_t *pts)
{
    if (v->out_count == 0)
        return 0;
    *frame = &frame_obj;
    *pts = v->out_pts[0];
    memmove(&v->out_pts[0], &v->out_pts[1], (size_t)(v->out_count - 1) * sizeof(v->out_pts[0]));
    v->out_count--;
    return 1;
}

void plat_frame_release(plat_frame *f) { (void)f; }

plat_frame *plat_frame_from_yuv(const uint8_t *const plane[3], const int stride[3], int width, int height, int interlaced)
{
    (void)plane; (void)stride; (void)width; (void)height; (void)interlaced;
    return &frame_obj;
}
void plat_video_flush(plat_video *v) { v->out_count = 0; v->fields = 0; }
void plat_video_drain(plat_video *v) { (void)v; }
void plat_video_close(plat_video *v) { (void)v; }

int plat_frame_lock(plat_frame *f, const uint8_t **pixels, int *stride)
{
    (void)f;
    *pixels = black;
    *stride = NULL_W * 4;
    return 0;
}
void plat_frame_unlock(plat_frame *f) { (void)f; }

uint32_t null_presents;
/* With NULL_DUMP_UI=<file> set, saves the UI layer of every present as raw RGBA, for checking
   what the app drew. */
/* The sprites over an opaque black screen, nearest texel, then the ui layer: what the Vita's
   GPU shows, for checking the sprite path against the software drawing. */
static void composite(uint8_t *out, const plat_present_info *info)
{
    memset(out, 0, (size_t)960 * 544 * 4);
    for (int i = 0; i < 960 * 544; i++)
        out[i * 4 + 3] = 255;
    for (int k = 0; k < info->ui_sprite_count; k++) {
        const plat_sprite *s = &info->ui_sprites[k];
        float ox = s->x[0], oy = s->y[0], ax = s->x[1] - ox, ay = s->y[1] - oy, bx = s->x[2] - ox, by = s->y[2] - oy;
        float det = ax * by - ay * bx;
        if (det == 0)
            continue;
        for (int y = 0; y < 544; y++)
            for (int x = 0; x < 960; x++) {
                float px = x + 0.5f - ox, py = y + 0.5f - oy, a = (px * by - py * bx) / det, b = (ax * py - ay * px) / det;
                int tu, tv, al;
                const uint8_t *p;
                uint8_t *d = out + ((size_t)y * 960 + x) * 4;
                if (a < 0 || a >= 1 || b < 0 || b >= 1)
                    continue;
                tu = (int)((s->u0 + a * (s->u1 - s->u0)) * s->w);
                tv = (int)((s->v0 + b * (s->v1 - s->v0)) * s->h);
                p = s->rgba + ((size_t)tv * s->w + tu) * 4;
                al = (int)(p[3] * s->color[3]);
                for (int q = 0; q < 3; q++)
                    d[q] = (uint8_t)((p[q] * s->color[q] * al + d[q] * (255 - al)) / 255);
            }
    }
    /* the ui layer as the Vita keeps it: only the changed rows copied when it has the version
       they changed from */
    static uint8_t copy[960 * 544 * 4];
    static uint32_t copy_id;
    static int copy_valid;
    if (info->ui_rgba && (!copy_valid || copy_id != info->ui_id)) {
        int from = 0, to = 544;
        if (copy_valid && copy_id == info->ui_prev_id && info->ui_rows_to > info->ui_rows_from) {
            from = info->ui_rows_from;
            to = info->ui_rows_to;
        }
        for (int y = from; y < to; y++)
            memcpy(copy + (size_t)y * 960 * 4, info->ui_rgba + (size_t)y * info->ui_stride, 960 * 4);
        copy_id = info->ui_id;
        copy_valid = 1;
    }
    if (info->ui_rgba)
        for (int y = 0; y < 544; y++)
            for (int x = 0; x < 960; x++) {
                const uint8_t *p = copy + ((size_t)y * 960 + x) * 4;
                uint8_t *d = out + ((size_t)y * 960 + x) * 4;
                for (int q = 0; q < 3; q++)
                    d[q] = (uint8_t)((p[q] * p[3] + d[q] * (255 - p[3])) / 255);
            }
}

void plat_present(plat_frame *frame, const plat_present_info *info)
{
    const char *dump = getenv("NULL_DUMP_UI");

    (void)frame;
    null_presents++;
    if (dump && info->ui_sprites) {
        static uint8_t out[960 * 544 * 4];
        FILE *f = fopen(dump, "wb");
        composite(out, info);
        if (f) {
            fwrite(out, 1, sizeof(out), f);
            fclose(f);
        }
    } else if (dump && info->ui_rgba) {
        FILE *f = fopen(dump, "wb");
        if (f) {
            for (int y = 0; y < info->ui_h; y++)
                fwrite(info->ui_rgba + (size_t)y * info->ui_stride, 4, (size_t)info->ui_w, f);
            fclose(f);
        }
    }
}

int plat_draws_sprites(void) { return getenv("NULL_SPRITES") != NULL; }   /* tests of the Vita's path */

void plat_screen_size(int *w, int *h)
{
    *w = 960;
    *h = 544;
}

void plat_video_area(plat_rect *r) { *r = (plat_rect){0, 0, 1, 1}; }

/* ---- audio: a real-time consumer ---- */

#define GRAIN 1024
static plat_audio_fill fill_fn;
static void *fill_user;
static plat_thread *audio_thread;
static volatile int audio_running, audio_paused;
static volatile uint64_t played;
static int audio_rate = 48000;

static void audio_main(void *user)
{
    static int16_t buf[GRAIN * 2];
    uint64_t next = plat_time_us();
    (void)user;
    while (audio_running) {
        if (!audio_paused) {
            fill_fn(fill_user, buf, GRAIN);
            played += GRAIN;
        }
        next += (uint64_t)GRAIN * 1000000 / (uint64_t)audio_rate;
        while (plat_time_us() < next)
            usleep(1000);
    }
}

int plat_audio_open(int rate, plat_audio_fill fill, void *user)
{
    audio_rate = rate;
    fill_fn = fill;
    fill_user = user;
    played = 0;
    audio_paused = 0;
    audio_running = 1;
    audio_thread = plat_thread_start(audio_main, NULL, "audio");
    return audio_thread ? 0 : -1;
}
uint64_t plat_audio_played(void) { return played; }
void plat_audio_pause(int p) { audio_paused = p; }
void plat_audio_reset(void) {}
void plat_audio_close(void)
{
    audio_running = 0;
    plat_thread_join(audio_thread);
    audio_thread = NULL;
}

/* ---- input: set by the test driver ---- */

uint32_t null_buttons;
uint32_t plat_buttons(void) { return null_buttons; }
int null_stick_y;
int plat_stick_y(void) { return null_stick_y; }

/* Tests see the key hints with UMD_KEY_HINTS set. */
int plat_keyboard_ui(void) { return getenv("UMD_KEY_HINTS") != NULL; }

/* Tests see the touch screen's bigger rows and buttons with UMD_TOUCH_UI set. */
int plat_touch_ui(void) { return getenv("UMD_TOUCH_UI") != NULL; }
/* Tests get a screen of that many refreshes a second with UMD_DISPLAY_HZ set; none otherwise. */
int plat_display_clock(uint64_t *count, double *period_us)
{
    const char *hz = getenv("UMD_DISPLAY_HZ");
    if (!hz || atof(hz) <= 0)
        return 0;
    *period_us = 1e6 / atof(hz);
    *count = (uint64_t)((double)plat_time_us() / *period_us);
    return 1;
}

int null_touch_down, null_touch_x, null_touch_y;
int plat_touch(int *x, int *y)
{
    *x = null_touch_x;
    *y = null_touch_y;
    return null_touch_down;
}

int plat_scroll(void)
{
    return 0;
}

void plat_keep_awake(void)
{
}

void plat_set_power(int mode)
{
    (void)mode;
}

/* The first two letters of UMD_LANG or LANG ("fr_FR.UTF-8"), else English. */
void plat_language(char out[3])
{
    const char *l = getenv("UMD_LANG");

    if (!l || !*l)
        l = getenv("LANG");
    if (l && l[0] >= 'a' && l[0] <= 'z' && l[1] >= 'a' && l[1] <= 'z') {
        out[0] = l[0];
        out[1] = l[1];
    } else {
        out[0] = 'e';
        out[1] = 'n';
    }
    out[2] = 0;
}

void plat_get_status(plat_status *s)
{
    time_t now = time(NULL);
    struct tm tm;

    localtime_r(&now, &tm);
    s->year = tm.tm_year + 1900;
    s->month = tm.tm_mon + 1;
    s->day = tm.tm_mday;
    s->hour = tm.tm_hour;
    s->minute = tm.tm_min;
    s->battery = -1;
    s->charging = 0;
}

int plat_list_dir(const char *dir, plat_dir_fn fn, void *user)
{
    DIR *d = opendir(dir);
    struct dirent *e;

    if (!d)
        return -1;
    while ((e = readdir(d)) != NULL) {
        char path[1024];
        struct stat st;
        int is_dir;
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        is_dir = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
        if (!plat_hidden_entry(e->d_name, is_dir))
            fn(user, e->d_name, is_dir);
    }
    closedir(d);
    return 0;
}

/* Tests only save data when UMD_DATA_DIR is set, so they never touch the user's files. */
#define DATA_DIR_ENV "UMD_DATA_DIR"
#define DATA_IN_HOME 0

static int data_path(char *path, size_t size, const char *name)
{
    const char *dir = DATA_DIR_ENV ? getenv(DATA_DIR_ENV) : NULL;
    const char *home = getenv("HOME");

    if (dir) {
        snprintf(path, size, "%s/%s", dir, name);
        return 0;
    }
    if (!DATA_IN_HOME || !home)
        return -1;
    snprintf(path, size, "%s/.umdplayer", home);
    mkdir(path, 0755);
    snprintf(path, size, "%s/.umdplayer/%s", home, name);
    return 0;
}

int plat_data_load(const char *name, char *buf, int max)
{
    char path[1024];
    FILE *f;
    int n;

    if (data_path(path, sizeof(path), name) < 0 || !(f = fopen(path, "rb")))
        return -1;
    n = (int)fread(buf, 1, (size_t)max, f);
    fclose(f);
    return n;
}

int plat_file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

int plat_write_file(const char *path, const char *buf, int size)
{
    char dir[1024], tmp[1040];
    const char *slash = strrchr(path, '/');
    FILE *f;

    if (slash && (size_t)(slash - path) < sizeof(dir)) {
        memcpy(dir, path, (size_t)(slash - path));
        dir[slash - path] = 0;
        mkdir(dir, 0755);
    }
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    if (!(f = fopen(tmp, "wb")))
        return -1;
    if (fwrite(buf, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        remove(tmp);
        return -1;
    }
    fclose(f);
    return rename(tmp, path) == 0 ? 0 : -1;
}

int plat_data_save(const char *name, const char *buf, int size)
{
    char path[1024], tmp[1100];
    FILE *f;

    if (data_path(path, sizeof(path), name) < 0)
        return -1;
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    if (!(f = fopen(tmp, "wb")))
        return -1;
    if (fwrite(buf, 1, (size_t)size, f) != (size_t)size) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return rename(tmp, path);
}

int plat_glyph(uint32_t cp, int px, uint8_t *alpha)
{
    (void)cp; (void)px; (void)alpha;
    return 0;
}

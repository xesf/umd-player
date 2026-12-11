/* macOS, Linux and Android: files, threads, time, and the app's data folder. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _GNU_SOURCE
#endif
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
#ifdef __ANDROID__
#include <android/log.h>
#include "../android/android.h"
#endif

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

void plat_mutex_destroy(plat_mutex *m)
{
    if (!m)
        return;
    pthread_mutex_destroy(&m->m);
    free(m);
}

plat_cond *plat_cond_create(void)
{
    plat_cond *c = calloc(1, sizeof(*c));
    if (c)
        pthread_cond_init(&c->c, NULL);
    return c;
}

void plat_cond_wait(plat_cond *c, plat_mutex *m) { pthread_cond_wait(&c->c, &m->m); }
void plat_cond_broadcast(plat_cond *c) { pthread_cond_broadcast(&c->c); }

void plat_cond_destroy(plat_cond *c)
{
    if (!c)
        return;
    pthread_cond_destroy(&c->c);
    free(c);
}

uint64_t plat_time_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static int data_path(char *path, size_t size, const char *name);

/* To the terminal, and to log.txt in the data folder (~/.umdplayer on macOS), started anew
   each run: an app opened from the Finder has no terminal. */
static int log_file_on = 1;

void plat_set_log_file(int on)
{
    log_file_on = on;
}

void plat_log(const char *fmt, ...)
{
    static FILE *file;
    static int tried;
    va_list ap;

    if (!tried) {
        char path[1024];
        tried = 1;
        if (data_path(path, sizeof(path), "log.txt") == 0)
            file = fopen(path, "w");
    }
    va_start(ap, fmt);
#ifdef __ANDROID__
    __android_log_vprint(ANDROID_LOG_INFO, "umdplayer", fmt, ap);   /* adb logcat -s umdplayer */
#else
    vprintf(fmt, ap);
    fflush(stdout);
#endif
    va_end(ap);
    if (file && log_file_on) {
        va_start(ap, fmt);
        vfprintf(file, fmt, ap);
        va_end(ap);
        fflush(file);
    }
}

#ifdef __APPLE__
void plat_keep_awake(void)
{
}
#endif

void plat_set_power(int mode)
{
    (void)mode;
}

/* The first two letters of UMD_LANG or LANG ("fr_FR.UTF-8"), else English. On Android, the
   system's language. */
void plat_language(char out[3])
{
    const char *l = getenv("UMD_LANG");
#ifdef __ANDROID__
    char sys[3];
    if (!l || !*l) {
        android_language(sys);
        l = sys;
    }
#endif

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

#if defined(__linux__) && !defined(__ANDROID__)
/* The first battery in /sys/class/power_supply (BAT0, BAT1 on the Steam Deck). */
static void linux_battery(plat_status *s)
{
    char path[128], buf[32];
    for (int i = 0; i < 4; i++) {
        FILE *f;
        snprintf(path, sizeof(path), "/sys/class/power_supply/BAT%d/capacity", i);
        if (!(f = fopen(path, "r")))
            continue;
        if (fgets(buf, sizeof(buf), f))
            s->battery = atoi(buf);
        fclose(f);
        snprintf(path, sizeof(path), "/sys/class/power_supply/BAT%d/status", i);
        if ((f = fopen(path, "r"))) {
            if (fgets(buf, sizeof(buf), f))
                s->charging = buf[0] == 'C' || buf[0] == 'F';   /* Charging, Full */
            fclose(f);
        }
        return;
    }
}
#endif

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
#ifdef __ANDROID__
    android_battery(&s->battery, &s->charging);
#elif defined(__linux__)
    linux_battery(s);
#endif
}

int plat_list_dir(const char *dir, plat_dir_fn fn, void *user)
{
    DIR *d = opendir(dir);
    struct dirent *e;

    if (!d)
        return -1;
    while ((e = readdir(d)) != NULL) {
        int is_dir = e->d_type == DT_DIR;
        if (e->d_type == DT_LNK || e->d_type == DT_UNKNOWN) {   /* follow links; some file systems give no type */
            char path[1024];
            struct stat st;
            snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
            is_dir = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
        }
        if (plat_hidden_entry(e->d_name, is_dir))
            continue;
        fn(user, e->d_name, is_dir);
    }
    closedir(d);
    return 0;
}

/* macOS: ~/.umdplayer. Linux: $XDG_DATA_HOME/umdplayer, by default ~/.local/share/umdplayer.
   Android: the app's own internal folder (/data/data/<package>/files). */
static int data_path(char *path, size_t size, const char *name)
{
    const char *home = getenv("HOME");
#ifdef __ANDROID__
    const char *dir = android_data_dir();
    (void)home;
    if (!dir || !*dir)
        return -1;
    mkdir(dir, 0755);
    snprintf(path, size, "%s/%s", dir, name);
#elif defined(__linux__)
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && *xdg) {
        snprintf(path, size, "%s/umdplayer", xdg);
    } else if (home) {
        snprintf(path, size, "%s/.local", home);
        mkdir(path, 0755);
        snprintf(path, size, "%s/.local/share", home);
        mkdir(path, 0755);
        snprintf(path, size, "%s/.local/share/umdplayer", home);
    } else {
        return -1;
    }
    mkdir(path, 0755);
    {
        size_t n = strlen(path);
        snprintf(path + n, size - n, "/%s", name);
    }
#else
    if (!home)
        return -1;
    snprintf(path, size, "%s/.umdplayer", home);
    mkdir(path, 0755);
    snprintf(path, size, "%s/.umdplayer/%s", home, name);
#endif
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

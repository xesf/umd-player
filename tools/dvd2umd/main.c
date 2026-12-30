/* dvd2umd: converts a whole DVD-Video disc into a UMD Video ISO for the PSP and the PS Vita:
   the film, the other titles, every audio and subtitle track, and the disc's own menus.
   See docs/plan/dvd-to-umd.md.

   dvd2umd <dvd.iso> -o <umd.iso> [options]
     --size MB       size budget for the image (default 1800, a UMD)
     --kbps N        the film's video bit rate instead of the budget's
     --title "Name"  TITLE in PARAM.SFO (default: from the DVD's volume name)
     --audio-langs es,en   the languages of the DVD's audio tracks, in order, when it does not name them
     --sub-langs es,pt     the same for its subtitles
     --work DIR      work folder (default: <output>.work)
     --seconds N     convert only the first N seconds of each cell of the titles (for tests)
     --list          print the titles and stop
     --menus         print the graph of the DVD's menus and stop (a diagnostic)

   The work folder has a folder for each clip and keeps every finished step, so a stopped run
   continues where it stopped; it can be deleted afterwards. menu.js there is the menu script.
   External programs, run as separate processes: ffmpeg (decoding, scaling, slowing PAL), x264
   (H.264), atracdenc with the patches in this folder (ATRAC3plus; set ATRACDENC to its path if
   it is not in PATH).

   Converts PAL and NTSC discs, camera angle 1, menus in English (or the first language). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../host_source.h"
#include "../../src/core/dvd_ifo.h"
#include "../../src/core/hash.h"
#include "../../src/core/iso_write.h"
#include "../../src/core/umd_write.h"
#include "dvd2umd.h"
#include "menugraph.h"

void die(const char *msg, const char *arg)
{
    fprintf(stderr, "dvd2umd: %s%s%s\n", msg, arg ? " " : "", arg ? arg : "");
    exit(1);
}

/* ---- the image ---- */

typedef struct host_file {
    FILE *f;
} host_file;

static int64_t read_host(void *user, uint64_t off, void *dst, uint32_t len)
{
    FILE *f = ((host_file *)user)->f;
    if (fseeko(f, (off_t)off, SEEK_SET) != 0)
        return -1;
    return (int64_t)fread(dst, 1, len, f);
}

static int write_host(void *user, const void *data, uint32_t len)
{
    return fwrite(data, 1, len, (FILE *)user) == len ? 0 : -1;
}

static uint8_t *load(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *b;
    long n;
    if (!f)
        die("cannot read", path);
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n)
        die("cannot read", path);
    fclose(f);
    *size = (uint32_t)n;
    return b;
}

/* A disc ID made from the DVD's IFO files: 16 hex digits, the form of the newer discs. Two
   discs never share one, so their resume positions stay apart. */
static void disc_id(job *j, char out[17])
{
    md5_ctx c;
    uint8_t h[16];
    char name[64];
    md5_init(&c);
    for (int v = 0; v <= dvd_nav_vts_count(j->nav); v++) {
        iso_entry e;
        uint8_t buf[4096];
        if (v == 0)
            snprintf(name, sizeof(name), "VIDEO_TS/VIDEO_TS.IFO");
        else
            snprintf(name, sizeof(name), "VIDEO_TS/VTS_%02d_0.IFO", v);
        if (iso_find(&j->vol, name, &e) < 0)
            continue;
        for (uint64_t off = 0; off < e.size; off += sizeof(buf)) {
            int64_t n = iso_read(&j->vol, &e, off, buf, sizeof(buf));
            if (n <= 0)
                break;
            md5_update(&c, buf, (size_t)n);
        }
    }
    md5_update(&c, "disc", 4);
    md5_final(&c, h);
    for (int i = 0; i < 8; i++)
        snprintf(out + 2 * i, 3, "%02X", h[i]);
}

static void write_image(job *j, disc_menus *m, const char *title)
{
    static iso_writer w;
    int count, film = menus_film(m);
    clip *clips = menus_clips(m, &count);
    host_file *mps = calloc((size_t)count, sizeof(*mps));
    char path[1200], part[1210], id[17], short_title[11];
    uint8_t umd_data[UMD_DATA_SIZE], *sfo, *pl, *rco, *icon0, *pic1;
    uint32_t sfo_size, pl_size, rco_size, icon0_size, pic1_size;
    umd_sfo_key keys[2] = {{"PARENTAL_LEVEL", NULL, 1, 4}, {"TITLE", title, 0, 128}};
    time_t now = time(NULL);
    struct tm *tm = gmtime(&now);
    iso_w_date date = {tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec};
    FILE *out;
    int bad, i;

    pl = menus_playlist(m, &pl_size);
    rco = menus_rco(j, m, &rco_size);
    sfo = umd_write_sfo(keys, 2, &sfo_size);
    disc_id(j, id);
    /* The short title: the first 10 characters in capitals, as on the newer discs. */
    for (i = 0; i < 10 && title[i]; i++)
        short_title[i] = (char)(title[i] >= 'a' && title[i] <= 'z' ? title[i] - 32 : title[i]);
    short_title[i] = 0;
    umd_write_umd_data(short_title, id, umd_data);
    clip_path(j, &clips[film], "icon0.png", path, sizeof(path));
    icon0 = load(path, &icon0_size);
    clip_path(j, &clips[film], "pic1.png", path, sizeof(path));
    pic1 = load(path, &pic1_size);

    iso_w_init(&w, &date);
    snprintf(w.application_use, sizeof(w.application_use), "%.*s", 34, (const char *)umd_data);
    if (strrchr(w.application_use, '|'))
        *strrchr(w.application_use, '|') = 0;
    bad = iso_w_add(&w, "UMD_DATA.BIN", UMD_DATA_SIZE, umd_data, NULL, NULL) < 0 ||
          iso_w_add(&w, "UMD_VIDEO/PARAM.SFO", sfo_size, sfo, NULL, NULL) < 0 ||
          iso_w_add(&w, "UMD_VIDEO/ICON0.PNG", icon0_size, icon0, NULL, NULL) < 0 ||
          iso_w_add(&w, "UMD_VIDEO/PIC1.PNG", pic1_size, pic1, NULL, NULL) < 0 ||
          iso_w_add(&w, "UMD_VIDEO/PLAYLIST.UMD", pl_size, pl, NULL, NULL) < 0 ||
          iso_w_add(&w, "UMD_VIDEO/RESOURCE/EN100000.RCO", rco_size, rco, NULL, NULL) < 0;
    for (int k = 0; k < count && !bad; k++) {
        snprintf(path, sizeof(path), "UMD_VIDEO/CLIPINF/%s.CLP", clips[k].name);
        bad = iso_w_add(&w, path, clips[k].clp_size, clips[k].clp, NULL, NULL) < 0;
    }
    for (int k = 0; k < count && !bad; k++) {
        char name[64];
        snprintf(name, sizeof(name), "UMD_VIDEO/STREAM/%s.MPS", clips[k].name);
        clip_path(j, &clips[k], "clip.MPS", path, sizeof(path));
        if ((mps[k].f = fopen(path, "rb")) == NULL)
            die("cannot read", path);
        bad = iso_w_add(&w, name, file_size(path), NULL, read_host, &mps[k]) < 0;
    }
    if (bad)
        die("cannot lay out the image", NULL);
    snprintf(part, sizeof(part), "%s.part", j->out);
    if ((out = fopen(part, "wb")) == NULL || iso_w_write(&w, write_host, out) < 0 || fclose(out) != 0)
        die("cannot write", part);
    if (rename(part, j->out) != 0)
        die("cannot rename", part);
    fprintf(stderr, "wrote %s: %.0f MB, \"%s\", disc ID %s\n", j->out, (double)w.total_sectors * SECTOR / 1e6, title, id);
    for (int k = 0; k < count; k++)
        fclose(mps[k].f);
    free(mps);
    free(sfo);
    free(pl);
    free(rco);
    free(icon0);
    free(pic1);
}

/* ---- command line ---- */

static void list_titles(job *j)
{
    dvd_disc dvd;
    if (dvd_open(&dvd, &j->vol) < 0)
        die("not a DVD-Video image:", j->in);
    for (int i = 0; i < dvd.ntitles; i++) {
        const dvd_title *t = &dvd.titles[i];
        const dvd_vts *v = &dvd.vts[t->vts];
        printf("title %2d%s  %u:%02u:%02u  %d chapters  %s %s", i + 1, i == dvd_longest_title(&dvd) ? "*" : " ",
               t->ms / 3600000, t->ms / 60000 % 60, t->ms / 1000 % 60, t->nchapters, v->pal ? "PAL" : "NTSC",
               v->wide ? "16:9" : "4:3");
        for (int a = 0; a < v->naudio; a++)
            if (t->audio_id[a] >= 0)
                printf("  audio %d: %s %dch", a, v->audio[a].lang[0] ? v->audio[a].lang : "--", v->audio[a].channels);
        printf("\n");
    }
    dvd_close(&dvd);
}

static void default_title(const char *volume, char *out, size_t size)
{
    size_t n = 0;
    int word = 1;
    for (const char *p = volume; *p && n + 1 < size; p++) {
        char c = *p == '_' ? ' ' : *p;
        if (c >= 'A' && c <= 'Z' && !word)
            c = (char)(c + 32);
        word = c == ' ';
        out[n++] = c;
    }
    while (n > 0 && out[n - 1] == ' ')
        n--;
    out[n] = 0;
}

#define MIN_KBPS 900                    /* less looks bad at 720x480 */

static int is_long(const clip *c, int film) { return film || (!c->menu && clip_seconds(c, c->frames) >= 10 * 60); }

int main(int argc, char **argv)
{
    static job j;
    static uint32_t marks[4096];
    char title[129], num[32];
    int list = 0, menus = 0, count, film, nmarks;
    disc_menus *m;
    clip *clips;
    double budget, seconds;

    j.size = 1800;
    j.atracdenc = getenv("ATRACDENC") ? getenv("ATRACDENC") : "atracdenc";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            j.out = argv[++i];
        else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc)
            j.size = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--kbps") == 0 && i + 1 < argc)
            j.kbps = atoi(argv[++i]);
        else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc)
            j.name = argv[++i];
        else if (strcmp(argv[i], "--audio-langs") == 0 && i + 1 < argc)
            j.audio_langs = argv[++i];
        else if (strcmp(argv[i], "--sub-langs") == 0 && i + 1 < argc)
            j.sub_langs = argv[++i];
        else if (strcmp(argv[i], "--work") == 0 && i + 1 < argc)
            snprintf(j.work, sizeof(j.work), "%s", argv[++i]);
        else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc)
            j.seconds = atof(argv[++i]);
        else if (strcmp(argv[i], "--list") == 0)
            list = 1;
        else if (strcmp(argv[i], "--menus") == 0)
            menus = 1;
        else if (argv[i][0] != '-' && !j.in)
            j.in = argv[i];
        else
            die("unknown option", argv[i]);
    }
    if (!j.in || (!j.out && !list && !menus)) {
        fprintf(stderr, "usage: dvd2umd <dvd.iso> -o <umd.iso> [--size MB] [--kbps N] [--title \"Name\"]\n"
                        "               [--work dir] [--seconds N] [--list] [--menus]\n");
        return 2;
    }
    if (host_source_open(&j.src, j.in) < 0 || iso_open(&j.vol, &j.src) < 0 || (j.nav = dvd_nav_open(&j.vol)) == NULL)
        die("not a DVD-Video image:", j.in);
    if (list) {
        list_titles(&j);
        return 0;
    }
    if (menus) {
        static mg_graph g;
        if (menugraph_build(&j.src, &j.vol, &g) < 0)
            die(g.error, NULL);
        menugraph_print(&g, stdout);
        menugraph_free(&g);
        return 0;
    }
    if (!j.work[0])
        snprintf(j.work, sizeof(j.work), "%s.work", j.out);
    if (make_dir(j.work) < 0)
        die("cannot create", j.work);
    if (j.name)
        snprintf(title, sizeof(title), "%s", j.name);
    else
        default_title(j.vol.volume_id, title, sizeof(title));

    m = menus_plan(&j);
    clips = menus_clips(m, &count);
    film = menus_film(m);
    for (int i = 0; i < count; i++) {
        fprintf(stderr, "extract %s (%d of %d)\n", clips[i].name, i + 1, count);
        clip_extract(&j, &clips[i]);
        clip_drop_empty(&j, &clips[i]);
    }

    /* Menus and short clips first, at constant quality. The film and every other long title, such
       as the episodes of a series, share what is left at one bit rate. */
    budget = (double)j.size * 1e6 * 0.97;
    for (int i = 0; i < count; i++) {
        char path[1200];
        if (is_long(&clips[i], i == film))
            continue;
        fprintf(stderr, "convert %s (%d of %d)\n", clips[i].name, i + 1, count);
        clip_audio_encode(&j, &clips[i]);
        nmarks = menus_marks(m, i, marks, 4096);
        clip_video_encode(&j, &clips[i], 0, marks, nmarks);
        clip_mux(&j, &clips[i]);
        clip_path(&j, &clips[i], "clip.MPS", path, sizeof(path));
        budget -= (double)file_size(path);
    }
    seconds = 0;
    for (int i = 0; i < count; i++)
        if (is_long(&clips[i], i == film)) {
            /* about 4 MB for each subtitle track of a film */
            double s = clip_seconds(&clips[i], clips[i].frames);
            budget -= clip_audio_bytes(&clips[i]) + clips[i].nsub * 4e6 * (s < 7200 ? s / 7200 : 1);
            seconds += s;
        }
    if (!j.kbps) {
        j.kbps = (int)(budget * 8 / seconds / 1000);
        if (j.kbps > 2500)
            j.kbps = 2500;
        if (j.kbps < MIN_KBPS) {
            snprintf(num, sizeof(num), "%.0f minutes", seconds / 60);
            die("the size leaves too low a bit rate for the long titles; give a larger --size, or --kbps:", num);
        }
    }
    for (int i = 0; i < count; i++) {
        if (!is_long(&clips[i], i == film))
            continue;
        snprintf(num, sizeof(num), "%d kbit/s", j.kbps);
        fprintf(stderr, "convert %s, %s: %.0f s at %s\n", clips[i].name, i == film ? "the film" : "a long title",
                clip_seconds(&clips[i], clips[i].frames), num);
        clip_audio_encode(&j, &clips[i]);
        nmarks = menus_marks(m, i, marks, 4096);
        clip_video_encode(&j, &clips[i], j.kbps, marks, nmarks);
        clip_mux(&j, &clips[i]);
    }
    seconds = clip_seconds(&clips[film], clips[film].frames);
    clip_cover(&j, &clips[film], "icon0.png", 144, 80, seconds * 0.3);
    clip_cover(&j, &clips[film], "pic1.png", 480, 272, seconds * 0.3);
    write_image(&j, m, title);
    dvd_nav_close(j.nav);
    host_source_close(&j.src);
    return 0;
}

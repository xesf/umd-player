/* writetest: checks the dvd2umd writers against real discs. For each ISO given, every file
   the writers can make is parsed with the player's readers, written again from the parsed
   fields, and compared byte for byte with the original.
   writetest <iso>...      prints one line per disc; exit 1 if any file differs
   Files checked: every .CLP file in CLIPINF, and PLAYLIST.UMD. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_source.h"
#include "../src/core/iso9660.h"
#include "../src/core/umd_write.h"
#include "../src/core/umdv.h"

static uint8_t *read_file(iso_volume *v, const char *path, uint32_t *size)
{
    iso_entry e;
    uint8_t *buf;

    if (iso_find(v, path, &e) < 0 || e.is_dir)
        return NULL;
    buf = malloc(e.size ? e.size : 1);
    if (!buf || iso_read(v, &e, 0, buf, e.size) != (int64_t)e.size) {
        free(buf);
        return NULL;
    }
    *size = e.size;
    return buf;
}

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }

static int first_diff(const uint8_t *a, uint32_t na, const uint8_t *b, uint32_t nb)
{
    uint32_t n = na < nb ? na : nb;
    for (uint32_t i = 0; i < n; i++)
        if (a[i] != b[i])
            return (int)i;
    return na == nb ? -1 : (int)n;
}

/* Rebuilds one .CLP from what umdv_clip_parse reads plus the seek maps. 0 if identical. */
static int check_clp(const char *path, const uint8_t *orig, uint32_t size)
{
    static umdv_clip clip;
    umd_seek_list lists[1 + UMD_MUX_SUB_TRACKS];
    umd_clp_sub_map subs[UMD_MUX_SUB_TRACKS];
    uint32_t seek, maps, out_size;
    int sub_count = 0, d, rc = 0;
    uint8_t *out;

    if (umdv_clip_parse(orig, size, &clip) < 0) {
        printf("  %s: does not parse\n", path);
        return 1;
    }
    memset(lists, 0, sizeof(lists));
    seek = be32(orig + 0x0C);
    maps = be16(orig + seek + 6);
    for (uint32_t m = 0; m < maps && m <= UMD_MUX_SUB_TRACKS; m++) {
        const uint8_t *map = orig + seek + 8 + 10 * m;
        uint32_t n = be32(map + 2), off = be32(map + 6);
        umd_seek_list *l = &lists[m];
        l->e = calloc(n ? n : 1, sizeof(umd_seek_entry));
        l->count = l->cap = n;
        for (uint32_t k = 0; k < n; k++) {
            const uint8_t *e = orig + seek + 6 + off + 10 * k;
            l->e[k].flags = (uint16_t)be16(e);
            l->e[k].pts = be32(e + 2);
            l->e[k].sector = be32(e + 6);
        }
        if (m > 0) {
            subs[sub_count].sub_id = map[1];
            subs[sub_count].seek = l;
            sub_count++;
        }
    }
    out = umd_write_clp(clip.start_pts, clip.end_pts, clip.streams, clip.stream_count, &lists[0], subs, sub_count, &out_size);
    if (!out || (d = first_diff(out, out_size, orig, size)) >= 0) {
        printf("  %s: differs at byte 0x%x (%u bytes written, %u original)\n", path, out ? d : 0, out_size, size);
        rc = 1;
    }
    free(out);
    for (uint32_t m = 0; m < maps && m <= UMD_MUX_SUB_TRACKS; m++)
        free(lists[m].e);
    return rc;
}

/* Rebuilds PLAYLIST.UMD: names, items and mark times from umdv_playlist_parse; the order of
   the marks (chapters and events interleave) and the title flags from the file itself. */
static int check_playlist(const uint8_t *orig, uint32_t size)
{
    static umdv_playlist pl;
    static umd_pl_title titles[UMDV_MAX_TITLES];
    static umd_pl_item items[UMDV_MAX_ITEMS];
    static umd_pl_mark marks[UMDV_MAX_CHAPTERS + UMDV_MAX_EVENTS];
    uint32_t o = 0x136, out_size;
    int nm = 0, d, rc = 0;
    uint8_t *out;

    if (umdv_playlist_parse(orig, size, &pl) < 0) {
        printf("  PLAYLIST.UMD: does not parse\n");
        return 1;
    }
    for (int t = 0; t < pl.title_count; t++) {
        const umdv_title *ti = &pl.titles[t];
        uint32_t mk = o + be16(orig + o + 6), n = be16(orig + mk + 4);
        int ch = ti->first_chapter, ev = ti->first_event;
        titles[t].name = ti->name;
        titles[t].flags = orig[o + 0x28];
        titles[t].items = &items[ti->first_item];
        titles[t].item_count = ti->item_count;
        titles[t].marks = &marks[nm];
        titles[t].mark_count = (int)n;
        for (int i = 0; i < ti->item_count; i++) {
            const umdv_item *it = &pl.items[ti->first_item + i];
            memcpy(items[ti->first_item + i].clip, it->clip, sizeof(it->clip));
            items[ti->first_item + i].start_pts = it->start_pts;
            items[ti->first_item + i].end_pts = it->end_pts;
        }
        for (uint32_t m = 0; m < n; m++, nm++) {
            uint8_t type = orig[mk + 6 + 40 * m];
            const umdv_chapter *c = type == UMD_MARK_EVENT ? &pl.events[ev++] : &pl.chapters[ch++];
            marks[nm].type = type;
            marks[nm].item = c->item;
            marks[nm].pts = c->pts;
            marks[nm].data = c->data;
            memcpy(marks[nm].name, c->name, sizeof(c->name));
        }
        o += 4 + be32(orig + o);
    }
    out = umd_write_playlist(pl.name, titles, pl.title_count, &out_size);
    if (!out || (d = first_diff(out, out_size, orig, size)) >= 0) {
        printf("  PLAYLIST.UMD: differs at byte 0x%x (%u bytes written, %u original)\n", out ? d : 0, out_size, size);
        rc = 1;
    }
    free(out);
    return rc;
}

typedef struct walk_ctx {
    iso_volume *vol;
    int files, bad;
} walk_ctx;

static int each_file(void *user, const char *path, const iso_entry *e)
{
    walk_ctx *w = user;
    const char *dot = strrchr(path, '.');
    uint8_t *buf;
    uint32_t size;

    if (e->is_dir || !dot || strcmp(dot, ".CLP") != 0)
        return 0;
    if ((buf = read_file(w->vol, path, &size)) == NULL) {
        printf("  %s: cannot read\n", path);
        w->bad++;
        return 0;
    }
    w->files++;
    w->bad += check_clp(path, buf, size);
    free(buf);
    return 0;
}

int main(int argc, char **argv)
{
    static iso_volume vol;
    int fail = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: writetest <iso>...\n");
        return 2;
    }
    for (int i = 1; i < argc; i++) {
        umd_source src;
        walk_ctx w = {&vol, 0, 0};
        const char *name = strrchr(argv[i], '/') ? strrchr(argv[i], '/') + 1 : argv[i];

        if (host_source_open(&src, argv[i]) < 0 || iso_open(&vol, &src) < 0) {
            printf("FAIL  %s: cannot open\n", name);
            fail = 1;
            continue;
        }
        iso_walk(&vol, "UMD_VIDEO/CLIPINF", each_file, &w);
        {
            uint8_t *buf;
            uint32_t size;
            int bad_pl = 1;
            if ((buf = read_file(&vol, "UMD_VIDEO/PLAYLIST.UMD", &size)) != NULL) {
                bad_pl = check_playlist(buf, size);
                free(buf);
            }
            w.bad += bad_pl;
            printf("%s  %s: %d .CLP files, PLAYLIST.UMD %s, %d differ\n", w.bad ? "FAIL" : "ok  ", name, w.files,
                   bad_pl ? "differs" : "same", w.bad);
        }
        fail |= w.bad != 0;
        host_source_close(&src);
    }
    return fail;
}

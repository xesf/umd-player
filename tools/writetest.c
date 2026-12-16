/* writetest: checks the dvd2umd writers against real discs. For each ISO given, every file
   the writers can make is parsed with the player's readers, written again from the parsed
   fields, and compared byte for byte with the original.
   writetest <iso>...      prints one line per disc; exit 1 if any file differs */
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
        printf("%s  %s: %d .CLP files, %d differ\n", w.bad ? "FAIL" : "ok  ", name, w.files, w.bad);
        fail |= w.bad != 0;
        host_source_close(&src);
    }
    return fail;
}

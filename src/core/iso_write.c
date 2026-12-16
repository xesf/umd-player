/* ISO 9660 writer for UMD Video images. See iso_write.h. */
#include "iso_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTOR      2048
#define PVD_SECTOR  16
#define PATH_L      18                 /* type L path table, and its copy at 19 */
#define PATH_M      20                 /* type M, and its copy at 21 */
#define FIRST_DIR   22
#define FILE_ALIGN  16                 /* files after the first start on 16-sector boundaries */
#define XA_SIZE     14
#define CHUNK       (64 * 1024)

static void le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void be16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void le32(uint8_t *p, uint32_t v) { le16(p, v); le16(p + 2, v >> 16); }
static void be32(uint8_t *p, uint32_t v) { be16(p, v >> 16); be16(p + 2, v); }
static void both16(uint8_t *p, uint32_t v) { le16(p, v); be16(p + 2, v); }
static void both32(uint8_t *p, uint32_t v) { le32(p, v); be32(p + 4, v); }

static void pad_text(uint8_t *p, const char *s, size_t n)
{
    size_t len = strlen(s);
    memset(p, ' ', n);
    memcpy(p, s, len < n ? len : n);
}

void iso_w_init(iso_writer *w, const iso_w_date *date)
{
    memset(w, 0, sizeof(*w));
    w->nodes[0].is_dir = 1;            /* the root */
    w->count = 1;
    snprintf(w->system_id, sizeof(w->system_id), "UMD VIDEO");
    snprintf(w->application_id, sizeof(w->application_id), "UMD VIDEO");
    if (date)
        w->date = *date;
}

static int find_child(const iso_writer *w, int parent, const char *name, size_t len)
{
    for (int i = 1; i < w->count; i++)
        if (w->nodes[i].parent == parent && strlen(w->nodes[i].name) == len && memcmp(w->nodes[i].name, name, len) == 0)
            return i;
    return -1;
}

int iso_w_add(iso_writer *w, const char *path, uint64_t size, const uint8_t *data, iso_w_read_fn read, void *user)
{
    int parent = 0;

    if (size > 0xFFFFFFFFu || w->file_count >= ISO_W_MAX_NODES)
        return -1;
    for (;;) {
        const char *slash = strchr(path, '/');
        size_t len = slash ? (size_t)(slash - path) : strlen(path);
        int i = find_child(w, parent, path, len);
        iso_w_node *n;

        if (len == 0 || len >= ISO_W_NAME)
            return -1;
        if (i < 0) {
            if (w->count >= ISO_W_MAX_NODES)
                return -1;
            i = w->count++;
            n = &w->nodes[i];
            memset(n, 0, sizeof(*n));
            memcpy(n->name, path, len);
            n->parent = parent;
            n->is_dir = slash != NULL;
            if (!slash) {
                n->size = size;
                n->data = data;
                n->read = read;
                n->user = user;
                w->order[w->file_count++] = i;
            }
        } else if (!slash || !w->nodes[i].is_dir) {
            return -1;                 /* the same file twice, or a file used as a folder */
        }
        if (!slash)
            return 0;
        parent = i;
        path = slash + 1;
    }
}

/* ---- layout ---- */

static uint32_t record_size(size_t name_len) { return (uint32_t)(33 + name_len + (name_len % 2 == 0) + XA_SIZE); }

static int name_cmp(const iso_writer *w, int a, int b) { return strcmp(w->nodes[a].name, w->nodes[b].name); }

/* The children of a directory, sorted by name. Returns the count. */
static int children(const iso_writer *w, int dir, int *out)
{
    int n = 0;
    for (int i = 1; i < w->count; i++)
        if (w->nodes[i].parent == dir)
            out[n++] = i;
    for (int i = 1; i < n; i++)        /* insertion sort: a few entries */
        for (int j = i; j > 0 && name_cmp(w, out[j - 1], out[j]) > 0; j--) {
            int t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
        }
    return n;
}

/* Directories in path table order: by level, then by parent number, then by name. */
static int dir_order(iso_writer *w, int *dirs)
{
    int n = 1, kids[ISO_W_MAX_NODES];
    dirs[0] = 0;
    w->nodes[0].dir_index = 1;
    for (int k = 0; k < n; k++) {
        int c = children(w, dirs[k], kids);
        for (int i = 0; i < c; i++)
            if (w->nodes[kids[i]].is_dir) {
                dirs[n++] = kids[i];
                w->nodes[kids[i]].dir_index = n;
            }
    }
    return n;
}

static uint32_t dir_sectors(const iso_writer *w, int dir)
{
    int kids[ISO_W_MAX_NODES], c = children(w, dir, kids);
    uint32_t sectors = 1, used = 2 * record_size(1);
    for (int i = 0; i < c; i++) {
        uint32_t r = record_size(strlen(w->nodes[kids[i]].name));
        if (used + r > SECTOR) {       /* a record never crosses a sector */
            sectors++;
            used = 0;
        }
        used += r;
    }
    return sectors;
}

static void put_date7(uint8_t *p, const iso_w_date *d)
{
    p[0] = (uint8_t)(d->year > 1900 ? d->year - 1900 : 0);
    p[1] = (uint8_t)d->month;
    p[2] = (uint8_t)d->day;
    p[3] = (uint8_t)d->hour;
    p[4] = (uint8_t)d->minute;
    p[5] = (uint8_t)d->second;
    p[6] = 0;                          /* GMT offset */
}

static uint32_t put_record(uint8_t *p, const iso_w_node *n, const char *name, size_t name_len, const iso_w_date *d)
{
    uint32_t len = record_size(name_len);
    memset(p, 0, len);
    p[0] = (uint8_t)len;
    both32(p + 2, n->lba);
    both32(p + 10, n->is_dir ? n->sectors * SECTOR : (uint32_t)n->size);
    put_date7(p + 18, d);
    p[25] = n->is_dir ? 2 : 0;
    both16(p + 28, 1);
    p[32] = (uint8_t)name_len;
    memcpy(p + 33, name, name_len);
    p += 33 + name_len + (name_len % 2 == 0);
    p[4] = n->is_dir ? 0x8D : 0x0D;    /* XA attributes, as on the discs */
    p[5] = 0x55;
    p[6] = 'X';
    p[7] = 'A';
    return len;
}

static void build_dir(const iso_writer *w, int dir, uint8_t *buf)
{
    int kids[ISO_W_MAX_NODES], c = children(w, dir, kids);
    const iso_w_node *n = &w->nodes[dir];
    uint32_t pos = 0;
    static const char dot = 0, dotdot = 1;

    memset(buf, 0, (size_t)n->sectors * SECTOR);
    pos += put_record(buf + pos, n, &dot, 1, &w->date);
    pos += put_record(buf + pos, &w->nodes[n->parent], &dotdot, 1, &w->date);
    for (int i = 0; i < c; i++) {
        const iso_w_node *k = &w->nodes[kids[i]];
        uint32_t r = record_size(strlen(k->name));
        if (pos % SECTOR + r > SECTOR)
            pos = (pos / SECTOR + 1) * SECTOR;
        pos += put_record(buf + pos, k, k->name, strlen(k->name), &w->date);
    }
}

static uint32_t build_path_table(const iso_writer *w, const int *dirs, int n, uint8_t *buf, int big)
{
    uint32_t pos = 0;
    for (int k = 0; k < n; k++) {
        const iso_w_node *d = &w->nodes[dirs[k]];
        size_t len = k == 0 ? 1 : strlen(d->name);
        buf[pos] = (uint8_t)len;
        buf[pos + 1] = 0;
        if (big) {
            be32(buf + pos + 2, d->lba);
            be16(buf + pos + 6, (uint32_t)w->nodes[d->parent].dir_index);
        } else {
            le32(buf + pos + 2, d->lba);
            le16(buf + pos + 6, (uint32_t)w->nodes[d->parent].dir_index);
        }
        if (k == 0)
            buf[pos + 8] = 0;
        else
            memcpy(buf + pos + 8, d->name, len);
        pos += 8 + (uint32_t)len + (uint32_t)(len % 2);
    }
    return pos;
}

static void put_date17(uint8_t *p, const iso_w_date *d)
{
    char s[17];
    if (d) {
        snprintf(s, sizeof(s), "%04d%02d%02d%02d%02d%02d00", d->year % 10000, d->month % 100, d->day % 100,
                 d->hour % 100, d->minute % 100, d->second % 100);
        memcpy(p, s, 16);
    } else {
        memset(p, '0', 16);
    }
    p[16] = 0;
}

static void build_pvd(const iso_writer *w, uint8_t *p, uint32_t path_size)
{
    memset(p, 0, SECTOR);
    p[0] = 1;
    memcpy(p + 1, "CD001", 5);
    p[6] = 1;
    pad_text(p + 8, w->system_id, 32);
    pad_text(p + 40, w->volume_id, 32);
    both32(p + 80, w->total_sectors);
    both16(p + 120, 1);                /* volume set size */
    both16(p + 124, 1);                /* volume sequence number */
    both16(p + 128, SECTOR);
    both32(p + 132, path_size);
    le32(p + 140, PATH_L);
    le32(p + 144, PATH_L + 1);
    be32(p + 148, PATH_M);
    be32(p + 152, PATH_M + 1);
    {
        static const char dot = 0;
        uint8_t rec[64];
        uint32_t len = put_record(rec, &w->nodes[0], &dot, 1, &w->date);
        memcpy(p + 156, rec, 34);      /* the root record, without the XA field */
        p[156] = 34;
        (void)len;
    }
    pad_text(p + 190, "", 128);        /* volume set */
    pad_text(p + 318, "", 128);        /* publisher */
    pad_text(p + 446, "", 128);        /* data preparer */
    pad_text(p + 574, w->application_id, 128);
    pad_text(p + 702, "", 37);         /* copyright file */
    pad_text(p + 739, "", 37);         /* abstract file */
    pad_text(p + 776, "", 37);         /* bibliographic file */
    put_date17(p + 813, &w->date);     /* creation */
    put_date17(p + 830, NULL);         /* modification, expiration, effective: zero on the discs */
    put_date17(p + 847, NULL);
    put_date17(p + 864, NULL);
    p[881] = 1;                        /* file structure version */
    pad_text(p + 883, w->application_use, 512);
}

/* ---- writing ---- */

static int write_zero_sectors(iso_w_write_fn write, void *user, uint32_t count, const uint8_t *zero)
{
    while (count > 0) {
        uint32_t n = count > CHUNK / SECTOR ? CHUNK / SECTOR : count;
        if (write(user, zero, n * SECTOR) != 0)
            return -1;
        count -= n;
    }
    return 0;
}

static int write_file(const iso_w_node *n, iso_w_write_fn write, void *user, uint8_t *buf)
{
    uint64_t off = 0;
    while (off < n->size) {
        uint32_t len = n->size - off > CHUNK ? CHUNK : (uint32_t)(n->size - off), out = len;
        if (n->data) {
            memcpy(buf, n->data + off, len);
        } else {
            uint32_t got = 0;
            while (got < len) {
                int64_t r = n->read(n->user, off + got, buf + got, len - got);
                if (r <= 0)
                    return -1;
                got += (uint32_t)r;
            }
        }
        if (len % SECTOR) {            /* the last sector: zero after the end */
            out = (len / SECTOR + 1) * SECTOR;
            memset(buf + len, 0, out - len);
        }
        if (write(user, buf, out) != 0)
            return -1;
        off += len;
    }
    return 0;
}

int iso_w_write(iso_writer *w, iso_w_write_fn write, void *user)
{
    int dirs[ISO_W_MAX_NODES], ndirs = dir_order(w, dirs), rc = -1;
    uint32_t pos = FIRST_DIR, path_size;
    uint8_t *buf = malloc(CHUNK), *zero = calloc(1, CHUNK), *dirbuf = NULL;
    uint8_t path_l[SECTOR], path_m[SECTOR], pvd[SECTOR];

    if (!buf || !zero)
        goto done;
    for (int k = 0; k < ndirs; k++) {
        iso_w_node *d = &w->nodes[dirs[k]];
        d->sectors = dir_sectors(w, dirs[k]);
        d->lba = pos;
        pos += d->sectors;
    }
    for (int k = 0; k < w->file_count; k++) {
        iso_w_node *f = &w->nodes[w->order[k]];
        if (k > 0)
            pos = (pos + FILE_ALIGN - 1) / FILE_ALIGN * FILE_ALIGN;
        f->lba = pos;
        f->sectors = (uint32_t)((f->size + SECTOR - 1) / SECTOR);
        pos += f->sectors;
    }
    w->total_sectors = (pos + FILE_ALIGN - 1) / FILE_ALIGN * FILE_ALIGN;
    if (w->total_sectors < w->min_sectors)
        w->total_sectors = (w->min_sectors + FILE_ALIGN - 1) / FILE_ALIGN * FILE_ALIGN;

    memset(path_l, 0, sizeof(path_l));
    memset(path_m, 0, sizeof(path_m));
    path_size = build_path_table(w, dirs, ndirs, path_l, 0);
    if (path_size > SECTOR)
        goto done;
    build_path_table(w, dirs, ndirs, path_m, 1);
    build_pvd(w, pvd, path_size);

    if (write_zero_sectors(write, user, PVD_SECTOR, zero) < 0 || write(user, pvd, SECTOR) != 0)
        goto done;
    memset(buf, 0, SECTOR);            /* the terminator */
    buf[0] = 0xFF;
    memcpy(buf + 1, "CD001", 5);
    buf[6] = 1;
    if (write(user, buf, SECTOR) != 0 || write(user, path_l, SECTOR) != 0 || write(user, path_l, SECTOR) != 0 ||
        write(user, path_m, SECTOR) != 0 || write(user, path_m, SECTOR) != 0)
        goto done;
    pos = FIRST_DIR;
    for (int k = 0; k < ndirs; k++) {
        iso_w_node *d = &w->nodes[dirs[k]];
        uint8_t *b = realloc(dirbuf, (size_t)d->sectors * SECTOR);
        if (!b)
            goto done;
        dirbuf = b;
        build_dir(w, dirs[k], dirbuf);
        if (write(user, dirbuf, d->sectors * SECTOR) != 0)
            goto done;
        pos += d->sectors;
    }
    for (int k = 0; k < w->file_count; k++) {
        const iso_w_node *f = &w->nodes[w->order[k]];
        if (write_zero_sectors(write, user, f->lba - pos, zero) < 0 || write_file(f, write, user, buf) < 0)
            goto done;
        pos = f->lba + f->sectors;
    }
    if (write_zero_sectors(write, user, w->total_sectors - pos, zero) < 0)
        goto done;
    rc = 0;
done:
    free(buf);
    free(zero);
    free(dirbuf);
    return rc;
}

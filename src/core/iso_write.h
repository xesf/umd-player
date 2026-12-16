#ifndef ISO_WRITE_H
#define ISO_WRITE_H

#include <stdint.h>

/* Writes an ISO 9660 image laid out like a UMD Video disc (docs/formats/umd-video.md, "Volume
   descriptor and file placement"): the volume descriptor at sector 16, the path tables at 18 to
   21, the directories from sector 22, then the files in the order they were added. The first
   file follows the directories; every other file starts on a multiple of 16 sectors, and the
   image ends on one. Directory records carry the discs' 14-byte XA field and no ";1" suffix,
   and are sorted by name as ISO 9660 asks. File contents come from memory or a read callback,
   so a 1.8 GB .MPS file is never held in memory. */

#define ISO_W_MAX_NODES 512
#define ISO_W_NAME      32

typedef int64_t (*iso_w_read_fn)(void *user, uint64_t off, void *dst, uint32_t len);
typedef int (*iso_w_write_fn)(void *user, const void *data, uint32_t len);    /* 0 on success */

typedef struct iso_w_date {
    int year, month, day, hour, minute, second;   /* UTC */
} iso_w_date;

typedef struct iso_w_node {
    char name[ISO_W_NAME];
    int is_dir;
    int parent;                  /* node index; the root is node 0 and its own parent */
    uint64_t size;
    const uint8_t *data;         /* contents, or NULL to use read */
    iso_w_read_fn read;
    void *user;
    uint32_t lba, sectors;       /* set by iso_w_write */
    int dir_index;               /* directories: 1-based number in the path table */
} iso_w_node;

typedef struct iso_writer {
    iso_w_node nodes[ISO_W_MAX_NODES];
    int count;
    int order[ISO_W_MAX_NODES];  /* files in the order added */
    int file_count;
    char system_id[33];          /* "UMD VIDEO" */
    char volume_id[33];          /* spaces on the discs */
    char application_id[129];    /* "UMD VIDEO" */
    char application_use[513];   /* the UMD_DATA.BIN text without its last field */
    iso_w_date date;
    uint32_t min_sectors;        /* pad the image to at least this size (0: no padding) */
    uint32_t total_sectors;      /* set by iso_w_write */
} iso_writer;

void iso_w_init(iso_writer *w, const iso_w_date *date);

/* Adds a file at a path like "UMD_VIDEO/STREAM/00001.MPS"; missing directories are made. data
   (size bytes) must stay valid until iso_w_write, or give read and user. Returns 0, or -1 when
   the name is too long, a file is over 4 GB, or there are too many entries. */
int iso_w_add(iso_writer *w, const char *path, uint64_t size, const uint8_t *data, iso_w_read_fn read, void *user);

/* Lays out and writes the whole image. Returns 0, or -1 on a read or write error. */
int iso_w_write(iso_writer *w, iso_w_write_fn write, void *user);

#endif

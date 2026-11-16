#ifndef ISO9660_H
#define ISO9660_H

#include <stddef.h>
#include <stdint.h>
#include "umd_source.h"

#define ISO_MAX_NAME 64
#define ISO_MAX_PATH 256

typedef struct iso_entry {
    uint32_t lba;
    uint32_t size;
    uint8_t is_dir;
    char name[ISO_MAX_NAME]; /* without the ";1" version suffix */
} iso_entry;

typedef struct iso_volume {
    const umd_source *src;
    iso_entry root;
    char volume_id[33];
    uint32_t sector_count;
    int udf;                         /* no ISO 9660 file system: UDF (udf.c); directories are
                                        iso_entry with lba = their ICB, files one extent */
    uint32_t udf_part;               /* the UDF partition's first sector */
    uint8_t sector[UMD_SECTOR_SIZE]; /* scratch for directory and partial reads */
} iso_volume;

/* Returns 0 on success, negative on error. An image without ISO 9660 but with UDF (some DVD
   images) opens too; iso_walk does not work on it. */
int iso_open(iso_volume *v, const umd_source *src);

/* udf.c, for iso9660.c */
int udf_mount(iso_volume *v);
int udf_find_in_dir(iso_volume *v, const iso_entry *dir, const char *name, size_t len, iso_entry *out);

/* Path like "UMD_VIDEO/PLAYLIST.UMD". Case-insensitive. */
int iso_find(iso_volume *v, const char *path, iso_entry *out);

/* Callback returns nonzero to stop the walk. */
typedef int (*iso_walk_fn)(void *user, const char *path, const iso_entry *e);

/* Recursive, depth first. Pass "" or "/" for the root. */
int iso_walk(iso_volume *v, const char *dir_path, iso_walk_fn fn, void *user);

/* Reads up to len bytes at byte offset off of a file. Returns the bytes read or negative. */
int64_t iso_read(iso_volume *v, const iso_entry *e, uint64_t off, void *dst, uint32_t len);

#endif

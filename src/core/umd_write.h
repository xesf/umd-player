#ifndef UMD_WRITE_H
#define UMD_WRITE_H

#include <stdint.h>
#include "umd_mux.h"
#include "umdv.h"

/* Writers for the UMD Video navigation files, the reverse of umdv.c and sfo.c. Layouts are in
   docs/formats/umd-video.md; fields the readers skip get the value every test disc has.
   Each returns a malloc'd buffer and its size in *size, or NULL on no memory. */

/* A subtitle track's seek entries, one for each unit. */
typedef struct umd_clp_sub_map {
    uint8_t sub_id;                  /* 0x80-0x9F */
    const umd_seek_list *seek;
} umd_clp_sub_map;

/* CLIPINF/NNNNN.CLP: the stream table (streams in the order given; each stream's attr[] is
   written as it is), then the seek table: the video map, then one map for each subtitle track. */
uint8_t *umd_write_clp(uint32_t start_pts, uint32_t end_pts, const umdv_stream *streams, int stream_count,
                       const umd_seek_list *video, const umd_clp_sub_map *subs, int sub_count,
                       uint32_t *size);

/* PLAYLIST.UMD. Marks are written in the order given: chapters (type UMD_MARK_CHAPTER) and
   events (UMD_MARK_EVENT) can interleave, as on the discs. */
#define UMD_MARK_CHAPTER 0x05
#define UMD_MARK_EVENT   0x10
#define UMD_TITLE_NO_SKIP 0x10         /* title flag seen on logos, blanks and menu videos only */

typedef struct umd_pl_item {
    char clip[9];                    /* "00001" */
    uint32_t start_pts, end_pts;
} umd_pl_item;

typedef struct umd_pl_mark {
    uint8_t type;
    uint16_t item;                   /* the title's item the time belongs to */
    uint32_t pts;
    uint32_t data;
    char name[25];
} umd_pl_mark;

typedef struct umd_pl_title {
    const char *name;                /* up to 255 bytes, for example "Main Movie" */
    uint8_t flags;                   /* 0, or UMD_TITLE_NO_SKIP */
    const umd_pl_item *items;
    int item_count;
    const umd_pl_mark *marks;
    int mark_count;
} umd_pl_title;

uint8_t *umd_write_playlist(const char *name, const umd_pl_title *titles, int title_count, uint32_t *size);

/* PARAM.SFO. Keys must be given sorted by name (PARENTAL_LEVEL, PSP_SYSTEM_VER, TITLE); a
   string's max is its slot size (TITLE: 128). */
typedef struct umd_sfo_key {
    const char *key;
    const char *str;                 /* NULL for a number */
    uint32_t num;
    uint32_t max;
} umd_sfo_key;

uint8_t *umd_write_sfo(const umd_sfo_key *keys, int count, uint32_t *size);

/* UMD_DATA.BIN, 48 bytes: "<short title>|<disc ID>|0002|V", 13 zero bytes and "|". The short
   title is padded with spaces so that it and the ID take 26 characters, as on every test disc. */
#define UMD_DATA_SIZE 48
int umd_write_umd_data(const char *short_title, const char *disc_id, uint8_t out[UMD_DATA_SIZE]);

#endif

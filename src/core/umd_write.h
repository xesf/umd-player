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

#endif

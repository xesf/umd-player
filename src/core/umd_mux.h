#ifndef UMD_MUX_H
#define UMD_MUX_H

#include <stdint.h>

/* Writes a UMD Video .MPS clip: 2048-byte MPEG-2 program stream packs with the layout of the
   commercial discs (docs/formats/umd-video.md, "Packs" and "Navigation packet"):
   - one PES packet per pack; each GOP starts with a navigation pack (system header, 0xBF
     packet, first video packet), and its last video pack is padded;
   - packets are sent as late as the discs send them: video and subtitles 1.0 s before their
     decoding time, audio 10 frames (0.427 s) before its presentation time; the SCR moves on by
     one pack time (10 Mbit/s) or jumps to the next packet's release time;
   - a video seek entry for each GOP and a subtitle seek entry for each unit, for the .CLP.

   Feeding order: audio frames and subtitle units first, then the GOP they play with. Before
   umd_mux_gop, give every audio frame and subtitle unit up to at least 1 s after the GOP's last
   decoding time, or the clip's end; the muxer keeps what it cannot send yet. Times are 90 kHz. */

#define UMD_MUX_PACK          2048
#define UMD_MUX_AUDIO_TRACKS  16
#define UMD_MUX_SUB_TRACKS    32

typedef int (*umd_mux_write_fn)(void *user, const uint8_t *pack);   /* 0 on success */

typedef struct umd_mux_au {
    const uint8_t *data;      /* Annex B, starting with the access unit delimiter */
    uint32_t size;
    uint64_t pts, dts;
    uint8_t pic_struct;       /* SEI pic_struct: 1 or 2 for a field, 3 to 6 for pulldown */
    uint8_t ref;              /* nal_ref_idc != 0 */
} umd_mux_au;

typedef struct umd_seek_entry {
    uint16_t flags;
    uint32_t pts;
    uint32_t sector;
} umd_seek_entry;

typedef struct umd_seek_list {
    umd_seek_entry *e;
    uint32_t count, cap;
} umd_seek_list;

typedef struct umd_mux_queue {   /* bytes of a stream waiting to be sent */
    uint8_t *buf;
    uint32_t len, cap;
    uint32_t head;               /* bytes before head are sent */
    uint64_t pos;                /* stream position of buf[0] */
    struct umd_mux_mark { uint64_t pos; uint64_t pts; uint32_t size; } *marks;   /* units */
    uint32_t mark_count, mark_cap, mark_head;
} umd_mux_queue;

typedef struct umd_mux_stats {
    uint32_t packs, nav_packs, video_packs, audio_packs, sub_packs;
    uint32_t late_video, late_audio, late_sub;    /* packets that reached the SCR after their time */
    int64_t min_video_margin;                     /* smallest DTS - SCR of a video packet, 90 kHz */
} umd_mux_stats;

typedef struct umd_mux {
    umd_mux_write_fn write;
    void *user;
    uint64_t scr5;               /* SCR of the last pack, in 1/5 of a 27 MHz tick; 0 before */
    int started;
    uint32_t sector;             /* packs written */
    uint8_t audio_on[UMD_MUX_AUDIO_TRACKS], sub_on[UMD_MUX_SUB_TRACKS];
    uint8_t audio_ext[UMD_MUX_AUDIO_TRACKS];   /* first packet of the track in this GOP sent */
    umd_mux_queue audio[UMD_MUX_AUDIO_TRACKS];
    umd_mux_queue sub[UMD_MUX_SUB_TRACKS];
    uint32_t sub_left[UMD_MUX_SUB_TRACKS];     /* bytes of the open unit still to send */
    int ended;                   /* umd_mux_finish: send everything */
    uint64_t last_video_ts;      /* DTS of the last video packet with a time stamp */
    umd_seek_list video_seek, sub_seek[UMD_MUX_SUB_TRACKS];
    int buffering;               /* inside umd_mux_gop: packs go to gop[] until the 0xBF packet is known */
    uint8_t *gop;                /* packs of the GOP being built */
    uint32_t gop_packs, gop_cap;
    umd_mux_stats stats;
    uint8_t tmp[UMD_MUX_PACK];
} umd_mux;

void umd_mux_init(umd_mux *m, umd_mux_write_fn write, void *user);
void umd_mux_free(umd_mux *m);

/* Frame: one ATRAC3plus frame with its 8-byte 0F D0 header. Unit: a subtitle unit (18-byte
   header and PNG). track: the substream, 0x00-0x0F or 0x80-0x9F. Returns 0, -1 on no memory. */
int umd_mux_audio(umd_mux *m, int track, const uint8_t *frame, uint32_t size, uint64_t pts);
int umd_mux_subtitle(umd_mux *m, int track, const uint8_t *unit, uint32_t size, uint64_t pts);

/* One GOP in decoding order; aus[0] starts it (SPS, PPS and an I picture). Returns 0, or -1 on
   a write error or no memory. */
int umd_mux_gop(umd_mux *m, const umd_mux_au *aus, int count);

/* Sends what is left. Returns 0 or -1. */
int umd_mux_finish(umd_mux *m);

/* The PTS as the PES header and the .CLP store it: 33 bits in 5 bytes, with marker bits.
   prefix: 2 for a PTS alone, 3 for a PTS followed by a DTS, 1 for that DTS. */
void umd_put_ts(uint8_t *p, int prefix, uint64_t ts);

#endif

/* umdremux: Phase 1 of dvd2umd (docs/plan/dvd-to-umd.md). Takes one clip of a UMD Video ISO
   apart and muxes it again with umd_mux.c, then checks the result.
   umdremux <iso> <clip> <out.mps> [out.clp]
   umdremux <iso> -o <out.iso> <work folder>

   clip is the clip name, for example 00001. Every audio and subtitle track is kept. The check
   demuxes the original and the new .MPS with demux.c and compares every video access unit,
   audio frame and subtitle unit (bytes and times), and prints the muxer's statistics.
   With -o, every clip is remuxed into the work folder and a new image is written with
   iso_write.c: the menus, covers and playlist copied, without ICON1.PMF, SND0.AT3 and
   PSP_GAME/, as Phase 1 of the plan asks. Options for the test images: --no-resource (no
   menus), --icon0 <png>, --pad <bytes> (a larger image), --audio <raw frames> (audio track 0
   of the longest clip replaced by 688-byte frames from atracdenc, Phase 2). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_source.h"
#include "../src/core/demux.h"
#include "../src/core/h264.h"
#include "../src/core/iso9660.h"
#include "../src/core/iso_write.h"
#include "../src/core/umd_mux.h"
#include "../src/core/umd_write.h"
#include "../src/core/umdv.h"
#include "../src/core/vtiming.h"

/* Options of -o, for the test images of Phase 1 and 2. */
static struct {
    int no_resource;                   /* leave out UMD_VIDEO/RESOURCE */
    const char *icon0;                 /* a PNG file to use as ICON0.PNG */
    uint64_t pad;                      /* make the image at least this many bytes */
    const char *audio_raw;             /* raw 688-byte ATRAC3plus frames for audio track 0 of the longest clip */
    char audio_clip[8];
    FILE *audio_f;
    uint32_t audio_replaced;
} opt;

#define AT3P_DELAY_FRAMES 2            /* atracdenc's delay is 4464 samples: drop 2 frames */

#define DTS_DELAY 4505                 /* 3 fields at 59.94 Hz: the discs' DTS lag (90 kHz) */

typedef struct au_meta {
    uint64_t pts, dts;
    uint32_t size;
    uint8_t pic_struct, ref, gop_start, timed;
} au_meta;

typedef struct mps_reader {
    iso_volume *vol;
    iso_entry e;
    FILE *f;
} mps_reader;

static int64_t read_iso(void *user, uint64_t off, void *dst, uint32_t len)
{
    mps_reader *r = user;
    if (off >= r->e.size)
        return 0;
    if (off + len > r->e.size)
        len = (uint32_t)(r->e.size - off);
    return iso_read(r->vol, &r->e, off, dst, len);
}

static int64_t read_file(void *user, uint64_t off, void *dst, uint32_t len)
{
    mps_reader *r = user;
    if (fseeko(r->f, (off_t)off, SEEK_SET) != 0)
        return -1;
    return (int64_t)fread(dst, 1, len, r->f);
}

static uint8_t *read_iso_file(iso_volume *v, const char *path, uint32_t *size)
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

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* Pass 1: the time, size, pic_struct and reference flag of every access unit. */
static au_meta *scan_video(demux_read_fn rd, void *user, uint32_t *count)
{
    static demux dmx;
    static h264_parser h264;
    static vtiming vt;
    demux_unit u;
    au_meta *m = NULL;
    uint32_t n = 0, cap = 0, done = 0;
    int started = 0;
    uint64_t *sorted;

    h264_parser_init(&h264);
    demux_init(&dmx, rd, user);
    demux_select_mask(&dmx, 0, 0);
    while (demux_next(&dmx, &u) > 0) {
        h264_au_info info;
        if (u.type != DEMUX_VIDEO || h264_parse_au(&h264, u.data, u.size, &info) != 0)
            continue;
        if (!started) {
            vtiming_reset(&vt, &h264.sps);
            started = 1;
        }
        if (n == cap) {
            cap = cap ? cap * 2 : 4096;
            m = realloc(m, cap * sizeof(*m));
        }
        memset(&m[n], 0, sizeof(m[n]));
        m[n].size = u.size;
        m[n].pic_struct = info.pic_struct < 0 ? 0 : (uint8_t)info.pic_struct;
        m[n].ref = info.nal_ref_idc != 0;
        m[n].gop_start = info.has_sps != 0;
        vtiming_push(&vt, &info, u.pts);
        n++;
        while (done < n) {
            uint64_t pts;
            int r = vtiming_get(&vt, done, &pts);
            if (r == 0)
                break;
            m[done].pts = r == 1 ? pts : 0;
            m[done].timed = r == 1;
            done++;
        }
    }
    vtiming_finish(&vt);
    while (done < n) {
        uint64_t pts;
        int r = vtiming_get(&vt, done, &pts);
        m[done].pts = r == 1 ? pts : 0;
        m[done].timed = r == 1;
        done++;
    }
    demux_free(&dmx);
    /* DTS: the i-th smallest PTS, DTS_DELAY earlier, as on the discs. */
    sorted = malloc((n ? n : 1) * sizeof(uint64_t));
    for (uint32_t i = 0; i < n; i++)
        sorted[i] = m[i].pts;
    qsort(sorted, n, sizeof(uint64_t), cmp_u64);
    for (uint32_t i = 0; i < n; i++)
        m[i].dts = sorted[i] > DTS_DELAY ? sorted[i] - DTS_DELAY : 0;
    free(sorted);
    *count = n;
    return m;
}

typedef struct out_ctx {
    FILE *f;
} out_ctx;

static int write_pack(void *user, const uint8_t *pack)
{
    out_ctx *o = user;
    return fwrite(pack, 1, UMD_MUX_PACK, o->f) == UMD_MUX_PACK ? 0 : -1;
}

typedef struct gop_buf {
    uint8_t *data;
    uint32_t len, cap;
    umd_mux_au *aus;
    uint32_t count, cap_aus;
    uint64_t last_dts;
} gop_buf;

static void gop_add(gop_buf *g, const uint8_t *d, uint32_t size, const au_meta *m)
{
    if (g->len + size > g->cap) {
        while (g->len + size > g->cap)
            g->cap = g->cap ? g->cap * 2 : 1 << 20;
        g->data = realloc(g->data, g->cap);
    }
    if (g->count == g->cap_aus) {
        g->cap_aus = g->cap_aus ? g->cap_aus * 2 : 128;
        g->aus = realloc(g->aus, g->cap_aus * sizeof(umd_mux_au));
    }
    memcpy(g->data + g->len, d, size);
    g->aus[g->count].data = (const uint8_t *)(uintptr_t)g->len;   /* offset until flushed */
    g->aus[g->count].size = size;
    g->aus[g->count].pts = m->pts;
    g->aus[g->count].dts = m->dts;
    g->aus[g->count].pic_struct = m->pic_struct;
    g->aus[g->count].ref = m->ref;
    g->count++;
    g->len += size;
    g->last_dts = m->dts;
}

static int gop_flush(umd_mux *mx, gop_buf *g)
{
    int r;
    if (g->count == 0)
        return 0;
    for (uint32_t i = 0; i < g->count; i++)
        g->aus[i].data = g->data + (uintptr_t)g->aus[i].data;
    r = umd_mux_gop(mx, g->aus, (int)g->count);
    g->len = 0;
    g->count = 0;
    return r;
}

/* Compares the units of two clips: returns the number of differences. */
static long compare(demux_read_fn ra, void *ua, demux_read_fn rb, void *ub, uint32_t audio_mask, uint32_t sub_mask,
                    const au_meta *meta, uint32_t meta_count)
{
    static demux da, db;
    demux_unit a, b;
    long diffs = 0, counts[3] = {0, 0, 0};
    uint8_t *copy = NULL;
    uint32_t copy_cap = 0, vi = 0;

    /* The two muxes interleave differently, so compare each stream on its own. */
    for (int kind = DEMUX_VIDEO; kind <= DEMUX_SUBTITLE; kind++) {
        for (int track = 0; track < (kind == DEMUX_VIDEO ? 1 : kind == DEMUX_AUDIO ? 16 : 32); track++) {
            uint32_t am = kind == DEMUX_AUDIO ? 1u << track : 0, sm = kind == DEMUX_SUBTITLE ? 1u << track : 0;
            int ra_, rb_;
            if ((kind == DEMUX_AUDIO && !(audio_mask & am)) || (kind == DEMUX_SUBTITLE && !(sub_mask & sm)))
                continue;
            demux_init(&da, ra, ua);
            demux_init(&db, rb, ub);
            demux_select_mask(&da, am, sm);
            demux_select_mask(&db, am, sm);
            vi = 0;
            for (;;) {
                do ra_ = demux_next(&da, &a); while (ra_ > 0 && a.type != kind);
                if (ra_ > 0) {
                    if (a.size > copy_cap) {
                        copy_cap = a.size * 2;
                        copy = realloc(copy, copy_cap);
                    }
                    memcpy(copy, a.data, a.size);
                }
                do rb_ = demux_next(&db, &b); while (rb_ > 0 && b.type != kind);
                if (ra_ <= 0 || rb_ <= 0) {
                    if ((ra_ > 0) != (rb_ > 0)) {
                        printf("  %s track %d: one clip ends first\n", kind == DEMUX_VIDEO ? "video" : kind == DEMUX_AUDIO ? "audio" : "subtitle", track);
                        diffs++;
                    }
                    break;
                }
                counts[kind - 1]++;
                if (a.size != b.size || memcmp(copy, b.data, a.size) != 0) {
                    if (diffs < 10)
                        printf("  %s track %d unit %ld: data differs (%u and %u bytes)\n", kind == DEMUX_VIDEO ? "video" : kind == DEMUX_AUDIO ? "audio" : "subtitle", track, counts[kind - 1], a.size, b.size);
                    diffs++;
                }
                /* Audio and subtitle units carry their own PTS. A video unit has one only where
                   the mux put a time stamp: then it must be the access unit's time. */
                if (kind != DEMUX_VIDEO && a.pts != b.pts) {
                    if (diffs < 10)
                        printf("  %s track %d unit %ld: PTS %llu and %llu\n", kind == DEMUX_AUDIO ? "audio" : "subtitle", track, counts[kind - 1], (unsigned long long)a.pts, (unsigned long long)b.pts);
                    diffs++;
                }
                if (kind == DEMUX_VIDEO) {
                    /* A packet without a DTS means DTS = PTS; the demuxer reports either. */
                    if (vi < meta_count && b.pts != PS_NO_TS &&
                        (b.pts != meta[vi].pts || (b.dts != meta[vi].dts && !(b.dts == PS_NO_TS && meta[vi].dts == meta[vi].pts)))) {
                        if (diffs < 10)
                            printf("  video unit %u: PTS/DTS %llu/%llu, expected %llu/%llu\n", vi, (unsigned long long)b.pts, (unsigned long long)b.dts, (unsigned long long)meta[vi].pts, (unsigned long long)meta[vi].dts);
                        diffs++;
                    }
                    vi++;
                }
            }
            demux_free(&da);
            demux_free(&db);
        }
    }
    printf("compared: %ld access units, %ld audio frames, %ld subtitle units: %ld differences\n", counts[0], counts[1], counts[2], diffs);
    free(copy);
    return diffs;
}

/* Remuxes one clip into out_mps and writes its new .CLP to out_clp. Returns the number of
   problems: differences found by the check, late packets, or errors. */
static long remux_clip(iso_volume *vol, const char *name, const char *out_mps, const char *out_clp)
{
    static umdv_clip clip;
    static demux dmx;
    static umd_mux mx;
    mps_reader in = {0}, out = {0};
    out_ctx oc;
    char path[256];
    uint8_t *clp;
    uint32_t clp_size, audio_mask = 0, sub_mask = 0, n_meta, vi = 0;
    au_meta *meta;
    demux_unit u;
    gop_buf gops[2];
    int cur = 0;
    uint64_t fed_audio = 0;
    long problems;

    snprintf(path, sizeof(path), "UMD_VIDEO/CLIPINF/%s.CLP", name);
    if ((clp = read_iso_file(vol, path, &clp_size)) == NULL || umdv_clip_parse(clp, clp_size, &clip) < 0) {
        fprintf(stderr, "cannot read %s\n", path);
        return 1;
    }
    snprintf(path, sizeof(path), "UMD_VIDEO/STREAM/%s.MPS", name);
    in.vol = vol;
    if (iso_find(vol, path, &in.e) < 0) {
        fprintf(stderr, "cannot find %s\n", path);
        free(clp);
        return 1;
    }
    for (int i = 0; i < clip.stream_count; i++) {
        if (clip.streams[i].kind == UMDV_STREAM_AUDIO)
            audio_mask |= 1u << clip.streams[i].sub_id;
        if (clip.streams[i].kind == UMDV_STREAM_SUBTITLE)
            sub_mask |= 1u << (clip.streams[i].sub_id - DEMUX_SUB_FIRST);
    }

    meta = scan_video(read_iso, &in, &n_meta);
    {
        uint32_t untimed = 0, bad_dts = 0, gopn = 0;
        for (uint32_t i = 0; i < n_meta; i++) {
            untimed += !meta[i].timed;
            bad_dts += meta[i].dts > meta[i].pts;
            gopn += meta[i].gop_start;
        }
        printf("clip %s: %u access units in %u GOPs, %u without a time, %u with DTS after PTS\n", name, n_meta, gopn, untimed, bad_dts);
    }

    if ((oc.f = fopen(out_mps, "wb")) == NULL) {
        fprintf(stderr, "cannot create %s\n", out_mps);
        return 1;
    }
    umd_mux_init(&mx, write_pack, &oc);
    memset(gops, 0, sizeof(gops));
    demux_init(&dmx, read_iso, &in);
    demux_select_mask(&dmx, audio_mask, sub_mask);
    /* Pass 2. A finished GOP waits in gops[] until the audio read reaches 1 s past its end. */
    while (demux_next(&dmx, &u) > 0) {
        if (u.type == DEMUX_AUDIO) {
            uint8_t frame[8 + 688];
            if (opt.audio_f && u.sub_id == 0 && strcmp(name, opt.audio_clip) == 0 &&
                fread(frame + 8, 1, 688, opt.audio_f) == 688) {
                static const uint8_t hdr[8] = {0x0F, 0xD0, 0x48, 0x55, 0, 0, 0, 0};
                memcpy(frame, hdr, 8);
                umd_mux_audio(&mx, u.sub_id, frame, sizeof(frame), u.pts);
                opt.audio_replaced++;
            } else {
                umd_mux_audio(&mx, u.sub_id, u.data, u.size, u.pts);
            }
            if (u.pts > fed_audio)
                fed_audio = u.pts;
        } else if (u.type == DEMUX_SUBTITLE) {
            umd_mux_subtitle(&mx, u.sub_id, u.data, u.size, u.pts);
        } else if (u.type == DEMUX_VIDEO && vi < n_meta) {
            if (meta[vi].gop_start && gops[cur].count) {
                if (gops[cur ^ 1].count && gop_flush(&mx, &gops[cur ^ 1]) < 0)
                    return 1;
                cur ^= 1;
            }
            gop_add(&gops[cur], u.data, u.size, &meta[vi]);
            vi++;
        }
        if (gops[cur ^ 1].count && (audio_mask == 0 || fed_audio > gops[cur ^ 1].last_dts + 90000))
            if (gop_flush(&mx, &gops[cur ^ 1]) < 0)
                return 1;
    }
    if (gop_flush(&mx, &gops[cur ^ 1]) < 0 || gop_flush(&mx, &gops[cur]) < 0 || umd_mux_finish(&mx) < 0) {
        fprintf(stderr, "mux error\n");
        return 1;
    }
    demux_free(&dmx);
    for (int g = 0; g < 2; g++) {
        free(gops[g].data);
        free(gops[g].aus);
    }
    if (fclose(oc.f) != 0)
        return 1;
    printf("muxed: %u packs (original %u), %u GOPs; late packets: video %u, audio %u, subtitle %u; smallest video lead %.3f s\n",
           mx.stats.packs, (unsigned)(in.e.size / 2048), mx.stats.nav_packs, mx.stats.late_video, mx.stats.late_audio,
           mx.stats.late_sub, (double)mx.stats.min_video_margin / 90000);
    problems = mx.stats.late_video + mx.stats.late_audio + mx.stats.late_sub;
    {
        umdv_ep ep;
        uint32_t same = 0;
        for (uint32_t i = 0; i < clip.ep_count && i < mx.video_seek.count; i++) {
            umdv_clip_ep(&clip, i, &ep);
            same += ep.pts == mx.video_seek.e[i].pts;
        }
        printf("seek entries: %u (original %u), %u with the same time\n", mx.video_seek.count, clip.ep_count, same);
    }
    if (out_clp) {
        umd_clp_sub_map subs[UMD_MUX_SUB_TRACKS];
        int ns = 0;
        uint8_t *nclp;
        uint32_t nsize;
        FILE *f;
        for (int i = 0; i < clip.stream_count; i++)
            if (clip.streams[i].kind == UMDV_STREAM_SUBTITLE) {
                subs[ns].sub_id = clip.streams[i].sub_id;
                subs[ns].seek = &mx.sub_seek[clip.streams[i].sub_id - 0x80];
                ns++;
            }
        nclp = umd_write_clp(clip.start_pts, clip.end_pts, clip.streams, clip.stream_count, &mx.video_seek, subs, ns, &nsize);
        if (!nclp || (f = fopen(out_clp, "wb")) == NULL || fwrite(nclp, 1, nsize, f) != nsize || fclose(f) != 0) {
            fprintf(stderr, "cannot write %s\n", out_clp);
            return 1;
        }
        free(nclp);
    }
    if ((out.f = fopen(out_mps, "rb")) == NULL)
        return 1;
    if (opt.audio_f && strcmp(name, opt.audio_clip) == 0) {
        printf("audio track 0: %u frames replaced from %s; not compared\n", opt.audio_replaced, opt.audio_raw);
        audio_mask &= ~1u;
    }
    problems += compare(read_iso, &in, read_file, &out, audio_mask, sub_mask, meta, n_meta);
    fclose(out.f);
    umd_mux_free(&mx);
    free(meta);
    free(clp);
    return problems;
}

/* ---- whole image ---- */

typedef struct iso_file_src {
    iso_volume *vol;
    iso_entry e;
} iso_file_src;

static int64_t read_iso_entry(void *user, uint64_t off, void *dst, uint32_t len)
{
    iso_file_src *s = user;
    return iso_read(s->vol, &s->e, off, dst, len);
}

static int64_t read_host_file(void *user, uint64_t off, void *dst, uint32_t len)
{
    FILE *f = user;
    if (fseeko(f, (off_t)off, SEEK_SET) != 0)
        return -1;
    return (int64_t)fread(dst, 1, len, f);
}

static int write_host(void *user, const void *data, uint32_t len)
{
    return fwrite(data, 1, len, (FILE *)user) == len ? 0 : -1;
}

typedef struct list_ctx {
    char names[ISO_W_MAX_NODES][ISO_W_NAME];
    int count;
} list_ctx;

static int list_dir(void *user, const char *path, const iso_entry *e)
{
    list_ctx *l = user;
    const char *base = strrchr(path, '/');
    if (!e->is_dir && l->count < ISO_W_MAX_NODES)
        snprintf(l->names[l->count++], ISO_W_NAME, "%s", base ? base + 1 : path);
    return 0;
}

static int cmp_name(const void *a, const void *b) { return strcmp(a, b); }

/* Writes a new image: every clip remuxed, the other files copied, without ICON1.PMF,
   SND0.AT3 and PSP_GAME/. Returns the number of problems. */
static long remux_image(iso_volume *vol, const char *out_iso, const char *work)
{
    static iso_writer w;
    static list_ctx clips, res;
    static iso_file_src srcs[ISO_W_MAX_NODES];
    FILE *hosts[ISO_W_MAX_NODES];
    int nsrc = 0, nhost = 0;
    long problems = 0;
    iso_w_date date = {2026, 1, 1, 0, 0, 0};
    char path[1024];
    static const char *const top[] = {"UMD_DATA.BIN", "UMD_VIDEO/PARAM.SFO", "UMD_VIDEO/ICON0.PNG", "UMD_VIDEO/PIC1.PNG"};
    FILE *out;
    uint8_t *data;
    uint32_t size;

    iso_w_init(&w, &date);
    /* The volume's application use field holds UMD_DATA.BIN without its last field. */
    if ((data = read_iso_file(vol, "UMD_DATA.BIN", &size)) != NULL) {
        char *bar;
        snprintf(w.application_use, sizeof(w.application_use), "%.*s", (int)size, (const char *)data);
        if ((bar = strrchr(w.application_use, '|')) != NULL)
            *bar = 0;
        free(data);
    }
    iso_walk(vol, "UMD_VIDEO/CLIPINF", list_dir, &clips);
    if (!opt.no_resource)
        iso_walk(vol, "UMD_VIDEO/RESOURCE", list_dir, &res);
    if (opt.audio_raw) {               /* the longest clip gets the new audio */
        uint32_t best = 0;
        for (int i = 0; i < clips.count; i++) {
            iso_entry e;
            snprintf(path, sizeof(path), "UMD_VIDEO/STREAM/%.5s.MPS", clips.names[i]);
            if (iso_find(vol, path, &e) == 0 && e.size > best) {
                best = e.size;
                snprintf(opt.audio_clip, sizeof(opt.audio_clip), "%.5s", clips.names[i]);
            }
        }
        if ((opt.audio_f = fopen(opt.audio_raw, "rb")) == NULL || fseeko(opt.audio_f, AT3P_DELAY_FRAMES * 688, SEEK_SET) != 0) {
            fprintf(stderr, "cannot read %s\n", opt.audio_raw);
            return 1;
        }
    }
    qsort(clips.names, clips.count, ISO_W_NAME, cmp_name);
    qsort(res.names, res.count, ISO_W_NAME, cmp_name);

    for (size_t i = 0; i < sizeof(top) / sizeof(top[0]); i++) {
        if (opt.icon0 && strcmp(top[i], "UMD_VIDEO/ICON0.PNG") == 0) {
            FILE *f = fopen(opt.icon0, "rb");
            if (!f) {
                fprintf(stderr, "cannot read %s\n", opt.icon0);
                return 1;
            }
            hosts[nhost++] = f;
            fseeko(f, 0, SEEK_END);
            iso_w_add(&w, top[i], (uint64_t)ftello(f), NULL, read_host_file, f);
            continue;
        }
        srcs[nsrc].vol = vol;
        if (iso_find(vol, top[i], &srcs[nsrc].e) == 0) {
            iso_w_add(&w, top[i], srcs[nsrc].e.size, NULL, read_iso_entry, &srcs[nsrc]);
            nsrc++;
        }
    }
    for (int i = 0; i < res.count; i++) {
        snprintf(path, sizeof(path), "UMD_VIDEO/RESOURCE/%s", res.names[i]);
        srcs[nsrc].vol = vol;
        if (iso_find(vol, path, &srcs[nsrc].e) == 0) {
            iso_w_add(&w, path, srcs[nsrc].e.size, NULL, read_iso_entry, &srcs[nsrc]);
            nsrc++;
        }
    }
    srcs[nsrc].vol = vol;
    if (iso_find(vol, "UMD_VIDEO/PLAYLIST.UMD", &srcs[nsrc].e) == 0) {
        iso_w_add(&w, "UMD_VIDEO/PLAYLIST.UMD", srcs[nsrc].e.size, NULL, read_iso_entry, &srcs[nsrc]);
        nsrc++;
    }
    /* Each clip: remuxed into the work folder, its .CLP written there too. */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < clips.count; i++) {
            char clip[16], mps[1024], clp[1024];
            iso_entry e;
            FILE *f;
            snprintf(clip, sizeof(clip), "%.5s", clips.names[i]);
            snprintf(mps, sizeof(mps), "%s/%s.MPS", work, clip);
            snprintf(clp, sizeof(clp), "%s/%s.CLP", work, clip);
            snprintf(path, sizeof(path), "UMD_VIDEO/STREAM/%s.MPS", clip);
            if (iso_find(vol, path, &e) < 0) {
                if (pass == 0) {               /* a .CLP without a stream: copy it */
                    snprintf(path, sizeof(path), "UMD_VIDEO/CLIPINF/%s", clips.names[i]);
                    srcs[nsrc].vol = vol;
                    iso_find(vol, path, &srcs[nsrc].e);
                    iso_w_add(&w, path, srcs[nsrc].e.size, NULL, read_iso_entry, &srcs[nsrc]);
                    nsrc++;
                }
                continue;
            }
            if (pass == 0)
                problems += remux_clip(vol, clip, mps, clp);
            if ((f = fopen(pass == 0 ? clp : mps, "rb")) == NULL) {
                fprintf(stderr, "cannot open %s\n", pass == 0 ? clp : mps);
                return problems + 1;
            }
            hosts[nhost++] = f;
            fseeko(f, 0, SEEK_END);
            snprintf(path, sizeof(path), pass == 0 ? "UMD_VIDEO/CLIPINF/%s.CLP" : "UMD_VIDEO/STREAM/%s.MPS", clip);
            iso_w_add(&w, path, (uint64_t)ftello(f), NULL, read_host_file, f);
        }
    w.min_sectors = (uint32_t)(opt.pad / 2048);
    if ((out = fopen(out_iso, "wb")) == NULL || iso_w_write(&w, write_host, out) < 0 || fclose(out) != 0) {
        fprintf(stderr, "cannot write %s\n", out_iso);
        problems++;
    } else {
        printf("wrote %s: %u sectors, %d files\n", out_iso, w.total_sectors, w.file_count);
    }
    for (int i = 0; i < nhost; i++)
        fclose(hosts[i]);
    return problems;
}

int main(int argc, char **argv)
{
    static iso_volume vol;
    umd_source src;
    long problems;

    for (int i = 5; i + 0 < argc; i++) {
        if (strcmp(argv[i], "--no-resource") == 0)
            opt.no_resource = 1;
        else if (strcmp(argv[i], "--icon0") == 0 && i + 1 < argc)
            opt.icon0 = argv[++i];
        else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc)
            opt.pad = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--audio") == 0 && i + 1 < argc)
            opt.audio_raw = argv[++i];
    }
    if (argc < 4 || (strcmp(argv[2], "-o") == 0 && argc < 5)) {
        fprintf(stderr, "usage: umdremux <iso> <clip> <out.mps> [out.clp]\n"
                        "       umdremux <iso> -o <out.iso> <work folder> [--no-resource] [--icon0 <png>]\n"
                        "                [--pad <bytes>] [--audio <raw 688-byte frames for track 0 of the longest clip>]\n");
        return 2;
    }
    if (host_source_open(&src, argv[1]) < 0 || iso_open(&vol, &src) < 0) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    if (strcmp(argv[2], "-o") == 0)
        problems = remux_image(&vol, argv[3], argv[4]);
    else
        problems = remux_clip(&vol, argv[2], argv[3], argc > 4 ? argv[4] : NULL);
    host_source_close(&src);
    return problems ? 1 : 0;
}

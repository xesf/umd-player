/* dvd2umd: converts a DVD-Video title into a UMD Video ISO for the PSP and the PS Vita.
   See docs/plan/dvd-to-umd.md.

   dvd2umd <dvd.iso> -o <umd.iso> [options]
     -t N            DVD title (default: the longest)
     -a N            DVD audio stream (default: 0)
     --size MB       size budget for the image (default 1800)
     --kbps N        video bit rate instead of the budget
     --title "Name"  TITLE in PARAM.SFO (default: from the DVD's volume name)
     --work DIR      work folder (default: <output>.work)
     --seconds N     convert only the first N seconds (for tests)
     --list          print the titles and stop
     --menus         print the graph of the DVD's menus and stop

   The work folder keeps every finished step (title.vob, audio.wav, audio.at3, video.264), so
   a stopped run continues where it stopped. External programs, run as separate processes:
   ffmpeg (decoding, scaling, slowing PAL), x264 (H.264), atracdenc with the frame size patch
   (ATRAC3plus; set ATRACDENC to its path if it is not in PATH).

   This version converts one title with one audio track and no subtitles (Phase 5), from PAL
   (film, or interlaced video, which it deinterlaces). */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "../host_source.h"
#include "../../src/core/dvd_ifo.h"
#include "../../src/core/h264.h"
#include "../../src/core/hash.h"
#include "../../src/core/iso9660.h"
#include "../../src/core/iso_write.h"
#include "../../src/core/mpeg_ps.h"
#include "../../src/core/umd_mux.h"
#include "../../src/core/umd_write.h"
#include "../../src/core/umdv.h"
#include "menugraph.h"
#include "proc.h"

#define SECTOR 2048
#define NO_TS UINT64_MAX
#define TS_MASK ((1ull << 33) - 1)
#define CLIP_START 90000            /* the first picture's PTS on every test disc */
#define DTS_DELAY 4505              /* DTS = the i-th smallest PTS - 4504.5, as on the discs */
#define AT3_FRAME 688               /* 129 kbit/s, config 0x4855 */
#define AT3_SAMPLES 2048
#define AT3_SKIP 3                  /* atracdenc's delay 4464 + 1680 samples of silence = 3 frames */
#define AT3_PAD 1680
#define PAL_SLOW "0.959040959"      /* 24000/1001 / 25 */

typedef struct job {
    const char *in, *out, *name, *atracdenc;
    char work[1024];
    int title, audio, kbps;
    int interlaced;                 /* deinterlace (bwdif) before scaling */
    double seconds;                 /* 0: all */
    uint64_t size;
    umd_source src;
    iso_volume vol;
    dvd_disc dvd;
    dvd_title *t;
    dvd_vts *vts;
} job;

static void die(const char *msg, const char *arg)
{
    fprintf(stderr, "dvd2umd: %s%s%s\n", msg, arg ? " " : "", arg ? arg : "");
    exit(1);
}

static void wpath(const job *j, const char *file, char *out, size_t size)
{
    snprintf(out, size, "%s/%s", j->work, file);
}

static int exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && st.st_size > 0;
}

static uint64_t file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
}

/* A step writes to <file>.part and renames it when it ends, so a finished file is complete. */
static void finish_file(const char *part, const char *path)
{
    if (rename(part, path) != 0)
        die("cannot rename", part);
}

/* ---- step 1: the title's VOB data, on one continuous clock ---- */

static uint64_t get_ts(const uint8_t *p)
{
    return (uint64_t)((p[0] >> 1) & 7) << 30 | (uint64_t)(p[1] << 7 | p[2] >> 1) << 15 | (uint64_t)(p[3] << 7 | p[4] >> 1);
}

/* The start and end times of the VOBU a navigation pack starts (its PCI), or NO_TS. */
static uint64_t nav_times(const uint8_t *s, uint64_t *end)
{
    uint32_t q;
    const uint8_t *pci;
    if (memcmp(s, "\0\0\1\xBA", 4) != 0)
        return NO_TS;
    q = 14 + (s[13] & 7);
    if (memcmp(s + q, "\0\0\1\xBB", 4) == 0)
        q += 6 + (uint32_t)(s[q + 4] << 8 | s[q + 5]);
    if (q + 0x20 > SECTOR || memcmp(s + q, "\0\0\1\xBF", 4) != 0 || s[q + 6] != 0)
        return NO_TS;
    pci = s + q + 7;
    *end = (uint64_t)pci[16] << 24 | (uint64_t)pci[17] << 16 | (uint64_t)pci[18] << 8 | pci[19];
    return (uint64_t)pci[12] << 24 | (uint64_t)pci[13] << 16 | (uint64_t)pci[14] << 8 | pci[15];
}

/* The interleaved unit a navigation pack starts (DSI sml_pbi): its last sector and the angle's
   next unit, relative to the pack. 0 when the pack is not in one. As in src/app/dvdplay.c. */
static int nav_ilvu(const uint8_t *s, uint32_t *end_rel, uint32_t *next_rel)
{
    uint32_t q = 0;
    ps_packet pk;
    while (q < SECTOR && ps_next(s, SECTOR, &q, &pk) == PS_OK) {
        const uint8_t *dsi;
        if (pk.stream_id != PS_STREAM_PRIVATE2 || pk.size < 0x30 || pk.data[0] != 1)
            continue;
        dsi = pk.data + 1;
        if (!(dsi[0x20] & 0x40))
            return 0;
        *end_rel = (uint32_t)dsi[0x22] << 24 | (uint32_t)dsi[0x23] << 16 | (uint32_t)dsi[0x24] << 8 | dsi[0x25];
        *next_rel = (uint32_t)dsi[0x26] << 24 | (uint32_t)dsi[0x27] << 16 | (uint32_t)dsi[0x28] << 8 | dsi[0x29];
        return 1;
    }
    return 0;
}

/* Moves every PES time stamp of a pack by offset. */
static void shift_pack(uint8_t *s, int64_t offset)
{
    uint32_t q;
    if (memcmp(s, "\0\0\1\xBA", 4) != 0 || (s[4] & 0xC0) != 0x40)
        return;
    q = 14 + (s[13] & 7);
    while (q + 9 <= SECTOR && s[q] == 0 && s[q + 1] == 0 && s[q + 2] == 1) {
        uint8_t sid = s[q + 3];
        uint32_t len = (uint32_t)(s[q + 4] << 8 | s[q + 5]);
        if ((sid == 0xBD || (sid >= 0xC0 && sid <= 0xEF)) && (s[q + 6] & 0xC0) == 0x80) {
            uint8_t flags = s[q + 7];
            if ((flags & 0x80) && q + 14 <= SECTOR)
                umd_put_ts(s + q + 9, flags & 0x40 ? 3 : 2, (uint64_t)((int64_t)get_ts(s + q + 9) + offset) & TS_MASK);
            if ((flags & 0x40) && q + 19 <= SECTOR)
                umd_put_ts(s + q + 14, 1, (uint64_t)((int64_t)get_ts(s + q + 14) + offset) & TS_MASK);
        }
        q += 6 + len;
    }
}

/* Writes the title's cells in playback order, the first angle's units only. The first VOBU
   starts at CLIP_START; each cell goes on from where the one before ended, and a jump of the
   clock inside a cell is closed up, so FFmpeg sees one continuous stream. */
static void extract(job *j)
{
    enum { CHUNK = 64 };
    char path[1100], part[1110];
    static uint8_t buf[CHUNK * SECTOR];
    uint64_t out_end = CLIP_START, last_end = NO_TS, done = 0, total = 0;
    int64_t offset = 0;
    FILE *f;

    wpath(j, "title.vob", path, sizeof(path));
    if (exists(path))
        return;
    snprintf(part, sizeof(part), "%s.part", path);
    if ((f = fopen(part, "wb")) == NULL)
        die("cannot create", part);
    for (int c = 0; c < j->t->ncells; c++)
        total += j->t->cells[c].last + 1 - j->t->cells[c].first;
    fprintf(stderr, "extract: title %d, %d cells\n", j->title + 1, j->t->ncells);
    for (int c = 0; c < j->t->ncells; c++) {
        const dvd_cell *cl = &j->t->cells[c];
        uint32_t sector = cl->first, ilvu_end = UINT32_MAX, ilvu_next = UINT32_MAX;
        int first_nav = 1;
        while (sector <= cl->last) {
            uint32_t n = cl->last + 1 - sector, jump = UINT32_MAX, k;
            if (n > CHUNK)
                n = CHUNK;
            if (cl->interleaved && ilvu_end != UINT32_MAX && ilvu_end >= sector && ilvu_end + 1 - sector < n)
                n = ilvu_end + 1 - sector;
            if (j->src.read_sectors(j->src.user, dvd_sector(&j->dvd, j->t, sector), n, buf) < 0)
                die("read error in", j->in);
            for (k = 0; k < n; k++) {
                uint8_t *s = buf + k * SECTOR;
                uint64_t ve, vs = nav_times(s, &ve);
                uint32_t e, nx;
                if (vs != NO_TS) {
                    if (first_nav)
                        offset = (int64_t)out_end - (int64_t)vs;
                    else if (!cl->interleaved && last_end != NO_TS &&
                             ((int64_t)vs - (int64_t)last_end > 45000 || (int64_t)last_end - (int64_t)vs > 45000))
                        offset += (int64_t)last_end - (int64_t)vs;
                    first_nav = 0;
                    last_end = ve;
                    out_end = (uint64_t)((int64_t)ve + offset);
                    if (cl->interleaved && nav_ilvu(s, &e, &nx)) {
                        ilvu_end = sector + k + e;
                        ilvu_next = nx == 0x7FFFFFFF || nx == 0 ? UINT32_MAX : sector + k + nx;
                    }
                }
                shift_pack(s, offset);
                /* one angle never holds more sectors than the cells do: more means a loop */
                if (done >= total)
                    die("extract read past the title's cells, stopped:", part);
                if (fwrite(s, 1, SECTOR, f) != SECTOR)
                    die("write error in", part);
                done++;
                if (cl->interleaved && sector + k == ilvu_end) {
                    /* only forward: the cell's last unit can point back, which would loop for ever */
                    jump = ilvu_next != UINT32_MAX && ilvu_next > sector + k && ilvu_next <= cl->last ? ilvu_next : cl->last + 1;
                    ilvu_end = UINT32_MAX;
                    break;
                }
            }
            sector = jump != UINT32_MAX ? jump : sector + n;
        }
        fprintf(stderr, "\r  cell %d/%d, %.0f%%   ", c + 1, j->t->ncells, total ? 100.0 * (double)done / (double)total : 0);
    }
    fprintf(stderr, "\n");
    if (fclose(f) != 0)
        die("write error in", part);
    finish_file(part, path);
}

/* The time of the first picture FFmpeg decodes from title.vob, in seconds: leading pictures
   that need an earlier GOP are dropped, and the sound must start with the first one kept. */
static double first_picture(job *j)
{
    char path[1100], out[256];
    char *argv[] = {"ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "frame=best_effort_timestamp_time",
                    "-read_intervals", "%+#1", "-of", "csv=p=0", path, NULL};
    wpath(j, "title.vob", path, sizeof(path));
    if (proc_capture(argv, 1, out, sizeof(out)) != 0 || atof(out) <= 0)
        die("ffprobe cannot read the first picture of", path);
    return atof(out);
}

/* Interlaced or progressive: FFmpeg's idet on 400 pictures at 20 %, 50 % and 80 % of the
   title. A film transfer is progressive; a video master (or a standards conversion) is
   interlaced in nearly every picture, and field matching does not help it (Mad Max). */
static void analyse(job *j, double seconds)
{
    char vob[1100], ss[32], out[16384];
    long tff = 0, bff = 0, prog = 0;
    wpath(j, "title.vob", vob, sizeof(vob));
    for (int k = 1; k <= 3; k++) {
        char *argv[] = {"ffmpeg", "-nostdin", "-hide_banner", "-nostats", "-v", "info", "-ss", ss, "-i", vob, "-map", "0:v:0",
                        "-vf", "idet", "-frames:v", "400", "-f", "null", "-", NULL};
        const char *m;
        long t = 0, b = 0, p = 0;
        snprintf(ss, sizeof(ss), "%.0f", seconds * (k == 1 ? 0.2 : k == 2 ? 0.5 : 0.8));
        /* The last report: FFmpeg may also print one from an empty first filter graph. */
        m = NULL;
        if (proc_capture(argv, 2, out, sizeof(out)) == 0)
            for (const char *q = out; (q = strstr(q, "Multi frame detection:")) != NULL; q++)
                m = q;
        if (m == NULL ||
            sscanf(m, "Multi frame detection: TFF: %ld BFF: %ld Progressive: %ld", &t, &b, &p) != 3)
            die("ffmpeg idet failed on", vob);
        tff += t;
        bff += b;
        prog += p;
    }
    j->interlaced = tff + bff > prog;
    fprintf(stderr, "analyse: %ld progressive, %ld top field first, %ld bottom field first: %s\n", prog, tff, bff,
            j->interlaced ? "interlaced, deinterlace with bwdif" : "progressive");
}

/* ---- step 2: sound ---- */

static void encode_audio(job *j, double first)
{
    char vob[1100], wav[1100], part[1110], at3[1100], at3part[1110], map[32], filter[512], limit[32];
    int id = j->t->audio_id[j->audio];
    const dvd_audio *a = &j->vts->audio[j->audio];

    wpath(j, "title.vob", vob, sizeof(vob));
    wpath(j, "audio.wav", wav, sizeof(wav));
    wpath(j, "audio.at3", at3, sizeof(at3));
    if (!exists(at3)) {
        if (!exists(wav)) {
            /* FFmpeg's ID for a DVD stream: the private stream 1 sub ID (AC-3 0x80+n, DTS 0x88+n,
               LPCM 0xA0+n) or the MPEG audio stream ID (0xC0+n), as dvd_ifo.h gives them. */
            snprintf(map, sizeof(map), "0:i:0x%x", id);
            /* Fill from the clip start, start at the first picture, slow PAL to 23.976, and
               put the 1680 samples in front that make atracdenc's delay a whole 3 frames. The
               WAV says 44.1 kHz: atracdenc only takes that, and the frames do not carry the rate. */
            snprintf(limit, sizeof(limit), "%.3f", j->seconds > 0 ? j->seconds * 25.0 * 1001 / 24000 : 1e9);
            snprintf(filter, sizeof(filter),
                     "aresample=async=1:first_pts=0,aformat=channel_layouts=stereo,atrim=start=%.6f,asetpts=PTS-STARTPTS,"
                     "atempo=" PAL_SLOW ",aresample=48000,atrim=duration=%s,adelay=delays=%dS:all=1,asetrate=44100",
                     first, limit, AT3_PAD);
            snprintf(part, sizeof(part), "%s.part.wav", wav);
            {
                char *argv[32];
                int n = 0;
                argv[n++] = "ffmpeg";
                argv[n++] = "-nostdin";
                argv[n++] = "-y";
                argv[n++] = "-v";
                argv[n++] = "error";
                argv[n++] = "-stats";
                if (a->coding == DVD_AUDIO_AC3) {    /* Lo/Ro with the stream's mix levels */
                    argv[n++] = "-downmix";
                    argv[n++] = "stereo";
                }
                argv[n++] = "-copyts";
                argv[n++] = "-i";
                argv[n++] = vob;
                argv[n++] = "-map";
                argv[n++] = map;
                argv[n++] = "-af";
                argv[n++] = filter;
                argv[n++] = "-c:a";
                argv[n++] = "pcm_s16le";
                argv[n++] = part;
                argv[n] = NULL;
                fprintf(stderr, "audio: DVD stream 0x%x (%s), to 48 kHz stereo\n", id, a->lang[0] ? a->lang : "--");
                if (proc_run(argv) != 0)
                    die("ffmpeg failed on the audio of", vob);
            }
            finish_file(part, wav);
        }
        snprintf(at3part, sizeof(at3part), "%s.part", at3);
        {
            char *argv[] = {(char *)j->atracdenc, "-e", "atrac3plus", "-i", wav, "-o", at3part, "--container", "raw",
                            "--advanced", "framesize=688", NULL};
            fprintf(stderr, "audio: ATRAC3plus, 688-byte frames (129 kbit/s)\n");
            if (proc_run(argv) != 0)
                die("atracdenc failed; it needs tools/dvd2umd/atracdenc-framesize.patch", NULL);
        }
        if (file_size(at3part) % AT3_FRAME != 0)
            die("atracdenc did not write 688-byte frames:", at3part);
        finish_file(at3part, at3);
        remove(wav);
    }
}

/* ---- step 3: pictures ---- */

static void encode_video(job *j, double first, int kbps)
{
    char vob[1100], h264[1100], part[1110], stats[1100], qp[1100], rate[32], limit[32], vf[256], pass_s[4];
    FILE *f;

    (void)first;
    wpath(j, "title.vob", vob, sizeof(vob));
    wpath(j, "video.264", h264, sizeof(h264));
    if (exists(h264))
        return;
    wpath(j, "x264.stats", stats, sizeof(stats));
    wpath(j, "chapters.qp", qp, sizeof(qp));
    snprintf(part, sizeof(part), "%s.part", h264);
    /* An IDR picture at every chapter start: the source's picture n is the output's picture n. */
    if ((f = fopen(qp, "w")) == NULL)
        die("cannot create", qp);
    for (int c = 0; c < j->t->nchapters; c++) {
        long frame = (long)((double)j->t->chapter_ms[c] * 25 / 1000 + 0.5);
        if (frame > 0 && (j->seconds <= 0 || frame < j->seconds * 25))
            fprintf(f, "%ld I\n", frame);
    }
    fclose(f);
    snprintf(rate, sizeof(rate), "%d", kbps);
    snprintf(limit, sizeof(limit), "%.3f", j->seconds > 0 ? j->seconds : 1e9);
    /* setfield=prog: the y4m header says progressive, or x264 would code fields (MBAFF), which
       the Vita shows at half height. */
    snprintf(vf, sizeof(vf), "%sscale=720:480:flags=lanczos,setfield=prog,format=yuv420p",
             j->interlaced ? "bwdif=mode=send_frame:parity=auto," : "");
    for (int pass = 1; pass <= 2; pass++) {
        char *dec[] = {"ffmpeg", "-nostdin", "-v", "error", "-i", vob, "-map", "0:v:0", "-an", "-sn", "-vf", vf,
                       "-fps_mode", "passthrough", "-t", limit, "-f", "yuv4mpegpipe", "-", NULL};
        char *enc[64];
        int n = 0;
        snprintf(pass_s, sizeof(pass_s), "%d", pass);
        enc[n++] = "x264";
        enc[n++] = "--demuxer";
        enc[n++] = "y4m";
        enc[n++] = "--preset";
        enc[n++] = "slow";
        enc[n++] = "--tune";
        enc[n++] = "film";
        enc[n++] = "--profile";
        enc[n++] = "main";
        enc[n++] = "--level";
        enc[n++] = "3.0";
        enc[n++] = "--fps";
        enc[n++] = "24000/1001";
        enc[n++] = "--pic-struct";          /* pic_struct 0 on every frame, as on the film discs */
        enc[n++] = "--ref";
        enc[n++] = "2";
        enc[n++] = "--bframes";
        enc[n++] = "1";
        enc[n++] = "--b-pyramid";
        enc[n++] = "none";
        enc[n++] = "--weightp";             /* no disc uses weighted prediction */
        enc[n++] = "0";
        enc[n++] = "--no-weightb";
        enc[n++] = "--direct";              /* temporal direct: no disc uses it, our decoder neither */
        enc[n++] = "spatial";
        enc[n++] = "--keyint";
        enc[n++] = "24";
        enc[n++] = "--min-keyint";
        enc[n++] = "12";
        enc[n++] = "--aud";
        enc[n++] = "--sar";
        enc[n++] = j->vts->wide ? "40:33" : "10:11";
        enc[n++] = "--colorprim";
        enc[n++] = "smpte170m";
        enc[n++] = "--transfer";
        enc[n++] = "smpte170m";
        enc[n++] = "--colormatrix";
        enc[n++] = "smpte170m";
        enc[n++] = "--vbv-maxrate";
        enc[n++] = "6000";
        enc[n++] = "--vbv-bufsize";
        enc[n++] = "6000";
        enc[n++] = "--bitrate";
        enc[n++] = rate;
        enc[n++] = "--pass";
        enc[n++] = pass_s;
        enc[n++] = "--stats";
        enc[n++] = stats;
        enc[n++] = "--qpfile";
        enc[n++] = qp;
        enc[n++] = "-o";
        enc[n++] = pass == 1 ? "/dev/null" : part;
        enc[n++] = "-";
        enc[n] = NULL;
        fprintf(stderr, "video: pass %d of 2, %d kbit/s\n", pass, kbps);
        if (proc_pipe(dec, enc) != 0)
            die("the video encode failed", NULL);
    }
    finish_file(part, h264);
}

/* ---- step 4: covers ---- */

static void cover(job *j, const char *file, int w, int h, double at)
{
    char vob[1100], path[1100], vf[256], ss[32];
    wpath(j, "title.vob", vob, sizeof(vob));
    wpath(j, file, path, sizeof(path));
    if (exists(path))
        return;
    snprintf(ss, sizeof(ss), "%.1f", at);
    /* The most typical picture of 100 (FFmpeg's thumbnail filter), square pixels, filled. */
    snprintf(vf, sizeof(vf), "thumbnail=100,scale=iw*sar:ih,scale=%d:%d:force_original_aspect_ratio=increase:flags=lanczos,crop=%d:%d",
             w, h, w, h);
    {
        char *argv[] = {"ffmpeg", "-nostdin", "-y", "-v", "error", "-ss", ss, "-i", vob, "-map", "0:v:0", "-vf", vf,
                        "-frames:v", "1", "-pix_fmt", "rgb24", path, NULL};
        if (proc_run(argv) != 0)
            die("ffmpeg cannot make", path);
    }
}

/* ---- step 5: mux ---- */

typedef struct au_meta {
    uint64_t pts, dts;
    uint32_t size;
    uint8_t pic_struct, ref, gop_start;
} au_meta;

/* Reads an Annex B file one access unit at a time: x264 starts each with a delimiter. */
typedef struct au_reader {
    FILE *f;
    uint8_t *buf;
    size_t len, cap, pos;
    int eof;
} au_reader;

static void ar_fill(au_reader *r)
{
    size_t got;
    if (r->eof)
        return;
    if (r->pos > 0) {
        memmove(r->buf, r->buf + r->pos, r->len - r->pos);
        r->len -= r->pos;
        r->pos = 0;
    }
    if (r->cap - r->len < (1 << 20)) {
        r->cap = r->cap ? r->cap * 2 : 4 << 20;
        r->buf = realloc(r->buf, r->cap);
    }
    got = fread(r->buf + r->len, 1, r->cap - r->len, r->f);
    r->len += got;
    if (got == 0)
        r->eof = 1;
}

/* Finds the next access unit delimiter (00 00 01 09, with a leading 00 if present) at or
   after from. */
static size_t ar_find(const au_reader *r, size_t from)
{
    for (size_t i = from; i + 3 < r->len; i++)
        if (r->buf[i] == 0 && r->buf[i + 1] == 0 && r->buf[i + 2] == 1 && (r->buf[i + 3] & 0x1F) == 9)
            return i > 0 && r->buf[i - 1] == 0 ? i - 1 : i;
    return SIZE_MAX;
}

static int ar_next(au_reader *r, const uint8_t **data, uint32_t *size)
{
    size_t end;
    for (;;) {
        end = ar_find(r, r->pos + 5);
        if (end != SIZE_MAX || r->eof)
            break;
        ar_fill(r);
    }
    if (r->pos >= r->len)
        return 0;
    if (end == SIZE_MAX)
        end = r->len;
    *data = r->buf + r->pos;
    *size = (uint32_t)(end - r->pos);
    r->pos = end;
    return 1;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* The display time of the k-th picture: 23.976 frames from CLIP_START, rounded as the film
   discs round 3753.75 (90000, 93754, 97508, 101261, ...). */
static uint64_t frame_pts(uint64_t k)
{
    return CLIP_START + (k * 15015 + 2) / 4;
}

typedef struct poc_ix {
    int poc;
    uint32_t au;
} poc_ix;

static int cmp_poc(const void *a, const void *b)
{
    const poc_ix *x = a, *y = b;
    return x->poc < y->poc ? -1 : x->poc > y->poc;
}

/* Gives the access units from first to n-1 (one IDR period, closed GOPs) their display
   order: by picture order count, after the display positions before them. */
static void order_period(au_meta *m, const int *poc, uint32_t first, uint32_t n)
{
    poc_ix *ix = malloc((n - first + 1) * sizeof(*ix));
    for (uint32_t i = first; i < n; i++) {
        ix[i - first].poc = poc[i];
        ix[i - first].au = i;
    }
    qsort(ix, n - first, sizeof(*ix), cmp_poc);
    for (uint32_t i = first; i < n; i++)
        m[ix[i - first].au].pts = frame_pts(i);
    free(ix);
}

/* Pass 1: each access unit's size, display time, decode time and GOP start. x264 writes
   frame pictures only (pic_struct 0), so the times follow from the display order. */
static au_meta *scan_video(const char *path, uint32_t *count)
{
    static h264_parser h264;
    au_reader r = {0};
    au_meta *m = NULL;
    int *poc = NULL;
    uint32_t n = 0, cap = 0, period = 0;
    const uint8_t *d;
    uint32_t size;
    uint64_t *sorted;

    if ((r.f = fopen(path, "rb")) == NULL)
        die("cannot read", path);
    h264_parser_init(&h264);
    while (ar_next(&r, &d, &size)) {
        h264_au_info info;
        if (h264_parse_au(&h264, d, size, &info) != 0)
            die("an access unit without a slice in", path);
        if (info.field_pic || info.pic_struct > 0)
            die("x264 wrote a field picture or a pulldown flag in", path);
        if (n == cap) {
            cap = cap ? cap * 2 : 65536;
            m = realloc(m, cap * sizeof(*m));
            poc = realloc(poc, cap * sizeof(*poc));
        }
        if (info.is_idr && n > period) {
            order_period(m, poc, period, n);
            period = n;
        }
        memset(&m[n], 0, sizeof(m[n]));
        m[n].size = size;
        m[n].ref = info.nal_ref_idc != 0;
        m[n].gop_start = info.has_sps != 0;
        poc[n] = info.poc;
        n++;
    }
    if (n > period)
        order_period(m, poc, period, n);
    fclose(r.f);
    free(r.buf);
    free(poc);
    sorted = malloc((n ? n : 1) * sizeof(uint64_t));
    for (uint32_t i = 0; i < n; i++)
        sorted[i] = m[i].pts;
    qsort(sorted, n, sizeof(uint64_t), cmp_u64);
    for (uint32_t i = 0; i < n; i++)
        m[i].dts = sorted[i] - DTS_DELAY;
    free(sorted);
    *count = n;
    return m;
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
    while (g->len + size > g->cap) {
        g->cap = g->cap ? g->cap * 2 : 1 << 20;
        g->data = realloc(g->data, g->cap);
    }
    if (g->count == g->cap_aus) {
        g->cap_aus = g->cap_aus ? g->cap_aus * 2 : 128;
        g->aus = realloc(g->aus, g->cap_aus * sizeof(umd_mux_au));
    }
    memcpy(g->data + g->len, d, size);
    g->aus[g->count].data = (const uint8_t *)(uintptr_t)g->len;   /* an offset until flushed */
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

typedef struct audio_feed {
    FILE *f;
    uint64_t pts, end;
    uint32_t frames;
} audio_feed;

/* Gives the muxer every audio frame that starts up to limit (and before the clip's end). */
static void feed_audio(umd_mux *mx, audio_feed *a, uint64_t limit)
{
    static const uint8_t hdr[8] = {0x0F, 0xD0, 0x48, 0x55, 0, 0, 0, 0};
    uint8_t frame[8 + AT3_FRAME];
    while (a->f && a->pts <= limit) {
        if (a->pts >= a->end || fread(frame + 8, 1, AT3_FRAME, a->f) != AT3_FRAME) {
            fclose(a->f);
            a->f = NULL;
            break;
        }
        memcpy(frame, hdr, 8);
        if (umd_mux_audio(mx, 0, frame, sizeof(frame), a->pts) < 0)
            die("audio mux error", NULL);
        a->pts += (uint64_t)AT3_SAMPLES * 90000 / 48000;
        a->frames++;
    }
}

typedef struct out_ctx {
    FILE *f;
} out_ctx;

static int write_pack(void *user, const uint8_t *pack)
{
    return fwrite(pack, 1, UMD_MUX_PACK, ((out_ctx *)user)->f) == UMD_MUX_PACK ? 0 : -1;
}

typedef struct clip_out {
    au_meta *meta;
    uint32_t n;
    uint64_t end_pts;
    umd_seek_list seek;
    uint8_t *clp;
    uint32_t clp_size;
} clip_out;


static void mux(job *j, clip_out *co)
{
    static umd_mux mx;
    char h264[1100], at3[1100], mps[1100], part[1110];
    au_reader r = {0};
    gop_buf gops[2];
    audio_feed af = {0};
    out_ctx oc;
    const uint8_t *d;
    uint32_t size, vi = 0;
    int cur = 0;
    umdv_stream streams[2];

    wpath(j, "video.264", h264, sizeof(h264));
    wpath(j, "audio.at3", at3, sizeof(at3));
    wpath(j, "00001.MPS", mps, sizeof(mps));
    co->meta = scan_video(h264, &co->n);
    co->end_pts = frame_pts(co->n);
    fprintf(stderr, "mux: %u pictures, %.1f s\n", co->n, (double)(co->end_pts - CLIP_START) / 90000);

    snprintf(part, sizeof(part), "%s.part", mps);
    if ((oc.f = fopen(part, "wb")) == NULL || (r.f = fopen(h264, "rb")) == NULL || (af.f = fopen(at3, "rb")) == NULL)
        die("cannot open the mux files in", j->work);
    if (fseek(af.f, AT3_SKIP * AT3_FRAME, SEEK_SET) != 0)
        die("cannot read", at3);
    af.pts = CLIP_START;
    af.end = co->end_pts;
    umd_mux_init(&mx, write_pack, &oc);
    memset(gops, 0, sizeof(gops));
    /* A GOP is muxed once the next one is read and the sound 1 s past its end is given. */
    while (ar_next(&r, &d, &size)) {
        if (vi >= co->n)
            die("the stream changed after the scan:", h264);
        if (co->meta[vi].gop_start && gops[cur].count) {
            if (gops[cur ^ 1].count) {
                feed_audio(&mx, &af, gops[cur ^ 1].last_dts + 90000);
                if (gop_flush(&mx, &gops[cur ^ 1]) < 0)
                    die("video mux error", NULL);
            }
            cur ^= 1;
        }
        gop_add(&gops[cur], d, size, &co->meta[vi]);
        vi++;
    }
    for (int k = 0; k < 2; k++) {
        gop_buf *g = &gops[cur ^ 1];
        if (g->count) {
            feed_audio(&mx, &af, g->last_dts + 90000);
            if (gop_flush(&mx, g) < 0)
                die("video mux error", NULL);
        }
        cur ^= 1;
    }
    feed_audio(&mx, &af, UINT64_MAX);
    if (umd_mux_finish(&mx) < 0 || fclose(oc.f) != 0)
        die("mux error in", part);
    fclose(r.f);
    free(r.buf);
    for (int k = 0; k < 2; k++) {
        free(gops[k].data);
        free(gops[k].aus);
    }
    fprintf(stderr, "mux: %u packs, %u GOPs, %u audio frames; late packets: video %u, audio %u\n", mx.stats.packs,
            mx.stats.nav_packs, af.frames, mx.stats.late_video, mx.stats.late_audio);
    if (mx.stats.late_video || mx.stats.late_audio)
        die("late packets: the stream would stall on a PSP", NULL);
    finish_file(part, mps);

    memset(streams, 0, sizeof(streams));
    streams[0].stream_id = 0xE0;
    streams[0].kind = UMDV_STREAM_VIDEO;
    streams[0].attr[0] = 0x11;                      /* 23.976 film */
    streams[0].attr[1] = j->vts->wide ? 0x10 : 0x20;
    streams[1].stream_id = 0xBD;
    streams[1].sub_id = 0x00;
    streams[1].kind = UMDV_STREAM_AUDIO;
    {
        const char *lang = j->vts->audio[j->audio].lang;
        char l0 = lang[0] ? lang[0] : 'e', l1 = lang[0] ? lang[1] : 'n';
        uint8_t attr[8] = {0xF0, 0x00, (uint8_t)l0, (uint8_t)l1, 0x02, 0x01, 0x00, 0x00};
        memcpy(streams[1].attr, attr, 8);
        streams[1].lang[0] = l0;
        streams[1].lang[1] = l1;
    }
    co->seek = mx.video_seek;
    co->clp = umd_write_clp(CLIP_START, (uint32_t)co->end_pts, streams, 2, &mx.video_seek, NULL, 0, &co->clp_size);
    if (!co->clp)
        die("cannot write the .CLP", NULL);
}

/* ---- step 6: the image ---- */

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

/* A disc ID made from the DVD's IFO files and the title number: 16 hex digits, the form of
   the newer discs. Two films never share one, so their resume positions stay apart. */
static void disc_id(job *j, char out[17])
{
    md5_ctx c;
    uint8_t h[16];
    char name[64];
    md5_init(&c);
    for (int v = 0; v <= j->dvd.nvts; v++) {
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
    md5_update(&c, &j->title, sizeof(j->title));
    md5_final(&c, h);
    for (int i = 0; i < 8; i++)
        snprintf(out + 2 * i, 3, "%02X", h[i]);
}

static void write_image(job *j, clip_out *co, const char *title)
{
    static iso_writer w;
    static umd_pl_mark marks[256];
    char path[1100], id[17], short_title[11];
    uint8_t umd_data[UMD_DATA_SIZE];
    uint8_t *sfo, *pl, *icon0, *pic1;
    uint32_t sfo_size, pl_size, icon0_size, pic1_size;
    int nm = 0;
    umd_pl_item item;
    umd_pl_title plt;
    umd_sfo_key keys[2];
    host_file mps;
    FILE *out;
    time_t now = time(NULL);
    struct tm *tm = gmtime(&now);
    iso_w_date date;
    char part[1110];

    /* Chapters: the display time of the picture each one starts with. */
    {
        uint64_t *pts = malloc(co->n * sizeof(uint64_t));
        for (uint32_t i = 0; i < co->n; i++)
            pts[i] = co->meta[i].pts;
        qsort(pts, co->n, sizeof(uint64_t), cmp_u64);
        for (int c = 0; c < j->t->nchapters && nm < 256; c++) {
            long frame = (long)((double)j->t->chapter_ms[c] * 25 / 1000 + 0.5);
            if (c > 0 && (frame <= 0 || (uint32_t)frame >= co->n))
                continue;
            memset(&marks[nm], 0, sizeof(marks[nm]));
            marks[nm].type = UMD_MARK_CHAPTER;
            marks[nm].pts = (uint32_t)pts[c == 0 ? 0 : frame];
            if (c > 0)
                snprintf(marks[nm].name, sizeof(marks[nm].name), "Mark%ld", frame);
            nm++;
        }
        free(pts);
    }
    memset(&item, 0, sizeof(item));
    snprintf(item.clip, sizeof(item.clip), "00001");
    item.start_pts = CLIP_START;
    item.end_pts = (uint32_t)co->end_pts;
    plt.name = "Feature";
    plt.flags = 0;
    plt.items = &item;
    plt.item_count = 1;
    plt.marks = marks;
    plt.mark_count = nm;
    pl = umd_write_playlist("UMDV-TEST", &plt, 1, &pl_size);

    keys[0].key = "PARENTAL_LEVEL";
    keys[0].str = NULL;
    keys[0].num = 1;
    keys[0].max = 4;
    keys[1].key = "TITLE";
    keys[1].str = title;
    keys[1].num = 0;
    keys[1].max = 128;
    sfo = umd_write_sfo(keys, 2, &sfo_size);

    disc_id(j, id);
    /* The short title: the first 10 characters in capitals, as on the newer discs. */
    {
        int i;
        for (i = 0; i < 10 && title[i]; i++)
            short_title[i] = (char)(title[i] >= 'a' && title[i] <= 'z' ? title[i] - 32 : title[i]);
        short_title[i] = 0;
    }
    umd_write_umd_data(short_title, id, umd_data);

    wpath(j, "icon0.png", path, sizeof(path));
    icon0 = load(path, &icon0_size);
    wpath(j, "pic1.png", path, sizeof(path));
    pic1 = load(path, &pic1_size);
    wpath(j, "00001.MPS", path, sizeof(path));
    if ((mps.f = fopen(path, "rb")) == NULL)
        die("cannot read", path);

    date.year = tm->tm_year + 1900;
    date.month = tm->tm_mon + 1;
    date.day = tm->tm_mday;
    date.hour = tm->tm_hour;
    date.minute = tm->tm_min;
    date.second = tm->tm_sec;
    iso_w_init(&w, &date);
    snprintf(w.application_use, sizeof(w.application_use), "%.*s", 34, (const char *)umd_data);
    {
        char *bar = strrchr(w.application_use, '|');
        if (bar)
            *bar = 0;
    }
    if (iso_w_add(&w, "UMD_DATA.BIN", UMD_DATA_SIZE, umd_data, NULL, NULL) < 0 ||
        iso_w_add(&w, "UMD_VIDEO/PARAM.SFO", sfo_size, sfo, NULL, NULL) < 0 ||
        iso_w_add(&w, "UMD_VIDEO/ICON0.PNG", icon0_size, icon0, NULL, NULL) < 0 ||
        iso_w_add(&w, "UMD_VIDEO/PIC1.PNG", pic1_size, pic1, NULL, NULL) < 0 ||
        iso_w_add(&w, "UMD_VIDEO/PLAYLIST.UMD", pl_size, pl, NULL, NULL) < 0 ||
        iso_w_add(&w, "UMD_VIDEO/CLIPINF/00001.CLP", co->clp_size, co->clp, NULL, NULL) < 0 ||
        iso_w_add(&w, "UMD_VIDEO/STREAM/00001.MPS", file_size(path), NULL, read_host, &mps) < 0)
        die("cannot lay out the image", NULL);
    snprintf(part, sizeof(part), "%s.part", j->out);
    if ((out = fopen(part, "wb")) == NULL || iso_w_write(&w, write_host, out) < 0 || fclose(out) != 0)
        die("cannot write", part);
    finish_file(part, j->out);
    fclose(mps.f);
    fprintf(stderr, "wrote %s: %.0f MB, \"%s\", disc ID %s, %d chapters\n", j->out, (double)w.total_sectors * SECTOR / 1e6,
            title, id, nm);
    free(sfo);
    free(pl);
    free(icon0);
    free(pic1);
}

/* ---- command line ---- */

static void list_titles(job *j)
{
    for (int i = 0; i < j->dvd.ntitles; i++) {
        const dvd_title *t = &j->dvd.titles[i];
        const dvd_vts *v = &j->dvd.vts[t->vts];
        printf("title %2d%s  %u:%02u:%02u  %d chapters  %s %s", i + 1, i == dvd_longest_title(&j->dvd) ? "*" : " ",
               t->ms / 3600000, t->ms / 60000 % 60, t->ms / 1000 % 60, t->nchapters, v->pal ? "PAL" : "NTSC",
               v->wide ? "16:9" : "4:3");
        for (int a = 0; a < v->naudio; a++)
            if (t->audio_id[a] >= 0)
                printf("  audio %d: %s %dch", a, v->audio[a].lang[0] ? v->audio[a].lang : "--", v->audio[a].channels);
        printf("\n");
    }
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

int main(int argc, char **argv)
{
    static job j;
    static clip_out co;
    char title[129];
    double first, duration;
    int list = 0, menus = 0;

    j.title = -1;
    j.size = 1800;
    j.atracdenc = getenv("ATRACDENC") ? getenv("ATRACDENC") : "atracdenc";
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
            j.out = argv[++i];
        else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc)
            j.title = atoi(argv[++i]) - 1;
        else if (strcmp(argv[i], "-a") == 0 && i + 1 < argc)
            j.audio = atoi(argv[++i]);
        else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc)
            j.size = strtoull(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--kbps") == 0 && i + 1 < argc)
            j.kbps = atoi(argv[++i]);
        else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc)
            j.name = argv[++i];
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
        fprintf(stderr, "usage: dvd2umd <dvd.iso> -o <umd.iso> [-t title] [-a audio] [--size MB] [--kbps N]\n"
                        "               [--title \"Name\"] [--work dir] [--seconds N] [--list] [--menus]\n");
        return 2;
    }
    if (host_source_open(&j.src, j.in) < 0 || iso_open(&j.vol, &j.src) < 0 || dvd_open(&j.dvd, &j.vol) < 0)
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
    if (j.title < 0)
        j.title = dvd_longest_title(&j.dvd);
    if (j.title < 0 || j.title >= j.dvd.ntitles)
        die("no such title", NULL);
    j.t = &j.dvd.titles[j.title];
    j.vts = &j.dvd.vts[j.t->vts];
    dvd_title_set_angle(j.t, 1);
    if (!j.vts->pal || j.t->fps != 25)
        die("this version converts PAL film only (25 fps); NTSC comes next", NULL);
    if (j.audio < 0 || j.audio >= j.vts->naudio || j.t->audio_id[j.audio] < 0)
        die("no such audio stream", NULL);
    if (!j.work[0])
        snprintf(j.work, sizeof(j.work), "%s.work", j.out);
    if (mkdir(j.work, 0777) != 0 && errno != EEXIST)
        die("cannot create", j.work);
    if (j.name)
        snprintf(title, sizeof(title), "%s", j.name);
    else
        default_title(j.vol.volume_id, title, sizeof(title));

    /* The output runs 25/23.976 times longer than the DVD title. */
    duration = (j.seconds > 0 && j.seconds < j.t->ms / 1000.0 ? j.seconds : j.t->ms / 1000.0) * 25 * 1001 / 24000;
    if (!j.kbps) {
        double audio_bytes = duration * 48000 / AT3_SAMPLES * (AT3_FRAME + 8);
        double budget = (double)j.size * 1e6 * 0.97 - audio_bytes;
        j.kbps = (int)(budget * 8 / duration / 1000);
        if (j.kbps > 2500)
            j.kbps = 2500;
        if (j.kbps < 1000)
            die("the size budget leaves under 1000 kbit/s for the video; give a larger --size", NULL);
    }
    fprintf(stderr, "dvd2umd: title %d (%u:%02u:%02u), \"%s\", %.0f s out, video %d kbit/s, work folder %s\n", j.title + 1,
            j.t->ms / 3600000, j.t->ms / 60000 % 60, j.t->ms / 1000 % 60, title, duration, j.kbps, j.work);

    extract(&j);
    first = first_picture(&j);
    analyse(&j, j.t->ms / 1000.0);
    fprintf(stderr, "first picture at %.3f s\n", first);
    encode_audio(&j, first);
    encode_video(&j, first, j.kbps);
    cover(&j, "icon0.png", 288, 160, duration * 0.3);
    cover(&j, "pic1.png", 480, 272, duration * 0.3);
    mux(&j, &co);
    write_image(&j, &co, title);
    dvd_close(&j.dvd);
    host_source_close(&j.src);
    return 0;
}

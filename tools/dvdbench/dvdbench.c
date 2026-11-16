/* dvdbench: how fast does the Vita decode DVD video and audio in software?

   The Vita's hardware decoder takes only H.264, so DVD playback would decode MPEG-2 on the
   ARM cores. This app times FFmpeg's MPEG-2 and AC-3 decoders (NEON, see build_ffmpeg.sh) on
   every .vob in ux0:data/dvdbench/, at 444 and 333 MHz, with 1 to 3 threads. FFmpeg's decoder
   is fast, so its numbers are an upper bound for any decoder we would write ourselves.

   Packets are read into memory first, so card speed is not part of the times. Results go to
   the screen and to ux0:data/dvdbench/results.txt. */
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/dirent.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "font8x8.h"
#include "mpeg2dec.h"

int _newlib_heap_size_user = 192 * 1024 * 1024;
const SceSize sceUserMainThreadStackSize = 1024 * 1024;   /* read by vita-elf-create */

#define DIR_PATH    "ux0:data/dvdbench"
#define MAX_SECONDS 30          /* video read per file */
#define MAX_PACKETS 32768     /* a DVD PES packet is about 2 KB */
#define BUDGET_US   33367       /* one frame at 29.97 */

/* ---- screen and log ---- */

#define FB_W 960
#define FB_H 544
#define SCALE 2
#define COLS (FB_W / (8 * SCALE))
#define ROWS (FB_H / (9 * SCALE))

static uint32_t *fb;
static char lines[ROWS][COLS + 1];
static int nlines;
static FILE *results_file;

static void draw(void)
{
    memset(fb, 0, FB_W * FB_H * 4);
    for (int r = 0; r < nlines; r++)
        for (int c = 0; lines[r][c]; c++) {
            const unsigned char *g = font8x8_basic[lines[r][c] & 127];
            for (int y = 0; y < 8 * SCALE; y++)
                for (int x = 0; x < 8 * SCALE; x++)
                    if (g[y / SCALE] >> (x / SCALE) & 1)
                        fb[(r * 9 * SCALE + y) * FB_W + c * 8 * SCALE + x] = 0xFFFFFFFF;
        }
}

static void say(const char *fmt, ...)
{
    char buf[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (results_file) {
        fprintf(results_file, "%s\n", buf);
        fflush(results_file);
    }
    if (nlines == ROWS) {
        memmove(lines[0], lines[1], sizeof lines[0] * (ROWS - 1));
        nlines--;
    }
    snprintf(lines[nlines++], COLS + 1, "%s", buf);
    draw();
}

/* FFmpeg's own errors, so a failure on the Vita says why. */
static void ff_log(void *avcl, int level, const char *fmt, va_list ap)
{
    char buf[256];
    size_t n;

    (void)avcl;
    if (level > AV_LOG_ERROR)
        return;
    vsnprintf(buf, sizeof buf, fmt, ap);
    n = strlen(buf);
    if (n && buf[n - 1] == '\n')
        buf[n - 1] = 0;
    say("  ffmpeg: %s", buf);
}

static int screen_init(void)
{
    SceUID uid = sceKernelAllocMemBlock("fb", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW,
                                        2 * 1024 * 1024, NULL);
    SceDisplayFrameBuf f;

    if (uid < 0 || sceKernelGetMemBlockBase(uid, (void **)&fb) < 0)
        return -1;
    memset(&f, 0, sizeof f);
    f.size = sizeof f;
    f.base = fb;
    f.pitch = FB_W;
    f.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    f.width = FB_W;
    f.height = FB_H;
    return sceDisplaySetFrameBuf(&f, SCE_DISPLAY_SETBUF_NEXTFRAME);
}

/* ---- threads: FFmpeg's workers, spread over the three user cores ---- */

static int pin_next;    /* core for the next worker; 0 leaves the choice to the kernel */
static int pin_on = 1;

struct tramp { void *(*fn)(void *); void *arg; int mask; };

static void *tramp_main(void *p)
{
    struct tramp t = *(struct tramp *)p;

    free(p);
    if (t.mask)
        sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), t.mask);
    return t.fn(t.arg);
}

int __real_pthread_create(pthread_t *th, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);

/* Linked with --wrap=pthread_create: every FFmpeg worker gets a 512 KB stack and, with
   pinning on, its own core (1, 2, then 0, where the main thread runs). */
int __wrap_pthread_create(pthread_t *th, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    static const int cores[3] = { SCE_KERNEL_CPU_MASK_USER_1, SCE_KERNEL_CPU_MASK_USER_2,
                                  SCE_KERNEL_CPU_MASK_USER_0 };
    struct tramp *t = malloc(sizeof *t);
    pthread_attr_t a;
    int r;

    (void)attr;
    t->fn = fn;
    t->arg = arg;
    t->mask = pin_on ? cores[pin_next++ % 3] : 0;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 512 * 1024);
    r = __real_pthread_create(th, &a, tramp_main, t);
    pthread_attr_destroy(&a);
    return r;
}

/* ---- the streams in memory ---- */

typedef struct {
    AVPacket *pkt[MAX_PACKETS];
    int n;
    AVCodecParameters *par;
    double seconds;
    int64_t bytes;
} track;

static void track_free(track *t)
{
    for (int i = 0; i < t->n; i++)
        av_packet_free(&t->pkt[i]);
    avcodec_parameters_free(&t->par);
    memset(t, 0, sizeof *t);
}

static int load(const char *path, track *v, track *a)
{
    AVFormatContext *fmt = NULL;
    AVPacket *p = av_packet_alloc();
    int vi, ai;
    int64_t v0 = AV_NOPTS_VALUE, a0 = AV_NOPTS_VALUE, vlast = 0, alast = 0;

    if (avformat_open_input(&fmt, path, NULL, NULL) < 0 || avformat_find_stream_info(fmt, NULL) < 0) {
        say("  cannot open");
        return -1;
    }
    vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (vi < 0) {
        say("  no video");
        avformat_close_input(&fmt);
        return -1;
    }
    v->par = avcodec_parameters_alloc();
    avcodec_parameters_copy(v->par, fmt->streams[vi]->codecpar);
    if (ai >= 0) {
        a->par = avcodec_parameters_alloc();
        avcodec_parameters_copy(a->par, fmt->streams[ai]->codecpar);
    }
    AVRational vtb = fmt->streams[vi]->time_base;
    AVRational atb = ai >= 0 ? fmt->streams[ai]->time_base : vtb;

    while (av_read_frame(fmt, p) >= 0) {
        track *t = p->stream_index == vi ? v : p->stream_index == ai ? a : NULL;
        int64_t ts = p->pts != AV_NOPTS_VALUE ? p->pts : p->dts;

        if (t && t->n < MAX_PACKETS) {
            if (t == v && ts != AV_NOPTS_VALUE) {
                if (v0 == AV_NOPTS_VALUE)
                    v0 = ts;
                vlast = ts - v0;
            }
            if (t == a && ts != AV_NOPTS_VALUE) {
                if (a0 == AV_NOPTS_VALUE)
                    a0 = ts;
                alast = ts - a0;
            }
            t->bytes += p->size;
            t->pkt[t->n++] = av_packet_clone(p);
        }
        av_packet_unref(p);
        if (vlast * av_q2d(vtb) >= MAX_SECONDS)
            break;
    }
    v->seconds = vlast * av_q2d(vtb);
    a->seconds = alast * av_q2d(atb);
    av_packet_free(&p);
    avformat_close_input(&fmt);
    return 0;
}

/* ---- decoding runs ---- */

typedef struct {
    int frames;
    double us;          /* wall time for the whole run */
    int64_t worst_us;   /* longest gap between two output frames */
    int late;           /* gaps over one frame time */
} result;

static int decode(const track *t, int threads, int type, result *res)
{
    const AVCodec *c = avcodec_find_decoder(t->par->codec_id);
    AVCodecContext *ctx = avcodec_alloc_context3(c);
    AVFrame *f = av_frame_alloc();
    uint64_t start, last;

    memset(res, 0, sizeof *res);
    avcodec_parameters_to_context(ctx, t->par);
    ctx->thread_count = threads;
    ctx->thread_type = type;
    pin_next = 0;
    if (avcodec_open2(ctx, c, NULL) < 0) {
        say("  cannot open the decoder");
        return -1;
    }
    start = last = sceKernelGetProcessTimeWide();
    for (int i = 0; i <= t->n; i++) {
        avcodec_send_packet(ctx, i < t->n ? t->pkt[i] : NULL);   /* NULL drains */
        while (avcodec_receive_frame(ctx, f) == 0) {
            uint64_t now = sceKernelGetProcessTimeWide();
            int64_t gap = (int64_t)(now - last);

            if (res->frames > 0) {   /* the first frame includes the start-up */
                if (gap > res->worst_us)
                    res->worst_us = gap;
                if (gap > BUDGET_US)
                    res->late++;
            }
            last = now;
            res->frames++;
            av_frame_unref(f);
        }
    }
    res->us = (double)(sceKernelGetProcessTimeWide() - start);
    av_frame_free(&f);
    avcodec_free_context(&ctx);
    return 0;
}

static void run_video(const track *v, int mhz, int threads, int type, int pin)
{
    const char *name = threads == 1 ? "1 thread " : type == FF_THREAD_SLICE ? "slice    " : "frame    ";
    result r;

    pin_on = pin;
    scePowerSetArmClockFrequency(mhz);
    if (decode(v, threads, type, &r) < 0)
        return;
    double fps = r.frames / (r.us / 1e6);
    say("  %d MHz %s x%d%s: %6.1f fps  %3.0f%% of 29.97  worst %2lld ms  late %d",
        mhz, name, threads, pin ? "" : " (no pin)", fps, 2997.0 / fps,
        (long long)(r.worst_us / 1000), r.late);
}

/* ---- our decoder (src/core/mpeg2dec.c), with a pool of pinned worker threads ---- */

typedef struct {
    pthread_mutex_t m;
    pthread_cond_t go, done;
    int n, gen, left, count;
    mpeg2dec_job job;
    void *arg;
} pool;
static pool P;
static int pool_threads;
static int pool_worker_ids[3];

static void *pool_worker(void *p)
{
    int k = *(int *)p, seen = 0;
    for (;;) {
        pthread_mutex_lock(&P.m);
        while (P.gen == seen)
            pthread_cond_wait(&P.go, &P.m);
        seen = P.gen;
        int run = k < P.count;
        pthread_mutex_unlock(&P.m);
        if (run)
            P.job(P.arg, k);
        pthread_mutex_lock(&P.m);
        if (--P.left == 0)
            pthread_cond_signal(&P.done);
        pthread_mutex_unlock(&P.m);
    }
    return NULL;
}

static void pool_exec(void *user, mpeg2dec_job job, void *arg, int count)
{
    (void)user;
    pthread_mutex_lock(&P.m);
    P.job = job;
    P.arg = arg;
    P.count = count;
    P.left = pool_threads - 1;   /* every worker wakes and reports, busy or not */
    P.gen++;
    pthread_cond_broadcast(&P.go);
    pthread_mutex_unlock(&P.m);
    job(arg, 0);
    pthread_mutex_lock(&P.m);
    while (P.left > 0)
        pthread_cond_wait(&P.done, &P.m);
    pthread_mutex_unlock(&P.m);
}

/* Workers go to cores 1 and 2 (the wrapper pins them); the main thread is on core 0. */
static void pool_start(void)
{
    pthread_t t;
    if (pool_threads)
        return;
    pthread_mutex_init(&P.m, NULL);
    pthread_cond_init(&P.go, NULL);
    pthread_cond_init(&P.done, NULL);
    P.n = 3;
    pin_on = 1;
    pin_next = 0;
    for (int k = 1; k < 3; k++) {
        pool_worker_ids[k] = k;
        pthread_create(&t, NULL, pool_worker, &pool_worker_ids[k]);
    }
    pool_threads = 3;
}

static void run_ours(const track *v, int mhz, int threads)
{
    mpeg2dec *d = mpeg2dec_open();
    mpeg2dec_frame fr;
    result r;
    uint64_t start, last;

    memset(&r, 0, sizeof r);
    if (!d) {
        say("  mpeg2dec: cannot open");
        return;
    }
    if (threads > 1) {
        pool_start();
        mpeg2dec_set_threads(d, pool_exec, NULL, threads);
    }
    scePowerSetArmClockFrequency(mhz);
    start = last = sceKernelGetProcessTimeWide();
    for (int i = 0; i <= v->n; i++) {
        if (i < v->n)
            mpeg2dec_feed(d, v->pkt[i]->data, (uint32_t)v->pkt[i]->size, MPEG2_NO_PTS);
        else
            mpeg2dec_flush(d);
        while (mpeg2dec_output(d, &fr)) {
            uint64_t now = sceKernelGetProcessTimeWide();
            int64_t gap = (int64_t)(now - last);
            if (r.frames > 0) {
                if (gap > r.worst_us)
                    r.worst_us = gap;
                if (gap > BUDGET_US)
                    r.late++;
            }
            last = now;
            r.frames++;
        }
    }
    r.us = (double)(sceKernelGetProcessTimeWide() - start);
    mpeg2dec_close(d);
    double fps = r.frames / (r.us / 1e6);
    say("  %d MHz ours     x%d: %6.1f fps  %3.0f%% of 29.97  worst %2lld ms  late %d",
        mhz, threads, fps, 2997.0 / fps, (long long)(r.worst_us / 1000), r.late);
}

static void run_audio(const track *a, int mhz)
{
    result r;

    if (!a->par || a->seconds <= 0)
        return;
    scePowerSetArmClockFrequency(mhz);
    if (decode(a, 1, 0, &r) < 0)
        return;
    say("  %d MHz AC-3 %d ch %lld kbit/s: %.1f%% of one core", mhz, a->par->ch_layout.nb_channels,
        (long long)(a->par->bit_rate / 1000), 100.0 * (r.us / 1e6) / a->seconds);
}

static void bench(const char *name)
{
    char path[256];
    static track v, a;  /* 128 KB each: too big for the main thread's stack */

    memset(&v, 0, sizeof v);
    memset(&a, 0, sizeof a);
    snprintf(path, sizeof path, "file:" DIR_PATH "/%s", name);
    say("%s", name);
    scePowerSetArmClockFrequency(444);
    if (load(path, &v, &a) < 0)
        goto done;
    say("  %dx%d %s, %.1f s, %d packets, %.0f kbit/s", v.par->width, v.par->height,
        v.par->field_order == AV_FIELD_PROGRESSIVE ? "progressive" :
        v.par->field_order == AV_FIELD_UNKNOWN ? "field order unknown" : "interlaced",
        v.seconds, v.n, v.bytes * 8 / v.seconds / 1000);

    /* FFmpeg as the reference, then our decoder. */
    run_video(&v, 333, 1, 0, 1);
    run_video(&v, 333, 3, FF_THREAD_SLICE, 1);
    run_ours(&v, 333, 1);
    run_ours(&v, 333, 2);
    run_ours(&v, 333, 3);
    run_ours(&v, 444, 3);
    run_audio(&a, 333);
done:
    track_free(&v);
    track_free(&a);
}

int main(void)
{
    SceUID dir;
    SceIoDirent e;
    SceCtrlData pad;
    int files = 0;

    screen_init();
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_0);
    results_file = fopen(DIR_PATH "/results.txt", "w");
    av_log_set_callback(ff_log);
    say("dvdbench: FFmpeg %s, MPEG-2 and AC-3 in software", av_version_info());
    say("Packets are in memory; times are decoding only.");

    dir = sceIoDopen(DIR_PATH);
    if (dir < 0) {
        say("No folder " DIR_PATH ". Copy .vob files there.");
    } else {
        while (sceIoDread(dir, &e) > 0) {
            size_t n = strlen(e.d_name);
            if (n > 4 && (!strcasecmp(e.d_name + n - 4, ".vob") || !strcasecmp(e.d_name + n - 4, ".mpg"))) {
                bench(e.d_name);
                files++;
            }
        }
        sceIoDclose(dir);
        if (!files)
            say("No .vob or .mpg files in " DIR_PATH ".");
    }
    scePowerSetArmClockFrequency(333);
    say("Done. Results in " DIR_PATH "/results.txt. START quits.");
    if (results_file)
        fclose(results_file);
    do {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        sceKernelDelayThread(50000);
    } while (!(pad.buttons & SCE_CTRL_START));
    sceKernelExitProcess(0);
    return 0;
}

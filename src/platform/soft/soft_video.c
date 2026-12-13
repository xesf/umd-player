/* Windows and Linux: H.264 decoding with the software decoder in src/core/h264dec.c, into
   BGRA frames in memory. */
#include "soft.h"
#include "../../core/h264dec.h"
#include "../../core/yuv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FRAMES 8
#define MAX_OUT    24           /* a decoder can give out many pictures at once at an IDR */
#define MAX_JOBS   16

typedef struct job {
    uint8_t *data;
    uint32_t size;
    uint64_t pts;
} job;

struct plat_video {
    h264dec *dec;
    plat_frame *out[MAX_OUT];
    uint64_t pts[MAX_OUT];
    int out_count;
#ifdef PLAT_VIDEO_ASYNC
    /* The decoding thread, started by the first plat_video_submit: it takes the queued access
       units, decodes them and puts the pictures in out. lock covers everything below and
       out, out_count and pts; the decoder itself is the thread's while a job runs. */
    plat_thread *thread;
    plat_mutex *lock;
    plat_cond *cond;
    job jobs[MAX_JOBS];
    int job_first, job_count, busy, quit;
#endif
};

static plat_frame *make_frame(const h264dec_frame *f)
{
    plat_frame *fr = calloc(1, sizeof(*fr));
    if (!fr)
        return NULL;
    fr->width = f->width;
    fr->height = f->height;
    fr->stride = f->width * 4;
    if (f->pts != PLAT_PTS_HIDDEN) {
        fr->bgra = malloc((size_t)fr->stride * fr->height);
        if (!fr->bgra) {
            free(fr);
            return NULL;
        }
        soft_from_yuv(f->plane, f->stride, f->width, f->height, fr->bgra, fr->stride);
    }
    return fr;
}

static void take_frames(plat_video *v)
{
    h264dec_frame f;
    while (v->out_count < MAX_OUT && h264dec_output(v->dec, &f)) {
        plat_frame *fr = make_frame(&f);
        if (!fr)
            continue;
        v->out[v->out_count] = fr;
        v->pts[v->out_count] = f.pts;
        v->out_count++;
    }
}

plat_video *plat_video_open(const plat_video_config *cfg)
{
    plat_video *v = calloc(1, sizeof(*v));

    if (!v || !(v->dec = h264dec_open())) {
        free(v);
        return NULL;
    }
    if (cfg->sps && cfg->sps_size && cfg->pps && cfg->pps_size) {
        /* the parameter sets, as an Annex B access unit */
        uint32_t n = 8 + cfg->sps_size + cfg->pps_size;
        uint8_t *buf = malloc(n);
        if (buf) {
            memcpy(buf, "\0\0\0\1", 4);
            memcpy(buf + 4, cfg->sps, cfg->sps_size);
            memcpy(buf + 4 + cfg->sps_size, "\0\0\0\1", 4);
            memcpy(buf + 8 + cfg->sps_size, cfg->pps, cfg->pps_size);
            h264dec_decode(v->dec, buf, n, PLAT_PTS_HIDDEN);
            free(buf);
        }
    }
    return v;
}


#ifdef PLAT_VIDEO_ASYNC
static void worker(void *user)
{
    plat_video *v = user;

    plat_mutex_lock(v->lock);
    for (;;) {
        job j;
        h264dec_frame f;
        plat_frame *fr[MAX_OUT];
        uint64_t pts[MAX_OUT];
        int n = 0, ok;

        while (!v->quit && (v->job_count == 0 || v->out_count >= MAX_FRAMES))
            plat_cond_wait(v->cond, v->lock);
        if (v->quit)
            break;
        j = v->jobs[v->job_first];
        v->job_first = (v->job_first + 1) % MAX_JOBS;
        v->job_count--;
        v->busy = 1;
        plat_mutex_unlock(v->lock);
        ok = h264dec_decode(v->dec, j.data, j.size, j.pts) >= 0;
        if (!ok) {
            static int reported;
            if (reported++ < 10)
                plat_log("H.264: %s\n", h264dec_error(v->dec));
        }
        free(j.data);
        while (n < MAX_OUT && h264dec_output(v->dec, &f)) {
            if ((fr[n] = make_frame(&f)) != NULL)
                pts[n++] = f.pts;
        }
        plat_mutex_lock(v->lock);
        for (int i = 0; i < n; i++) {
            if (v->out_count == MAX_OUT) {
                plat_frame_release(fr[i]);       /* no room: dropped, as take_frames leaves them */
                continue;
            }
            v->out[v->out_count] = fr[i];
            v->pts[v->out_count++] = pts[i];
        }
        v->busy = 0;
        plat_cond_broadcast(v->cond);
    }
    plat_mutex_unlock(v->lock);
}

/* Waits until no job is queued or running. */
static void wait_idle(plat_video *v)
{
    if (!v->thread)
        return;
    plat_mutex_lock(v->lock);
    while (v->job_count > 0 || v->busy)
        plat_cond_wait(v->cond, v->lock);
    plat_mutex_unlock(v->lock);
}

static void stop_jobs(plat_video *v)
{
    plat_mutex_lock(v->lock);
    while (v->job_count > 0) {
        free(v->jobs[v->job_first].data);
        v->job_first = (v->job_first + 1) % MAX_JOBS;
        v->job_count--;
    }
    while (v->busy)
        plat_cond_wait(v->cond, v->lock);
    plat_mutex_unlock(v->lock);
}

int plat_video_submit(plat_video *v, const uint8_t *au, uint32_t size, uint64_t pts, unsigned flags)
{
    uint8_t *copy;

    if (!v->thread && !v->quit) {
        v->lock = plat_mutex_create();
        v->cond = plat_cond_create();
        v->thread = v->lock && v->cond ? plat_thread_start(worker, v, "decoder") : NULL;
        if (!v->thread) {
            /* decode here, as without a thread, from now on */
            if (v->lock)
                plat_mutex_destroy(v->lock);
            if (v->cond)
                plat_cond_destroy(v->cond);
            v->lock = NULL;
            v->cond = NULL;
            v->quit = 1;
        }
    }
    if (!v->thread)
        return plat_video_decode(v, au, size, pts, flags);
    if (!(copy = malloc(size ? size : 1)))
        return -1;
    memcpy(copy, au, size);
    plat_mutex_lock(v->lock);
    while (v->job_count == MAX_JOBS)
        plat_cond_wait(v->cond, v->lock);
    v->jobs[(v->job_first + v->job_count) % MAX_JOBS] = (job){copy, size, pts};
    v->job_count++;
    plat_cond_broadcast(v->cond);
    plat_mutex_unlock(v->lock);
    return 0;
}

int plat_video_pending(plat_video *v)
{
    int n;

    if (!v->thread)
        return 0;
    plat_mutex_lock(v->lock);
    n = v->job_count + v->busy;
    plat_mutex_unlock(v->lock);
    return n;
}
#endif

int plat_video_decode(plat_video *v, const uint8_t *au, uint32_t size, uint64_t pts, unsigned flags)
{
#ifdef PLAT_VIDEO_ASYNC
    wait_idle(v);                  /* the thread is done with the decoder */
#endif
    (void)flags;                   /* the decoder pairs fields itself */
    if (h264dec_decode(v->dec, au, size, pts) < 0) {
        static int reported;
        if (reported++ < 10)
            plat_log("H.264: %s\n", h264dec_error(v->dec));
        return -1;
    }
    take_frames(v);
    return 0;
}

int plat_video_frame(plat_video *v, plat_frame **frame, uint64_t *pts)
{
#ifdef PLAT_VIDEO_ASYNC
    if (v->thread) {
        int got = 0;

        plat_mutex_lock(v->lock);
        if (v->out_count > 0) {
            *frame = v->out[0];
            *pts = v->pts[0];
            memmove(&v->out[0], &v->out[1], (size_t)(v->out_count - 1) * sizeof(v->out[0]));
            memmove(&v->pts[0], &v->pts[1], (size_t)(v->out_count - 1) * sizeof(v->pts[0]));
            v->out_count--;
            got = 1;
            plat_cond_broadcast(v->cond);
        }
        plat_mutex_unlock(v->lock);
        return got;
    }
#endif
    take_frames(v);
    if (v->out_count == 0)
        return 0;
    *frame = v->out[0];
    *pts = v->pts[0];
    memmove(&v->out[0], &v->out[1], (size_t)(v->out_count - 1) * sizeof(v->out[0]));
    memmove(&v->pts[0], &v->pts[1], (size_t)(v->out_count - 1) * sizeof(v->pts[0]));
    v->out_count--;
    return 1;
}

void plat_frame_release(plat_frame *f)
{
    if (!f)
        return;
    free(f->bgra);
    free(f);
}

void plat_video_drain(plat_video *v)
{
#ifdef PLAT_VIDEO_ASYNC
    wait_idle(v);
#endif
    h264dec_flush(v->dec);
    take_frames(v);
}

void plat_video_flush(plat_video *v)
{
#ifdef PLAT_VIDEO_ASYNC
    if (v->thread)
        stop_jobs(v);
#endif
    while (v->out_count > 0)
        plat_frame_release(v->out[--v->out_count]);
    h264dec_reset(v->dec);
}

void plat_video_close(plat_video *v)
{
    if (!v)
        return;
    plat_video_flush(v);
#ifdef PLAT_VIDEO_ASYNC
    if (v->thread) {
        plat_mutex_lock(v->lock);
        v->quit = 1;
        plat_cond_broadcast(v->cond);
        plat_mutex_unlock(v->lock);
        plat_thread_join(v->thread);
        plat_mutex_destroy(v->lock);
        plat_cond_destroy(v->cond);
    }
#endif
    h264dec_close(v->dec);
    free(v);
}

plat_frame *plat_frame_from_yuv(const uint8_t *const plane[3], const int stride[3], int width, int height, int interlaced)
{
    (void)interlaced;   /* plat_present_info.deinterlace blends the fields */
    plat_frame *fr = calloc(1, sizeof(*fr));
    if (!fr)
        return NULL;
    fr->width = width;
    fr->height = height;
    fr->stride = width * 4;
    fr->bgra = malloc((size_t)fr->stride * (size_t)height);
    if (!fr->bgra) {
        free(fr);
        return NULL;
    }
    soft_from_yuv(plane, stride, width, height, fr->bgra, fr->stride);
    return fr;
}

int plat_frame_lock(plat_frame *f, const uint8_t **pixels, int *stride)
{
    if (!f->bgra)
        return -1;
    *pixels = f->bgra;
    *stride = f->stride;
    return 0;
}

void plat_frame_unlock(plat_frame *f)
{
    (void)f;
}

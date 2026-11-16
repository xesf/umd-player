/* mpeg2dectest: runs src/core/mpeg2dec.c over an MPEG-2 video stream (a .vob/.mpg program
   stream, or a raw .m2v elementary stream).
     mpeg2dectest <in> <out.yuv> [frames]        decodes to raw 4:2:0 frames in display order
     mpeg2dectest <in> -c <ref.yuv> [frames]     compares with a reference decode:
   -t N as the first argument decodes with N slice threads. PSNR_MIN=dB in the environment lists
   every frame under that PSNR (default 40).
         ffmpeg -i in -map 0:v -fps_mode passthrough -f rawvideo -pix_fmt yuv420p ref.yuv
   The IDCT is not bit-exact across decoders (IEEE 1180 allows small differences), so the
   comparison reports PSNR and the largest difference per frame instead of demanding equality. */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>


#include "../src/core/mpeg2dec.h"
#include "../src/core/mpeg_ps.h"

static FILE *out, *ref;
static long frames_out, max_frames = -1, bad_frames;
static double psnr_min = 1e9, psnr_sum;
static int worst_diff;

/* A small persistent pool: worker k runs job index k; the caller runs index 0. */
typedef struct pool {
    pthread_mutex_t m;
    pthread_cond_t go, done;
    int n, gen, left;
    mpeg2dec_job job;
    void *arg;
    int count;
} pool;
static pool P;
typedef struct { int k; } worker_arg;

static void *worker(void *p)
{
    int k = ((worker_arg *)p)->k, seen = 0;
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
    P.left = P.n - 1;
    P.gen++;
    pthread_cond_broadcast(&P.go);
    pthread_mutex_unlock(&P.m);
    job(arg, 0);
    pthread_mutex_lock(&P.m);
    while (P.left > 0)
        pthread_cond_wait(&P.done, &P.m);
    pthread_mutex_unlock(&P.m);
}

static void pool_start(int n)
{
    static worker_arg args[16];
    pthread_t t;
    pthread_mutex_init(&P.m, NULL);
    pthread_cond_init(&P.go, NULL);
    pthread_cond_init(&P.done, NULL);
    P.n = n;
    for (int k = 1; k < n; k++) {
        args[k].k = k;
        pthread_create(&t, NULL, worker, &args[k]);
    }
}

static void take(mpeg2dec *d)
{
    mpeg2dec_frame fr;
    while (mpeg2dec_output(d, &fr)) {
        int w = fr.width, h = fr.height;
        if (max_frames >= 0 && frames_out >= max_frames)
            continue;
        if (out) {
            for (int c = 0; c < 3; c++)
                for (int y = 0; y < (c ? h / 2 : h); y++)
                    fwrite(fr.plane[c] + y * fr.stride[c], 1, (size_t)(c ? w / 2 : w), out);
        } else if (ref) {
            uint8_t row[2048];
            double se = 0;
            int maxd = 0;
            long n = 0;
            for (int c = 0; c < 3; c++)
                for (int y = 0; y < (c ? h / 2 : h); y++) {
                    int pw = c ? w / 2 : w;
                    if (fread(row, 1, (size_t)pw, ref) != (size_t)pw) {
                        printf("reference ends at frame %ld\n", frames_out);
                        ref = NULL;
                        return;
                    }
                    for (int x = 0; x < pw; x++) {
                        int dlt = row[x] - fr.plane[c][y * fr.stride[c] + x];
                        if (dlt < 0) dlt = -dlt;
                        if (dlt > maxd) maxd = dlt;
                        se += dlt * dlt;
                        n++;
                    }
                }
            double psnr = se == 0 ? 99 : 10 * log10(255.0 * 255.0 * n / se);
            psnr_sum += psnr;
            if (psnr < psnr_min) psnr_min = psnr;
            if (maxd > worst_diff) worst_diff = maxd;
            if (psnr < (getenv("PSNR_MIN") ? atof(getenv("PSNR_MIN")) : 40)) {
                if (bad_frames < 10)
                    printf("frame %ld (%c): PSNR %.1f dB, largest difference %d\n", frames_out, fr.type, psnr, maxd);
                bad_frames++;
            }
        }
        frames_out++;
    }
}

int main(int argc, char **argv)
{
    FILE *in;
    long size;
    uint8_t *data;
    mpeg2dec *d;
    struct timespec t0, t1;
    int threads = 1;

    if (argc > 2 && strcmp(argv[1], "-t") == 0) {
        threads = atoi(argv[2]);
        argv += 2;
        argc -= 2;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: mpeg2dectest <in> <out.yuv> [frames] | <in> -c <ref.yuv> [frames]\n");
        return 2;
    }
    in = fopen(argv[1], "rb");
    if (!in) {
        perror(argv[1]);
        return 1;
    }
    fseek(in, 0, SEEK_END);
    size = ftell(in);
    rewind(in);
    data = malloc((size_t)size + 16);
    if (!data || fread(data, 1, (size_t)size, in) != (size_t)size)
        return 1;
    fclose(in);
    if (strcmp(argv[2], "-c") == 0) {
        ref = fopen(argv[3], "rb");
        if (argc > 4) max_frames = atol(argv[4]);
    } else {
        out = fopen(argv[2], "wb");
        if (argc > 3) max_frames = atol(argv[3]);
    }
    if (!out && !ref) {
        perror("output");
        return 1;
    }
    d = mpeg2dec_open();
    if (threads > 1) {
        pool_start(threads);
        mpeg2dec_set_threads(d, pool_exec, NULL, threads);
    }
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int errors = 0;
    if (size > 4 && memcmp(data, "\0\0\1\xBA", 4) == 0) {
        uint32_t pos = 0;
        ps_packet pk;
        int r;
        while ((r = ps_next(data, (uint32_t)size, &pos, &pk)) != PS_NEED_MORE) {
            if (r == PS_OK && pk.stream_id == PS_STREAM_VIDEO0) {
                if (mpeg2dec_feed(d, pk.data, pk.size, pk.pts) < 0 && errors++ < 10)
                    printf("decoder: %s\n", mpeg2dec_error(d));
                take(d);
            }
            if (pos >= (uint32_t)size)
                break;
        }
    } else {
        for (long o = 0; o < size; o += 2048) {
            uint32_t n = (uint32_t)(size - o < 2048 ? size - o : 2048);
            if (mpeg2dec_feed(d, data + o, n, MPEG2_NO_PTS) < 0 && errors++ < 10)
                printf("decoder: %s\n", mpeg2dec_error(d));
            take(d);
        }
    }
    mpeg2dec_flush(d);
    take(d);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (double)(t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("%ld frames in %.2f s (%.0f fps)\n", frames_out, secs, frames_out / (secs > 0 ? secs : 1));
    if (ref && frames_out)
        printf("PSNR: lowest %.1f dB, average %.1f dB; largest difference %d; %ld frames under 40 dB\n",
               psnr_min, psnr_sum / (double)frames_out, worst_diff, bad_frames);
    mpeg2dec_close(d);
    return bad_frames ? 1 : 0;
}

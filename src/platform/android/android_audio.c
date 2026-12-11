/* Android: audio output with AAudio (Android 8 and later). As on Linux, one thread owns the
   stream: it pulls samples from the app, writes them (the write blocks while the stream's
   buffer is full), handles pause and reset, and publishes how far playback has got from the
   stream's timestamps. When the output changes (headphones unplugged, a Bluetooth device),
   the stream is disconnected and opened again. While the activity is in the background the
   stream is paused, as if the app had paused it. */
#include "../platform.h"
#include "android.h"

#include <aaudio/AAudio.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#define PERIOD 1024                 /* sample frames per write */

static AAudioStream *stream;
static pthread_t thread;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static plat_audio_fill fill_fn;
static void *fill_user;
static int rate_hz, open_flag, quit, want_pause, is_paused, want_reset;
static int64_t stream_base;         /* the stream's frame count at the last reset or reopen */
static uint64_t offset;             /* frames played on earlier streams since the last reset */
static uint64_t written;            /* frames written since open or the last reset */
static uint64_t played_at;          /* frames played at the last update */
static uint64_t updated_us;

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static AAudioStream *open_stream(void)
{
    AAudioStreamBuilder *b;
    AAudioStream *s = NULL;

    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK)
        return NULL;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, rate_hz);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_POWER_SAVING);   /* movies: big buffers are fine */
    if (AAudioStreamBuilder_openStream(b, &s) != AAUDIO_OK)
        s = NULL;
    AAudioStreamBuilder_delete(b);
    if (s && AAudioStream_requestStart(s) != AAUDIO_OK) {
        AAudioStream_close(s);
        s = NULL;
    }
    return s;
}

static void publish(void)
{
    int64_t pos = 0, ns = 0;
    uint64_t p;

    if (AAudioStream_getTimestamp(stream, CLOCK_MONOTONIC, &pos, &ns) == AAUDIO_OK) {
        /* pos was played at ns: move it on to now */
        struct timespec ts;
        int64_t now;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        now = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
        if (!is_paused && now > ns)
            pos += (now - ns) * rate_hz / 1000000000;
    } else {
        pos = AAudioStream_getFramesRead(stream);
    }
    p = offset + (pos > stream_base ? (uint64_t)(pos - stream_base) : 0);
    if (p > written)
        p = written;
    pthread_mutex_lock(&lock);
    played_at = p;
    updated_us = now_us();
    pthread_mutex_unlock(&lock);
}

static void sleep_ms(int ms)
{
    struct timespec ts = {0, (long)ms * 1000000};
    nanosleep(&ts, NULL);
}

/* The output went away: a new stream on the new output, the samples still queued lost. */
static void reopen(void)
{
    AAudioStream *s;
    AAudioStream_close(stream);
    stream = NULL;
    while (!(s = open_stream())) {
        int q;
        pthread_mutex_lock(&lock);
        q = quit;
        pthread_mutex_unlock(&lock);
        if (q)
            return;
        sleep_ms(200);
    }
    pthread_mutex_lock(&lock);
    stream = s;
    offset = played_at;
    written = played_at;
    pthread_mutex_unlock(&lock);
    stream_base = AAudioStream_getFramesWritten(stream);
    if (is_paused)
        AAudioStream_requestPause(stream);
    plat_log("audio: output changed, stream opened again\n");
}

static void *audio_main(void *arg)
{
    static int16_t buf[PERIOD * 2];
    (void)arg;
    for (;;) {
        int pause_req, reset_req;
        pthread_mutex_lock(&lock);
        if (quit) {
            pthread_mutex_unlock(&lock);
            break;
        }
        pause_req = want_pause;
        reset_req = want_reset;
        pthread_mutex_unlock(&lock);
        pause_req |= android_paused();
        if (reset_req) {
            /* a flush needs a paused stream */
            AAudioStream_requestPause(stream);
            AAudioStream_requestFlush(stream);
            if (!is_paused)
                AAudioStream_requestStart(stream);
            stream_base = AAudioStream_getFramesWritten(stream);
            offset = 0;
            written = 0;
            publish();
            pthread_mutex_lock(&lock);
            want_reset = 0;
            pthread_mutex_unlock(&lock);
        }
        if (pause_req != is_paused) {
            if (pause_req)
                AAudioStream_requestPause(stream);
            else
                AAudioStream_requestStart(stream);
            is_paused = pause_req;
            publish();
        }
        if (is_paused) {
            sleep_ms(5);
            continue;
        }
        fill_fn(fill_user, buf, PERIOD);
        {
            int16_t *p = buf;
            int left = PERIOD;
            while (left > 0) {
                aaudio_result_t n = AAudioStream_write(stream, p, left, 200000000 /* 200 ms */);
                if (n == AAUDIO_ERROR_DISCONNECTED) {
                    reopen();
                    if (!stream)
                        return NULL;
                    break;
                }
                if (n < 0)
                    break;
                if (n == 0) {
                    /* not taken in 200 ms (paused by the system?): try again later */
                    pthread_mutex_lock(&lock);
                    n = quit || want_reset || want_pause != is_paused;
                    pthread_mutex_unlock(&lock);
                    if (n || android_paused())
                        break;
                    continue;
                }
                p += n * 2;
                left -= n;
                written += (uint64_t)n;
            }
        }
        publish();
    }
    return NULL;
}

int plat_audio_open(int rate, plat_audio_fill fill, void *user)
{
    rate_hz = rate;
    if (!(stream = open_stream()))
        return -1;
    fill_fn = fill;
    fill_user = user;
    quit = want_pause = is_paused = want_reset = 0;
    written = played_at = offset = 0;
    stream_base = AAudioStream_getFramesWritten(stream);
    updated_us = now_us();
    if (pthread_create(&thread, NULL, audio_main, NULL) != 0) {
        AAudioStream_close(stream);
        stream = NULL;
        return -1;
    }
    open_flag = 1;
    return 0;
}

/* The count from the last update, moved on by the time since, so the clock runs smoothly
   between writes. */
uint64_t plat_audio_played(void)
{
    uint64_t p, t, w;
    int paused;
    if (!open_flag)
        return 0;
    pthread_mutex_lock(&lock);
    p = played_at;
    t = updated_us;
    w = written;
    paused = is_paused || want_pause;
    pthread_mutex_unlock(&lock);
    if (!paused) {
        uint64_t extra = (now_us() - t) * (uint64_t)rate_hz / 1000000u;
        if (extra > PERIOD)
            extra = PERIOD;
        p += extra;
        if (p > w)
            p = w;
    }
    return p;
}

void plat_audio_pause(int paused)
{
    pthread_mutex_lock(&lock);
    want_pause = paused;
    pthread_mutex_unlock(&lock);
}

void plat_audio_reset(void)
{
    if (!open_flag)
        return;
    pthread_mutex_lock(&lock);
    want_reset = 1;
    played_at = 0;
    updated_us = now_us();
    pthread_mutex_unlock(&lock);
    /* wait for the audio thread, so the count is 0 when this returns */
    for (int i = 0; i < 300; i++) {
        int pending;
        pthread_mutex_lock(&lock);
        pending = want_reset;
        pthread_mutex_unlock(&lock);
        if (!pending)
            break;
        sleep_ms(1);
    }
}

void plat_audio_close(void)
{
    if (!open_flag)
        return;
    pthread_mutex_lock(&lock);
    quit = 1;
    pthread_mutex_unlock(&lock);
    pthread_join(thread, NULL);
    if (stream) {
        AAudioStream_requestStop(stream);
        AAudioStream_close(stream);
    }
    stream = NULL;
    open_flag = 0;
}

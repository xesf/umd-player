/* tempotest: checks the playback speed's time stretch (src/app/tempo.c).
   tempotest                              the checks; exits with 1 if one fails
   tempotest <in.s16> <speed> <out.s16>   stretches raw 48 kHz 16-bit stereo sound, to listen to */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../src/app/tempo.h"

#define RATE 48000
#define PI   3.14159265358979323846

typedef struct sound { int16_t *pcm; int count, pos, starve; } sound;

static int failed;

static void check(int ok, const char *what, double got, double want)
{
    if (!ok)
        failed = 1;
    printf("%s  %-58s %.4f (%.4f)\n", ok ? "ok  " : "FAIL", what, got, want);
}

static int source(void *user, int16_t *out, int frames)
{
    sound *s = user;
    int n = s->count - s->pos < frames ? s->count - s->pos : frames;

    if (s->starve && n > s->starve)
        n = s->starve;
    memcpy(out, s->pcm + s->pos * 2, (size_t)n * 4);
    s->pos += n;
    return n;
}

static sound tones(const double *hz, int n, int count, double level)
{
    sound s = {malloc((size_t)count * 4), count, 0, 0};

    for (int i = 0; i < count; i++) {
        double v = 0;
        for (int k = 0; k < n; k++)
            v += sin(2 * PI * hz[k] * i / RATE) * level / n;
        s.pcm[i * 2] = s.pcm[i * 2 + 1] = (int16_t)lrint(v);
    }
    return s;
}

/* The strength of hz in the sound's left channel (Goertzel, Hann window). */
static double strength(const int16_t *pcm, int n, double hz)
{
    double c = 2 * cos(2 * PI * hz / RATE), a = 0, b = 0;

    for (int i = 0; i < n; i++) {
        double w = 0.5 - 0.5 * cos(2 * PI * i / n), s = pcm[i * 2] * w + c * a - b;
        b = a;
        a = s;
    }
    return sqrt(a * a + b * b - c * a * b) * 4 / n;
}

static double pitch(const int16_t *pcm, int n, double near)
{
    double best = 0, at = 0;

    for (double hz = near * 0.6; hz < near * 1.6; hz += near / 1000) {
        double s = strength(pcm, n, hz);
        if (s > best) {
            best = s;
            at = hz;
        }
    }
    return at;
}

/* Reads all of s in callbacks of size frames. Returns the frames written. */
static int stretch_all(sound *s, double speed, double trim, int size, int16_t *out, int max, soundlog *log)
{
    static tempo t;
    int n = 0, k;

    tempo_reset(&t);
    soundlog_reset(log);
    while (n + size <= max && (k = tempo_read(&t, log, out + n * 2, size, speed, trim, s->pos == s->count, source, s)) > 0)
        n += k;
    while (n + size <= max && tempo_left(&t) &&
           (k = tempo_read(&t, log, out + n * 2, size, speed, trim, 1, source, s)) > 0)
        n += k;
    return n;
}

static void check_speeds(void)
{
    static const double hz[] = {70, 100, 220, 440, 1000, 3000};
    int count = 10 * RATE, max = 21 * RATE;
    int16_t *out = malloc((size_t)max * 4);
    soundlog log;
    char what[96];

    for (int i = 0; i < TEMPO_SPEEDS; i++) {
        double sp = tempo_speed(i), len, worst = 0, step = 0;
        if (i == TEMPO_NORMAL)
            continue;
        for (int k = 0; k < 6; k++) {
            sound s = tones(&hz[k], 1, count, 10000);
            int n = stretch_all(&s, sp, 1.0, 1024, out, max, &log);
            double p = pitch(out + RATE * 2, 4 * RATE, hz[k]);
            double a = strength(out + RATE * 2, 4 * RATE, hz[k]);

            len = (double)n / RATE;
            worst = fabs(len - 10 / sp) > fabs(worst) ? len - 10 / sp : worst;
            snprintf(what, sizeof what, "%s: %g Hz keeps its pitch", tempo_name(i), hz[k]);
            check(fabs(p / hz[k] - 1) < 0.003, what, p, hz[k]);
            snprintf(what, sizeof what, "%s: %g Hz keeps its strength", tempo_name(i), hz[k]);
            check(a > 9000 && a < 10500, what, a, 10000);
            for (int j = 1; j < n; j++) {
                double d = abs(out[j * 2] - out[j * 2 - 2]) / (2 * PI * hz[k] / RATE * 10000 + 1);
                step = d > step ? d : step;
            }
            free(s.pcm);
        }
        snprintf(what, sizeof what, "%s: 10 s comes out at the right length", tempo_name(i));
        check(fabs(worst) < 0.05, what, 10 / sp + worst, 10 / sp);
        snprintf(what, sizeof what, "%s: no clicks (steepest step, 1 is the tone's own)", tempo_name(i));
        check(step < 1.6, what, step, 1);
    }
    free(out);
}

/* A new speed every second, small and odd callbacks, a source that gives little at a time: the
   sound must go on without clicks, and at 1x come out exactly as it went in; the record must
   say which source frame each frame is. */
static void check_changes(void)
{
    static const double hz[] = {200, 330, 470};
    static const int order[] = {2, 4, 2, 0, 1, 2, 3, 0, 4, 2};
    static tempo t;
    int count = 20 * RATE, n = 0, max = 30 * RATE, same = 1, plain = 0, off = 0, k;
    int16_t *out = malloc((size_t)max * 4);
    double *src = malloc((size_t)max * sizeof *src), sp, step = 0, d;
    soundlog log;
    sound s = tones(hz, 3, count, 12000);

    s.starve = 700;
    tempo_reset(&t);
    soundlog_reset(&log);
    for (int i = 0; i < 10; i++) {
        double want = tempo_speed(order[i]);
        for (int end = n + RATE; n < end; n += k) {
            int size = 97 + (n % 5) * 300, direct = want == 1.0 && !t.on;
            uint64_t from = log.out;
            if (direct) {
                k = source(&s, out + n * 2, size);
                soundlog_add(&log, k, 1.0, 1.0);
                off++;
            } else {
                k = tempo_read(&t, &log, out + n * 2, size, want, 1.0, 0, source, &s);
                if (k == 0 && t.on)
                    k = tempo_read(&t, &log, out + n * 2, size, want, 1.0, 0, source, &s);
            }
            for (int j = 0; j < k; j++)
                src[n + j] = soundlog_at(&log, from + (uint64_t)j, &sp);
            if (direct && k) {
                double at = src[n];
                plain++;
                if (at != floor(at) || memcmp(out + n * 2, s.pcm + (int)at * 2, (size_t)k * 4) != 0)
                    same = 0;
            }
        }
    }
    check(same && plain > 20, "back at 1x the source goes on exactly, at the frame the record says", same, 1);
    check(log.out == (uint64_t)n, "the record counts every frame", (double)log.out, n);
    d = 0;
    for (int j = 1; j < n; j++) {
        double g = fabs(src[j] - src[j - 1] - 1);
        d = g > d ? g : d;
        g = abs(out[j * 2] - out[j * 2 - 2]);
        step = g > step ? g : step;
    }
    /* back to 1x, from the nominal place to the true one: a search, and what a hop at 0.5x drifts */
    check(d <= TEMPO_SEARCH + TEMPO_HOP / 2 + 1, "the record's steps stay small (frames, the most allowed)", d,
          TEMPO_SEARCH + TEMPO_HOP / 2);
    k = 0;
    for (int j = 1; j < count; j++) {
        int g = abs(s.pcm[j * 2] - s.pcm[j * 2 - 2]);
        k = g > k ? g : k;
    }
    check(step < k * 1.6, "no clicks over the changes (steepest step)", step, k);
    check(!t.on && off > 0, "1x turns the stretcher off", t.on, 0);
    free(s.pcm);
    free(out);
    free(src);
}

/* The record is right about the sound: marks placed in the source come out when it says. */
static void check_record(void)
{
    int count = 20 * RATE, max = 41 * RATE;
    int16_t *out = malloc((size_t)max * 4);
    char what[96];

    for (int i = 0; i < TEMPO_SPEEDS; i++) {
        static tempo t;
        sound s = {calloc((size_t)count, 4), count, 0, 0};
        soundlog log;
        double sp = tempo_speed(i), worst = 0;
        int n = 0, k, marks = 0;

        if (i == TEMPO_NORMAL)
            continue;
        srand(1);
        for (int m = RATE; m + 2000 < count; m += RATE)      /* 40 ms of noise every second */
            for (int j = 0; j < 1920; j++)
                s.pcm[(m + j) * 2] = s.pcm[(m + j) * 2 + 1] = (int16_t)(rand() % 16000 - 8000);
        tempo_reset(&t);
        soundlog_reset(&log);
        double loud = -1;
        while (n + 512 <= max && (k = tempo_read(&t, &log, out, 512, sp, 1.003, s.pos == s.count, source, &s)) > 0) {
            for (int j = 0; j < k; j++) {
                double at = soundlog_at(&log, (uint64_t)(n + j), NULL);
                if (abs(out[j * 2]) > 500 && at - loud > RATE / 2) {
                    double err = at - floor(at / RATE + 0.5) * RATE;
                    worst = fabs(err) > fabs(worst) ? err : worst;
                    loud = at;
                    marks++;
                }
            }
            n += k;
        }
        snprintf(what, sizeof what, "%s: %d marks heard where the record says (ms)", tempo_name(i), marks);
        check(marks == 19 && fabs(worst) < TEMPO_SEARCH + TEMPO_HOP, what, worst / 48, 0);
        free(s.pcm);
    }
    free(out);
}

static void check_cost(void)
{
    static const double hz[] = {90, 700, 2600};
    sound s = tones(hz, 3, 60 * RATE, 12000);
    int16_t *out = malloc((size_t)41 * RATE * 4);
    soundlog log;
    clock_t c = clock();
    int n = stretch_all(&s, 1.5, 1.0, 1024, out, 41 * RATE, &log);

    printf("      1.5x: %.2f ms of CPU a second of sound\n", (double)(clock() - c) * 1000 / CLOCKS_PER_SEC / ((double)n / RATE));
    free(out);
    free(s.pcm);
}

static int stretch_file(const char *in, double speed, const char *to)
{
    FILE *f = fopen(in, "rb"), *o = fopen(to, "wb");
    sound s = {0};
    soundlog log;
    long size;
    int n, max;
    int16_t *out;

    if (!f || !o)
        return 1;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    rewind(f);
    s.count = (int)(size / 4);
    s.pcm = malloc((size_t)size + 4);
    max = (int)(s.count / speed) + RATE;
    out = malloc((size_t)max * 4);
    if (!s.pcm || !out || fread(s.pcm, 4, (size_t)s.count, f) != (size_t)s.count)
        return 1;
    n = stretch_all(&s, speed, 1.0, 1024, out, max, &log);
    fwrite(out, 4, (size_t)n, o);
    fclose(f);
    fclose(o);
    free(s.pcm);
    free(out);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4)
        return stretch_file(argv[1], atof(argv[2]), argv[3]);
    check_speeds();
    check_changes();
    check_record();
    check_cost();
    printf(failed ? "tempotest: FAILED\n" : "tempotest: all pass\n");
    return failed;
}

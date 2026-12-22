#ifndef APP_TEMPO_H
#define APP_TEMPO_H

#include <stdint.h>

/* Playback speed: the sound played faster or slower at its own pitch (WSOLA: waveform-similarity
   overlap-add), and the record of what the sound card was given, from which the players tell the
   time. Both players use it from their audio callbacks; the caller holds its lock for every call. */

#define TEMPO_SPEEDS 5
#define TEMPO_NORMAL 2                    /* the index of 1x */

/* 0.5, 0.75, 1, 1.25, 1.5. */
double tempo_speed(int index);
/* "0.5x" to "1.5x". */
const char *tempo_name(int index);

/* ---- the record ---- */

#define SOUNDLOG_MARKS 512                /* at least 0.5 s of the smallest callbacks */

/* What each frame given to the sound card was: from frame out on, the source at src, moving on
   rate source frames a frame (0 for silence), while the user's speed was speed. */
typedef struct soundlog {
    struct { uint64_t out; double src, rate, speed; } mark[SOUNDLOG_MARKS];
    uint32_t first, count;
    uint64_t out;                         /* frames given since the reset */
    double src;                           /* the source frame that comes next */
} soundlog;

void soundlog_reset(soundlog *l);
/* The next frames given play the source from l->src on at rate. */
void soundlog_add(soundlog *l, int frames, double rate, double speed);
/* The source frame heard once played frames of those given have been heard; *speed (may be
   NULL) gets the speed it was given at. Past the last frame given it goes on at the same rate: the
   Vita's count starts with a buffer still queued from before. */
double soundlog_at(const soundlog *l, uint64_t played, double *speed);

/* ---- the stretcher ---- */

#define TEMPO_HOP    480                  /* 10 ms at 48 kHz: pieces are 20 ms, half overlapped */
#define TEMPO_SEARCH 360                  /* 7.5 ms: how far a piece may move from its place */
#define TEMPO_IN     4096

typedef struct tempo {
    int on;                               /* sound is inside: call tempo_read until it is off */
    int16_t in[TEMPO_IN * 2];
    int in_count;
    double in_src;                        /* the source frame at the start of in */
    double at;                            /* where the next piece belongs, in frames of in */
    int next;                             /* what follows the last piece in the source, in frames of in */
    int16_t hop[TEMPO_HOP * 2];           /* sound made and not yet read */
    int hop_pos, hop_len;
    double hop_src, hop_rate, hop_speed;
} tempo;

/* Gives up to frames of 16-bit stereo source sound; returns how many it gave. */
typedef int (*tempo_source)(void *user, int16_t *out, int frames);

void tempo_reset(tempo *t);
/* Writes up to frames of the source at speed (0.5 to 1.5) times trim (near 1: the correction of
   Screen sync), and records them in log. At speed 1 it plays what it holds, as it is, and turns
   itself off (t->on = 0): the source goes on from there without a gap. eof: the source gives no
   more. Returns the frames written: fewer when the source is short, or t turned off. */
int tempo_read(tempo *t, soundlog *log, int16_t *out, int frames, double speed, double trim, int eof,
               tempo_source source, void *user);
/* 1 while sound is inside that has not been read. */
int tempo_left(const tempo *t);

#endif

#include "tempo.h"

#include <math.h>
#include <string.h>

#define COARSE   4                        /* the search runs on mono sound at a quarter of the rate */
#define C_HOP    (TEMPO_HOP / COARSE)
#define C_SEARCH (TEMPO_SEARCH / COARSE)
#define FINE     (COARSE - 1)

static const double speeds[TEMPO_SPEEDS] = {0.5, 0.75, 1.0, 1.25, 1.5};

double tempo_speed(int index)
{
    return index >= 0 && index < TEMPO_SPEEDS ? speeds[index] : 1.0;
}

const char *tempo_name(int index)
{
    static const char *const names[TEMPO_SPEEDS] = {"0.5x", "0.75x", "1x", "1.25x", "1.5x"};
    return names[index >= 0 && index < TEMPO_SPEEDS ? index : TEMPO_NORMAL];
}

/* ---- the record ---- */

void soundlog_reset(soundlog *l)
{
    l->first = l->count = 0;
    l->out = 0;
    l->src = 0;
}

void soundlog_add(soundlog *l, int frames, double rate, double speed)
{
    uint32_t last = (l->first + l->count - 1) % SOUNDLOG_MARKS;

    if (frames <= 0)
        return;
    /* the same going on needs no new mark */
    if (!l->count || l->mark[last].rate != rate || l->mark[last].speed != speed ||
        fabs(l->mark[last].src + (double)(l->out - l->mark[last].out) * rate - l->src) > 1e-3) {
        if (l->count == SOUNDLOG_MARKS) {
            l->first = (l->first + 1) % SOUNDLOG_MARKS;
            l->count--;
        }
        last = (l->first + l->count++) % SOUNDLOG_MARKS;
        l->mark[last].out = l->out;
        l->mark[last].src = l->src;
        l->mark[last].rate = rate;
        l->mark[last].speed = speed;
    }
    l->out += (uint64_t)frames;
    l->src += frames * rate;
}

double soundlog_at(const soundlog *l, uint64_t played, double *speed)
{
    uint32_t last = (l->first + l->count - 1) % SOUNDLOG_MARKS;

    if (speed)
        *speed = l->count ? l->mark[last].speed : 1.0;
    if (!l->count)
        return l->src;
    if (played >= l->out)
        return l->src + (double)(played - l->out) * l->mark[last].rate;
    for (uint32_t i = l->count; i-- > 0;) {
        uint32_t k = (l->first + i) % SOUNDLOG_MARKS;
        if (l->mark[k].out <= played) {
            if (speed)
                *speed = l->mark[k].speed;
            return l->mark[k].src + (double)(played - l->mark[k].out) * l->mark[k].rate;
        }
    }
    return l->mark[l->first].src;
}

/* ---- the stretcher ---- */

void tempo_reset(tempo *t)
{
    t->on = 0;
    t->in_count = t->next = 0;
    t->at = 0;
    t->hop_pos = t->hop_len = 0;
}

/* Has at least n frames in t->in, if the source has them. */
static int fill(tempo *t, int n, tempo_source source, void *user)
{
    if (n > TEMPO_IN)
        n = TEMPO_IN;
    if (t->in_count < n)
        t->in_count += source(user, t->in + t->in_count * 2, n - t->in_count);
    return t->in_count >= n;
}

/* Frames before from are not needed any more. */
static void forget(tempo *t, int from)
{
    if (from <= 0)
        return;
    if (from > t->in_count)
        from = t->in_count;
    memmove(t->in, t->in + from * 2, (size_t)(t->in_count - from) * 4);
    t->in_count -= from;
    t->next -= from;
    t->at -= from;
    t->in_src += from;
}

/* How alike two stretches of sound are, whatever their loudness: the sign and the square of
   their correlation. */
static float alike(const float *a, const float *b, int n, int step)
{
    float c = 0, e = 1;

    for (int i = 0; i < n; i += step) {
        c += a[i] * b[i];
        e += b[i] * b[i];
    }
    return c * fabsf(c) / e;
}

/* The place within TEMPO_SEARCH of want whose sound is most like what follows the last piece,
   so the crossfade between them does not click or double. */
static int best_place(const tempo *t, int want)
{
    float ref[TEMPO_HOP], win[TEMPO_HOP + 2 * TEMPO_SEARCH];
    float cref[C_HOP], cwin[C_HOP + 2 * C_SEARCH];
    int lo = want - TEMPO_SEARCH, best = C_SEARCH, fine;
    float top, s;

    if (t->next >= want - TEMPO_SEARCH && t->next <= want + TEMPO_SEARCH)
        return t->next;                   /* the source just goes on: no join at all */
    for (int i = 0; i < TEMPO_HOP; i++)
        ref[i] = (float)(t->in[(t->next + i) * 2] + t->in[(t->next + i) * 2 + 1]);
    for (int i = 0; i < TEMPO_HOP + 2 * TEMPO_SEARCH; i++)
        win[i] = lo + i < 0 ? 0 : (float)(t->in[(lo + i) * 2] + t->in[(lo + i) * 2 + 1]);
    for (int i = 0; i < C_HOP; i++)
        cref[i] = ref[i * 4] + ref[i * 4 + 1] + ref[i * 4 + 2] + ref[i * 4 + 3];
    for (int i = 0; i < C_HOP + 2 * C_SEARCH; i++)
        cwin[i] = win[i * 4] + win[i * 4 + 1] + win[i * 4 + 2] + win[i * 4 + 3];
    top = alike(cref, cwin + best, C_HOP, 1);
    for (int d = 0; d <= 2 * C_SEARCH; d++)
        if ((s = alike(cref, cwin + d, C_HOP, 1)) > top) {
            top = s;
            best = d;
        }
    best = fine = best * COARSE;
    top = alike(ref, win + best, TEMPO_HOP, 2);
    for (int d = best - FINE; d <= best + FINE; d++)
        if (d >= 0 && d <= 2 * TEMPO_SEARCH && lo + d >= 0 && (s = alike(ref, win + d, TEMPO_HOP, 2)) > top) {
            top = s;
            fine = d;
        }
    return lo + fine < 0 ? 0 : lo + fine;
}

/* What is left inside after the last piece, as it is, into t->hop. Returns 0 when it is empty. */
static int play_out(tempo *t)
{
    int n = t->in_count - t->next;

    if (n <= 0)
        return 0;
    n = n < TEMPO_HOP ? n : TEMPO_HOP;
    memcpy(t->hop, t->in + t->next * 2, (size_t)n * 4);
    t->hop_len = n;
    t->hop_src = t->in_src + t->next;
    t->hop_rate = 1.0;
    t->next += n;
    t->at = t->next;
    forget(t, t->next);
    return 1;
}

/* Makes the next piece of sound into t->hop. Returns 0 when the source is short, or at speed 1
   when all that was inside has played. */
static int make_hop(tempo *t, double speed, double trim, int eof, tempo_source source, void *user)
{
    int want, place, need;

    if (speed == 1.0)
        return play_out(t);
    want = (int)lrint(t->at);
    need = want + TEMPO_SEARCH + TEMPO_HOP;
    if (need < t->next + TEMPO_HOP)
        need = t->next + TEMPO_HOP;
    if (!fill(t, need, source, user))
        return eof && play_out(t);
    place = best_place(t, want);
    if (place == t->next) {
        memcpy(t->hop, t->in + place * 2, TEMPO_HOP * 4);
    } else {
        const int16_t *a = t->in + t->next * 2, *b = t->in + place * 2;
        for (int i = 0; i < TEMPO_HOP; i++)
            for (int c = 0; c < 2; c++)
                t->hop[i * 2 + c] = (int16_t)((a[i * 2 + c] * (TEMPO_HOP - i) + b[i * 2 + c] * i) / TEMPO_HOP);
    }
    t->hop_len = TEMPO_HOP;
    t->hop_src = t->in_src + t->at;
    t->hop_rate = speed * trim;
    t->next = place + TEMPO_HOP;
    t->at += TEMPO_HOP * speed * trim;
    want = (int)t->at - TEMPO_SEARCH - 1;
    forget(t, want < t->next ? want : t->next);
    return 1;
}

int tempo_left(const tempo *t)
{
    return t->on && (t->hop_pos < t->hop_len || t->in_count > t->next);
}

int tempo_read(tempo *t, soundlog *log, int16_t *out, int frames, double speed, double trim, int eof,
               tempo_source source, void *user)
{
    int n = 0;

    if (!t->on) {
        t->on = 1;
        t->in_src = log->src;
    }
    while (n < frames) {
        int k;
        if (t->hop_pos == t->hop_len) {
            t->hop_pos = t->hop_len = 0;
            if (!make_hop(t, speed, trim, eof, source, user)) {
                if (speed == 1.0) {       /* all played: the source is next */
                    log->src = t->in_src + t->next;
                    tempo_reset(t);
                }
                break;
            }
            t->hop_speed = speed;
            log->src = t->hop_src;
        }
        k = t->hop_len - t->hop_pos < frames - n ? t->hop_len - t->hop_pos : frames - n;
        memcpy(out + n * 2, t->hop + t->hop_pos * 2, (size_t)k * 4);
        soundlog_add(log, k, t->hop_rate, t->hop_speed);
        t->hop_pos += k;
        n += k;
    }
    return n;
}

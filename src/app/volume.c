#include "volume.h"

#include "settings.h"

/* Gains of +3, +6 and +9 dB. */
static const float gains[VOLUME_BOOSTS] = {1.0f, 1.4125f, 1.9953f, 2.8184f};

#define CEILING   29205.0f      /* -1 dB of full scale: where the limiter holds the peaks */
#define RELEASE   0.99986f      /* per sample at 48 kHz: the gain comes back up over about 150 ms */

static float envelope;          /* the recent peak after the gain, falling slowly */

void volume_apply(int16_t *pcm, int frames)
{
    int boost = settings_get()->volume_boost;
    float g;

    if (boost <= 0 || boost >= VOLUME_BOOSTS) {
        envelope = 0;
        return;
    }
    g = gains[boost];
    for (int i = 0; i < frames; i++) {
        float l = pcm[i * 2] * g, r = pcm[i * 2 + 1] * g;
        float peak = l < 0 ? -l : l, pr = r < 0 ? -r : r;
        float k;

        if (pr > peak)
            peak = pr;
        /* rises at once with a peak, falls back slowly: no pumping between words */
        envelope = peak > envelope ? peak : envelope * RELEASE;
        k = envelope > CEILING ? CEILING / envelope : 1.0f;
        l *= k;
        r *= k;
        pcm[i * 2] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        pcm[i * 2 + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
}

const char *volume_boost_name(int boost)
{
    static const char *const names[VOLUME_BOOSTS] = {"Off", "+1", "+2", "+3"};
    return boost > 0 && boost < VOLUME_BOOSTS ? names[boost] : names[0];
}

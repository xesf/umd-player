#ifndef APP_VOLUME_H
#define APP_VOLUME_H

#include <stdint.h>

/* Volume boost, for discs mixed quietly: the options panel's Volume boost row (0 to
   VOLUME_BOOSTS - 1, settings_get()->volume_boost). Each step is 3 dB; a limiter brings loud
   moments back under full scale, so the boost raises quiet speech without distorting the
   loud scenes. Both players call it from their audio callbacks, before the menu sounds. */

#define VOLUME_BOOSTS 4

/* Applies the boost to frames of 16-bit stereo, in place. */
void volume_apply(int16_t *pcm, int frames);
/* "Off", "+1", "+2" or "+3". */
const char *volume_boost_name(int boost);

#endif

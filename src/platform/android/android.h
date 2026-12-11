#ifndef ANDROID_PLAT_H
#define ANDROID_PLAT_H

/* What android_main.c gives the shared POSIX code (posix_sys.c) and the audio output. */

/* The app's internal data folder (settings, resume points, log.txt). */
const char *android_data_dir(void);
/* The system language as two lowercase letters, "en" when unknown. */
void android_language(char out[3]);
/* Battery percent (-1 when unknown) and whether it is charging, read at most every 30 s. */
void android_battery(int *percent, int *charging);
/* 1 while the activity is in the background: the audio output holds still. */
int android_paused(void);

#endif

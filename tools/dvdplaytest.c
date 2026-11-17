/* dvdplaytest: plays a DVD title headlessly on the null platform and reports, every second,
   the clock, the frames shown, dropped and late, and sound underruns.
     dvdplaytest <iso> <seconds> [title] [<time>:<button>]...
   Buttons as in playtest: up down left right cross circle square triangle l r start select.
   DVD_START=seconds starts there; DVD_SUB=n picks subtitle stream n (-1 off); DVD_MENUS=1 plays
   through the disc's menus.
   Exits with 1 if no frame was shown for 3 s while playing (a stall). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../src/app/dvdplay.h"
#include "../src/app/settings.h"
#include "../src/platform/platform.h"

extern uint32_t null_presents;

static uint32_t button(const char *name)
{
    static const struct { const char *n; uint32_t b; } map[] = {
        {"up", PLAT_BTN_UP}, {"down", PLAT_BTN_DOWN}, {"left", PLAT_BTN_LEFT}, {"right", PLAT_BTN_RIGHT},
        {"cross", PLAT_BTN_CROSS}, {"circle", PLAT_BTN_CIRCLE}, {"square", PLAT_BTN_SQUARE},
        {"triangle", PLAT_BTN_TRIANGLE}, {"l", PLAT_BTN_L}, {"r", PLAT_BTN_R}, {"start", PLAT_BTN_START},
        {"select", PLAT_BTN_SELECT}};
    for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (strcmp(name, map[i].n) == 0)
            return map[i].b;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: dvdplaytest <iso> <seconds> [title] [<time>:<button>]...\n");
        return 2;
    }
    double seconds = atof(argv[2]);
    int first_button = 3;
    dvdplay_options opt = {.iso_path = argv[1], .title = -1, .subtitle = -2};
    if (getenv("DVD_START"))
        opt.start = (uint64_t)(atof(getenv("DVD_START")) * 90000);
    if (getenv("DVD_MENUS"))
        opt.menus = 1;
    if (getenv("DVD_SKIP"))
        settings_get()->skip_clips = 1;
    if (getenv("DVD_SUB"))
        opt.subtitle = atoi(getenv("DVD_SUB"));
    if (argc > 3 && !strchr(argv[3], ':')) {
        opt.title = atoi(argv[3]);
        first_button = 4;
    }
    dvdplay *p = dvdplay_open(&opt);
    if (!p) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    uint64_t start = plat_time_us(), last_report = start, last_shown_change = start;
    dvdplay_stats prev = {0}, st;
    int stall = 0, fired[64] = {0};
    while (plat_time_us() - start < (uint64_t)(seconds * 1e6)) {
        double t = (plat_time_us() - start) / 1e6;
        uint32_t pressed = 0;
        for (int i = first_button; i < argc && i - first_button < 64; i++) {
            const char *c = strchr(argv[i], ':');
            if (c && !fired[i - first_button] && t >= atof(argv[i])) {
                fired[i - first_button] = 1;
                pressed |= button(c + 1);
                printf("%6.2f s: press %s\n", t, c + 1);
            }
        }
        if (!dvdplay_update(p, pressed)) {
            printf("player closed at %.1f s (next title %d)\n", t, dvdplay_next_title(p));
            break;
        }
        dvdplay_get_stats(p, &st);
        if (st.shown != prev.shown)
            last_shown_change = plat_time_us();
        if (plat_time_us() - last_shown_change > 3000000 && !stall) {
            printf("STALL: no frame for 3 s at %.1f s\n", t);
            stall = 1;
        }
        if (plat_time_us() - last_report >= 1000000) {
            printf("%6.1f s  clock %8.2f s  shown %4u (+%3u) dropped %u late %u decoded %u underruns %u  es %u KB pcm %.2f s queued %u subs %u\n", t,
                   st.now / 90000.0, st.shown, st.shown - prev.shown, st.dropped, st.late, st.decoded, st.underruns,
                   st.es_bytes / 1024, st.pcm_frames / 48000.0, st.queued, st.subtitles);
            prev = st;
            last_report = plat_time_us();
        }
        prev.now = st.now;
        prev.decoded = st.decoded;
        if (st.shown != prev.shown)
            prev.shown = prev.shown;    /* per-second count above */
        usleep(16000);
    }
    dvdplay_close(p);
    return stall;
}

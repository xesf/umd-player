/* dvdinfo: prints the titles, chapters, and streams of a DVD image.
     dvdinfo <iso> [-v]
   -v checks every cell: the first sector must be a navigation pack, and the time between the
   first VOBU's start and the last VOBU's end (from the navigation packs) must match the cell
   time in the IFO within one frame. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_source.h"
#include "../src/core/dvd_ifo.h"
#include "../src/core/iso9660.h"

static const char *coding_name(int c)
{
    static const char *n[] = { "AC-3", "MPEG-1", "MPEG-2", "LPCM", "DTS", "other" };
    return n[c];
}

static void print_time(uint32_t ms)
{
    printf("%u:%02u:%02u.%03u", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
}

/* Reads a navigation pack's VOBU start and end times (90 kHz). Returns 0 or -1. */
static int nav_times(const umd_source *src, uint32_t lba, uint32_t *s_ptm, uint32_t *e_ptm)
{
    uint8_t s[UMD_SECTOR_SIZE];
    uint32_t p;

    if (src->read_sectors(src->user, lba, 1, s) < 0 || memcmp(s, "\0\0\1\xBA", 4) != 0)
        return -1;
    p = 14 + (s[13] & 7);
    if (memcmp(s + p, "\0\0\1\xBB", 4) == 0)                 /* system header */
        p += 6 + (uint32_t)(s[p + 4] << 8 | s[p + 5]);
    if (p + 0x1C > UMD_SECTOR_SIZE || memcmp(s + p, "\0\0\1\xBF", 4) != 0 || s[p + 6] != 0)
        return -1;                                           /* PCI substream is 0 */
    const uint8_t *pci = s + p + 7;
    *s_ptm = (uint32_t)pci[12] << 24 | (uint32_t)pci[13] << 16 | (uint32_t)pci[14] << 8 | pci[15];
    *e_ptm = (uint32_t)pci[16] << 24 | (uint32_t)pci[17] << 16 | (uint32_t)pci[18] << 8 | pci[19];
    return 0;
}

static int check_title(const umd_source *src, const dvd_disc *d, const dvd_title *t, int *cells_ok)
{
    const dvd_vts *vts = &d->vts[t->vts];
    uint32_t frame = t->fps == 25 ? 3600 : 3003;
    int bad = 0;

    for (int c = 0; c < t->ncells; c++) {
        const dvd_cell *cell = &t->cells[c];
        uint32_t s0, e0, s1, e1;

        if (cell->last >= vts->vob_sectors || cell->last_vobu > cell->last || cell->first > cell->last_vobu) {
            printf("  cell %d: sectors %u-%u outside the VOBs (%u sectors)\n", c + 1, cell->first, cell->last, vts->vob_sectors);
            bad++;
            continue;
        }
        if (nav_times(src, vts->vob_lba + cell->first, &s0, &e0) < 0 ||
            nav_times(src, vts->vob_lba + cell->last_vobu, &s1, &e1) < 0) {
            printf("  cell %d: no navigation pack at its first or last VOBU\n", c + 1);
            bad++;
            continue;
        }
        int64_t nav = (int64_t)e1 - s0;                 /* 90 kHz */
        int64_t ifo = (int64_t)cell->ms * 90;
        if (llabs(nav - ifo) > frame + 90) {            /* one frame, plus the ms rounding */
            printf("  cell %d: IFO %u ms, navigation packs %lld ms\n", c + 1, cell->ms, (long long)(nav / 90));
            bad++;
        } else {
            (*cells_ok)++;
        }
    }
    return bad;
}

int main(int argc, char **argv)
{
    umd_source src;
    iso_volume v;
    dvd_disc d;
    int verify = argc > 2 && strcmp(argv[2], "-v") == 0;
    int bad = 0, cells_ok = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: dvdinfo <iso> [-v]\n");
        return 2;
    }
    if (host_source_open(&src, argv[1]) < 0 || iso_open(&v, &src) < 0) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }
    if (dvd_open(&d, &v) < 0) {
        fprintf(stderr, "not a DVD-Video image, or a damaged one\n");
        return 1;
    }
    printf("volume: \"%s\"\n", v.volume_id);
    for (int i = 0; i < d.nvts; i++) {
        const dvd_vts *t = &d.vts[i];
        if (!t->vob_sectors)
            continue;
        printf("VTS %d: MPEG-%d %ux%u %s %s%s, VOBs at sector %u (%u sectors)\n", i + 1, t->mpeg, t->width, t->height,
               t->pal ? "PAL" : "NTSC", t->wide ? "16:9" : "4:3", t->letterboxed ? " letterboxed" : "", t->vob_lba, t->vob_sectors);
        for (int a = 0; a < t->naudio; a++)
            printf("  audio %d: %s %u ch %u Hz %s ext %u\n", a, coding_name(t->audio[a].coding), t->audio[a].channels,
                   t->audio[a].rate, t->audio[a].lang[0] ? t->audio[a].lang : "--", t->audio[a].ext);
        for (int s = 0; s < t->nsubp; s++)
            printf("  subtitle %d: %s ext %u\n", s, t->subp[s].lang[0] ? t->subp[s].lang : "--", t->subp[s].ext);
    }
    int longest = dvd_longest_title(&d);
    for (int i = 0; i < d.ntitles; i++) {
        const dvd_title *t = &d.titles[i];
        printf("title %2d%s VTS %d  ", i + 1, i == longest ? "*" : " ", t->vts + 1);
        print_time(t->ms);
        printf("  %d fps  %d chapters  %d cells  %d angles\n", t->fps, t->nchapters, t->ncells, t->angles);
        printf("  chapters:");
        for (int c = 0; c < t->nchapters; c++) {
            printf(" ");
            print_time(t->chapter_ms[c]);
        }
        int il = 0;
        for (int c = 0; c < t->ncells; c++)
            il += t->cells[c].interleaved;
        if (il) {
            printf("\n  interleaved cells:");
            for (int c = 0; c < t->ncells; c++)
                if (t->cells[c].interleaved)
                    printf(" %d", c + 1);
        }
        printf("\n  streams:");
        for (int a = 0; a < DVD_MAX_AUDIO; a++)
            if (t->audio_id[a] >= 0)
                printf(" audio%d=0x%02X", a, t->audio_id[a]);
        for (int s = 0; s < DVD_MAX_SUBP; s++)
            if (t->subp_id[s] >= 0)
                printf(" sub%d=0x%02X", s, t->subp_id[s]);
        printf("\n");
        if (verify)
            bad += check_title(&src, &d, t, &cells_ok);
    }
    if (verify)
        printf("check: %d cells match, %d problems\n", cells_ok, bad);
    dvd_close(&d);
    host_source_close(&src);
    return bad ? 1 : 0;
}

/* spudump: decodes the subtitles of a DVD title (src/core/dvd_spu.c) and prints their times.
     spudump <iso> <title> <stream> <from seconds> <count> [out-prefix]
   stream is the logical subtitle stream (0 for the first). With out-prefix, each picture is
   also written as <prefix>NN.pam (RGBA) for viewing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_source.h"
#include "../src/core/dvd_ifo.h"
#include "../src/core/dvd_spu.h"
#include "../src/core/iso9660.h"
#include "../src/core/mpeg_ps.h"

int main(int argc, char **argv)
{
    umd_source src;
    iso_volume v;
    dvd_disc d;
    if (argc < 6) {
        fprintf(stderr, "usage: spudump <iso> <title> <stream> <from s> <count> [prefix]\n");
        return 2;
    }
    if (host_source_open(&src, argv[1]) < 0 || iso_open(&v, &src) < 0 || dvd_open(&d, &v) < 0)
        return 1;
    int ti = atoi(argv[2]) - 1, si = atoi(argv[3]), count = atoi(argv[5]), got = 0;
    double from = atof(argv[4]);
    const dvd_title *t = &d.titles[ti];
    int id = t->subp_id[si];
    if (id < 0) {
        fprintf(stderr, "no subtitle stream %d in title %d\n", si, ti + 1);
        return 1;
    }
    /* start sector: proportional through the title's sectors */
    uint64_t at = 0;
    static uint8_t unit[65536];
    uint32_t ulen = 0, usize = 0;
    uint64_t upts = 0;
    uint8_t s[2048];
    for (int c = 0; c < t->ncells && got < count; c++) {
        const dvd_cell *cl = &t->cells[c];
        if ((at + cl->ms) / 1000.0 < from) {
            at += cl->ms;
            continue;
        }
        uint32_t first = cl->first;
        if (at / 1000.0 < from)
            first += (uint32_t)((cl->last - cl->first) * ((from - at / 1000.0) / (cl->ms / 1000.0)));
        for (uint32_t sec = first; sec <= cl->last && got < count; sec++) {
            if (src.read_sectors(src.user, dvd_sector(&d, t, sec), 1, s) < 0)
                break;
            uint32_t pos = 0;
            ps_packet pk;
            while (pos < 2048 && ps_next(s, 2048, &pos, &pk) == PS_OK) {
                if (pk.stream_id != PS_STREAM_PRIVATE1 || pk.sub_id != id || pk.size < 2)
                    continue;
                const uint8_t *p = pk.data + 1;
                uint32_t n = pk.size - 1;
                if (pk.pts != PS_NO_TS && ulen == 0) {
                    upts = pk.pts;
                    usize = dvd_spu_size(p, n);
                }
                if (usize == 0 || ulen + n > sizeof unit) {
                    ulen = usize = 0;
                    continue;
                }
                memcpy(unit + ulen, p, n);
                ulen += n;
                if (ulen >= usize) {
                    dvd_spu sp;
                    if (dvd_spu_decode(unit, usize, t->palette, &sp) == 0) {
                        printf("unit %2d: pts %.3f s, shows %.3f to %s, %dx%d at %d,%d%s\n", got, upts / 90000.0,
                               (upts + sp.start) / 90000.0, sp.stop == UINT32_MAX ? "next" : "", sp.w, sp.h, sp.x, sp.y,
                               sp.forced ? ", forced" : "");
                        if (sp.stop != UINT32_MAX)
                            printf("          hides %.3f s\n", (upts + sp.stop) / 90000.0);
                        if (argc > 6) {
                            char name[512];
                            snprintf(name, sizeof name, "%s%02d.pam", argv[6], got);
                            FILE *f = fopen(name, "wb");
                            fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", sp.w, sp.h);
                            fwrite(sp.rgba, 4, (size_t)sp.w * sp.h, f);
                            fclose(f);
                        }
                        free(sp.rgba);
                    } else {
                        printf("unit %2d: pts %.3f s: nothing shown or damaged (%u bytes)\n", got, upts / 90000.0, usize);
                    }
                    got++;
                    ulen = usize = 0;
                }
            }
        }
        at += cl->ms;
    }
    dvd_close(&d);
    return 0;
}

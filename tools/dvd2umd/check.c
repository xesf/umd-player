/* dvd2umdcheck: presses the same random buttons on a DVD and on the UMD converted from it.
     dvd2umdcheck <dvd.iso> <umd.iso> [steps] [seed] [-v] [-p dir]
   The DVD side is src/core/dvd_nav.c, the UMD side the converted disc's menu file in the player's
   own menu engine (src/app/menu.c) with a simulated player. After every step both must play the
   same cell of the same program chain, with the same registers, and each lit button must look
   as the DVD's subpicture has it (-p saves both pictures). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/app/menu.h"
#include "../../src/core/dvd_nav.h"
#include "../../src/core/dvd_pci.h"
#include "../../src/core/iso9660.h"
#include "../../src/core/umdv.h"
#include "../../src/platform/platform.h"
#include "../../src/core/canvas.h"
#include "../../src/core/dvd_spu.h"
#include "../../src/core/mpeg_ps.h"
#include "../host_source.h"
#include "pngw.h"

static struct {
    iso_volume vol;
    umdv_playlist pl;
    menu_status st;
    int menu_mode, hold, plays;
    int saved, saved_ch;
    uint64_t now;
    /* what the script says */
    int seen, stopped;
    int dom, vts, pgcn, cell, g[16], s[16];
    int errors;
} u;

static struct {
    umd_source src;
    iso_volume vol;
    dvd_nav *n;
    nav_play p;
    int cell, stopped, hl, have, looped;
    dvd_hli h;
} d;

static int verbose;
static uint32_t rng;

static uint32_t rnd(uint32_t n)
{
    rng = rng * 1103515245 + 12345;
    return (rng >> 16) % n;
}

/* ---- the UMD side ---- */

static uint8_t *u_read(void *user, const char *path, uint32_t *size)
{
    iso_entry e;
    uint8_t *b;
    (void)user;
    if (iso_find(&u.vol, path, &e) < 0 || !(b = malloc(e.size + 1)))
        return NULL;
    if (iso_read(&u.vol, &e, 0, b, e.size) != (int64_t)e.size) {
        free(b);
        return NULL;
    }
    *size = e.size;
    return b;
}

static menu *the_menu;

/* A title the player keeps a place in. The film also by name: a test image is short. */
static int is_film(int title)
{
    return title >= 1 && (strcmp(u.pl.titles[title - 1].name, "Feature") == 0 || (the_menu && menu_title_resumable(the_menu, title)));
}

static void keep(void)
{
    if (u.st.playing && !u.menu_mode && is_film(u.st.playlist)) {
        u.saved = u.st.playlist;
        u.saved_ch = u.st.chapter;
    }
}

static void u_play(void *user, int title, int chapter, int audio, int sub, int menu_mode, int one)
{
    (void)user;
    if (title < 1 || title > u.pl.title_count || chapter > u.pl.titles[title - 1].chapter_count) {
        printf("the script plays title %d chapter %d, which the disc does not have\n", title, chapter);
        u.errors++;
        return;
    }
    if (one && chapter >= u.pl.titles[title - 1].chapter_count) {
        printf("title %d chapter %d has no chapter after it to hold at\n", title, chapter);
        u.errors++;
    }
    keep();
    u.st.playing = 1;
    u.st.playlist = title;
    u.st.chapter = chapter;
    u.st.audio = audio;
    u.st.subtitle = sub;
    u.menu_mode = menu_mode;
    u.hold = one;
    u.plays++;
}

static void u_stop(void *user)
{
    (void)user;
    keep();
    u.st.playing = 0;
}

static int u_resume(void *user)
{
    (void)user;
    if (!u.saved)
        return -1;
    u_play(user, u.saved, u.saved_ch, u.st.audio, u.st.subtitle, 0, 0);
    return 0;
}

static void u_status(void *user, menu_status *st) { (void)user; *st = u.st; }
static void u_audio(void *user, int a) { (void)user; u.st.audio = a; }
static void u_sub(void *user, int s) { (void)user; u.st.subtitle = s; }
static void u_window(void *user, float x, float y, float w, float h) { (void)user; (void)x; (void)y; (void)w; (void)h; }
static void u_sound(void *user, const int16_t *pcm, int frames) { (void)user; (void)pcm; (void)frames; }
static void u_play_on(void *user) { (void)user; }

static void read_ints(const char *p, int *out, int n)
{
    for (int i = 0; i < n; i++) {
        char *end;
        out[i] = (int)strtol(p, &end, 10);
        p = end;
    }
}

static void u_log(void *user, const char *msg)
{
    const char *p = strstr(msg, "\"DVD ");
    (void)user;
    if (verbose > 1)
        printf("      %s\n", msg);
    if (strstr(msg, "vsmx:") || strstr(msg, "no handler") || strstr(msg, "too many")) {
        printf("menu engine: %s\n", msg);
        u.errors++;
    }
    if (!p)
        return;
    p += 5;
    if (strncmp(p, "play ", 5) == 0) {
        int v[4];
        read_ints(p + 5, v, 4);
        u.dom = v[0];
        u.vts = v[1];
        u.pgcn = v[2];
        u.cell = v[3];
        u.seen++;
    } else if (strncmp(p, "g ", 2) == 0) {
        read_ints(p + 2, u.g, 16);
    } else if (strncmp(p, "s ", 2) == 0) {
        read_ints(p + 2, u.s, 16);
    } else if (strncmp(p, "stop", 4) == 0) {
        u.stopped = 1;
    }
}

static void run_menu(menu *m, uint32_t buttons, uint64_t us)
{
    uint64_t end = u.now + us;
    menu_update(m, buttons, 0, u.now);
    while (u.now < end) {
        u.now += 16667;
        menu_update(m, 0, 0, u.now);
    }
}

/* ---- the DVD side ---- */

static void d_play(void)
{
    if (dvd_nav_play(d.n, &d.p) != 1)
        d.stopped = 1;
    else
        d.cell = d.p.start_cell;
}

static void d_cell_done(void)
{
    int next, r = dvd_nav_cell_done(d.n, d.cell, &next);
    if (r == 1) {
        d.cell = next;
        return;
    }
    if (r == 2)
        dvd_nav_pgc_done(d.n);
    d_play();
}

static int d_buttons(void)
{
    static struct { uint32_t first; int have; dvd_hli h; } cache[4096];
    static int count;
    const nav_cell *c = &d.p.cells[d.cell];
    uint8_t s[2048];
    uint32_t ms = 0;

    d.have = 0;
    for (int i = 0; i < d.p.ncells; i++)
        ms += d.p.cells[i].ms;
    if (d.p.domain == NAV_VTST && ms >= 10 * 60 * 1000 && !c->still)
        return 0;
    for (int i = 0; i < count; i++)
        if (cache[i].first == c->first) {
            d.h = cache[i].h;
            return d.have = cache[i].have;
        }
    for (uint32_t l = c->first; l <= c->last && l <= c->first + 4000 && !d.have; l++)
        d.have = d.src.read_sectors(d.src.user, l, 1, s) >= 0 && dvd_pci_parse(s, &d.h) == 1 && d.h.count > 0;
    if (count < 4096) {
        cache[count].first = c->first;
        cache[count].h = d.h;
        cache[count++].have = d.have;
    }
    return d.have;
}

/* The button lit when a menu's cell shows. */
static void d_show(void)
{
    static uint32_t shown;
    int b, looped = d.looped && shown == d.p.cells[d.cell].first;
    d.looped = 0;
    shown = d.p.cells[d.cell].first;
    if (!d_buttons()) {
        d.hl = 0;
        return;
    }
    b = dvd_nav_sprm(d.n, 8) >> 10;
    if (d.h.force_select && !looped)       /* a menu video that loops by itself keeps the button lit */
        b = d.h.force_select;
    if (b < 1 || b > d.h.count)
        b = 1;
    d.hl = b;
    dvd_nav_set_button(d.n, b);
}

/* ---- pictures: the button lit, as the UMD's menu draws it and as the DVD's subpicture says ---- */

#define PW 960
#define PH 544

static int pics, pics_bad;
static double worst;

static uint8_t *d_picture(void)
{
    static uint8_t unit[65536];
    uint8_t s[2048];
    const nav_cell *c = &d.p.cells[d.cell];
    const dvd_button *b = &d.h.button[d.hl - 1];
    uint32_t len = 0, size = 0;
    int id = -1, k = b->scheme - 1;
    dvd_spu sp;
    static const uint8_t none[4];

    for (int i = 0; i < 32 && id < 0; i++)
        id = d.p.subp_id[i];
    if (id < 0)
        id = 0x20;
    for (uint32_t l = c->first; l <= c->last && l < c->first + 4000; l++) {
        uint32_t pos = 0;
        ps_packet pk;
        if (d.src.read_sectors(d.src.user, l, 1, s) < 0)
            return NULL;
        while (pos < 2048 && ps_next(s, 2048, &pos, &pk) == PS_OK) {
            if (pk.stream_id != PS_STREAM_PRIVATE1 || pk.sub_id != id || pk.size < 2)
                continue;
            if (pk.pts != PS_NO_TS) {
                len = 0;
                size = dvd_spu_size(pk.data + 1, pk.size - 1);
            }
            if (!size || len + pk.size - 1 > sizeof(unit))
                continue;
            memcpy(unit + len, pk.data + 1, pk.size - 1);
            len += pk.size - 1;
            if (len < size)
                continue;
            if (dvd_spu_decode_menu(unit, size, d.p.palette, &sp) == 0) {
                /* the video's 720 pixels on the menu layer, as a PSP shows them (menus.c) */
                double all = PW / 854.0 * 720 * (d.p.wide ? 40.0 / 33 : 10.0 / 11);
                double kx = all / d.p.width, ky = (double)PH / d.p.height, left = (PW - all) / 2;
                uint8_t *out;
                dvd_spu_highlight(&sp, d.p.palette, k < 0 ? 0 : b->x0, b->y0, k < 0 ? -1 : b->x1, b->y1,
                                  k < 0 ? none : d.h.sel_color[k], k < 0 ? none : d.h.sel_alpha[k]);
                out = pngw_scale(sp.rgba, sp.w, sp.h, left + sp.x * kx, sp.y * ky, left + (sp.x + sp.w) * kx,
                                 (sp.y + sp.h) * ky, PW, PH);
                free(sp.rgba);
                free(sp.index);
                return out;
            }
            size = 0;
        }
    }
    return calloc(PW * PH, 4);
}

static void save_pam(const char *name, const uint8_t *rgba)
{
    FILE *f = fopen(name, "wb");
    if (!f)
        return;
    fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", PW, PH);
    fwrite(rgba, 4, PW * PH, f);
    fclose(f);
}

/* Each button of each menu cell once. The error is the difference a viewer sees over a grey
   picture, over the area that either draws. */
static void same_picture(menu *m, const char *dir)
{
    static struct { uint32_t first; int hl; } seen[8192];
    static int count;
    static uint8_t mine[PW * PH * 4];
    canvas c = {mine, PW, PH, PW * 4};
    uint32_t first = d.p.cells[d.cell].first;
    uint8_t *want;
    double sum = 0, area = 0, err;

    for (int i = 0; i < count; i++)
        if (seen[i].first == first && seen[i].hl == d.hl)
            return;
    if (count == 8192 || (want = d_picture()) == NULL)
        return;
    seen[count].first = first;
    seen[count++].hl = d.hl;
    menu_draw(m, &c);
    for (int i = 0; i < PW * PH; i++) {
        const uint8_t *a = mine + i * 4, *b = want + i * 4;
        if (!a[3] && !b[3])
            continue;
        area++;
        for (int k = 0; k < 3; k++)
            sum += abs((a[k] * a[3] + 100 * (255 - a[3])) / 255 - (b[k] * b[3] + 100 * (255 - b[3])) / 255) / 3.0;
    }
    err = area ? sum / area : 0;
    pics++;
    if (err > worst)
        worst = err;
    if (verbose || err > 20)
        printf("picture %.1f: %d_%d_%d_%d_b%d\n", err, (int)d.p.domain, d.p.vtsn, d.p.pgcn, d.cell, d.hl);
    if (err > 20) {
        pics_bad++;
        printf("picture: domain %d/%d chain %d cell %d button %d differs by %.1f\n", (int)d.p.domain, d.p.vtsn, d.p.pgcn, d.cell,
               d.hl, err);
    }
    if (dir && (err > 20 || pics <= 400)) {
        char name[600];
        snprintf(name, sizeof(name), "%s/%d_%d_%d_%d_b%d_umd.pam", dir, (int)d.p.domain, d.p.vtsn, d.p.pgcn, d.cell, d.hl);
        save_pam(name, mine);
        snprintf(name, sizeof(name), "%s/%d_%d_%d_%d_b%d_dvd.pam", dir, (int)d.p.domain, d.p.vtsn, d.p.pgcn, d.cell, d.hl);
        save_pam(name, want);
    }
    free(want);
}

/* 1: the menu was left. */
static int d_press(int b)
{
    int next, r = dvd_nav_button(d.n, d.h.button[b - 1].cmd, b, &next);
    if (r == 1)
        d_play();
    else if (r == 2)
        d.cell = next;
    return r > 0;
}

/* ---- both ---- */

static int same(const char *what, int step)
{
    int ok = 1;
    if (u.stopped || d.stopped)
        ok = u.stopped == d.stopped;
    else {
        ok = u.dom == (int)d.p.domain && (u.dom == 1 || u.vts == d.p.vtsn) && u.pgcn == d.p.pgcn && u.cell == d.cell;
        for (int i = 0; i < 16; i++)
            ok &= u.g[i] == dvd_nav_gprm(d.n, i);
        for (int i = 1; i < 16; i++)
            ok &= u.s[i] == dvd_nav_sprm(d.n, i);
    }
    if (!ok || verbose)
        printf("%s step %d, %s: UMD %s%d/%d chain %d cell %d, DVD %s%d/%d chain %d cell %d\n", ok ? "ok  " : "DIFF", step, what,
               u.stopped ? "stopped " : "", u.dom, u.vts, u.pgcn, u.cell, d.stopped ? "stopped " : "", (int)d.p.domain, d.p.vtsn,
               d.p.pgcn, d.cell);
    if (!ok) {
        for (int i = 0; i < 16; i++)
            if (u.g[i] != dvd_nav_gprm(d.n, i))
                printf("     g%d: UMD %d, DVD %d\n", i, u.g[i], dvd_nav_gprm(d.n, i));
        for (int i = 1; i < 16; i++)
            if (u.s[i] != dvd_nav_sprm(d.n, i))
                printf("     s%d: UMD %d, DVD %d\n", i, u.s[i], dvd_nav_sprm(d.n, i));
    }
    return ok;
}

int main(int argc, char **argv)
{
    static uint8_t been[4][100][1024];
    menu_player mp = {NULL, u_read, u_play, u_stop, u_resume, u_status, u_audio, u_sub, u_window, u_log, u_sound, u_play_on};
    static const uint32_t dirs[4] = {PLAT_BTN_UP, PLAT_BTN_DOWN, PLAT_BTN_LEFT, PLAT_BTN_RIGHT};
    static umd_source usrc;
    const char *pictures = NULL;
    int steps = 1000, presses = 0, moves = 0, chains = 0, films = 0, starts = 0, nums = 0, stayed = 0;
    menu *m = NULL;
    iso_entry e;
    uint8_t *b;

    rng = 1;
    for (int i = 3; i < argc; i++)
        if (strncmp(argv[i], "-v", 2) == 0)
            verbose = argv[i][2] == 'v' ? 2 : 1;
        else if (strcmp(argv[i], "-p") == 0)
            pictures = i + 1 < argc ? argv[++i] : NULL;
        else if (nums++ == 0)
            steps = atoi(argv[i]);
        else
            rng = (uint32_t)atoi(argv[i]);
    if (argc < 3 || host_source_open(&d.src, argv[1]) < 0 || iso_open(&d.vol, &d.src) < 0 || !(d.n = dvd_nav_open(&d.vol)) ||
        host_source_open(&usrc, argv[2]) < 0 || iso_open(&u.vol, &usrc) < 0 ||
        iso_find(&u.vol, "UMD_VIDEO/PLAYLIST.UMD", &e) < 0 || !(b = malloc(e.size)) ||
        iso_read(&u.vol, &e, 0, b, e.size) != (int64_t)e.size || umdv_playlist_parse(b, e.size, &u.pl) < 0) {
        fprintf(stderr, "usage: dvd2umdcheck <dvd.iso> <umd.iso> [steps] [seed] [-v]\n");
        return 2;
    }
    for (int step = 0; step < steps; step++) {
        const char *what = "start";
        if (!m) {
            /* both from the beginning */
            menu_close(m);
            stayed = 0;
            u.stopped = d.stopped = u.saved = u.st.playing = 0;
            u.st.playlist = 0;
            the_menu = NULL;
            if ((m = menu_open(&mp, "en")) == NULL)
                return 2;
            the_menu = m;
            menu_set_state(m, "v1 0 0 0 0 0 1 i77");
            u.seen = 0;
            menu_start(m);
            dvd_nav_start(d.n);
            d_play();
            starts++;
            if (!same(what, step))
                return 1;
            continue;
        }
        /* The first picture shows; then maybe later cells of the same UMD title. */
        u.seen = 0;
        if (!stayed) {
            int chapter = u.st.chapter, all = u.pl.titles[u.st.playlist - 1].chapter_count;
            menu_chapter_changed(m, chapter);
            run_menu(m, 0, 50000);
            d_show();
            while (!u.hold && chapter < all && u.menu_mode && (rnd(3) || !d.have)) {
                int had = d.cell;
                u.st.chapter = ++chapter;
                menu_chapter_changed(m, chapter);
                run_menu(m, 0, 50000);
                d_cell_done();
                if (d.stopped || d.cell != had + 1) {
                    printf("DIFF step %d: the DVD leaves the chain inside a UMD title\n", step);
                    return 1;
                }
                d_show();
            }
        }
        stayed = 0;
        if (d.have) {
            /* a delay before the buttons show */
            for (int k = 0; k < 400 && !menu_has_focus(m); k++)
                run_menu(m, 0, 50000);
            if (!menu_has_focus(m)) {
                printf("DIFF step %d: the DVD has buttons, the UMD none\n", step);
                return 1;
            }
        }
        if (d.have && (rnd(12) || u.hold)) {
            d.looped = 0;
            /* a few direction keys, then the button */
            int left = 0;
            same_picture(m, pictures);
            for (int k = (int)rnd(6); k > 0 && !left; k--) {
                int dir = (int)rnd(4);
                const dvd_button *q = &d.h.button[d.hl - 1];
                int to = dir == 0 ? q->up : dir == 1 ? q->down : dir == 2 ? q->left : q->right;
                run_menu(m, dirs[dir], 20000);
                moves++;
                if (to >= 1 && to <= d.h.count && to != d.hl) {
                    d.hl = to;
                    dvd_nav_set_button(d.n, to);
                    if (d.h.button[to - 1].auto_action)
                        left = d_press(to);
                    if (!left)
                        same_picture(m, pictures);
                }
                what = "a button that acts when lit";
            }
            if (!left) {
                what = "button";
                if (rnd(40) == 0) {
                    what = "back";
                    if (dvd_nav_resume(d.n) || (!(d.p.domain == NAV_VTSM && d.p.pgcn == dvd_nav_menu_pgc(d.n, NAV_VTSM, d.p.vtsn, 3)) &&
                                                dvd_nav_menu(d.n, 3)))
                        d_play();
                    else
                        what = "back (nothing to go back to)";
                    run_menu(m, PLAT_BTN_CIRCLE, 20000);
                    if (what[4]) {
                        if (u.seen) {
                            printf("DIFF step %d: Back leaves the menu on the UMD only\n", step);
                            return 1;
                        }
                        stayed = 1;
                        continue;
                    }
                } else {
                    left = d_press(d.hl);
                    run_menu(m, PLAT_BTN_CROSS, 20000);
                    if (!left) {
                        /* the menu stays: only registers or the highlight changed */
                        int hl = dvd_nav_sprm(d.n, 8) >> 10;
                        if (u.seen) {
                            printf("DIFF step %d: a button leaves the menu on the UMD only\n", step);
                            return 1;
                        }
                        if (hl >= 1 && hl <= d.h.count)
                            d.hl = hl;
                        else
                            dvd_nav_set_button(d.n, d.hl);
                        presses++;
                        stayed = 1;
                        continue;
                    }
                }
            }
            presses++;
        } else if (d.p.domain == NAV_VTST && !u.menu_mode && rnd(3) == 0) {
            what = "the menu key";
            dvd_nav_set_position(d.n, d.cell, 1000);
            if (dvd_nav_menu(d.n, 3) || dvd_nav_menu(d.n, 2))
                d_play();
            menu_menu_button(m);
            run_menu(m, 0, 20000);
        } else if (u.hold) {
            uint32_t ms = d.p.cells[d.cell].ms;
            int still = d.p.cells[d.cell].still, last = d.cell == d.p.ncells - 1;
            what = "the end of a still";
            if (still == 255 || (last && d.p.pgc_still == 255)) {
                /* a dead end on the DVD too: start again */
                if (verbose)
                    printf("     a still without buttons or end\n");
                menu_close(m);
                m = NULL;
                continue;
            }
            d_cell_done();
            run_menu(m, 0, ((uint64_t)ms + 1000u * (uint32_t)(still + (last ? d.p.pgc_still : 0)) + 200) * 1000);
        } else {
            int pgcn = d.p.pgcn, had = u.seen;
            what = "the end";
            if (d.have) {
                int to = d.h.button[d.hl - 1].down;
                if (to >= 1 && to <= d.h.count && !d.h.button[to - 1].auto_action) {
                    run_menu(m, PLAT_BTN_DOWN, 20000);
                    d.hl = to;
                    dvd_nav_set_button(d.n, to);
                    moves++;
                }
            }
            u.st.chapter = u.pl.titles[u.st.playlist - 1].chapter_count;
            u.st.playing = 0;
            menu_playlist_ended(m, u.st.playlist);
            run_menu(m, 0, 20000);
            (void)had;
            d.looped = 1;
            /* the DVD plays the cells one by one to where the UMD title ended */
            for (int k = 0; k < 300; k++) {
                int cell = d.cell;
                d_cell_done();
                if (d.stopped || d.p.pgcn != pgcn || d.cell != cell + 1 || (u.cell == d.cell && u.pgcn == pgcn))
                    break;
            }
        }
        if (!same(what, step) || u.errors)
            return 1;
        if (u.stopped) {
            menu_close(m);
            m = NULL;
            continue;
        }
        if (d.p.pgcn < 1024 && !been[d.p.domain & 3][d.p.vtsn][d.p.pgcn]) {
            been[d.p.domain & 3][d.p.vtsn][d.p.pgcn] = 1;
            chains++;
        }
        films += d.p.domain == NAV_VTST;
    }
    printf("%d steps the same: %d buttons, %d direction keys, %d different chains, %d titles, %d starts\n", steps, presses, moves,
           chains, films, starts);
    printf("%d pictures of lit buttons: %d differ, the worst by %.1f of 255\n", pics, pics_bad, worst);
    return pics_bad != 0;
}

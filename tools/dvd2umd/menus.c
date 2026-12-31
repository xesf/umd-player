/* The DVD as a UMD disc: which pieces of it become clips, the titles of PLAYLIST.UMD, and the
   menu file (RCO): a page of buttons for each menu picture, and a script that runs the DVD's
   own commands (dvdvm.js). docs/plan/dvd-to-umd.md, Phase 8. */
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/core/dvd_pci.h"
#include "../../src/core/dvd_spu.h"
#include "../../src/core/mpeg_ps.h"
#include "../../src/core/rco_write.h"
#include "../../src/core/umd_write.h"
#include "dvd2umd.h"
#include "jsc.h"
#include "pngw.h"

#include "dvdvm_js.h"                   /* dvdvm.js as a string, made by the Makefile */

#define MAX_PGC    1000
#define MAX_PAGES  400
#define MAX_TITLES 100                  /* the PSP refuses a PLAYLIST.UMD with more (80108732) */
#define MAX_RUNS   1000
#define MAX_HOLDS  49                   /* held pictures in one title, two chapters each */
#define MAX_RCO    524288               /* the PSP refuses a larger RESOURCE file (80108786) */
#define SHORT_MS   (10 * 60 * 1000)     /* shorter titles are searched for buttons */
/* The width of the 720 pixels of video in menu units (854 wide, centred), with the pixel shapes
   that convert.c gives the video. Measured on the PSP's XMB: it cuts what is outside. */
#define WIDE_UNITS   (720 * 40.0 / 33)
#define NARROW_UNITS (720 * 10.0 / 11)
#define HLI_SECTORS 4000

typedef struct pgc {
    int dom, vts, pgcn;                 /* dom: 1 VMGM, 2 VTSM, 3 VTST */
    int ok, clip;
    nav_pgc p;                          /* cells and commands copied */
    nav_cell *cells;
    uint8_t *cmds;
    uint8_t prog[256], index[256];
    int nprog;
    uint32_t ms;
    int *ccell;                         /* the clip's cell of each cell, -1 none */
    int *title, *chapter, *last, *page, *hold, *menu;
} pgc;

typedef struct page {
    uint32_t first;                     /* the cell it belongs to, */
    const pgc *owner;                   /* and the first chain that showed it (palette, shape) */
    dvd_hli h;
    int delay;                          /* ms after the cell's start */
    int normal;                         /* has pictures for buttons that are not selected */
} page;

typedef struct run {                    /* a UMD title: cells first..last of a clip, played through */
    int clip, first, last;              /* clip cells */
    int hold, film;
    uint32_t marks[256];                /* pictures; the first is the start */
    int nmarks;
    int spaced;                         /* the marks after the first are ours: space_chapters */
    uint32_t end;
} run;

struct disc_menus {
    pgc *pgcs;
    int npgc;
    pgc fp;
    int base[4][100], count[4][100], nvts;
    clip *clips;
    int nclips, film;
    page pages[MAX_PAGES];
    int npages;
    run runs[MAX_RUNS];
    int nruns;
    int planned;
};

/* ---- reading the DVD ---- */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* The buttons of a cell: the first highlight in its navigation packs. */
static int read_buttons(job *j, const nav_cell *c, dvd_hli *h, int *delay)
{
    uint8_t s[SECTOR];
    uint32_t start = 0, end = c->last - c->first < HLI_SECTORS ? c->last : c->first + HLI_SECTORS;
    int have_start = 0;
    for (uint32_t lba = c->first; lba <= end; lba++) {
        uint32_t pos = 0;
        ps_packet pk;
        int r;
        if (j->src.read_sectors(j->src.user, lba, 1, s) < 0)
            return 0;
        r = dvd_pci_parse(s, h);
        if (r < 0)
            continue;
        while (!have_start && pos < SECTOR && ps_next(s, SECTOR, &pos, &pk) == PS_OK)
            if (pk.stream_id == PS_STREAM_PRIVATE2 && pk.size > 0x20 && pk.data[0] == 0) {
                start = be32(pk.data + 1 + 12);     /* vobu_s_ptm */
                have_start = 1;
            }
        if (r == 1 && h->count > 0) {
            *delay = h->start > start ? (int)((h->start - start) / 90) : 0;
            return 1;
        }
    }
    return 0;
}

static void copy_pgc(pgc *g, const nav_pgc *p)
{
    int cmds = p->npre + p->npost + p->ncmd;
    g->ok = 1;
    g->p = *p;
    g->cells = malloc(sizeof(nav_cell) * (size_t)(p->play.ncells + 1));
    memcpy(g->cells, p->play.cells, sizeof(nav_cell) * (size_t)p->play.ncells);
    g->nprog = p->play.nprograms;
    memcpy(g->prog, p->play.program_cell, (size_t)g->nprog);
    memcpy(g->index, p->cell_index, 256);
    g->cmds = malloc((size_t)cmds * 8 + 1);
    if (cmds)
        memcpy(g->cmds, p->cmd, (size_t)cmds * 8);
    for (int i = 0; i < p->play.ncells; i++)
        g->ms += g->cells[i].ms;
    g->ccell = calloc((size_t)p->play.ncells + 1, 7 * sizeof(int));
    g->title = g->ccell + p->play.ncells + 1;
    g->chapter = g->title + p->play.ncells + 1;
    g->last = g->chapter + p->play.ncells + 1;
    g->page = g->last + p->play.ncells + 1;
    g->hold = g->page + p->play.ncells + 1;
    g->menu = g->hold + p->play.ncells + 1;
}

static int find_page(disc_menus *m, job *j, const pgc *g, const nav_cell *c)
{
    dvd_hli h;
    int delay;
    for (int i = 0; i < m->npages; i++)
        if (m->pages[i].first == c->first && memcmp(m->pages[i].owner->p.play.palette, g->p.play.palette, 64) == 0)
            return i;
    if (!read_buttons(j, c, &h, &delay))
        return -1;
    if (m->npages == MAX_PAGES)
        die("too many menu pages", NULL);
    m->pages[m->npages].first = c->first;
    m->pages[m->npages].owner = g;
    m->pages[m->npages].h = h;
    m->pages[m->npages].delay = delay > 250 ? delay : 0;    /* the disc's are 0.05 to 0.2 s: at once */
    return m->npages++;
}

static clip *new_clip(disc_menus *m, const pgc *g)
{
    clip *c = &m->clips[m->nclips++];
    if (m->nclips > MAX_CLIPS)
        die("too many clips", NULL);
    snprintf(c->name, sizeof(c->name), "%05d", m->nclips);
    c->wide = g->p.play.wide;
    c->pal = g->p.play.pal;
    c->height = g->p.play.height;
    memcpy(c->palette, g->p.play.palette, sizeof(c->palette));
    return c;
}

static int clip_cell(clip *c, const nav_cell *n, int hold)
{
    int i;
    for (i = 0; i < c->ncells; i++)
        if (c->cells[i].first == n->first && c->cells[i].last == n->last) {
            c->cells[i].hold |= hold;
            return i;
        }
    c->cells = realloc(c->cells, sizeof(src_cell) * (size_t)(c->ncells + 1));
    memset(&c->cells[i], 0, sizeof(src_cell));
    c->cells[i].first = n->first;
    c->cells[i].last = n->last;
    c->cells[i].ms = n->ms;
    c->cells[i].interleaved = n->interleaved;
    c->cells[i].hold = hold;
    return c->ncells++;
}

/* The language and kind of a title set's streams, from its IFO's attributes. */
static void stream_lang(job *j, int vts, int subs, int i, char lang[3])
{
    static uint8_t b[0x400];
    static int have;
    char path[40];
    iso_entry e;
    const uint8_t *a;
    lang[0] = 0;
    {
        const char *list = subs ? j->sub_langs : j->audio_langs;      /* the user's list wins */
        for (int k = 0; list && k < i && list; k++)
            list = (list = strchr(list, ',')) != NULL ? list + 1 : NULL;
        if (list && list[0] >= 'a' && list[0] <= 'z' && list[1] >= 'a' && list[1] <= 'z') {
            lang[0] = list[0];
            lang[1] = list[1];
            lang[2] = 0;
            return;
        }
    }
    if (have != vts) {
        snprintf(path, sizeof(path), "VIDEO_TS/VTS_%02d_0.IFO", vts);
        if (iso_find(&j->vol, path, &e) < 0 || iso_read(&j->vol, &e, 0, b, sizeof(b)) != (int64_t)sizeof(b))
            return;
        have = vts;
    }
    a = subs ? b + 0x256 + 6 * i : b + 0x204 + 8 * i;
    if ((a[0] & (subs ? 3 : 0x0C)) != (subs ? 1 : 0x04) || a[2] < 'a' || a[2] > 'z')
        return;
    lang[0] = (char)a[2];
    lang[1] = (char)a[3];
    lang[2] = 0;
}

/* DTS beside an AC-3 track of the same language is the same sound in another coding: both
   become the same stereo track. */
static int same_sound(job *j, const pgc *g, int i, int k)
{
    char a[3], b[3];
    int x = g->p.play.audio_id[i], y = g->p.play.audio_id[k];
    if (!(x >= 0x88 && x < 0x90) || !(y >= 0x80 && y < 0x88))
        return 0;
    stream_lang(j, g->vts, 0, i, a);
    stream_lang(j, g->vts, 0, k, b);
    return strcmp(a, b) == 0;
}

/* Adds a chain's streams to its clip: chains that play the same cells with other subtitles (as
   the episodes of Surface do) share one, which then has the streams of all. */
static void title_streams(job *j, clip *c, const pgc *g)
{
    for (int i = 0; i < 8; i++) {
        int dup = 0;
        if (g->p.play.audio_id[i] < 0)
            continue;
        for (int k = 0; k < 8; k++)
            dup |= k < c->naudio && c->audio[k].id == g->p.play.audio_id[i];
        for (int k = 0; k < 8; k++)
            dup |= k != i && g->p.play.audio_id[k] >= 0 && same_sound(j, g, i, k);
        if (dup || c->naudio == 8)
            continue;
        c->audio[c->naudio].id = g->p.play.audio_id[i];
        stream_lang(j, g->vts, 0, i, c->audio[c->naudio++].lang);
    }
    for (int forced = 0; forced < 2; forced++)
        for (int i = 0; i < 32 && c->nsub < 32; i++)
            if (g->p.play.subp_id[i] >= 0) {
                int have = 0;
                for (int k = 0; k < c->nsub; k++)
                    have |= c->sub[k].id == g->p.play.subp_id[i] && c->sub[k].forced == forced;
                if (have)
                    continue;
                c->sub[c->nsub].id = g->p.play.subp_id[i];
                c->sub[c->nsub].forced = forced;
                stream_lang(j, g->vts, 1, i, c->sub[c->nsub++].lang);
            }
}

disc_menus *menus_plan(job *j)
{
    disc_menus *m = calloc(1, sizeof(*m));
    nav_pgc p;
    uint32_t longest = 0;

    m->pgcs = calloc(MAX_PGC, sizeof(pgc));
    m->clips = calloc(MAX_CLIPS + 1, sizeof(clip));
    m->nvts = dvd_nav_vts_count(j->nav);
    m->film = -1;
    if (dvd_nav_pgc(j->nav, NAV_FP, 0, 0, &p) == 0)
        copy_pgc(&m->fp, &p);
    for (int d = 1; d <= 3; d++)
        for (int v = d == 1 ? 0 : 1; v <= (d == 1 ? 0 : m->nvts); v++) {
            m->base[d][v] = m->npgc;
            m->count[d][v] = dvd_nav_pgc_count(j->nav, (nav_domain)d, v);
            if (m->npgc + m->count[d][v] > MAX_PGC)
                die("the disc has too many program chains", NULL);
            for (int n = 1; n <= m->count[d][v]; n++) {
                pgc *g = &m->pgcs[m->npgc++];
                g->dom = d;
                g->vts = v;
                g->pgcn = n;
                g->clip = -1;
                if (dvd_nav_pgc(j->nav, (nav_domain)d, v, n, &p) == 0)
                    copy_pgc(g, &p);
                if (g->ok && g->p.random && g->nprog > 1)
                    fprintf(stderr, "note: a random program chain plays in order (domain %d, set %d, %d)\n", d, v, n);
            }
        }

    /* The cells: which hold their picture, which have buttons. */
    for (int i = 0; i < m->npgc; i++) {
        pgc *g = &m->pgcs[i];
        for (int k = 0; g->ok && k < g->p.play.ncells; k++) {
            const nav_cell *c = &g->cells[k];
            g->hold[k] = c->still > 0 || (k == g->p.play.ncells - 1 && g->p.play.pgc_still > 0);
            g->page[k] = g->dom < 3 || g->ms < SHORT_MS || c->still ? find_page(m, j, g, c) : -1;
        }
    }

    /* The film first, then the other titles, then one clip for each group of menus. */
    for (int i = 0; i < m->npgc; i++)
        if (m->pgcs[i].ok && m->pgcs[i].dom == 3 && m->pgcs[i].ms > longest) {
            longest = m->pgcs[i].ms;
            m->film = i;
        }
    if (m->film < 0)
        die("the disc has no title", NULL);
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < m->npgc; i++) {
            pgc *g = &m->pgcs[i];
            clip *c = NULL;
            if (!g->ok || g->dom != 3 || g->p.play.ncells == 0 || (i == m->film) != (pass == 0))
                continue;
            for (int o = 0; o < m->npgc && !c; o++) {    /* chains that play the same cells share a clip */
                const pgc *q = &m->pgcs[o];
                int same = q->clip >= 0 && q->dom == 3 && q->vts == g->vts && q->p.play.ncells == g->p.play.ncells &&
                           memcmp(q->p.play.palette, g->p.play.palette, sizeof(g->p.play.palette)) == 0;
                for (int k = 0; same && k < g->p.play.ncells; k++)
                    same = q->cells[k].first == g->cells[k].first && q->hold[k] == g->hold[k];
                if (same)
                    c = &m->clips[q->clip];
            }
            if (!c) {
                c = new_clip(m, g);
                c->film = i == m->film;
            }
            title_streams(j, c, g);
            g->clip = (int)(c - m->clips);
            for (int k = 0; k < g->p.play.ncells; k++)
                g->ccell[k] = clip_cell(c, &g->cells[k], g->hold[k]);
        }
    for (int d = 1; d < 3; d++)
        for (int v = 0; v <= m->nvts; v++) {
            clip *c = NULL;
            for (int n = 0; n < m->count[d][v]; n++) {
                pgc *g = &m->pgcs[m->base[d][v] + n];
                if (!g->ok || g->p.play.ncells == 0)
                    continue;
                if (!c) {
                    c = new_clip(m, g);
                    c->menu = 1;
                }
                for (int a = 0; a < 8 && c->naudio == 0; a++)
                    if (g->p.play.audio_id[a] >= 0) {
                        c->audio[0].id = g->p.play.audio_id[a];
                        strcpy(c->audio[0].lang, "en");
                        c->naudio = 1;
                    }
                g->clip = (int)(c - m->clips);
                for (int k = 0; k < g->p.play.ncells; k++)
                    g->ccell[k] = clip_cell(c, &g->cells[k], g->hold[k]);
            }
        }
    m->film = m->pgcs[m->film].clip;
    fprintf(stderr, "plan: %d program chains, %d clips, %d menu pages\n", m->npgc, m->nclips, m->npages);
    return m;
}

clip *menus_clips(disc_menus *m, int *count)
{
    *count = m->nclips;
    return m->clips;
}

int menus_film(const disc_menus *m) { return m->film; }

/* ---- UMD titles ---- */

static int has_command(const pgc *g, int k) { return g->cells[k].cmd && g->cells[k].cmd <= g->p.ncmd; }

/* The number of titles once the held pictures of each clip share titles. */
static int count_titles(const disc_menus *m)
{
    int n = 0;
    for (int c = 0; c < m->nclips; c++) {
        int holds = 0;
        for (int i = 0; i < m->nruns; i++)
            if (m->runs[i].clip == c)
                m->runs[i].hold ? holds++ : n++;
        n += (holds + MAX_HOLDS - 1) / MAX_HOLDS;
    }
    return n;
}

/* The PSP takes 100 titles, and a disc with many still menus has more runs than that. A held
   picture is played as one chapter that stops at the next, so those of a clip share a title: two
   chapters for each, its start and its end. If that is not enough, the shortest clips are played
   the same way, with a timer for their end (hold = 2). */
static void join_holds(disc_menus *m)
{
    int map[MAX_RUNS], shift[MAX_RUNS], n = 0;
    run *old;

    while (count_titles(m) > MAX_TITLES) {
        run *best = NULL;
        for (int i = 0; i < m->nruns; i++) {
            run *r = &m->runs[i];
            uint32_t len = r->end - r->marks[0];
            if (!r->hold && !r->film && r->first == r->last && r->nmarks == 1 && len > 4 &&
                (!best || len < best->end - best->marks[0]))
                best = r;
        }
        if (!best)
            die("the disc needs more than 100 UMD titles", NULL);
        best->hold = 2;
        best->marks[best->nmarks++] = best->end - 2;
    }

    old = malloc(sizeof(run) * (size_t)(m->nruns + 1));
    memcpy(old, m->runs, sizeof(run) * (size_t)m->nruns);
    for (int i = 0; i < m->nruns; i++) {
        const run *r = &old[i];
        int at = -1;
        shift[i] = 0;
        for (int k = 0; k < n && r->hold && at < 0; k++)
            if (m->runs[k].hold && m->runs[k].clip == r->clip && m->runs[k].nmarks < 2 * MAX_HOLDS)
                at = k;
        if (at < 0) {
            at = n;
            m->runs[n++] = *r;
        } else {
            run *t = &m->runs[at];
            int k = t->nmarks;
            /* the marks are in time order, also when the runs are not */
            while (k > 0 && t->marks[k - 2] > r->marks[0])
                k -= 2;
            memmove(t->marks + k + 2, t->marks + k, sizeof(uint32_t) * (size_t)(t->nmarks - k));
            memcpy(t->marks + k, r->marks, sizeof(uint32_t) * 2);
            t->nmarks += 2;
            t->end = r->end > t->end ? r->end : t->end;
        }
        map[i] = at;
    }
    for (int i = 0; i < m->nruns; i++)
        for (int k = 0; old[i].hold && k < m->runs[map[i]].nmarks; k += 2)
            if (m->runs[map[i]].marks[k] == old[i].marks[0])
                shift[i] = k;
    for (int i = 0; i < m->npgc; i++) {
        pgc *g = &m->pgcs[i];
        for (int k = 0; g->ok && g->clip >= 0 && k < g->p.play.ncells; k++) {
            int r = g->title[k] - 1;
            g->title[k] = map[r] + 1;
            g->chapter[k] += shift[r];
            if (old[r].hold == 2)
                g->hold[k] = 2;
        }
    }
    m->nruns = n;
    free(old);
}

/* A long title that is one chapter on the DVD, as the episodes of Surface are, gets one every
   five minutes, so the chapter keys have somewhere to go. The script knows the cells by the DVD's
   own chapters; for a number without a cell it stays in the cell that plays. */
#define CHAPTER_SECONDS 300
static void space_chapters(disc_menus *m)
{
    for (int i = 0; i < m->nruns; i++) {
        run *r = &m->runs[i];
        const clip *c = &m->clips[r->clip];
        double seconds = clip_seconds(c, r->end - r->marks[0]);
        uint32_t step = (uint32_t)((r->end - r->marks[0]) * (CHAPTER_SECONDS / seconds));
        if (c->menu || r->hold || r->nmarks != 1 || seconds * 1000 < SHORT_MS)
            continue;
        r->spaced = 1;
        while (r->nmarks < 99 && r->marks[r->nmarks - 1] + step + step / 2 <= r->end) {
            r->marks[r->nmarks] = r->marks[r->nmarks - 1] + step;
            r->nmarks++;
        }
    }
}

/* Cuts every chain into runs of cells that play through, each a UMD title: a run ends at a cell
   with a command, and a cell that holds its picture is one of its own. Needs the clips' picture
   counts, so it runs after the extraction. */
static void plan_runs(disc_menus *m)
{
    if (m->planned)
        return;
    m->planned = 1;
    for (int pass = 0; pass < 2; pass++)       /* the film's titles first */
        for (int i = 0; i < m->npgc; i++) {
            pgc *g = &m->pgcs[i];
            int n = g->ok ? g->p.play.ncells : 0;
            if (g->clip < 0 || (g->clip == m->film) != (pass == 0))
                continue;
            for (int a = 0, b; a < n; a = b + 1) {
                const clip *c = &m->clips[g->clip];
                run r;
                int cells = 0, found = -1;
                for (b = a; b + 1 < n && !g->hold[b] && !has_command(g, b) && !g->hold[b + 1] &&
                            g->ccell[b + 1] == g->ccell[b] + 1; b++)
                    ;
                memset(&r, 0, sizeof(r));
                r.clip = g->clip;
                r.first = g->ccell[a];
                r.last = g->ccell[b];
                r.hold = g->hold[a];
                r.film = g->clip == m->film && g->ms >= SHORT_MS && b > a;
                /* Chapters: a menu's at each cell, a title's at each program, unless its cells
                   have buttons. */
                for (int k = a; k <= b; k++)
                    cells |= g->dom < 3 || g->page[k] >= 0 || g->hold[k];
                for (int k = a; k <= b; k++) {
                    int mark = k == a || cells;
                    for (int q = 0; q < g->nprog && !mark; q++)
                        mark = g->prog[q] == k;
                    if (mark && r.nmarks < 255)
                        r.marks[r.nmarks++] = c->cells[g->ccell[k]].frame;
                    g->chapter[k] = r.nmarks;
                    g->last[k] = b;
                    g->menu[k] = cells;
                }
                if (g->dom < 3) {
                    /* A menu video with buttons plays as one; clips between menus as clips, which
                       the player can skip. */
                    int pages = 0;
                    for (int k = a; k <= b; k++)
                        pages |= g->page[k] >= 0;
                    for (int k = a; k <= b; k++)
                        g->menu[k] = pages;
                }
                r.end = c->cells[r.last].frame + c->cells[r.last].frames;
                if (r.hold)
                    r.marks[r.nmarks++] = r.end;
                if (c->cells[r.last].hold && r.hold)
                    r.end += 12;
                for (int k = 0; k < m->nruns && found < 0; k++)
                    if (m->runs[k].clip == r.clip && m->runs[k].first == r.first && m->runs[k].last == r.last &&
                        m->runs[k].hold == r.hold && m->runs[k].nmarks == r.nmarks)
                        found = k;
                if (found < 0) {
                    if (m->nruns == MAX_RUNS)
                        die("the disc's menus have too many parts", NULL);
                    found = m->nruns;
                    m->runs[m->nruns++] = r;
                }
                for (int k = a; k <= b; k++)
                    g->title[k] = found + 1;
            }
        }
    join_holds(m);
    space_chapters(m);
}

int menus_marks(disc_menus *m, int clip_index, uint32_t *marks, int max)
{
    int n = 0;
    plan_runs(m);
    for (int i = 0; i < m->nruns; i++)
        for (int k = 0; m->runs[i].clip == clip_index && k < m->runs[i].nmarks; k++) {
            uint32_t f = m->runs[i].marks[k];
            int at = 0;
            while (at < n && marks[at] < f)
                at++;
            if ((at < n && marks[at] == f) || n == max)
                continue;
            memmove(marks + at + 1, marks + at, sizeof(uint32_t) * (size_t)(n - at));
            marks[at] = f;
            n++;
        }
    return n;
}

uint8_t *menus_playlist(disc_menus *m, uint32_t *size)
{
    umd_pl_title *t = calloc((size_t)m->nruns, sizeof(*t));
    umd_pl_item *it = calloc((size_t)m->nruns, sizeof(*it));
    umd_pl_mark *mk = calloc((size_t)m->nruns * 256, sizeof(*mk));
    char (*names)[16] = calloc((size_t)m->nruns, 16);
    uint8_t *b;
    int feature = 0;

    for (int i = 0; i < m->nruns; i++) {
        const run *r = &m->runs[i];
        const clip *c = &m->clips[r->clip];
        uint32_t end = r->end < c->frames ? r->end : c->frames;
        if (r->film && !feature++)
            strcpy(names[i], "Feature");
        else
            snprintf(names[i], 16, c->menu ? "Menu %d" : "Title %d", i + 1);
        memcpy(it[i].clip, c->name, sizeof(it[i].clip));
        it[i].start_pts = (uint32_t)frame_pts(c, r->marks[0]);
        it[i].end_pts = (uint32_t)frame_pts(c, end);
        t[i].name = names[i];
        t[i].flags = c->menu ? UMD_TITLE_NO_SKIP : 0;
        t[i].items = &it[i];
        t[i].item_count = 1;
        t[i].marks = &mk[i * 256];
        for (int k = 0; k < r->nmarks; k++) {
            umd_pl_mark *q = &mk[i * 256 + t[i].mark_count];
            if (k && r->marks[k] >= end)
                break;
            q->type = UMD_MARK_CHAPTER;
            q->pts = (uint32_t)frame_pts(c, r->marks[k]);
            if (k && r->spaced) {
                /* on a seek point, also with video that was encoded without these chapters */
                umdv_clip ci;
                umdv_ep ep;
                if (umdv_clip_parse(c->clp, c->clp_size, &ci) == 0) {
                    umdv_clip_ep(&ci, umdv_clip_find(&ci, q->pts), &ep);
                    q->pts = ep.pts;
                }
            }
            if (k)
                snprintf(q->name, sizeof(q->name), "Mark%u", r->marks[k]);
            t[i].mark_count++;
        }
    }
    b = umd_write_playlist("UMDV-TEST", t, m->nruns, size);
    free(t);
    free(it);
    free(mk);
    free(names);
    return b;
}

/* ---- menu pictures ---- */

typedef struct menu_file {
    rco r;
    int image_cap, object_cap;
    char *names;                        /* room for the generated names */
    size_t names_len;
    int colours;                        /* in a picture, at most */
} menu_file;

static char *mf_name(menu_file *f, const char *fmt, ...)
{
    char *s = f->names + f->names_len;
    va_list ap;
    va_start(ap, fmt);
    f->names_len += (size_t)vsnprintf(s, 32, fmt, ap) + 1;
    va_end(ap);
    return s;
}

static int add_image(menu_file *f, uint8_t *png, uint32_t size)
{
    rco_image *im;
    for (int i = 0; i < f->r.image_count; i++)      /* the same picture once */
        if (f->r.images[i].size == size && memcmp(f->r.images[i].data, png, size) == 0) {
            free(png);
            return i;
        }
    if (f->r.image_count == f->image_cap) {
        f->image_cap = f->image_cap ? f->image_cap * 2 : 64;
        f->r.images = realloc(f->r.images, sizeof(rco_image) * (size_t)f->image_cap);
    }
    im = &f->r.images[f->r.image_count];
    im->name = mf_name(f, "i%d", f->r.image_count);
    im->data = png;
    im->size = size;
    return f->r.image_count++;
}

static rco_object *add_object(menu_file *f, int kind, int parent, char *name)
{
    rco_object *o;
    if (f->r.object_count == f->object_cap) {
        f->object_cap = f->object_cap ? f->object_cap * 2 : 256;
        f->r.objects = realloc(f->r.objects, sizeof(rco_object) * (size_t)f->object_cap);
    }
    o = &f->r.objects[f->r.object_count++];
    memset(o, 0, sizeof(*o));
    o->kind = kind;
    o->parent = parent;
    o->name = name;
    o->image = o->init.object = o->init.anim = -1;
    for (int k = 0; k < RCO_BTN_ACTIONS; k++)
        o->action[k].object = o->action[k].anim = -1;
    for (int k = 0; k < 3; k++)
        o->scale[k] = 1;
    for (int k = 0; k < 4; k++)
        o->color[k] = 1;
    return o;
}

/* The subpicture of a menu cell: the first whole unit of its stream. */
static int read_spu(job *j, const pgc *g, uint32_t first, dvd_spu *out)
{
    static uint8_t unit[65536];
    uint8_t s[SECTOR];
    uint32_t len = 0, size = 0, last = first;
    int id = -1;
    for (int i = 0; i < 32 && id < 0; i++)
        id = g->p.play.subp_id[i];
    if (id < 0)
        id = 0x20;
    for (int k = 0; k < g->p.play.ncells; k++)
        if (g->cells[k].first == first)
            last = g->cells[k].last;
    for (uint32_t lba = first; lba <= last && lba < first + HLI_SECTORS; lba++) {
        uint32_t pos = 0;
        ps_packet pk;
        if (j->src.read_sectors(j->src.user, lba, 1, s) < 0)
            return -1;
        while (pos < SECTOR && ps_next(s, SECTOR, &pos, &pk) == PS_OK) {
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
            if (len >= size) {
                if (dvd_spu_decode_menu(unit, size, g->p.play.palette, out) == 0)
                    return 0;
                size = 0;
            }
        }
    }
    return -1;
}

/* A plane with the part of the subpicture inside x0..x1, y0..y1 (video coordinates, inclusive;
   outside it when keep is 0 for a rectangle of the list), cut to its visible pixels. In menu units, 854x480 for the
   whole screen. Returns 0 when nothing of it is visible. */
static int add_picture(menu_file *f, const pgc *g, const dvd_spu *sp, int x0, int y0, int x1, int y1, int parent,
                       char *name, float alpha)
{
    int bx0 = 1 << 20, by0 = 1 << 20, bx1 = -1, by1 = -1;
    double all = g->p.play.wide ? WIDE_UNITS : NARROW_UNITS, kx = all / g->p.play.width, ky = 480.0 / g->p.play.height;
    double left = 427 - all / 2;
    for (int y = 0; y < sp->h; y++)
        for (int x = 0; x < sp->w; x++) {
            int vx = sp->x + x, vy = sp->y + y;
            if (vx < x0 || vx > x1 || vy < y0 || vy > y1 || !sp->rgba[((size_t)y * (size_t)sp->w + (size_t)x) * 4 + 3])
                continue;
            bx0 = x < bx0 ? x : bx0;
            bx1 = x > bx1 ? x : bx1;
            by0 = y < by0 ? y : by0;
            by1 = y > by1 ? y : by1;
        }
    if (bx1 < 0)
        return 0;
    {
        int w = bx1 - bx0 + 1, h = by1 - by0 + 1;
        double ux0 = left + (sp->x + bx0) * kx, ux1 = left + (sp->x + bx1 + 1) * kx;
        double uy0 = (sp->y + by0) * ky, uy1 = (sp->y + by1 + 1) * ky;
        double scale = ux1 - ux0 > 508 ? 0.5 : 1;      /* the PSP's pictures are at most 512 wide */
        int gx0 = (int)floor(ux0 * scale), gx1 = (int)ceil(ux1 * scale), gy0 = (int)floor(uy0 * scale),
            gy1 = (int)ceil(uy1 * scale);
        uint8_t *cut = malloc((size_t)w * (size_t)h * 4), *big, *png;
        uint32_t size;
        rco_object *o;
        for (int y = 0; y < h; y++)
            memcpy(cut + (size_t)y * (size_t)w * 4, sp->rgba + ((size_t)(by0 + y) * (size_t)sp->w + (size_t)bx0) * 4, (size_t)w * 4);
        big = pngw_scale(cut, w, h, ux0 * scale - gx0, uy0 * scale - gy0, ux1 * scale - gx0, uy1 * scale - gy0, gx1 - gx0,
                         gy1 - gy0);
        png = pngw_few(big, gx1 - gx0, gy1 - gy0, f->colours, &size);
        free(cut);
        free(big);
        o = add_object(f, RCO_PLANE, parent, name);
        o->image = add_image(f, png, size);
        o->pos[0] = (float)((gx0 + gx1) / 2.0 / scale - 427);
        o->pos[1] = (float)(240 - (gy0 + gy1) / 2.0 / scale);
        o->size[0] = (float)((gx1 - gx0) / scale);
        o->size[1] = (float)((gy1 - gy0) / scale);
        o->color[3] = alpha;
    }
    return 1;
}

static void empty_plane(menu_file *f, int parent, char *name, int clear)
{
    rco_object *o = add_object(f, RCO_PLANE, parent, name);
    o->image = clear;
    o->size[0] = o->size[1] = 4;
    o->color[3] = 0;
}

/* A page: a plane for each button's selected look (hidden), the buttons themselves (clear, for
   the focus and for touch), then the looks of buttons that are not selected, if the menu draws
   any, and the rest of the subpicture. dvdvm.js finds them by this order. */
static void add_page(job *j, menu_file *f, page *pg, int n, int clear)
{
    static const char *const moves[4] = {"script:/main/mup", "script:/main/mdn", "script:/main/mlf", "script:/main/mrt"};
    static const int slots[4] = {RCO_BTN_UP, RCO_BTN_DOWN, RCO_BTN_LEFT, RCO_BTN_RIGHT};
    const pgc *g = pg->owner;
    dvd_spu sp;
    int have = read_spu(j, g, pg->first, &sp) == 0, count = pg->h.count, me = f->r.object_count;
    rco_object *o = add_object(f, RCO_PAGE, -1, mf_name(f, "p%d", n));
    double all = g->p.play.wide ? WIDE_UNITS : NARROW_UNITS, kx = all / g->p.play.width, ky = 480.0 / g->p.play.height;
    double left = 427 - all / 2;

    o->action[RCO_PAGE_CANCEL].event = "script:/main/bk";
    for (int b = 0; b < count; b++) {
        const dvd_button *bt = &pg->h.button[b];
        char *name = mf_name(f, "p%dh%d", n, b + 1);
        int k = bt->scheme - 1, ok = 0;
        if (have && k >= 0 && k < 3) {
            dvd_spu_highlight(&sp, g->p.play.palette, bt->x0, bt->y0, bt->x1, bt->y1, pg->h.sel_color[k], pg->h.sel_alpha[k]);
            ok = add_picture(f, g, &sp, bt->x0, bt->y0, bt->x1, bt->y1, me, name, 0);
        }
        if (!ok)
            empty_plane(f, me, name, clear);
    }
    for (int b = 0; b < count; b++) {
        const dvd_button *bt = &pg->h.button[b];
        o = add_object(f, RCO_BUTTON, me, mf_name(f, "p%db%d", n, b + 1));
        o->image = clear;
        o->size[0] = (float)((bt->x1 - bt->x0 + 1) * kx);
        o->size[1] = (float)((bt->y1 - bt->y0 + 1) * ky);
        o->pos[0] = (float)(left + (bt->x0 + bt->x1 + 1) / 2.0 * kx - 427);
        o->pos[1] = (float)(240 - (bt->y0 + bt->y1 + 1) / 2.0 * ky);
        o->action[RCO_BTN_PUSH].event = mf_name(f, "script:/main/b%d", b + 1);
        o->action[RCO_BTN_FOCUS_IN].event = mf_name(f, "script:/main/f%d", b + 1);
        for (int k = 0; k < 4; k++)
            o->action[slots[k]].event = moves[k];
    }
    if (!have)
        return;
    /* The subpicture in its own colours: most menus keep it clear and show only the selection. */
    dvd_spu_highlight(&sp, g->p.play.palette, 0, 0, -1, -1, pg->h.sel_color[0], pg->h.sel_alpha[0]);
    for (int i = 0; i < sp.w * sp.h && !pg->normal; i++)
        pg->normal = sp.rgba[i * 4 + 3] != 0;
    if (pg->normal) {
        for (int b = 0; b < count; b++) {
            const dvd_button *bt = &pg->h.button[b];
            char *name = mf_name(f, "p%dn%d", n, b + 1);
            if (!add_picture(f, g, &sp, bt->x0, bt->y0, bt->x1, bt->y1, me, name, 1))
                empty_plane(f, me, name, clear);
        }
        for (int b = 0; b < count; b++) {
            const dvd_button *bt = &pg->h.button[b];
            for (int y = 0; y < sp.h; y++)
                for (int x = 0; x < sp.w; x++)
                    if (sp.x + x >= bt->x0 && sp.x + x <= bt->x1 && sp.y + y >= bt->y0 && sp.y + y <= bt->y1)
                        sp.rgba[((size_t)y * (size_t)sp.w + (size_t)x) * 4 + 3] = 0;
        }
        add_picture(f, g, &sp, 0, 0, 4096, 4096, me, mf_name(f, "p%dr", n), 1);
    }
    free(sp.rgba);
    free(sp.index);
}

/* ---- the script ---- */

typedef struct text {
    char *s;
    size_t len, cap;
} text;

static void put(text *t, const char *fmt, ...)
{
    va_list ap;
    int n;
    for (;;) {
        va_start(ap, fmt);
        n = vsnprintf(t->s ? t->s + t->len : NULL, t->s ? t->cap - t->len : 0, fmt, ap);
        va_end(ap);
        if (t->s && t->len + (size_t)n < t->cap)
            break;
        t->cap = (t->cap ? t->cap * 2 : 65536) + (size_t)n;
        t->s = realloc(t->s, t->cap);
    }
    t->len += (size_t)n;
}

static const char *reg(int r, char *buf)
{
    snprintf(buf, 16, r < 16 ? "g[%d]" : "s[%d]", r < 16 ? r : r - 0x80);
    return buf;
}

static const char *operand(int imm, int v, char *buf)
{
    if (!imm)
        return reg(v, buf);
    snprintf(buf, 16, "%d", v);
    return buf;
}

static void put_cond(text *t, const nav_ins *I)
{
    static const char *const ops[8] = {"", "&", "==", "!=", ">=", ">", "<=", "<"};
    char a[16], b[16];
    if (!I->cmp)
        return;
    if (I->cmp == 1)
        put(t, "if ((%s & %s) != 0) ", reg(I->c1, a), operand(I->c2imm, I->c2, b));
    else
        put(t, "if (%s %s %s) ", reg(I->c1, a), ops[I->cmp], operand(I->c2imm, I->c2, b));
}

static void put_set(text *t, const nav_ins *I)
{
    static const char *const fn[9] = {"", "", "", "ad", "su", "mu", "dv", "md", ""};
    char v[16];
    int d = I->dst;
    operand(I->srcimm, I->src, v);
    switch (I->setop) {
    case 1: put(t, "g[%d] = %s; ", d, v); break;
    case 2: put(t, "l1 = %s; g[%d] = g[%d]; g[%d] = l1; ", v, I->src, d, d); break;
    case 3: case 4: case 5: case 6: case 7: put(t, "g[%d] = %s(g[%d], %s); ", d, fn[I->setop], d, v); break;
    case 8: put(t, "g[%d] = rd(%s); ", d, v); break;
    case 9: put(t, "g[%d] = g[%d] & %s; ", d, d, v); break;
    case 10: put(t, "g[%d] = g[%d] | %s; ", d, d, v); break;
    case 11: put(t, "g[%d] = g[%d] ^ %s; ", d, d, v); break;
    default: break;
    }
}

static void put_sys(text *t, const nav_ins *I)
{
    char v[16];
    switch (I->sys) {
    case 1:
        for (int i = 0; i < 3; i++)
            if (I->flag[i])
                put(t, "s[%d] = %s; ", 1 + i, operand(I->sysimm, I->val[i], v));
        break;
    case 2: put(t, "s[9] = %s; s[10] = %d; ", operand(I->sysimm, I->val[0], v), I->val[1]); break;
    case 3: put(t, "g[%d] = %s; cn[%d] = %d; ", I->val[1], operand(I->sysimm, I->val[0], v), I->val[1], I->flag[0]); break;
    case 4: put(t, "s[11] = %s; ", operand(I->sysimm, I->val[0], v)); break;
    case 6: put(t, "s[8] = %s; ", operand(I->sysimm, I->val[0], v)); break;
    default: break;
    }
}

/* count: commands in the list, for Goto. loop: the list has one, so pc walks it. */
static void put_link(text *t, const nav_link *l, int count, int loop)
{
    if (l->op == NAV_L_BREAK) {
        put(t, "return 0; ");
    } else if (l->op == NAV_L_GOTO || l->op == NAV_L_SETTMPPML) {
        if (l->op == NAV_L_SETTMPPML)
            put(t, "s[13] = %d; ", l->a2);
        if (!loop || l->a1 < 1 || l->a1 > count)
            put(t, "return 0; ");
        else
            put(t, "p = %d; ", l->a1);
    } else if (l->op != NAV_L_NONE) {
        put(t, "return L(%d, %d, %d, %d, %d, %d); ", l->op, l->a1, l->a2, l->a3, l->a4, l->hl_bn);
    } else if (l->hl_bn) {
        put(t, "s[8] = %d; ", l->hl_bn << 10);
    }
}

static void put_command(text *t, const uint8_t *cmd, int count, int loop)
{
    nav_ins I;
    dvd_nav_decode(cmd, &I);
    if (I.bad)
        return;
    switch (I.group) {
    case 0:
    case 1:
        put_cond(t, &I);
        put(t, "{ ");
        put_link(t, &I.link, count, loop);
        put(t, "} ");
        break;
    case 2:
    case 3:
    case 5:
        put_cond(t, &I);
        put(t, "{ ");
        if (I.group == 2)
            put_sys(t, &I);
        else
            put_set(t, &I);
        put_link(t, &I.link, count, loop);
        put(t, "} ");
        break;
    case 4:
        put_set(t, &I);
        put_cond(t, &I);
        put(t, "{ ");
        put_link(t, &I.link, count, loop);
        put(t, "} ");
        break;
    case 6:
        put_cond(t, &I);
        put(t, "{ ");
        put_set(t, &I);
        put(t, "} ");
        put_link(t, &I.link, count, loop);
        break;
    default:
        break;
    }
}

static int has_goto(const uint8_t *cmds, int n)
{
    nav_ins I;
    for (int i = 0; i < n; i++) {
        dvd_nav_decode(cmds + 8 * i, &I);
        if (!I.bad && (I.link.op == NAV_L_GOTO || I.link.op == NAV_L_SETTMPPML))
            return n > 1;
    }
    return 0;
}

/* A list run in order: a function that returns 1 when a link is to be followed. */
static void put_list(text *t, const char *name, const uint8_t *cmds, int n)
{
    int loop = has_goto(cmds, n);
    put(t, "function %s() {%s\n", name, loop ? " var p = 1, k = 0;" : "");
    if (loop)
        put(t, "while (p <= %d) { k++; if (k > 10000) return 0;\n", n);
    for (int i = 0; i < n; i++) {
        if (loop)
            put(t, "%sif (p == %d) { p = %d; ", i ? "else " : "", i + 1, i + 2);
        put_command(t, cmds + 8 * i, n, loop);
        put(t, loop ? "}\n" : "\n");
    }
    put(t, loop ? "}\nreturn 0; }\n" : "return 0; }\n");
}

/* Commands picked by number: a chain's cell commands, or a page's buttons. */
static void put_choice(text *t, const char *name, const uint8_t *cmds, int n, int stride)
{
    put(t, "function %s(b) {\n", name);
    for (int i = 0; i < n; i++) {
        put(t, "if (b == %d) { ", i + 1);
        put_command(t, cmds + stride * i, 1, 0);
        put(t, "return 0; }\n");
    }
    put(t, "return 0; }\n");
}

static void put_pgc(text *t, disc_menus *m, pgc *g, const char *id)
{
    char pre[24] = "0", post[24] = "0", cell[24] = "0";
    const uint8_t *cmd = g->cmds;
    const clip *c = g->clip >= 0 ? &m->clips[g->clip] : NULL;

    if (g->p.npre) {
        snprintf(pre, sizeof(pre), "%sa", id);
        put_list(t, pre, cmd, g->p.npre);
    }
    if (g->p.npost) {
        snprintf(post, sizeof(post), "%sb", id);
        put_list(t, post, cmd + 8 * g->p.npre, g->p.npost);
    }
    if (g->p.ncmd) {
        snprintf(cell, sizeof(cell), "%sc", id);
        put_choice(t, cell, cmd + 8 * (g->p.npre + g->p.npost), g->p.ncmd, 8);
    }
    /* A function, so that only the chain in use is in memory: a PSP's scripts have 512 KB in all. */
    put(t, "function %s() { return [%d, %d, %d, %d, %d, %d, [", id, g->p.next, g->p.prev, g->p.goup, g->p.play.pgc_still, g->p.vts_ttn,
        g->p.pgc_cells);
    for (int i = 0; i < g->nprog; i++)
        put(t, "%s%d", i ? ", " : "", g->prog[i]);
    put(t, "], [0");
    for (int i = 1; i <= g->p.pgc_cells; i++)
        put(t, ", %d", g->index[i]);
    put(t, "], [");
    for (int k = 0; k < g->p.play.ncells; k++) {
        const nav_cell *n = &g->cells[k];
        int still = n->still, ms = 0, last = k == g->p.play.ncells - 1, ps = last ? g->p.play.pgc_still : 0;
        if (g->hold[k] && still != 255 && ps != 255)
            ms = (int)n->ms + 1000 * (still + ps);
        if (g->hold[k] == 2)
            ms = (int)(clip_seconds(c, c->cells[g->ccell[k]].frames) * 1000);
        put(t, "%s%d, %d, %d, %d, %d, %d, %d, %d", k ? ", " : "", g->title[k], g->chapter[k], still, has_command(g, k) ? n->cmd : 0,
            g->page[k], g->last[k], ms, (g->hold[k] ? 1 : 0) | (g->menu[k] ? 2 : 0));
    }
    put(t, "], %s, %s, %s, [", pre, post, cell);
    if (g->dom == 3 && c) {
        int n = 8, sn = 32;
        while (n > 0 && g->p.play.audio_id[n - 1] < 0)
            n--;
        while (sn > 0 && g->p.play.subp_id[sn - 1] < 0)
            sn--;
        for (int i = 0; i < n; i++) {
            int tr = -1, id0 = g->p.play.audio_id[i];
            for (int k = 0; k < c->naudio; k++)
                if (c->audio[k].id == id0)
                    tr = k;
            if (id0 >= 0 && tr < 0)      /* a DTS track left out for its AC-3 twin: the first track */
                tr = 0;
            put(t, "%s%d", i ? ", " : "", tr);
        }
        put(t, "], [");
        for (int i = 0; i < sn; i++) {
            int tr[2] = {-1, -1};
            for (int k = 0; k < c->nsub; k++)
                if (c->sub[k].id == g->p.play.subp_id[i])
                    tr[c->sub[k].forced] = k;
            put(t, "%s%d, %d", i ? ", " : "", tr[0], tr[1]);
        }
    } else {
        put(t, "], [");
    }
    put(t, "], %d]; }\n", g->dom == 3 && g->ms >= SHORT_MS);
}

static void put_table(text *t, const char *name, const int *v, int n)
{
    put(t, "var %s = [", name);
    for (int i = 0; i < n; i++)
        put(t, "%s%d", i ? ", " : "", v[i]);
    put(t, "];\n");
}

static char *write_script(job *j, disc_menus *m)
{
    text t = {0};
    int longest = 0, tick = 0, vts, tt, pgcn, pgn;
    uint32_t best = 0;
    char id[24];

    put(&t, "var NV = %d, LG = %d;\n", m->nvts, 'e' << 8 | 'n');
    if (m->fp.ok)
        put_pgc(&t, m, &m->fp, "FP");
    else
        put(&t, "var FP = 0;\n");
    for (int i = 0; i < m->npgc; i++) {
        pgc *g = &m->pgcs[i];
        if (!g->ok)
            continue;
        snprintf(id, sizeof(id), "P%d", i);
        put_pgc(&t, m, g, id);
        for (int k = 0; k < g->p.npre + g->p.npost + g->p.ncmd; k++) {
            nav_ins I;
            dvd_nav_decode(g->cmds + 8 * k, &I);
            tick |= !I.bad && I.group == 2 && (I.sys == 2 || (I.sys == 3 && I.flag[0]));
        }
    }
    put(&t, "var PG = [");
    for (int i = 0; i < m->npgc; i++)
        put(&t, m->pgcs[i].ok ? "%sP%d" : "%s0", i ? ", " : "", i);
    put(&t, "];\n");
    /* index 0 of BM and CM is the disc's own menu */
    m->base[2][0] = m->base[1][0];
    m->count[2][0] = m->count[1][0];
    put_table(&t, "BM", m->base[2], m->nvts + 1);
    put_table(&t, "CM", m->count[2], m->nvts + 1);
    put_table(&t, "BT", m->base[3], m->nvts + 1);
    put_table(&t, "CT", m->count[3], m->nvts + 1);
    put(&t, "var ME = [");
    for (int v = 0; v <= m->nvts; v++) {
        put(&t, "%s[0, 0", v ? ", " : "");
        for (int k = 2; k < 8; k++)
            put(&t, ", %d", dvd_nav_menu_pgc(j->nav, v ? NAV_VTSM : NAV_VMGM, v, k));
        put(&t, "]");
    }
    put(&t, "];\nvar TT = [");
    for (int i = 1; dvd_nav_title(j->nav, i, &vts, &tt) == 0; i++) {
        put(&t, "%s%d, %d", i > 1 ? ", " : "", vts, tt);
        if (dvd_nav_chapter(j->nav, vts, tt, 1, &pgcn, &pgn) == 0 && pgcn >= 1 && pgcn <= m->count[3][vts]) {
            const pgc *g = &m->pgcs[m->base[3][vts] + pgcn - 1];
            if (g->ok && g->ms > best) {
                best = g->ms;
                longest = i;
            }
        }
    }
    put(&t, "];\nvar LT = %d, TK = %d;\nvar PT = [0", longest, tick);
    for (int v = 1; v <= m->nvts; v++) {
        put(&t, ", [");
        for (int k = 1; dvd_nav_chapter(j->nav, v, k, 1, &pgcn, &pgn) == 0; k++) {
            put(&t, "%s[", k > 1 ? ", " : "");
            for (int c = 1; dvd_nav_chapter(j->nav, v, k, c, &pgcn, &pgn) == 0; c++)
                put(&t, "%s%d, %d", c > 1 ? ", " : "", pgcn, pgn);
            put(&t, "]");
        }
        put(&t, "]");
    }
    put(&t, "];\n");

    for (int i = 0; i < m->npages; i++) {
        const page *p = &m->pages[i];
        snprintf(id, sizeof(id), "q%d", i);
        put_choice(&t, id, p->h.button[0].cmd, p->h.count, (int)sizeof(dvd_button));
    }
    put(&t, "var PI = [");
    for (int i = 0; i < m->npages; i++) {
        const page *p = &m->pages[i];
        put(&t, "%s[%d, %d, %d, q%d, %d, [", i ? ", " : "", p->h.count, p->h.force_select, p->delay, i, p->normal);
        for (int b = 0; b < p->h.count; b++) {
            const dvd_button *q = &p->h.button[b];
            put(&t, "%s%d", b ? ", " : "", q->up | q->down << 6 | q->left << 12 | q->right << 18 | (q->auto_action ? 1 : 0) << 24);
        }
        put(&t, "]]");
    }
    put(&t, "];\nfunction page(i) {\nvar t = resource.pagetable;\n");
    for (int i = 0; i < m->npages; i++)
        put(&t, "if (i == %d) return t.p%d;\n", i, i);
    put(&t, "return 0; }\n");
    for (int b = 1; b <= DVD_MAX_BUTTONS; b++)
        put(&t, "function b%d() { press(%d); }\nfunction f%d() { fo(%d); }\n", b, b, b, b);
    put(&t, "function mup() { mv(0); }\nfunction mdn() { mv(1); }\nfunction mlf() { mv(2); }\nfunction mrt() { mv(3); }\n"
            "function bk() { menuKey(); }\n");
    put(&t, "%s", dvdvm_js);
    return t.s;
}

static uint8_t *build_rco(job *j, disc_menus *m, int colours, uint32_t *size)
{
    menu_file f;
    uint8_t blank[4] = {0}, *png, *code, *out;
    uint32_t png_size, code_size;
    char err[200], path[1200], *js;
    FILE *fp;
    int clear;

    plan_runs(m);
    memset(&f, 0, sizeof(f));
    f.colours = colours;
    f.names = malloc(1 << 22);
    /* one clear pixel: the player stretches it over any button, which a larger picture it may not */
    png = pngw_16(blank, 1, 1, &png_size);
    clear = add_image(&f, png, png_size);
    for (int i = 0; i < m->npages; i++)
        add_page(j, &f, &m->pages[i], i, clear);
    add_object(&f, RCO_PAGE, -1, mf_name(&f, "cover"))->action[RCO_PAGE_CANCEL].event = "script:/main/bk";
    empty_plane(&f, f.r.object_count - 1, mf_name(&f, "coverp"), clear);
    js = write_script(j, m);
    snprintf(path, sizeof(path), "%s/menu.js", j->work);     /* for a look at what the disc does */
    if ((fp = fopen(path, "w")) != NULL) {
        fputs(js, fp);
        fclose(fp);
    }
    if ((code = jsc_compile(js, &code_size, err, sizeof(err))) == NULL)
        die("the menu script does not compile:", err);
    f.r.script = code;
    f.r.script_size = code_size;
    out = rco_write(&f.r, "main", size);
    if (!out)
        die("cannot write the menu file", NULL);
    if (*size > MAX_RCO) {               /* a file that fits stays plain, for umdplayer 1.3.0 */
        size_t zsize;
        uint8_t *z = pngw_zlib(out + 0xA4, rco_tables(out, *size), &zsize), *packed = z ? rco_pack(out, z, (uint32_t)zsize, size) : NULL;
        if (!packed)
            die("cannot write the menu file", NULL);
        free(z);
        free(out);
        out = packed;
    }
    fprintf(stderr, "menus: %d pages, %d pictures, %d widgets, script %u KB, file %u KB; %d UMD titles\n", m->npages,
            f.r.image_count, f.r.object_count, code_size / 1024, *size / 1024, m->nruns);
    for (int i = 0; i < f.r.image_count; i++)
        free((void *)(uintptr_t)f.r.images[i].data);
    free(f.r.images);
    free(f.r.objects);
    free(f.names);
    free(js);
    free(code);
    return out;
}

uint8_t *menus_rco(job *j, disc_menus *m, uint32_t *size)
{
    static const int colours[] = {16, 12, 10, 8, 7, 6, 5, 4, 3};
    uint8_t *out = NULL;
    for (int i = 0; i < 9; i++) {
        free(out);
        out = build_rco(j, m, colours[i], size);
        if (*size <= MAX_RCO)
            return out;
    }
    die("the menus need a file over 512 KB, which a PSP refuses", NULL);
    return NULL;
}

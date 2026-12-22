/* The DVD's menus as a graph: see menugraph.h.

   The crawl keeps a queue of nodes. A node is made the first time the machine reaches its
   place (domain, VTS, PGC, cell) with its registers, and a copy of the machine is kept with
   it. Expanding a node restores that copy and runs each way out of it (every button, the end,
   the menu key) up to the next node. Then nodes that show the same thing and whose edges lead
   to the same nodes are merged (as in the minimisation of a finite automaton): registers that
   only remember the way in make copies of a menu that behave alike. */

#include <stdlib.h>
#include <string.h>
#include "menugraph.h"

typedef struct pending {
    dvd_nav_snap *snap;
    nav_play p;
    int cell;
} pending;

typedef struct crawl {
    const umd_source *src;
    dvd_nav *n;
    mg_node *node;
    pending *pend;
    int count, full;
    int rsm_seen;                      /* a command ran RSM since the flag was cleared */
    int end_node, resume_node;
    struct hli_cache { uint32_t first; int has; dvd_hli h; } *cache;
    int ncache;
} crawl;

static void on_trace(void *user, const char *line)
{
    crawl *c = user;
    if (strstr(line, ": RSM") || strstr(line, ") RSM"))
        c->rsm_seen = 1;
}

/* The first highlight information in a cell's navigation packs. Menus carry it in the first
   VOBU; the scan stops after 4000 sectors. */
static int read_hli(crawl *c, const nav_cell *cell, dvd_hli *h)
{
    uint8_t s[2048];
    uint32_t end = cell->last < cell->first + 4000 ? cell->last : cell->first + 4000;

    for (int i = 0; i < c->ncache; i++)
        if (c->cache[i].first == cell->first) {
            *h = c->cache[i].h;
            return c->cache[i].has;
        }
    int has = 0;
    memset(h, 0, sizeof *h);
    for (uint32_t lba = cell->first; lba <= end; lba++) {
        if (c->src->read_sectors(c->src->user, lba, 1, s) < 0)
            break;
        dvd_hli t;
        memset(&t, 0, sizeof t);
        if (dvd_pci_parse(s, &t) == 1 && t.count > 0) {
            *h = t;
            has = 1;
            break;
        }
    }
    if (c->ncache < 4096) {
        c->cache[c->ncache].first = cell->first;
        c->cache[c->ncache].has = has;
        c->cache[c->ncache].h = *h;
        c->ncache++;
    }
    return has;
}

static int new_node(crawl *c, int kind)
{
    if (c->count >= MG_MAX_STATES) {
        c->full = 1;
        return -1;
    }
    mg_node *m = &c->node[c->count];
    memset(m, 0, sizeof *m);
    memset(&c->pend[c->count], 0, sizeof c->pend[0]);
    m->kind = kind;
    m->next.to = m->menu_key.to = -1;
    for (int b = 0; b < DVD_MAX_BUTTONS; b++)
        m->target[b].to = -1;
    return c->count++;
}

static mg_edge special(crawl *c, int kind, int *slot)
{
    mg_edge e = { -1, 0 };
    if (*slot < 0)
        *slot = new_node(c, kind);
    e.to = *slot;
    return e;
}

/* From the machine's present state, the node it reaches: made and queued if new.
   need_play: call dvd_nav_play first; else the machine is about to play `cell` of *p. */
static mg_edge resolve(crawl *c, int need_play, nav_play *p, int cell)
{
    mg_edge e = { -1, 0 };
    uint16_t r[19];
    dvd_hli h;
    int kind;

    if (need_play) {
        if (dvd_nav_play(c->n, p) != 1)
            return special(c, MG_END, &c->end_node);
        if (c->rsm_seen && p->domain == NAV_VTST) {
            c->rsm_seen = 0;
            return special(c, MG_RESUME, &c->resume_node);
        }
        cell = p->start_cell;
    }
    c->rsm_seen = 0;
    if (cell < 0 || cell >= p->ncells)
        return special(c, MG_END, &c->end_node);
    if (p->domain == NAV_VTST)
        kind = MG_TITLE;
    else
        kind = read_hli(c, &p->cells[cell], &h) ? MG_MENU : MG_CLIP;
    if (kind == MG_MENU) {
        e.focus = dvd_nav_sprm(c->n, 8) >> 10;
        if (e.focus < 1 || e.focus > h.count)
            e.focus = 1;
    }

    for (int i = 0; i < 16; i++)
        r[i] = dvd_nav_gprm(c->n, i);
    r[16] = dvd_nav_sprm(c->n, 1);
    r[17] = dvd_nav_sprm(c->n, 2);
    r[18] = dvd_nav_sprm(c->n, 3);
    for (int i = 0; i < c->count; i++) {
        const mg_node *m = &c->node[i];
        if (m->kind == kind && m->domain == p->domain && m->vtsn == p->vtsn && m->pgcn == p->pgcn && m->cell0 == cell &&
            memcmp(m->regs, r, sizeof r) == 0) {
            e.to = i;
            return e;
        }
    }
    int id = new_node(c, kind);
    if (id < 0)
        return special(c, MG_END, &c->end_node);
    mg_node *m = &c->node[id];
    m->domain = p->domain;
    m->vtsn = p->vtsn;
    m->ttn = p->ttn;
    m->pgcn = p->pgcn;
    m->cell0 = m->cell1 = cell;
    m->first = p->cells[cell].first;
    m->last = p->cells[cell].last;
    m->ms = p->cells[cell].ms;
    m->pgc_cells = p->ncells;
    m->wide = p->wide;
    m->pal = p->pal;
    m->width = p->width;
    m->height = p->height;
    memcpy(m->palette, p->palette, sizeof m->palette);
    m->audio = p->audio;
    m->subp = p->subp;
    m->subp_shown = p->subp_shown;
    memcpy(m->regs, r, sizeof r);
    if (kind == MG_MENU) {
        m->hli = h;
        m->still = p->cells[cell].still;
    }
    if (kind == MG_TITLE) {
        m->cell1 = p->ncells - 1;
        m->last = p->cells[p->ncells - 1].last;
        for (int i = cell + 1; i < p->ncells; i++)
            m->ms += p->cells[i].ms;
    }
    c->pend[id].snap = dvd_nav_save(c->n);
    c->pend[id].p = *p;
    c->pend[id].cell = cell;
    e.to = id;
    return e;
}

/* After a cell ended with dvd_nav_cell_done's result r. */
static mg_edge after(crawl *c, int r, nav_play *p, int next)
{
    mg_edge none = { -1, 0 };
    if (r == 1)
        return resolve(c, 0, p, next);
    if (r == 2) {
        if (p->pgc_still == 255)
            return none;               /* stays on the last picture */
        dvd_nav_pgc_done(c->n);
        return resolve(c, 1, p, 0);
    }
    if (r == 0)
        return resolve(c, 1, p, 0);
    return special(c, MG_END, &c->end_node);
}

static void expand(crawl *c, int id)
{
    pending *pd = &c->pend[id];
    nav_play q;
    int next, r;

    if (!pd->snap)
        return;
    switch (c->node[id].kind) {
    case MG_CLIP:
        dvd_nav_restore(c->n, pd->snap);
        q = pd->p;
        for (int cur = pd->cell;;) {
            dvd_hli h;
            r = dvd_nav_cell_done(c->n, cur, &next);
            if (r == 1 && next == cur + 1 && !read_hli(c, &q.cells[next], &h)) {
                mg_node *m = &c->node[id];
                m->cell1 = cur = next;
                m->last = q.cells[next].last;
                m->ms += q.cells[next].ms;
                continue;
            }
            mg_edge e = after(c, r, &q, next);
            c->node[id].next = e;
            break;
        }
        break;
    case MG_MENU: {
        int count = c->node[id].hli.count;
        for (int b = 1; b <= count; b++) {
            mg_edge e;
            dvd_nav_restore(c->n, pd->snap);
            q = pd->p;
            c->rsm_seen = 0;
            r = dvd_nav_button(c->n, c->node[id].hli.button[b - 1].cmd, b, &next);
            if (r == 0)
                e = resolve(c, 0, &q, pd->cell);
            else if (r == 1)
                e = resolve(c, 1, &q, 0);
            else if (r == 2)
                e = resolve(c, 0, &q, next);
            else
                e = special(c, MG_END, &c->end_node);
            c->node[id].target[b - 1] = e;
        }
        if (c->node[id].still != 255) {
            dvd_nav_restore(c->n, pd->snap);
            q = pd->p;
            r = dvd_nav_cell_done(c->n, pd->cell, &next);
            mg_edge e = after(c, r, &q, next);
            c->node[id].next = e;
        }
        break;
    }
    case MG_TITLE:
        /* The root menu key, pressed one second into the title. */
        dvd_nav_restore(c->n, pd->snap);
        q = pd->p;
        dvd_nav_set_position(c->n, pd->cell, 1000);
        if (dvd_nav_menu(c->n, 3)) {
            mg_edge e = resolve(c, 1, &q, 0);
            c->node[id].menu_key = e;
        }
        /* The end: every cell in turn, with its cell command. */
        dvd_nav_restore(c->n, pd->snap);
        q = pd->p;
        int cur = pd->cell;
        for (int guard = 0; guard < 2000; guard++) {
            r = dvd_nav_cell_done(c->n, cur, &next);
            if (r == 1 && next > cur) {
                cur = next;
                continue;
            }
            mg_edge e = after(c, r, &q, next);
            c->node[id].next = e;
            break;
        }
        break;
    }
    free(pd->snap);
    pd->snap = NULL;
}

/* ---- Merging ---- */

static const mg_node *sort_nodes;
static const int *sort_sig;
static int sort_len;

/* Same picture, buttons and stream choices. */
static int same_show(const mg_node *x, const mg_node *y)
{
    int d;
#define CMP(f) if ((d = (x->f > y->f) - (x->f < y->f)) != 0) return d
    CMP(kind); CMP(domain); CMP(vtsn); CMP(ttn); CMP(pgcn); CMP(cell0); CMP(cell1); CMP(still);
    CMP(audio); CMP(subp); CMP(subp_shown);
#undef CMP
    return memcmp(&x->hli, &y->hli, sizeof x->hli);
}

static int cmp_show(const void *a, const void *b)
{
    int d = same_show(&sort_nodes[*(const int *)a], &sort_nodes[*(const int *)b]);
    return d ? d : *(const int *)a - *(const int *)b;
}

static int cmp_sig(const void *a, const void *b)
{
    const int *x = sort_sig + (size_t)*(const int *)a * sort_len, *y = sort_sig + (size_t)*(const int *)b * sort_len;
    for (int i = 0; i < sort_len; i++)
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    return *(const int *)a - *(const int *)b;
}

/* Gives each node its class; returns the number of classes. */
static int merge(const mg_node *nd, int n, int *cls)
{
    int *order = malloc(sizeof(int) * (size_t)n);
    const int len = 1 + 2 * (DVD_MAX_BUTTONS + 2);
    int *sig = malloc(sizeof(int) * (size_t)n * len);
    int classes = 0;

    for (int i = 0; i < n; i++)
        order[i] = i;
    sort_nodes = nd;
    qsort(order, (size_t)n, sizeof(int), cmp_show);
    for (int i = 0; i < n; i++) {
        if (i == 0 || same_show(&nd[order[i - 1]], &nd[order[i]]) != 0)
            classes++;
        cls[order[i]] = classes - 1;
    }
    for (;;) {
        for (int i = 0; i < n; i++) {
            int *s = sig + (size_t)i * len, k = 0;
            const mg_node *m = &nd[i];
            s[k++] = cls[i];
            for (int b = 0; b < DVD_MAX_BUTTONS; b++) {
                s[k++] = m->target[b].to < 0 ? -1 : cls[m->target[b].to];
                s[k++] = m->target[b].focus;
            }
            s[k++] = m->next.to < 0 ? -1 : cls[m->next.to];
            s[k++] = m->next.focus;
            s[k++] = m->menu_key.to < 0 ? -1 : cls[m->menu_key.to];
            s[k++] = m->menu_key.focus;
        }
        for (int i = 0; i < n; i++)
            order[i] = i;
        sort_sig = sig;
        sort_len = len;
        qsort(order, (size_t)n, sizeof(int), cmp_sig);
        int now = 0;
        for (int i = 0; i < n; i++) {
            if (i == 0 || memcmp(sig + (size_t)order[i - 1] * len, sig + (size_t)order[i] * len, sizeof(int) * len) != 0)
                now++;
            cls[order[i]] = now - 1;
        }
        if (now == classes)
            break;
        classes = now;
    }
    free(order);
    free(sig);
    return classes;
}

int menugraph_build(const umd_source *src, iso_volume *v, mg_graph *g)
{
    crawl *c = calloc(1, sizeof *c);
    nav_play p;

    memset(g, 0, sizeof *g);
    g->start.to = -1;
    if (c) {
        c->node = calloc(MG_MAX_STATES, sizeof *c->node);
        c->pend = calloc(MG_MAX_STATES, sizeof *c->pend);
        c->cache = calloc(4096, sizeof *c->cache);
    }
    if (!c || !c->node || !c->pend || !c->cache) {
        snprintf(g->error, sizeof g->error, "out of memory");
        goto fail;
    }
    c->src = src;
    c->end_node = c->resume_node = -1;
    c->n = dvd_nav_open(v);
    if (!c->n) {
        snprintf(g->error, sizeof g->error, "not DVD-Video");
        goto fail;
    }
    dvd_nav_set_trace(c->n, on_trace, c);
    dvd_nav_start(c->n);
    mg_edge start = resolve(c, 1, &p, 0);
    for (int i = 0; i < c->count; i++)
        expand(c, i);
    dvd_nav_close(c->n);
    c->n = NULL;
    g->states = c->count;
    if (c->full) {
        snprintf(g->error, sizeof g->error, "the crawl reached %d states", MG_MAX_STATES);
        goto fail;
    }

    /* Merge, then number the classes in the order a walk from the start meets them. */
    int *cls = malloc(sizeof(int) * (size_t)c->count), *num = malloc(sizeof(int) * (size_t)c->count);
    int *rep = malloc(sizeof(int) * (size_t)c->count), *queue = malloc(sizeof(int) * (size_t)c->count);
    int nclass = merge(c->node, c->count, cls), head = 0, tail = 0;
    for (int i = 0; i < nclass; i++)
        num[i] = rep[i] = -1;
    for (int i = c->count - 1; i >= 0; i--)
        rep[cls[i]] = i;
    g->node = calloc((size_t)nclass, sizeof *g->node);
    num[cls[start.to]] = g->count++;
    queue[tail++] = cls[start.to];
    while (head < tail) {
        int k = queue[head++];
        const mg_node *m = &c->node[rep[k]];
        const mg_edge *edges[DVD_MAX_BUTTONS + 2];
        int ne = 0;
        for (int b = 0; b < DVD_MAX_BUTTONS; b++)
            edges[ne++] = &m->target[b];
        edges[ne++] = &m->next;
        edges[ne++] = &m->menu_key;
        for (int e = 0; e < ne; e++)
            if (edges[e]->to >= 0 && num[cls[edges[e]->to]] < 0) {
                num[cls[edges[e]->to]] = g->count++;
                queue[tail++] = cls[edges[e]->to];
            }
    }
    for (int k = 0; k < nclass; k++) {
        if (num[k] < 0)
            continue;
        mg_node *m = &g->node[num[k]];
        *m = c->node[rep[k]];
        for (int b = 0; b < DVD_MAX_BUTTONS; b++)
            if (m->target[b].to >= 0)
                m->target[b].to = num[cls[m->target[b].to]];
        if (m->next.to >= 0)
            m->next.to = num[cls[m->next.to]];
        if (m->menu_key.to >= 0)
            m->menu_key.to = num[cls[m->menu_key.to]];
    }
    g->start.to = num[cls[start.to]];
    g->start.focus = start.focus;
    free(cls);
    free(num);
    free(rep);
    free(queue);
    free(c->node);
    free(c->pend);
    free(c->cache);
    free(c);
    return 0;

fail:
    if (c) {
        if (c->n)
            dvd_nav_close(c->n);
        if (c->pend)
            for (int i = 0; i < c->count; i++)
                free(c->pend[i].snap);
        free(c->node);
        free(c->pend);
        free(c->cache);
        free(c);
    }
    return -1;
}

void menugraph_free(mg_graph *g)
{
    free(g->node);
    g->node = NULL;
    g->count = 0;
}

static const char *dom_name(nav_domain d)
{
    static const char *names[4] = { "FP", "VMGM", "VTSM", "VTST" };
    return names[d & 3];
}

static void print_edge(FILE *f, const mg_edge *e)
{
    if (e->to < 0)
        fprintf(f, "-");
    else if (e->focus)
        fprintf(f, "N%d.%d", e->to, e->focus);
    else
        fprintf(f, "N%d", e->to);
}

void menugraph_print(const mg_graph *g, FILE *f)
{
    int counts[5] = { 0 };
    for (int i = 0; i < g->count; i++)
        counts[g->node[i].kind]++;
    fprintf(f, "%d nodes (%d states merged): %d clips, %d menus, %d titles; start ", g->count, g->states, counts[MG_CLIP],
            counts[MG_MENU], counts[MG_TITLE]);
    print_edge(f, &g->start);
    fprintf(f, "\n");
    for (int i = 0; i < g->count; i++) {
        const mg_node *m = &g->node[i];
        fprintf(f, "N%-3d ", i);
        switch (m->kind) {
        case MG_END:
            fprintf(f, "END\n");
            continue;
        case MG_RESUME:
            fprintf(f, "RESUME\n");
            continue;
        case MG_CLIP:
            fprintf(f, "CLIP  %s vts %d pgc %d cells %d-%d/%d, %u.%03u s", dom_name(m->domain), m->vtsn, m->pgcn, m->cell0 + 1,
                    m->cell1 + 1, m->pgc_cells, m->ms / 1000, m->ms % 1000);
            break;
        case MG_MENU:
            fprintf(f, "MENU  %s vts %d pgc %d cell %d/%d, %u.%03u s%s, %d buttons", dom_name(m->domain), m->vtsn, m->pgcn,
                    m->cell0 + 1, m->pgc_cells, m->ms / 1000, m->ms % 1000, m->still == 255 ? " still" : "", m->hli.count);
            break;
        case MG_TITLE:
            fprintf(f, "TITLE %d (vts %d pgc %d) from cell %d/%d, %u s, audio %d, subp %d%s", m->ttn, m->vtsn, m->pgcn,
                    m->cell0 + 1, m->pgc_cells, m->ms / 1000, m->audio, m->subp, m->subp_shown ? " shown" : "");
            if (m->menu_key.to >= 0) {
                fprintf(f, ", menu key ");
                print_edge(f, &m->menu_key);
            }
            break;
        }
        if (m->next.to >= 0) {
            fprintf(f, " -> ");
            print_edge(f, &m->next);
        }
        fprintf(f, "\n");
        if (m->kind == MG_MENU) {
            for (int b = 0; b < m->hli.count; b++) {
                const dvd_button *bt = &m->hli.button[b];
                fprintf(f, "       b%-2d (%d,%d)-(%d,%d) up %d down %d left %d right %d%s -> ", b + 1, bt->x0, bt->y0, bt->x1,
                        bt->y1, bt->up, bt->down, bt->left, bt->right, bt->auto_action ? " auto" : "");
                print_edge(f, &m->target[b]);
                fprintf(f, "\n");
            }
        }
    }
}

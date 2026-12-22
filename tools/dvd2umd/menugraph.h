#ifndef MENUGRAPH_H
#define MENUGRAPH_H

#include <stdint.h>
#include <stdio.h>
#include "../../src/core/dvd_nav.h"
#include "../../src/core/dvd_pci.h"
#include "../../src/core/umd_source.h"

/* The DVD's menus as a graph, for dvd2umd: the DVD's commands run at conversion time with
   dvd_nav, so the UMD script only moves between nodes. See docs/plan/dvd-to-umd.md, Phase 8.

   A clip plays cells cell0..cell1 of a menu PGC and goes on to `next`. A menu shows cell
   `cell0`, which has buttons; each button leads to target[b], and the cell's end (when it is
   not an infinite still) to `next`. A title plays a VTS title from cell0 to its end, then
   `next`; the menu key during it leads to `menu_key`. Resume returns to the title that was
   playing when a menu was called.

   An edge that arrives at a menu also says which button has the focus there (1-based; 0 when
   the target is not a menu). */

enum { MG_CLIP, MG_MENU, MG_TITLE, MG_RESUME, MG_END };

#define MG_MAX_STATES 20000            /* nodes the crawl may visit before they are merged */

typedef struct mg_edge {
    int to;                            /* node, -1 none */
    int focus;
} mg_edge;

typedef struct mg_node {
    int kind;
    nav_domain domain;
    int vtsn, ttn, pgcn;
    int cell0, cell1;                  /* 0-based in the PGC's cell list (nav_play.cells) */
    uint32_t first, last;              /* disc sectors of cells cell0..cell1 */
    uint32_t ms;                       /* their playing time */
    int still;                         /* menu cell still time: 0, 255 infinite, else seconds */
    int pgc_cells;                     /* cells in the PGC */
    int wide, pal, width, height;
    uint32_t palette[16];
    int audio, subp, subp_shown;       /* title: the streams chosen (logical indexes, -1 none) */
    dvd_hli hli;                       /* menu: the buttons of the cell's first highlight */
    mg_edge target[DVD_MAX_BUTTONS];   /* menu: where each button leads */
    mg_edge next;                      /* at the end; -1 none (an infinite still) */
    mg_edge menu_key;                  /* title: the root menu key; -1 none */
    uint16_t regs[19];                 /* identity during the crawl: GPRMs 0-15, SPRMs 1, 2, 3 */
} mg_node;

typedef struct mg_graph {
    mg_node *node;
    int count;
    mg_edge start;                     /* where First Play leads */
    int states;                        /* nodes visited by the crawl, before merging */
    char error[160];
} mg_graph;

/* Runs the disc's navigation from First Play, follows every button, then merges the nodes that
   show the same and lead to the same. Returns 0, or -1 (g->error says why). */
int menugraph_build(const umd_source *src, iso_volume *v, mg_graph *g);
void menugraph_free(mg_graph *g);

void menugraph_print(const mg_graph *g, FILE *f);

#endif

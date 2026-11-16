/* dvdnavtest: runs a DVD's navigation commands and prints what the player would play.
     dvdnavtest <iso> [script] [-n steps]
     dvdnavtest <iso> -d
     dvdnavtest -t
   The script is a comma-separated list used whenever a menu waits for the user:
     bN     activate button N of the menu shown
     menu   the root menu key (CallSS from a title), title: the title menu key
     rsm    resume the title the menu was called from
     skip   let the menu cell end as if no button was pressed
   The run stops when the script is used up at a menu or once a title of 20 minutes or more
   starts, after N steps (default 300), or when the disc stops. Cells play instantly.
   -d prints every PGC command in the IFOs. -t runs the instruction decoding self-checks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_source.h"
#include "../src/core/dvd_nav.h"
#include "../src/core/iso9660.h"

/* ---- Self-checks ---- */

typedef struct check {
    uint8_t c[8];
    const char *text;          /* expected disassembly */
    int g_in[6];               /* g0..g5 before */
    int g_out[6];              /* after, -1 any */
    int sprm, sprm_val;        /* sprm index to check (0: none) */
    int op, a1, a2;            /* expected transfer (-1 a1/a2: any) */
} check;

#define ANY { -1, -1, -1, -1, -1, -1 }
#define ZERO { 0, 0, 0, 0, 0, 0 }

static const check checks[] = {
    { { 0x00, 0x00, 0, 0, 0, 0, 0, 0 }, "NOP", ZERO, ZERO, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x00, 0x01, 0, 0, 0, 0, 0, 5 }, "Goto 5", ZERO, ZERO, 0, 0, NAV_L_GOTO, 5, -1 },
    { { 0x00, 0x02, 0, 0, 0, 0, 0, 0 }, "Break", ZERO, ZERO, 0, 0, NAV_L_BREAK, -1, -1 },
    { { 0x00, 0x03, 0, 0, 0, 0, 3, 5 }, "SetTmpPML 3, goto 5", ZERO, ZERO, 0, 0, NAV_L_SETTMPPML, 5, 3 },
    { { 0x00, 0xA1, 0, 3, 0, 2, 0, 7 }, "if (g3 == 2) Goto 7", { 0, 0, 0, 2 }, ANY, 0, 0, NAV_L_GOTO, 7, -1 },
    { { 0x00, 0xA1, 0, 3, 0, 2, 0, 7 }, "if (g3 == 2) Goto 7", { 0, 0, 0, 1 }, ANY, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x00, 0x71, 0, 3, 0, 2, 0, 7 }, "if (g3 < g2) Goto 7", { 0, 0, 5, 1 }, ANY, 0, 0, NAV_L_GOTO, 7, -1 },
    { { 0x00, 0x91, 0, 3, 0, 6, 0, 7 }, "if (g3 & 6) Goto 7", { 0, 0, 0, 4 }, ANY, 0, 0, NAV_L_GOTO, 7, -1 },
    { { 0x00, 0x91, 0, 3, 0, 6, 0, 7 }, "if (g3 & 6) Goto 7", { 0, 0, 0, 9 }, ANY, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x20, 0x04, 0, 0, 0, 0, 0, 4 }, "LinkPGCN 4", ZERO, ZERO, 0, 0, NAV_L_PGCN, 4, -1 },
    { { 0x20, 0xA4, 0, 3, 0, 2, 0, 4 }, "if (g3 == 2) LinkPGCN 4", { 0, 0, 0, 2 }, ANY, 0, 0, NAV_L_PGCN, 4, -1 },
    { { 0x20, 0x34, 0, 3, 0, 2, 0, 4 }, "if (g3 != g2) LinkPGCN 4", { 0, 0, 2, 2 }, ANY, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x20, 0xA4, 0, 0x88, 0x04, 0, 0, 2 }, "if (s8 == 1024) LinkPGCN 2", ZERO, ZERO, 8, 1024, NAV_L_PGCN, 2, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0x08, 0x01 }, "LinkTopCell button 2", ZERO, ZERO, 8, 2048, NAV_L_TOPCELL, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0x0C, 0x00 }, "LinkNoLink button 3", ZERO, ZERO, 8, 3072, NAV_L_NONE, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x02 }, "LinkNextCell", ZERO, ZERO, 0, 0, NAV_L_NEXTCELL, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x03 }, "LinkPrevCell", ZERO, ZERO, 0, 0, NAV_L_PREVCELL, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x05 }, "LinkTopPG", ZERO, ZERO, 0, 0, NAV_L_TOPPG, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x06 }, "LinkNextPG", ZERO, ZERO, 0, 0, NAV_L_NEXTPG, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x07 }, "LinkPrevPG", ZERO, ZERO, 0, 0, NAV_L_PREVPG, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x09 }, "LinkTopPGC", ZERO, ZERO, 0, 0, NAV_L_TOPPGC, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x0A }, "LinkNextPGC", ZERO, ZERO, 0, 0, NAV_L_NEXTPGC, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x0B }, "LinkPrevPGC", ZERO, ZERO, 0, 0, NAV_L_PREVPGC, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x0C }, "LinkGoupPGC", ZERO, ZERO, 0, 0, NAV_L_GOUPPGC, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x0D }, "LinkTailPGC", ZERO, ZERO, 0, 0, NAV_L_TAILPGC, -1, -1 },
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x10 }, "RSM", ZERO, ZERO, 0, 0, NAV_L_RSM, -1, -1 },
    { { 0x20, 0x05, 0, 0, 0, 0, 0x04, 0x03 }, "LinkPTTN 3 button 1", ZERO, ZERO, 8, 1024, NAV_L_PTTN, 3, -1 },
    { { 0x20, 0x06, 0, 0, 0, 0, 0x00, 0x02 }, "LinkPGN 2", ZERO, ZERO, 0, 0, NAV_L_PGN, 2, -1 },
    { { 0x20, 0x07, 0, 0, 0, 0, 0x00, 0x05 }, "LinkCN 5", ZERO, ZERO, 0, 0, NAV_L_CN, 5, -1 },
    { { 0x30, 0x01, 0, 0, 0, 0, 0, 0 }, "Exit", ZERO, ZERO, 0, 0, NAV_L_EXIT, -1, -1 },
    { { 0x30, 0x02, 0, 0, 0, 1, 0, 0 }, "JumpTT 1", ZERO, ZERO, 0, 0, NAV_L_JUMPTT, 1, -1 },
    { { 0x30, 0x22, 0, 0, 0, 1, 1, 2 }, "if (g1 == g2) JumpTT 1", { 0, 4, 4 }, ANY, 0, 0, NAV_L_JUMPTT, 1, -1 },
    { { 0x30, 0x22, 0, 0, 0, 1, 1, 2 }, "if (g1 == g2) JumpTT 1", { 0, 4, 5 }, ANY, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x30, 0x03, 0, 0, 0, 2, 0, 0 }, "JumpVTS_TT 2", ZERO, ZERO, 0, 0, NAV_L_JUMPVTS_TT, 2, -1 },
    { { 0x30, 0x05, 0, 4, 0, 1, 0, 0 }, "JumpVTS_PTT 1:4", ZERO, ZERO, 0, 0, NAV_L_JUMPVTS_PTT, 1, 4 },
    { { 0x30, 0x06, 0, 0, 0, 0x00, 0, 0 }, "JumpSS FP", ZERO, ZERO, 0, 0, NAV_L_JUMPSS, 0, -1 },
    { { 0x30, 0x06, 0, 0, 0, 0x42, 0, 0 }, "JumpSS VMGM menu 2 (title)", ZERO, ZERO, 0, 0, NAV_L_JUMPSS, 1, 2 },
    { { 0x30, 0x06, 0, 1, 1, 0x83, 0, 0 }, "JumpSS VTSM vts 1 ttn 1 menu 3 (root)", ZERO, ZERO, 0, 0, NAV_L_JUMPSS, 2, 3 },
    { { 0x30, 0x06, 0, 5, 0, 0xC0, 0, 0 }, "JumpSS VMGM pgc 5", ZERO, ZERO, 0, 0, NAV_L_JUMPSS, 3, 5 },
    { { 0x30, 0x08, 0, 0, 0, 0x00, 0, 0 }, "CallSS FP", ZERO, ZERO, 0, 0, NAV_L_CALLSS, 0, -1 },
    { { 0x30, 0x08, 0, 0, 1, 0x42, 0, 0 }, "CallSS VMGM menu 2 (title), rsm_cell 1", ZERO, ZERO, 0, 0, NAV_L_CALLSS, 1, 2 },
    { { 0x30, 0x08, 0, 0, 2, 0x87, 0, 0 }, "CallSS VTSM menu 7 (chapter), rsm_cell 2", ZERO, ZERO, 0, 0, NAV_L_CALLSS, 2, 7 },
    { { 0x30, 0x08, 0, 9, 0, 0xC0, 0, 0 }, "CallSS VMGM pgc 9", ZERO, ZERO, 0, 0, NAV_L_CALLSS, 3, 9 },
    { { 0x51, 0x00, 0, 0x81, 0xC0, 0, 0, 0 }, "SetSTN audio=1 subp=64", ZERO, ZERO, 2, 64, NAV_L_NONE, -1, -1 },
    { { 0x41, 0x00, 0, 0x82, 0, 0x83, 0, 0 }, "SetSTN audio=g2 angle=g3", { 0, 0, 3, 2 }, ANY, 3, 2, NAV_L_NONE, -1, -1 },
    { { 0x51, 0x00, 0, 0x81, 0, 0, 0, 0 }, "SetSTN audio=1", ZERO, ZERO, 1, 1, NAV_L_NONE, -1, -1 },
    { { 0x52, 0x00, 0, 30, 0, 3, 0, 0 }, "SetNVTMR 30 s, pgc 3", ZERO, ZERO, 10, 3, NAV_L_NONE, -1, -1 },
    { { 0x42, 0x00, 0, 0x04, 0, 3, 0, 0 }, "SetNVTMR g4 s, pgc 3", { 0, 0, 0, 0, 77 }, ANY, 9, 77, NAV_L_NONE, -1, -1 },
    { { 0x53, 0x00, 0, 10, 0, 0x84, 0, 0 }, "SetGPRMMD g4 = 10 (counter)", ZERO, { 0, 0, 0, 0, 10, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x54, 0x00, 0, 0, 0, 5, 0, 0 }, "SetAMXMD 5", ZERO, ZERO, 11, 5, NAV_L_NONE, -1, -1 },
    { { 0x56, 0x00, 0, 0, 0x0C, 0x00, 0, 0 }, "SetHL_BTNN 3072 (button 3)", ZERO, ZERO, 8, 3072, NAV_L_NONE, -1, -1 },
    { { 0x46, 0x00, 0, 0, 0, 0x01, 0, 0 }, "SetHL_BTNN g1", { 0, 2048 }, ANY, 8, 2048, NAV_L_NONE, -1, -1 },
    { { 0x56, 0x01, 0, 0, 0x04, 0x00, 0, 0x0D }, "SetHL_BTNN 1024 (button 1); LinkTailPGC", ZERO, ZERO, 8, 1024, NAV_L_TAILPGC, -1, -1 },
    { { 0x56, 0x20, 0, 0, 0x08, 0x00, 1, 2 }, "if (g1 == g2) SetHL_BTNN 2048 (button 2)", { 0, 1, 2 }, ANY, 8, 1024, NAV_L_NONE, -1, -1 },
    { { 0x71, 0x00, 0, 1, 0, 5, 0, 0 }, "g1 = 5", ZERO, { 0, 5, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x61, 0x00, 0, 3, 0, 0x88, 0, 0 }, "g3 = s8", ZERO, { 0, 0, 0, 1024, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x63, 0x00, 0, 1, 0, 2, 0, 0 }, "g1 += g2", { 0, 7, 8 }, { 0, 15, 8, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x73, 0x00, 0, 1, 0xFF, 0xFF, 0, 0 }, "g1 += 65535", { 0, 7 }, { 0, 65535, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x62, 0x00, 0, 1, 0, 2, 0, 0 }, "swap(g1, g2)", { 0, 7, 8 }, { 0, 8, 7, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x74, 0x00, 0, 1, 0, 100, 0, 0 }, "g1 -= 100", { 0, 7 }, { 0, 0, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x75, 0x00, 0, 1, 0, 3, 0, 0 }, "g1 *= 3", { 0, 7 }, { 0, 21, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x75, 0x00, 0, 1, 0x40, 0, 0, 0 }, "g1 *= 16384", { 0, 7 }, { 0, 65535, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x76, 0x00, 0, 1, 0, 2, 0, 0 }, "g1 /= 2", { 0, 7 }, { 0, 3, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x76, 0x00, 0, 1, 0, 0, 0, 0 }, "g1 /= 0", { 0, 7 }, { 0, 65535, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x77, 0x00, 0, 1, 0, 3, 0, 0 }, "g1 %= 3", { 0, 7 }, { 0, 1, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x79, 0x00, 0, 1, 0, 6, 0, 0 }, "g1 &= 6", { 0, 7 }, { 0, 6, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x7A, 0x00, 0, 1, 0, 8, 0, 0 }, "g1 |= 8", { 0, 7 }, { 0, 15, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x7B, 0x00, 0, 1, 0, 5, 0, 0 }, "g1 ^= 5", { 0, 7 }, { 0, 2, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x71, 0x01, 0, 2, 0, 7, 0, 0x0D }, "g2 = 7; LinkTailPGC", ZERO, { 0, 0, 7, 0, 0, 0 }, 0, 0, NAV_L_TAILPGC, -1, -1 },
    { { 0x71, 0x04, 0, 2, 0, 7, 0, 0x03 }, "g2 = 7; LinkPGCN 3", ZERO, { 0, 0, 7, 0, 0, 0 }, 0, 0, NAV_L_PGCN, 3, -1 },
    { { 0x71, 0xA0, 1, 0, 0, 9, 0, 3 }, "if (g1 == 3) g0 = 9", { 0, 3 }, { 9, 3, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x71, 0xA0, 1, 0, 0, 9, 0, 3 }, "if (g1 == 3) g0 = 9", { 0, 2 }, { 0, 2, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x71, 0x40, 1, 0, 0, 9, 0, 2 }, "if (g1 >= g2) g0 = 9", { 0, 2, 2 }, { 9, 2, 2, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x93, 0xA1, 0, 1, 0, 3, 0, 0x0A }, "g1 += 1; if (g1 == 3) LinkNextPGC", { 0, 2 }, { 0, 3, 0, 0, 0, 0 }, 0, 0, NAV_L_NEXTPGC, -1, -1 },
    { { 0x93, 0xA1, 0, 1, 0, 3, 0, 0x0A }, "g1 += 1; if (g1 == 3) LinkNextPGC", ZERO, { 0, 1, 0, 0, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0x81, 0x02, 0, 4, 0, 0, 0x04, 0x01 }, "g2 = g4; LinkTopCell button 1", { 0, 0, 0, 0, 6 }, { 0, 0, 6, 0, 6, 0 }, 8, 1024, NAV_L_TOPCELL, -1, -1 },
    { { 0xA1, 0xD2, 3, 4, 0, 0, 0, 0x0D }, "if (g4 > 0) { g2 = g3; LinkTailPGC }", { 0, 0, 0, 5, 1 }, { 0, 0, 5, 5, 1, 0 }, 0, 0, NAV_L_TAILPGC, -1, -1 },
    { { 0xA1, 0xD2, 3, 4, 0, 0, 0, 0x0D }, "if (g4 > 0) { g2 = g3; LinkTailPGC }", { 0, 0, 0, 5, 0 }, { 0, 0, 0, 5, 0, 0 }, 0, 0, NAV_L_NONE, -1, -1 },
    { { 0xB1, 0x22, 0, 7, 0, 1, 0, 0x10 }, "if (g0 == g1) { g2 = 7; RSM }", ZERO, { 0, 0, 7, 0, 0, 0 }, 0, 0, NAV_L_RSM, -1, -1 },
    { { 0xD1, 0x22, 0, 7, 0, 1, 0, 0x10 }, "if (g0 == g1) g2 = 7; RSM", { 1 }, { 1, 0, 0, 0, 0, 0 }, 0, 0, NAV_L_RSM, -1, -1 },
    { { 0xC1, 0xE2, 3, 1, 0, 4, 0, 0x09 }, "if (g1 <= 4) g2 = g3; LinkTopPGC", { 0, 4, 0, 8 }, { 0, 4, 8, 8, 0, 0 }, 0, 0, NAV_L_TOPPGC, -1, -1 },
};

static const struct { uint8_t c[8]; } invalid[] = {
    { { 0xE0, 0, 0, 0, 0, 0, 0, 0 } },          /* group 7 */
    { { 0x20, 0x02, 0, 0, 0, 0, 0, 0 } },       /* link code 2 */
    { { 0x20, 0x01, 0, 0, 0, 0, 0, 0x04 } },    /* link subset 4 */
    { { 0x30, 0x04, 0, 0, 0, 0, 0, 0 } },       /* jump code 4 */
    { { 0x57, 0x00, 0, 0, 0, 0, 0, 0 } },       /* system set 7 */
    { { 0x7C, 0x00, 0, 1, 0, 0, 0, 0 } },       /* set op 12 */
    { { 0x72, 0x00, 0, 1, 0, 2, 0, 0 } },       /* swap with an immediate */
    { { 0x71, 0x21, 1, 0, 0, 9, 0, 3 } },       /* compare and link together */
    { { 0x20, 0x24, 0, 0x40, 0, 2, 0, 4 } },    /* compare register 0x40 */
};

static int self_test(void)
{
    dvd_nav *n = dvd_nav_open_blank();
    int bad = 0, total = 0;
    char text[160];

    if (!n)
        return 1;
    for (size_t i = 0; i < sizeof checks / sizeof *checks; i++) {
        const check *k = &checks[i];
        nav_link l;
        int ok = 1, r;

        total++;
        dvd_nav_start(n);
        for (int g = 0; g < 6; g++)
            dvd_nav_set_gprm(n, g, (uint16_t)k->g_in[g]);
        if (dvd_nav_disasm(k->c, text, sizeof text) < 0 || strcmp(text, k->text) != 0)
            ok = 0;
        r = dvd_nav_eval(n, k->c, &l);
        if (k->op == NAV_L_NONE ? r != 0
                                : r != 1 || l.op != k->op || (k->a1 >= 0 && l.a1 != k->a1) || (k->a2 >= 0 && l.a2 != k->a2))
            ok = 0;
        for (int g = 0; g < 6; g++)
            if (k->g_out[g] >= 0 && dvd_nav_gprm(n, g) != k->g_out[g])
                ok = 0;
        if (k->sprm && dvd_nav_sprm(n, k->sprm) != k->sprm_val)
            ok = 0;
        if (!ok) {
            bad++;
            printf("FAIL %02X %02X %02X %02X %02X %02X %02X %02X: \"%s\" (want \"%s\"), r %d op %d a1 %d a2 %d, g0-5 %u %u %u %u %u %u",
                   k->c[0], k->c[1], k->c[2], k->c[3], k->c[4], k->c[5], k->c[6], k->c[7], text, k->text, r, l.op, l.a1, l.a2,
                   dvd_nav_gprm(n, 0), dvd_nav_gprm(n, 1), dvd_nav_gprm(n, 2), dvd_nav_gprm(n, 3), dvd_nav_gprm(n, 4), dvd_nav_gprm(n, 5));
            if (k->sprm)
                printf(", s%d %u", k->sprm, dvd_nav_sprm(n, k->sprm));
            printf("\n");
        }
    }
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; i++) {
        nav_link l;
        total++;
        if (dvd_nav_disasm(invalid[i].c, text, sizeof text) == 0 || dvd_nav_eval(n, invalid[i].c, &l) != -1) {
            bad++;
            printf("FAIL: invalid encoding accepted: %s\n", text);
        }
    }

    /* rnd stays in 1..n; the counter mode and the navigation timer count. */
    {
        static const uint8_t r6[8] = { 0x78, 0, 0, 5, 0, 6, 0, 0 };
        static const uint8_t counter[8] = { 0x53, 0, 0, 10, 0, 0x84, 0, 0 };
        static const uint8_t timer[8] = { 0x52, 0, 0, 30, 0, 3, 0, 0 };
        int seen[7] = { 0 }, ok = 1;
        nav_link l;
        total++;
        for (int i = 0; i < 600; i++) {
            dvd_nav_eval(n, r6, &l);
            int v = dvd_nav_gprm(n, 5);
            if (v < 1 || v > 6)
                ok = 0;
            else
                seen[v] = 1;
        }
        for (int v = 1; v <= 6; v++)
            ok &= seen[v];
        dvd_nav_eval(n, counter, &l);
        dvd_nav_eval(n, timer, &l);
        dvd_nav_tick(n, 5);
        if (dvd_nav_gprm(n, 4) != 15 || dvd_nav_sprm(n, 9) != 25)
            ok = 0;
        if (!ok) {
            bad++;
            printf("FAIL: rnd, counter or timer (g4 %u, s9 %u)\n", dvd_nav_gprm(n, 4), dvd_nav_sprm(n, 9));
        }
    }
    dvd_nav_close(n);
    printf("%d of %d checks passed\n", total - bad, total);
    return bad != 0;
}

/* ---- Disc run ---- */

static int unknown_seen;

static void on_trace(void *user, const char *line)
{
    (void)user;
    if (strstr(line, "INVALID"))
        unknown_seen++;
    printf("%s%s\n", strstr(line, "INVALID") ? "!!! " : "", line);
}

static const char *dom_name(nav_domain d)
{
    static const char *names[4] = { "FP", "VMGM", "VTSM", "VTST" };
    return names[d & 3];
}

typedef struct menu {
    int nbuttons;
    int auto_btn;              /* forced action button, 0 none */
    uint8_t cmd[36][8];
    uint8_t adj[36][4];        /* up, down, left, right */
    uint8_t auto_action[36];
} menu;

/* Looks for highlight information in the NAV packs of a cell. Returns 1 if the cell has buttons. */
static int read_menu(const umd_source *src, const nav_cell *c, menu *m)
{
    uint8_t s[UMD_SECTOR_SIZE];
    uint32_t end = c->last < c->first + 4000 ? c->last : c->first + 4000;

    memset(m, 0, sizeof *m);
    for (uint32_t lba = c->first; lba <= end; lba++) {
        if (src->read_sectors(src->user, lba, 1, s) < 0)
            return 0;
        if (memcmp(s, "\0\0\1\xBA", 4) != 0)
            continue;
        uint32_t p = 14 + (s[13] & 7);
        if (memcmp(s + p, "\0\0\1\xBB", 4) == 0)
            p += 6 + (uint32_t)(s[p + 4] << 8 | s[p + 5]);
        if (p + 7 + 0x3D4 > UMD_SECTOR_SIZE || memcmp(s + p, "\0\0\1\xBF", 4) != 0 || s[p + 6] != 0)
            continue;
        const uint8_t *pci = s + p + 7;
        int hli_ss = pci[0x61] & 3, ngroups = pci[0x6E] >> 4 & 3, nb = pci[0x71];
        if (!hli_ss || nb == 0)
            continue;
        if (ngroups < 1)
            ngroups = 1;
        if (nb > 36 / ngroups)
            nb = 36 / ngroups;
        m->nbuttons = nb;
        m->auto_btn = pci[0x75];
        for (int b = 0; b < nb; b++) {             /* button group 1 */
            const uint8_t *bt = pci + 0x8E + 18 * b;
            memcpy(m->cmd[b], bt + 10, 8);
            for (int k = 0; k < 4; k++)
                m->adj[b][k] = bt[6 + k] & 63;
            m->auto_action[b] = bt[3] >> 6 & 1;
        }
        return 1;
    }
    return 0;
}

static void print_play(const nav_play *p)
{
    uint32_t total = 0;

    for (int i = 0; i < p->ncells; i++)
        total += p->cells[i].ms;
    printf("PLAY %s vts %d ttn %d pgc %d: %d cells, %d programs, %u:%02u:%02u, start cell %d at %u ms, pgc still %d\n",
           dom_name(p->domain), p->vtsn, p->ttn, p->pgcn, p->ncells, p->nprograms, total / 3600000, total / 60000 % 60,
           total / 1000 % 60, p->start_cell, p->start_ms, p->pgc_still);
    printf("     video %dx%d %s %s; audio", p->width, p->height, p->pal ? "PAL" : "NTSC", p->wide ? "16:9" : "4:3");
    for (int i = 0; i < 8; i++)
        if (p->audio_id[i] >= 0)
            printf(" %d=0x%02X", i, p->audio_id[i]);
    printf(" (current %d); subp", p->audio);
    for (int i = 0; i < 32; i++)
        if (p->subp_id[i] >= 0)
            printf(" %d=0x%02X", i, p->subp_id[i]);
    printf(" (current %d, %s)\n", p->subp, p->subp_shown ? "shown" : "hidden");
    for (int i = 0; i < p->ncells && i < 6; i++) {
        const nav_cell *c = &p->cells[i];
        printf("     cell %d: sectors %u-%u, %u.%03u s", i, c->first, c->last, c->ms / 1000, c->ms % 1000);
        if (c->still)
            printf(", still %d", c->still);
        if (c->cmd)
            printf(", command %d", c->cmd);
        printf("\n");
    }
    if (p->ncells > 6)
        printf("     ... %d more cells\n", p->ncells - 6);
}

static int run_disc(const char *path, const char *script, int max_steps)
{
    umd_source src;
    iso_volume v;
    dvd_nav *n;
    nav_play p;
    char tokens[64][16];
    int ntokens = 0, tok = 0, need_play = 1, cell = 0, feature = 0, r, dump = script && strcmp(script, "-d") == 0;
    char text[160];

    if (host_source_open(&src, path) < 0 || iso_open(&v, &src) < 0) {
        fprintf(stderr, "cannot open %s\n", path);
        return 1;
    }
    if (!(n = dvd_nav_open(&v))) {
        fprintf(stderr, "%s: not DVD-Video\n", path);
        return 1;
    }
    if (script) {
        const char *s = script;
        while (*s && ntokens < 64) {
            size_t len = strcspn(s, ",");
            snprintf(tokens[ntokens++], sizeof tokens[0], "%.*s", (int)(len < 15 ? len : 15), s);
            s += len + (s[len] == ',');
        }
    }
    dvd_nav_set_trace(n, on_trace, NULL);
    if (dump) {
        r = dvd_nav_dump(n);
        printf("%d commands with an invalid encoding\n", r);
        dvd_nav_close(n);
        host_source_close(&src);
        return r != 0;
    }
    dvd_nav_start(n);

    for (int step = 0; step < max_steps; step++) {
        if (need_play) {
            r = dvd_nav_play(n, &p);
            if (r != 1) {
                printf("dvd_nav_play: %d%s%s\n", r, r < 0 ? ", " : "", r < 0 ? dvd_nav_error(n) : "");
                break;
            }
            print_play(&p);
            cell = p.start_cell;
            need_play = 0;
            uint32_t total = 0;
            for (int i = 0; i < p.ncells; i++)
                total += p.cells[i].ms;
            if (p.domain == NAV_VTST && total >= 20 * 60 * 1000) {
                printf("== title %d (%u min) starts: main feature\n", p.ttn, total / 60000);
                feature = 1;
                if (tok >= ntokens)
                    break;
            }
        }
        if (feature && tok < ntokens && p.domain == NAV_VTST) {
            const char *t = tokens[tok++];
            printf("> %s (during the title, cell %d)\n", t, cell);
            dvd_nav_set_position(n, cell, 1000);
            if (strcmp(t, "menu") == 0 || strcmp(t, "title") == 0) {
                if (dvd_nav_menu(n, t[0] == 'm' ? 3 : 2))
                    need_play = 1;
                else
                    printf("  no such menu\n");
                feature = 0;
                continue;
            }
        }

        const nav_cell *c = &p.cells[cell];
        menu m;
        if (read_menu(&src, c, &m)) {
            printf("  MENU cell %d: %d buttons (SPRM8 = button %d)", cell, m.nbuttons, dvd_nav_sprm(n, 8) >> 10);
            if (m.auto_btn)
                printf(", forced action %d", m.auto_btn);
            printf("\n");
            for (int b = 0; b < m.nbuttons; b++) {
                dvd_nav_disasm(m.cmd[b], text, sizeof text);
                printf("    button %d%s: %s  [up %d down %d left %d right %d]\n", b + 1, m.auto_action[b] ? " (auto)" : "", text,
                       m.adj[b][0], m.adj[b][1], m.adj[b][2], m.adj[b][3]);
            }
            if (tok >= ntokens) {
                printf("== waiting at the menu, script used up\n");
                break;
            }
            const char *t = tokens[tok++];
            printf("> %s\n", t);
            if (t[0] == 'b') {
                int b = atoi(t + 1), next;
                if (b < 1 || b > m.nbuttons) {
                    printf("  no button %d\n", b);
                    continue;
                }
                r = dvd_nav_button(n, m.cmd[b - 1], b, &next);
                printf("  dvd_nav_button: %d", r);
                if (r == 2)
                    printf(", cell %d", next);
                printf("\n");
                if (r < 0)
                    break;
                if (r == 1)
                    need_play = 1;
                else if (r == 2)
                    cell = next;
                continue;
            }
            if (strcmp(t, "menu") == 0 || strcmp(t, "title") == 0) {
                if (dvd_nav_menu(n, t[0] == 'm' ? 3 : 2))
                    need_play = 1;
                else
                    printf("  no such menu\n");
                continue;
            }
            if (strcmp(t, "rsm") == 0) {
                if (dvd_nav_resume(n))
                    need_play = 1;
                else
                    printf("  nothing to resume\n");
                continue;
            }
            /* "skip": the cell ends */
        }
        if (c->still)
            printf("  cell %d still %d\n", cell, c->still);
        int next;
        r = dvd_nav_cell_done(n, cell, &next);
        if (r == 1) {
            cell = next;
        } else if (r == 2) {
            if (p.pgc_still)
                printf("  pgc still %d\n", p.pgc_still);
            dvd_nav_pgc_done(n);
            need_play = 1;
        } else if (r == 0) {
            need_play = 1;
        } else {
            printf("dvd_nav_cell_done: %s\n", dvd_nav_error(n));
            break;
        }
    }
    if (unknown_seen)
        printf("!!! %d commands with an unknown encoding\n", unknown_seen);
    dvd_nav_close(n);
    host_source_close(&src);
    return unknown_seen != 0;
}

int main(int argc, char **argv)
{
    const char *iso = NULL, *script = NULL;
    int steps = 300;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-t") == 0)
            return self_test();
        if (strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            steps = atoi(argv[++i]);
        else if (!iso)
            iso = argv[i];
        else
            script = argv[i];
    }
    if (!iso) {
        fprintf(stderr, "usage: dvdnavtest <iso> [script] [-n steps] | -t\n");
        return 2;
    }
    return run_disc(iso, script, steps);
}

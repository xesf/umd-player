#ifndef DVD_NAV_H
#define DVD_NAV_H

#include <stddef.h>
#include <stdint.h>
#include "iso9660.h"

/* DVD-Video navigation: the interaction machine that runs the disc's commands (First Play,
   the pre and post commands of program chains, cell commands, and button commands) and
   says which program chain (PGC) the player must play. Written from the DVD-Video
   information pages by MPUCoder and the Wikibooks "Inside DVD-Video" pages (instruction set,
   SPRMs, IFO and PGC layouts). The player owns decoding and timing; it reports back when a
   cell or a PGC is done, when a button is activated, and the playback position.

   The usual loop:
     dvd_nav_start(n);
     while (dvd_nav_play(n, &p) == 1) {
         play p.cells from p.start_cell (at p.start_ms);
         after each cell (and its still time): r = dvd_nav_cell_done(n, cell, &next);
             1: play cell `next`;  0: call dvd_nav_play;
             2: the PGC ended: show p.pgc_still, then dvd_nav_pgc_done() and call dvd_nav_play.
         on a button: r = dvd_nav_button(n, cmd, button, &next);
             0: carry on;  1: call dvd_nav_play;  2: play cell `next` of the same PGC.
     }
   Cells are numbered in the list given in nav_play (0-based, angle blocks reduced to their
   first angle), not in the disc's PGC cell numbers. */

typedef enum { NAV_FP, NAV_VMGM, NAV_VTSM, NAV_VTST } nav_domain;

typedef struct nav_cell {
    uint32_t first, last, last_vobu;   /* absolute disc sectors (already offset by the VOB start) */
    uint32_t ms;                       /* playback time */
    uint8_t still;                     /* cell still time: 0 none, 255 infinite, else seconds */
    uint8_t cmd;                       /* cell command number, 1-based, 0 none */
    uint8_t interleaved;
} nav_cell;

typedef struct nav_play {              /* what the player must play now */
    nav_domain domain;
    int vtsn;                          /* 0 for VMG */
    int ttn;                           /* disc title number for VTST, else 0 */
    int pgcn;                          /* within the domain's table (menus: the language unit's) */
    int ncells;
    const nav_cell *cells;             /* owned by dvd_nav, valid until the next dvd_nav_play; angle blocks: first angle only */
    int start_cell;                    /* 0-based */
    uint32_t start_ms;                 /* offset into start_cell (resume), else 0 */
    int nprograms;
    const uint8_t *program_cell;       /* 0-based first cell of each program (chapter) */
    uint8_t pgc_still;                 /* still at PGC end: 0, 255 infinite, else seconds */
    int16_t audio_id[8];               /* stream IDs as in dvd_title.audio_id (AC-3 0x80+n, DTS 0x88+n, LPCM 0xA0+n, MPEG 0xC0+n), -1 absent */
    int16_t subp_id[32];               /* 0x20+n, the variant for the domain's display shape; -1 absent */
    uint32_t palette[16];              /* 0x00YYCrCb */
    int audio, subp;                   /* current choices: logical stream index or -1. Titles: audio from SPRM1 (the first
                                          present stream when SPRM1 names none), subp from SPRM2 bits 0-5 (-1 for 62 "none"
                                          or a missing stream). Menus: the first present stream of each. */
    int subp_shown;                    /* SPRM2 bit 6: display subtitles (else only forced/menu highlights) */
    int wide, pal, width, height;      /* video attributes of this domain's VOBs */
    uint32_t uops;                     /* user operations the disc prohibits here (DVD_UOP_*): the PGC's,
                                          and for a title its title-table flags */
    int angles;                        /* camera angles of a title (1 for menus), angle = SPRM3 */
    int angle;
} nav_play;

/* Prohibited user operations, bits of the PGC's, the title's and each VOBU's UOP field (the
   player reads the VOBU's, PCI vobu_uop_ctl, from the navigation packs). */
enum {
    DVD_UOP_TIME_PLAY = 1u << 0, DVD_UOP_CHAPTER_PLAY = 1u << 1, DVD_UOP_TITLE_PLAY = 1u << 2,
    DVD_UOP_STOP = 1u << 3, DVD_UOP_GO_UP = 1u << 4, DVD_UOP_TIME_SEARCH = 1u << 5,
    DVD_UOP_PREV_PG = 1u << 6, DVD_UOP_NEXT_PG = 1u << 7, DVD_UOP_FORWARD_SCAN = 1u << 8,
    DVD_UOP_BACKWARD_SCAN = 1u << 9, DVD_UOP_TITLE_MENU = 1u << 10, DVD_UOP_ROOT_MENU = 1u << 11,
    DVD_UOP_SUBP_MENU = 1u << 12, DVD_UOP_AUDIO_MENU = 1u << 13, DVD_UOP_ANGLE_MENU = 1u << 14,
    DVD_UOP_CHAPTER_MENU = 1u << 15, DVD_UOP_RESUME = 1u << 16, DVD_UOP_BUTTON = 1u << 17,
    DVD_UOP_STILL_OFF = 1u << 18, DVD_UOP_PAUSE = 1u << 19, DVD_UOP_AUDIO_CHANGE = 1u << 20,
    DVD_UOP_SUBP_CHANGE = 1u << 21, DVD_UOP_ANGLE_CHANGE = 1u << 22
};

typedef struct dvd_nav dvd_nav;

/* What a command asks for, as dvd_nav_eval reports it. */
enum {
    NAV_L_NONE, NAV_L_TOPCELL, NAV_L_NEXTCELL, NAV_L_PREVCELL, NAV_L_TOPPG, NAV_L_NEXTPG, NAV_L_PREVPG,
    NAV_L_TOPPGC, NAV_L_NEXTPGC, NAV_L_PREVPGC, NAV_L_GOUPPGC, NAV_L_TAILPGC, NAV_L_RSM,
    NAV_L_PGCN, NAV_L_PTTN, NAV_L_PGN, NAV_L_CN,               /* a1 = number */
    NAV_L_EXIT,
    NAV_L_JUMPTT, NAV_L_JUMPVTS_TT,                            /* a1 = ttn */
    NAV_L_JUMPVTS_PTT,                                         /* a1 = ttn, a2 = pttn */
    NAV_L_JUMPSS, NAV_L_CALLSS,  /* a1 = 0 FP, 1 VMGM menu, 2 VTSM menu, 3 VMGM PGC; a2 = menu or pgcn;
                                    a3 = rsm_cell (CallSS) or vts (JumpSS VTSM); a4 = ttn (JumpSS VTSM) */
    NAV_L_GOTO, NAV_L_BREAK, NAV_L_SETTMPPML                   /* a1 = line, a2 = level */
};
typedef struct nav_link {
    int op;
    int a1, a2, a3, a4;
    int hl_bn;                         /* button to highlight, 0 none */
} nav_link;

dvd_nav *dvd_nav_open(iso_volume *v);            /* reads VIDEO_TS.IFO; NULL if not DVD-Video */
void dvd_nav_close(dvd_nav *n);
void dvd_nav_start(dvd_nav *n);                  /* reset registers, go to First Play */
void dvd_nav_seed(dvd_nav *n, uint32_t seed);     /* random numbers (SetRnd, random and shuffle play); after start */

/* Runs commands until there is a PGC to play. 1: *out filled. 0: the disc stopped (Exit, or
   nothing playable). -1: damaged (see dvd_nav_error); also when a command sequence runs more
   than 10000 instructions or more than 64 PGCs are entered in one call. When First Play ends
   without going anywhere, falls back to the VMGM title menu, then to the longest title. */
int dvd_nav_play(dvd_nav *n, nav_play *out);

/* The player finished cell `cell` (0-based, including its still time). Runs the cell command
   if any. 1: carry on with *next_cell in the same PGC. 0: call dvd_nav_play (a link left the
   PGC or restarted it). 2: the PGC ended (*next_cell = -1): show pgc_still, then call
   dvd_nav_pgc_done. -1: damaged. */
int dvd_nav_cell_done(dvd_nav *n, int cell, int *next_cell);

/* After the PGC still: marks the PGC finished. Returns 0: call dvd_nav_play, which runs the
   post commands and follows the next PGC link. */
int dvd_nav_pgc_done(dvd_nav *n);

/* A button was activated: runs its 8-byte command with SPRM8 = button * 1024.
   0: playback continues where it is (only registers or the highlight changed; read SPRM8).
   1: call dvd_nav_play (another PGC, the post commands, a resume, or a stop).
   2: a link inside the current PGC (LinkCN, LinkPGN, LinkTopCell, ...): play *next_cell.
      (Calling dvd_nav_play instead also works: it returns the same PGC from that cell.)
   -1: damaged. *next_cell is -1 unless 2 is returned. */
int dvd_nav_button(dvd_nav *n, const uint8_t cmd[8], int button, int *next_cell);

/* Menu key: menu 2 = title menu (VMGM), 3 = root menu of the current VTS (4 to 7: its
   subtitle, audio, angle, and chapter menus). From a title it is a CallSS (resume point
   saved). Returns 1 if the menu exists (then call dvd_nav_play), 0 if not. */
int dvd_nav_menu(dvd_nav *n, int menu);

/* Resume (RSM) from a menu called from a title: returns 1 if there is a resume point (call
   dvd_nav_play; it gives start_cell/start_ms). */
int dvd_nav_resume(dvd_nav *n);

/* Called by the player while a title plays, so a later CallSS can resume there. */
void dvd_nav_set_position(dvd_nav *n, int cell, uint32_t ms_in_cell);

/* User choices: set SPRM1/2. audio: logical index, or -1 to keep it. subp: index, -1 off (SPRM2
   keeps its stream number and loses the display bit, so forced subtitles still show), or -2 to
   keep it. */
void dvd_nav_set_streams(dvd_nav *n, int audio, int subp);

/* Seconds passed while playing: counts the navigation timer (SPRM9) down and GPRMs in counter
   mode up. Returns 1 when the timer ran out in a title and linked to SPRM10's PGC (call
   dvd_nav_play), else 0. */
int dvd_nav_tick(dvd_nav *n, int seconds);

/* The user picked another camera angle (SPRM3, 1..9) while the title plays at cell / ms_in_cell:
   call dvd_nav_play, which gives the PGC again with that angle's cells, from that point. */
void dvd_nav_set_angle(dvd_nav *n, int angle, int cell, uint32_t ms_in_cell);

uint16_t dvd_nav_sprm(const dvd_nav *n, int i);  /* for SPRM8 (highlighted button) etc. */
void dvd_nav_set_button(dvd_nav *n, int button); /* the player moved the highlight: SPRM8 = button*1024 */
const char *dvd_nav_error(const dvd_nav *n);

/* ---- Debugging and tests ---- */

/* Gets a line for every command run ("VMGM 1 pre 2: if (g3 == 2) LinkPGCN 4") and every
   change of PGC. */
void dvd_nav_set_trace(dvd_nav *n, void (*fn)(void *user, const char *line), void *user);

/* Traces every pre, post, and cell command of every PGC on the disc (First Play, the VMGM
   and VTSM menus of the current language unit, and the titles). Returns how many have an
   invalid encoding. */
int dvd_nav_dump(dvd_nav *n);

/* Writes the mnemonic form of a command. Returns 0, or -1 for an invalid encoding (buf then
   says what is wrong). */
int dvd_nav_disasm(const uint8_t cmd[8], char *buf, size_t size);


/* A machine with no disc, for testing command evaluation. dvd_nav_play returns 0 on it. */
dvd_nav *dvd_nav_open_blank(void);

/* Runs one command on the registers without following its link. Returns 0 (no transfer),
   1 (*out has the transfer), or -1 (invalid encoding, run as a no-op). */
int dvd_nav_eval(dvd_nav *n, const uint8_t cmd[8], nav_link *out);

/* ---- Reading the disc without playing it: dvd2umd converts every PGC ---- */

/* A command, decoded. */
typedef struct nav_ins {
    int group;
    int cmp;                 /* 0: unconditional */
    uint8_t c1;              /* register */
    uint16_t c2;
    uint8_t c2imm;
    int setop;               /* GPRM set in groups 3 to 6, 0 none */
    uint8_t dst;
    uint16_t src;
    uint8_t srcimm;
    int sys;                 /* group 2: 1 SetSTN, 2 SetNVTMR, 3 SetGPRMMD, 4 SetAMXMD, 6 SetHL_BTNN */
    uint8_t sysimm;
    uint8_t flag[3];
    uint16_t val[3];
    nav_link link;
    const char *bad;         /* why the encoding is invalid */
} nav_ins;

void dvd_nav_decode(const uint8_t cmd[8], nav_ins *out);

typedef struct nav_pgc {
    nav_play play;                     /* as dvd_nav_play gives it, first angle */
    int next, prev, goup;              /* linked PGCs, 0 none */
    int random;                        /* 0 in order; else a count of programs, bit 7 shuffle */
    int vts_ttn;                       /* titles: the title set's title number, 0 none */
    int pgc_cells;                     /* cells in the PGC, with every angle */
    const uint8_t *cell_index;         /* PGC cell number (1-based) -> index into play.cells */
    const uint8_t *cmd;                /* pre, then post, then cell commands, 8 bytes each */
    int npre, npost, ncmd;
} nav_pgc;

int dvd_nav_vts_count(const dvd_nav *n);
int dvd_nav_pgc_count(dvd_nav *n, nav_domain d, int vtsn);
/* Reads a PGC (NAV_FP: the First Play PGC). The pointers are valid until the next call; call
   dvd_nav_start before playing again. Returns 0, or -1 if it does not exist. */
int dvd_nav_pgc(dvd_nav *n, nav_domain d, int vtsn, int pgcn, nav_pgc *out);
int dvd_nav_menu_pgc(dvd_nav *n, nav_domain d, int vtsn, int type);     /* entry PGC, 0 none */
int dvd_nav_title(const dvd_nav *n, int ttn, int *vtsn, int *vts_ttn);  /* 0, or -1 */
int dvd_nav_chapter(dvd_nav *n, int vtsn, int vts_ttn, int pttn, int *pgcn, int *pgn);

/* A copy of the machine's state (registers, position, resume point), to try a button and come
   back: dvd2umd's menu crawl. Restore only into the machine that made it. free() it. */
typedef struct dvd_nav_snap dvd_nav_snap;
dvd_nav_snap *dvd_nav_save(const dvd_nav *n);
void dvd_nav_restore(dvd_nav *n, const dvd_nav_snap *s);

uint16_t dvd_nav_gprm(const dvd_nav *n, int i);
void dvd_nav_set_gprm(dvd_nav *n, int i, uint16_t value);

#endif

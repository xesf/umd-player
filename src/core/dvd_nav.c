#include "dvd_nav.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Layouts: VIDEO_TS.IFO (VMGI) and VTS_xx_0.IFO (VTSI) headers, TT_SRPT, the PGCI_UT menu
   tables (language units of PGC search pointers), VTS_PGCI, VTS_PTT_SRPT, and the PGC (header,
   command table, program map, cell playback table) as on MPUCoder's DVD-Video pages. The
   commands are 8 bytes: group in byte 0 bits 7-5, compare operator in byte 1 bits 6-4 (bit 7:
   immediate second operand), see decode(). */

#define IFO_MAX (4u * 1024 * 1024)
#define MAX_INSTR 10000      /* per call into dvd_nav */
#define MAX_HOPS 64          /* PGCs entered per dvd_nav_play */
#define SECTOR 2048u

typedef struct ifo {
    uint8_t *p;
    uint32_t size;
    uint32_t lba;            /* first sector of the IFO file: VOB start sectors count from it */
} ifo;

/* A PGC inside a loaded IFO, its tables checked against the file size. */
typedef struct pgc_view {
    const uint8_t *g;
    int nprog, ncells;
    const uint8_t *cmd;      /* pre, then post, then cell commands, 8 bytes each */
    int npre, npost, ncmd;
    const uint8_t *pmap;
    const uint8_t *cpb;
} pgc_view;

/* ST_PRE: run the pre commands of the current PGC. ST_PLAY: play from n->cell. ST_POST: run
   the post commands. ST_END: follow the next-PGC link, else stop. */
enum { ST_STOP, ST_PRE, ST_PLAY, ST_POST, ST_END };

/* Where the running command comes from, for CallSS resume points. */
enum { CTX_NONE, CTX_PRE, CTX_POST, CTX_CELL, CTX_BUTTON };

struct dvd_nav {
    iso_volume *v;
    ifo vmg;
    ifo vts[100];
    uint8_t vts_bad[100];
    int nvts;

    uint16_t sprm[24], gprm[16];
    uint16_t counter;        /* GPRMs in counter mode, one bit each */
    uint32_t rng;

    nav_domain dom;
    int vtsn;                /* current title set; kept while in the VMG so the root menu key works */
    int pgcn, ttn, vts_ttn;
    int has_pgc;
    ifo *f;                  /* IFO of the current PGC */
    pgc_view pg;
    int state, ctx;
    int cell;                /* index into cells[] */
    uint32_t start_ms, pos_ms;
    int entered;             /* a PGC was entered since the player last got one */
    int fallback;
    int budget;

    struct {
        int valid, vtsn, vts_ttn, ttn, pgcn, state, cell;
        uint32_t ms;
        uint16_t hl;
    } rsm;

    int ncells;
    nav_cell cells[255];
    uint8_t idx_of[256];     /* PGC cell number (1-based) -> cells[] index */
    int nprog;
    uint8_t prog[256];
    int rnd_left;            /* random and shuffle PGCs: programs still to play after this one */
    uint8_t rnd_done[32];    /* shuffle: programs played, one bit each */

    void (*trace)(void *user, const char *line);
    void *trace_user;
    char err[160];
};

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int in(const ifo *f, uint32_t off, uint32_t n)
{
    return f->p && off <= f->size && n <= f->size - off;
}

static void tracef(dvd_nav *n, const char *fmt, ...)
{
    char line[256];
    va_list ap;

    if (!n->trace)
        return;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    n->trace(n->trace_user, line);
}

static void fail(dvd_nav *n, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(n->err, sizeof n->err, fmt, ap);
    va_end(ap);
    tracef(n, "error: %s", n->err);
}

static int bcd(uint8_t b) { return (b >> 4) * 10 + (b & 15); }

static uint32_t bcd_ms(const uint8_t *p)
{
    int rate = p[3] >> 6;
    uint32_t ms = ((uint32_t)bcd(p[0]) * 3600 + (uint32_t)bcd(p[1]) * 60 + (uint32_t)bcd(p[2])) * 1000;
    uint32_t frames = (uint32_t)bcd(p[3] & 0x3F);
    return ms + (rate == 1 ? frames * 40 : rate == 3 ? frames * 1001 / 30 : 0);
}

/* ---- Instructions ---- */

typedef nav_ins ins;

static int valid_reg(int r) { return r < 16 || (r >= 0x80 && r < 0x98); }

static void link_subset(ins *I, const uint8_t *b6)
{
    static const int8_t ops[32] = {
        NAV_L_NONE, NAV_L_TOPCELL, NAV_L_NEXTCELL, NAV_L_PREVCELL, -1, NAV_L_TOPPG, NAV_L_NEXTPG, NAV_L_PREVPG,
        -1, NAV_L_TOPPGC, NAV_L_NEXTPGC, NAV_L_PREVPGC, NAV_L_GOUPPGC, NAV_L_TAILPGC, -1, -1,
        NAV_L_RSM, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1
    };
    int op = ops[b6[1] & 31];
    if (op < 0)
        I->bad = "unknown link subset code";
    I->link.op = op < 0 ? NAV_L_NONE : op;
    I->link.hl_bn = b6[0] >> 2;
}

/* The link codes of group 1 links, also the link half of groups 2 and 3. */
static void link_part(ins *I, int code, const uint8_t *b6)
{
    switch (code) {
    case 0: break;
    case 1: link_subset(I, b6); break;
    case 4: I->link.op = NAV_L_PGCN; I->link.a1 = be16(b6) & 0x7FFF; break;
    case 5: I->link.op = NAV_L_PTTN; I->link.a1 = be16(b6) & 0x3FF; I->link.hl_bn = b6[0] >> 2; break;
    case 6: I->link.op = NAV_L_PGN; I->link.a1 = b6[1] & 0x7F; I->link.hl_bn = b6[0] >> 2; break;
    case 7: I->link.op = NAV_L_CN; I->link.a1 = b6[1]; I->link.hl_bn = b6[0] >> 2; break;
    default: I->bad = "unknown link code"; break;
    }
}

static void decode(const uint8_t *b, ins *I)
{
    int cimm = b[1] >> 7, code = b[1] & 15;

    memset(I, 0, sizeof *I);
    I->group = b[0] >> 5;
    I->cmp = b[1] >> 4 & 7;
    switch (I->group) {
    case 0:                                    /* conditional format 1 */
        I->c1 = b[3];
        I->c2imm = (uint8_t)cimm;
        I->c2 = cimm ? be16(b + 4) : b[5];
        if (code == 1) {
            I->link.op = NAV_L_GOTO;
            I->link.a1 = b[7];
        } else if (code == 2) {
            I->link.op = NAV_L_BREAK;
        } else if (code == 3) {
            I->link.op = NAV_L_SETTMPPML;
            I->link.a1 = b[7];
            I->link.a2 = b[6] & 15;
        } else if (code != 0) {
            I->bad = "unknown group 0 command";
        }
        break;
    case 1:
        if (!(b[0] & 0x10)) {                  /* Link, conditional format 1 */
            I->c1 = b[3];
            I->c2imm = (uint8_t)cimm;
            I->c2 = cimm ? be16(b + 4) : b[5];
            link_part(I, code, b + 6);
            break;
        }
        I->c1 = b[6];                          /* Jump and Call, conditional format 2 */
        I->c2 = b[7];
        switch (code) {
        case 0: break;
        case 1: I->link.op = NAV_L_EXIT; break;
        case 2: I->link.op = NAV_L_JUMPTT; I->link.a1 = b[5]; break;
        case 3: I->link.op = NAV_L_JUMPVTS_TT; I->link.a1 = b[5]; break;
        case 5: I->link.op = NAV_L_JUMPVTS_PTT; I->link.a1 = b[5]; I->link.a2 = be16(b + 2) & 0x3FF; break;
        case 6:
        case 8:
            I->link.op = code == 6 ? NAV_L_JUMPSS : NAV_L_CALLSS;
            I->link.a1 = b[5] >> 6;
            I->link.a2 = I->link.a1 == 3 ? be16(b + 2) & 0x7FFF : b[5] & 15;
            I->link.a3 = b[4];
            I->link.a4 = code == 6 ? b[3] : 0;
            break;
        default: I->bad = "unknown jump code"; break;
        }
        break;
    case 2:
        I->sys = b[0] & 15;
        I->sysimm = b[0] >> 4 & 1;
        if (I->cmp && code)
            I->bad = "compare and link together";
        if (I->cmp) {                          /* conditional format 2 */
            I->c1 = b[6];
            I->c2 = b[7];
        } else {
            link_part(I, code, b + 6);
        }
        switch (I->sys) {
        case 0: break;
        case 1:                                /* SetSTN */
            for (int i = 0; i < 3; i++) {
                I->flag[i] = b[3 + i] >> 7;
                I->val[i] = I->sysimm ? b[3 + i] & 0x7F : b[3 + i] & 15;
            }
            break;
        case 2:                                /* SetNVTMR */
            I->val[0] = I->sysimm ? be16(b + 2) : b[3];
            I->val[1] = be16(b + 4);
            break;
        case 3:                                /* SetGPRMMD */
            I->val[0] = I->sysimm ? be16(b + 2) : b[3];
            I->flag[0] = b[5] >> 7;
            I->val[1] = b[5] & 15;
            break;
        case 4:                                /* SetAMXMD */
        case 6:                                /* SetHL_BTNN */
            I->val[0] = I->sysimm ? be16(b + 4) : b[5];
            break;
        default: I->bad = "unknown system set"; break;
        }
        if (!I->sysimm && I->sys >= 2 && !valid_reg(I->val[0]))
            I->bad = "bad source register";
        break;
    case 3:
        I->setop = b[0] & 15;
        I->srcimm = b[0] >> 4 & 1;
        I->dst = b[3] & 15;
        I->src = I->srcimm ? be16(b + 4) : b[5];
        if (I->cmp && code)
            I->bad = "compare and link together";
        if (I->cmp) {                          /* conditional format 3 */
            I->c1 = b[2];
            I->c2imm = (uint8_t)cimm;
            I->c2 = cimm ? be16(b + 6) : b[7];
        } else {
            link_part(I, code, b + 6);
        }
        break;
    case 4:                                    /* set, compare the result, link */
        I->setop = b[0] & 15;
        I->srcimm = b[0] >> 4 & 1;
        I->dst = b[1] & 15;
        I->src = I->srcimm ? be16(b + 2) : b[3];
        I->c1 = I->dst;
        I->c2imm = (uint8_t)cimm;
        I->c2 = cimm ? be16(b + 4) : b[5];
        link_subset(I, b + 6);
        break;
    case 5:                                    /* compare, then set and link */
    case 6:                                    /* compare, then set; link always */
        I->setop = b[0] & 15;
        I->srcimm = b[0] >> 4 & 1;
        I->dst = b[1] & 15;
        if (I->srcimm) {
            I->src = be16(b + 2);
            I->c1 = b[4];
            I->c2 = b[5];
            if (cimm)
                I->bad = "two immediate operands";
        } else {
            I->src = b[2];
            I->c1 = b[3];
            I->c2imm = (uint8_t)cimm;
            I->c2 = cimm ? be16(b + 4) : b[5];
        }
        link_subset(I, b + 6);
        break;
    default:
        I->bad = "group 7";
        break;
    }
    if (I->setop > 11)
        I->bad = "unknown set operation";
    if (I->setop == 2 && (I->srcimm || I->src >= 16))
        I->bad = "swap needs a GPRM";
    if (I->setop && !I->srcimm && !valid_reg(I->src))
        I->bad = "bad source register";
    if (I->cmp && (!valid_reg(I->c1) || (!I->c2imm && !valid_reg(I->c2))))
        I->bad = "bad compare register";
}

/* ---- Disassembly ---- */

typedef struct sbuf {
    char *p;
    size_t size, len;
} sbuf;

static void put(sbuf *s, const char *fmt, ...)
{
    va_list ap;
    int r;

    if (s->len >= s->size)
        return;
    va_start(ap, fmt);
    r = vsnprintf(s->p + s->len, s->size - s->len, fmt, ap);
    va_end(ap);
    if (r > 0)
        s->len += (size_t)r < s->size - s->len ? (size_t)r : s->size - s->len - 1;
}

static void put_reg(sbuf *s, int r)
{
    if (r < 16)
        put(s, "g%d", r);
    else if (r >= 0x80 && r < 0x98)
        put(s, "s%d", r - 0x80);
    else
        put(s, "r0x%02X?", r);
}

static void put_cond(sbuf *s, const ins *I)
{
    static const char *ops[8] = { "", "&", "==", "!=", ">=", ">", "<=", "<" };
    put(s, "if (");
    put_reg(s, I->c1);
    put(s, " %s ", ops[I->cmp]);
    if (I->c2imm)
        put(s, "%u", I->c2);
    else
        put_reg(s, I->c2);
    put(s, ") ");
}

static void put_src(sbuf *s, int imm, uint16_t v)
{
    if (imm)
        put(s, "%u", v);
    else
        put_reg(s, v);
}

static void put_set(sbuf *s, const ins *I)
{
    static const char *ops[12] = { "", "=", "", "+=", "-=", "*=", "/=", "%=", "", "&=", "|=", "^=" };
    if (I->setop == 0) {
        put(s, "NOP");
    } else if (I->setop == 2) {
        put(s, "swap(g%d, ", I->dst);
        put_reg(s, I->src);
        put(s, ")");
    } else if (I->setop == 8) {
        put(s, "g%d = rnd(", I->dst);
        put_src(s, I->srcimm, I->src);
        put(s, ")");
    } else if (I->setop < 12) {
        put(s, "g%d %s ", I->dst, ops[I->setop]);
        put_src(s, I->srcimm, I->src);
    }
}

static const char *menu_name(int m)
{
    static const char *names[8] = { "?", "?", "title", "root", "subpicture", "audio", "angle", "chapter" };
    return m >= 0 && m < 8 ? names[m] : "?";
}

static void put_link(sbuf *s, const nav_link *l)
{
    static const char *subset[] = {
        "", "LinkTopCell", "LinkNextCell", "LinkPrevCell", "LinkTopPG", "LinkNextPG", "LinkPrevPG",
        "LinkTopPGC", "LinkNextPGC", "LinkPrevPGC", "LinkGoupPGC", "LinkTailPGC", "RSM"
    };
    static const char *ss[4] = { "FP", "VMGM menu", "VTSM", "VMGM pgc" };
    const char *call = l->op == NAV_L_CALLSS ? "CallSS" : "JumpSS";

    switch (l->op) {
    case NAV_L_NONE: put(s, "LinkNoLink"); break;
    case NAV_L_PGCN: put(s, "LinkPGCN %d", l->a1); break;
    case NAV_L_PTTN: put(s, "LinkPTTN %d", l->a1); break;
    case NAV_L_PGN: put(s, "LinkPGN %d", l->a1); break;
    case NAV_L_CN: put(s, "LinkCN %d", l->a1); break;
    case NAV_L_EXIT: put(s, "Exit"); break;
    case NAV_L_JUMPTT: put(s, "JumpTT %d", l->a1); break;
    case NAV_L_JUMPVTS_TT: put(s, "JumpVTS_TT %d", l->a1); break;
    case NAV_L_JUMPVTS_PTT: put(s, "JumpVTS_PTT %d:%d", l->a1, l->a2); break;
    case NAV_L_JUMPSS:
    case NAV_L_CALLSS:
        put(s, "%s %s", call, ss[l->a1 & 3]);
        if (l->a1 == 1)
            put(s, " %d (%s)", l->a2, menu_name(l->a2));
        else if (l->a1 == 2 && l->op == NAV_L_JUMPSS)
            put(s, " vts %d ttn %d menu %d (%s)", l->a3, l->a4, l->a2, menu_name(l->a2));
        else if (l->a1 == 2)
            put(s, " menu %d (%s)", l->a2, menu_name(l->a2));
        else if (l->a1 == 3)
            put(s, " %d", l->a2);
        if (l->op == NAV_L_CALLSS && l->a3)
            put(s, ", rsm_cell %d", l->a3);
        break;
    case NAV_L_GOTO: put(s, "Goto %d", l->a1); break;
    case NAV_L_BREAK: put(s, "Break"); break;
    case NAV_L_SETTMPPML: put(s, "SetTmpPML %d, goto %d", l->a2, l->a1); break;
    default: put(s, "%s", l->op < (int)(sizeof subset / sizeof *subset) ? subset[l->op] : "?"); break;
    }
    if (l->hl_bn)
        put(s, " button %d", l->hl_bn);
}

static void put_sys(sbuf *s, const ins *I)
{
    static const char *stn[3] = { "audio", "subp", "angle" };
    switch (I->sys) {
    case 1:
        put(s, "SetSTN");
        for (int i = 0; i < 3; i++)
            if (I->flag[i]) {
                put(s, " %s=", stn[i]);
                if (I->sysimm)
                    put(s, "%u", I->val[i]);
                else
                    put(s, "g%u", I->val[i]);
            }
        break;
    case 2:
        put(s, "SetNVTMR ");
        put_src(s, I->sysimm, I->val[0]);
        put(s, " s, pgc %u", I->val[1]);
        break;
    case 3:
        put(s, "SetGPRMMD g%u = ", I->val[1]);
        put_src(s, I->sysimm, I->val[0]);
        put(s, I->flag[0] ? " (counter)" : " (register)");
        break;
    case 4:
        put(s, "SetAMXMD ");
        put_src(s, I->sysimm, I->val[0]);
        break;
    case 6:
        put(s, "SetHL_BTNN ");
        put_src(s, I->sysimm, I->val[0]);
        if (I->sysimm)
            put(s, " (button %u)", I->val[0] >> 10);
        break;
    default:
        put(s, "NOP");
        break;
    }
}

static int has_link(const ins *I) { return I->link.op != NAV_L_NONE || I->link.hl_bn; }

static void disasm(const ins *I, const uint8_t *b, sbuf *s)
{
    if (I->bad) {
        put(s, "INVALID (%s): %02X %02X %02X %02X %02X %02X %02X %02X", I->bad, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        return;
    }
    switch (I->group) {
    case 0:
    case 1:
        if (I->cmp)
            put_cond(s, I);
        if (has_link(I))
            put_link(s, &I->link);
        else
            put(s, "NOP");
        break;
    case 2:
    case 3:
        if (I->cmp)
            put_cond(s, I);
        if (I->group == 2)
            put_sys(s, I);
        else
            put_set(s, I);
        if (has_link(I)) {
            put(s, "; ");
            put_link(s, &I->link);
        }
        break;
    case 4:
        put_set(s, I);
        put(s, "; ");
        if (I->cmp)
            put_cond(s, I);
        put_link(s, &I->link);
        break;
    case 5:
        if (I->cmp)
            put_cond(s, I);
        put(s, "{ ");
        put_set(s, I);
        put(s, "; ");
        put_link(s, &I->link);
        put(s, " }");
        break;
    case 6:
        if (I->cmp)
            put_cond(s, I);
        put_set(s, I);
        put(s, "; ");
        put_link(s, &I->link);
        break;
    }
}

int dvd_nav_disasm(const uint8_t cmd[8], char *buf, size_t size)
{
    ins I;
    sbuf s = { buf, size, 0 };

    if (size)
        buf[0] = 0;
    decode(cmd, &I);
    disasm(&I, cmd, &s);
    return I.bad ? -1 : 0;
}

/* ---- Execution ---- */

static uint16_t get_reg(const dvd_nav *n, int r)
{
    if (r < 16)
        return n->gprm[r];
    if (r >= 0x80 && r < 0x98)
        return n->sprm[r - 0x80];
    return 0;
}

static int compare(int cmp, uint16_t a, uint16_t b)
{
    switch (cmp) {
    case 1: return (a & b) != 0;
    case 2: return a == b;
    case 3: return a != b;
    case 4: return a >= b;
    case 5: return a > b;
    case 6: return a <= b;
    case 7: return a < b;
    default: return 1;
    }
}

static int cond(const dvd_nav *n, const ins *I)
{
    return I->cmp == 0 || compare(I->cmp, get_reg(n, I->c1), I->c2imm ? I->c2 : get_reg(n, I->c2));
}

static uint32_t rnd(dvd_nav *n)
{
    n->rng ^= n->rng << 13;
    n->rng ^= n->rng >> 17;
    n->rng ^= n->rng << 5;
    return n->rng & 0x7FFFFFFFu;       /* as the converted menus' script draws them, in signed integers */
}

static void gset(dvd_nav *n, const ins *I)
{
    uint16_t *g = &n->gprm[I->dst];
    uint32_t v = I->srcimm ? I->src : get_reg(n, I->src), r = *g;

    switch (I->setop) {
    case 1: r = v; break;
    case 2:
        r = v;
        n->gprm[I->src & 15] = *g;
        break;
    case 3: r = r + v > 0xFFFF ? 0xFFFF : r + v; break;
    case 4: r = r > v ? r - v : 0; break;
    case 5: r = r * v > 0xFFFF ? 0xFFFF : r * v; break;
    case 6: r = v ? r / v : 0xFFFF; break;
    case 7: r = v ? r % v : r; break;
    case 8: r = v ? 1 + rnd(n) % v : 0; break;
    case 9: r &= v; break;
    case 10: r |= v; break;
    case 11: r ^= v; break;
    default: return;
    }
    *g = (uint16_t)r;
}

static void sys_set(dvd_nav *n, const ins *I)
{
    uint16_t v = I->sysimm ? I->val[0] : get_reg(n, I->val[0]);

    switch (I->sys) {
    case 1:
        for (int i = 0; i < 3; i++)
            if (I->flag[i])
                n->sprm[1 + i] = I->sysimm ? I->val[i] : n->gprm[I->val[i] & 15];
        break;
    case 2:
        n->sprm[9] = v;
        n->sprm[10] = I->val[1];
        break;
    case 3:
        n->gprm[I->val[1]] = v;
        if (I->flag[0])
            n->counter |= (uint16_t)(1u << I->val[1]);
        else
            n->counter &= (uint16_t)~(1u << I->val[1]);
        break;
    case 4: n->sprm[11] = v; break;
    case 6: n->sprm[8] = v; break;
    default: break;
    }
}

/* Runs one decoded command. Returns 1 when *out is a transfer (or Goto/Break/SetTmpPML), else 0. */
static int exec(dvd_nav *n, const ins *I, nav_link *out)
{
    memset(out, 0, sizeof *out);
    switch (I->group) {
    case 0:
    case 1:
        if (!cond(n, I))
            return 0;
        break;
    case 2:
        if (!cond(n, I))
            return 0;
        sys_set(n, I);
        break;
    case 3:
        if (!cond(n, I))
            return 0;
        gset(n, I);
        break;
    case 4:
        gset(n, I);
        if (!cond(n, I))
            return 0;
        break;
    case 5:
        if (!cond(n, I))
            return 0;
        gset(n, I);
        break;
    case 6:
        if (cond(n, I))
            gset(n, I);
        break;
    default:
        return 0;
    }
    *out = I->link;
    if (out->hl_bn)
        n->sprm[8] = (uint16_t)(out->hl_bn << 10);
    return out->op != NAV_L_NONE;
}

/* Runs a sequence of commands. Returns 1 with *l set when one transfers control, 0 at the
   end of the sequence or a Break, -1 when the instruction budget runs out. */
static int run(dvd_nav *n, const uint8_t *cmds, int count, const char *where, nav_link *l)
{
    int pc = 0;

    while (pc < count) {
        const uint8_t *c = cmds + 8 * pc;
        char text[160];
        sbuf s = { text, sizeof text, 0 };
        ins I;

        if (--n->budget < 0) {
            fail(n, "more than %d instructions without a PGC to play", MAX_INSTR);
            return -1;
        }
        decode(c, &I);
        if (n->trace) {
            disasm(&I, c, &s);
            tracef(n, "  %s %d: %s", where, pc + 1, text);
        }
        if (I.bad || !exec(n, &I, l)) {
            pc++;
            continue;
        }
        if (l->op == NAV_L_BREAK)
            return 0;
        if (l->op == NAV_L_SETTMPPML)
            n->sprm[13] = (uint16_t)l->a2;   /* no parental lock: the new level is always accepted */
        if (l->op == NAV_L_GOTO || l->op == NAV_L_SETTMPPML) {
            if (count == 1 || l->a1 < 1 || l->a1 > count)
                return 0;
            pc = l->a1 - 1;
            continue;
        }
        return 1;
    }
    return 0;
}

/* ---- IFO tables ---- */

static int ifo_load(iso_volume *v, const char *path, const char *magic, ifo *out)
{
    iso_entry e;

    memset(out, 0, sizeof *out);
    if (iso_find(v, path, &e) < 0 || e.is_dir || e.size < 0x400 || e.size > IFO_MAX)
        return -1;
    out->p = malloc(e.size);
    if (!out->p)
        return -1;
    out->size = e.size;
    out->lba = e.lba;
    if (iso_read(v, &e, 0, out->p, e.size) != (int64_t)e.size || memcmp(out->p, magic, 12) != 0) {
        free(out->p);
        memset(out, 0, sizeof *out);
        return -1;
    }
    return 0;
}

static ifo *vts_get(dvd_nav *n, int vtsn)
{
    char path[32];

    if (vtsn < 1 || vtsn > n->nvts || n->vts_bad[vtsn])
        return NULL;
    if (n->vts[vtsn].p)
        return &n->vts[vtsn];
    snprintf(path, sizeof path, "VIDEO_TS/VTS_%02d_0.IFO", vtsn);
    if (ifo_load(n->v, path, "DVDVIDEO-VTS", &n->vts[vtsn]) < 0) {
        n->vts_bad[vtsn] = 1;
        return NULL;
    }
    return &n->vts[vtsn];
}

static ifo *dom_ifo(dvd_nav *n, nav_domain d, int vtsn)
{
    return d == NAV_FP || d == NAV_VMGM ? (n->vmg.p ? &n->vmg : NULL) : vts_get(n, vtsn);
}

/* Byte offset of the menu language unit matching SPRM0 (else the first), or 0. */
static uint32_t menu_lu(const dvd_nav *n, const ifo *f, int vmg)
{
    uint32_t ut = be32(f->p + (vmg ? 0xC8 : 0xD0)) * SECTOR, lu;
    int nlu, pick = 0;

    if (!ut || !in(f, ut, 8))
        return 0;
    nlu = be16(f->p + ut);
    if (nlu < 1 || !in(f, ut + 8, 8 * (uint32_t)nlu))
        return 0;
    for (int i = 0; i < nlu; i++)
        if (be16(f->p + ut + 8 + 8 * (uint32_t)i) == n->sprm[0]) {
            pick = i;
            break;
        }
    lu = ut + be32(f->p + ut + 8 + 8 * (uint32_t)pick + 4);
    return in(f, lu, 8) ? lu : 0;
}

/* The search table of a domain: VTS_PGCI for titles, the language unit for menus. */
static uint32_t pgc_table(const dvd_nav *n, const ifo *f, nav_domain d)
{
    uint32_t t = d == NAV_VTST ? be32(f->p + 0xCC) * SECTOR : menu_lu(n, f, d == NAV_VMGM);
    return t && in(f, t, 8) ? t : 0;
}

/* Byte offset of a PGC in its IFO, or 0. *cat gets its search pointer's category byte. */
static uint32_t pgc_find(dvd_nav *n, nav_domain d, int vtsn, int pgcn, uint8_t *cat)
{
    ifo *f = dom_ifo(n, d, vtsn);
    uint32_t t, srp, off;

    if (cat)
        *cat = 0;
    if (!f)
        return 0;
    if (d == NAV_FP) {
        off = be32(f->p + 0x84);
        return off && in(f, off, 0xEC) ? off : 0;
    }
    t = pgc_table(n, f, d);
    if (!t || pgcn < 1 || pgcn > be16(f->p + t))
        return 0;
    srp = t + 8 + 8 * (uint32_t)(pgcn - 1);
    if (!in(f, srp, 8))
        return 0;
    if (cat)
        *cat = f->p[srp];
    off = t + be32(f->p + srp + 4);
    return in(f, off, 0xEC) ? off : 0;
}

/* The entry PGC of a menu type (2 title, 3 root, 4 subpicture, 5 audio, 6 angle, 7 chapter), or 0. */
static int menu_find(dvd_nav *n, nav_domain d, int vtsn, int type)
{
    ifo *f = dom_ifo(n, d, vtsn);
    uint32_t t;

    if (!f || !(t = pgc_table(n, f, d)))
        return 0;
    for (int i = 0; i < be16(f->p + t); i++) {
        uint32_t srp = t + 8 + 8 * (uint32_t)i;
        if (!in(f, srp, 8))
            break;
        if ((f->p[srp] & 0x80) && (f->p[srp] & 15) == type)
            return i + 1;
    }
    return 0;
}

static int pgc_parse(const ifo *f, uint32_t off, pgc_view *pg)
{
    const uint8_t *g = f->p + off;

    memset(pg, 0, sizeof *pg);
    pg->g = g;
    pg->nprog = g[2];
    pg->ncells = g[3];
    if (be16(g + 0xE4)) {
        uint32_t c = off + be16(g + 0xE4);
        if (!in(f, c, 8))
            return -1;
        pg->npre = be16(f->p + c);
        pg->npost = be16(f->p + c + 2);
        pg->ncmd = be16(f->p + c + 4);
        if (pg->npre + pg->npost + pg->ncmd > 128 ||
            !in(f, c + 8, 8 * (uint32_t)(pg->npre + pg->npost + pg->ncmd)))
            return -1;
        pg->cmd = f->p + c + 8;
    }
    if (pg->nprog) {
        uint32_t p = off + be16(g + 0xE6);
        if (!be16(g + 0xE6) || !in(f, p, (uint32_t)pg->nprog))
            return -1;
        pg->pmap = f->p + p;
    }
    if (pg->ncells) {
        uint32_t p = off + be16(g + 0xE8);
        if (!be16(g + 0xE8) || !in(f, p, 24 * (uint32_t)pg->ncells))
            return -1;
        pg->cpb = f->p + p;
    }
    return 0;
}

/* First sector of the domain's VOBs. */
static uint32_t vob_base(const ifo *f, nav_domain d)
{
    return f->lba + be32(f->p + (d == NAV_VTST ? 0xC4 : 0xC0));
}

/* VMG title number of a title set's title, or 0. */
static int ttn_of(const dvd_nav *n, int vtsn, int vts_ttn)
{
    const ifo *f = &n->vmg;
    uint32_t tt = be32(f->p + 0xC4) * SECTOR;

    if (!in(f, tt, 8))
        return 0;
    for (int i = 0; i < be16(f->p + tt); i++) {
        uint32_t e = tt + 8 + 12 * (uint32_t)i;
        if (!in(f, e, 12))
            break;
        if (f->p[e + 6] == vtsn && f->p[e + 7] == vts_ttn)
            return i + 1;
    }
    return 0;
}

static int tt_lookup(const dvd_nav *n, int ttn, int *vtsn, int *vts_ttn)
{
    const ifo *f = &n->vmg;
    uint32_t tt = be32(f->p + 0xC4) * SECTOR, e;

    if (!in(f, tt, 8) || ttn < 1 || ttn > be16(f->p + tt))
        return -1;
    e = tt + 8 + 12 * (uint32_t)(ttn - 1);
    if (!in(f, e, 12))
        return -1;
    *vtsn = f->p[e + 6];
    *vts_ttn = f->p[e + 7];
    return 0;
}

/* The chapters of a title set's title: *count entries of 4 bytes (pgcn, pgn) at *start. */
static int ptt_entries(const ifo *f, int vts_ttn, uint32_t *start, int *count)
{
    uint32_t ptt = be32(f->p + 0xC8) * SECTOR, s, e;
    int nt;

    if (!ptt || !in(f, ptt, 8))
        return -1;
    nt = be16(f->p + ptt);
    if (vts_ttn < 1 || vts_ttn > nt || !in(f, ptt + 8, 4 * (uint32_t)nt))
        return -1;
    s = ptt + be32(f->p + ptt + 8 + 4 * (uint32_t)(vts_ttn - 1));
    e = vts_ttn < nt ? ptt + be32(f->p + ptt + 8 + 4 * (uint32_t)vts_ttn) : ptt + be32(f->p + ptt + 4) + 1;
    if (e <= s || !in(f, s, e - s))
        return -1;
    *start = s;
    *count = (int)((e - s) / 4);
    return 0;
}

/* ---- State ---- */

static const char *dom_name(nav_domain d)
{
    static const char *names[4] = { "FP", "VMGM", "VTSM", "VTST" };
    return names[d & 3];
}

static void where(const dvd_nav *n, char *buf, size_t size, const char *part)
{
    if (n->dom == NAV_FP)
        snprintf(buf, size, "FP %s", part);
    else if (n->dom == NAV_VMGM)
        snprintf(buf, size, "VMGM pgc %d %s", n->pgcn, part);
    else
        snprintf(buf, size, "%s %d pgc %d %s", dom_name(n->dom), n->vtsn, n->pgcn, part);
}

/* Program (1-based) that cell idx belongs to, 0 if none. */
static int pg_of(const dvd_nav *n, int idx)
{
    int pg = 0;
    for (int k = 0; k < n->nprog; k++)
        if (n->prog[k] <= idx)
            pg = k + 1;
    return pg;
}

static void update_title_regs(dvd_nav *n)
{
    ifo *f;
    uint32_t s;
    int count, pg, best = 0, best_pgn = 0;

    if (n->dom != NAV_VTST)
        return;
    n->sprm[4] = (uint16_t)n->ttn;
    n->sprm[5] = (uint16_t)n->vts_ttn;
    n->sprm[6] = (uint16_t)n->pgcn;
    f = vts_get(n, n->vtsn);
    pg = pg_of(n, n->cell);
    if (!f || ptt_entries(f, n->vts_ttn, &s, &count) < 0)
        return;
    for (int i = 0; i < count; i++) {
        int pgcn = be16(f->p + s + 4 * (uint32_t)i), pgn = be16(f->p + s + 4 * (uint32_t)i + 2);
        if (pgcn == n->pgcn && pgn <= pg && pgn >= best_pgn) {
            best = i + 1;
            best_pgn = pgn;
        }
    }
    if (best)
        n->sprm[7] = (uint16_t)best;
}

static void set_cell(dvd_nav *n, int cell)
{
    n->cell = cell;
    n->start_ms = 0;
    n->pos_ms = 0;
    update_title_regs(n);
}

/* Makes a PGC current, ready to run its pre commands. start_pg: program to start at, 0 for the first cell. */
/* The PGC's cells as the player gets them: one cell for each angle block, the one of the
   angle in SPRM3 (the first when the block has fewer angles). Built when a PGC is entered and
   again when it is handed to the player, since pre commands may change the angle. */
static void build_cells(dvd_nav *n)
{
    uint32_t base = vob_base(n->f, n->dom);
    int angle = n->sprm[3] >= 1 && n->sprm[3] <= 9 ? n->sprm[3] : 1, k = 0;
    n->ncells = 0;
    memset(n->idx_of, 0, sizeof n->idx_of);
    for (int i = 0; i < n->pg.ncells; i++) {
        const uint8_t *c = n->pg.cpb + 24 * i;
        int mode = c[0] >> 6, type = c[0] >> 4 & 3;
        nav_cell *nc;
        if (type == 1 && mode != 1 && n->ncells > 0) {  /* later angles of an angle block */
            n->idx_of[i + 1] = (uint8_t)(n->ncells - 1);
            if (++k != angle)
                continue;
            nc = &n->cells[n->ncells - 1];              /* this angle replaces the first one */
        } else {
            k = 1;
            nc = &n->cells[n->ncells];
            n->idx_of[i + 1] = (uint8_t)n->ncells++;
        }
        nc->first = base + be32(c + 8);
        nc->last_vobu = base + be32(c + 0x10);
        nc->last = base + be32(c + 0x14);
        nc->ms = bcd_ms(c + 4);
        nc->still = c[2];
        nc->cmd = c[3];
        nc->interleaved = c[0] >> 2 & 1;
    }
}

/* Random and shuffle PGCs: the next program to play, 0-based. Shuffle plays each once (all
   of them again once every one has played). */
static int pick_program(dvd_nav *n)
{
    int k = (int)(rnd(n) % (uint32_t)n->nprog);
    if (n->pg.g[0xA3] & 0x80) {
        int left = 0;
        for (int i = 0; i < n->nprog; i++)
            left += !(n->rnd_done[i >> 3] >> (i & 7) & 1);
        if (!left)
            memset(n->rnd_done, 0, sizeof n->rnd_done);
        while (n->rnd_done[k >> 3] >> (k & 7) & 1)
            k = (k + 1) % n->nprog;
        n->rnd_done[k >> 3] |= (uint8_t)(1 << (k & 7));
    }
    return k;
}

static int enter_pgc(dvd_nav *n, nav_domain d, int vtsn, int pgcn, int start_pg)
{
    uint8_t cat;
    uint32_t off = pgc_find(n, d, vtsn, pgcn, &cat);
    ifo *f = dom_ifo(n, d, vtsn);
    pgc_view pg;

    if (!off || pgc_parse(f, off, &pg) < 0) {
        fail(n, "no PGC %d in %s %d", pgcn, dom_name(d), vtsn);
        return -1;
    }
    n->dom = d;
    if (d == NAV_VTSM || d == NAV_VTST)
        n->vtsn = vtsn;
    n->pgcn = pgcn;
    n->f = f;
    n->pg = pg;
    n->has_pgc = 1;
    if (d == NAV_VTST && (cat & 0x7F)) {
        n->vts_ttn = cat & 0x7F;
        n->ttn = ttn_of(n, vtsn, n->vts_ttn);
    }

    build_cells(n);
    n->nprog = 0;
    for (int k = 0; k < pg.nprog; k++) {
        int cn = pg.pmap[k];
        if (cn < 1 || cn > pg.ncells)
            break;
        n->prog[n->nprog++] = n->idx_of[cn];
    }
    n->state = ST_PRE;
    n->entered = 1;
    set_cell(n, start_pg >= 1 && start_pg <= n->nprog ? n->prog[start_pg - 1] : 0);
    n->rnd_left = 0;
    if (pg.g[0xA3] && n->nprog > 1) {
        /* random or shuffle: as many programs as the PGC says, in a random order */
        int count = pg.g[0xA3] & 0x7F;
        memset(n->rnd_done, 0, sizeof n->rnd_done);
        n->rnd_left = (count ? count : n->nprog) - 1;
        if (start_pg < 1)
            set_cell(n, n->prog[pick_program(n)]);
        tracef(n, "%s play of %d programs", pg.g[0xA3] & 0x80 ? "shuffle" : "random", n->rnd_left + 1);
    }
    if (n->dom == NAV_FP)
        tracef(n, "enter FP: %d cells, %d pre, %d post, %d cell commands", n->ncells, pg.npre, pg.npost, pg.ncmd);
    else
        tracef(n, "enter %s vts %d pgc %d%s: %d cells, %d programs, %d pre, %d post, %d cell commands",
               dom_name(d), d == NAV_VMGM ? 0 : vtsn, pgcn, d == NAV_VTST ? " (title)" : "", n->ncells, n->nprog,
               pg.npre, pg.npost, pg.ncmd);
    return 0;
}

static int jump_title(dvd_nav *n, int vtsn, int vts_ttn, int pttn)
{
    ifo *f = vts_get(n, vtsn);
    uint32_t s;
    int count;

    if (!f || ptt_entries(f, vts_ttn, &s, &count) < 0 || pttn < 1 || pttn > count) {
        fail(n, "no chapter %d of title %d in VTS %d", pttn, vts_ttn, vtsn);
        return -1;
    }
    int pgcn = be16(f->p + s + 4 * (uint32_t)(pttn - 1)), pgn = be16(f->p + s + 4 * (uint32_t)(pttn - 1) + 2);
    if (enter_pgc(n, NAV_VTST, vtsn, pgcn, pgn) < 0)
        return -1;
    n->vts_ttn = vts_ttn;
    n->ttn = ttn_of(n, vtsn, vts_ttn);
    update_title_regs(n);
    return 0;
}

static int longest_title(dvd_nav *n)
{
    const ifo *v = &n->vmg;
    uint32_t tt = be32(v->p + 0xC4) * SECTOR, best_ms = 0;
    int best = 0;

    if (!in(v, tt, 8))
        return 0;
    for (int t = 1; t <= be16(v->p + tt); t++) {
        int vtsn, vts_ttn, count;
        uint32_t s, off;
        ifo *f;
        if (tt_lookup(n, t, &vtsn, &vts_ttn) < 0 || !(f = vts_get(n, vtsn)) || ptt_entries(f, vts_ttn, &s, &count) < 0)
            continue;
        off = pgc_find(n, NAV_VTST, vtsn, be16(f->p + s), NULL);
        if (off && bcd_ms(f->p + off + 4) > best_ms) {
            best_ms = bcd_ms(f->p + off + 4);
            best = t;
        }
    }
    return best;
}

static void save_resume(dvd_nav *n, int rsm_cell)
{
    if (n->dom != NAV_VTST)
        return;
    n->rsm.valid = 1;
    n->rsm.vtsn = n->vtsn;
    n->rsm.vts_ttn = n->vts_ttn;
    n->rsm.ttn = n->ttn;
    n->rsm.pgcn = n->pgcn;
    n->rsm.hl = n->sprm[8];
    n->rsm.ms = 0;
    n->rsm.cell = n->cell;
    n->rsm.state = ST_PLAY;
    if (rsm_cell >= 1 && rsm_cell <= n->pg.ncells) {
        n->rsm.cell = n->idx_of[rsm_cell];
    } else if (n->ctx == CTX_PRE) {
        n->rsm.state = ST_PRE;
    } else if (n->ctx == CTX_POST) {
        n->rsm.state = ST_END;
    } else if (n->ctx == CTX_CELL) {        /* the cell has played: go on after it */
        if (n->cell + 1 < n->ncells)
            n->rsm.cell = n->cell + 1;
        else
            n->rsm.state = ST_POST;
    } else {
        n->rsm.ms = n->pos_ms;
    }
}

static int link_pgc_field(dvd_nav *n, int field)
{
    int pgcn = be16(n->pg.g + field);
    if (!pgcn) {
        fail(n, "the PGC has no %s link", field == 0x9C ? "next" : field == 0x9E ? "previous" : "go-up");
        return -1;
    }
    return enter_pgc(n, n->dom, n->vtsn, pgcn, 0);
}

static int jump_ss(dvd_nav *n, const nav_link *l)
{
    int pgcn, vts = n->vtsn;

    switch (l->a1) {
    case 0:
        return enter_pgc(n, NAV_FP, 0, 0, 0);
    case 1:
        if (!(pgcn = menu_find(n, NAV_VMGM, 0, l->a2)))
            break;
        return enter_pgc(n, NAV_VMGM, 0, pgcn, 0);
    case 2:
        if (l->op == NAV_L_JUMPSS && l->a3)
            vts = l->a3;
        if (!(pgcn = menu_find(n, NAV_VTSM, vts, l->a2)))
            break;
        if (enter_pgc(n, NAV_VTSM, vts, pgcn, 0) < 0)
            return -1;
        if (l->op == NAV_L_JUMPSS && l->a4)
            n->vts_ttn = l->a4;
        return 0;
    case 3:
        return enter_pgc(n, NAV_VMGM, 0, l->a2, 0);
    }
    fail(n, "no %s menu %d (vts %d)", l->a1 == 1 ? "VMGM" : "VTSM", l->a2, vts);
    return -1;
}

/* Follows a transfer of control. Returns 0, or -1 when its target does not exist. */
static int apply(dvd_nav *n, const nav_link *l)
{
    int pg = pg_of(n, n->cell), vtsn, vts_ttn;

    switch (l->op) {
    case NAV_L_TOPCELL:
        set_cell(n, n->cell);
        n->state = ST_PLAY;
        return 0;
    case NAV_L_NEXTCELL:
        if (n->cell + 1 >= n->ncells) {
            n->state = ST_POST;
            return 0;
        }
        set_cell(n, n->cell + 1);
        n->state = ST_PLAY;
        return 0;
    case NAV_L_PREVCELL:
        set_cell(n, n->cell > 0 ? n->cell - 1 : 0);
        n->state = ST_PLAY;
        return 0;
    case NAV_L_TOPPG:
    case NAV_L_NEXTPG:
    case NAV_L_PREVPG:
        pg += l->op == NAV_L_NEXTPG ? 1 : l->op == NAV_L_PREVPG ? -1 : 0;
        if (pg > n->nprog) {
            n->state = ST_POST;
            return 0;
        }
        set_cell(n, pg >= 1 ? n->prog[pg - 1] : 0);
        n->state = ST_PLAY;
        return 0;
    case NAV_L_TOPPGC: return enter_pgc(n, n->dom, n->vtsn, n->pgcn, 0);
    case NAV_L_NEXTPGC: return link_pgc_field(n, 0x9C);
    case NAV_L_PREVPGC: return link_pgc_field(n, 0x9E);
    case NAV_L_GOUPPGC: return link_pgc_field(n, 0xA0);
    case NAV_L_TAILPGC:
        n->state = ST_POST;
        return 0;
    case NAV_L_RSM:
        if (!n->rsm.valid) {
            fail(n, "RSM without a resume point");
            return -1;
        }
        if (enter_pgc(n, NAV_VTST, n->rsm.vtsn, n->rsm.pgcn, 0) < 0)
            return -1;
        n->vts_ttn = n->rsm.vts_ttn;
        n->ttn = n->rsm.ttn;
        set_cell(n, n->rsm.cell < n->ncells ? n->rsm.cell : 0);
        n->start_ms = n->rsm.ms;
        n->state = n->rsm.state;
        if (!l->hl_bn)
            n->sprm[8] = n->rsm.hl;
        tracef(n, "resume at cell %d, %u ms", n->cell, n->start_ms);
        return 0;
    case NAV_L_PGCN:
        return enter_pgc(n, n->dom, n->vtsn, l->a1, 0);
    case NAV_L_PTTN: {
        ifo *f = vts_get(n, n->vtsn);
        uint32_t s;
        int count;
        if (n->dom != NAV_VTST || !f || ptt_entries(f, n->vts_ttn, &s, &count) < 0 || l->a1 < 1 || l->a1 > count) {
            fail(n, "LinkPTTN %d outside a title's chapters", l->a1);
            return -1;
        }
        if (be16(f->p + s + 4 * (uint32_t)(l->a1 - 1)) != n->pgcn)
            return jump_title(n, n->vtsn, n->vts_ttn, l->a1);
        pg = be16(f->p + s + 4 * (uint32_t)(l->a1 - 1) + 2);
        set_cell(n, pg >= 1 && pg <= n->nprog ? n->prog[pg - 1] : 0);
        n->state = ST_PLAY;
        return 0;
    }
    case NAV_L_PGN:
        if (l->a1 < 1 || l->a1 > n->nprog) {
            fail(n, "LinkPGN %d: the PGC has %d programs", l->a1, n->nprog);
            return -1;
        }
        set_cell(n, n->prog[l->a1 - 1]);
        n->state = ST_PLAY;
        return 0;
    case NAV_L_CN:
        if (l->a1 < 1 || l->a1 > n->pg.ncells) {
            fail(n, "LinkCN %d: the PGC has %d cells", l->a1, n->pg.ncells);
            return -1;
        }
        set_cell(n, n->idx_of[l->a1]);
        n->state = ST_PLAY;
        return 0;
    case NAV_L_EXIT:
        n->state = ST_STOP;
        return 0;
    case NAV_L_JUMPTT:
        if (tt_lookup(n, l->a1, &vtsn, &vts_ttn) < 0) {
            fail(n, "JumpTT %d: no such title", l->a1);
            return -1;
        }
        return jump_title(n, vtsn, vts_ttn, 1);
    case NAV_L_JUMPVTS_TT:
        return jump_title(n, n->vtsn, l->a1, 1);
    case NAV_L_JUMPVTS_PTT:
        return jump_title(n, n->vtsn, l->a1, l->a2);
    case NAV_L_CALLSS:
        save_resume(n, l->a3);
        return jump_ss(n, l);
    case NAV_L_JUMPSS:
        return jump_ss(n, l);
    default:
        return 0;
    }
}

/* ---- API ---- */

static void reset(dvd_nav *n)
{
    memset(n->gprm, 0, sizeof n->gprm);
    memset(n->sprm, 0, sizeof n->sprm);
    n->counter = 0;
    n->rng = 0x2545F491u;
    n->sprm[0] = 'e' << 8 | 'n';      /* menu language */
    n->sprm[1] = 0;                   /* audio stream */
    n->sprm[2] = 62;                  /* subpicture: none, not shown */
    n->sprm[3] = 1;                   /* angle */
    n->sprm[4] = 1;
    n->sprm[5] = 1;
    n->sprm[7] = 1;
    n->sprm[8] = 1 << 10;             /* button 1 */
    n->sprm[13] = 15;                 /* no parental level */
    n->sprm[14] = 3 << 10;            /* 16:9 display, normal mode */
    n->sprm[15] = 0x4000 | 0x1000 | 0x0800;   /* AC-3, MPEG, DTS (LPCM is always there) */
    n->sprm[16] = 'e' << 8 | 'n';     /* audio language */
    n->sprm[18] = 'e' << 8 | 'n';     /* subpicture language */
    n->sprm[20] = 0xFF;               /* every region */
    memset(&n->rsm, 0, sizeof n->rsm);
    n->dom = NAV_FP;
    n->vtsn = n->pgcn = n->ttn = n->vts_ttn = 0;
    n->has_pgc = 0;
    n->ncells = n->nprog = 0;
    n->cell = 0;
    n->fallback = 0;
    n->state = ST_STOP;
    n->err[0] = 0;
}

dvd_nav *dvd_nav_open_blank(void)
{
    dvd_nav *n = calloc(1, sizeof *n);
    if (n)
        reset(n);
    return n;
}

dvd_nav *dvd_nav_open(iso_volume *v)
{
    dvd_nav *n = calloc(1, sizeof *n);

    if (!n)
        return NULL;
    n->v = v;
    if (ifo_load(v, "VIDEO_TS/VIDEO_TS.IFO", "DVDVIDEO-VMG", &n->vmg) < 0) {
        free(n);
        return NULL;
    }
    n->nvts = be16(n->vmg.p + 0x3E);
    if (n->nvts > 99)
        n->nvts = 99;
    dvd_nav_start(n);
    return n;
}

/* ---- Reading the disc without playing it ---- */

static void fill(dvd_nav *n, nav_play *o);

void dvd_nav_decode(const uint8_t cmd[8], nav_ins *out)
{
    decode(cmd, out);
}

int dvd_nav_vts_count(const dvd_nav *n)
{
    return n->nvts;
}

int dvd_nav_pgc_count(dvd_nav *n, nav_domain d, int vtsn)
{
    ifo *f = dom_ifo(n, d, vtsn);
    uint32_t t = f ? pgc_table(n, f, d) : 0;
    return t ? be16(f->p + t) : 0;
}

int dvd_nav_pgc(dvd_nav *n, nav_domain d, int vtsn, int pgcn, nav_pgc *out)
{
    memset(out, 0, sizeof *out);
    n->sprm[3] = 1;
    if (enter_pgc(n, d, vtsn, pgcn, 0) < 0)
        return -1;
    fill(n, &out->play);
    out->next = be16(n->pg.g + 0x9C);
    out->prev = be16(n->pg.g + 0x9E);
    out->goup = be16(n->pg.g + 0xA0);
    out->random = n->pg.g[0xA3];
    out->vts_ttn = 0;
    if (d == NAV_VTST) {
        uint8_t cat;
        pgc_find(n, d, vtsn, pgcn, &cat);
        out->vts_ttn = cat & 0x7F;
    }
    out->pgc_cells = n->pg.ncells;
    out->cell_index = n->idx_of;
    out->cmd = n->pg.cmd;
    out->npre = n->pg.npre;
    out->npost = n->pg.npost;
    out->ncmd = n->pg.ncmd;
    return 0;
}

int dvd_nav_menu_pgc(dvd_nav *n, nav_domain d, int vtsn, int type)
{
    return menu_find(n, d, vtsn, type);
}

int dvd_nav_title(const dvd_nav *n, int ttn, int *vtsn, int *vts_ttn)
{
    return tt_lookup(n, ttn, vtsn, vts_ttn);
}

int dvd_nav_chapter(dvd_nav *n, int vtsn, int vts_ttn, int pttn, int *pgcn, int *pgn)
{
    ifo *f = vts_get(n, vtsn);
    uint32_t s;
    int count;

    if (!f || ptt_entries(f, vts_ttn, &s, &count) < 0 || pttn < 1 || pttn > count)
        return -1;
    *pgcn = be16(f->p + s + 4 * (uint32_t)(pttn - 1));
    *pgn = be16(f->p + s + 4 * (uint32_t)(pttn - 1) + 2);
    return 0;
}

struct dvd_nav_snap {
    dvd_nav n;
};

dvd_nav_snap *dvd_nav_save(const dvd_nav *n)
{
    dvd_nav_snap *s = malloc(sizeof *s);
    if (s)
        s->n = *n;
    return s;
}

/* The IFOs stay as they are: one loaded after the save is kept, and the current PGC points
   into IFOs that the machine never unloads. */
void dvd_nav_restore(dvd_nav *n, const dvd_nav_snap *s)
{
    dvd_nav keep = *n;

    *n = s->n;
    n->vmg = keep.vmg;
    memcpy(n->vts, keep.vts, sizeof n->vts);
    memcpy(n->vts_bad, keep.vts_bad, sizeof n->vts_bad);
    n->trace = keep.trace;
    n->trace_user = keep.trace_user;
}

void dvd_nav_close(dvd_nav *n)
{
    if (!n)
        return;
    free(n->vmg.p);
    for (int i = 0; i < 100; i++)
        free(n->vts[i].p);
    free(n);
}

void dvd_nav_start(dvd_nav *n)
{
    reset(n);
    if (!n->vmg.p)
        return;
    n->budget = MAX_INSTR;
    if (pgc_find(n, NAV_FP, 0, 0, NULL) && enter_pgc(n, NAV_FP, 0, 0, 0) == 0)
        return;
    n->state = ST_END;                /* no First Play PGC: the fallback picks a menu or title */
}

static void fill(dvd_nav *n, nav_play *o)
{
    static const uint16_t widths[4] = { 720, 704, 352, 352 };
    const ifo *f = n->f;
    const uint8_t *g = n->pg.g;
    uint32_t base = n->dom == NAV_VTST ? 0x200 : 0x100;
    const uint8_t *a = f->p + base;
    int naudio = be16(f->p + base + 2), nsubp = be16(f->p + base + 0x54);

    memset(o, 0, sizeof *o);
    o->domain = n->dom;
    o->vtsn = n->dom == NAV_VTSM || n->dom == NAV_VTST ? n->vtsn : 0;
    o->ttn = n->dom == NAV_VTST ? n->ttn : 0;
    o->pgcn = n->pgcn;
    if (n->has_pgc)
        build_cells(n);
    o->ncells = n->ncells;
    o->cells = n->cells;
    o->start_cell = n->cell;
    o->start_ms = n->start_ms;
    o->nprograms = n->nprog;
    o->program_cell = n->prog;
    o->pgc_still = g[0xA2];
    o->uops = be32(g + 8);
    o->angles = 1;
    if (n->dom == NAV_VTST && n->ttn) {
        uint32_t tt = be32(n->vmg.p + 0xC4) * SECTOR, e = tt + 8 + 12 * (uint32_t)(n->ttn - 1);
        if (in(&n->vmg, e, 12)) {
            if (n->vmg.p[e] & 1)
                o->uops |= DVD_UOP_TIME_PLAY | DVD_UOP_TIME_SEARCH;
            if (n->vmg.p[e] & 2)
                o->uops |= DVD_UOP_CHAPTER_PLAY;
            o->angles = n->vmg.p[e + 1] ? n->vmg.p[e + 1] : 1;
        }
    }
    o->angle = n->sprm[3] >= 1 && n->sprm[3] <= o->angles ? n->sprm[3] : 1;
    for (int i = 0; i < 16; i++)
        o->palette[i] = be32(g + 0xA4 + 4 * i) & 0xFFFFFF;

    o->wide = (a[0] >> 2 & 3) == 3;
    o->pal = (a[0] >> 4 & 3) == 1;
    o->width = widths[a[1] >> 3 & 3];
    o->height = o->pal ? 576 : 480;
    if ((a[1] >> 3 & 3) == 3)
        o->height /= 2;

    if (naudio > 8)
        naudio = 8;
    for (int i = 0; i < 8; i++) {
        uint16_t c = be16(g + 0x0C + 2 * i);
        int sub = c >> 8 & 7;
        o->audio_id[i] = -1;
        if (!(c & 0x8000) || i >= naudio)
            continue;
        switch (f->p[base + 4 + 8 * (uint32_t)i] >> 5) {
        case 0: o->audio_id[i] = (int16_t)(0x80 + sub); break;
        case 2:
        case 3: o->audio_id[i] = (int16_t)(0xC0 + sub); break;
        case 4: o->audio_id[i] = (int16_t)(0xA0 + sub); break;
        case 6: o->audio_id[i] = (int16_t)(0x88 + sub); break;
        default: break;
        }
    }
    for (int i = 0; i < 32; i++) {
        uint32_t c = be32(g + 0x1C + 4 * i);
        o->subp_id[i] = -1;
        /* Menus often declare no subpicture attributes but carry their highlights in stream 0. */
        if ((c & 0x80000000u) && (n->dom != NAV_VTST || i < nsubp))
            o->subp_id[i] = (int16_t)(0x20 + (o->wide ? c >> 16 & 31 : c >> 24 & 31));
    }

    o->audio = o->subp = -1;
    if (n->dom == NAV_VTST && n->sprm[1] < 8 && o->audio_id[n->sprm[1]] >= 0)
        o->audio = n->sprm[1];
    for (int i = 0; i < 8 && o->audio < 0; i++)
        if (o->audio_id[i] >= 0)
            o->audio = i;
    if (n->dom == NAV_VTST) {
        int s = n->sprm[2] & 63;
        if (s < 32 && o->subp_id[s] >= 0)
            o->subp = s;
    } else {
        for (int i = 0; i < 32 && o->subp < 0; i++)
            if (o->subp_id[i] >= 0)
                o->subp = i;
    }
    o->subp_shown = n->sprm[2] >> 6 & 1;
}

void dvd_nav_seed(dvd_nav *n, uint32_t seed)
{
    n->rng = seed ? seed : 0x2545F491u;     /* xorshift never leaves 0 */
}

int dvd_nav_play(dvd_nav *n, nav_play *out)
{
    char w[48];
    nav_link l;
    int r;

    if (!n->vmg.p)
        return 0;
    n->budget = MAX_INSTR;
    for (int hops = 0; hops < MAX_HOPS; hops++) {
        switch (n->state) {
        case ST_STOP:
            tracef(n, "stop");
            return 0;
        case ST_PLAY:
            if (n->ncells == 0) {
                n->state = ST_POST;
                continue;
            }
            if (n->cell >= n->ncells)
                n->cell = 0;
            fill(n, out);
            n->entered = 0;
            return 1;
        case ST_PRE:
        case ST_POST:
            where(n, w, sizeof w, n->state == ST_PRE ? "pre" : "post");
            n->ctx = n->state == ST_PRE ? CTX_PRE : CTX_POST;
            r = n->state == ST_PRE ? run(n, n->pg.cmd, n->pg.npre, w, &l)
                                   : run(n, n->pg.cmd ? n->pg.cmd + 8 * n->pg.npre : NULL, n->pg.npost, w, &l);
            if (r == 1)                 /* a CallSS keeps the resume point by this context */
                r = apply(n, &l) < 0 ? -1 : 1;
            n->ctx = CTX_NONE;
            if (r < 0)
                return -1;
            if (r == 1)
                continue;
            if (n->state == ST_PRE)
                n->state = n->ncells ? ST_PLAY : ST_POST;
            else
                n->state = ST_END;
            continue;
        case ST_END:
            if (n->has_pgc && n->dom != NAV_FP && be16(n->pg.g + 0x9C)) {
                if (enter_pgc(n, n->dom, n->vtsn, be16(n->pg.g + 0x9C), 0) < 0)
                    return -1;
                continue;
            }
            if (n->dom == NAV_FP && !n->fallback) {
                int pgcn = menu_find(n, NAV_VMGM, 0, 2), t;
                n->fallback = 1;
                if (pgcn) {
                    tracef(n, "First Play went nowhere: title menu");
                    if (enter_pgc(n, NAV_VMGM, 0, pgcn, 0) < 0)
                        return -1;
                    continue;
                }
                if ((t = longest_title(n)) > 0) {
                    int vtsn, vts_ttn;
                    tracef(n, "First Play went nowhere: longest title %d", t);
                    if (tt_lookup(n, t, &vtsn, &vts_ttn) < 0 || jump_title(n, vtsn, vts_ttn, 1) < 0)
                        return -1;
                    continue;
                }
            }
            n->state = ST_STOP;
            continue;
        default:
            n->state = ST_STOP;
            continue;
        }
    }
    fail(n, "more than %d PGCs entered without one to play", MAX_HOPS);
    return -1;
}

int dvd_nav_cell_done(dvd_nav *n, int cell, int *next_cell)
{
    char w[64];
    nav_link l;
    int c, r;

    *next_cell = -1;
    if (n->state != ST_PLAY || cell < 0 || cell >= n->ncells)
        return 0;
    n->budget = MAX_INSTR;
    n->cell = cell;
    c = n->cells[cell].cmd;
    if (c && c <= n->pg.ncmd) {
        snprintf(w, sizeof w, "cell %d command", cell);
        n->ctx = CTX_CELL;
        n->entered = 0;
        r = run(n, n->pg.cmd + 8 * (n->pg.npre + n->pg.npost + c - 1), 1, w, &l);
        if (r == 1)
            r = apply(n, &l) < 0 ? -1 : 1;
        n->ctx = CTX_NONE;
        if (r < 0)
            return -1;
        if (r == 1) {
            if (n->state == ST_PLAY && !n->entered) {
                *next_cell = n->cell;
                return 1;
            }
            return 0;
        }
    }
    if (n->pg.g[0xA3] && n->nprog > 1) {
        /* random or shuffle: at the end of a program, another one, until the count is played */
        int pg = 0;
        while (pg + 1 < n->nprog && n->prog[pg + 1] <= cell)
            pg++;
        int end = pg + 1 < n->nprog ? n->prog[pg + 1] : n->ncells;
        if (cell + 1 >= end) {
            if (n->rnd_left <= 0)
                return 2;
            n->rnd_left--;
            set_cell(n, n->prog[pick_program(n)]);
            *next_cell = n->cell;
            return 1;
        }
    }
    if (cell + 1 < n->ncells) {
        set_cell(n, cell + 1);
        *next_cell = cell + 1;
        return 1;
    }
    return 2;
}

int dvd_nav_pgc_done(dvd_nav *n)
{
    if (n->state == ST_PLAY)
        n->state = ST_POST;
    return 0;
}

int dvd_nav_button(dvd_nav *n, const uint8_t cmd[8], int button, int *next_cell)
{
    char w[32];
    nav_link l;
    int r;

    *next_cell = -1;
    n->budget = MAX_INSTR;
    n->sprm[8] = (uint16_t)(button << 10);
    snprintf(w, sizeof w, "button %d", button);
    n->ctx = CTX_BUTTON;
    n->entered = 0;
    r = run(n, cmd, 1, w, &l);
    n->ctx = CTX_NONE;
    if (r < 0)
        return -1;
    if (r == 0 || apply(n, &l) < 0)
        return 0;
    if (n->state == ST_PLAY && !n->entered) {
        *next_cell = n->cell;
        return 2;
    }
    return 1;
}

int dvd_nav_menu(dvd_nav *n, int menu)
{
    nav_link l;
    int pgcn;

    if (!n->vmg.p || menu < 2 || menu > 7)
        return 0;
    pgcn = menu == 2 ? menu_find(n, NAV_VMGM, 0, 2) : n->vtsn ? menu_find(n, NAV_VTSM, n->vtsn, menu) : 0;
    if (!pgcn)
        return 0;
    memset(&l, 0, sizeof l);
    l.op = n->dom == NAV_VTST ? NAV_L_CALLSS : NAV_L_JUMPSS;
    l.a1 = menu == 2 ? 1 : 2;
    l.a2 = menu;
    tracef(n, "menu key %d", menu);
    n->budget = MAX_INSTR;
    return apply(n, &l) == 0;
}

int dvd_nav_resume(dvd_nav *n)
{
    nav_link l;

    if (!n->rsm.valid || n->dom == NAV_VTST)
        return 0;
    memset(&l, 0, sizeof l);
    l.op = NAV_L_RSM;
    return apply(n, &l) == 0;
}

void dvd_nav_set_position(dvd_nav *n, int cell, uint32_t ms_in_cell)
{
    if (cell >= 0 && cell < n->ncells && cell != n->cell) {
        n->cell = cell;
        update_title_regs(n);
    }
    n->pos_ms = ms_in_cell;
}

void dvd_nav_set_angle(dvd_nav *n, int angle, int cell, uint32_t ms_in_cell)
{
    if (angle < 1 || angle > 9)
        return;
    n->sprm[3] = (uint16_t)angle;
    if (n->state == ST_PLAY && cell >= 0 && cell < n->ncells) {
        n->cell = cell;
        n->start_ms = ms_in_cell;
        n->pos_ms = ms_in_cell;
        update_title_regs(n);
    }
}

void dvd_nav_set_streams(dvd_nav *n, int audio, int subp)
{
    if (audio >= 0 && audio < 8)
        n->sprm[1] = (uint16_t)audio;
    if (subp >= 0 && subp < 32)
        n->sprm[2] = (uint16_t)(subp | 0x40);
    else if (subp == -1)
        n->sprm[2] &= (uint16_t)~0x40;
}

int dvd_nav_tick(dvd_nav *n, int seconds)
{
    if (seconds <= 0)
        return 0;
    for (int i = 0; i < 16; i++)
        if (n->counter >> i & 1)
            n->gprm[i] = (uint16_t)(n->gprm[i] + seconds);
    if (n->sprm[9] == 0)
        return 0;
    if (n->sprm[9] > seconds) {
        n->sprm[9] = (uint16_t)(n->sprm[9] - seconds);
        return 0;
    }
    n->sprm[9] = 0;
    if (n->dom != NAV_VTST || !n->sprm[10])
        return 0;
    tracef(n, "navigation timer: PGC %d", n->sprm[10]);
    n->budget = MAX_INSTR;
    return enter_pgc(n, NAV_VTST, n->vtsn, n->sprm[10], 0) == 0;
}

uint16_t dvd_nav_sprm(const dvd_nav *n, int i)
{
    return i >= 0 && i < 24 ? n->sprm[i] : 0;
}

void dvd_nav_set_button(dvd_nav *n, int button)
{
    n->sprm[8] = (uint16_t)(button << 10);
}

const char *dvd_nav_error(const dvd_nav *n)
{
    return n->err;
}

void dvd_nav_set_trace(dvd_nav *n, void (*fn)(void *user, const char *line), void *user)
{
    n->trace = fn;
    n->trace_user = user;
}

static int dump_pgc(dvd_nav *n, const ifo *f, uint32_t off, const char *name)
{
    static const char *parts[3] = { "pre", "post", "cell" };
    pgc_view pg;
    int bad = 0;

    if (!off || pgc_parse(f, off, &pg) < 0) {
        tracef(n, "%s: damaged", name);
        return 1;
    }
    tracef(n, "%s: %d cells, next %d prev %d goup %d, still %d", name, pg.ncells, be16(pg.g + 0x9C), be16(pg.g + 0x9E),
           be16(pg.g + 0xA0), pg.g[0xA2]);
    for (int part = 0, i = 0; part < 3; part++) {
        int count = part == 0 ? pg.npre : part == 1 ? pg.npost : pg.ncmd;
        for (int k = 0; k < count; k++, i++) {
            char text[160];
            if (dvd_nav_disasm(pg.cmd + 8 * i, text, sizeof text) < 0)
                bad++;
            tracef(n, "  %s %d: %s", parts[part], k + 1, text);
        }
    }
    return bad;
}

int dvd_nav_dump(dvd_nav *n)
{
    char name[48];
    int bad = 0;

    if (!n->vmg.p)
        return 0;
    if (pgc_find(n, NAV_FP, 0, 0, NULL))
        bad += dump_pgc(n, &n->vmg, pgc_find(n, NAV_FP, 0, 0, NULL), "FP");
    for (int vtsn = 0; vtsn <= n->nvts; vtsn++) {
        for (int d = vtsn ? NAV_VTSM : NAV_VMGM; d <= (vtsn ? NAV_VTST : NAV_VMGM); d++) {
            ifo *f = dom_ifo(n, (nav_domain)d, vtsn);
            uint32_t t = f ? pgc_table(n, f, (nav_domain)d) : 0;
            for (int pgcn = 1; t && pgcn <= be16(f->p + t); pgcn++) {
                uint8_t cat;
                uint32_t off = pgc_find(n, (nav_domain)d, vtsn, pgcn, &cat);
                snprintf(name, sizeof name, "%s %d pgc %d (category 0x%02X)", dom_name((nav_domain)d), vtsn, pgcn, cat);
                bad += dump_pgc(n, f, off, name);
            }
        }
    }
    return bad;
}

int dvd_nav_eval(dvd_nav *n, const uint8_t cmd[8], nav_link *out)
{
    ins I;

    memset(out, 0, sizeof *out);
    decode(cmd, &I);
    if (I.bad)
        return -1;
    return exec(n, &I, out);
}

uint16_t dvd_nav_gprm(const dvd_nav *n, int i)
{
    return i >= 0 && i < 16 ? n->gprm[i] : 0;
}

void dvd_nav_set_gprm(dvd_nav *n, int i, uint16_t value)
{
    if (i >= 0 && i < 16)
        n->gprm[i] = value;
}

/* The DVD player inside a converted UMD's menu script. It follows src/core/dvd_nav.c step by
   step; dvd2umd writes the disc's program chains, commands and pages before it (menus.c), and
   compiles both with jsc.c. docs/plan/dvd-to-umd.md, Phase 8.

   Tables from menus.c:
     FP        the First Play chain; PG the chains, menus and titles in one list: functions that
               return the chain
     BM CM     first index and count of the disc menu's [0] and each title set's menu chains
     BT CT     the same for the title chains; NV title sets; LT the longest title
     ME        entry chain of each menu type (2 title, 3 root, ... 7), by title set, [0] the disc's
     TT        title set and title number in it, for each title of the disc
     PT        chapters: PT[set][title - 1] = [chain, program, chain, program, ...]
     PI        pages: [buttons, forced first button, delay, commands, normal pictures, [moves]]
   A chain: [next, previous, go up, still, title in set, cells with angles, [programs],
     [cell numbers], [cells], pre, post, cell commands, [audio tracks], [subtitle tracks], long]
   A cell, 8 numbers: UMD title, chapter, still, command, page, last cell of its UMD title,
     milliseconds to hold it, flags (1 hold the picture, 2 menu video) */

var g = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
var s = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
var cn = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
var D = 0, V = 0, N = 0, TN = 0, VT = 0;      /* domain (0 FP, 1 VMGM, 2 VTSM, 3 VTST), title set, chain, title */
var P = 0, C = 0, nc = 0, cell = 0;
var st = 4, ctx = 0, fb = 0;                  /* 0 pre commands, 1 play, 2 post commands, 3 end, 4 stopped */
var lop = 0, l1 = 0, l2 = 0, l3 = 0, l4 = 0, lh = 0;
var R = [0, 0, 0, 0, 0, 0, 0, 0, 0];          /* resume: valid, set, title in set, title, chain, cell, state, highlight, film */
var rn = 0;
var pt = 0, pc = 0, on = 0, hold = 0, mm = 0; /* the UMD title playing, its chapter, first picture seen, ... */
var pg = -1, W = 0, hb = 0;                   /* the page open, its widget, the button lit */
var K = 0, cv = 0;                            /* the cover page, and whether it is open */
var tm = -1, tl = -1, rs = 0x2545F491, dbg = 0;

function L(o, a, b, c, d, h) {
    lop = o; l1 = a; l2 = b; l3 = c; l4 = d; lh = h;
    if (h) s[8] = h * 1024;
    return o != 0 ? 1 : 0;
}

/* the DVD's 16-bit arithmetic */
function ad(a, b) { a = a + b; return a > 65535 ? 65535 : a; }
function su(a, b) { return a > b ? a - b : 0; }
function mu(a, b) { if (a != 0 && b > 65535 / a) return 65535; return a * b; }
function dv(a, b) { return b ? a / b : 65535; }
function md(a, b) { return b ? a % b : a; }
function rd(v) {
    if (!v) return 0;
    rs = rs ^ (rs << 13);
    rs = rs ^ ((rs >> 17) & 0x7FFF);
    rs = rs ^ (rs << 5);
    return 1 + (rs & 0x7FFFFFFF) % v;
}

/* ---- chains ---- */

function rec(d, v, n) {
    if (n < 1) return 0;
    if (d == 1) v = 0;
    else if (v < 1 || v > NV) return 0;
    if (d == 3) return n > CT[v] ? 0 : PG[BT[v] + n - 1];
    return n > CM[v] ? 0 : PG[BM[v] + n - 1];
}

function ttnOf(v, t) {
    var i;
    for (i = 0; i < TT.length; i = i + 2)
        if (TT[i] == v && TT[i + 1] == t) return i / 2 + 1;
    return 0;
}

function regs() {
    var i, k = 0, e, b = 0, bp = 0;
    if (D != 3) return;
    s[4] = TN; s[5] = VT; s[6] = N;
    e = P[6];
    for (i = 0; i < e.length; i++) if (e[i] <= cell) k = i + 1;
    if (VT < 1 || VT > PT[V].length) return;
    e = PT[V][VT - 1];
    for (i = 0; i < e.length; i = i + 2)
        if (e[i] == N && e[i + 1] <= k && e[i + 1] >= bp) { b = i / 2 + 1; bp = e[i + 1]; }
    if (b) s[7] = b;
}

function setCell(c) { cell = c; regs(); }

function enter(d, v, n, p) {
    var r = d == 0 ? FP : rec(d, v, n);
    if (!r) return -1;
    D = d;
    if (d >= 2) V = v;
    r = r();
    N = n; P = r; C = r[8]; nc = C.length / 8;
    if (d == 3 && r[4]) { VT = r[4]; TN = ttnOf(v, VT); }
    st = 0; rn = 0;
    if (p >= 1 && p <= r[6].length) setCell(r[6][p - 1]);
    else setCell(0);
    return 0;
}

function chapter(v, t, p) {
    var e;
    if (v < 1 || v > NV || t < 1 || t > PT[v].length) return -1;
    e = PT[v][t - 1];
    if (p < 1 || p * 2 > e.length) return -1;
    if (enter(3, v, e[p * 2 - 2], e[p * 2 - 1]) < 0) return -1;
    VT = t; TN = ttnOf(v, t);
    regs();
    return 0;
}

function title(t) {
    if (t < 1 || t * 2 > TT.length) return -1;
    return chapter(TT[t * 2 - 2], TT[t * 2 - 1], 1);
}

/* ---- links ---- */

function save(c, film) {
    if (D != 3) return;
    R = [1, V, VT, TN, N, cell, 1, s[8], 0];
    if (c >= 1 && c <= P[5]) R[5] = P[7][c];
    else if (ctx == 1) R[6] = 0;
    else if (ctx == 2) R[6] = 3;
    else if (ctx == 3) { if (cell + 1 < nc) R[5] = cell + 1; else R[6] = 2; }
    else R[8] = film;
}

function menuPgc(v, t) {
    if (v < 0 || v > NV) return 0;
    return ME[v][t];
}

function jumpSS(call) {
    var v = V, n;
    if (l1 == 0) return enter(0, 0, 0, 0);
    if (l1 == 1) {
        n = menuPgc(0, l2);
        return n ? enter(1, 0, n, 0) : -1;
    }
    if (l1 == 3) return enter(1, 0, l2, 0);
    if (!call && l3) v = l3;
    if (v < 1) return -1;
    n = menuPgc(v, l2);
    if (!n) return -1;
    n = l4;
    if (enter(2, v, menuPgc(v, l2), 0) < 0) return -1;
    if (!call && n) VT = n;
    return 0;
}

/* Follows the link that a command left in lop, l1... Returns -1 when its target is missing. */
function apply() {
    var o = lop, k = 0, i, e = P[6], a = l1, h = lh;
    if (o <= 7) {
        if (o == 1) { setCell(cell); st = 1; return 0; }
        if (o == 2) { if (cell + 1 >= nc) st = 2; else { setCell(cell + 1); st = 1; } return 0; }
        if (o == 3) { setCell(cell > 0 ? cell - 1 : 0); st = 1; return 0; }
        for (i = 0; i < e.length; i++) if (e[i] <= cell) k = i + 1;
        if (o == 5) k = k + 1;
        if (o == 6) k = k - 1;
        if (o == 7) return enter(D, V, N, 0);
        if (k > e.length) { st = 2; return 0; }
        setCell(k >= 1 ? e[k - 1] : 0);
        st = 1;
        return 0;
    }
    if (o == 8 || o == 9 || o == 10) return P[o - 8] ? enter(D, V, P[o - 8], 0) : -1;
    if (o == 11) { st = 2; return 0; }
    if (o == 12) {
        if (!R[0]) return -1;
        if (enter(3, R[1], R[4], 0) < 0) return -1;
        VT = R[2]; TN = R[3];
        setCell(R[5] < nc ? R[5] : 0);
        st = R[6];
        rn = R[8];
        if (!h) s[8] = R[7];
        return 0;
    }
    if (o == 13) return enter(D, V, a, 0);
    if (o == 14) {
        if (D != 3 || VT < 1 || VT > PT[V].length) return -1;
        e = PT[V][VT - 1];
        if (a < 1 || a * 2 > e.length) return -1;
        if (e[a * 2 - 2] != N) return chapter(V, VT, a);
        k = e[a * 2 - 1];
        if (k >= 1 && k <= P[6].length) setCell(P[6][k - 1]);
        else setCell(0);
        st = 1;
        return 0;
    }
    if (o == 15) { if (a < 1 || a > e.length) return -1; setCell(e[a - 1]); st = 1; return 0; }
    if (o == 16) { if (a < 1 || a > P[5]) return -1; setCell(P[7][a]); st = 1; return 0; }
    if (o == 17) { st = 4; return 0; }
    if (o == 18) return title(a);
    if (o == 19) return chapter(V, a, 1);
    if (o == 20) return chapter(V, a, l2);
    if (o == 21) return jumpSS(0);
    if (o == 22) { save(l3, 0); return jumpSS(1); }
    return 0;
}

/* Runs commands until there is a cell to play. */
function nav() {
    var h = 0, r;
    while (h < 64) {
        h++;
        if (st == 1) {
            if (nc == 0) { st = 2; continue; }
            if (cell >= nc) cell = 0;
            play();
            return;
        }
        if (st == 0 || st == 2) {
            ctx = st == 0 ? 1 : 2;
            r = 0;
            if (st == 0) { if (P[9]) r = P[9](); }
            else if (P[10]) r = P[10]();
            if (r) {
                r = apply();
                ctx = 0;
                if (r < 0) break;
                continue;
            }
            ctx = 0;
            if (st == 0) st = nc ? 1 : 2; else st = 3;
            continue;
        }
        if (st == 3) {
            if (D != 0 && P[0]) {
                if (enter(D, V, P[0], 0) < 0) break;
                continue;
            }
            if (D == 0 && !fb) {
                fb = 1;
                if (ME[0][2]) { if (enter(1, 0, ME[0][2], 0) < 0) break; continue; }
                if (LT) { if (title(LT) < 0) break; continue; }
            }
        }
        break;
    }
    stop();
}

function trace() {
    var i, a = "DVD play " + D + " " + V + " " + N + " " + cell;
    writeln(a);
    a = "DVD g";
    for (i = 0; i < 16; i++) a = a + " " + g[i];
    writeln(a);
    a = "DVD s";
    for (i = 0; i < 16; i++) a = a + " " + s[i];
    writeln(a);
}

function stop() {
    if (dbg) writeln("DVD stop");
    st = 4;
    clearTimers();
    uncover();
    closePage();
    movieplayer.stop();
    controller.end();
}

/* ---- streams ---- */

function aud() {
    var a = P[12], i;
    if (s[1] < a.length && a[s[1]] >= 0) return a[s[1]];
    for (i = 0; i < a.length; i++) if (a[i] >= 0) return a[i];
    return 0;
}

function sub() {
    var a = P[13], n = s[2] & 63;
    if (n * 2 >= a.length) return -1;
    return (s[2] & 64) != 0 ? a[n * 2] : a[n * 2 + 1];
}

function streams() {
    var u = sub();
    movieplayer.changeAudioStream(0xBD00 + aud());
    if (u >= 0) { movieplayer.changeSubtitleStream(0xBD80 + u); movieplayer.turnOnSubtitle(); }
    else movieplayer.turnOffSubtitle();
}

/* What the viewer chose in the player's own panel while a title played, back to the registers. */
function sync() {
    var i, k, x, a = P[12], b = P[13];
    if (D != 3 || mm) return;
    i = movieplayer.getPlayerStatus();
    if (i.playListNumber != pt) return;
    x = i.audioNumber - 0xBD00;
    if (x >= 0 && x != aud())
        for (k = 0; k < a.length; k++) if (a[k] == x) { s[1] = k; break; }
    k = sub();
    if (i.subtitleFlag) {
        x = i.subtitleNumber - 0xBD80;
        if (x != k)
            for (k = 0; k < b.length; k++)
                if (b[k] == x) { s[2] = (k & 1) != 0 ? k / 2 : 64 + k / 2; break; }
    } else if (k >= 0) s[2] = s[2] & 63;
}

/* ---- playback ---- */

function clearTimers() {
    if (tm != -1) { timer.clearInterval(tm); tm = -1; }
    if (tl != -1) { timer.clearInterval(tl); tl = -1; }
}

function play() {
    var i, k = cell * 8, t = C[k], p = C[k + 4], f = C[k + 7], a = 0, u = -1;
    clearTimers();
    if (dbg) trace();
    if (pg != -1 && p != pg) closePage();
    if (t == 0) { done(); return; }
    if ((f & 2) == 0) uncover();
    pt = t; pc = C[k + 1]; hold = f & 1; mm = f >> 1; on = 0;
    if (D == 3) { a = aud(); u = sub(); }
    if (rn) {
        rn = 0;
        /* the player keeps one place, which can be another title's */
        i = movieplayer.getResumeInfo();
        if (i != undefined && i.playListNumber == t && movieplayer.resume() == 0) { streams(); return; }
    }
    if (mm && pg == -1) cover();
    movieplayer.play(hold, mm, t, pc, 0xE000, 0xBD00 + a, 1, 0xBD80 + (u < 0 ? 0 : u), u < 0 ? 0 : 1);
}

/* The cell that a chapter of the UMD title starts with. */
function seek(c) {
    var k, e = C[cell * 8 + 5];
    pc = c;
    for (k = 0; k < nc; k++)
        if (C[k * 8] == pt && C[k * 8 + 1] == c && C[k * 8 + 5] == e) { setCell(k); return; }
}

/* A PSP's chapter event has no playListNumber. */
function onCh(i) {
    var t = i.playListNumber;
    if (t == undefined) t = movieplayer.getPlayerStatus().playListNumber;
    if (t != pt || st != 1) return;
    if (on && (hold || i.chapterNumber == pc)) return;
    on = 1;
    if (i.chapterNumber != pc) seek(i.chapterNumber);
    ready();
}

/* The cell's picture is out: its buttons, and the end of its still time. */
function ready() {
    var k = cell * 8, p = C[k + 4];
    clearTimers();
    uncover();
    if (p < 0) closePage();
    else if (pg != p && PI[p][2] > 0) tl = timer.setInterval(later, PI[p][2]);
    else openPage(p);
    if (hold && C[k + 6] > 0) tm = timer.setInterval(held, C[k + 6]);
}

function later() {
    timer.clearInterval(tl); tl = -1;
    openPage(C[cell * 8 + 4]);
}

function held() {
    timer.clearInterval(tm); tm = -1;
    done();
}

function onEnd(i) {
    if (i.playListNumber != pt || st != 1 || hold) return;
    sync();
    setCell(C[cell * 8 + 5]);
    done();
}

/* The cell has played, with its still time. */
function done() {
    var c = C[cell * 8 + 3], r;
    clearTimers();
    if (c) {
        ctx = 3;
        r = P[11](c);
        if (r) {
            r = apply();
            ctx = 0;
            if (r < 0) stop(); else nav();
            return;
        }
        ctx = 0;
    }
    if (cell + 1 < nc) { setCell(cell + 1); play(); return; }
    st = 2;
    nav();
}

/* ---- buttons ---- */

function lit(n, a) {
    var c = W.root.children, x = PI[pg];
    c[n - 1].setColor(1, 1, 1, a);
    if (x[4]) c[x[0] * 2 + n - 1].setColor(1, 1, 1, 1 - a);
}

function focus(b) {
    s[8] = b * 1024;
    W.root.children[PI[pg][0] + b - 1].setFocus();
}

/* A menu video that loops by itself keeps its page and the button lit (a DVD would light the
   forced first button again each time); a jump to the same menu opens it anew. */
function openPage(p) {
    var b = s[8] >> 10, x = PI[p];
    if (pg == p) {
        if (b != hb && b >= 1 && b <= x[0]) focus(b);
        return;
    }
    closePage();
    pg = p; hb = 0; W = page(p);
    if (x[1]) b = x[1];
    if (b < 1 || b > x[0]) b = 1;
    W.open();
    W.activate();
    focus(b);              /* twice: a page that opens again can give the first one to the */
    focus(b);              /* button it closed with */
}

/* An empty page while a menu video starts, as Kill Bill's menus have: the screen keeps the last
   picture until the new one is out, and the first onChapter comes with it. */
function cover() {
    if (cv) return;
    if (!K) K = resource.pagetable.cover;
    K.open();
    K.activate();
    cv = 1;
}

function uncover() {
    if (!cv) return;
    K.close();
    cv = 0;
}

function closePage() {
    if (pg == -1) return;
    if (hb) lit(hb, 0);
    W.close();
    pg = -1; hb = 0;
}

/* focus-in of button n */
function fo(n) {
    if (pg == -1 || n > PI[pg][0]) return;
    s[8] = n * 1024;
    if (n == hb) return;
    if (hb) lit(hb, 0);
    lit(n, 1);
    hb = n;
}

/* a direction key: d 0 up, 1 down, 2 left, 3 right */
function mv(d) {
    var x, t;
    if (pg == -1 || !hb) return;
    x = PI[pg];
    t = x[5][hb - 1] >> d * 6 & 63;
    if (t < 1 || t > x[0] || t == hb) return;
    focus(t);
    if ((x[5][t - 1] >> 24 & 1) != 0) press(t);
}

function press(b) {
    var r;
    if (pg == -1 || st != 1 || b > PI[pg][0]) return;
    s[8] = b * 1024;
    ctx = 4;
    r = PI[pg][3](b);
    if (r) r = apply() < 0 ? 0 : 1;
    ctx = 0;
    if (r) { closePage(); nav(); return; }
    openPage(pg);          /* a command that only sets registers, or the highlight */
}

/* The menu key: from a title the root menu, or the disc's; in a menu back to the title it was
   called from, or the root menu. */
function menuKey() {
    var n = V > 0 ? ME[V][3] : 0;
    if (st != 1) return;
    if (D == 3) {
        sync();
        if (!n && !ME[0][2]) return;
        save(0, P[14]);
        L(21, n ? 2 : 1, n ? 3 : 2, 0, 0, 0);
        if (jumpSS(1) == 0) { closePage(); nav(); }
        return;
    }
    if (R[0]) L(12, 0, 0, 0, 0, 0);
    else if (n && (D != 2 || N != n)) L(21, 2, 3, 0, 0, 0);
    else return;
    if (apply() == 0) { closePage(); nav(); }
}

/* ---- the disc ---- */

function start() {
    var i;
    for (i = 0; i < 16; i++) { g[i] = 0; cn[i] = 0; }
    for (i = 0; i < 24; i++) s[i] = 0;
    s[0] = LG; s[2] = 62; s[3] = 1; s[4] = 1; s[5] = 1; s[7] = 1; s[8] = 1024; s[13] = 15; s[14] = 3072; s[15] = 0x5800; s[16] = LG; s[18] = LG; s[20] = 0xFF;
    R[0] = 0; fb = 0; V = 0;
    /* dvd2umdcheck compares this script with src/core/dvd_nav.c: the same random numbers there,
       and the registers in the log */
    i = controller.getUserData();
    if (i != undefined && i.length == 1 && i[0] == 77) dbg = 1;
    else rs = rs ^ (Math.floor(Math.random() * 100000) * 2);
    if (TK) timer.setInterval(tick, 1000);
    enter(0, 0, 0, 0);
    nav();
}

/* Registers in counter mode, and the navigation timer. */
function tick() {
    var i;
    for (i = 0; i < 16; i++) if (cn[i]) g[i] = g[i] + 1 & 65535;
    if (s[9] == 0) return;
    s[9] = s[9] - 1;
    if (s[9] == 0 && D == 3 && s[10]) { if (enter(3, V, s[10], 0) == 0) nav(); }
}

controller.onAutoPlay = function () { start(); };
controller.onMenu = function () { menuKey(); };
/* Leaving in a film keeps the registers, to continue there. */
controller.onExit = function () {
    var a = [0], i;
    if (st == 1 && D == 3 && P[14] && mm == 0) {
        sync();
        a = [1, V, N, TN, VT, cell];
        for (i = 0; i < 16; i++) a[6 + i] = g[i];
        for (i = 0; i < 24; i++) a[22 + i] = s[i];
    }
    controller.setUserData(a);
};
controller.onContinuePlay = function () {
    var a = controller.getUserData(), i;
    if (a == undefined || a[0] != 1) { start(); return; }
    if (TK) timer.setInterval(tick, 1000);
    for (i = 0; i < 16; i++) g[i] = a[6 + i];
    for (i = 0; i < 24; i++) s[i] = a[22 + i];
    if (enter(3, a[1], a[2], 0) < 0) { start(); return; }
    TN = a[3]; VT = a[4];
    setCell(a[5]);
    st = 1; rn = 1;
    nav();
};
movieplayer.onChapter = function (i) { onCh(i); };
movieplayer.onPlayListEnd = function (i) { onEnd(i); };

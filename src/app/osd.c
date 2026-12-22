#include "osd.h"

#include "../platform/platform.h"

#include <stdio.h>
#include <string.h>

#define SCALE      2                      /* 16-pixel text and 32-pixel icons on the 960x544 Vita screen */
#define LINE       (8 * SCALE)
#define ICON       (ICON_SIZE * SCALE)
#define PANEL_W    420
#define PANEL_W_COMPACT 340
#define ROW_H      44
#define ROW_H_COMPACT 26
#define PAD        16
#define BG         RGBA(10, 14, 28, 190)
#define BG_SEL     RGBA(70, 110, 190, 230)
#define TEXT       RGBA(240, 240, 240, 255)
#define TEXT_DIM   RGBA(160, 170, 190, 255)
#define VALUE      RGBA(150, 200, 255, 255)
#define BAR_BG     RGBA(255, 255, 255, 70)
#define BAR_FG     RGBA(150, 200, 255, 255)

static uint32_t button_color(icon_id b)
{
    switch (b) {
    case ICON_BUTTON_CROSS: return COLOR_CROSS;
    case ICON_BUTTON_CIRCLE: return COLOR_CIRCLE;
    case ICON_BUTTON_TRIANGLE: return COLOR_TRIANGLE;
    case ICON_BUTTON_SQUARE: return COLOR_SQUARE;
    default: return TEXT;
    }
}

/* The keys of docs/desktop.md's table, for the buttons that hints name. */
static const char *key_name(icon_id b)
{
    switch (b) {
    case ICON_BUTTON_CROSS: return "Space";
    case ICON_BUTTON_CIRCLE: return "Esc";
    case ICON_BUTTON_TRIANGLE: return "W";
    case ICON_BUTTON_SQUARE: return "A";
    default: return NULL;
    }
}

static int key_cap(canvas *c, int x, int y, int scale, const char *key, uint32_t color)
{
    int w = canvas_text_width(key, scale) + 8 * scale, h = ICON_SIZE * scale;
    canvas_round_rect(c, x, y, w, h, 3 * scale, RGBA(20, 24, 36, 200));
    canvas_round_ring(c, x, y, w, h, 3 * scale, scale, color);
    canvas_text(c, x + 4 * scale, y + (h - 8 * scale) / 2, scale, TEXT, key);
    return w;
}

int osd_button_width(icon_id button, int scale)
{
    const char *key = plat_keyboard_ui() ? key_name(button) : NULL;
    return key ? canvas_text_width(key, scale) + 8 * scale : ICON_SIZE * scale;
}

int osd_button(canvas *c, int x, int y, int scale, icon_id button)
{
    const char *key = plat_keyboard_ui() ? key_name(button) : NULL;
    int w = osd_button_width(button, scale), h = ICON_SIZE * scale;

    if (!key) {
        canvas_icon(c, button, x, y, scale, button_color(button));
        return w;
    }
    (void)h;
    return key_cap(c, x, y, scale, key, button_color(button));   /* the key's name, in the button's colour */
}

int osd_key_width(const char *key)
{
    return canvas_text_width(key, 1) + 8;
}

int osd_draw_key_hint(canvas *c, int x, int y, const char *key, const char *text)
{
    int kw = key_cap(c, x, y, 1, key, TEXT_DIM);
    return kw + 6 + canvas_text(c, x + kw + 6, y + 4, 1, TEXT_DIM, text) + 18;
}

int osd_draw_hint(canvas *c, int x, int y, icon_id button, const char *text)
{
    int bw = osd_button(c, x, y, 1, button);
    return bw + 6 + canvas_text(c, x + bw + 6, y + 4, 1, TEXT_DIM, text) + 18;
}

int osd_draw_status(canvas *c, int right, int top, const char *clock, int battery, int charging)
{
    char pct[16] = "";
    int bw = 34, bh = 18, w, x;

    if (battery >= 0)
        snprintf(pct, sizeof(pct), "%d%%", battery);
    w = PAD + canvas_text_width(clock, SCALE) + (battery >= 0 ? 24 + canvas_text_width(pct, SCALE) + 10 + bw : 0) + PAD;
    canvas_rect(c, right - w, top, w, LINE + 24, BG);
    x = right - w + PAD;
    x += canvas_text(c, x, top + 12, SCALE, TEXT, clock);
    if (battery >= 0) {
        x += 24;
        x += canvas_text(c, x, top + 12, SCALE, TEXT, pct) + 10 + 3;
        canvas_battery(c, x, top + 12 + (LINE - bh) / 2, bw, bh, battery, charging, TEXT);
    }
    return w;
}

/* The menu panel's top: a little above the middle, or in the middle when that leaves it no room. */
static int menu_top(int h, int ch)
{
    return (ch - h) / 2 - 10 >= 0 ? (ch - h) / 2 - 10 : (ch - h) / 2;
}

int osd_visible(const osd_view *v)
{
    return v->menu_open || v->toast[0] || v->show_bar || v->show_status || v->show_options;
}

/* A menu row's height. The taller rows for a finger shrink, down to 36, so a panel of many
   rows stays between the clock box at the top and the time bar (OSD_FIT pixels). */
#define OSD_FIT 390
static int row_h(const osd_view *v)
{
    int fixed = PAD + LINE + (v->subheader[0] ? 14 : 0) + PAD + PAD + 2 * 20 + PAD, rh;

    if (v->compact)
        return ROW_H_COMPACT;
    rh = v->row_count > 0 ? (OSD_FIT - fixed) / v->row_count : ROW_H;
    return rh > ROW_H ? ROW_H : rh < 36 ? 36 : rh;
}

/* The panel's box on a cw x ch layer, and where its rows start. */
static void menu_box(const osd_view *v, int cw, int ch, int *x, int *y, int *pw, int *h, int *rows_y)
{
    int sub = v->subheader[0] != 0;

    *pw = v->compact ? PANEL_W_COMPACT : PANEL_W;
    *h = PAD + LINE + (sub ? 14 : 0) + PAD + v->row_count * row_h(v) + PAD + 2 * 20 + PAD;
    *x = cw - *pw - 24;
    *y = menu_top(*h, ch);
    *rows_y = *y + PAD + LINE + (sub ? 14 : 0) + PAD;
}

/* The width of the hint that osd_draw_hint draws for button, with its gap. */
static int hint_width(icon_id button, const char *text)
{
    return osd_button_width(button, 1) + 6 + canvas_text_width(text, 1) + 18;
}

static const char *close_hint(const osd_view *v)
{
    return v->close_hint[0] ? v->close_hint : "Close";
}

int osd_menu_hit(const osd_view *v, int w, int h, int tx, int ty, int *dir)
{
    int x, y, pw, ph, ry, rh = row_h(v), tp = v->compact ? 12 : LINE, hy, hx;

    *dir = 0;
    menu_box(v, w, h, &x, &y, &pw, &ph, &ry);
    if (!v->menu_open || tx < x || tx >= x + pw || ty < y || ty >= y + ph)
        return OSD_HIT_OUT;
    if (ty >= ry && ty < ry + v->row_count * rh) {
        int i = (ty - ry) / rh, vw = canvas_text_width_px(v->rows[i].value, tp);
        int vx = x + pw - PAD - tp - 6 - vw;

        if (tx >= vx - tp - 4)
            *dir = tx < vx + vw / 2 && !v->rows[i].opens ? -1 : 1;
        else if (v->rows[i].opens)
            *dir = 1;
        return i;
    }
    hy = ry + v->row_count * rh + PAD;
    if (ty < hy - 8)
        return OSD_HIT_PANEL;
    hx = x + PAD;
    if (v->cross_hint[0]) {
        hx += hint_width(ICON_BUTTON_CROSS, v->cross_hint);
        if (tx < hx)
            return OSD_HIT_CROSS;
    }
    return tx < hx + hint_width(ICON_BUTTON_CIRCLE, close_hint(v)) ? OSD_HIT_CLOSE : OSD_HIT_PANEL;
}

void osd_draw_menu(const osd_view *v, canvas *c)
{
    int sub = v->subheader[0] != 0, rh = row_h(v), is = v->compact ? 1 : SCALE, icon = ICON_SIZE * is;
    int tp = v->compact ? 12 : LINE;  /* the rows' text height */
    int x, y, pw, h, hx;
    char head[64];

    menu_box(v, c->w, c->h, &x, &y, &pw, &h, &hx);

    /* The disc name, cut to the panel width. */
    snprintf(head, sizeof(head), "%s", v->header[0] ? v->header : "OPTIONS");
    if ((int)strlen(head) > (pw - 2 * PAD) / LINE)
        head[(pw - 2 * PAD) / LINE] = 0;
    canvas_rect(c, x, y, pw, h, BG);
    canvas_text(c, x + PAD, y + PAD, SCALE, TEXT, head);
    if (sub) {
        char line[64];
        canvas_text_fit(line, sizeof(line), v->subheader, 1, pw - 2 * PAD);
        canvas_text(c, x + PAD, y + PAD + LINE + 4, 1, TEXT_DIM, line);
    }
    y = hx;
    for (int i = 0; i < v->row_count; i++, y += rh) {
        const osd_row *r = &v->rows[i];
        int ty = y + (rh - 4 - tp) / 2, vw = canvas_text_width_px(r->value, tp);
        int vx = x + pw - PAD - tp - 6 - vw;
        if (i == v->menu_row)
            canvas_rect(c, x + 4, y, pw - 8, rh - 4, BG_SEL);
        canvas_icon(c, r->icon, x + PAD - 4, y + (rh - 4 - icon) / 2, is, i == v->menu_row ? TEXT : TEXT_DIM);
        canvas_text_px(c, x + PAD + icon + 8, ty, tp, TEXT, r->label);
        canvas_text_px(c, vx, ty, tp, VALUE, r->value);
        if (i == v->menu_row) {
            if (!r->opens)
                canvas_text_px(c, vx - tp - 4, ty, tp, VALUE, "<");
            canvas_text_px(c, x + pw - PAD - tp, ty, tp, VALUE, ">");
        }
    }
    hx = x + PAD;
    if (v->cross_hint[0])
        hx += osd_draw_hint(c, hx, y + PAD, ICON_BUTTON_CROSS, v->cross_hint);
    osd_draw_hint(c, hx, y + PAD, ICON_BUTTON_CIRCLE, close_hint(v));
    canvas_text(c, x + PAD, y + PAD + 24, 1, TEXT_DIM,
                plat_touch_ui() ? "Tap a row: choose; tap its value: change" : "Up/Down: choose     Left/Right: change");
}

void osd_bar_area(int w, int h, int *top, int *x0, int *x1)
{
    *top = h - (PAD + ICON + 10 + 8 + PAD);
    *x0 = 32;
    *x1 = w - 32;
}

static int bar_fill(const osd_view *v, int bw)
{
    return (int)(bw * (v->progress < 0 ? 0 : v->progress > 1 ? 1 : v->progress));
}

static void draw_bar(const osd_view *v, canvas *c)
{
    int h = PAD + ICON + 10 + 8 + PAD, y = c->h - h, bw = c->w - 2 * 32;

    canvas_rect(c, 0, y, c->w, h, BG);
    canvas_icon(c, v->paused ? ICON_PAUSE : ICON_PLAY, 28, y + PAD, SCALE, TEXT);
    canvas_text(c, 28 + ICON + 12, y + PAD + (ICON - LINE) / 2, SCALE, TEXT, v->title);
    canvas_text(c, c->w - 32 - canvas_text_width(v->time_text, SCALE), y + PAD + (ICON - LINE) / 2, SCALE, TEXT,
                v->time_text);
    canvas_rect(c, 32, y + PAD + ICON + 10, bw, 8, BAR_BG);
    canvas_rect(c, 32, y + PAD + ICON + 10, bar_fill(v, bw), 8, BAR_FG);
}

#define OPTIONS_TEXT "Options"
static int options_w(void) { return canvas_text_width(OPTIONS_TEXT, SCALE) + 2 * PAD; }

int osd_options_hit(int w, int x, int y)
{
    return x >= w - 24 - options_w() - 24 && y < 24 + LINE + 24 + 24;
}

static void draw_top(const osd_view *v, canvas *c)
{
    if (v->show_options) {
        int bw = options_w();
        canvas_round_rect(c, c->w - 24 - bw, 24, bw, LINE + 24, 6, BG);
        canvas_round_ring(c, c->w - 24 - bw, 24, bw, LINE + 24, 6, 1, TEXT_DIM);
        canvas_text(c, c->w - 24 - bw + PAD, 24 + 12, SCALE, TEXT, OPTIONS_TEXT);
    }
    if (v->toast[0]) {
        int w = (v->toast_icon != ICON_NONE ? ICON + 12 : 0) + canvas_text_width(v->toast, SCALE) + 2 * PAD;
        canvas_rect(c, 24, 24, w, ICON + 16, BG);
        if (v->toast_icon != ICON_NONE)
            canvas_icon(c, v->toast_icon, 24 + PAD, 24 + 8, SCALE, TEXT);
        canvas_text(c, 24 + PAD + (v->toast_icon != ICON_NONE ? ICON + 12 : 0), 24 + 8 + (ICON - LINE) / 2, SCALE, TEXT,
                    v->toast);
    }
    if (v->show_status)
        osd_draw_status(c, c->w - 24, 24, v->clock, v->battery, v->charging);
}

void osd_draw(const osd_view *v, canvas *c)
{
    canvas_clear(c);
    draw_top(v, c);
    if (v->menu_open)
        osd_draw_menu(v, c);
    if (v->show_bar)
        draw_bar(v, c);
}

/* The OSD is drawn in three bands of rows that do not meet: the message and the clock at the
   top, the options panel, and the time bar. */
enum { BAND_TOP, BAND_MENU, BAND_BAR, BANDS };

/* The rows band b of v covers (with the text shadow), or 0 when it shows nothing. */
static int band_rows(const osd_view *v, int b, int ch, int *y0, int *y1)
{
    switch (b) {
    case BAND_TOP:
        *y0 = 24;
        *y1 = 24 + (ICON + 16 > LINE + 24 ? ICON + 16 : LINE + 24) + 2;
        return v->toast[0] || v->show_status || v->show_options;
    case BAND_MENU: {
        int x, y, pw, h, ry;
        menu_box(v, 0, ch, &x, &y, &pw, &h, &ry);
        *y0 = y;
        *y1 = y + h;
        return v->menu_open;
    }
    default:
        *y0 = ch - (PAD + ICON + 10 + 8 + PAD);
        *y1 = ch;
        return v->show_bar;
    }
}

static int band_same(const osd_view *a, const osd_view *b, int band, int cw)
{
    switch (band) {
    case BAND_TOP:
        if (strcmp(a->toast, b->toast) != 0 || (a->toast[0] && a->toast_icon != b->toast_icon) ||
            a->show_status != b->show_status || a->show_options != b->show_options)
            return 0;
        return !a->show_status ||
               (strcmp(a->clock, b->clock) == 0 && a->battery == b->battery && a->charging == b->charging);
    case BAND_MENU:
        if (a->menu_open != b->menu_open)
            return 0;
        if (!a->menu_open)
            return 1;
        return a->menu_row == b->menu_row && a->row_count == b->row_count && a->compact == b->compact && strcmp(a->header, b->header) == 0 &&
               strcmp(a->subheader, b->subheader) == 0 && strcmp(a->cross_hint, b->cross_hint) == 0 && strcmp(a->close_hint, b->close_hint) == 0 &&
               memcmp(a->rows, b->rows, sizeof(a->rows[0]) * (size_t)(a->row_count < OSD_ROWS ? a->row_count : OSD_ROWS)) == 0;
    default:
        if (a->show_bar != b->show_bar)
            return 0;
        /* The bar's fill is compared in pixels: the position moves with every picture. */
        return !a->show_bar || (a->paused == b->paused && strcmp(a->title, b->title) == 0 &&
                                strcmp(a->time_text, b->time_text) == 0 &&
                                bar_fill(a, cw - 2 * 32) == bar_fill(b, cw - 2 * 32));
    }
}

int osd_redraw(const osd_view *v, const osd_view *old, canvas *c, int *from, int *to)
{
    int lo = c->h, hi = 0, y0[BANDS][2], y1[BANDS][2], on[BANDS][2];

    *from = *to = 0;
    if (!old) {
        osd_draw(v, c);
        *to = c->h;
        return 1;
    }
    for (int b = 0; b < BANDS; b++) {
        on[b][0] = band_rows(old, b, c->h, &y0[b][0], &y1[b][0]);
        on[b][1] = band_rows(v, b, c->h, &y0[b][1], &y1[b][1]);
    }
    /* Bands that would meet (a long options list): everything again. */
    for (int b = 0; b + 1 < BANDS; b++)
        for (int k = 0; k < 2; k++)
            for (int j = 0; j < 2; j++)
                if (on[b][k] && on[b + 1][j] && y1[b][k] > y0[b + 1][j]) {
                    osd_draw(v, c);
                    *to = c->h;
                    return 1;
                }
    for (int b = 0; b < BANDS; b++) {
        if (band_same(v, old, b, c->w))
            continue;
        for (int k = 0; k < 2; k++)
            if (on[b][k]) {
                lo = y0[b][k] < lo ? y0[b][k] : lo;
                hi = y1[b][k] > hi ? y1[b][k] : hi;
            }
        if (on[b][0])
            canvas_clear_rows(c, y0[b][0], y1[b][0]);
        if (on[b][1]) {
            if (b == BAND_TOP)
                draw_top(v, c);
            else if (b == BAND_MENU)
                osd_draw_menu(v, c);
            else
                draw_bar(v, c);
        }
    }
    if (hi <= lo)
        return 0;
    *from = lo < 0 ? 0 : lo;
    *to = hi > c->h ? c->h : hi;
    return 1;
}

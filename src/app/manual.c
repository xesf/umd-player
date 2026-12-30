#include "manual.h"

#include <stdlib.h>
#include <string.h>

#include "../core/png.h"
#include "../core/canvas.h"
#include "osd.h"
#include "screen.h"
#include "../platform/platform.h"

#define PAGE_W 960
#define PAGE_H 544
#define SWIPE  80             /* pixels a finger moves for a page turn */
#define STRIP  58             /* the film strip at the top of each page: a tap there closes */

static int open_, first, page, shown = -1;
static uint8_t *rgba, *tall;       /* the page, and the page on a taller canvas */
static int tall_h;
static uint32_t present_id;
static int touch_was, touch_x0, touch_y0, touch_x;

/* On a touch screen, a Close button on the top film strip, where a tap closes the manual. */
static void draw_close(void)
{
    canvas c = {rgba, PAGE_W, PAGE_H, PAGE_W * 4};
    int w = osd_button_width(ICON_BUTTON_CIRCLE, 1) + 6 + canvas_text_width("Close", 1);
    int x = PAGE_W - 24 - w;

    canvas_round_rect(&c, x - 12, 10, w + 24, STRIP - 20, 8, RGBA(16, 22, 40, 235));
    osd_draw_hint(&c, x, 21, ICON_BUTTON_CIRCLE, "Close");
}

/* Decodes the page and shows it over black. */
static void show(void)
{
    plat_present_info info;
    uint8_t *work;

    if (!rgba && !(rgba = malloc((size_t)PAGE_W * PAGE_H * 4)))
        return;
    if (shown != page) {
        work = malloc((size_t)(PAGE_W * 8 + 1) * PAGE_H);
        if (!work || png_decode(manual_pages[page].png, manual_pages[page].size, rgba, PAGE_W * 4, work,
                                (uint32_t)(PAGE_W * 8 + 1) * PAGE_H) < 0)
            memset(rgba, 0, (size_t)PAGE_W * PAGE_H * 4);
        free(work);
        if (plat_touch_ui())
            draw_close();
        shown = page;
    }
    memset(&info, 0, sizeof(info));
    info.ui_rgba = rgba;
    info.ui_w = PAGE_W;
    info.ui_h = PAGE_H;
    tall_h = ui_height();
    if (tall_h > PAGE_H && (tall || (tall = malloc((size_t)PAGE_W * UI_MAX_H * 4)))) {
        ui_strips(tall, tall_h, rgba);
        info.ui_rgba = tall;
        info.ui_h = tall_h;
    }
    info.ui_stride = PAGE_W * 4;
    info.ui_id = 0xC0000000u | ++present_id;   /* never a library or player UI id */
    plat_present(NULL, &info);
}

void manual_open(int keys)
{
    open_ = 1;
    first = keys ? 0 : 1;
    page = first;
    touch_was = 0;
    show();
}

int manual_update(uint32_t pressed)
{
    int step = 0, tx, ty, down;

    if (!open_)
        return 0;
    /* A tap on the top film strip closes the manual on a touch screen; a swipe or a tap below
       it turns the page, on the right or left half. */
    down = ui_touch(&tx, &ty, tall_h);
    if (down && !touch_was) {
        touch_x0 = tx;
        touch_y0 = ty;
    }
    if (down)
        touch_x = tx;
    if (!down && touch_was) {
        int dx = touch_x - touch_x0;
        if (plat_touch_ui() && touch_y0 < STRIP + 10 && dx > -SWIPE && dx < SWIPE)
            pressed |= PLAT_BTN_CIRCLE;
        else
            step = dx < -SWIPE ? 1 : dx > SWIPE ? -1 : touch_x0 >= PAGE_W / 2 ? 1 : -1;
    }
    touch_was = down;
    if (pressed & (PLAT_BTN_CIRCLE | PLAT_BTN_HELP | PLAT_BTN_START | PLAT_BTN_SELECT)) {
        open_ = 0;
        free(rgba);           /* 2 MB, only while the manual is open */
        rgba = NULL;
        free(tall);
        tall = NULL;
        shown = -1;
        return 0;
    }
    if (pressed & (PLAT_BTN_RIGHT | PLAT_BTN_DOWN | PLAT_BTN_R | PLAT_BTN_CROSS))
        step = 1;
    if (pressed & (PLAT_BTN_LEFT | PLAT_BTN_UP | PLAT_BTN_L))
        step = -1;
    if (step && page + step >= first && page + step < MANUAL_PAGES) {
        page += step;
        show();
    }
    return 1;
}

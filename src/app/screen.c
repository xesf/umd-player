#include "screen.h"

#include <string.h>

int ui_height(void)
{
    plat_rect r;
    int h;

    plat_video_area(&r);
    h = (int)(r.h * UI_BASE_H + 0.5f) & ~1;
    return h < UI_BASE_H ? UI_BASE_H : h > UI_MAX_H ? UI_MAX_H : h;
}

int ui_touch(int *x, int *y, int h)
{
    int down = plat_touch(x, y);

    if (down) {
        *y += (h - UI_BASE_H) / 2;
        *x = *x < 0 ? 0 : *x > 959 ? 959 : *x;
        *y = *y < 0 ? 0 : *y > h - 1 ? h - 1 : *y;
    }
    return down;
}

#define STRIP_ROWS 62             /* the film strip and the line under it */

void ui_strips(uint8_t *dst, int h, const uint8_t *src)
{
    int off = (h - UI_BASE_H) / 2;

    for (int y = 0; y < h; y++) {
        int from = y - off;
        if (y < STRIP_ROWS)
            from = y;
        else if (y >= h - STRIP_ROWS)
            from = y - (h - UI_BASE_H);
        else if (from < STRIP_ROWS)
            from = STRIP_ROWS + (y & 1);                        /* two rows: the picture is dithered */
        else if (from >= UI_BASE_H - STRIP_ROWS)
            from = UI_BASE_H - STRIP_ROWS - 2 + (y & 1);
        memcpy(dst + (size_t)y * 960 * 4, src + (size_t)from * 960 * 4, 960 * 4);
    }
}

const char *screen_mode_name(screen_mode m)
{
    static const char *names[SCREEN_MODES] = {"Fit", "Zoom", "Fill", "Stretch"};
    return m < SCREEN_MODES ? names[m] : "?";
}

/* Shows region (video pixels) on screen: fitted, or filled with the overflow cropped. */
static void place(int x, int y, int w, int h, float pixel_aspect, float screen_aspect, int fill, screen_geom *out)
{
    float aspect = (float)w * pixel_aspect / (float)h;

    out->src_x = x;
    out->src_y = y;
    out->src_w = w;
    out->src_h = h;
    if (fill) {
        out->dst = (plat_rect){0, 0, 1, 1};
        if (aspect > screen_aspect) {
            int cw = (int)(w * screen_aspect / aspect + 0.5f);
            out->src_x = x + (w - cw) / 2;
            out->src_w = cw;
        } else {
            int ch = (int)(h * aspect / screen_aspect + 0.5f);
            out->src_y = y + (h - ch) / 2;
            out->src_h = ch;
        }
    } else if (aspect > screen_aspect) {
        float hh = screen_aspect / aspect;
        out->dst = (plat_rect){0, (1 - hh) / 2, 1, hh};
    } else {
        float ww = aspect / screen_aspect;
        out->dst = (plat_rect){(1 - ww) / 2, 0, ww, 1};
    }
}

void screen_layout(screen_mode m, int video_w, int video_h, int sar_w, int sar_h, const crop_rect *active,
                   float screen_aspect, const plat_rect *area, screen_geom *out)
{
    float pixel_aspect = sar_w > 0 && sar_h > 0 ? (float)sar_w / (float)sar_h : 1.0f;

    out->area = area ? *area : (plat_rect){0, 0, 1, 1};
    screen_aspect *= out->area.w / out->area.h;

    switch (m) {
    case SCREEN_ZOOM:
        if (active) {
            float aspect = (float)active->w * pixel_aspect / (float)active->h;
            float crop = aspect > screen_aspect ? 1 - screen_aspect / aspect : 1 - aspect / screen_aspect;
            place(active->x, active->y, active->w, active->h, pixel_aspect, screen_aspect, crop <= ZOOM_MAX_CROP, out);
            break;
        }
        place(0, 0, video_w, video_h, pixel_aspect, screen_aspect, 0, out);
        break;
    case SCREEN_FILL:
        place(0, 0, video_w, video_h, pixel_aspect, screen_aspect, 1, out);
        break;
    case SCREEN_STRETCH:
        out->src_x = out->src_y = 0;
        out->src_w = video_w;
        out->src_h = video_h;
        out->dst = (plat_rect){0, 0, 1, 1};
        break;
    default:
        place(0, 0, video_w, video_h, pixel_aspect, screen_aspect, 0, out);
        break;
    }
    out->dst.x = out->area.x + out->dst.x * out->area.w;
    out->dst.y = out->area.y + out->dst.y * out->area.h;
    out->dst.w *= out->area.w;
    out->dst.h *= out->area.h;
}

plat_rect screen_map(const screen_geom *g, int x, int y, int w, int h)
{
    float sx = g->dst.w / g->src_w, sy = g->dst.h / g->src_h;
    plat_rect r = {g->dst.x + (x - g->src_x) * sx, g->dst.y + (y - g->src_y) * sy, w * sx, h * sy};

    if (r.x + r.w > g->area.x + g->area.w)
        r.x = g->area.x + g->area.w - r.w;
    if (r.y + r.h > g->area.y + g->area.h)
        r.y = g->area.y + g->area.h - r.h;
    if (r.x < g->area.x)
        r.x = g->area.x;
    if (r.y < g->area.y)
        r.y = g->area.y;
    return r;
}

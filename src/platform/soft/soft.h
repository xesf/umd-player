#ifndef SOFT_H
#define SOFT_H

/* Shared by the Windows and Linux platforms: decoded frames as BGRA images in memory
   (soft_video.c), and a compositor that draws a frame with the subtitle overlay and the UI
   into a window-sized BGRA buffer (soft_compose.c). The window code then copies that buffer
   to the screen. With SOFT_RGBA (Android, whose windows take RGBA) frames and the buffer are
   RGBA instead, so nothing has to swap red and blue for every picture; bgra keeps its name. */

#include <stdint.h>

#include "../platform.h"

#ifdef SOFT_RGBA
#define SOFT_R 0                   /* where red and blue are in a pixel of the buffer */
#define SOFT_B 2
#define soft_from_yuv yuv420_to_rgba
#else
#define SOFT_R 2
#define SOFT_B 0
#define soft_from_yuv yuv420_to_bgra
#endif

struct plat_frame {
    uint8_t *bgra;
    int width, height, stride;
    int deinterlaced;          /* the field blend has been applied in place */
};

/* Draws info's layers into out (BGRA, w x h). frame may be NULL: black behind the UI. */
void soft_compose(uint8_t *out, int w, int h, int stride, plat_frame *frame, const plat_present_info *info);

/* Where the app's 16:9 screen is in out, for windows of another shape: plat_rects count from
   there, and video may go outside it. Without a call, or with w 0, the screen is all of out. */
void soft_ui_box(int x, int y, int w, int h);

/* Maps a window position to the app's 960x544 touch coordinates. */
void soft_touch_point(int x, int y, int w, int h, int *tx, int *ty);

#endif

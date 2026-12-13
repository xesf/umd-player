/* Linux: the frame loop waits for the screen's refreshes with the kernel's DRM vblank wait (an
   ioctl on /dev/dri/card*, no library), and gives Screen sync the refresh count and period.
   It waits on the first display of the first card that answers: on a laptop or the Steam Deck,
   the built-in screen. Without a card it can open (no permission, no DRM driver), the loop
   keeps its 1/60 s timer. X11 itself has no simple refresh signal. */
#include "../platform.h"
#include "linux.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#if defined(__has_include)
#if __has_include(<drm/drm.h>)
#include <drm/drm.h>
#define HAVE_DRM 1
#endif
#endif

#ifdef HAVE_DRM
static int drm_fd = -1;
static uint64_t frame_seq;           /* the refresh this frame started on */
static uint32_t last_seq;
static uint64_t last_us;
static double period_us = 16666.7;   /* measured from the refreshes' times */
static int measured, divider = 1;

/* Waits for n refreshes from now; their count and time. */
static int wait_refresh(int fd, int n, uint32_t *seq, uint64_t *t_us)
{
    union drm_wait_vblank vb;

    memset(&vb, 0, sizeof(vb));
    vb.request.type = _DRM_VBLANK_RELATIVE;
    vb.request.sequence = (unsigned int)n;
    if (ioctl(fd, DRM_IOCTL_WAIT_VBLANK, &vb) != 0)
        return -1;
    *seq = vb.reply.sequence;
    *t_us = (uint64_t)vb.reply.tval_sec * 1000000u + (uint64_t)vb.reply.tval_usec;
    return 0;
}

int vblank_open(void)
{
    for (int i = 0; i < 4; i++) {
        char path[32];
        uint32_t s0, s1;
        uint64_t t0, t1;
        int fd;

        snprintf(path, sizeof(path), "/dev/dri/card%d", i);
        if ((fd = open(path, O_RDWR | O_CLOEXEC)) < 0)
            continue;
        /* two refreshes in a row, 4 to 50 ms apart: a display that runs */
        if (wait_refresh(fd, 1, &s0, &t0) == 0 && wait_refresh(fd, 1, &s1, &t1) == 0 && s1 != s0 &&
            t1 > t0 && (t1 - t0) / (s1 - s0) >= 4000 && (t1 - t0) / (s1 - s0) <= 50000) {
            drm_fd = fd;
            period_us = (double)(t1 - t0) / (double)(s1 - s0);
            last_seq = s1;
            last_us = t1;
            plat_log("frames follow the display's refreshes (%s, %.2f Hz)\n", path, 1e6 / period_us);
            return 0;
        }
        close(fd);
    }
    plat_log("frames follow a 1/60 s timer (no display refreshes to wait for)\n");
    return -1;
}

int vblank_wait(void)
{
    uint32_t seq;
    uint64_t t;

    if (drm_fd < 0)
        return -1;
    if (wait_refresh(drm_fd, divider, &seq, &t) != 0) {
        plat_log("display refreshes stopped: back to a 1/60 s timer\n");
        close(drm_fd);
        drm_fd = -1;
        return -1;
    }
    if (seq != last_seq && t > last_us) {
        double d = (double)(t - last_us) / (double)(uint32_t)(seq - last_seq);
        if (d > period_us * 0.8 && d < period_us * 1.2) {
            period_us += (d - period_us) / (measured < 100 ? measured + 1 : 100);
            measured++;
        }
        divider = (int)lround(14500.0 / period_us);    /* over 90 Hz: every 2nd or 3rd refresh */
        if (divider < 1)
            divider = 1;
    }
    last_seq = seq;
    last_us = t;
    frame_seq = seq;
    return 0;
}

int plat_display_clock(uint64_t *count, double *period)
{
    if (drm_fd < 0 || measured < 60)
        return 0;
    *count = frame_seq / (uint64_t)divider;
    *period = period_us * divider;
    return 1;
}
#else
int vblank_open(void)
{
    plat_log("frames follow a 1/60 s timer (built without the DRM headers)\n");
    return -1;
}

int vblank_wait(void)
{
    return -1;
}

int plat_display_clock(uint64_t *count, double *period)
{
    (void)count;
    (void)period;
    return 0;
}
#endif

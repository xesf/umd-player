/* Vita: input and the main loop. Starts the disc library on umd/ and pspemu/ISO/VIDEO/ of ux0 (the
   memory card or an SD2Vita), uma0 (an SD2Vita beside the memory card) and imc0 (the internal
   storage of the Vita Slim and the PS TV).
   Logs go to ux0:data/umdplayer/log.txt. */
#include "../platform.h"
#include "vita_video.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/display.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>

#define ISO_DIR "ux0:umd;ux0:pspemu/ISO/VIDEO;uma0:umd;uma0:pspemu/ISO/VIDEO;imc0:umd;imc0:pspemu/ISO/VIDEO"
#define LOG_DIR "ux0:data/umdplayer"

int _newlib_heap_size_user = 96 * 1024 * 1024;

static uint32_t held;

uint32_t plat_buttons(void)
{
    return held;
}

int plat_keyboard_ui(void)
{
    return 0;
}

int plat_touch_ui(void)
{
    return 0;
}

/* The frame loop waits for each refresh (sceDisplayWaitVblankStart); the refresh count when the
   running frame started (sceDisplayGetVcount, extended past its 32 bits) and the panel's rate
   pace the movie for Screen sync. A frame that misses a refresh shows in the count. */
static uint64_t vcount;
static uint32_t vcount_last;
static double vcount_period_us;

static void read_vcount(void)
{
    uint32_t v = (uint32_t)sceDisplayGetVcount();
    if (vcount_period_us <= 0) {
        float hz = 0;
        vcount_period_us = sceDisplayGetRefreshRate(&hz) == 0 && hz > 30 && hz < 130 ? 1e6 / hz : 1e6 / 59.94;
        vcount_last = v;
    }
    vcount += (uint32_t)(v - vcount_last);
    vcount_last = v;
}

int plat_display_clock(uint64_t *count, double *period_us)
{
    if (vcount_period_us <= 0)
        return 0;
    *count = vcount;
    *period_us = vcount_period_us;
    return 1;
}

int plat_touch(int *x, int *y)
{
    SceTouchData t;

    memset(&t, 0, sizeof(t));
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &t, 1) < 1 || t.reportNum < 1)
        return 0;
    *x = t.report[0].x / 2;              /* the panel reports 1920x1088 */
    *y = t.report[0].y / 2;
    return 1;
}

int plat_scroll(void)
{
    return 0;
}

static uint32_t read_buttons(void)
{
    static const struct { unsigned sce; uint32_t plat; } map[] = {
        {SCE_CTRL_UP, PLAT_BTN_UP}, {SCE_CTRL_DOWN, PLAT_BTN_DOWN}, {SCE_CTRL_LEFT, PLAT_BTN_LEFT},
        {SCE_CTRL_RIGHT, PLAT_BTN_RIGHT}, {SCE_CTRL_CROSS, PLAT_BTN_CROSS}, {SCE_CTRL_CIRCLE, PLAT_BTN_CIRCLE},
        {SCE_CTRL_SQUARE, PLAT_BTN_SQUARE}, {SCE_CTRL_TRIANGLE, PLAT_BTN_TRIANGLE}, {SCE_CTRL_LTRIGGER, PLAT_BTN_L},
        {SCE_CTRL_RTRIGGER, PLAT_BTN_R}, {SCE_CTRL_START, PLAT_BTN_START}, {SCE_CTRL_SELECT, PLAT_BTN_SELECT}};
    SceCtrlData pad;
    uint32_t b = 0;

    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (pad.buttons & map[i].sce)
            b |= map[i].plat;
    return b;
}

int plat_stick_y(void)
{
    SceCtrlData pad;
    int y;

    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    y = (int)pad.ly - 128;
    return y < -127 ? -127 : y;
}

int main(int argc, char **argv)
{
    char *args[2] = {"umdplayer", ISO_DIR};

    (void)argc;
    (void)argv;
    sceIoMkdir(LOG_DIR, 0777);
    sceIoRemove(LOG_DIR "/log.txt");
    plat_set_power(PLAT_POWER_FULL);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);   /* the left stick scrolls the library */
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);

    if (vita_video_init() < 0) {
        plat_log("cannot allocate video memory\n");
        sceKernelExitProcess(0);
        return 0;
    }
    if (app_init(2, args) == 0) {
        do {
            held = read_buttons();
            sceDisplayWaitVblankStart();
            read_vcount();
        } while (app_frame());
        app_shutdown();
    }
    plat_log("exit\n");
    sceKernelExitProcess(0);
    return 0;
}

/* Android: the activity, its window, input and the main loop, on the NDK's NativeActivity
   (the APK has no Java code). The activity's callbacks come on Android's UI thread; the player
   runs on its own thread, which owns the window and the input queue while it has them. Frames
   are composed in software (src/platform/soft) into the window's buffer, which is smaller than
   the screen when the screen is large: the system scales it up.

   The library: UMD on the internal storage (/sdcard/UMD) and on each SD card or USB drive,
   which needs "All files access" (Android 11 and later) or the storage permission (Android 8
   to 10), asked for once on the first start. Without it, the app's own folder
   (Android/data/<package>/files/UMD), which a computer can fill over USB. */
#include "../platform.h"
#include "../soft/soft.h"
#include "../../app/library.h"
#include "android.h"

#include <android/choreographer.h>
#include <android/configuration.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <android/window.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The window's buffer is at most this high (1.5 times the Vita's 544 lines); the system
   scales it to the screen, so composing costs the same on any phone. */
#define MAX_BUFFER_H 816
#define LOOPER_ID_INPUT 1

static ANativeActivity *activity;
static int sdk_version;
static char data_dir[512], ext_dir[512];
static char language[3] = "en";

/* Shared between the UI thread (the activity's callbacks) and the player's thread. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static ANativeWindow *req_window;    /* what the UI thread has given */
static AInputQueue *req_queue;
static int window_changed, resumed, destroy_req, running;
static int perm_pending;             /* the storage permission page is open: wait before the library */
static int resume_count;
static ALooper *looper;

/* The player's thread only. */
static pthread_t app_thread;
static JNIEnv *app_env;
static ANativeWindow *window;        /* what it uses */
static AInputQueue *queue;
static int phys_w, phys_h;           /* the window on screen */
static int buf_w, buf_h;             /* its buffer */
static int box_x, box_y, box_w, box_h;   /* the 960:544 picture within the buffer */

/* ---- input ---- */

static uint32_t pad_buttons, key_buttons, latched;   /* latched: pressed since the last plat_buttons */
static uint32_t hat_dirs, stick_dirs;
static float stick_y_axis;
static int keys_last;                /* the last input came from a keyboard */
static int touch_down, touch_x, touch_y, scroll_steps;
/* A tap that comes down and up between two frames stays down for one frame. */
static int touch_seen, touch_up_pending;

uint32_t plat_buttons(void)
{
    uint32_t b = pad_buttons | key_buttons | hat_dirs | stick_dirs | latched;
    latched = 0;
    return b;
}

int plat_keyboard_ui(void) { return keys_last; }
int plat_touch_ui(void) { return 1; }

int plat_stick_y(void)
{
    int v = (int)lrintf(stick_y_axis * 127.0f);
    return v < -127 ? -127 : v > 127 ? 127 : v;
}

int plat_touch(int *x, int *y)
{
    int bx, by;
    if (!touch_down || phys_w <= 0 || phys_h <= 0 || box_w <= 0 || box_h <= 0)
        return 0;
    touch_seen = 1;
    bx = (int)((long)touch_x * buf_w / phys_w) - box_x;
    by = (int)((long)touch_y * buf_h / phys_h) - box_y;
    soft_touch_point(bx, by, box_w, box_h, x, y);
    *x = *x < 0 ? 0 : *x > 959 ? 959 : *x;
    *y = *y < 0 ? 0 : *y > 543 ? 543 : *y;
    return 1;
}

int plat_scroll(void)
{
    int s = scroll_steps;
    scroll_steps = 0;
    return s;
}

/* A gamepad's button, else a keyboard key (*keyboard set), else 0. */
static uint32_t key_button(int code, int *keyboard)
{
    *keyboard = 0;
    switch (code) {
    case AKEYCODE_DPAD_UP: return PLAT_BTN_UP;
    case AKEYCODE_DPAD_DOWN: return PLAT_BTN_DOWN;
    case AKEYCODE_DPAD_LEFT: return PLAT_BTN_LEFT;
    case AKEYCODE_DPAD_RIGHT: return PLAT_BTN_RIGHT;
    case AKEYCODE_DPAD_CENTER: return PLAT_BTN_CROSS;   /* TV remotes */
    case AKEYCODE_BUTTON_A: return PLAT_BTN_CROSS;
    case AKEYCODE_BUTTON_B: return PLAT_BTN_CIRCLE;
    case AKEYCODE_BUTTON_X: return PLAT_BTN_SQUARE;
    case AKEYCODE_BUTTON_Y: return PLAT_BTN_TRIANGLE;
    case AKEYCODE_BUTTON_L1: return PLAT_BTN_L;
    case AKEYCODE_BUTTON_R1: return PLAT_BTN_R;
    case AKEYCODE_BUTTON_START: return PLAT_BTN_START;
    case AKEYCODE_BUTTON_SELECT: return PLAT_BTN_SELECT;
    case AKEYCODE_BACK: return PLAT_BTN_CIRCLE;         /* the system's Back: one step back, as ○ */
    case AKEYCODE_MEDIA_PLAY_PAUSE: return PLAT_BTN_CROSS;
    default: break;
    }
    *keyboard = 1;
    switch (code) {
    case AKEYCODE_SPACE: case AKEYCODE_ENTER: case AKEYCODE_NUMPAD_ENTER: return PLAT_BTN_CROSS;
    case AKEYCODE_DEL: case AKEYCODE_ESCAPE: return PLAT_BTN_CIRCLE;
    case AKEYCODE_A: return PLAT_BTN_SQUARE;
    case AKEYCODE_W: return PLAT_BTN_TRIANGLE;
    case AKEYCODE_Q: return PLAT_BTN_L;
    case AKEYCODE_E: return PLAT_BTN_R;
    case AKEYCODE_TAB: return PLAT_BTN_SELECT;
    case AKEYCODE_F1: return PLAT_BTN_HELP;
    default: return 0;
    }
}

static uint32_t axis_dirs(float x, float y, float threshold)
{
    uint32_t b = 0;
    if (x < -threshold) b |= PLAT_BTN_LEFT;
    if (x > threshold) b |= PLAT_BTN_RIGHT;
    if (y < -threshold) b |= PLAT_BTN_UP;
    if (y > threshold) b |= PLAT_BTN_DOWN;
    return b;
}

/* Returns 1 when the event is the app's; the rest (volume keys, ...) go to the system. */
static int handle_event(const AInputEvent *e)
{
    int32_t source = AInputEvent_getSource(e);

    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        int keyboard, code = AKeyEvent_getKeyCode(e), action = AKeyEvent_getAction(e);
        uint32_t b = key_button(code, &keyboard);
        uint32_t *held;
        if (!b)
            return 0;
        /* arrow keys of a keyboard come as the D-pad: the source tells them apart */
        if (!keyboard && code != AKEYCODE_BACK && (source & AINPUT_SOURCE_KEYBOARD) == AINPUT_SOURCE_KEYBOARD &&
            !(source & (AINPUT_SOURCE_GAMEPAD | AINPUT_SOURCE_JOYSTICK)) && code >= AKEYCODE_DPAD_UP && code <= AKEYCODE_DPAD_RIGHT)
            keyboard = 1;
        held = keyboard ? &key_buttons : &pad_buttons;
        if (action == AKEY_EVENT_ACTION_DOWN) {
            *held |= b;
            latched |= b;     /* Back comes down and up within one frame */
            if (code != AKEYCODE_BACK)
                keys_last = keyboard;
        } else if (action == AKEY_EVENT_ACTION_UP) {
            *held &= ~b;
        }
        return 1;
    }
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION)
        return 0;
    if ((source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) {
        float x = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_X, 0);
        float y = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Y, 0);
        hat_dirs = axis_dirs(AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_X, 0),
                             AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_Y, 0), 0.5f);
        stick_dirs = axis_dirs(x, y, 0.5f);     /* the left stick counts as the D-pad past half way */
        stick_y_axis = fabsf(y) < 0.1f ? 0.0f : y;
        if (hat_dirs | stick_dirs)
            keys_last = 0;
        return 1;
    }
    if (source & AINPUT_SOURCE_CLASS_POINTER) {
        int action = AMotionEvent_getAction(e) & AMOTION_EVENT_ACTION_MASK;
        switch (action) {
        case AMOTION_EVENT_ACTION_DOWN:
            touch_seen = touch_up_pending = 0;
            /* fall through */
        case AMOTION_EVENT_ACTION_MOVE:
            touch_down = 1;
            touch_x = (int)AMotionEvent_getX(e, 0);
            touch_y = (int)AMotionEvent_getY(e, 0);
            break;
        case AMOTION_EVENT_ACTION_UP:
            if (touch_down && !touch_seen)
                touch_up_pending = 1;
            else
                touch_down = 0;
            break;
        case AMOTION_EVENT_ACTION_CANCEL:
            touch_down = touch_up_pending = 0;
            break;
        case AMOTION_EVENT_ACTION_SCROLL: {
            /* the mouse wheel: positive away from the user, the library's steps the other way */
            float v = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_VSCROLL, 0);
            scroll_steps -= (int)lrintf(v);
            break;
        }
        default:
            return 0;
        }
        return 1;
    }
    return 0;
}

static void process_input(void)
{
    AInputEvent *e;
    while (queue && AInputQueue_getEvent(queue, &e) >= 0) {
        if (AInputQueue_preDispatchEvent(queue, e))
            continue;
        AInputQueue_finishEvent(queue, e, handle_event(e));
    }
}

/* ---- the window ---- */

static void configure_window(void)
{
    ANativeWindow_setBuffersGeometry(window, 0, 0, WINDOW_FORMAT_RGBX_8888);
    phys_w = ANativeWindow_getWidth(window);
    phys_h = ANativeWindow_getHeight(window);
    if (phys_w <= 0 || phys_h <= 0)
        return;
    buf_h = phys_h > MAX_BUFFER_H ? MAX_BUFFER_H : phys_h;
    buf_w = (int)((long)phys_w * buf_h / phys_h) & ~1;
    ANativeWindow_setBuffersGeometry(window, buf_w, buf_h, WINDOW_FORMAT_RGBX_8888);
    /* the app's 960x544 screen, as large as fits, black bars on the other sides */
    if ((long)buf_w * 544 > (long)buf_h * 960) {
        box_h = buf_h;
        box_w = (int)((long)buf_h * 960 / 544);
    } else {
        box_w = buf_w;
        box_h = (int)((long)buf_w * 544 / 960);
    }
    box_x = (buf_w - box_w) / 2;
    box_y = (buf_h - box_h) / 2;
    plat_log("window %dx%d, buffer %dx%d, picture %dx%d at %d,%d\n", phys_w, phys_h, buf_w, buf_h, box_w, box_h, box_x, box_y);
}

void plat_present(plat_frame *frame, const plat_present_info *info)
{
    ANativeWindow_Buffer b;
    uint8_t *bits;
    size_t stride;

    if (!window || box_w <= 0 || ANativeWindow_lock(window, &b, NULL) != 0)
        return;
    if (b.width != buf_w || b.height != buf_h) {   /* not resized yet: skip this one */
        ANativeWindow_unlockAndPost(window);
        return;
    }
    bits = (uint8_t *)b.bits;
    stride = (size_t)b.stride * 4;
    /* RGBA, as the window takes it (SOFT_RGBA) */
    soft_ui_box(box_x, box_y, box_w, box_h);
    soft_compose(bits, b.width, b.height, (int)stride, frame, info);
    ANativeWindow_unlockAndPost(window);
}

int plat_draws_sprites(void) { return 0; }

void plat_screen_size(int *w, int *h)
{
    *w = box_w > 0 ? box_w : 960;
    *h = box_h > 0 ? box_h : 544;
}

/* The whole window: a 4:3 movie fills a 4:3 screen, although the menus are 16:9. */
void plat_video_area(plat_rect *r)
{
    *r = (plat_rect){0, 0, 1, 1};
    if (box_w > 0 && box_h > 0)
        *r = (plat_rect){-(float)box_x / (float)box_w, -(float)box_y / (float)box_h, (float)buf_w / (float)box_w,
                         (float)buf_h / (float)box_h};
}

/* No font rasterizer in the NDK: characters the 8x8 font lacks are left out. */
int plat_glyph(uint32_t cp, int px, uint8_t *alpha)
{
    (void)cp;
    (void)px;
    (void)alpha;
    return 0;
}

/* The screen stays on while a movie plays, and for 3 s after the last call. */
static uint64_t awake_until;
static int awake_on;

void plat_keep_awake(void)
{
    awake_until = plat_time_us() + 3000000u;
    if (!awake_on) {
        ANativeActivity_setWindowFlags(activity, AWINDOW_FLAG_KEEP_SCREEN_ON, 0);
        awake_on = 1;
    }
}

static void check_awake(void)
{
    if (awake_on && plat_time_us() > awake_until) {
        ANativeActivity_setWindowFlags(activity, 0, AWINDOW_FLAG_KEEP_SCREEN_ON);
        awake_on = 0;
    }
}

/* ---- the system, through Java ---- */

static int jni_failed(JNIEnv *env)
{
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        return 1;
    }
    return 0;
}

const char *android_data_dir(void) { return data_dir; }

void android_language(char out[3])
{
    memcpy(out, language, 3);
}

int android_paused(void)
{
    int p;
    pthread_mutex_lock(&lock);
    p = !resumed;
    pthread_mutex_unlock(&lock);
    return p;
}

/* BatteryManager's capacity and isCharging, from the player's thread (the one attached to
   Java) every 30 s. */
void android_battery(int *percent, int *charging)
{
    static int pct = -1, chg;
    static uint64_t read_us;
    JNIEnv *env = app_env;

    if (env && pthread_equal(pthread_self(), app_thread) && (!read_us || plat_time_us() - read_us > 30000000u)) {
        jobject act = activity->clazz, bm;
        jclass cls = (*env)->GetObjectClass(env, act);
        jmethodID get = (*env)->GetMethodID(env, cls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
        jstring name = (*env)->NewStringUTF(env, "batterymanager");
        read_us = plat_time_us();
        bm = (*env)->CallObjectMethod(env, act, get, name);
        if (!jni_failed(env) && bm) {
            jclass bc = (*env)->GetObjectClass(env, bm);
            jmethodID prop = (*env)->GetMethodID(env, bc, "getIntProperty", "(I)I");
            jmethodID is_chg = (*env)->GetMethodID(env, bc, "isCharging", "()Z");
            int v = (*env)->CallIntMethod(env, bm, prop, 4 /* BATTERY_PROPERTY_CAPACITY */);
            if (!jni_failed(env))
                pct = v >= 0 && v <= 100 ? v : -1;
            v = (*env)->CallBooleanMethod(env, bm, is_chg);
            if (!jni_failed(env))
                chg = v != 0;
            (*env)->DeleteLocalRef(env, bc);
            (*env)->DeleteLocalRef(env, bm);
        }
        (*env)->DeleteLocalRef(env, name);
        (*env)->DeleteLocalRef(env, cls);
    }
    *percent = pct;
    *charging = pct >= 0 && chg;
}

/* Full screen without the status and navigation bars, until the user swipes them in. */
static void set_immersive(JNIEnv *env, jobject act)
{
    jclass ac = (*env)->GetObjectClass(env, act);
    jobject win = (*env)->CallObjectMethod(env, act, (*env)->GetMethodID(env, ac, "getWindow", "()Landroid/view/Window;"));
    if (!jni_failed(env) && win) {
        jclass wc = (*env)->GetObjectClass(env, win);
        jobject decor = (*env)->CallObjectMethod(env, win, (*env)->GetMethodID(env, wc, "getDecorView", "()Landroid/view/View;"));
        if (!jni_failed(env) && decor) {
            jclass vc = (*env)->GetObjectClass(env, decor);
            /* LAYOUT_STABLE | LAYOUT_HIDE_NAVIGATION | LAYOUT_FULLSCREEN | HIDE_NAVIGATION | FULLSCREEN | IMMERSIVE_STICKY */
            (*env)->CallVoidMethod(env, decor, (*env)->GetMethodID(env, vc, "setSystemUiVisibility", "(I)V"), 0x1706);
            jni_failed(env);
            (*env)->DeleteLocalRef(env, vc);
            (*env)->DeleteLocalRef(env, decor);
        }
        if (sdk_version >= 28) {
            /* draw beside a camera cutout too: the picture's black bars go there */
            jmethodID get_attrs = (*env)->GetMethodID(env, wc, "getAttributes", "()Landroid/view/WindowManager$LayoutParams;");
            jobject lp = (*env)->CallObjectMethod(env, win, get_attrs);
            if (!jni_failed(env) && lp) {
                jclass lc = (*env)->GetObjectClass(env, lp);
                jfieldID mode = (*env)->GetFieldID(env, lc, "layoutInDisplayCutoutMode", "I");
                if (!jni_failed(env) && mode) {
                    (*env)->SetIntField(env, lp, mode, 1 /* SHORT_EDGES */);
                    (*env)->CallVoidMethod(env, win, (*env)->GetMethodID(env, wc, "setAttributes", "(Landroid/view/WindowManager$LayoutParams;)V"), lp);
                    jni_failed(env);
                }
                (*env)->DeleteLocalRef(env, lc);
                (*env)->DeleteLocalRef(env, lp);
            }
        }
        (*env)->DeleteLocalRef(env, wc);
        (*env)->DeleteLocalRef(env, win);
    }
    jni_failed(env);
    (*env)->DeleteLocalRef(env, ac);
}

/* Whether the app may read the shared storage: "All files access" on Android 11 and later,
   the storage permission before. */
static int storage_allowed(JNIEnv *env, jobject act)
{
    int ok = 0;
    if (sdk_version >= 30) {
        jclass envc = (*env)->FindClass(env, "android/os/Environment");
        if (!jni_failed(env) && envc) {
            jmethodID m = (*env)->GetStaticMethodID(env, envc, "isExternalStorageManager", "()Z");
            if (!jni_failed(env) && m) {
                ok = (*env)->CallStaticBooleanMethod(env, envc, m) != 0;
                if (jni_failed(env))
                    ok = 0;
            }
            (*env)->DeleteLocalRef(env, envc);
        }
    } else {
        jclass ac = (*env)->GetObjectClass(env, act);
        jmethodID check = (*env)->GetMethodID(env, ac, "checkSelfPermission", "(Ljava/lang/String;)I");
        jstring perm = (*env)->NewStringUTF(env, "android.permission.READ_EXTERNAL_STORAGE");
        ok = (*env)->CallIntMethod(env, act, check, perm) == 0;   /* PERMISSION_GRANTED */
        if (jni_failed(env))
            ok = 0;
        (*env)->DeleteLocalRef(env, perm);
        (*env)->DeleteLocalRef(env, ac);
    }
    return ok;
}

/* Opens the system's page or dialog that grants the storage access. Returns 1 if it opened. */
static int ask_storage(JNIEnv *env, jobject act)
{
    jclass ac = (*env)->GetObjectClass(env, act);
    int opened = 0;

    if (sdk_version >= 30) {
        static const char *const actions[] = {"android.settings.MANAGE_APP_ALL_FILES_ACCESS_PERMISSION",
                                              "android.settings.MANAGE_ALL_FILES_ACCESS_PERMISSION"};
        jclass ic = (*env)->FindClass(env, "android/content/Intent");
        jclass uc = (*env)->FindClass(env, "android/net/Uri");
        jmethodID ctor = (*env)->GetMethodID(env, ic, "<init>", "(Ljava/lang/String;)V");
        jmethodID set_data = (*env)->GetMethodID(env, ic, "setData", "(Landroid/net/Uri;)Landroid/content/Intent;");
        jmethodID parse = (*env)->GetStaticMethodID(env, uc, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
        jmethodID get_pkg = (*env)->GetMethodID(env, ac, "getPackageName", "()Ljava/lang/String;");
        jmethodID start = (*env)->GetMethodID(env, ac, "startActivity", "(Landroid/content/Intent;)V");
        jstring pkg = (jstring)(*env)->CallObjectMethod(env, act, get_pkg);
        const char *p = pkg ? (*env)->GetStringUTFChars(env, pkg, NULL) : NULL;
        char uri[300];
        snprintf(uri, sizeof(uri), "package:%s", p ? p : "");
        if (p)
            (*env)->ReleaseStringUTFChars(env, pkg, p);
        for (int i = 0; i < 2 && !opened; i++) {
            jstring a = (*env)->NewStringUTF(env, actions[i]);
            jobject intent = (*env)->NewObject(env, ic, ctor, a);
            if (i == 0) {
                jstring us = (*env)->NewStringUTF(env, uri);
                jobject u = (*env)->CallStaticObjectMethod(env, uc, parse, us);
                jobject r = (*env)->CallObjectMethod(env, intent, set_data, u);
                (*env)->DeleteLocalRef(env, r);
                (*env)->DeleteLocalRef(env, u);
                (*env)->DeleteLocalRef(env, us);
            }
            (*env)->CallVoidMethod(env, act, start, intent);
            opened = !jni_failed(env);   /* ActivityNotFoundException on some systems: try the general page */
            (*env)->DeleteLocalRef(env, intent);
            (*env)->DeleteLocalRef(env, a);
        }
        (*env)->DeleteLocalRef(env, pkg);
        (*env)->DeleteLocalRef(env, uc);
        (*env)->DeleteLocalRef(env, ic);
    } else {
        jclass sc = (*env)->FindClass(env, "java/lang/String");
        jobjectArray perms = (*env)->NewObjectArray(env, 2, sc, NULL);
        jstring r = (*env)->NewStringUTF(env, "android.permission.READ_EXTERNAL_STORAGE");
        jstring w = (*env)->NewStringUTF(env, "android.permission.WRITE_EXTERNAL_STORAGE");
        (*env)->SetObjectArrayElement(env, perms, 0, r);
        (*env)->SetObjectArrayElement(env, perms, 1, w);
        (*env)->CallVoidMethod(env, act, (*env)->GetMethodID(env, ac, "requestPermissions", "([Ljava/lang/String;I)V"), perms, 1);
        opened = !jni_failed(env);
        (*env)->DeleteLocalRef(env, w);
        (*env)->DeleteLocalRef(env, r);
        (*env)->DeleteLocalRef(env, perms);
        (*env)->DeleteLocalRef(env, sc);
    }
    jni_failed(env);
    (*env)->DeleteLocalRef(env, ac);
    return opened;
}

/* ---- the player's thread ---- */

/* Takes what the UI thread has given or taken back: the window, the input queue. */
static void sync_state(void)
{
    pthread_mutex_lock(&lock);
    if (queue != req_queue) {
        if (queue)
            AInputQueue_detachLooper(queue);
        queue = req_queue;
        if (queue)
            AInputQueue_attachLooper(queue, looper, LOOPER_ID_INPUT, NULL, NULL);
    }
    if (window != req_window || window_changed) {
        window = req_window;
        window_changed = 0;
        if (window)
            configure_window();
        touch_down = 0;
    }
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}

static int should_stop(void)
{
    int d;
    pthread_mutex_lock(&lock);
    d = destroy_req;
    pthread_mutex_unlock(&lock);
    return d;
}

/* Waits up to ms for input or a callback, taking both. */
static void wait_events(int ms)
{
    int fd, events;
    void *data;
    ALooper_pollOnce(ms, &fd, &events, &data);
    sync_state();
    process_input();
}

/* /storage/<volume>/UMD on SD cards and USB drives, where one exists. */
static void add_volume(void *user, const char *name, int is_dir)
{
    char *dirs = (char *)user, path[300];
    struct stat st;
    if (!is_dir || strcmp(name, "emulated") == 0 || strcmp(name, "self") == 0)
        return;
    snprintf(path, sizeof(path), "/storage/%s/UMD", name);
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode) && strlen(dirs) + strlen(path) + 2 < 2048) {
        strcat(dirs, ";");
        strcat(dirs, path);
    }
}

static void library_dirs(char *dirs, int allowed)
{
    if (allowed) {
        mkdir("/sdcard/UMD", 0755);
        strcpy(dirs, "/sdcard/UMD");
        plat_list_dir("/storage", add_volume, dirs);
    } else {
        /* /storage/emulated/0/Android/... as the user sees it: /sdcard/Android/... */
        const char *own = ext_dir;
        char shown[600];
        if (strncmp(own, "/storage/emulated/0/", 20) == 0)
            snprintf(shown, sizeof(shown), "/sdcard/%s/UMD", own + 20);
        else
            snprintf(shown, sizeof(shown), "%s/UMD", own);
        mkdir(ext_dir, 0755);
        mkdir(shown, 0755);
        snprintf(dirs, 2048, "/sdcard/UMD;%s", shown);
    }
}

/* A frame a screen refresh: the loop waits for the display's vsync, so pictures change on its
   beats (24 and 30 frames a second on 60 Hz are every 2.5 and 2 beats) and not on a timer that
   drifts against them. */
static int vsync_hit;
static uint64_t vsync_count, vsync_last_ns;
static double vsync_period_us = 16666.7;   /* measured from the frame times */
static int vsync_measured;                  /* refreshes that went into vsync_period_us */

static void on_vsync(long frame_time_ns, void *data)
{
    uint64_t ns = (uint64_t)frame_time_ns;

    (void)data;
    vsync_hit = 1;
    if (vsync_last_ns && ns > vsync_last_ns) {
        double d = (double)(ns - vsync_last_ns) / 1000.0;
        long n = lround(d / vsync_period_us);      /* refreshes since the last callback */
        if (n < 1)
            n = 1;
        vsync_count += (uint64_t)n;
        /* the average of single steps, slowly: a refresh rate that changes is followed */
        if (n == 1 && d > vsync_period_us * 0.8 && d < vsync_period_us * 1.2) {
            vsync_period_us += (d - vsync_period_us) / (vsync_measured < 100 ? vsync_measured + 1 : 100);
            vsync_measured++;
        }
    }
    vsync_last_ns = ns;
}

int plat_display_clock(uint64_t *count, double *period_us)
{
    if (vsync_measured < 120)      /* two seconds of refreshes before the period counts */
        return 0;
    *count = vsync_count;
    *period_us = vsync_period_us;
    return 1;
}

static void wait_vsync(AChoreographer *chor, uint64_t start)
{
    uint64_t deadline = start + 16667;

    if (chor) {
        vsync_hit = 0;
        AChoreographer_postFrameCallback(chor, on_vsync, NULL);
        /* the vsync normally comes within 17 ms; the limit is for a screen that stops */
        while (!vsync_hit && !should_stop() && plat_time_us() - start < 100000)
            wait_events(20);
        return;
    }
    for (uint64_t now = plat_time_us(); now < deadline; now = plat_time_us())
        wait_events((int)((deadline - now + 999) / 1000));
}

static void *app_main(void *arg)
{
    JavaVM *vm = activity->vm;
    char dirs[2048], *args[3];
    int started = 0, allowed;
    AChoreographer *chor;

    (void)arg;
    (*vm)->AttachCurrentThread(vm, &app_env, NULL);
    pthread_mutex_lock(&lock);
    looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    pthread_mutex_unlock(&lock);
    chor = AChoreographer_getInstance();
    plat_log("frames follow the %s\n", chor ? "display's vsync" : "clock");
    /* a window to draw in, and the storage permission page closed */
    for (;;) {
        int ready;
        wait_events(50);
        if (should_stop())
            goto out;
        pthread_mutex_lock(&lock);
        ready = window && !perm_pending && resume_count > 0;
        pthread_mutex_unlock(&lock);
        if (ready)
            break;
    }
    allowed = storage_allowed(app_env, activity->clazz);
    library_dirs(dirs, allowed);
    plat_log("UMD Player on Android %d, storage access %s, library %s\n", sdk_version, allowed ? "yes" : "no", dirs);
    args[0] = "umdplayer";
    args[1] = dirs;
    args[2] = NULL;
    if (app_init(2, args) != 0)
        goto finish;
    started = 1;
    while (!should_stop()) {
        uint64_t start = plat_time_us();
        int paused;
        sync_state();
        process_input();
        pthread_mutex_lock(&lock);
        paused = !resumed;
        pthread_mutex_unlock(&lock);
        if (!window || paused) {
            /* in the background: no frames, and the audio holds still (android_paused) */
            latched = pad_buttons = key_buttons = hat_dirs = stick_dirs = 0;
            touch_down = 0;
            wait_events(100);
            continue;
        }
        if (touch_up_pending && touch_seen)
            touch_down = touch_up_pending = 0;
        if (!app_frame())
            goto finish;
        check_awake();
        wait_vsync(chor, start);
    }
    goto out;
finish:
    ANativeActivity_finish(activity);
out:
    if (started)
        app_shutdown();
    pthread_mutex_lock(&lock);
    if (queue)
        AInputQueue_detachLooper(queue);
    queue = NULL;
    window = NULL;
    running = 0;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
    (*vm)->DetachCurrentThread(vm);
    return NULL;
}

/* ---- the activity's callbacks, on the UI thread ---- */

static void wake(void)
{
    if (looper)
        ALooper_wake(looper);
}

static void on_window_created(ANativeActivity *a, ANativeWindow *w)
{
    (void)a;
    pthread_mutex_lock(&lock);
    req_window = w;
    wake();
    pthread_mutex_unlock(&lock);
}

/* The window must not be used once this returns: wait for the player's thread to let it go. */
static void on_window_destroyed(ANativeActivity *a, ANativeWindow *w)
{
    (void)a;
    (void)w;
    pthread_mutex_lock(&lock);
    req_window = NULL;
    wake();
    while (window && running)
        pthread_cond_wait(&cond, &lock);
    pthread_mutex_unlock(&lock);
}

static void on_window_resized(ANativeActivity *a, ANativeWindow *w)
{
    (void)a;
    (void)w;
    pthread_mutex_lock(&lock);
    window_changed = 1;
    wake();
    pthread_mutex_unlock(&lock);
}

static void on_queue_created(ANativeActivity *a, AInputQueue *q)
{
    (void)a;
    pthread_mutex_lock(&lock);
    req_queue = q;
    wake();
    pthread_mutex_unlock(&lock);
}

static void on_queue_destroyed(ANativeActivity *a, AInputQueue *q)
{
    (void)a;
    (void)q;
    pthread_mutex_lock(&lock);
    req_queue = NULL;
    wake();
    while (queue && running)
        pthread_cond_wait(&cond, &lock);
    pthread_mutex_unlock(&lock);
}

/* The first start asks once for the storage access (a file in the data folder remembers it);
   the library waits until the user comes back from the system's page. */
static void on_resume(ANativeActivity *a)
{
    char flag[600];
    struct stat st;
    int ask = 0;

    snprintf(flag, sizeof(flag), "%s/storage_asked", data_dir);
    pthread_mutex_lock(&lock);
    if (perm_pending)
        perm_pending = 0;
    else if (resume_count == 0 && stat(flag, &st) != 0)
        ask = 1;
    pthread_mutex_unlock(&lock);
    if (ask && !storage_allowed(a->env, a->clazz)) {
        FILE *f;
        mkdir(data_dir, 0755);
        if ((f = fopen(flag, "w")) != NULL)
            fclose(f);
        if (ask_storage(a->env, a->clazz)) {
            pthread_mutex_lock(&lock);
            perm_pending = 1;
            pthread_mutex_unlock(&lock);
        }
    }
    pthread_mutex_lock(&lock);
    resumed = 1;
    resume_count++;
    wake();
    pthread_mutex_unlock(&lock);
}

static void on_pause(ANativeActivity *a)
{
    (void)a;
    pthread_mutex_lock(&lock);
    resumed = 0;
    wake();
    pthread_mutex_unlock(&lock);
}

static void on_focus(ANativeActivity *a, int focused)
{
    if (focused)
        set_immersive(a->env, a->clazz);
}

static void on_destroy(ANativeActivity *a)
{
    (void)a;
    pthread_mutex_lock(&lock);
    destroy_req = 1;
    wake();
    pthread_mutex_unlock(&lock);
    pthread_join(app_thread, NULL);
    activity = NULL;
}

JNIEXPORT __attribute__((visibility("default"))) void ANativeActivity_onCreate(ANativeActivity *a, void *saved, size_t saved_size)
{
    AConfiguration *config = AConfiguration_new();
    pthread_attr_t attr;

    (void)saved;
    (void)saved_size;
    activity = a;
    a->callbacks->onNativeWindowCreated = on_window_created;
    a->callbacks->onNativeWindowDestroyed = on_window_destroyed;
    a->callbacks->onNativeWindowResized = on_window_resized;
    a->callbacks->onInputQueueCreated = on_queue_created;
    a->callbacks->onInputQueueDestroyed = on_queue_destroyed;
    a->callbacks->onResume = on_resume;
    a->callbacks->onPause = on_pause;
    a->callbacks->onWindowFocusChanged = on_focus;
    a->callbacks->onDestroy = on_destroy;

    snprintf(data_dir, sizeof(data_dir), "%s", a->internalDataPath ? a->internalDataPath : "");
    snprintf(ext_dir, sizeof(ext_dir), "%s", a->externalDataPath ? a->externalDataPath : "");
    sdk_version = a->sdkVersion;
    AConfiguration_fromAssetManager(config, a->assetManager);
    AConfiguration_getLanguage(config, language);
    language[2] = 0;
    if (language[0] < 'a' || language[0] > 'z')
        strcpy(language, "en");
    AConfiguration_delete(config);

    req_window = window = NULL;
    req_queue = queue = NULL;
    window_changed = resumed = destroy_req = perm_pending = resume_count = 0;
    running = 1;
    looper = NULL;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8 << 20);   /* as a desktop's main thread */
    if (pthread_create(&app_thread, &attr, app_main, NULL) != 0) {
        running = 0;
        ANativeActivity_finish(a);
    }
    pthread_attr_destroy(&attr);
}

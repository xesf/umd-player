/* dvd2umdtest: checks dvd2umd's own writers against the player's readers.
     jsc.c       programs compiled and run in vsmx.c
     pngw.c      pictures read back with png.c
     rco_write.c a small menu read back with rco.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/core/png.h"
#include "../../src/core/rco.h"
#include "../../src/core/rco_write.h"
#include "../../src/core/vsmx.h"
#include "jsc.h"
#include "pngw.h"

static int run, bad;

static void check(int ok, const char *what)
{
    run++;
    if (!ok) {
        bad++;
        printf("FAIL %s\n", what);
    }
}

static void on_log(void *user, const char *msg)
{
    (void)user;
    printf("  vsmx: %s\n", msg);
}

/* Runs a program and compares the global "r" with the text expected. */
static void js(const char *src, const char *want)
{
    char err[200], buf[64];
    uint32_t size;
    uint8_t *code = jsc_compile(src, &size, err, sizeof(err));
    vsmx *vm;
    const char *got;
    if (!code) {
        printf("  %s\n", err);
        check(strcmp(want, "ERROR") == 0, src);
        return;
    }
    vm = vs_create(code, size, on_log, NULL);
    vs_run_main(vm);
    got = vs_text(vs_global(vm, "r"), buf, sizeof(buf));
    if (strcmp(got, want) != 0)
        printf("  got %s, want %s\n", got, want);
    check(strcmp(got, want) == 0, src);
    vs_destroy(vm);
    free(code);
}

static void test_js(void)
{
    js("var r = 1 + 2 * 3 - 4;", "3");
    js("var r = (1 + 2) * 3 % 5;", "4");
    js("var r = 7 / 2;", "3");
    js("var r = 0xFFFF & 0x0FF0 | 1 ^ 3;", "4082");
    js("var r = 1 << 10 >> 3;", "128");
    js("var r = -5 + 3;", "-2");
    js("var r = 10 - 3 - 2;", "5");
    js("var r = \"a\" + 5 + 'b';", "a5b");
    js("var r = 0; if (2 > 1 && 3 > 2) r = 1; else r = 2;", "1");
    js("var r = 0; if (2 > 1 && 3 < 2) r = 1; else r = 2;", "2");
    js("var r = 0; if (2 < 1 || 3 > 2) r = 1; else r = 2;", "1");
    js("var r = 0; if (2 < 1 || 3 < 2) r = 1; else r = 2;", "2");
    js("var r = 0; if (1 == 1 && (2 < 1 || 3 > 2) && 1) r = 1;", "1");
    js("var r = 0; if ((1 == 2 && 1) || (1 == 1 && 1)) r = 5;", "5");
    js("var r = 0; if (1 == 2 && 1 || 0 || 1 == 1 && 0) r = 5; else r = 6;", "6");
    js("var r = 0; if (!(1 == 2)) r = 5;", "5");
    js("var r = 0; if ((r & 1) == 0) r = 5;", "5");
    js("var i, r = 0; for (i = 0; i < 10; i++) { if (i == 3) continue; if (i == 6) break; r = r + i; }", "12");
    js("var i = 0, r = 0; while (i < 5) { i++; if (i == 2) continue; r += i; }", "13");
    js("var r = 0; var i, k; for (i = 0; i < 3; i++) for (k = 0; k < 4; k++) { if (k == 2) break; r += 1; }", "6");
    js("function f(a, b) { var c = a * b; return c + 1; } var r = f(3, 4);", "13");
    js("function f(n) { if (n < 2) return n; return f(n - 1) + f(n - 2); } var r = f(12);", "144");
    js("var x = 1; function f() { var x = 5; g(); return x; } function g() { x = 9; } var r = f() * 10 + x;", "59");
    js("var a = [1, 2, [3, 4]]; a[1] = 7; var r = a[1] * 100 + a[2][1] * 10 + a.length;", "743");
    js("var a = [0, 0]; a[1]++; ++a[1]; a[0]--; var r = a[1] - a[0];", "3");
    js("var f = function (a) { return a + 1; }; var r = f(1);", "2");
    js("function p() { return 41; } var t = [0, p]; var r = t[1]() + 1;", "42");
    js("var r = 5 > 3 ? 5 < 3 ? 1 : 2 : 3;", "2");
    js("var o = [1]; o.k = function (a, b) { return a - b; }; var r = o.k(9, 2);", "7");
    js("var r = Math.floor(2.5);", "2");
    js("function f(a) { a = a + 1; return a; } var r = f(1) + f(2) * f(3);", "14");
    js("function f() { } var r = f() == undefined ? 1 : 0;", "1");
    js("var r = 65535 >= 65535 && 1 ? 1 : 0;", "ERROR");
    js("var r = 1 +;", "ERROR");
}

static void test_png(void)
{
    enum { W = 157, H = 61 };
    static uint8_t in[W * H * 4], out[W * H * 4], work[(W * 8 + 1) * H];
    static const uint8_t c[5][4] = {{0, 0, 0, 0}, {255, 0, 0, 255}, {0, 200, 0, 128}, {255, 255, 255, 255}, {9, 8, 7, 34}};
    uint32_t size, seed = 1;
    uint8_t *png;
    int w = 0, h = 0, same = 1;

    for (int kind = 0; kind < 2; kind++) {
        for (int i = 0; i < W * H; i++) {
            seed = seed * 1103515245 + 12345;
            memcpy(in + i * 4, c[kind ? seed >> 16 & 3 : i / 97 % 5], 4);
        }
        png = pngw_16(in, W, H, &size);
        check(png && png_info(png, size, &w, &h) == 0 && w == W && h == H, "png size");
        check(png && png_decode(png, size, out, W * 4, work, sizeof(work)) == 0, "png decodes");
        for (int i = 0; i < W * H; i++)
            same &= in[i * 4 + 3] == out[i * 4 + 3] && (!in[i * 4 + 3] || memcmp(in + i * 4, out + i * 4, 4) == 0);
        check(same, kind ? "png noise pixels" : "png run pixels");
        if (!kind)
            check(size < 1500, "png compresses runs");
        free(png);
    }
    {
        /* reduced to 16 colours: every pixel close */
        int worst = 0;
        for (int i = 0; i < W * H; i++) {
            in[i * 4] = in[i * 4 + 1] = in[i * 4 + 2] = (uint8_t)(i % W * 255 / W);
            in[i * 4 + 3] = 255;
        }
        png = pngw_16(in, W, H, &size);
        png_decode(png, size, out, W * 4, work, sizeof(work));
        for (int i = 0; i < W * H; i++)
            if (abs(in[i * 4] - out[i * 4]) > worst)
                worst = abs(in[i * 4] - out[i * 4]);
        check(worst <= 24, "png reduced to 16 greys");
        free(png);
    }
    {
        uint8_t *s = pngw_scale(in, W, H, 0, 0, W, H, W, H), *t;
        check(s && memcmp(s, in, sizeof(in)) == 0, "scale 1:1 is a copy");
        t = pngw_scale(in, W, H, 10, 5, 10 + W * 2, 5 + H * 2, W * 2 + 20, H * 2 + 10);
        check(t && t[3] == 0 && t[((5 + H) * (W * 2 + 20) + 10 + W) * 4 + 3] == 255, "scale places the picture");
        free(s);
        free(t);
    }
}

static void test_rco(void)
{
    rco w, r;
    rco_image im[2] = {{"one", (const uint8_t *)"12345", 5}, {"two", (const uint8_t *)"abcdefgh", 8}};
    rco_object o[5];
    uint32_t size;
    uint8_t *f;

    memset(&w, 0, sizeof(w));
    memset(o, 0, sizeof(o));
    for (int i = 0; i < 5; i++) {
        o[i].parent = i == 0 || i == 3 ? -1 : i < 3 ? 0 : 3;
        o[i].image = -1;
        o[i].init.object = o[i].init.anim = -1;
        for (int k = 0; k < RCO_BTN_ACTIONS; k++)
            o[i].action[k].object = o[i].action[k].anim = -1;
        for (int k = 0; k < 4; k++)
            o[i].color[k] = 1;
        for (int k = 0; k < 3; k++)
            o[i].scale[k] = 1;
    }
    o[0].kind = o[3].kind = RCO_PAGE;
    o[1].kind = RCO_PLANE;
    o[2].kind = o[4].kind = RCO_BUTTON;
    o[0].name = "p0"; o[1].name = "h1"; o[2].name = "b1"; o[3].name = "p1"; o[4].name = "b2";
    o[0].action[RCO_PAGE_CANCEL].event = "script:/main/back";
    o[1].pos[0] = -10.5f; o[1].size[0] = 100; o[1].size[1] = 20; o[1].image = 1; o[1].color[3] = 0;
    o[2].image = 0;
    o[2].action[RCO_BTN_PUSH].event = "script:/main/b1";
    o[2].action[RCO_BTN_DOWN].object = 4;
    w.images = im; w.image_count = 2;
    w.objects = o; w.object_count = 5;
    w.script = (const uint8_t *)"VSMXscript"; w.script_size = 10;
    f = rco_write(&w, "main", &size);
    check(f && rco_parse(&r, f, size) == 0, "rco parses");
    if (!f)
        return;
    check(r.image_count == 2 && r.object_count == 5, "rco counts");
    check(r.script && r.script_size == 10 && memcmp(r.script, "VSMXscript", 10) == 0, "rco script");
    {
        uint32_t at = f[0x14] | (uint32_t)f[0x15] << 8;
        check(f[at] == 1 && f[at + 1] == 2 && f[at + 8] == 0x28, "rco header points at the script, as the PSP reads it");
    }
    check(r.images[1].size == 8 && memcmp(r.images[1].data, "abcdefgh", 8) == 0, "rco image data");
    for (int i = 0; i < 5; i++) {
        const rco_object *a = &o[i], *b = &r.objects[i];
        int same = a->kind == b->kind && strcmp(a->name, b->name) == 0 && a->parent == b->parent && a->image == b->image;
        if (a->kind != RCO_PAGE)
            same &= memcmp(a->pos, b->pos, sizeof(a->pos)) == 0 && memcmp(a->color, b->color, sizeof(a->color)) == 0 &&
                    memcmp(a->size, b->size, sizeof(a->size)) == 0;
        for (int k = 0; k < (a->kind == RCO_PAGE ? RCO_PAGE_ACTIONS : a->kind == RCO_BUTTON ? RCO_BTN_ACTIONS : 0); k++) {
            same &= a->action[k].object == b->action[k].object;
            same &= !a->action[k].event == !b->action[k].event;
            if (a->action[k].event && b->action[k].event)
                same &= strcmp(a->action[k].event, b->action[k].event) == 0;
        }
        check(same, a->name);
    }
    {
        /* every named object is found through the hash table, as the PSP looks it up */
        uint32_t at = f[0x70] | (uint32_t)f[0x71] << 8 | (uint32_t)f[0x72] << 16, n = (uint32_t)(f[0x74] | f[0x75] << 8) / 4, seen = 0;
        for (uint32_t i = 0; i < n; i++)
            seen += (f[at + 4 * i] | f[at + 4 * i + 1] | f[at + 4 * i + 2] | f[at + 4 * i + 3]) != 0;
        check(n == 5 && seen == 5, "rco object hash table");
    }
    rco_free(&r);
    free(f);
}

int main(void)
{
    test_js();
    test_png();
    test_rco();
    printf("%d of %d checks passed\n", run - bad, run);
    return bad != 0;
}

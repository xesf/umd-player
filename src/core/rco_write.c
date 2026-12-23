#include "rco_write.h"

#include <stdlib.h>
#include <string.h>

#define HEADER    0xA4
#define ENTRY     0x28
#define NONE      0xFFFFFFFFu
#define REF_NONE  0xFFFFu
#define REF_EVENT 0x400u
#define REF_IMAGE 0x402u
#define REF_OBJ   0x409u

enum { T_MAIN = 1, T_SCRIPT = 2, T_IMAGE = 4, T_OBJECT = 8 };

typedef struct buf {
    uint8_t *p;
    uint32_t len, cap;
    int failed;
} buf;

static uint32_t room(buf *b, uint32_t n)
{
    uint32_t at = b->len;
    if (b->len + n > b->cap) {
        uint32_t cap = b->cap ? b->cap : 65536;
        uint8_t *p;
        while (b->len + n > cap)
            cap *= 2;
        if ((p = realloc(b->p, cap)) == NULL) {
            b->failed = 1;
            b->len = 0;
            return 0;
        }
        b->p = p;
        b->cap = cap;
    }
    memset(b->p + at, 0, n);
    b->len += n;
    return at;
}

static void set32(buf *b, uint32_t at, uint32_t v)
{
    if (b->failed)
        return;
    b->p[at] = (uint8_t)v;
    b->p[at + 1] = (uint8_t)(v >> 8);
    b->p[at + 2] = (uint8_t)(v >> 16);
    b->p[at + 3] = (uint8_t)(v >> 24);
}

static void add32(buf *b, uint32_t v)
{
    uint32_t at = room(b, 4);
    set32(b, at, v);
}

static void addf(buf *b, float f)
{
    uint32_t v;
    memcpy(&v, &f, 4);
    add32(b, v);
}

static void add_bytes(buf *b, const void *d, uint32_t n)
{
    uint32_t at = room(b, (n + 3) & ~3u);
    if (!b->failed && n)
        memcpy(b->p + at, d, n);
}

/* A string table: each string once. */
static uint32_t add_string(buf *b, const char *s)
{
    uint32_t n, at;
    for (uint32_t i = 0; i < b->len; i += (uint32_t)strlen((char *)b->p + i) + 1)
        if (strcmp((char *)b->p + i, s) == 0)
            return i;
    n = (uint32_t)strlen(s) + 1;
    at = room(b, n);
    if (!b->failed)
        memcpy(b->p + at, s, n);
    return at;
}

/* An entry's 0x28-byte head. table: a table's root entry (its size is given as the entry size;
   other entries give the head's size, and the entry size only when they have children). */
static uint32_t entry(buf *b, int type, int sub, uint32_t label, int table, uint32_t children, uint32_t parent)
{
    uint32_t at = room(b, ENTRY);
    if (b->failed)
        return 0;
    b->p[at] = (uint8_t)sub;
    b->p[at + 1] = (uint8_t)type;
    set32(b, at + 0x04, label);
    set32(b, at + 0x08, table ? 0 : ENTRY);
    set32(b, at + 0x0C, table ? ENTRY : 0);
    set32(b, at + 0x10, children);
    set32(b, at + 0x1C, at - parent);
    return at;
}

/* Links an entry to the sibling written after it. */
static void link_next(buf *b, uint32_t at, uint32_t next)
{
    set32(b, at + 0x14, next - at);
}

static uint32_t prime_from(uint32_t n)
{
    if (n <= 2)
        return 2;
    for (n |= 1;; n += 2) {
        uint32_t k = 3;
        while (k * k <= n && n % k)
            k += 2;
        if (k * k > n)
            return n;
    }
}

static void hash_table(buf *b, const uint32_t *offsets, const char *const *names, uint32_t n, uint32_t header_at)
{
    uint32_t slots = prime_from(n), at = room(b, slots * 4);
    uint32_t *t = calloc(slots, 4);
    if (!t || b->failed) {
        free(t);
        b->failed = 1;
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t h = 0;
        if (!names[i])
            continue;
        for (const char *c = names[i]; *c; c++)
            h += (uint8_t)*c;
        for (h %= slots; t[h]; h = h + 1 < slots ? h + 1 : 0)
            ;
        t[h] = offsets[i];
    }
    for (uint32_t i = 0; i < slots; i++)
        set32(b, at + 4 * i, t[i]);
    free(t);
    set32(b, header_at, at);
    set32(b, header_at + 4, slots * 4);
}

typedef struct writer {
    const rco *r;
    buf out, labels, events;
    uint32_t *obj_at;                    /* each object's entry */
    uint32_t *img_at;
    const char **names;
} writer;

/* A reference to be: objects are filled in once every one has its place. */
static void add_action(writer *w, const rco_action *a)
{
    if (a->event) {
        add32(&w->out, REF_EVENT);
        add32(&w->out, add_string(&w->events, a->event));
    } else if (a->object >= 0) {
        add32(&w->out, REF_OBJ);
        add32(&w->out, (uint32_t)a->object);
    } else {
        add32(&w->out, REF_NONE);
        add32(&w->out, NONE);
    }
}

static uint32_t add_object(writer *w, int i, uint32_t parent)
{
    const rco *r = w->r;
    const rco_object *o = &r->objects[i];
    uint32_t children = 0, at, prev = 0;

    for (int c = 0; c < r->object_count; c++)
        children += r->objects[c].parent == i;
    at = entry(&w->out, T_OBJECT, o->kind, o->name ? add_string(&w->labels, o->name) : NONE, 0, children, parent);
    w->obj_at[i] = at;
    if (o->kind == RCO_PAGE) {
        add32(&w->out, 0);
        for (int k = 0; k < RCO_PAGE_ACTIONS; k++)
            add_action(w, &o->action[k]);
    } else {
        for (int k = 0; k < 3; k++)
            addf(&w->out, o->pos[k]);
        for (int k = 0; k < 4; k++)
            addf(&w->out, o->color[k]);
        for (int k = 0; k < 3; k++)
            addf(&w->out, o->size[k]);
        for (int k = 0; k < 3; k++)
            addf(&w->out, o->scale[k]);
        add32(&w->out, (uint32_t)o->anchor);
        add_action(w, &o->init);
        if (o->kind == RCO_PLANE || o->kind == RCO_BUTTON) {
            add32(&w->out, o->image >= 0 ? REF_IMAGE : REF_NONE);
            add32(&w->out, o->image >= 0 ? w->img_at[o->image] : NONE);
        }
        if (o->kind == RCO_BUTTON)
            for (int k = 0; k < RCO_BTN_ACTIONS; k++)
                add_action(w, &o->action[k]);
        if (o->kind == RCO_PLANE || o->kind == RCO_BUTTON)
            add32(&w->out, 0);
    }
    if (children)
        set32(&w->out, at + 0x0C, w->out.len - at);
    for (int c = 0; c < r->object_count; c++)
        if (r->objects[c].parent == i) {
            uint32_t ch = add_object(w, c, at);
            if (prev) {
                link_next(&w->out, prev, ch);
                set32(&w->out, ch + 0x18, ch - prev);
            }
            prev = ch;
        }
    return at;
}

/* Object references hold indexes until now: put the entries' offsets in. */
static void fix_refs(writer *w)
{
    for (int i = 0; i < w->r->object_count; i++) {
        const rco_object *o = &w->r->objects[i];
        uint32_t at = w->obj_at[i] + ENTRY;
        int n = o->kind == RCO_PAGE ? RCO_PAGE_ACTIONS : o->kind == RCO_BUTTON ? RCO_BTN_ACTIONS : 0;
        at += o->kind == RCO_PAGE ? 4 : 72;
        for (int k = 0; k < n; k++)
            if (!o->action[k].event && o->action[k].object >= 0)
                set32(&w->out, at + 8 * (uint32_t)k + 4, w->obj_at[o->action[k].object]);
    }
}

uint8_t *rco_write(const rco *r, const char *script_name, uint32_t *size)
{
    writer w;
    buf *b = &w.out;
    uint32_t main_at, script, img = NONE, obj, prev = 0, img_data = 0, pages = 0;
    int count = r->object_count > r->image_count ? r->object_count : r->image_count;

    memset(&w, 0, sizeof(w));
    w.r = r;
    w.obj_at = calloc((size_t)r->object_count + 1, 4);
    w.img_at = calloc((size_t)r->image_count + 1, 4);
    w.names = calloc((size_t)count + 1, sizeof(char *));
    if (!w.obj_at || !w.img_at || !w.names) {
        b->failed = 1;
        goto out;
    }
    room(b, HEADER);
    memcpy(b->p, "\0PRF", 4);
    set32(b, 0x04, 0x71);
    set32(b, 0x0C, 1);                   /* no compression, a UMD's file */
    for (uint32_t at = 0x10; at < 0x38; at += 4)
        set32(b, at, NONE);
    for (uint32_t at = 0x50; at < 0x98; at += 8)
        set32(b, at, NONE);
    for (uint32_t at = 0x98; at < HEADER; at += 4)
        set32(b, at, NONE);

    main_at = entry(b, T_MAIN, 1, add_string(&w.labels, "main"), 1, r->image_count ? 3 : 2, HEADER);
    set32(b, main_at + 0x1C, 0);
    set32(b, 0x10, main_at);

    /* The script has no table entry around it: the PSP reads it at this offset itself. */
    script = entry(b, T_SCRIPT, 1, add_string(&w.labels, script_name), 0, 0, main_at);
    set32(b, 0x14, script);
    add32(b, 0);
    add32(b, r->script_size);
    add_bytes(b, r->script, r->script_size);
    prev = script;

    if (r->image_count) {
        uint32_t last = 0;
        img = entry(b, T_IMAGE, 0, NONE, 1, (uint32_t)r->image_count, main_at);
        link_next(b, prev, img);
        prev = img;
        set32(b, 0x24, img);
        for (int i = 0; i < r->image_count; i++) {
            const rco_image *im = &r->images[i];
            uint32_t at = entry(b, T_IMAGE, 1, add_string(&w.labels, im->name), 0, 0, img);
            w.img_at[i] = at;
            add32(b, 0);                 /* PNG, not compressed */
            add32(b, im->size);
            add32(b, img_data);
            img_data += (im->size + 3) & ~3u;
            if (last) {
                link_next(b, last, at);
                set32(b, at + 0x18, at - last);
            }
            last = at;
        }
    }

    for (int i = 0; i < r->object_count; i++)
        pages += r->objects[i].parent < 0;
    obj = entry(b, T_OBJECT, 0, NONE, 1, pages, main_at);
    link_next(b, prev, obj);
    set32(b, 0x30, obj);
    {
        uint32_t last = 0;
        for (int i = 0; i < r->object_count; i++)
            if (r->objects[i].parent < 0) {
                uint32_t at = add_object(&w, i, obj);
                if (last) {
                    link_next(b, last, at);
                    set32(b, at + 0x18, at - last);
                }
                last = at;
            }
    }
    fix_refs(&w);

    if (r->image_count) {
        for (int i = 0; i < r->image_count; i++)
            w.names[i] = r->images[i].name;
        hash_table(b, w.img_at, w.names, (uint32_t)r->image_count, 0x58);
    }
    for (int i = 0; i < r->object_count; i++)
        w.names[i] = r->objects[i].name;
    hash_table(b, w.obj_at, w.names, (uint32_t)r->object_count, 0x70);

    set32(b, 0x38, b->len);              /* no text: the pointer is the labels' */
    set32(b, 0x3C, 0);
    set32(b, 0x40, b->len);
    set32(b, 0x44, (w.labels.len + 3) & ~3u);
    add_bytes(b, w.labels.p, w.labels.len);
    if (w.events.len == 0)
        room(&w.events, 4);
    set32(b, 0x48, b->len);
    set32(b, 0x4C, (w.events.len + 3) & ~3u);
    add_bytes(b, w.events.p, w.events.len);
    if (r->image_count) {
        set32(b, 0x80, b->len);
        set32(b, 0x84, img_data);
        for (int i = 0; i < r->image_count; i++)
            add_bytes(b, r->images[i].data, r->images[i].size);
    }
out:
    free(w.obj_at);
    free(w.img_at);
    free(w.names);
    if (b->failed || w.labels.failed || w.events.failed) {
        free(b->p);
        b->p = NULL;
    }
    free(w.labels.p);
    free(w.events.p);
    *size = b->len;
    return b->p;
}

static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

uint32_t rco_tables(const uint8_t *file, uint32_t size)
{
    return (get32(file + 0x80) == NONE ? size : get32(file + 0x80)) - HEADER;
}

uint8_t *rco_pack(const uint8_t *file, const uint8_t *z, uint32_t zsize, uint32_t *size)
{
    buf b = {0};
    uint32_t tables = rco_tables(file, *size), images;
    add_bytes(&b, file, HEADER);
    add32(&b, zsize);
    add32(&b, tables);
    add32(&b, 0);                        /* the longest text: there is none */
    add_bytes(&b, z, zsize);
    images = b.len;
    add_bytes(&b, file + HEADER + tables, *size - HEADER - tables);
    if (b.failed) {
        free(b.p);
        return NULL;
    }
    b.p[0x0C] = 0x11;
    set32(&b, 0x38, images);
    if (get32(file + 0x80) != NONE)
        set32(&b, 0x80, images);
    *size = b.len;
    return b.p;
}

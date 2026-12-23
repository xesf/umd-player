/* JavaScript subset to VSMX: see jsc.h. One pass, recursive descent. An expression leaves a
   value or a reference on the script's stack; instructions read references as they need. */
#include "jsc.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TK_END, TK_NUM, TK_FLOAT, TK_STR, TK_NAME, TK_OP };

typedef struct strings {
    char **s;
    int n, cap;
} strings;

typedef struct loop {
    struct loop *up;
    int breaks[64], nbreak, conts[64], ncont;
} loop;

typedef struct comp {
    const char *p;
    int line;
    int tok;
    char text[256];
    double num;
    uint32_t *code;                    /* opcode and operand pairs */
    uint32_t n, cap;
    strings names, props, texts;
    char locals[64][32];               /* slot 0 is the arguments array */
    int nlocal, in_func;
    loop *loop;
    char *err;
    int err_size;
    jmp_buf fail;
} comp;

static void fail(comp *c, const char *fmt, ...)
{
    va_list ap;
    int n = snprintf(c->err, (size_t)c->err_size, "line %d: ", c->line);
    va_start(ap, fmt);
    vsnprintf(c->err + n, (size_t)(c->err_size - n), fmt, ap);
    va_end(ap);
    longjmp(c->fail, 1);
}

static uint32_t emit(comp *c, uint32_t op, uint32_t val)
{
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 4096;
        c->code = realloc(c->code, c->cap * 8);
    }
    c->code[2 * c->n] = op;
    c->code[2 * c->n + 1] = val;
    return c->n++;
}

static void patch(comp *c, uint32_t at) { c->code[2 * at + 1] = c->n; }

static uint32_t intern(strings *t, const char *s)
{
    for (int i = 0; i < t->n; i++)
        if (strcmp(t->s[i], s) == 0)
            return (uint32_t)i;
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 64;
        t->s = realloc(t->s, (size_t)t->cap * sizeof(char *));
    }
    t->s[t->n] = malloc(strlen(s) + 1);
    strcpy(t->s[t->n], s);
    return (uint32_t)t->n++;
}

static int is_name(int ch, int first)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || (!first && ch >= '0' && ch <= '9');
}

static void next(comp *c)
{
    static const char *const ops[] = {">>>", "===", "!==", "&&", "||", "==", "!=", "<=", ">=", "<<", ">>", "+=", "-=",
                                      "++", "--"};
    int n = 0;
    for (;;) {
        if (*c->p == '\n')
            c->line++;
        if (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n') {
            c->p++;
        } else if (c->p[0] == '/' && c->p[1] == '/') {
            while (*c->p && *c->p != '\n')
                c->p++;
        } else if (c->p[0] == '/' && c->p[1] == '*') {
            for (c->p += 2; *c->p && !(c->p[0] == '*' && c->p[1] == '/'); c->p++)
                c->line += *c->p == '\n';
            if (*c->p)
                c->p += 2;
        } else {
            break;
        }
    }
    c->text[0] = 0;
    if (!*c->p) {
        c->tok = TK_END;
        return;
    }
    if (*c->p >= '0' && *c->p <= '9') {
        char *end;
        if (c->p[0] == '0' && (c->p[1] | 32) == 'x') {
            c->num = (double)strtoul(c->p, &end, 16);
            c->tok = TK_NUM;
        } else {
            c->num = strtod(c->p, &end);
            c->tok = TK_NUM;
            for (const char *q = c->p; q < end; q++)
                if (*q == '.')
                    c->tok = TK_FLOAT;
        }
        c->p = end;
        return;
    }
    if (is_name((unsigned char)*c->p, 1)) {
        while (is_name((unsigned char)*c->p, 0) && n < 255)
            c->text[n++] = *c->p++;
        c->text[n] = 0;
        c->tok = TK_NAME;
        return;
    }
    if (*c->p == '"' || *c->p == '\'') {
        char q = *c->p++;
        while (*c->p && *c->p != q && n < 255)
            c->text[n++] = *c->p++;
        if (*c->p != q)
            fail(c, "a string does not end");
        c->p++;
        c->text[n] = 0;
        c->tok = TK_STR;
        return;
    }
    c->tok = TK_OP;
    for (unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
        if (strncmp(c->p, ops[i], strlen(ops[i])) == 0) {
            strcpy(c->text, ops[i]);
            c->p += strlen(ops[i]);
            return;
        }
    c->text[0] = *c->p++;
    c->text[1] = 0;
}

static int is(const comp *c, const char *s) { return (c->tok == TK_OP || c->tok == TK_NAME) && strcmp(c->text, s) == 0; }

static int take(comp *c, const char *s)
{
    if (!is(c, s))
        return 0;
    next(c);
    return 1;
}

static void need(comp *c, const char *s)
{
    if (!take(c, s))
        fail(c, "expected '%s', found '%s'", s, c->tok == TK_END ? "the end" : c->text);
}

static void expression(comp *c);
static void assignment(comp *c);
static void statement(comp *c);
static uint32_t function(comp *c);

static void name_ref(comp *c, const char *s)
{
    for (int i = 1; c->in_func && i < c->nlocal; i++)
        if (strcmp(c->locals[i], s) == 0) {
            emit(c, 0x2D, (uint32_t)i);
            return;
        }
    emit(c, 0x2E, intern(&c->names, s));
}

static int arguments(comp *c)
{
    int n = 0;
    while (!is(c, ")")) {
        assignment(c);
        n++;
        if (!take(c, ","))
            break;
    }
    need(c, ")");
    return n;
}

static void primary(comp *c)
{
    char s[256];
    if (c->tok == TK_NUM) {
        emit(c, 0x26, (uint32_t)(int64_t)c->num);
        next(c);
    } else if (c->tok == TK_FLOAT) {
        float f = (float)c->num;
        uint32_t v;
        memcpy(&v, &f, 4);
        emit(c, 0x27, v);
        next(c);
    } else if (c->tok == TK_STR) {
        emit(c, 0x28, intern(&c->texts, c->text));
        next(c);
    } else if (take(c, "(")) {
        expression(c);
        need(c, ")");
    } else if (take(c, "[")) {
        emit(c, 0x2B, 0);
        while (!is(c, "]")) {
            assignment(c);
            emit(c, 0x38, 0);
            if (!take(c, ","))
                break;
        }
        need(c, "]");
    } else if (c->tok == TK_NAME) {
        strcpy(s, c->text);
        next(c);
        if (strcmp(s, "true") == 0 || strcmp(s, "false") == 0)
            emit(c, 0x25, s[0] == 't');
        else if (strcmp(s, "this") == 0)
            emit(c, 0x2C, 0);
        else if (strcmp(s, "undefined") == 0)
            emit(c, 0x23, 0);
        else
            name_ref(c, s);
    } else {
        fail(c, "unexpected '%s'", c->tok == TK_END ? "end" : c->text);
    }
}

static void postfix(comp *c)
{
    char s[256];
    primary(c);
    for (;;) {
        if (take(c, ".")) {
            if (c->tok != TK_NAME)
                fail(c, "expected a property name");
            strcpy(s, c->text);
            next(c);
            if (take(c, "(")) {
                emit(c, 0x30, intern(&c->props, s));
                emit(c, 0x3D, (uint32_t)arguments(c));
            } else {
                emit(c, 0x2F, intern(&c->props, s));
            }
        } else if (take(c, "[")) {
            expression(c);
            need(c, "]");
            if (take(c, "(")) {
                emit(c, 0x35, 0);
                emit(c, 0x3D, (uint32_t)arguments(c));
            } else {
                emit(c, 0x34, 0);
            }
        } else if (take(c, "(")) {
            emit(c, 0x3C, (uint32_t)arguments(c));
        } else if (take(c, "++")) {
            emit(c, 0x0C, 0);
        } else if (take(c, "--")) {
            emit(c, 0x0D, 0);
        } else {
            return;
        }
    }
}

static void unary(comp *c)
{
    if (take(c, "-")) {
        unary(c);
        emit(c, 0x08, 0);
    } else if (take(c, "!")) {
        unary(c);
        emit(c, 0x09, 0);
    } else if (take(c, "~")) {
        unary(c);
        emit(c, 0x1C, 0);
    } else if (take(c, "++")) {
        unary(c);
        emit(c, 0x0A, 0);
    } else if (take(c, "--")) {
        unary(c);
        emit(c, 0x0B, 0);
    } else {
        postfix(c);
    }
}

static const struct { const char *s; int level; uint32_t op; } binary_ops[] = {
    {"|", 1, 0x1B}, {"^", 2, 0x1A}, {"&", 3, 0x19},
    {"==", 4, 0x0E}, {"!=", 4, 0x0F}, {"===", 4, 0x10}, {"!==", 4, 0x11},
    {"<", 5, 0x12}, {"<=", 5, 0x13}, {">=", 5, 0x14}, {">", 5, 0x15},
    {"<<", 6, 0x1D}, {">>", 6, 0x1E}, {">>>", 6, 0x1F},
    {"+", 7, 0x02}, {"-", 7, 0x03}, {"*", 8, 0x04}, {"/", 8, 0x05}, {"%", 8, 0x06}};

static void binary(comp *c, int level)
{
    unary(c);
    for (;;) {
        unsigned i = 0, n = sizeof(binary_ops) / sizeof(binary_ops[0]);
        while (i < n && !(c->tok == TK_OP && strcmp(c->text, binary_ops[i].s) == 0))
            i++;
        if (i == n || binary_ops[i].level < level)
            return;
        next(c);
        binary(c, binary_ops[i].level + 1);
        emit(c, binary_ops[i].op, 0);
    }
}

/* A condition as jumps: collects the instructions to patch for false. In "a && b" either one
   false leaves; in "a || b" a true skips what follows. */
typedef struct jumps {
    uint32_t at[32];
    int n;
} jumps;

static void add_jump(comp *c, jumps *j, uint32_t at)
{
    if (j->n == 32)
        fail(c, "the condition is too long");
    j->at[j->n++] = at;
}

static void cond_or(comp *c, jumps *no);

static void cond_term(comp *c, jumps *no)
{
    /* A parenthesis that holds && or || is a condition of its own. */
    if (is(c, "(")) {
        int depth = 0, logic = 0;
        const char *q = c->p;
        for (depth = 1; *q && depth; q++) {
            depth += (*q == '(') - (*q == ')');
            logic |= depth > 0 && ((q[0] == '&' && q[1] == '&') || (q[0] == '|' && q[1] == '|'));
        }
        while (*q == ' ')
            q++;
        if (logic && (*q == ')' || (q[0] == '&' && q[1] == '&') || (q[0] == '|' && q[1] == '|') || *q == '?')) {
            next(c);
            cond_or(c, no);
            need(c, ")");
            return;
        }
    }
    binary(c, 1);
    add_jump(c, no, emit(c, 0x3B, 0));
}

static void cond_and(comp *c, jumps *no)
{
    cond_term(c, no);
    while (take(c, "&&"))
        cond_term(c, no);
}

static void cond_or(comp *c, jumps *no)
{
    jumps yes = {{0}, 0}, part = {{0}, 0};
    cond_and(c, &part);
    while (take(c, "||")) {
        add_jump(c, &yes, emit(c, 0x39, 0));
        for (int i = 0; i < part.n; i++)
            patch(c, part.at[i]);
        part.n = 0;
        cond_and(c, &part);
    }
    for (int i = 0; i < part.n; i++)
        add_jump(c, no, part.at[i]);
    for (int i = 0; i < yes.n; i++)
        patch(c, yes.at[i]);
}

static void assignment(comp *c)
{
    if (is(c, "function")) {
        /* a function as a value */
        uint32_t f = function(c);
        (void)f;
        return;
    }
    binary(c, 1);
    if (take(c, "?")) {
        uint32_t no = emit(c, 0x3B, 0), end;
        assignment(c);
        need(c, ":");
        end = emit(c, 0x39, 0);
        patch(c, no);
        assignment(c);
        patch(c, end);
    } else if (is(c, "=") || is(c, "+=") || is(c, "-=")) {
        uint32_t last = c->code[2 * (c->n - 1)] & 0xFF;
        char op = c->text[0];
        if (last != 0x2D && last != 0x2E && last != 0x2F && last != 0x34)
            fail(c, "cannot assign to this");
        next(c);
        if (op != '=') {
            /* x += v is x = x + v; only plain names, so that nothing runs twice */
            if (last != 0x2D && last != 0x2E)
                fail(c, "%c= needs a plain name", op);
            emit(c, c->code[2 * (c->n - 1)], c->code[2 * (c->n - 1) + 1]);
            assignment(c);
            emit(c, op == '+' ? 0x02 : 0x03, 0);
        } else if (last == 0x2F || last == 0x34) {
            /* The PSP sets a property with an instruction of its own: assigning to a reference
               changes only a copy when the object is the player's (controller.onMenu = ...). */
            uint32_t key = c->code[2 * --c->n + 1];
            assignment(c);
            emit(c, last == 0x2F ? 0x31 : 0x36, key);
            return;
        } else {
            assignment(c);
        }
        emit(c, 0x01, 0);
    }
    if (is(c, "&&") || is(c, "||"))
        fail(c, "%s outside a condition", c->text);
}

static void expression(comp *c) { assignment(c); }

/* function name(a, b) { ... } or function (a, b) { ... }: pushes the function. */
static uint32_t function(comp *c)
{
    char name[256] = "", saved[64][32];
    int saved_n = c->nlocal, saved_in = c->in_func, params = 0;
    loop *saved_loop = c->loop;
    uint32_t fn, over;

    need(c, "function");
    if (c->tok == TK_NAME) {
        strcpy(name, c->text);
        next(c);
        emit(c, 0x2E, intern(&c->names, name));
    }
    memcpy(saved, c->locals, sizeof(saved));
    c->nlocal = 1;
    c->in_func = 1;
    c->loop = NULL;
    c->locals[0][0] = 0;
    need(c, "(");
    while (!is(c, ")")) {
        if (c->tok != TK_NAME || strlen(c->text) > 31)
            fail(c, "bad parameter");
        strcpy(c->locals[c->nlocal++], c->text);
        params++;
        next(c);
        if (!take(c, ","))
            break;
    }
    need(c, ")");
    fn = emit(c, 0x2A, 0);
    if (name[0]) {
        emit(c, 0x01, 0);
        emit(c, 0x22, 0);
    }
    over = emit(c, 0x39, 0);
    patch(c, fn);
    need(c, "{");
    while (!is(c, "}"))
        statement(c);
    next(c);
    emit(c, 0x23, 0);
    emit(c, 0x3F, 0);
    patch(c, over);
    c->code[2 * fn] = 0x2A | (uint32_t)params << 8 | (uint32_t)c->nlocal << 24;
    memcpy(c->locals, saved, sizeof(saved));
    c->nlocal = saved_n;
    c->in_func = saved_in;
    c->loop = saved_loop;
    return fn;
}

static void var_list(comp *c)
{
    do {
        char s[256];
        if (c->tok != TK_NAME)
            fail(c, "expected a name after var");
        strcpy(s, c->text);
        next(c);
        if (c->in_func) {
            int i = 1;
            while (i < c->nlocal && strcmp(c->locals[i], s) != 0)
                i++;
            if (i == c->nlocal) {
                if (c->nlocal == 64 || strlen(s) > 31)
                    fail(c, "too many locals");
                strcpy(c->locals[c->nlocal++], s);
            }
        }
        if (take(c, "=")) {
            name_ref(c, s);
            assignment(c);
            emit(c, 0x01, 0);
            emit(c, 0x22, 0);
        }
    } while (take(c, ","));
}

static void loop_end(comp *c, loop *l, uint32_t cont_at)
{
    for (int i = 0; i < l->ncont; i++)
        c->code[2 * l->conts[i] + 1] = cont_at;
    for (int i = 0; i < l->nbreak; i++)
        patch(c, (uint32_t)l->breaks[i]);
    c->loop = l->up;
}

static void statement(comp *c)
{
    if (take(c, ";"))
        return;
    if (take(c, "{")) {
        while (!is(c, "}"))
            statement(c);
        next(c);
        return;
    }
    if (take(c, "var")) {
        var_list(c);
        need(c, ";");
        return;
    }
    if (is(c, "function")) {
        if (c->in_func)
            fail(c, "a function inside a function: assign it instead");
        function(c);
        return;
    }
    if (take(c, "if")) {
        jumps no = {{0}, 0};
        need(c, "(");
        cond_or(c, &no);
        need(c, ")");
        statement(c);
        if (take(c, "else")) {
            uint32_t end = emit(c, 0x39, 0);
            for (int i = 0; i < no.n; i++)
                patch(c, no.at[i]);
            statement(c);
            patch(c, end);
        } else {
            for (int i = 0; i < no.n; i++)
                patch(c, no.at[i]);
        }
        return;
    }
    if (take(c, "while")) {
        loop l;
        jumps no = {{0}, 0};
        uint32_t top = c->n;
        l.up = c->loop;
        l.nbreak = l.ncont = 0;
        c->loop = &l;
        need(c, "(");
        cond_or(c, &no);
        need(c, ")");
        statement(c);
        emit(c, 0x39, top);
        for (int i = 0; i < no.n; i++)
            patch(c, no.at[i]);
        loop_end(c, &l, top);
        return;
    }
    if (take(c, "for")) {
        loop l;
        jumps no = {{0}, 0};
        uint32_t top, body, step;
        l.up = c->loop;
        l.nbreak = l.ncont = 0;
        need(c, "(");
        if (take(c, "var")) {
            var_list(c);
        } else if (!is(c, ";")) {
            expression(c);
            emit(c, 0x22, 0);
        }
        need(c, ";");
        top = c->n;
        cond_or(c, &no);
        need(c, ";");
        body = emit(c, 0x39, 0);
        step = c->n;
        expression(c);
        emit(c, 0x22, 0);
        emit(c, 0x39, top);
        need(c, ")");
        patch(c, body);
        c->loop = &l;
        statement(c);
        emit(c, 0x39, step);
        for (int i = 0; i < no.n; i++)
            patch(c, no.at[i]);
        loop_end(c, &l, step);
        return;
    }
    if (is(c, "break") || is(c, "continue")) {
        int brk = c->text[0] == 'b';
        if (!c->loop || c->loop->nbreak == 64 || c->loop->ncont == 64)
            fail(c, "%s outside a loop", c->text);
        next(c);
        need(c, ";");
        if (brk)
            c->loop->breaks[c->loop->nbreak++] = (int)emit(c, 0x39, 0);
        else
            c->loop->conts[c->loop->ncont++] = (int)emit(c, 0x39, 0);
        return;
    }
    if (take(c, "return")) {
        if (!c->in_func)
            fail(c, "return outside a function");
        if (is(c, ";"))
            emit(c, 0x23, 0);
        else
            expression(c);
        need(c, ";");
        emit(c, 0x3F, 0);
        return;
    }
    expression(c);
    need(c, ";");
    emit(c, 0x22, 0);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t table_size(const strings *t, int wide)
{
    uint32_t n = 0;
    for (int i = 0; i < t->n; i++)
        n += (uint32_t)strlen(t->s[i]) + 1;
    return wide ? n * 2 : n;
}

static uint8_t *put_table(uint8_t *p, const strings *t, int wide)
{
    for (int i = 0; i < t->n; i++)
        for (const char *s = t->s[i];; s++) {
            *p++ = (uint8_t)*s;
            if (wide)
                *p++ = 0;
            if (!*s)
                break;
        }
    return p;
}

static void free_table(strings *t)
{
    for (int i = 0; i < t->n; i++)
        free(t->s[i]);
    free(t->s);
}

uint8_t *jsc_compile(const char *source, uint32_t *size, char *err, int err_size)
{
    comp *c = calloc(1, sizeof(*c));
    uint8_t *out = NULL, *p;

    if (!c)
        return NULL;
    c->p = source;
    c->line = 1;
    c->err = err;
    c->err_size = err_size;
    if (setjmp(c->fail) == 0) {
        uint32_t lens[4], at = 0x34;
        next(c);
        while (c->tok != TK_END)
            statement(c);
        emit(c, 0x45, 0);
        lens[0] = c->n * 8;
        lens[1] = table_size(&c->texts, 1);
        lens[2] = table_size(&c->props, 1);
        lens[3] = table_size(&c->names, 0);
        *size = at + lens[0] + lens[1] + lens[2] + lens[3];
        if ((out = calloc(1, *size)) != NULL) {
            memcpy(out, "VSMX", 4);
            put32(out + 4, 0x00010000);
            put32(out + 8, at);
            put32(out + 12, lens[0]);
            put32(out + 16, at + lens[0]);
            put32(out + 20, lens[1]);
            put32(out + 24, (uint32_t)c->texts.n);
            put32(out + 28, at + lens[0] + lens[1]);
            put32(out + 32, lens[2]);
            put32(out + 36, (uint32_t)c->props.n);
            put32(out + 40, at + lens[0] + lens[1] + lens[2]);
            put32(out + 44, lens[3]);
            put32(out + 48, (uint32_t)c->names.n);
            p = out + at;
            for (uint32_t i = 0; i < c->n * 2; i++, p += 4)
                put32(p, c->code[i]);
            p = put_table(p, &c->texts, 1);
            p = put_table(p, &c->props, 1);
            put_table(p, &c->names, 0);
        }
    }
    free_table(&c->names);
    free_table(&c->props);
    free_table(&c->texts);
    free(c->code);
    free(c);
    return out;
}

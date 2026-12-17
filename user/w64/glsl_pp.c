/*
 * glsl_pp.c: the shader compiler's memory, messages, lexer and
 * preprocessor.
 *
 * The preprocessor is the C one that GLSL asks for: #define with and
 * without parameters, #undef, #if/#ifdef/#ifndef/#elif/#else/#endif with
 * defined() and integer expressions, #error, #pragma, #extension,
 * #version and #line, and __LINE__, __FILE__ and __VERSION__.  A macro is
 * not expanded again inside its own expansion.
 *
 * SPDX-License-Identifier: MIT
 */
#include "glsl_int.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- memory ---------- */

struct arena {
    struct arena *next;
    size_t used, size;
    _Alignas(16) char data[];
};

void *cc_alloc(cc *c, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    struct arena *a = c->arena;
    if (!a || a->used + n > a->size) {
        size_t size = n > 65536 ? n : 65536;
        struct arena *b = malloc(sizeof *b + size);
        if (!b) {
            c->errors++;
            longjmp(c->bail, 1);
        }
        b->next = a;
        b->used = 0;
        b->size = size;
        c->arena = a = b;
    }
    void *p = a->data + a->used;
    a->used += n;
    memset(p, 0, n);
    return p;
}

char *cc_strdup(cc *c, const char *s, size_t n)
{
    char *p = cc_alloc(c, n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static unsigned hash(const char *s, size_t n)
{
    unsigned h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (unsigned char)s[i]) * 16777619u;
    return h;
}

const char *cc_intern(cc *c, const char *s, size_t n)
{
    if (c->nintern * 2 >= c->capintern) {
        int cap = c->capintern ? c->capintern * 2 : 1024;
        char **t = cc_alloc(c, cap * sizeof *t);
        for (int i = 0; i < c->capintern; i++)
            if (c->intern[i]) {
                unsigned h = hash(c->intern[i], strlen(c->intern[i])) & (cap - 1);
                while (t[h])
                    h = (h + 1) & (cap - 1);
                t[h] = c->intern[i];
            }
        c->intern = t;
        c->capintern = cap;
    }
    unsigned h = hash(s, n) & (c->capintern - 1);
    while (c->intern[h]) {
        if (!strncmp(c->intern[h], s, n) && !c->intern[h][n])
            return c->intern[h];
        h = (h + 1) & (c->capintern - 1);
    }
    c->nintern++;
    return c->intern[h] = cc_strdup(c, s, n);
}

void cc_free(cc *c)
{
    struct arena *a = c->arena;
    while (a) {
        struct arena *n = a->next;
        free(a);
        a = n;
    }
    free(c->log);
    free(c);
}

static void logv(cc *c, int line, const char *kind, const char *fmt, va_list ap)
{
    char buf[512];
    int n = snprintf(buf, sizeof buf, "0:%d: %s: ", line, kind);
    n += vsnprintf(buf + n, sizeof buf - n, fmt, ap);
    if (n > (int)sizeof buf - 2)
        n = sizeof buf - 2;
    buf[n++] = '\n';
    if (c->loglen + n + 1 > c->logcap) {
        int cap = (c->loglen + n + 1) * 2;
        char *l = realloc(c->log, cap);
        if (!l)
            return;
        c->log = l;
        c->logcap = cap;
    }
    memcpy(c->log + c->loglen, buf, n);
    c->loglen += n;
    c->log[c->loglen] = 0;
}

void cc_error(cc *c, int line, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    logv(c, line, "error", fmt, ap);
    va_end(ap);
    if (++c->errors >= 30)
        longjmp(c->bail, 1);
}

void cc_warn(cc *c, int line, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    logv(c, line, "warning", fmt, ap);
    va_end(ap);
}

void tv_push(cc *c, tokvec *v, const token *t)
{
    if (v->n == v->cap) {
        int cap = v->cap ? v->cap * 2 : 256;
        token *n = cc_alloc(c, cap * sizeof *n);
        if (v->n)
            memcpy(n, v->t, v->n * sizeof *n);
        v->t = n;
        v->cap = cap;
    }
    v->t[v->n++] = *t;
}

/* ---------- the lexer ---------- */

static const char *const puncts[] = {
    "<<=", ">>=", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
    "^^", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "##",
    "(", ")", "{", "}", "[", "]", ".", ",", ";", ":", "?", "+", "-", "*", "/",
    "%", "<", ">", "=", "!", "~", "&", "|", "^", "#", NULL
};

/* turns one source string into tokens, with newlines */
static void lex(cc *c, const char *s, size_t len, int file, tokvec *out)
{
    const char *e = s + len;
    int line = 1;
    bool space = false, bol = true;
    while (s < e) {
        if (*s == '\\' && s + 1 < e && (s[1] == '\n' || (s[1] == '\r' && s + 2 < e && s[2] == '\n'))) {
            s += s[1] == '\r' ? 3 : 2;
            line++;
            continue;
        }
        if (*s == '\n') {
            token t = { .kind = TK_NEWLINE, .line = line, .file = file };
            tv_push(c, out, &t);
            line++;
            s++;
            space = false;
            bol = true;
            continue;
        }
        if (isspace((unsigned char)*s)) {
            s++;
            space = true;
            continue;
        }
        if (s[0] == '/' && s + 1 < e && s[1] == '/') {
            while (s < e && *s != '\n')
                s++;
            space = true;
            continue;
        }
        if (s[0] == '/' && s + 1 < e && s[1] == '*') {
            s += 2;
            while (s < e && !(s[0] == '*' && s + 1 < e && s[1] == '/')) {
                if (*s == '\n') {
                    token t = { .kind = TK_NEWLINE, .line = line, .file = file };
                    tv_push(c, out, &t);
                    line++;
                    bol = true;
                }
                s++;
            }
            if (s >= e)
                cc_error(c, line, "주석이 닫히지 않음 (unterminated comment)");
            s += 2;
            space = true;
            continue;
        }
        token t = { .line = line, .file = file, .space = space, .bol = bol };
        space = bol = false;
        if (isalpha((unsigned char)*s) || *s == '_') {
            const char *b = s;
            while (s < e && (isalnum((unsigned char)*s) || *s == '_'))
                s++;
            t.kind = TK_IDENT;
            t.s = cc_intern(c, b, s - b);
        } else if (isdigit((unsigned char)*s) || (*s == '.' && s + 1 < e && isdigit((unsigned char)s[1]))) {
            const char *b = s;
            bool isf = false;
            if (s[0] == '0' && s + 1 < e && (s[1] == 'x' || s[1] == 'X')) {
                s += 2;
                while (s < e && isxdigit((unsigned char)*s))
                    s++;
            } else {
                while (s < e && isdigit((unsigned char)*s))
                    s++;
                if (s < e && *s == '.') {
                    isf = true;
                    s++;
                    while (s < e && isdigit((unsigned char)*s))
                        s++;
                }
                if (s < e && (*s == 'e' || *s == 'E')) {
                    const char *x = s + 1;
                    if (x < e && (*x == '+' || *x == '-'))
                        x++;
                    if (x < e && isdigit((unsigned char)*x)) {
                        isf = true;
                        s = x;
                        while (s < e && isdigit((unsigned char)*s))
                            s++;
                    }
                }
            }
            char buf[128];
            size_t n = s - b < 127 ? (size_t)(s - b) : 127;
            memcpy(buf, b, n);
            buf[n] = 0;
            if (s < e && (*s == 'f' || *s == 'F')) {
                isf = true;
                s++;
            } else if (s < e && (*s == 'u' || *s == 'U'))
                s++;
            if (isf) {
                t.kind = TK_FLOAT;
                t.v = strtod(buf, NULL);
            } else {
                t.kind = TK_INT;
                t.v = (double)strtoull(buf, NULL, 0);
            }
            t.s = cc_intern(c, b, s - b);
            if (s < e && (isalnum((unsigned char)*s) || *s == '_'))
                cc_error(c, line, "숫자 뒤에 잘못된 글자 (bad suffix on a number)");
        } else {
            t.kind = TK_OTHER;
            for (int i = 0; puncts[i]; i++) {
                size_t n = strlen(puncts[i]);
                if ((size_t)(e - s) >= n && !memcmp(s, puncts[i], n)) {
                    t.kind = TK_PUNCT;
                    t.s = cc_intern(c, puncts[i], n);
                    s += n;
                    break;
                }
            }
            if (t.kind == TK_OTHER) {
                t.s = cc_intern(c, s, 1);
                s++;
            }
        }
        tv_push(c, out, &t);
    }
    token t = { .kind = TK_NEWLINE, .line = line, .file = file };
    tv_push(c, out, &t);
}

/* ---------- macros ---------- */

typedef struct macro {
    const char *name;
    bool fn, busy, builtin;
    int nparam;
    const char **param;
    token *body; int nbody;
    struct macro *next;
} macro;

typedef struct pp {
    cc *c;
    macro *macros;
    tokvec *out;
    int line, file;            /* of the line being read, for __LINE__ */
} pp;

static macro *find_macro(pp *p, const char *name)
{
    for (macro *m = p->macros; m; m = m->next)
        if (m->name == name)
            return m;
    return NULL;
}

static bool is(const token *t, const char *s) { return (t->kind == TK_PUNCT || t->kind == TK_IDENT) && !strcmp(t->s, s); }

/* the expansion stream: frames of tokens, a macro re-enabled when its frame ends */
typedef struct frame { token *t; int n, pos; macro *m; } frame;
typedef struct stream { frame f[256]; int depth; } stream;

static token *peek_tok(stream *s)
{
    while (s->depth > 0) {
        frame *f = &s->f[s->depth - 1];
        if (f->pos < f->n)
            return &f->t[f->pos];
        if (f->m)
            f->m->busy = false;
        s->depth--;
    }
    return NULL;
}

static void expand(pp *p, token *t, int n, tokvec *out);

static void push_frame(pp *p, stream *s, token *t, int n, macro *m)
{
    if (s->depth == 256) {
        cc_error(p->c, p->line, "매크로가 너무 깊게 펼쳐짐 (macro nesting too deep)");
        return;
    }
    if (m)
        m->busy = true;
    s->f[s->depth++] = (frame){ t, n, 0, m };
}

static void expand(pp *p, token *in, int nin, tokvec *out)
{
    cc *c = p->c;
    stream s = { .depth = 0 };
    push_frame(p, &s, in, nin, NULL);
    token *t;
    while ((t = peek_tok(&s))) {
        s.f[s.depth - 1].pos++;
        token cur = *t;
        if (cur.kind != TK_IDENT || cur.noexpand) {
            tv_push(c, out, &cur);
            continue;
        }
        if (cur.s == cc_intern(c, "__LINE__", 8) || cur.s == cc_intern(c, "__FILE__", 8) ||
            cur.s == cc_intern(c, "__VERSION__", 11)) {
            token r = cur;
            r.kind = TK_INT;
            r.v = cur.s[2] == 'L' ? p->line : cur.s[2] == 'F' ? p->file : c->version;
            char buf[16];
            snprintf(buf, sizeof buf, "%d", (int)r.v);
            r.s = cc_intern(c, buf, strlen(buf));
            tv_push(c, out, &r);
            continue;
        }
        macro *m = find_macro(p, cur.s);
        if (!m) {
            tv_push(c, out, &cur);
            continue;
        }
        if (m->busy) {
            cur.noexpand = 1;
            tv_push(c, out, &cur);
            continue;
        }
        if (!m->fn) {
            token *body = cc_alloc(c, (m->nbody + 1) * sizeof *body);
            for (int i = 0; i < m->nbody; i++) {
                body[i] = m->body[i];
                body[i].line = cur.line;
                body[i].file = cur.file;
                if (!i)
                    body[i].space = cur.space;
            }
            push_frame(p, &s, body, m->nbody, m);
            continue;
        }
        /* a function-like macro: only when a '(' follows */
        token *nx = peek_tok(&s);
        if (!nx || !is(nx, "(")) {
            tv_push(c, out, &cur);
            continue;
        }
        s.f[s.depth - 1].pos++;
        tokvec args[64];
        memset(args, 0, sizeof args);
        int nargs = 0, level = 0;
        bool closed = false;
        while ((t = peek_tok(&s))) {
            s.f[s.depth - 1].pos++;
            if (is(t, "(")) level++;
            else if (is(t, ")")) {
                if (!level) { closed = true; break; }
                level--;
            } else if (is(t, ",") && !level) {
                if (nargs < 63) nargs++;
                continue;
            }
            tv_push(c, &args[nargs], t);
        }
        if (!closed) {
            cc_error(c, cur.line, "매크로 %s의 괄호가 닫히지 않음 (unterminated macro call)", m->name);
            return;
        }
        nargs++;
        if (nargs == 1 && !args[0].n && m->nparam == 0)
            nargs = 0;
        if (nargs != m->nparam) {
            cc_error(c, cur.line, "매크로 %s에 인자 %d개를 줌, %d개여야 함 (wrong number of macro arguments)",
                     m->name, nargs, m->nparam);
            continue;
        }
        /* substitute: arguments are expanded first, except next to ## */
        tokvec body = { 0 };
        for (int i = 0; i < m->nbody; i++) {
            token bt = m->body[i];
            int pi = -1;
            if (bt.kind == TK_IDENT)
                for (int k = 0; k < m->nparam; k++)
                    if (m->param[k] == bt.s)
                        pi = k;
            bool paste_next = i + 1 < m->nbody && is(&m->body[i + 1], "##");
            bool paste_prev = i > 0 && is(&m->body[i - 1], "##");
            if (is(&bt, "##"))
                continue;
            if (is(&bt, "#") && i + 1 < m->nbody) {
                /* stringizing has no use in GLSL: leave the name */
                continue;
            }
            tokvec sub = { 0 };
            if (pi >= 0) {
                if (paste_next || paste_prev)
                    sub = args[pi];
                else
                    expand(p, args[pi].t, args[pi].n, &sub);
            } else
                tv_push(c, &sub, &bt);
            for (int k = 0; k < sub.n; k++) {
                token x = sub.t[k];
                x.line = cur.line;
                x.file = cur.file;
                if (paste_prev && k == 0 && body.n) {
                    /* glue onto the last token */
                    token *l = &body.t[body.n - 1];
                    char buf[256];
                    snprintf(buf, sizeof buf, "%s%s", l->s ? l->s : "", x.s ? x.s : "");
                    tokvec r = { 0 };
                    lex(c, buf, strlen(buf), cur.file, &r);
                    if (r.n >= 1) {
                        token g = r.t[0];
                        g.line = cur.line;
                        g.space = l->space;
                        *l = g;
                    }
                    continue;
                }
                tv_push(c, &body, &x);
            }
        }
        if (body.n)
            body.t[0].space = cur.space;
        push_frame(p, &s, body.t, body.n, m);
    }
}

/* ---------- #if expressions ---------- */

typedef struct ex { pp *p; token *t; int n, pos; bool err; } ex;

static long long ex_cond(ex *e);

static token *ex_peek(ex *e) { return e->pos < e->n ? &e->t[e->pos] : NULL; }
static bool ex_accept(ex *e, const char *s)
{
    token *t = ex_peek(e);
    if (t && t->kind == TK_PUNCT && !strcmp(t->s, s)) {
        e->pos++;
        return true;
    }
    return false;
}

static long long ex_primary(ex *e)
{
    token *t = ex_peek(e);
    if (!t) {
        e->err = true;
        return 0;
    }
    e->pos++;
    if (t->kind == TK_INT)
        return (long long)t->v;
    if (t->kind == TK_IDENT)
        return 0;     /* an undefined name */
    if (t->kind == TK_PUNCT) {
        if (!strcmp(t->s, "(")) {
            long long v = ex_cond(e);
            if (!ex_accept(e, ")"))
                e->err = true;
            return v;
        }
        if (!strcmp(t->s, "-")) return -ex_primary(e);
        if (!strcmp(t->s, "+")) return ex_primary(e);
        if (!strcmp(t->s, "!")) return !ex_primary(e);
        if (!strcmp(t->s, "~")) return ~ex_primary(e);
    }
    e->err = true;
    return 0;
}

static int ex_prec(const char *s)
{
    static const struct { const char *s; int p; } t[] = {
        { "||", 1 }, { "&&", 2 }, { "|", 3 }, { "^", 4 }, { "&", 5 }, { "==", 6 }, { "!=", 6 },
        { "<", 7 }, { ">", 7 }, { "<=", 7 }, { ">=", 7 }, { "<<", 8 }, { ">>", 8 },
        { "+", 9 }, { "-", 9 }, { "*", 10 }, { "/", 10 }, { "%", 10 }, { NULL, 0 }
    };
    for (int i = 0; t[i].s; i++)
        if (!strcmp(s, t[i].s))
            return t[i].p;
    return 0;
}

static long long ex_bin(ex *e, int minp)
{
    long long a = ex_primary(e);
    for (;;) {
        token *t = ex_peek(e);
        if (!t || t->kind != TK_PUNCT)
            return a;
        int p = ex_prec(t->s);
        if (!p || p < minp)
            return a;
        const char *op = t->s;
        e->pos++;
        long long b = ex_bin(e, p + 1);
        switch (op[0]) {
        case '|': a = op[1] ? (a || b) : (a | b); break;
        case '&': a = op[1] ? (a && b) : (a & b); break;
        case '^': a ^= b; break;
        case '=': a = a == b; break;
        case '!': a = a != b; break;
        case '<': a = op[1] == '<' ? a << (b & 63) : op[1] == '=' ? a <= b : a < b; break;
        case '>': a = op[1] == '>' ? a >> (b & 63) : op[1] == '=' ? a >= b : a > b; break;
        case '+': a += b; break;
        case '-': a -= b; break;
        case '*': a *= b; break;
        case '/': if (!b) { e->err = true; a = 0; } else a /= b; break;
        case '%': if (!b) { e->err = true; a = 0; } else a %= b; break;
        }
    }
}

static long long ex_cond(ex *e)
{
    long long a = ex_bin(e, 1);
    if (ex_accept(e, "?")) {
        long long b = ex_cond(e);
        if (!ex_accept(e, ":"))
            e->err = true;
        long long c = ex_cond(e);
        return a ? b : c;
    }
    return a;
}

static bool eval_if(pp *p, token *t, int n, int line)
{
    cc *c = p->c;
    /* defined X and defined(X) first, then macros */
    tokvec pre = { 0 };
    for (int i = 0; i < n; i++) {
        if (t[i].kind == TK_IDENT && !strcmp(t[i].s, "defined")) {
            int j = i + 1;
            bool paren = j < n && is(&t[j], "(");
            if (paren) j++;
            if (j >= n || t[j].kind != TK_IDENT) {
                cc_error(c, line, "defined 뒤에 이름이 없음 (defined without a name)");
                return false;
            }
            token r = t[j];
            r.kind = TK_INT;
            r.v = find_macro(p, t[j].s) != NULL;
            r.s = cc_intern(c, r.v ? "1" : "0", 1);
            j++;
            if (paren) {
                if (j >= n || !is(&t[j], ")")) {
                    cc_error(c, line, "defined( 의 괄호가 닫히지 않음 (missing ')')");
                    return false;
                }
                j++;
            }
            tv_push(c, &pre, &r);
            i = j - 1;
            continue;
        }
        tv_push(c, &pre, &t[i]);
    }
    tokvec ex_t = { 0 };
    expand(p, pre.t, pre.n, &ex_t);
    ex e = { p, ex_t.t, ex_t.n, 0, false };
    long long v = ex_cond(&e);
    if (e.err || e.pos != e.n) {
        cc_error(c, line, "#if 식이 잘못됨 (bad #if expression)");
        return false;
    }
    return v != 0;
}

/* ---------- directives ---------- */

static void define(pp *p, token *t, int n, int line)
{
    cc *c = p->c;
    if (n < 1 || t[0].kind != TK_IDENT) {
        cc_error(c, line, "#define 뒤에 이름이 없음 (#define without a name)");
        return;
    }
    const char *name = t[0].s;
    if (!strncmp(name, "GL_", 3) || strstr(name, "__"))
        cc_warn(c, line, "예약된 매크로 이름 %s (reserved macro name)", name);
    macro *m = cc_alloc(c, sizeof *m);
    m->name = name;
    int i = 1;
    if (n > 1 && is(&t[1], "(") && !t[1].space) {
        m->fn = true;
        i = 2;
        const char *params[64];
        if (i < n && is(&t[i], ")"))
            i++;
        else
            for (;;) {
                if (i >= n || t[i].kind != TK_IDENT || m->nparam == 64) {
                    cc_error(c, line, "#define %s의 매개변수가 잘못됨 (bad macro parameters)", name);
                    return;
                }
                params[m->nparam++] = t[i++].s;
                if (i < n && is(&t[i], ",")) { i++; continue; }
                if (i < n && is(&t[i], ")")) { i++; break; }
                cc_error(c, line, "#define %s의 매개변수가 잘못됨 (bad macro parameters)", name);
                return;
            }
        m->param = cc_alloc(c, m->nparam * sizeof *m->param + 1);
        memcpy(m->param, params, m->nparam * sizeof *m->param);
    }
    m->nbody = n - i;
    m->body = cc_alloc(c, (m->nbody + 1) * sizeof *m->body);
    memcpy(m->body, t + i, m->nbody * sizeof *m->body);
    macro *old = find_macro(p, name);
    if (old) {
        bool same = old->fn == m->fn && old->nparam == m->nparam && old->nbody == m->nbody;
        for (int k = 0; same && k < m->nbody; k++)
            same = old->body[k].s == m->body[k].s && old->body[k].kind == m->body[k].kind &&
                   old->body[k].v == m->body[k].v;
        if (!same)
            cc_error(c, line, "매크로 %s를 다르게 다시 정의함 (macro redefined)", name);
        old->name = NULL;  /* forgotten */
    }
    m->next = p->macros;
    p->macros = m;
}

void glsl_preprocess(cc *c, int nsrc, const char *const *src, const int *len, tokvec *out)
{
    tokvec raw = { 0 };
    for (int i = 0; i < nsrc; i++) {
        size_t l = len && len[i] >= 0 ? (size_t)len[i] : strlen(src[i]);
        lex(c, src[i], l, i, &raw);
    }
    pp p = { .c = c, .out = out };
    c->version = 110;
    /* the if stack: is this level taking lines, has one branch been taken, seen #else */
    struct { bool on, taken, els; int line; } ifs[64];
    int nif = 0;
    bool first = true;     /* nothing but white space so far (for #version) */
    int lineoff[64] = { 0 };   /* #line: what to add to a file's line numbers */
    tokvec text = { 0 };
    int i = 0;
    while (i < raw.n) {
        /* one line: raw.t[i..j) */
        int j = i;
        while (j < raw.n && raw.t[j].kind != TK_NEWLINE)
            j++;
        token *t = raw.t + i;
        int n = j - i;
        int file = n ? t[0].file : (j < raw.n ? raw.t[j].file : 0);
        int off = lineoff[file & 63];
        int rawline = j < raw.n ? raw.t[j].line : (n ? t[0].line : 1);
        int line = rawline + off;
        bool on = !nif || ifs[nif - 1].on;
        i = j + 1;
        if (!n)
            continue;
        if (!is(&t[0], "#")) {
            if (on) {
                first = false;
                for (int k = 0; k < n; k++) {
                    token x = t[k];
                    x.line += off;
                    tv_push(c, &text, &x);
                }
            }
            continue;
        }
        /* a directive: flush the text before it */
        if (text.n) {
            p.line = text.t[0].line;
            p.file = text.t[0].file;
            expand(&p, text.t, text.n, out);
            text.n = 0;
        }
        p.line = line;
        p.file = file;
        if (n == 1)
            continue;     /* the null directive */
        const char *d = t[1].kind == TK_IDENT ? t[1].s : "";
        token *a = t + 2;
        int na = n - 2;
        if (!strcmp(d, "if") || !strcmp(d, "ifdef") || !strcmp(d, "ifndef")) {
            if (nif == 64) {
                cc_error(c, line, "#if가 너무 깊음 (#if nesting too deep)");
                return;
            }
            bool v = false;
            if (on) {
                if (d[2] == 0)
                    v = eval_if(&p, a, na, line);
                else {
                    if (na < 1 || a[0].kind != TK_IDENT)
                        cc_error(c, line, "#%s 뒤에 이름이 없음 (missing name)", d);
                    else
                        v = (find_macro(&p, a[0].s) != NULL) == (d[2] == 'd');
                }
            }
            ifs[nif].on = on && v;
            ifs[nif].taken = !on || v;
            ifs[nif].els = false;
            ifs[nif].line = line;
            nif++;
            continue;
        }
        if (!strcmp(d, "elif") || !strcmp(d, "else") || !strcmp(d, "endif")) {
            if (!nif) {
                cc_error(c, line, "짝이 없는 #%s (#%s without #if)", d, d);
                continue;
            }
            if (d[1] == 'n') {
                nif--;
                continue;
            }
            if (ifs[nif - 1].els)
                cc_error(c, line, "#else 다음에 #%s (#%s after #else)", d, d);
            bool outer = nif < 2 || ifs[nif - 2].on;
            if (d[2] == 's') {
                ifs[nif - 1].els = true;
                ifs[nif - 1].on = outer && !ifs[nif - 1].taken;
                ifs[nif - 1].taken = true;
            } else {
                bool v = false;
                if (outer && !ifs[nif - 1].taken)
                    v = eval_if(&p, a, na, line);
                ifs[nif - 1].on = outer && v;
                if (v)
                    ifs[nif - 1].taken = true;
            }
            continue;
        }
        if (!on)
            continue;
        if (!strcmp(d, "version")) {
            if (!first)
                cc_error(c, line, "#version은 맨 앞에 와야 함 (#version must come first)");
            if (na >= 1 && a[0].kind == TK_INT) {
                c->version = (int)a[0].v;
                if (c->version != 100 && c->version != 110 && c->version != 120 &&
                    c->version != 130 && c->version != 140 && c->version != 150)
                    cc_error(c, line, "지원하지 않는 버전 %d (version not supported)", c->version);
            } else
                cc_error(c, line, "#version 뒤에 번호가 없음 (missing version number)");
            first = false;
            continue;
        }
        first = false;
        if (!strcmp(d, "define"))
            define(&p, a, na, line);
        else if (!strcmp(d, "undef")) {
            if (na < 1 || a[0].kind != TK_IDENT)
                cc_error(c, line, "#undef 뒤에 이름이 없음 (missing name)");
            else {
                macro *m = find_macro(&p, a[0].s);
                if (m)
                    m->name = NULL;
            }
        } else if (!strcmp(d, "error")) {
            char buf[256] = "";
            for (int k = 0; k < na && strlen(buf) < 200; k++) {
                strcat(buf, " ");
                strncat(buf, a[k].s ? a[k].s : "", 40);
            }
            cc_error(c, line, "#error%s", buf);
        } else if (!strcmp(d, "pragma")) {
            /* optimize, debug, STDGL: nothing to do */
        } else if (!strcmp(d, "extension")) {
            if (na >= 3 && a[0].kind == TK_IDENT && is(&a[1], ":") && a[2].kind == TK_IDENT) {
                if (!strcmp(a[2].s, "require") && strcmp(a[0].s, "all"))
                    cc_error(c, line, "확장 %s를 지원하지 않음 (extension not supported)", a[0].s);
            } else
                cc_error(c, line, "#extension 형식이 잘못됨 (bad #extension)");
        } else if (!strcmp(d, "line")) {
            tokvec lt = { 0 };
            expand(&p, a, na, &lt);
            if (lt.n >= 1 && lt.t[0].kind == TK_INT)
                lineoff[file & 63] = (int)lt.t[0].v - rawline;   /* GLSL: the next line is N+1 */
            else
                cc_error(c, line, "#line 뒤에 번호가 없음 (bad #line)");
        } else
            cc_error(c, line, "모르는 지시문 #%s (unknown directive)", d);
    }
    if (text.n) {
        p.line = text.t[0].line;
        p.file = text.t[0].file;
        expand(&p, text.t, text.n, out);
    }
    if (nif)
        cc_error(c, ifs[nif - 1].line, "#if가 닫히지 않음 (unterminated #if)");
    token e = { .kind = TK_EOF, .line = raw.n ? raw.t[raw.n - 1].line : 1 };
    tv_push(c, out, &e);
}

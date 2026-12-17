/*
 * textbuf.c: the text being edited in dedit (see textbuf.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "textbuf.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct tb_undo {
    bool ins;                   /* inserted (undo deletes it) or deleted */
    tpos at;
    char *text;
    size_t len;
    int group;
};

static void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) abort();
    return q;
}

static void line_reserve(tline *l, int need)
{
    if (need + 1 <= l->cap) return;
    int c = l->cap ? l->cap : 16;
    while (c < need + 1) c *= 2;
    l->s = xrealloc(l->s, (size_t)c);
    l->cap = c;
}

static void line_set(tline *l, const char *s, int len)
{
    line_reserve(l, len);
    memcpy(l->s, s, (size_t)len);
    l->len = len;
    l->s[len] = 0;
}

/* Room for n lines at index i (moved up), each empty. */
static void open_lines(tbuf *b, int i, int n)
{
    if (b->n + n > b->cap) {
        int c = b->cap ? b->cap : 64;
        while (c < b->n + n) c *= 2;
        b->l = xrealloc(b->l, (size_t)c * sizeof *b->l);
        b->cap = c;
    }
    memmove(b->l + i + n, b->l + i, (size_t)(b->n - i) * sizeof *b->l);
    for (int k = 0; k < n; k++) {
        b->l[i + k] = (tline){ 0 };
        line_set(&b->l[i + k], "", 0);
    }
    b->n += n;
}

static void close_lines(tbuf *b, int i, int n)
{
    for (int k = 0; k < n; k++) free(b->l[i + k].s);
    memmove(b->l + i, b->l + i + n, (size_t)(b->n - i - n) * sizeof *b->l);
    b->n -= n;
}

static void undo_clear(tbuf *b)
{
    for (int i = 0; i < b->nu; i++) free(b->u[i].text);
    b->nu = b->upos = 0;
    b->saved_upos = 0;
    b->group = b->next_group = 1;
}

void tb_init(tbuf *b)
{
    memset(b, 0, sizeof *b);
    open_lines(b, 0, 1);
    undo_clear(b);
    b->final_newline = true;
}

void tb_free(tbuf *b)
{
    for (int i = 0; i < b->n; i++) free(b->l[i].s);
    undo_clear(b);
    free(b->l);
    free(b->u);
    memset(b, 0, sizeof *b);
}

tpos tb_end(const tbuf *b) { return (tpos){ b->n - 1, b->l[b->n - 1].len }; }

/* ---- changing the text, without undo ---- */

static tpos raw_insert(tbuf *b, tpos at, const char *s, size_t len)
{
    tline *l = &b->l[at.line];
    /* The rest of the line after `at` moves to the end of what is inserted. */
    int tail_len = l->len - at.col;
    char *tail = malloc((size_t)tail_len + 1);
    if (!tail) abort();
    memcpy(tail, l->s + at.col, (size_t)tail_len);
    l->len = at.col;

    tpos p = at;
    size_t i = 0;
    while (i <= len) {
        size_t j = i;
        while (j < len && s[j] != '\n') j++;
        tline *cur = &b->l[p.line];
        line_reserve(cur, cur->len + (int)(j - i));
        memcpy(cur->s + cur->len, s + i, j - i);
        cur->len += (int)(j - i);
        cur->s[cur->len] = 0;
        p.col = cur->len;
        if (j == len) break;
        open_lines(b, p.line + 1, 1);
        p.line++;
        p.col = 0;
        i = j + 1;
    }
    tline *last = &b->l[p.line];
    line_reserve(last, last->len + tail_len);
    memcpy(last->s + last->len, tail, (size_t)tail_len);
    last->len += tail_len;
    last->s[last->len] = 0;
    free(tail);
    return p;
}

static void raw_delete(tbuf *b, tpos a, tpos e)
{
    if (tpos_cmp(a, e) > 0) { tpos t = a; a = e; e = t; }
    tline *la = &b->l[a.line], *le = &b->l[e.line];
    int rest = le->len - e.col;
    line_reserve(la, a.col + rest);
    memmove(la->s + a.col, le->s + e.col, (size_t)rest);
    la->len = a.col + rest;
    la->s[la->len] = 0;
    if (e.line > a.line) close_lines(b, a.line + 1, e.line - a.line);
}

char *tb_text(const tbuf *b, tpos a, tpos e, size_t *len)
{
    if (tpos_cmp(a, e) > 0) { tpos t = a; a = e; e = t; }
    size_t n = 0;
    for (int i = a.line; i <= e.line; i++) {
        int from = i == a.line ? a.col : 0, to = i == e.line ? e.col : b->l[i].len;
        n += (size_t)(to - from) + (i < e.line);
    }
    char *out = malloc(n + 1), *o = out;
    if (!out) abort();
    for (int i = a.line; i <= e.line; i++) {
        int from = i == a.line ? a.col : 0, to = i == e.line ? e.col : b->l[i].len;
        memcpy(o, b->l[i].s + from, (size_t)(to - from));
        o += to - from;
        if (i < e.line) *o++ = '\n';
    }
    *o = 0;
    if (len) *len = n;
    return out;
}

size_t tb_size(const tbuf *b)
{
    size_t n = 0;
    for (int i = 0; i < b->n; i++) n += (size_t)b->l[i].len + 1;
    return n - 1;
}

void tb_load(tbuf *b, const char *data, size_t len)
{
    for (int i = 0; i < b->n; i++) free(b->l[i].s);
    b->n = 0;
    open_lines(b, 0, 1);
    undo_clear(b);
    b->crlf = false;
    for (size_t i = 0; i < len; i++)
        if (data[i] == '\n') { b->crlf = i > 0 && data[i - 1] == '\r'; break; }
    b->final_newline = len > 0 && data[len - 1] == '\n';
    size_t n = len - (b->final_newline ? 1 + (b->crlf && len > 1 && data[len - 2] == '\r') : 0);
    /* Take out the \r of \r\n so the lines hold only text. */
    char *clean = malloc(n + 1);
    if (!clean) abort();
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (!(b->crlf && data[i] == '\r' && i + 1 < len && data[i + 1] == '\n')) clean[k++] = data[i];
    raw_insert(b, (tpos){ 0, 0 }, clean, k);
    free(clean);
    if (!len) b->final_newline = true;
}

char *tb_save_text(const tbuf *b, size_t *len)
{
    const char *nl = b->crlf ? "\r\n" : "\n";
    size_t nll = strlen(nl), n = 0;
    for (int i = 0; i < b->n; i++) n += (size_t)b->l[i].len + nll;
    char *out = malloc(n + 1), *o = out;
    if (!out) abort();
    for (int i = 0; i < b->n; i++) {
        memcpy(o, b->l[i].s, (size_t)b->l[i].len);
        o += b->l[i].len;
        if (i < b->n - 1 || b->final_newline) {
            memcpy(o, nl, nll);
            o += nll;
        }
    }
    *o = 0;
    /* A file that is one empty line is an empty file. */
    if (b->n == 1 && b->l[0].len == 0) o = out, *o = 0;
    *len = (size_t)(o - out);
    return out;
}

/* ---- undo ---- */

static void record(tbuf *b, bool ins, tpos at, const char *text, size_t len)
{
    for (int i = b->upos; i < b->nu; i++) free(b->u[i].text);
    b->nu = b->upos;
    if (b->saved_upos > b->upos) b->saved_upos = -1;
    if (b->nu == b->capu) {
        b->capu = b->capu ? b->capu * 2 : 64;
        b->u = xrealloc(b->u, (size_t)b->capu * sizeof *b->u);
    }
    char *t = malloc(len + 1);
    if (!t) abort();
    memcpy(t, text, len);
    t[len] = 0;
    b->u[b->nu++] = (struct tb_undo){ ins, at, t, len, b->group };
    b->upos = b->nu;
}

void tb_step(tbuf *b) { b->group = ++b->next_group; }

static tpos end_of(tpos at, const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\n') { at.line++; at.col = 0; }
        else at.col++;
    }
    return at;
}

tpos tb_insert(tbuf *b, tpos at, const char *s, size_t len)
{
    at = tb_clamp(b, at);
    if (!len) return at;
    record(b, true, at, s, len);
    return raw_insert(b, at, s, len);
}

void tb_delete(tbuf *b, tpos a, tpos e)
{
    a = tb_clamp(b, a);
    e = tb_clamp(b, e);
    if (tpos_cmp(a, e) > 0) { tpos t = a; a = e; e = t; }
    if (!tpos_cmp(a, e)) return;
    size_t len;
    char *t = tb_text(b, a, e, &len);
    record(b, false, a, t, len);
    free(t);
    raw_delete(b, a, e);
}

bool tb_can_undo(const tbuf *b) { return b->upos > 0; }
bool tb_can_redo(const tbuf *b) { return b->upos < b->nu; }

bool tb_undo(tbuf *b, tpos *cur)
{
    if (!b->upos) return false;
    int g = b->u[b->upos - 1].group;
    while (b->upos > 0 && b->u[b->upos - 1].group == g) {
        struct tb_undo *r = &b->u[--b->upos];
        if (r->ins) {
            raw_delete(b, r->at, end_of(r->at, r->text, r->len));
            if (cur) *cur = r->at;
        } else {
            tpos e = raw_insert(b, r->at, r->text, r->len);
            if (cur) *cur = e;
        }
    }
    tb_step(b);
    return true;
}

bool tb_redo(tbuf *b, tpos *cur)
{
    if (b->upos >= b->nu) return false;
    int g = b->u[b->upos].group;
    while (b->upos < b->nu && b->u[b->upos].group == g) {
        struct tb_undo *r = &b->u[b->upos++];
        if (r->ins) {
            tpos e = raw_insert(b, r->at, r->text, r->len);
            if (cur) *cur = e;
        } else {
            raw_delete(b, r->at, end_of(r->at, r->text, r->len));
            if (cur) *cur = r->at;
        }
    }
    tb_step(b);
    return true;
}

bool tb_modified(const tbuf *b) { return b->upos != b->saved_upos; }
void tb_mark_saved(tbuf *b) { b->saved_upos = b->upos; tb_step(b); }

/* ---- moving ---- */

static bool cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

tpos tb_clamp(const tbuf *b, tpos p)
{
    if (p.line < 0) return (tpos){ 0, 0 };
    if (p.line >= b->n) return tb_end(b);
    const tline *l = &b->l[p.line];
    if (p.col < 0) p.col = 0;
    if (p.col > l->len) p.col = l->len;
    while (p.col > 0 && p.col < l->len && cont(l->s[p.col])) p.col--;
    return p;
}

bool tb_left(const tbuf *b, tpos *p)
{
    if (p->col > 0) {
        do p->col--; while (p->col > 0 && cont(b->l[p->line].s[p->col]));
        return true;
    }
    if (p->line == 0) return false;
    p->line--;
    p->col = b->l[p->line].len;
    return true;
}

bool tb_right(const tbuf *b, tpos *p)
{
    const tline *l = &b->l[p->line];
    if (p->col < l->len) {
        do p->col++; while (p->col < l->len && cont(l->s[p->col]));
        return true;
    }
    if (p->line >= b->n - 1) return false;
    p->line++;
    p->col = 0;
    return true;
}

static bool word_byte(unsigned char c)
{
    return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
}

static bool word_at(const tbuf *b, tpos p)
{
    return p.col < b->l[p.line].len && word_byte((unsigned char)b->l[p.line].s[p.col]);
}

tpos tb_word_right(const tbuf *b, tpos p)
{
    if (p.col >= b->l[p.line].len) { tb_right(b, &p); return p; }
    while (p.col < b->l[p.line].len && !word_at(b, p)) tb_right(b, &p);
    while (p.col < b->l[p.line].len && word_at(b, p)) tb_right(b, &p);
    return p;
}

tpos tb_word_left(const tbuf *b, tpos p)
{
    if (p.col == 0) { tb_left(b, &p); return p; }
    tpos q = p;
    /* skip what isn't a word, then the word */
    while (q.col > 0) {
        tpos r = q;
        tb_left(b, &r);
        if (word_at(b, r)) break;
        q = r;
    }
    while (q.col > 0) {
        tpos r = q;
        tb_left(b, &r);
        if (!word_at(b, r)) break;
        q = r;
    }
    return q;
}

void tb_word_at(const tbuf *b, tpos p, tpos *a, tpos *e)
{
    p = tb_clamp(b, p);
    *a = *e = p;
    if (!word_at(b, p)) {
        tb_right(b, e);
        if (e->line != p.line) *e = p;
        return;
    }
    while (a->col > 0) {
        tpos r = *a;
        tb_left(b, &r);
        if (!word_at(b, r)) break;
        *a = r;
    }
    while (e->col < b->l[p.line].len && word_at(b, *e)) tb_right(b, e);
}

/* ---- finding ---- */

static bool same(const char *s, const char *n, size_t len, bool icase)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char a = (unsigned char)s[i], c = (unsigned char)n[i];
        if (icase) {
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32);
            if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        }
        if (a != c) return false;
    }
    return true;
}

/* A match in line i starting in [from, to], the first or the last. */
static int match_in(const tbuf *b, int i, const char *n, size_t len, int from, int to, bool last, bool icase)
{
    const tline *l = &b->l[i];
    int found = -1;
    if (to > l->len - (int)len) to = l->len - (int)len;
    for (int c = from < 0 ? 0 : from; c <= to; c++) {
        if (cont(l->s[c])) continue;
        if (same(l->s + c, n, len, icase)) {
            found = c;
            if (!last) break;
        }
    }
    return found;
}

bool tb_find(const tbuf *b, const char *needle, tpos from, bool forward, bool icase, tpos *a, tpos *e)
{
    size_t len = strlen(needle);
    if (!len || strchr(needle, '\n')) return false;
    from = tb_clamp(b, from);
    for (int k = 0; k <= b->n; k++) {
        int i, c;
        if (forward) {
            i = (from.line + k) % b->n;
            int start = k == 0 ? from.col : 0;
            int end = k == b->n ? from.col - 1 : 1 << 30;
            c = match_in(b, i, needle, len, start, end, false, icase);
        } else {
            i = ((from.line - k) % b->n + b->n) % b->n;
            int end = k == 0 ? from.col - 1 : 1 << 30;
            int start = k == b->n ? from.col : 0;
            c = match_in(b, i, needle, len, start, end, true, icase);
        }
        if (c >= 0) {
            *a = (tpos){ i, c };
            *e = (tpos){ i, c + (int)len };
            return true;
        }
    }
    return false;
}

int tb_replace_all(tbuf *b, const char *needle, const char *with, bool icase)
{
    size_t len = strlen(needle), wl = strlen(with);
    if (!len || strchr(needle, '\n')) return 0;
    tb_step(b);
    int count = 0;
    for (int i = 0; i < b->n; i++) {
        int c = 0;
        while ((c = match_in(b, i, needle, len, c, 1 << 30, false, icase)) >= 0) {
            tpos at = { i, c };
            tb_delete(b, at, (tpos){ i, c + (int)len });
            tpos end = tb_insert(b, at, with, wl);
            i = end.line;       /* `with` may hold no newline, but be safe */
            c = end.col;
            count++;
        }
    }
    tb_step(b);
    return count;
}

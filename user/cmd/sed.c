/*
 * sed.c: the stream editor.
 *
 * POSIX sed with the GNU additions scripts lean on: -E, -i, -s, one-line
 * a/i/c text, addr,+N and first~step addresses, I on regexes, Q, T, and
 * \n \t in patterns and replacements.  The script is compiled into a
 * list of commands; blocks and branches are indexes into that list.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <fcntl.h>
#include <regex.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cmd.h"

/* ---- growable strings ---- */

struct str {
    char *s;
    size_t n, cap;
};

static void str_reserve(struct str *b, size_t need)
{
    if (need + 1 <= b->cap) return;
    size_t c = b->cap ? b->cap : 64;
    while (c < need + 1) c *= 2;
    b->s = realloc(b->s, c);
    if (!b->s) diex(4, "%s", err_text(ENOMEM));
    b->cap = c;
}

static void str_set(struct str *b, const char *s, size_t n)
{
    str_reserve(b, n);
    memmove(b->s, s, n);
    b->n = n;
    b->s[n] = 0;
}

static void str_add(struct str *b, const char *s, size_t n)
{
    str_reserve(b, b->n + n);
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void str_addc(struct str *b, char c) { str_add(b, &c, 1); }

/* ---- the compiled script ---- */

enum atype { A_NONE, A_LINE, A_LAST, A_RE, A_STEP, A_PLUS };

struct addr {
    enum atype type;
    long n, step;
    regex_t *re;        /* NULL with A_RE: the last regex used */
};

struct cmd {
    struct addr a1, a2;
    bool negate;
    char c;
    /* range state */
    bool in_range;
    long range_end;     /* for A_PLUS and line numbers */
    /* arguments */
    char *text;         /* a i c: text; : b t T: label; r w: file name */
    int jump;           /* { : index of matching }; b t T: target, -1 = end */
    regex_t *re;        /* s */
    char *repl;
    size_t repl_len;
    bool global, print, ignore_case;
    long nth;
    FILE *wfile;
    char *ymap;         /* y: 256 bytes */
    int exit_code;      /* q Q */
};

static struct cmd *cmds;
static int ncmds, capcmds;
static bool extended, quiet, separate, in_place;
static const char *in_place_suffix;
static regex_t *last_re;

/* write files are shared by name */
static struct wf {
    char *name;
    FILE *f;
} *wfiles;
static int nwfiles;

static FILE *wfile_open(const char *name)
{
    if (strcmp(name, "/dev/stdout") == 0) return stdout;
    if (strcmp(name, "/dev/stderr") == 0) return stderr;
    for (int i = 0; i < nwfiles; i++)
        if (strcmp(wfiles[i].name, name) == 0) return wfiles[i].f;
    FILE *f = fopen(name, "we");
    if (!f) diee(4, "%s", name);
    wfiles = realloc(wfiles, (size_t)(nwfiles + 1) * sizeof *wfiles);
    wfiles[nwfiles].name = strdup(name);
    wfiles[nwfiles++].f = f;
    return f;
}

/* ---- parsing ---- */

static const char *src;     /* the whole script, joined with newlines */
static const char *p;

__attribute__((noreturn)) static void bad(const char *what)
{
    long col = (long)(p - src) + 1;
    diex(1, TR("스크립트 %ld번째 글자: %s", "-e expression #1, char %ld: %s"), col, what);
}

static void skip_ws(void)
{
    while (*p == ' ' || *p == '\t') p++;
}

/* Read up to the delimiter, turning \delim into delim and \n into a
 * newline; other escapes are kept for regcomp or the replacement. */
static char *read_delimited(char delim, bool is_regex, size_t *len)
{
    struct str b = { 0 };
    str_reserve(&b, 16);
    b.s[0] = 0;
    for (;;) {
        if (!*p) bad(TR("끝나지 않은 명령입니다", "unterminated command"));
        if (*p == '\\' && p[1]) {
            if (p[1] == delim) {
                str_addc(&b, delim);
                p += 2;
                continue;
            }
            if (p[1] == 'n') {
                str_addc(&b, '\n');
                p += 2;
                continue;
            }
            if (p[1] == 't' && is_regex) {
                str_addc(&b, '\t');
                p += 2;
                continue;
            }
            if (p[1] == '\n' && !is_regex) {
                str_addc(&b, '\n');
                p += 2;
                continue;
            }
            str_addc(&b, p[0]);
            str_addc(&b, p[1]);
            p += 2;
            continue;
        }
        if (*p == delim) {
            p++;
            break;
        }
        if (*p == '[' && is_regex) {
            /* a bracket expression may hold the delimiter */
            const char *q = p + 1;
            if (*q == '^') q++;
            if (*q == ']') q++;
            while (*q && *q != ']') {
                if (*q == '[' && (q[1] == ':' || q[1] == '.' || q[1] == '=')) {
                    char kind = q[1];
                    q += 2;
                    while (*q && !(q[0] == kind && q[1] == ']')) q++;
                    if (*q) q += 2;
                    continue;
                }
                q++;
            }
            if (*q == ']') {
                str_add(&b, p, (size_t)(q - p + 1));
                p = q + 1;
                continue;
            }
        }
        str_addc(&b, *p++);
    }
    if (len) *len = b.n;
    return b.s;
}

static regex_t *compile_re(const char *pat, bool icase)
{
    if (!*pat) return NULL;     /* the last regex */
    regex_t *re = malloc(sizeof *re);
    int r = regcomp(re, pat, (extended ? REG_EXTENDED : 0) | (icase ? REG_ICASE : 0));
    if (r) {
        char msg[256];
        regerror(r, re, msg, sizeof msg);
        bad(msg);
    }
    return re;
}

static long read_number(void)
{
    long v = 0;
    if (!isdigit((unsigned char)*p)) bad(TR("숫자가 필요합니다", "expected a number"));
    while (isdigit((unsigned char)*p)) v = v * 10 + (*p++ - '0');
    return v;
}

static bool read_addr(struct addr *a)
{
    a->type = A_NONE;
    if (isdigit((unsigned char)*p)) {
        a->n = read_number();
        if (*p == '~') {
            p++;
            a->step = read_number();
            a->type = A_STEP;
        } else {
            a->type = A_LINE;
        }
        return true;
    }
    if (*p == '$') {
        p++;
        a->type = A_LAST;
        return true;
    }
    if (*p == '/' || *p == '\\') {
        char delim = '/';
        if (*p == '\\') {
            p++;
            delim = *p;
            if (!delim || delim == '\n' || delim == '\\') bad(TR("잘못된 구분자입니다", "bad delimiter"));
        }
        p++;
        char *pat = read_delimited(delim, true, NULL);
        bool icase = false;
        while (*p == 'I' || *p == 'M') {
            if (*p == 'I') icase = true;
            p++;
        }
        a->type = A_RE;
        a->re = compile_re(pat, icase);
        free(pat);
        return true;
    }
    return false;
}

/* Text for a, i, c: "a text", "a\" newline "text", lines joined by "\". */
static char *read_text(void)
{
    skip_ws();
    if (*p == '\\') {
        p++;
        skip_ws();
        if (*p == '\n') p++;
    }
    struct str b = { 0 };
    str_reserve(&b, 16);
    b.s[0] = 0;
    while (*p && *p != '\n') {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == '\n') str_addc(&b, '\n');
            else if (*p == 't') str_addc(&b, '\t');
            else str_addc(&b, *p);
            p++;
            continue;
        }
        str_addc(&b, *p++);
    }
    return b.s;
}

static char *read_label(void)
{
    skip_ws();
    const char *start = p;
    while (*p && *p != '\n' && *p != ';' && *p != '}') p++;
    const char *end = p;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) end--;
    return strndup(start, (size_t)(end - start));
}

static char *read_filename(void)
{
    skip_ws();
    const char *start = p;
    while (*p && *p != '\n') p++;
    return strndup(start, (size_t)(p - start));
}

static struct cmd *new_cmd(void)
{
    if (ncmds == capcmds) {
        capcmds = capcmds ? capcmds * 2 : 32;
        cmds = realloc(cmds, (size_t)capcmds * sizeof *cmds);
    }
    struct cmd *c = &cmds[ncmds++];
    memset(c, 0, sizeof *c);
    c->jump = -1;
    return c;
}

static void compile(void)
{
    int stack[64], depth = 0;
    p = src;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == ';') p++;
        if (!*p) break;
        if (*p == '#') {
            while (*p && *p != '\n') p++;
            continue;
        }
        struct cmd *c = new_cmd();
        if (read_addr(&c->a1)) {
            skip_ws();
            if (*p == ',') {
                p++;
                skip_ws();
                if (*p == '+') {
                    p++;
                    c->a2.type = A_PLUS;
                    c->a2.n = read_number();
                } else if (*p == '~') {
                    p++;
                    c->a2.type = A_STEP;     /* addr1,~N: up to a multiple of N */
                    c->a2.n = 0;
                    c->a2.step = read_number();
                } else if (!read_addr(&c->a2)) {
                    bad(TR("두 번째 주소가 없습니다", "missing second address"));
                }
            }
        }
        skip_ws();
        while (*p == '!') {
            c->negate = true;
            p++;
            skip_ws();
        }
        c->c = *p;
        if (!*p) bad(TR("명령이 없습니다", "missing command"));
        p++;
        switch (c->c) {
        case '{':
            if (depth == 64) bad(TR("{ 가 너무 깊습니다", "too many {"));
            stack[depth++] = ncmds - 1;
            continue;
        case '}':
            if (!depth) bad(TR("짝이 없는 } 입니다", "unexpected `}'"));
            if (c->a1.type != A_NONE) bad(TR("} 에는 주소를 붙일 수 없습니다", "} doesn't want any addresses"));
            cmds[stack[--depth]].jump = ncmds - 1;
            break;
        case 'a': case 'i': case 'c':
            c->text = read_text();
            continue;
        case ':':
            if (c->a1.type != A_NONE) bad(TR(": 에는 주소를 붙일 수 없습니다", ": doesn't want any addresses"));
            c->text = read_label();
            if (!*c->text) bad(TR("이름표가 비었습니다", "\":\" lacks a label"));
            break;
        case 'b': case 't': case 'T':
            c->text = read_label();
            break;
        case 'r': case 'R':
            c->text = read_filename();
            continue;
        case 'w': case 'W':
            c->text = read_filename();
            c->wfile = wfile_open(c->text);
            continue;
        case 'q': case 'Q':
            skip_ws();
            if (isdigit((unsigned char)*p)) c->exit_code = (int)read_number();
            break;
        case 'l': case 'L':
            skip_ws();
            if (isdigit((unsigned char)*p)) read_number();
            break;
        case 's': {
            char delim = *p;
            if (!delim || delim == '\n' || delim == '\\') bad(TR("s 명령의 구분자가 잘못되었습니다", "unterminated `s' command"));
            p++;
            char *pat = read_delimited(delim, true, NULL);
            c->repl = read_delimited(delim, false, &c->repl_len);
            for (;;) {
                if (*p == 'g') c->global = true;
                else if (*p == 'p') c->print = true;
                else if (*p == 'i' || *p == 'I') c->ignore_case = true;
                else if (*p == 'm' || *p == 'M' || *p == 'e') {}
                else if (isdigit((unsigned char)*p)) {
                    c->nth = read_number();
                    if (c->nth == 0) bad(TR("0번째는 없습니다", "number option to `s' command may not be zero"));
                    continue;
                } else if (*p == 'w') {
                    p++;
                    char *f = read_filename();
                    c->wfile = wfile_open(f);
                    free(f);
                    break;
                } else break;
                p++;
            }
            c->re = compile_re(pat, c->ignore_case);
            free(pat);
            break;
        }
        case 'y': {
            char delim = *p++;
            size_t l1, l2;
            char *a = read_delimited(delim, false, &l1), *b = read_delimited(delim, false, &l2);
            /* both sides may hold \\ for a backslash */
            char *ua = a, *ub = b;
            struct str x = { 0 }, y = { 0 };
            for (size_t i = 0; i < l1; i++) str_addc(&x, ua[i] == '\\' && i + 1 < l1 && ua[i + 1] == '\\' ? ua[i++] : ua[i]);
            for (size_t i = 0; i < l2; i++) str_addc(&y, ub[i] == '\\' && i + 1 < l2 && ub[i + 1] == '\\' ? ub[i++] : ub[i]);
            if (x.n != y.n) bad(TR("y 명령의 두 쪽 길이가 다릅니다", "strings for `y' command are different lengths"));
            c->ymap = malloc(256);
            for (int k = 0; k < 256; k++) c->ymap[k] = (char)k;
            for (size_t k = 0; k < x.n; k++) c->ymap[(unsigned char)x.s[k]] = y.s[k];
            free(a);
            free(b);
            free(x.s);
            free(y.s);
            break;
        }
        case '=': case 'd': case 'D': case 'g': case 'G': case 'h': case 'H': case 'n': case 'N': case 'p':
        case 'P': case 'x': case 'z': case 'F':
            break;
        default:
            bad(TR("알 수 없는 명령입니다", "unknown command"));
        }
        skip_ws();
        if (*p == '}' ) continue;
        if (*p == '#') continue;
        if (*p && *p != ';' && *p != '\n') bad(TR("명령 뒤에 남는 글자가 있습니다", "extra characters after command"));
    }
    if (depth) bad(TR("짝이 없는 { 입니다", "unmatched `{'"));
    /* resolve labels */
    for (int i = 0; i < ncmds; i++) {
        struct cmd *c = &cmds[i];
        if (c->c != 'b' && c->c != 't' && c->c != 'T') continue;
        if (!*c->text) {
            c->jump = -1;
            continue;
        }
        int found = -2;
        for (int k = 0; k < ncmds; k++)
            if (cmds[k].c == ':' && strcmp(cmds[k].text, c->text) == 0) found = k;
        if (found == -2) diex(1, TR("이름표를 찾을 수 없습니다: %s", "can't find label for jump to `%s'"), c->text);
        c->jump = found;
    }
}

/* ---- input ---- */

static char **files;
static int nfiles, cur_file = -1;
static FILE *in;
static const char *in_name;
static long lineno;
static bool next_line_ready;
static struct str next_line;
static bool next_has_nl;
static FILE *out;
static char *tmp_path;
static int rc;

static bool open_next_file(void)
{
    for (;;) {
        if (in) {
            close_input(in);
            in = NULL;
        }
        if (++cur_file >= nfiles) return false;
        in = open_input(files[cur_file]);
        if (!in) {
            rc = 2;
            continue;
        }
        in_name = files[cur_file];
        return true;
    }
}

/* Read one line ahead so $ is known. */
static bool fetch(struct str *dst, bool *has_nl)
{
    for (;;) {
        if (!in && !open_next_file()) return false;
        size_t len;
        char *l = read_line(in, &len);
        if (!l) {
            if (separate || in_place) return false;    /* each file stands alone */
            close_input(in);
            in = NULL;
            continue;
        }
        *has_nl = len && l[len - 1] == '\n';
        str_set(dst, l, *has_nl ? len - 1 : len);
        return true;
    }
}

static bool read_next(struct str *ps, bool *has_nl)
{
    if (!next_line_ready) {
        if (!fetch(&next_line, &next_has_nl)) return false;
    }
    str_set(ps, next_line.s, next_line.n);
    *has_nl = next_has_nl;
    next_line_ready = fetch(&next_line, &next_has_nl);
    lineno++;
    return true;
}

static bool is_last(void) { return !next_line_ready; }

/* ---- running ---- */

static struct str ps, hs, append_q;
static bool ps_has_nl = true, quit_now, deleted;
static int quit_code;

static void emit(FILE *f, const char *s, size_t n, bool nl)
{
    fwrite(s, 1, n, f);
    if (nl) putc('\n', f);
}

static bool match_re(regex_t *re, const char *s)
{
    if (!re) re = last_re;
    if (!re) diex(1, TR("앞에 쓴 정규식이 없습니다", "no previous regular expression"));
    last_re = re;
    return regexec(re, s, 0, NULL, 0) == 0;
}

static bool addr_match(struct addr *a)
{
    switch (a->type) {
    case A_NONE: return true;
    case A_LINE: return lineno == a->n;
    case A_LAST: return is_last();
    case A_RE: return match_re(a->re, ps.s);
    case A_STEP: return a->step <= 0 ? lineno == a->n : lineno >= a->n && (lineno - a->n) % a->step == 0;
    case A_PLUS: return false;
    }
    return false;
}

static bool selected(struct cmd *c)
{
    bool r;
    if (c->a1.type == A_NONE) r = true;
    else if (c->a2.type == A_NONE) r = addr_match(&c->a1);
    else if (c->in_range) {
        r = true;
        bool end;
        if (c->a2.type == A_LINE) end = lineno >= c->a2.n;
        else if (c->a2.type == A_PLUS) end = lineno >= c->range_end;
        else if (c->a2.type == A_STEP) end = c->a2.step <= 0 || lineno % c->a2.step == 0;
        else end = addr_match(&c->a2);
        if (end) c->in_range = false;
    } else if (addr_match(&c->a1)) {
        r = true;
        /* a line-number end at or before the start closes at once */
        if (c->a2.type == A_LINE) c->in_range = c->a2.n > lineno;
        else if (c->a2.type == A_PLUS) {
            c->range_end = lineno + c->a2.n;
            c->in_range = c->a2.n > 0;
        } else if (c->a2.type == A_STEP) c->in_range = c->a2.step > 0 && lineno % c->a2.step != 0;
        else if (c->a2.type == A_LAST) c->in_range = !is_last();
        else c->in_range = true;
    } else {
        r = false;
    }
    return c->negate ? !r : r;
}

static bool do_subst(struct cmd *c)
{
    regex_t *re = c->re ? c->re : last_re;
    if (!re) diex(1, TR("앞에 쓴 정규식이 없습니다", "no previous regular expression"));
    last_re = re;
    struct str res = { 0 };
    str_reserve(&res, ps.n);
    res.s[0] = 0;
    regmatch_t m[10];
    size_t off = 0;
    long count = 0;
    bool did = false;
    bool after_match = false;   /* off sits right where a match ended */
    while (off <= ps.n) {
        if (regexec(re, ps.s + off, 10, m, off ? REG_NOTBOL : 0) != 0) break;
        size_t ms = off + (size_t)m[0].rm_so, me = off + (size_t)m[0].rm_eo;
        if (ms == me && ms == off && after_match) {
            /* no empty match right after a match ("abc" with b* and g gives XaXcX) */
            after_match = false;
            if (off < ps.n) str_addc(&res, ps.s[off]);
            off++;
            continue;
        }
        after_match = true;
        count++;
        str_add(&res, ps.s + off, ms - off);
        if (c->nth && count < c->nth) {
            /* not this one yet: keep the match as it is */
            str_add(&res, ps.s + ms, me - ms);
        } else {
            did = true;
            for (size_t i = 0; i < c->repl_len; i++) {
                char ch = c->repl[i];
                if (ch == '&') {
                    str_add(&res, ps.s + ms, me - ms);
                } else if (ch == '\\' && i + 1 < c->repl_len) {
                    char e = c->repl[++i];
                    if (e >= '0' && e <= '9') {
                        int g = e - '0';
                        if (m[g].rm_so >= 0) str_add(&res, ps.s + off + m[g].rm_so, (size_t)(m[g].rm_eo - m[g].rm_so));
                    } else if (e == 'n') str_addc(&res, '\n');
                    else if (e == 't') str_addc(&res, '\t');
                    else str_addc(&res, e);
                } else {
                    str_addc(&res, ch);
                }
            }
            if (!c->global) {
                off = me;
                str_add(&res, ps.s + off, ps.n - off);
                off = ps.n + 1;
                break;
            }
        }
        if (me == ms) {
            /* empty match: copy one character and move on */
            if (ms < ps.n) str_addc(&res, ps.s[ms]);
            off = me + 1;
            after_match = false;
        } else {
            off = me;
        }
    }
    if (off <= ps.n) str_add(&res, ps.s + off, ps.n - off);
    if (did) {
        free(ps.s);
        ps = res;
    } else {
        free(res.s);
    }
    return did;
}

static void list_line(void)
{
    /* l: show unprintable bytes as escapes, end with $ */
    int col = 0;
    for (size_t i = 0; i < ps.n; i++) {
        unsigned char ch = (unsigned char)ps.s[i];
        char tmp[8];
        if (ch == '\\') strcpy(tmp, "\\\\");
        else if (ch == '\a') strcpy(tmp, "\\a");
        else if (ch == '\b') strcpy(tmp, "\\b");
        else if (ch == '\f') strcpy(tmp, "\\f");
        else if (ch == '\n') strcpy(tmp, "\\n");
        else if (ch == '\r') strcpy(tmp, "\\r");
        else if (ch == '\t') strcpy(tmp, "\\t");
        else if (ch == '\v') strcpy(tmp, "\\v");
        else if (ch < 32 || ch == 127) snprintf(tmp, sizeof tmp, "\\%03o", ch);
        else { tmp[0] = (char)ch; tmp[1] = 0; }
        size_t l = strlen(tmp);
        if (col + (int)l > 69) {
            fputs("\\\n", out);
            col = 0;
        }
        fputs(tmp, out);
        col += (int)l;
    }
    fputs("$\n", out);
}

static void queue_file(const char *name)
{
    FILE *f = fopen(name, "re");
    if (!f) return;     /* r of a missing file is silently nothing */
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_add(&append_q, buf, n);
    if (append_q.n && append_q.s[append_q.n - 1] != '\n') str_addc(&append_q, '\n');
    fclose(f);
}

static void flush_append(void)
{
    if (append_q.n) fwrite(append_q.s, 1, append_q.n, out);
    append_q.n = 0;
}

static void end_cycle(void)
{
    if (!quiet && !deleted) emit(out, ps.s, ps.n, ps_has_nl);
    flush_append();
}

/* Run the script over the pattern space.  Returns false to stop input. */
static void run_cycle(void)
{
    bool replaced = false;
    deleted = false;
    for (int pc = 0; pc < ncmds; pc++) {
        struct cmd *c = &cmds[pc];
        if (c->c == ':' || c->c == '}') continue;
        if (!selected(c)) {
            if (c->c == '{') pc = c->jump;
            continue;
        }
        switch (c->c) {
        case '{': break;
        case '=': fprintf(out, "%ld\n", lineno); break;
        case 'a': str_add(&append_q, c->text, strlen(c->text)); str_addc(&append_q, '\n'); break;
        case 'i': fputs(c->text, out); putc('\n', out); break;
        case 'c':
            /* in a range, print the text once at its end */
            if (c->a2.type == A_NONE || !c->in_range || c->negate) {
                fputs(c->text, out);
                putc('\n', out);
            }
            deleted = true;
            flush_append();
            return;
        case 'd': deleted = true; flush_append(); return;
        case 'D': {
            char *nlp = memchr(ps.s, '\n', ps.n);
            if (!nlp) { deleted = true; flush_append(); return; }
            size_t rest = ps.n - (size_t)(nlp - ps.s) - 1;
            memmove(ps.s, nlp + 1, rest);
            ps.n = rest;
            ps.s[rest] = 0;
            flush_append();
            /* restart without reading */
            pc = -1;
            replaced = false;
            continue;
        }
        case 'g': str_set(&ps, hs.s ? hs.s : "", hs.n); break;
        case 'G': str_addc(&ps, '\n'); str_add(&ps, hs.s ? hs.s : "", hs.n); break;
        case 'h': str_set(&hs, ps.s, ps.n); break;
        case 'H': str_addc(&hs, '\n'); str_add(&hs, ps.s, ps.n); break;
        case 'x': { struct str t = ps; ps = hs; hs = t; if (!ps.s) str_set(&ps, "", 0); break; }
        case 'l': list_line(); break;
        case 'n':
            if (quit_now) return;
            if (!quiet) emit(out, ps.s, ps.n, ps_has_nl);
            flush_append();
            if (!read_next(&ps, &ps_has_nl)) { deleted = true; quit_now = true; return; }
            break;
        case 'N': {
            struct str line = { 0 };
            bool nl;
            flush_append();
            if (!read_next(&line, &nl)) {
                /* GNU prints the pattern space when N runs out */
                quit_now = true;
                free(line.s);
                return;
            }
            str_addc(&ps, '\n');
            str_add(&ps, line.s, line.n);
            ps_has_nl = nl;
            free(line.s);
            break;
        }
        case 'p': emit(out, ps.s, ps.n, true); break;
        case 'P': {
            char *nlp = memchr(ps.s, '\n', ps.n);
            emit(out, ps.s, nlp ? (size_t)(nlp - ps.s) : ps.n, true);
            break;
        }
        case 'q': quit_now = true; quit_code = c->exit_code; return;
        case 'Q': quit_now = true; quit_code = c->exit_code; deleted = true; append_q.n = 0; return;
        case 'r': queue_file(c->text); break;
        case 'w': emit(c->wfile, ps.s, ps.n, true); break;
        case 'W': {
            char *nlp = memchr(ps.s, '\n', ps.n);
            emit(c->wfile, ps.s, nlp ? (size_t)(nlp - ps.s) : ps.n, true);
            break;
        }
        case 's':
            if (do_subst(c)) {
                replaced = true;
                if (c->print) emit(out, ps.s, ps.n, true);
                if (c->wfile) emit(c->wfile, ps.s, ps.n, true);
            }
            break;
        case 'y':
            for (size_t i = 0; i < ps.n; i++) ps.s[i] = c->ymap[(unsigned char)ps.s[i]];
            break;
        case 'z': ps.n = 0; ps.s[0] = 0; break;
        case 'F': fprintf(out, "%s\n", strcmp(in_name, "-") ? in_name : "-"); break;
        case 'b':
            if (c->jump < 0) pc = ncmds;
            else pc = c->jump;
            break;
        case 't': case 'T': {
            bool go = c->c == 't' ? replaced : !replaced;
            if (c->c == 't' || go) replaced = false;
            if (go) pc = c->jump < 0 ? ncmds : c->jump;
            break;
        }
        }
    }
}

static void process(void)
{
    while (!quit_now && read_next(&ps, &ps_has_nl)) {
        run_cycle();
        end_cycle();
    }
}

static int finish_in_place(const char *path)
{
    if (fclose(out) == EOF) {
        warne("%s", tmp_path);
        unlink(tmp_path);
        return 4;
    }
    if (in_place_suffix && *in_place_suffix) {
        char bak[4096];
        if (strchr(in_place_suffix, '*')) {
            /* GNU: * stands for the file name */
            size_t k = 0;
            for (const char *s = in_place_suffix; *s && k + 1 < sizeof bak; s++) {
                if (*s == '*') k += (size_t)snprintf(bak + k, sizeof bak - k, "%s", path);
                else bak[k++] = *s;
            }
            bak[k] = 0;
        } else {
            snprintf(bak, sizeof bak, "%s%s", path, in_place_suffix);
        }
        if (link(path, bak) < 0 && rename(path, bak) < 0) warne("%s", bak);
    }
    if (rename(tmp_path, path) < 0) {
        warne("%s", path);
        unlink(tmp_path);
        return 4;
    }
    return 0;
}

int sed_main(int argc, char **argv)
{
    struct str script = { 0 };
    str_reserve(&script, 64);
    script.s[0] = 0;
    bool have_script = false;
    /* -i takes its suffix attached only, so it can't use opts' ':' */
    int i = 1;
    for (; i < argc; i++) {
        char *a = argv[i];
        if (a[0] != '-' || !a[1]) break;
        if (strcmp(a, "--") == 0) { i++; break; }
        if (strcmp(a, "--posix") == 0 || strcmp(a, "--debug") == 0) continue;
        if (strcmp(a, "--quiet") == 0 || strcmp(a, "--silent") == 0) { quiet = true; continue; }
        if (strcmp(a, "--regexp-extended") == 0) { extended = true; continue; }
        if (strncmp(a, "--in-place", 10) == 0) {
            in_place = true;
            in_place_suffix = a[10] == '=' ? a + 11 : NULL;
            continue;
        }
        if (strncmp(a, "--expression=", 13) == 0) {
            if (have_script) str_addc(&script, '\n');
            str_add(&script, a + 13, strlen(a + 13));
            have_script = true;
            continue;
        }
        for (char *q = a + 1; *q; q++) {
            if (*q == 'n') quiet = true;
            else if (*q == 'E' || *q == 'r') extended = true;
            else if (*q == 's') separate = true;
            else if (*q == 'u' || *q == 'z' ) {}
            else if (*q == 'i') {
                in_place = true;
                in_place_suffix = q[1] ? q + 1 : NULL;
                break;
            } else if (*q == 'e' || *q == 'f') {
                const char *val = q[1] ? q + 1 : (i + 1 < argc ? argv[++i] : NULL);
                if (!val) usage();
                if (have_script) str_addc(&script, '\n');
                if (*q == 'e') {
                    str_add(&script, val, strlen(val));
                } else {
                    FILE *f = strcmp(val, "-") == 0 ? stdin : fopen(val, "re");
                    if (!f) diee(1, "%s", val);
                    char buf[4096];
                    size_t n;
                    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_add(&script, buf, n);
                    if (f != stdin) fclose(f);
                    if (script.n && script.s[script.n - 1] == '\n') script.s[--script.n] = 0;
                }
                have_script = true;
                break;
            } else {
                warnx(TR("알 수 없는 옵션입니다: -%c", "unknown option: -%c"), *q);
                usage();
            }
        }
    }
    if (!have_script) {
        if (i >= argc) usage();
        str_add(&script, argv[i], strlen(argv[i]));
        i++;
    }
    src = script.s;
    compile();
    char *dash[] = { (char *)"-" };
    nfiles = argc - i;
    files = nfiles ? argv + i : dash;
    if (!nfiles) nfiles = 1;
    out = stdout;
    if (!in_place) {
        process();
        /* q leaves the rest of the input alone; that's fine for files */
    } else {
        char **paths = files;
        int npaths = nfiles;
        for (int k = 0; k < npaths && !quit_now; k++) {
            char *path = paths[k];
            struct stat st;
            if (strcmp(path, "-") == 0 || stat(path, &st) < 0 || !S_ISREG(st.st_mode)) {
                warnx(TR("%s: 일반 파일만 바로 고칠 수 있습니다", "couldn't edit %s: not a regular file"), path);
                rc = 4;
                continue;
            }
            size_t tl = strlen(path) + 16;
            tmp_path = malloc(tl);
            snprintf(tmp_path, tl, "%s.sedXXXXXX", path);
            int fd = mkstemp(tmp_path);
            if (fd < 0) diee(4, "%s", tmp_path);
            fchmod(fd, st.st_mode & 07777);
            out = fdopen(fd, "w");
            /* each file is its own input: line numbers and ranges restart */
            files = &paths[k];
            nfiles = 1;
            cur_file = -1;
            in = NULL;
            next_line_ready = false;
            lineno = 0;
            for (int c = 0; c < ncmds; c++) cmds[c].in_range = false;
            process();
            if (finish_in_place(path)) rc = 4;
            free(tmp_path);
            tmp_path = NULL;
            out = stdout;
        }
    }
    for (int k = 0; k < nwfiles; k++)
        if (wfiles[k].f != stdout && wfiles[k].f != stderr) fclose(wfiles[k].f);
    if (quit_now && quit_code) return quit_code;
    return rc;
}

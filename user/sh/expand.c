/*
 * expand.c: turning a raw word into fields.
 *
 * A word is expanded in one left-to-right pass that builds a string and,
 * beside it, one flag per byte saying where the byte came from:
 *
 *   'l'  literal text of the word, unquoted: may be a glob character
 *   'q'  quoted: never split, never a glob character
 *   'e'  the unquoted result of an expansion: split at IFS, may glob
 *
 * Field splitting then breaks the string only at IFS bytes flagged 'e',
 * and pathname expansion treats * ? [ as special only where they are not
 * 'q'.  "$@" is the one expansion that makes several fields by itself;
 * it ends the current piece, so a word is a list of pieces.
 *
 * ${x:-word} and the like expand `word` into the same pieces, as part of
 * the word they are in, which is what makes ${x:-"$@"} work.
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fnmatch.h>
#include <glob.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sh.h"

struct piece {
    struct str s;           /* bytes */
    struct str f;           /* one flag per byte */
    bool quoted;            /* had quotes: survives as an empty field */
};

struct ctx {
    int flags;
    struct piece *pieces;
    int npieces;
    bool err;
};

static struct piece *cur(struct ctx *x)
{
    if (x->npieces == 0) {
        x->pieces = xzalloc(sizeof *x->pieces);
        x->npieces = 1;
    }
    return &x->pieces[x->npieces - 1];
}

static void new_piece(struct ctx *x)
{
    cur(x);
    x->pieces = xrealloc(x->pieces, (size_t)(x->npieces + 1) * sizeof *x->pieces);
    memset(&x->pieces[x->npieces], 0, sizeof x->pieces[0]);
    x->npieces++;
}

static void put(struct ctx *x, char c, char flag)
{
    struct piece *p = cur(x);
    str_putc(&p->s, c);
    str_putc(&p->f, flag);
}

static void put_str(struct ctx *x, const char *s, char flag)
{
    for (; *s; s++) put(x, *s, flag);
}

static void free_ctx(struct ctx *x)
{
    for (int i = 0; i < x->npieces; i++) {
        str_free(&x->pieces[i].s);
        str_free(&x->pieces[i].f);
    }
    free(x->pieces);
    x->pieces = NULL;
    x->npieces = 0;
}

/* p points just past an opening bracket; return the matching close. */
static const char *skip_group(const char *p, char open, char close)
{
    int depth = 1;
    struct paren_track t;
    ptrack_init(&t);
    while (*p) {
        char c = *p;
        bool eat = false;
        if (open == '(') {
            int d = ptrack_feed(&t, c, p[1], &eat);
            if (eat) { p += 2; continue; }
            if (c == '(' || c == ')') {
                depth += d;
                if (depth == 0) return p;
                p++;
                continue;
            }
        }
        if (c == '\\' && p[1]) { p += 2; continue; }
        if (c == '\'') {
            p++;
            while (*p && *p != '\'') p++;
            if (*p) p++;
            continue;
        }
        if (c == '"') {
            p++;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p++;
                else if (*p == '$' && p[1] == '(') { p = skip_group(p + 2, '(', ')'); if (!*p) return p; }
                else if (*p == '$' && p[1] == '{') { p = skip_group(p + 2, '{', '}'); if (!*p) return p; }
                else if (*p == '`') { p++; while (*p && *p != '`') { if (*p == '\\' && p[1]) p++; p++; } }
                if (*p) p++;
            }
            if (*p) p++;
            continue;
        }
        if (c == '`') {
            p++;
            while (*p && *p != '`') { if (*p == '\\' && p[1]) p++; p++; }
            if (*p) p++;
            continue;
        }
        if (c == open) depth++;
        else if (c == close && --depth == 0) return p;
        p++;
    }
    return p;
}

static const char *process(struct ctx *x, const char *p, bool dq, const char *end);

/* ---- parameters ---- */

static char *opt_letters(void)
{
    struct str b = { 0 };
    if (sh.opt_allexport) str_putc(&b, 'a');
    if (sh.opt_notify) str_putc(&b, 'b');
    if (sh.opt_noclobber) str_putc(&b, 'C');
    if (sh.opt_errexit) str_putc(&b, 'e');
    if (sh.opt_noglob) str_putc(&b, 'f');
    if (sh.interactive) str_putc(&b, 'i');
    if (sh.opt_monitor) str_putc(&b, 'm');
    if (sh.opt_noexec) str_putc(&b, 'n');
    if (sh.opt_nounset) str_putc(&b, 'u');
    if (sh.opt_verbose) str_putc(&b, 'v');
    if (sh.opt_xtrace) str_putc(&b, 'x');
    return str_take(&b);
}

/* The value of a parameter, or NULL if unset.  Caller frees. */
static char *param_value(const char *name)
{
    char buf[32];
    if (name[0] && !name[1]) {
        switch (name[0]) {
        case '?': snprintf(buf, sizeof buf, "%d", sh.status); return xstrdup(buf);
        case '$': snprintf(buf, sizeof buf, "%d", (int)sh.pid); return xstrdup(buf);
        case '!':
            if (!sh.last_bg) return NULL;
            snprintf(buf, sizeof buf, "%d", (int)sh.last_bg);
            return xstrdup(buf);
        case '#': snprintf(buf, sizeof buf, "%d", params.n); return xstrdup(buf);
        case '-': return opt_letters();
        case '0': return xstrdup(sh.arg0 ? sh.arg0 : "dsh");
        }
    }
    if (name[0] >= '0' && name[0] <= '9') {
        int i = atoi(name);
        return i >= 1 && i <= params.n ? xstrdup(params.v[i - 1]) : NULL;
    }
    if (strcmp(name, "LINENO") == 0) {
        snprintf(buf, sizeof buf, "%d", sh.line);
        return xstrdup(buf);
    }
    if (strcmp(name, "RANDOM") == 0) {
        snprintf(buf, sizeof buf, "%d", (int)(random() & 0x7fff));
        return xstrdup(buf);
    }
    const char *v = var_get(name);
    return v ? xstrdup(v) : NULL;
}

static char *join_params(char sep_from_ifs)
{
    (void)sep_from_ifs;
    const char *ifs = var_get("IFS");
    struct str b = { 0 };
    for (int i = 0; i < params.n; i++) {
        if (i && (!ifs || *ifs)) str_putc(&b, ifs ? ifs[0] : ' ');
        str_puts(&b, params.v[i]);
    }
    return str_take(&b);
}

/* Insert an expansion's result. */
static void put_result(struct ctx *x, const char *s, bool dq)
{
    put_str(x, s, dq || !(x->flags & X_FIELDS) ? 'q' : 'e');
}

/* In a pattern context, an unquoted expansion is still a pattern. */
static void put_result_pat(struct ctx *x, const char *s, bool dq)
{
    if (x->flags & X_PATTERN) put_str(x, s, dq ? 'q' : 'l');
    else put_result(x, s, dq);
}

static bool at_zero_hint;   /* "$@" with no parameters inside the current quotes */

static void put_at(struct ctx *x, bool dq, bool star)
{
    if (!(x->flags & X_FIELDS) || (star && dq)) {
        char *j = join_params(0);
        put_result_pat(x, j, dq);
        free(j);
        return;
    }
    if (params.n == 0) {
        if (dq) at_zero_hint = true;
        return;
    }
    for (int i = 0; i < params.n; i++) {
        if (i) new_piece(x);
        if (dq) cur(x)->quoted = true;
        put_result(x, params.v[i], dq);
    }
}

static bool nounset_error(const char *name)
{
    sh_error(TR("%s: 설정되지 않은 변수입니다", "%s: parameter not set"), name);
    return false;
}

/* Expand `word` (raw text from p to end) into a separate string. */
static char *sub_expand(const char *p, const char *end, int flags, bool dq, bool *ok)
{
    struct ctx y = { .flags = flags };
    process(&y, p, dq, end);
    if (y.err) *ok = false;
    struct str b = { 0 };
    for (int i = 0; i < y.npieces; i++) {
        if (i) str_putc(&b, ' ');
        struct piece *pc = &y.pieces[i];
        for (size_t k = 0; k < pc->s.len; k++) {
            char c = pc->s.s[k], f = pc->f.s[k];
            if ((flags & X_PATTERN) && f == 'q' && strchr("*?[]\\", c)) str_putc(&b, '\\');
            str_putc(&b, c);
        }
    }
    free_ctx(&y);
    return str_take(&b);
}

/* Remove the shortest/longest prefix/suffix matching pat. */
static char *trim(const char *val, const char *pat, bool suffix, bool longest)
{
    size_t n = strlen(val);
    char *tmp = xmalloc(n + 1);
    char *res = NULL;
    if (!suffix) {
        for (size_t k = 0; k <= n; k++) {
            size_t len = longest ? n - k : k;
            memcpy(tmp, val, len);
            tmp[len] = 0;
            if (fnmatch(pat, tmp, 0) == 0) { res = xstrdup(val + len); break; }
        }
    } else {
        for (size_t k = 0; k <= n; k++) {
            size_t start = longest ? k : n - k;
            if (fnmatch(pat, val + start, 0) == 0) { res = xstrndup(val, start); break; }
        }
    }
    free(tmp);
    return res ? res : xstrdup(val);
}

/* ${x/pat/rep}, ${x//pat/rep}, ${x/#pat/rep}, ${x/%pat/rep} */
static char *replace(const char *val, const char *pat, const char *rep, char mode)
{
    size_t n = strlen(val);
    struct str b = { 0 };
    char *tmp = xmalloc(n + 1);
    size_t i = 0;
    bool done = false;
    while (i <= n) {
        if (done || (mode == '#' && i > 0)) break;
        /* longest match starting at i */
        size_t best = (size_t)-1;
        for (size_t len = n - i + 1; len-- > 0;) {
            if (mode == '%' && i + len != n) continue;
            memcpy(tmp, val + i, len);
            tmp[len] = 0;
            if (fnmatch(pat, tmp, 0) == 0) { best = len; break; }
        }
        if (best != (size_t)-1 && !(best == 0 && *pat)) {
            str_puts(&b, rep);
            i += best;
            if (mode != '/') done = true;
            if (best == 0) {
                if (i < n) str_putc(&b, val[i]);
                i++;
            }
            continue;
        }
        if (i < n) str_putc(&b, val[i]);
        i++;
    }
    if (i < n) str_puts(&b, val + i);
    free(tmp);
    return str_take(&b);
}

/* p points after "${"; end is the matching '}'. */
static void expand_brace(struct ctx *x, const char *p, const char *end, bool dq)
{
    char name[256];
    size_t nl = 0;
    bool length = false;

    if (*p == '#' && p + 1 < end) {
        length = true;
        p++;
    }
    if (*p == '@' || *p == '*' || *p == '#' || *p == '?' || *p == '-' || *p == '$' || *p == '!' ||
        (*p >= '0' && *p <= '9' && !(p[1] >= '0' && p[1] <= '9'))) {
        name[nl++] = *p++;
    } else if (*p >= '0' && *p <= '9') {
        while (p < end && *p >= '0' && *p <= '9' && nl < sizeof name - 1) name[nl++] = *p++;
    } else {
        while (p < end && nl < sizeof name - 1 && (*p == '_' || (*p >= 'a' && *p <= 'z') ||
                                                    (*p >= 'A' && *p <= 'Z') || (nl && *p >= '0' && *p <= '9')))
            name[nl++] = *p++;
    }
    name[nl] = 0;
    if (nl == 0) {
        sh_error(TR("${...}: 잘못된 치환입니다", "${...}: bad substitution"));
        x->err = true;
        return;
    }
    bool is_at = strcmp(name, "@") == 0, is_star = strcmp(name, "*") == 0;

    if (length) {
        if (p != end) {
            sh_error(TR("${#...}: 잘못된 치환입니다", "${#...}: bad substitution"));
            x->err = true;
            return;
        }
        char buf[32];
        if (is_at || is_star) {
            snprintf(buf, sizeof buf, "%d", params.n);
        } else {
            char *v = param_value(name);
            if (!v && sh.opt_nounset) { x->err = !nounset_error(name); return; }
            /* length in characters, counting UTF-8 sequences once */
            size_t chars = 0;
            for (const char *s = v ? v : ""; *s; s++)
                if (((unsigned char)*s & 0xc0) != 0x80) chars++;
            snprintf(buf, sizeof buf, "%zu", chars);
            free(v);
        }
        put_result(x, buf, dq);
        return;
    }

    char *val = (is_at || is_star) ? (params.n ? join_params(0) : NULL) : param_value(name);
    bool set = (is_at || is_star) ? params.n > 0 : val != NULL;

    if (p == end) {
        if (!set && sh.opt_nounset && !is_at && !is_star) {
            x->err = !nounset_error(name);
        } else if (is_at || is_star) {
            put_at(x, dq, is_star);
        } else if (val) {
            put_result_pat(x, val, dq);
        }
        free(val);
        return;
    }

    bool colon = false;
    if (*p == ':' && p + 1 < end && strchr("-=?+", p[1])) {
        colon = true;
        p++;
    }
    char op = *p++;
    bool null = !set || (colon && val && !*val && !is_at && !is_star) ||
                (colon && (is_at || is_star) && params.n == 0);

    switch (op) {
    case '-':
    case '+': {
        bool use_word = op == '-' ? null : !null;
        if (use_word) {
            process(x, p, dq, end);
        } else if (op == '-') {
            if (is_at || is_star) put_at(x, dq, is_star);
            else if (val) put_result_pat(x, val, dq);
        }
        break;
    }
    case '=': {
        if (null) {
            if (is_at || is_star || !valid_name(name)) {
                sh_error(TR("${%s=...}: 여기에는 값을 넣을 수 없습니다", "${%s=...}: cannot assign here"), name);
                x->err = true;
                break;
            }
            bool ok = true;
            char *w = sub_expand(p, end, 0, dq, &ok);
            if (!ok) x->err = true;
            else if (!var_set(name, w, 0)) x->err = true;
            else put_result_pat(x, w, dq);
            free(w);
        } else if (val) {
            put_result_pat(x, val, dq);
        }
        break;
    }
    case '?': {
        if (null) {
            bool ok = true;
            char *w = sub_expand(p, end, 0, dq, &ok);
            if (*w) sh_error("%s: %s", name, w);
            else sh_error(TR("%s: 값이 없거나 설정되지 않았습니다", "%s: parameter null or not set"), name);
            free(w);
            x->err = true;
            if (!sh.interactive) sh_exit(1);
        } else if (is_at || is_star) {
            put_at(x, dq, is_star);
        } else if (val) {
            put_result_pat(x, val, dq);
        }
        break;
    }
    case '%':
    case '#': {
        bool longest = *p == op;
        if (longest) p++;
        if (!set && sh.opt_nounset) { x->err = !nounset_error(name); break; }
        bool ok = true;
        char *pat = sub_expand(p, end, X_PATTERN, false, &ok);
        if (!ok) { x->err = true; free(pat); break; }
        char *r = trim(val ? val : "", pat, op == '%', longest);
        put_result_pat(x, r, dq);
        free(r);
        free(pat);
        break;
    }
    case '/': {
        char mode = 0;      /* first */
        if (*p == '/') { mode = '/'; p++; }
        else if (*p == '#') { mode = '#'; p++; }
        else if (*p == '%') { mode = '%'; p++; }
        /* the pattern ends at an unquoted '/' */
        const char *q = p;
        while (q < end && *q != '/') {
            if (*q == '\\' && q + 1 < end) q++;
            else if (*q == '\'') { q++; while (q < end && *q != '\'') q++; }
            else if (*q == '"') { q++; while (q < end && *q != '"') { if (*q == '\\') q++; q++; } }
            q++;
        }
        if (q > end) q = end;
        bool ok = true;
        char *pat = sub_expand(p, q, X_PATTERN, false, &ok);
        char *rep = q < end ? sub_expand(q + 1, end, 0, false, &ok) : xstrdup("");
        if (!ok) x->err = true;
        else {
            char *r = replace(val ? val : "", pat, rep, mode ? mode : 0);
            put_result_pat(x, r, dq);
            free(r);
        }
        free(pat);
        free(rep);
        break;
    }
    case ':': {
        /* ${x:offset} and ${x:offset:length} */
        const char *colon2 = p;
        int depth = 0;
        while (colon2 < end && !(*colon2 == ':' && depth == 0)) {
            if (*colon2 == '(') depth++;
            else if (*colon2 == ')') depth--;
            colon2++;
        }
        bool ok = true;
        char *off_s = sub_expand(p, colon2, 0, false, &ok);
        char *len_s = colon2 < end ? sub_expand(colon2 + 1, end, 0, false, &ok) : NULL;
        long off = 0, len = -1;
        if (!ok || !arith_eval(off_s, &off) || (len_s && !arith_eval(len_s, &len))) {
            x->err = true;
        } else {
            const char *v = val ? val : "";
            long n = (long)strlen(v);
            if (off < 0) off = n + off < 0 ? 0 : n + off;
            if (off > n) off = n;
            if (len_s && len < 0) len = n - off + len < 0 ? 0 : n - off + len;
            if (!len_s || off + len > n) len = n - off;
            char *r = xstrndup(v + off, (size_t)len);
            put_result_pat(x, r, dq);
            free(r);
        }
        free(off_s);
        free(len_s);
        break;
    }
    default:
        sh_error(TR("${%s%c...}: 잘못된 치환입니다", "${%s%c...}: bad substitution"), name, op);
        x->err = true;
    }
    free(val);
}

/* ---- command substitution ---- */

pid_t fork_child(bool job);  /* exec.c */

char *command_subst(const char *cmd, bool *ok)
{
    int fds[2];
    if (pipe(fds) < 0) {
        sh_error("pipe: %s", errno_text(errno));
        *ok = false;
        return xstrdup("");
    }
    cmdsub_count++;
    pid_t pid = fork_child(false);
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        *ok = false;
        return xstrdup("");
    }
    if (pid == 0) {
        close(fds[0]);
        if (fds[1] != 1) {
            dup2(fds[1], 1);
            close(fds[1]);
        }
        sh_exit(exec_string(cmd, NULL));
    }
    close(fds[1]);
    struct str b = { 0 };
    char buf[4096];
    for (;;) {
        ssize_t r = read(fds[0], buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        str_putn(&b, buf, (size_t)r);
    }
    close(fds[0]);
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    sh.status = status_of(st);
    while (b.len && b.s[b.len - 1] == '\n') b.s[--b.len] = 0;
    return str_take(&b);
}

/* The text inside `...`: backslash quotes only $ ` \ (and " inside "..."). */
static char *unescape_backquote(const char *p, const char *end, bool dq)
{
    struct str b = { 0 };
    for (; p < end; p++) {
        if (*p == '\\' && p + 1 < end && (p[1] == '$' || p[1] == '`' || p[1] == '\\' || (dq && p[1] == '"')))
            p++;
        str_putc(&b, *p);
    }
    return str_take(&b);
}

/* ---- tilde ---- */

static const char *tilde(struct ctx *x, const char *p, const char *end)
{
    /* p points at '~'; the prefix runs to '/' (or ':' in assignments) */
    const char *q = p + 1;
    while (q < end && *q != '/' && !((x->flags & X_ASSIGN) && *q == ':')) {
        if (*q == '\\' || *q == '\'' || *q == '"' || *q == '$' || *q == '`') return NULL;
        q++;
    }
    char *user = xstrndup(p + 1, (size_t)(q - p - 1));
    const char *home = NULL;
    if (!*user) {
        home = var_get("HOME");
        if (!home) {
            struct passwd *pw = getpwuid(getuid());
            home = pw ? pw->pw_dir : NULL;
        }
    } else {
        struct passwd *pw = getpwnam(user);
        home = pw ? pw->pw_dir : NULL;
    }
    free(user);
    if (!home) return NULL;
    put_str(x, home, 'q');
    return q;
}

/* ---- the main pass ---- */

/* Expand raw text from p up to end (or NUL).  dq: inside double quotes. */
static const char *process(struct ctx *x, const char *p, bool dq, const char *end)
{
    if (!end) end = p + strlen(p);
    bool heredoc = x->flags & X_HEREDOC;
    bool word_start = true;
    size_t dq_mark = 0;
    bool saved_hint = at_zero_hint;
    if (dq) at_zero_hint = false;

    while (p < end && !x->err) {
        char c = *p;
        bool start = word_start;
        word_start = false;

        if (c == '\\') {
            char d = p + 1 < end ? p[1] : 0;
            if (dq || heredoc) {
                if (d && strchr(dq && !heredoc ? "$`\"\\\n" : "$`\\\n", d)) {
                    if (d != '\n') put(x, d, 'q');
                    p += 2;
                } else {
                    put(x, '\\', 'q');
                    p++;
                }
            } else {
                if (d) put(x, d, 'q');
                p += d ? 2 : 1;
            }
            continue;
        }
        if (c == '\'' && !dq && !heredoc) {
            cur(x)->quoted = true;
            p++;
            while (p < end && *p != '\'') put(x, *p++, 'q');
            if (p < end) p++;
            continue;
        }
        if (c == '"' && !heredoc) {
            if (dq) return p;   /* end of the inner quotes: caller resumes */
            size_t before_pieces = (size_t)x->npieces;
            dq_mark = cur(x)->s.len;
            at_zero_hint = false;
            p = process(x, p + 1, true, end);
            if (p < end && *p == '"') p++;
            bool was_zero = at_zero_hint && (size_t)x->npieces == before_pieces &&
                            cur(x)->s.len == dq_mark;
            at_zero_hint = false;
            if (!was_zero) cur(x)->quoted = true;
            continue;
        }
        if (c == '`') {
            const char *q = p + 1;
            while (q < end && *q != '`') {
                if (*q == '\\' && q + 1 < end) q++;
                q++;
            }
            char *cmd = unescape_backquote(p + 1, q, dq);
            bool ok = true;
            char *out = command_subst(cmd, &ok);
            put_result_pat(x, out, dq);
            free(out);
            free(cmd);
            p = q < end ? q + 1 : q;
            continue;
        }
        if (c == '$' && p + 1 < end) {
            char d = p[1];
            if (d == '{') {
                const char *close = skip_group(p + 2, '{', '}');
                expand_brace(x, p + 2, close, dq);
                p = *close ? close + 1 : close;
                continue;
            }
            if (d == '(' && p + 2 < end && p[2] == '(') {
                /* $(( arithmetic )) unless it is $( (subshell) ) */
                const char *close = skip_group(p + 2, '(', ')');
                if (*close == ')' && close[-1] == ')' && close - 1 > p + 2) {
                    const char *inner_end = close - 1;
                    bool ok = true;
                    char *e = sub_expand(p + 3, inner_end, X_HEREDOC, false, &ok);
                    long v = 0;
                    if (!ok || !arith_eval(e, &v)) {
                        x->err = true;
                    } else {
                        char buf[32];
                        snprintf(buf, sizeof buf, "%ld", v);
                        put_result(x, buf, dq);
                    }
                    free(e);
                    p = close + 1;
                    continue;
                }
            }
            if (d == '(') {
                const char *close = skip_group(p + 2, '(', ')');
                char *cmd = xstrndup(p + 2, (size_t)(close - p - 2));
                bool ok = true;
                char *out = command_subst(cmd, &ok);
                put_result_pat(x, out, dq);
                free(out);
                free(cmd);
                p = *close ? close + 1 : close;
                continue;
            }
            if (d == '_' || (d >= 'a' && d <= 'z') || (d >= 'A' && d <= 'Z')) {
                const char *q = p + 1;
                while (q < end && (*q == '_' || (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                                   (*q >= '0' && *q <= '9')))
                    q++;
                char *name = xstrndup(p + 1, (size_t)(q - p - 1));
                char *v = param_value(name);
                if (!v && sh.opt_nounset) x->err = !nounset_error(name);
                else if (v) put_result_pat(x, v, dq);
                free(v);
                free(name);
                p = q;
                continue;
            }
            if (d == '@' || d == '*') {
                if (params.n == 0 && sh.opt_nounset && false) { }
                put_at(x, dq, d == '*');
                p += 2;
                continue;
            }
            if ((d >= '0' && d <= '9') || strchr("?$!#-", d)) {
                char name[2] = { d, 0 };
                char *v = param_value(name);
                if (!v && sh.opt_nounset && d != '!') x->err = !nounset_error(name);
                else if (v) put_result_pat(x, v, dq);
                free(v);
                p += 2;
                continue;
            }
        }
        if (c == '~' && !dq && !heredoc && (x->flags & (X_TILDE | X_ASSIGN)) &&
            (start || ((x->flags & X_ASSIGN) && (p[-1] == ':' || p[-1] == '=')))) {
            const char *q = tilde(x, p, end);
            if (q) { p = q; continue; }
        }
        if (c == '=' && (x->flags & X_ASSIGN)) word_start = false;
        put(x, c, dq || heredoc ? 'q' : 'l');
        p++;
    }
    if (dq) at_zero_hint = at_zero_hint || false;
    (void)saved_hint;
    return p;
}

/* ---- field splitting and globbing ---- */

static bool is_ifs_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\n';
}

struct field {
    struct str s, f;
};

static void field_done(struct field *fl, int *n, int *cap, struct field *cur_f)
{
    (void)cap;
    fl[(*n)++] = *cur_f;
    memset(cur_f, 0, sizeof *cur_f);
}

static bool has_glob(struct field *f)
{
    for (size_t i = 0; i < f->s.len; i++)
        if (f->f.s[i] != 'q' && (f->s.s[i] == '*' || f->s.s[i] == '?' || f->s.s[i] == '[')) return true;
    return false;
}

static void emit(struct field *f, struct strv *out)
{
    if (!sh.opt_noglob && has_glob(f)) {
        struct str pat = { 0 };
        for (size_t i = 0; i < f->s.len; i++) {
            char c = f->s.s[i];
            if ((f->f.s[i] == 'q' || (f->f.s[i] != 'q' && c == '\\')) && strchr("*?[]\\", c))
                str_putc(&pat, '\\');
            str_putc(&pat, c);
        }
        glob_t g;
        int r = glob(str_cstr(&pat), 0, NULL, &g);
        str_free(&pat);
        if (r == 0) {
            for (size_t i = 0; i < g.gl_pathc; i++) strv_push(out, xstrdup(g.gl_pathv[i]));
            globfree(&g);
            str_free(&f->s);
            str_free(&f->f);
            return;
        }
        if (r != GLOB_NOMATCH) globfree(&g);
    }
    strv_push(out, str_take(&f->s));
    str_free(&f->f);
}

static void split_piece(struct piece *pc, struct strv *out)
{
    const char *ifs = var_get("IFS");
    if (!ifs) ifs = " \t\n";
    int cap = (int)pc->s.len + 2, n = 0;
    struct field *fl = xzalloc((size_t)cap * sizeof *fl);
    struct field cf = { 0 };
    bool started = false;
    size_t i = 0, len = pc->s.len;
    while (i < len) {
        char c = pc->s.s[i], fg = pc->f.s[i];
        if (fg == 'e' && *ifs && strchr(ifs, c)) {
            if (is_ifs_ws(c)) {
                if (started) { field_done(fl, &n, &cap, &cf); started = false; }
                while (i < len && pc->f.s[i] == 'e' && is_ifs_ws(pc->s.s[i]) && strchr(ifs, pc->s.s[i])) i++;
                if (i < len && pc->f.s[i] == 'e' && strchr(ifs, pc->s.s[i]) && !is_ifs_ws(pc->s.s[i])) {
                    i++;
                    while (i < len && pc->f.s[i] == 'e' && is_ifs_ws(pc->s.s[i]) && strchr(ifs, pc->s.s[i])) i++;
                }
                continue;
            }
            field_done(fl, &n, &cap, &cf);
            started = false;
            i++;
            while (i < len && pc->f.s[i] == 'e' && is_ifs_ws(pc->s.s[i]) && strchr(ifs, pc->s.s[i])) i++;
            continue;
        }
        str_putc(&cf.s, c);
        str_putc(&cf.f, fg);
        started = true;
        i++;
    }
    if (started) field_done(fl, &n, &cap, &cf);
    if (n == 0 && pc->quoted) {
        str_cstr(&cf.s);
        str_cstr(&cf.f);
        fl[n++] = cf;
        memset(&cf, 0, sizeof cf);
    }
    str_free(&cf.s);
    str_free(&cf.f);
    for (int k = 0; k < n; k++) {
        str_cstr(&fl[k].s);
        str_cstr(&fl[k].f);
        emit(&fl[k], out);
    }
    free(fl);
}

bool expand_word(const char *raw, int flags, struct strv *out)
{
    struct ctx x = { .flags = flags };
    at_zero_hint = false;
    process(&x, raw, false, NULL);
    if (x.err) {
        free_ctx(&x);
        return false;
    }
    if (flags & X_FIELDS) {
        for (int i = 0; i < x.npieces; i++) split_piece(&x.pieces[i], out);
    } else {
        struct str b = { 0 };
        for (int i = 0; i < x.npieces; i++) {
            if (i) str_putc(&b, ' ');
            struct piece *pc = &x.pieces[i];
            for (size_t k = 0; k < pc->s.len; k++) {
                char c = pc->s.s[k];
                if ((flags & X_PATTERN) && pc->f.s[k] == 'q' && strchr("*?[]\\", c)) str_putc(&b, '\\');
                str_putc(&b, c);
            }
        }
        strv_push(out, str_take(&b));
    }
    free_ctx(&x);
    return true;
}

char *expand_one(const char *raw, int flags)
{
    struct strv v = { 0 };
    if (!expand_word(raw, flags & ~X_FIELDS, &v)) {
        strv_free(&v);
        return NULL;
    }
    char *s = v.v[0];
    free(v.v);
    return s;
}

bool expand_words(char **raw, int n, struct strv *out)
{
    for (int i = 0; i < n; i++)
        if (!expand_word(raw[i], X_FIELDS | X_TILDE, out)) return false;
    return true;
}

char *expand_heredoc(const char *body, bool quoted)
{
    if (quoted) return xstrdup(body);
    return expand_one(body, X_HEREDOC);
}

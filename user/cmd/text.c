/*
 * text.c: commands that read and shape text.
 *
 * Every command here treats text as UTF-8: cut -c, rev and wc -m count
 * characters, not bytes, so Hangul is never cut in half.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <regex.h>
#include <signal.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include "cmd.h"

static char *dash[] = { (char *)"-", NULL };

/* Length of the UTF-8 character starting at p (1 for a stray byte). */
static int u8len(const unsigned char *p, size_t left)
{
    int n = *p < 0x80 ? 1 : *p >= 0xf0 ? 4 : *p >= 0xe0 ? 3 : *p >= 0xc0 ? 2 : 1;
    if ((size_t)n > left) return 1;
    for (int i = 1; i < n; i++)
        if ((p[i] & 0xc0) != 0x80) return 1;
    return n;
}

static bool write_all(int fd, const char *b, size_t n)
{
    while (n) {
        ssize_t w = write(fd, b, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        b += w;
        n -= (size_t)w;
    }
    return true;
}

/* A growable array of lines. */
struct lines {
    char **v;
    size_t *len;
    size_t n, cap;
};

static void lines_add(struct lines *l, const char *s, size_t n)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 256;
        l->v = realloc(l->v, l->cap * sizeof *l->v);
        l->len = realloc(l->len, l->cap * sizeof *l->len);
        if (!l->v || !l->len) diex(2, "%s", err_text(ENOMEM));
    }
    char *c = malloc(n + 1);
    if (!c) diex(2, "%s", err_text(ENOMEM));
    memcpy(c, s, n);
    c[n] = 0;
    l->v[l->n] = c;
    l->len[l->n++] = n;
}

/* Lines without their newline.  Returns false if a file failed. */
static bool read_all_lines(char **files, int n, struct lines *out)
{
    bool ok = true;
    for (int i = 0; i < n; i++) {
        FILE *f = open_input(files[i]);
        if (!f) {
            ok = false;
            continue;
        }
        size_t len;
        char *l;
        while ((l = read_line(f, &len))) {
            if (len && l[len - 1] == '\n') len--;
            lines_add(out, l, len);
        }
        close_input(f);
    }
    return ok;
}

/* ---- head ---- */

static int head_main(int argc, char **argv)
{
    long count = 10;
    bool bytes = false, quiet = false, verbose = false;
    struct opts o;
    opts_init(&o, argc, argv, "n:c:qv");
    o.numeric_ok = true;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'n': count = parse_long(o.val, "-n"); bytes = false; break;
        case 'c': count = parse_long(o.val, "-c"); bytes = true; break;
        case '#': count = parse_long(o.val, "-N"); break;
        case 'q': quiet = true; break;
        case 'v': verbose = true; break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    char **files = n ? argv + o.ind : dash;
    if (!n) n = 1;
    int rc = 0;
    for (int i = 0; i < n; i++) {
        FILE *f = open_input(files[i]);
        if (!f) {
            rc = 1;
            continue;
        }
        if ((n > 1 && !quiet) || verbose) printf("%s==> %s <==\n", i ? "\n" : "", strcmp(files[i], "-") ? files[i] : TR("표준 입력", "standard input"));
        if (bytes) {
            int c;
            for (long k = 0; k < count && (c = getc(f)) != EOF; k++) putchar(c);
        } else if (count < 0) {
            /* all but the last -count lines */
            struct lines l = { 0 };
            size_t len;
            char *s;
            while ((s = read_line(f, &len))) lines_add(&l, s, len);
            for (size_t k = 0; k + (size_t)(-count) < l.n; k++) fwrite(l.v[k], 1, l.len[k], stdout);
        } else {
            size_t len;
            char *s;
            for (long k = 0; k < count && (s = read_line(f, &len)); k++) fwrite(s, 1, len, stdout);
        }
        close_input(f);
    }
    return rc;
}

/* ---- tail ---- */

static int tail_follow(int fd, const char *name)
{
    /* Wake when the file changes (inotify), and look again every half
     * second anyway: a pipe or a file inotify cannot watch still works. */
    int in = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (in >= 0 && inotify_add_watch(in, name, IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF) < 0) {
        close(in);
        in = -1;
    }
    char buf[8192];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof buf);
        if (r > 0) {
            fwrite(buf, 1, (size_t)r, stdout);
            fflush(stdout);
            continue;
        }
        if (r < 0 && errno != EINTR) {
            warne("%s", name);
            return 1;
        }
        struct stat st;
        off_t pos = lseek(fd, 0, SEEK_CUR);
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size < pos) {
            warnx(TR("%s: 파일이 줄어들었습니다", "%s: file truncated"), name);
            lseek(fd, 0, SEEK_SET);
            continue;
        }
        if (!S_ISREG(st.st_mode) && r == 0) return 0;
        if (in >= 0) {
            struct pollfd p = { in, POLLIN, 0 };
            poll(&p, 1, 500);
            while (read(in, buf, sizeof buf) > 0) { /* only the wake-up matters */ }
        } else {
            poll(NULL, 0, 500);
        }
    }
}

static int tail_main(int argc, char **argv)
{
    long count = 10;
    bool bytes = false, from_start = false, follow = false, quiet = false;
    struct opts o;
    opts_init(&o, argc, argv, "n:c:fFq");
    o.numeric_ok = true;
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'n': case 'c': case '#': {
            const char *v = o.val;
            from_start = v[0] == '+';
            count = parse_long(v[0] == '+' || v[0] == '-' ? v + 1 : v, ch == 'c' ? "-c" : "-n");
            bytes = ch == 'c';
            break;
        }
        case 'f': case 'F': follow = true; break;
        case 'q': quiet = true; break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    char **files = n ? argv + o.ind : dash;
    if (!n) n = 1;
    int rc = 0;
    for (int i = 0; i < n; i++) {
        FILE *f = open_input(files[i]);
        if (!f) {
            rc = 1;
            continue;
        }
        if (n > 1 && !quiet) printf("%s==> %s <==\n", i ? "\n" : "", files[i]);
        if (bytes) {
            /* keep the last count bytes in a ring */
            size_t cap = from_start ? 1 : (size_t)count + 1;
            char *ring = malloc(cap);
            size_t pos = 0, have = 0;
            long seen = 0;
            int c;
            while ((c = getc(f)) != EOF) {
                seen++;
                if (from_start) {
                    if (seen >= count) putchar(c);
                    continue;
                }
                if (count == 0) continue;
                ring[pos] = (char)c;
                pos = (pos + 1) % (size_t)count;
                if (have < (size_t)count) have++;
            }
            if (!from_start)
                for (size_t k = 0; k < have; k++) putchar(ring[(pos + (size_t)count - have + k) % (size_t)count]);
            free(ring);
        } else if (from_start) {
            size_t len;
            char *s;
            long line = 0;
            while ((s = read_line(f, &len)))
                if (++line >= count) fwrite(s, 1, len, stdout);
        } else if (count > 0) {
            char **ring = calloc((size_t)count, sizeof *ring);
            size_t *rlen = calloc((size_t)count, sizeof *rlen);
            size_t pos = 0, have = 0;
            size_t len;
            char *s;
            while ((s = read_line(f, &len))) {
                free(ring[pos]);
                ring[pos] = malloc(len);
                memcpy(ring[pos], s, len);
                rlen[pos] = len;
                pos = (pos + 1) % (size_t)count;
                if (have < (size_t)count) have++;
            }
            for (size_t k = 0; k < have; k++) {
                size_t j = (pos + (size_t)count - have + k) % (size_t)count;
                fwrite(ring[j], 1, rlen[j], stdout);
                free(ring[j]);
            }
            free(ring);
            free(rlen);
        } else {
            size_t len;
            while (read_line(f, &len)) {}
        }
        fflush(stdout);
        if (follow && n == 1) {
            int fd = fileno(f);
            clearerr(f);
            return tail_follow(fd, files[i]);
        }
        close_input(f);
    }
    return rc;
}

/* ---- wc ---- */

struct counts {
    unsigned long long lines, words, bytes, chars, longest;
};

static void print_counts(const struct counts *c, bool l, bool w, bool b, bool m, bool L, const char *name, int width)
{
    bool first = true;
#define COL(on, v)                                                                                                      \
    if (on) {                                                                                                          \
        printf(first ? "%*llu" : " %*llu", width, (v));                                                                \
        first = false;                                                                                                 \
    }
    COL(l, c->lines);
    COL(w, c->words);
    COL(m, c->chars);
    COL(b, c->bytes);
    COL(L, c->longest);
#undef COL
    if (name) printf(" %s", name);
    putchar('\n');
}

static int wc_main(int argc, char **argv)
{
    bool l = false, w = false, b = false, m = false, L = false;
    struct opts o;
    opts_init(&o, argc, argv, "lwcmL");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'l': l = true; break;
        case 'w': w = true; break;
        case 'c': b = true; break;
        case 'm': m = true; break;
        case 'L': L = true; break;
        default: usage();
        }
    }
    if (!l && !w && !b && !m && !L) l = w = b = true;
    int n = argc - o.ind;
    char **files = n ? argv + o.ind : dash;
    bool names = n > 0;
    if (!n) n = 1;
    struct counts total = { 0 }, *all = calloc((size_t)n, sizeof *all);
    bool *ok = calloc((size_t)n, sizeof *ok);
    int rc = 0;
    for (int i = 0; i < n; i++) {
        FILE *f = open_input(files[i]);
        if (!f) {
            rc = 1;
            continue;
        }
        ok[i] = true;
        struct counts *c = &all[i];
        unsigned char buf[65536];
        size_t r;
        bool in_word = false;
        unsigned long long col = 0;
        int pending = 0;            /* continuation bytes still expected */
        while ((r = fread(buf, 1, sizeof buf, f)) > 0) {
            c->bytes += r;
            for (size_t k = 0; k < r; k++) {
                unsigned char x = buf[k];
                if (pending && (x & 0xc0) == 0x80) {
                    pending--;
                    continue;
                }
                pending = x >= 0xf0 ? 3 : x >= 0xe0 ? 2 : x >= 0xc0 ? 1 : 0;
                c->chars++;
                if (x == '\n') {
                    c->lines++;
                    if (col > c->longest) c->longest = col;
                    col = 0;
                } else if (x == '\t') {
                    col = (col + 8) & ~7ULL;
                } else {
                    col += x >= 0xe0 ? 2 : 1;
                }
                bool space = x == ' ' || (x >= '\t' && x <= '\r');
                if (space) in_word = false;
                else if (!in_word) {
                    in_word = true;
                    c->words++;
                }
            }
        }
        if (col > c->longest) c->longest = col;
        if (ferror(f)) {
            warne("%s", files[i]);
            rc = 1;
        }
        close_input(f);
        total.lines += c->lines;
        total.words += c->words;
        total.bytes += c->bytes;
        total.chars += c->chars;
        if (c->longest > total.longest) total.longest = c->longest;
    }
    int width = 1;
    int cols = l + w + b + m + L;
    if (cols > 1 || n > 1) {
        char tmp[32];
        unsigned long long big = total.bytes > total.chars ? total.bytes : total.chars;
        width = snprintf(tmp, sizeof tmp, "%llu", big);
    }
    for (int i = 0; i < n; i++)
        if (ok[i]) print_counts(&all[i], l, w, b, m, L, names ? files[i] : NULL, width);
    if (n > 1) print_counts(&total, l, w, b, m, L, TR("합계", "total"), width);
    free(all);
    free(ok);
    return rc;
}

/* ---- sort ---- */

static struct {
    bool reverse, numeric, unique, fold, blanks, human, version;
    int key_start, key_end;         /* 1-based fields, 0 = whole line */
    char sep;                       /* 0 = runs of blanks */
} so;

static const char *field_start(const char *s, int field)
{
    for (int f = 1; f < field && *s; f++) {
        if (so.sep) {
            const char *p = strchr(s, so.sep);
            if (!p) return s + strlen(s);
            s = p + 1;
        } else {
            while (*s == ' ' || *s == '\t') s++;
            while (*s && *s != ' ' && *s != '\t') s++;
        }
    }
    return s;
}

static void key_of(const char *line, const char **b, const char **e)
{
    if (!so.key_start) {
        *b = line;
        *e = line + strlen(line);
        return;
    }
    *b = field_start(line, so.key_start);
    if (!so.key_end) {
        *e = *b + strlen(*b);
        return;
    }
    const char *end = field_start(line, so.key_end);
    if (so.sep) {
        const char *p = strchr(end, so.sep);
        *e = p ? p : end + strlen(end);
    } else {
        while (*end == ' ' || *end == '\t') end++;
        while (*end && *end != ' ' && *end != '\t') end++;
        *e = end;
    }
    if (*e < *b) *e = *b;
}

static double human_value(const char *s)
{
    char *end;
    double v = strtod(s, &end);
    switch (*end) {
    case 'K': case 'k': v *= 1e3; break;
    case 'M': v *= 1e6; break;
    case 'G': v *= 1e9; break;
    case 'T': v *= 1e12; break;
    }
    return v;
}

static int compare_keys(const char *a, const char *b)
{
    const char *ab, *ae, *bb, *be;
    key_of(a, &ab, &ae);
    key_of(b, &bb, &be);
    if (so.blanks) {
        while (ab < ae && (*ab == ' ' || *ab == '\t')) ab++;
        while (bb < be && (*bb == ' ' || *bb == '\t')) bb++;
    }
    if (so.numeric || so.human) {
        char *x = strndup(ab, (size_t)(ae - ab)), *y = strndup(bb, (size_t)(be - bb));
        double u = so.human ? human_value(x) : strtod(x, NULL), v = so.human ? human_value(y) : strtod(y, NULL);
        free(x);
        free(y);
        if (u != v) return u < v ? -1 : 1;
        return 0;
    }
    size_t la = (size_t)(ae - ab), lb = (size_t)(be - bb);
    for (size_t i = 0; i < la && i < lb; i++) {
        unsigned char x = (unsigned char)ab[i], y = (unsigned char)bb[i];
        if (so.fold) {
            x = (unsigned char)tolower(x);
            y = (unsigned char)tolower(y);
        }
        if (x != y) return x < y ? -1 : 1;
    }
    return la < lb ? -1 : la > lb;
}

/* Sorting byte-wise puts Hangul in 가나다 order, since UTF-8 keeps
 * code point order and the syllables are laid out that way. */
static int cmp_lines(const void *pa, const void *pb)
{
    const char *a = *(char *const *)pa, *b = *(char *const *)pb;
    int r = compare_keys(a, b);
    if (!r && !so.unique) r = strcmp(a, b);  /* last-resort, like GNU */
    return so.reverse ? -r : r;
}

static void parse_key(const char *s)
{
    char *end;
    so.key_start = (int)strtol(s, &end, 10);
    if (so.key_start < 1) diex(2, TR("잘못된 키입니다: %s", "invalid key: %s"), s);
    while (*end == '.' || isdigit((unsigned char)*end)) end++;   /* .char is ignored */
    for (; *end && *end != ','; end++) {
        if (*end == 'n') so.numeric = true;
        else if (*end == 'r') so.reverse = true;
        else if (*end == 'f') so.fold = true;
        else if (*end == 'b') so.blanks = true;
        else if (*end == 'h') so.human = true;
    }
    if (*end == ',') {
        so.key_end = (int)strtol(end + 1, &end, 10);
        for (; *end; end++) {
            if (*end == 'n') so.numeric = true;
            else if (*end == 'r') so.reverse = true;
        }
    }
}

static int sort_main(int argc, char **argv)
{
    memset(&so, 0, sizeof so);
    const char *outfile = NULL;
    bool check = false;
    struct opts o;
    opts_init(&o, argc, argv, "rnufbhk:t:o:cV");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'r': so.reverse = true; break;
        case 'n': so.numeric = true; break;
        case 'u': so.unique = true; break;
        case 'f': so.fold = true; break;
        case 'b': so.blanks = true; break;
        case 'h': so.human = true; break;
        case 'V': so.version = true; break;
        case 'k': parse_key(o.val); break;
        case 't':
            if (strlen(o.val) != 1) diex(2, TR("구분자는 한 글자여야 합니다", "the separator must be one character"));
            so.sep = o.val[0];
            break;
        case 'o': outfile = o.val; break;
        case 'c': check = true; break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    struct lines l = { 0 };
    bool ok = read_all_lines(n ? argv + o.ind : dash, n ? n : 1, &l);
    if (check) {
        for (size_t i = 1; i < l.n; i++) {
            if (cmp_lines(&l.v[i - 1], &l.v[i]) > 0) {
                warnx(TR("%zu번째 줄부터 순서가 어긋납니다: %s", "disorder at line %zu: %s"), i + 1, l.v[i]);
                return 1;
            }
        }
        return ok ? 0 : 2;
    }
    qsort(l.v, l.n, sizeof *l.v, cmp_lines);
    FILE *out = stdout;
    if (outfile && (out = fopen(outfile, "we")) == NULL) diee(2, "%s", outfile);
    for (size_t i = 0; i < l.n; i++) {
        if (so.unique && i && compare_keys(l.v[i - 1], l.v[i]) == 0) continue;
        fputs(l.v[i], out);
        putc('\n', out);
    }
    if (out != stdout && fclose(out) == EOF) diee(2, "%s", outfile);
    return ok ? 0 : 2;
}

/* ---- uniq ---- */

static int uniq_main(int argc, char **argv)
{
    bool count = false, dups = false, singles = false, fold = false;
    long skip_fields = 0;
    struct opts o;
    opts_init(&o, argc, argv, "cduif:");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'c': count = true; break;
        case 'd': dups = true; break;
        case 'u': singles = true; break;
        case 'i': fold = true; break;
        case 'f': skip_fields = parse_long(o.val, "-f"); break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    if (n > 2) usage();
    FILE *in = open_input(n >= 1 ? argv[o.ind] : "-");
    if (!in) return 1;
    FILE *out = stdout;
    if (n == 2 && !(out = fopen(argv[o.ind + 1], "we"))) diee(1, "%s", argv[o.ind + 1]);
    char *prev = NULL;
    long times = 0;
    size_t len;
    char *s;
    so.sep = 0;
    so.key_end = 0;
    for (;;) {
        s = read_line(in, &len);
        if (s && len && s[len - 1] == '\n') s[--len] = 0;
        bool same = false;
        if (s && prev) {
            const char *a = skip_fields ? field_start(prev, (int)skip_fields + 1) : prev;
            const char *b = skip_fields ? field_start(s, (int)skip_fields + 1) : s;
            same = fold ? strcasecmp(a, b) == 0 : strcmp(a, b) == 0;
        }
        if (same) {
            times++;
            continue;
        }
        if (prev) {
            bool show = (!dups && !singles) || (dups && times > 1) || (singles && times == 1);
            if (show) {
                if (count) fprintf(out, "%7ld ", times);
                fputs(prev, out);
                putc('\n', out);
            }
            free(prev);
        }
        if (!s) break;
        prev = strdup(s);
        times = 1;
    }
    close_input(in);
    if (out != stdout) fclose(out);
    return 0;
}

/* ---- grep ---- */

struct grep_state {
    regex_t *re;
    size_t nre;
    char **fixed;
    bool fixed_mode, icase, invert, count, list, list_missing, number, no_name, with_name, quiet, only, word, line,
        silent, recursive, color;
    long max;
    int matched_any;
};

static bool word_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

/* Find the first match in s at or after offset from; on success set *so,*eo. */
static bool grep_find(struct grep_state *g, const char *s, size_t from, size_t *mso, size_t *meo)
{
    bool found = false;
    size_t best_so = 0, best_eo = 0;
    for (size_t k = 0; k < g->nre; k++) {
        size_t start = from;
        for (;;) {
            size_t ms, me;
            if (g->fixed_mode) {
                const char *pat = g->fixed[k];
                const char *hit = NULL;
                size_t pl = strlen(pat);
                for (const char *p = s + start; *p || (pl == 0 && p == s + start); p++) {
                    if (g->icase ? strncasecmp(p, pat, pl) == 0 : strncmp(p, pat, pl) == 0) {
                        hit = p;
                        break;
                    }
                    if (!*p) break;
                }
                if (!hit) break;
                ms = (size_t)(hit - s);
                me = ms + pl;
            } else {
                regmatch_t m;
                if (regexec(&g->re[k], s + start, 1, &m, start ? REG_NOTBOL : 0) != 0) break;
                ms = start + (size_t)m.rm_so;
                me = start + (size_t)m.rm_eo;
            }
            bool ok = true;
            if (g->line) ok = ms == 0 && s[me] == 0;
            if (ok && g->word)
                ok = (ms == 0 || !word_char((unsigned char)s[ms - 1])) && !word_char((unsigned char)s[me]) && me > ms;
            if (ok) {
                if (!found || ms < best_so || (ms == best_so && me > best_eo)) {
                    best_so = ms;
                    best_eo = me;
                }
                found = true;
                break;
            }
            if (!s[ms]) break;
            start = ms + 1;
        }
    }
    if (found) {
        *mso = best_so;
        *meo = best_eo;
    }
    return found;
}

static int grep_stream(struct grep_state *g, FILE *f, const char *name)
{
    long hits = 0, lineno = 0;
    size_t len;
    char *s;
    while ((s = read_line(f, &len))) {
        lineno++;
        if (len && s[len - 1] == '\n') s[--len] = 0;
        if (memchr(s, 0, len)) {
            /* binary: report once, like GNU grep */
            size_t a, b;
            if (grep_find(g, s, 0, &a, &b) != g->invert) {
                if (!g->quiet && !g->count && !g->list)
                    printf(TR("%s: 바이너리 파일이 일치합니다\n", "Binary file %s matches\n"), name);
                hits++;
                break;
            }
            continue;
        }
        size_t ms, me;
        bool m = grep_find(g, s, 0, &ms, &me);
        if (m == g->invert) continue;
        hits++;
        g->matched_any = 1;
        if (g->quiet) return 1;
        if (g->list) break;
        if (!g->count) {
            const char *prefix_fmt = g->color ? "\033[35m%s\033[36m:\033[0m" : "%s:";
            if (g->only && !g->invert) {
                size_t from = 0;
                while (grep_find(g, s, from, &ms, &me)) {
                    if (me == ms) {
                        if (!s[ms]) break;
                        from = ms + 1;
                        continue;
                    }
                    if (g->with_name) printf(prefix_fmt, name);
                    if (g->number) printf(g->color ? "\033[32m%ld\033[36m:\033[0m" : "%ld:", lineno);
                    if (g->color) printf("\033[1;31m%.*s\033[0m\n", (int)(me - ms), s + ms);
                    else printf("%.*s\n", (int)(me - ms), s + ms);
                    from = me;
                }
            } else {
                if (g->with_name) printf(prefix_fmt, name);
                if (g->number) printf(g->color ? "\033[32m%ld\033[36m:\033[0m" : "%ld:", lineno);
                if (g->color && !g->invert) {
                    size_t from = 0;
                    while (grep_find(g, s, from, &ms, &me) && me > ms) {
                        printf("%.*s\033[1;31m%.*s\033[0m", (int)(ms - from), s + from, (int)(me - ms), s + ms);
                        from = me;
                    }
                    puts(s + from);
                } else {
                    puts(s);
                }
            }
        }
        if (g->max >= 0 && hits >= g->max) break;
    }
    if (g->count) {
        if (g->with_name) printf("%s:", name);
        printf("%ld\n", hits);
    }
    if (g->list && hits) puts(name);
    if (g->list_missing && !hits) puts(name);
    return hits > 0;
}

static int grep_path(struct grep_state *g, const char *path, bool top)
{
    struct stat st;
    if (g->recursive && strcmp(path, "-") != 0 && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) {
            if (!g->silent) warne("%s", path);
            return 2;
        }
        int r = 0;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            size_t n = strlen(path) + strlen(de->d_name) + 2;
            char *p = malloc(n);
            snprintf(p, n, "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", de->d_name);
            struct stat ls;
            if (lstat(p, &ls) == 0 && !S_ISLNK(ls.st_mode)) {
                int x = grep_path(g, p, false);
                if (x == 2) r = 2;
            }
            free(p);
            if (g->quiet && g->matched_any) break;
        }
        closedir(d);
        return r;
    }
    if (!top && stat(path, &st) == 0 && !S_ISREG(st.st_mode)) return 0;
    FILE *f = strcmp(path, "-") == 0 ? stdin : fopen(path, "re");
    if (!f) {
        if (!g->silent) warne("%s", path);
        return 2;
    }
    if (!top || strcmp(path, "-") != 0) {
        struct stat fs;
        if (fstat(fileno(f), &fs) == 0 && S_ISDIR(fs.st_mode)) {
            if (!g->silent) warnx(TR("%s: 디렉터리입니다 (하위까지 찾으려면 -r)", "%s: Is a directory"), path);
            fclose(f);
            return 0;
        }
    }
    grep_stream(g, f, strcmp(path, "-") == 0 ? TR("(표준 입력)", "(standard input)") : path);
    if (f != stdin) fclose(f);
    return 0;
}

static int grep_main(int argc, char **argv)
{
    struct grep_state g;
    memset(&g, 0, sizeof g);
    g.max = -1;
    bool extended = false;
    char **pats = NULL;
    size_t npats = 0;
    const char *color = NULL;
    /* long options grep is often given */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--") == 0) break;
        if (strncmp(argv[i], "--color", 7) == 0) {
            color = argv[i][7] == '=' ? argv[i] + 8 : "auto";
            memmove(argv + i, argv + i + 1, (size_t)(argc - i) * sizeof *argv);
            argc--;
            i--;
        }
    }
    struct opts o;
    opts_init(&o, argc, argv, "EFGivcLlnhHqsoxwre:m:");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'E': extended = true; break;
        case 'F': g.fixed_mode = true; break;
        case 'G': extended = false; break;
        case 'i': g.icase = true; break;
        case 'v': g.invert = true; break;
        case 'c': g.count = true; break;
        case 'l': g.list = true; break;
        case 'L': g.list_missing = true; break;
        case 'n': g.number = true; break;
        case 'h': g.no_name = true; break;
        case 'H': g.with_name = true; break;
        case 'q': g.quiet = true; break;
        case 's': g.silent = true; break;
        case 'o': g.only = true; break;
        case 'x': g.line = true; break;
        case 'w': g.word = true; break;
        case 'r': g.recursive = true; break;
        case 'm': g.max = parse_long(o.val, "-m"); break;
        case 'e':
            pats = realloc(pats, (npats + 1) * sizeof *pats);
            pats[npats++] = (char *)o.val;
            break;
        default: return 2;
        }
    }
    if (!npats) {
        if (o.ind >= argc) {
            fprintf(stderr, TR("사용법: grep [옵션] 패턴 [파일...]\n", "usage: grep [OPTION] PATTERN [FILE...]\n"));
            return 2;
        }
        pats = malloc(sizeof *pats);
        pats[npats++] = argv[o.ind++];
    }
    /* a pattern with newlines is several patterns */
    char **all = NULL;
    size_t nall = 0;
    for (size_t i = 0; i < npats; i++) {
        char *copy = strdup(pats[i]), *save = NULL;
        if (!*copy) {
            all = realloc(all, (nall + 1) * sizeof *all);
            all[nall++] = copy;
            continue;
        }
        for (char *t = strtok_r(copy, "\n", &save); t; t = strtok_r(NULL, "\n", &save)) {
            all = realloc(all, (nall + 1) * sizeof *all);
            all[nall++] = t;
        }
    }
    g.nre = nall;
    if (g.fixed_mode) {
        g.fixed = all;
    } else {
        g.re = calloc(nall, sizeof *g.re);
        int flags = (extended ? REG_EXTENDED : 0) | (g.icase ? REG_ICASE : 0);
        for (size_t i = 0; i < nall; i++) {
            int r = regcomp(&g.re[i], all[i], flags);
            if (r) {
                char msg[256];
                regerror(r, &g.re[i], msg, sizeof msg);
                warnx(TR("패턴이 잘못되었습니다 (%s): %s", "bad pattern (%s): %s"), all[i], msg);
                return 2;
            }
        }
    }
    int nfiles = argc - o.ind;
    if (!g.no_name && (nfiles > 1 || g.recursive)) g.with_name = true;
    if (g.no_name) g.with_name = false;
    if (color && (strcmp(color, "always") == 0 || (strcmp(color, "auto") == 0 && isatty(1)))) g.color = true;
    int rc = 0;
    if (!nfiles) {
        rc = grep_path(&g, g.recursive ? "." : "-", true);
    } else {
        for (int i = o.ind; i < argc; i++) {
            if (grep_path(&g, argv[i], true) == 2) rc = 2;
            if (g.quiet && g.matched_any) break;
        }
    }
    if (g.quiet && g.matched_any) return 0;
    if (rc == 2 && !(g.silent && g.matched_any)) return 2;
    return g.matched_any ? 0 : 1;
}

/* ---- tr ---- */

/* Expand a tr set into up to 256 bytes; returns its length. */
static int tr_expand(const char *s, unsigned char *out, bool *is_class_upper, bool *is_class_lower)
{
    int n = 0;
    *is_class_upper = *is_class_lower = false;
    while (*s) {
        if (s[0] == '[' && s[1] == ':') {
            const char *end = strstr(s + 2, ":]");
            if (end) {
                size_t l = (size_t)(end - s - 2);
                int (*fn)(int) = NULL;
                if (l == 5 && !strncmp(s + 2, "upper", 5)) { fn = isupper; *is_class_upper = true; }
                else if (l == 5 && !strncmp(s + 2, "lower", 5)) { fn = islower; *is_class_lower = true; }
                else if (l == 5 && !strncmp(s + 2, "digit", 5)) fn = isdigit;
                else if (l == 5 && !strncmp(s + 2, "alpha", 5)) fn = isalpha;
                else if (l == 5 && !strncmp(s + 2, "alnum", 5)) fn = isalnum;
                else if (l == 5 && !strncmp(s + 2, "space", 5)) fn = isspace;
                else if (l == 5 && !strncmp(s + 2, "blank", 5)) fn = isblank;
                else if (l == 5 && !strncmp(s + 2, "punct", 5)) fn = ispunct;
                else if (l == 5 && !strncmp(s + 2, "cntrl", 5)) fn = iscntrl;
                else if (l == 6 && !strncmp(s + 2, "xdigit", 6)) fn = isxdigit;
                else if (l == 5 && !strncmp(s + 2, "print", 5)) fn = isprint;
                else if (l == 5 && !strncmp(s + 2, "graph", 5)) fn = isgraph;
                else diex(1, TR("알 수 없는 문자 종류입니다: %.*s", "invalid character class: %.*s"), (int)l, s + 2);
                for (int c = 0; c < 256 && n < 256; c++)
                    if (c < 128 && fn(c)) out[n++] = (unsigned char)c;
                s = end + 2;
                continue;
            }
        }
        unsigned c;
        if (*s == '\\' && s[1]) {
            s++;
            switch (*s) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'a': c = '\a'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'v': c = '\v'; break;
            case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
                c = 0;
                for (int k = 0; k < 3 && *s >= '0' && *s <= '7'; k++) c = c * 8 + (unsigned)(*s++ - '0');
                s--;
                break;
            }
            default: c = (unsigned char)*s;
            }
            s++;
        } else {
            c = (unsigned char)*s++;
        }
        if (s[0] == '-' && s[1]) {
            unsigned hi;
            s++;
            if (*s == '\\' && s[1]) {
                s++;
                hi = *s == 'n' ? '\n' : *s == 't' ? '\t' : (unsigned char)*s;
            } else {
                hi = (unsigned char)*s;
            }
            s++;
            if (hi < c) diex(1, TR("범위가 거꾸로입니다: %c-%c", "range is backwards: %c-%c"), c, hi);
            for (unsigned k = c; k <= hi && n < 256; k++) out[n++] = (unsigned char)k;
        } else if (n < 256) {
            out[n++] = (unsigned char)c;
        }
    }
    return n;
}

static int tr_main(int argc, char **argv)
{
    bool del = false, squeeze = false, complement = false;
    struct opts o;
    opts_init(&o, argc, argv, "dscC");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'd': del = true; break;
        case 's': squeeze = true; break;
        case 'c': case 'C': complement = true; break;
        default: usage();
        }
    }
    int n = argc - o.ind;
    if (n < 1 || n > 2 || (del && !squeeze && n != 1) || (!del && !squeeze && n != 2)) usage();
    unsigned char s1[256], s2[256];
    bool u1, l1, u2, l2;
    int n1 = tr_expand(argv[o.ind], s1, &u1, &l1);
    int n2 = n == 2 ? tr_expand(argv[o.ind + 1], s2, &u2, &l2) : 0;
    bool in1[256] = { false };
    for (int i = 0; i < n1; i++) in1[s1[i]] = true;
    if (complement) {
        for (int c = 0; c < 256; c++) in1[c] = !in1[c];
        n1 = 0;
        for (int c = 0; c < 256; c++)
            if (in1[c]) s1[n1++] = (unsigned char)c;
    }
    int map[256];
    for (int c = 0; c < 256; c++) map[c] = c;
    bool translating = !del && n2 > 0;
    if (translating) {
        for (int i = 0; i < n1; i++) map[s1[i]] = s2[i < n2 ? i : n2 - 1];
    }
    bool sq[256] = { false };
    if (squeeze) {
        if (del || translating) {
            for (int i = 0; i < n2; i++) sq[s2[i]] = true;
        } else {
            for (int c = 0; c < 256; c++) sq[c] = in1[c];
        }
    }
    unsigned char buf[65536], obuf[65536];
    ssize_t r;
    int last = -1;
    while ((r = read(0, buf, sizeof buf)) > 0) {
        size_t k = 0;
        for (ssize_t i = 0; i < r; i++) {
            int c = buf[i];
            if (del && in1[c]) continue;
            c = map[c];
            if (squeeze && sq[c] && c == last) continue;
            last = c;
            obuf[k++] = (unsigned char)c;
        }
        if (!write_all(1, (char *)obuf, k)) {
            if (errno != EPIPE) warne(TR("쓰기 오류", "write error"));
            return 1;
        }
    }
    if (r < 0) diee(1, TR("읽기 오류", "read error"));
    return 0;
}

/* ---- cut ---- */

struct range {
    long lo, hi;    /* 1-based, hi = LONG_MAX for "n-" */
};

static struct range *parse_list(const char *s, size_t *nr)
{
    struct range *v = NULL;
    *nr = 0;
    char *copy = strdup(s), *save = NULL;
    for (char *t = strtok_r(copy, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
        struct range r;
        char *dash_at = strchr(t, '-');
        if (!dash_at) {
            r.lo = r.hi = atol(t);
        } else {
            r.lo = dash_at == t ? 1 : atol(t);
            r.hi = dash_at[1] ? atol(dash_at + 1) : 0x7fffffffL;
        }
        if (r.lo < 1 || r.hi < r.lo) diex(1, TR("잘못된 범위입니다: %s", "invalid range: %s"), t);
        v = realloc(v, (*nr + 1) * sizeof *v);
        v[(*nr)++] = r;
    }
    free(copy);
    if (!*nr) diex(1, TR("범위가 비었습니다", "empty list"));
    return v;
}

static bool in_list(const struct range *v, size_t n, long k)
{
    for (size_t i = 0; i < n; i++)
        if (k >= v[i].lo && k <= v[i].hi) return true;
    return false;
}

static int cut_main(int argc, char **argv)
{
    char mode = 0, delim = '\t';
    const char *list = NULL, *outdelim = NULL;
    bool only_delimited = false;
    struct opts o;
    opts_init(&o, argc, argv, "b:c:f:d:s");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'b': case 'c': case 'f': mode = (char)ch; list = o.val; break;
        case 'd':
            if (strlen(o.val) > 1) diex(1, TR("구분자는 한 글자여야 합니다", "the delimiter must be one character"));
            delim = o.val[0];
            break;
        case 's': only_delimited = true; break;
        default: usage();
        }
    }
    if (!mode) diex(1, TR("-b, -c, -f 중 하나가 필요합니다", "you must give one of -b, -c or -f"));
    size_t nr;
    struct range *rv = parse_list(list, &nr);
    char od[2] = { delim, 0 };
    if (!outdelim) outdelim = od;
    int n = argc - o.ind;
    char **files = n ? argv + o.ind : dash;
    if (!n) n = 1;
    int rc = 0;
    for (int i = 0; i < n; i++) {
        FILE *f = open_input(files[i]);
        if (!f) {
            rc = 1;
            continue;
        }
        size_t len;
        char *s;
        while ((s = read_line(f, &len))) {
            if (len && s[len - 1] == '\n') s[--len] = 0;
            if (mode == 'f') {
                if (!strchr(s, delim)) {
                    if (!only_delimited) puts(s);
                    continue;
                }
                long k = 1;
                bool first = true;
                char *p = s;
                for (;;) {
                    char *e = strchr(p, delim);
                    if (in_list(rv, nr, k)) {
                        if (!first) fputs(outdelim, stdout);
                        fwrite(p, 1, e ? (size_t)(e - p) : strlen(p), stdout);
                        first = false;
                    }
                    if (!e) break;
                    p = e + 1;
                    k++;
                }
                putchar('\n');
            } else {
                /* -c counts UTF-8 characters, -b bytes */
                long k = 1;
                for (size_t off = 0; off < len;) {
                    int cl = mode == 'c' ? u8len((unsigned char *)s + off, len - off) : 1;
                    if (in_list(rv, nr, k)) fwrite(s + off, 1, (size_t)cl, stdout);
                    off += (size_t)cl;
                    k++;
                }
                putchar('\n');
            }
        }
        close_input(f);
    }
    free(rv);
    return rc;
}

/* ---- tee ---- */

static int tee_main(int argc, char **argv)
{
    bool append = false;
    struct opts o;
    opts_init(&o, argc, argv, "ai");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        if (ch == 'a') append = true;
        else if (ch == 'i') signal(SIGINT, SIG_IGN);
        else usage();
    }
    int n = argc - o.ind;
    int *fds = calloc((size_t)n + 1, sizeof *fds);
    int rc = 0, nf = 0;
    fds[nf++] = 1;
    for (int i = 0; i < n; i++) {
        int fd = open(argv[o.ind + i], O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_TRUNC), 0666);
        if (fd < 0) {
            warne("%s", argv[o.ind + i]);
            rc = 1;
            continue;
        }
        fds[nf++] = fd;
    }
    char buf[65536];
    ssize_t r;
    while ((r = read(0, buf, sizeof buf)) > 0) {
        for (int i = 0; i < nf; i++) {
            if (fds[i] < 0) continue;
            if (!write_all(fds[i], buf, (size_t)r)) {
                if (i || errno != EPIPE) warne("%s", i ? argv[o.ind + i - 1] : TR("표준 출력", "standard output"));
                fds[i] = -1;
                rc = 1;
            }
        }
    }
    for (int i = 1; i < nf; i++)
        if (fds[i] >= 0 && close(fds[i]) < 0) rc = 1;
    return rc;
}

/* ---- seq ---- */

static int decimals(const char *s)
{
    const char *d = strchr(s, '.');
    if (!d) return 0;
    int n = 0;
    for (d++; isdigit((unsigned char)*d); d++) n++;
    return n;
}

static double parse_num(const char *s)
{
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end) diex(1, TR("올바른 숫자가 아닙니다: %s", "invalid number: %s"), s);
    return v;
}

static int seq_main(int argc, char **argv)
{
    const char *sep = "\n", *fmt = NULL;
    bool equal = false;
    int i = 1;
    /* negative numbers are operands, not options */
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || isdigit((unsigned char)a[1]) || a[1] == '.') break;
        if (strcmp(a, "--") == 0) { i++; break; }
        if (strcmp(a, "-w") == 0) equal = true;
        else if (strncmp(a, "-s", 2) == 0) sep = a[2] ? a + 2 : (++i < argc ? argv[i] : (usage(), ""));
        else if (strncmp(a, "-f", 2) == 0) fmt = a[2] ? a + 2 : (++i < argc ? argv[i] : (usage(), ""));
        else usage();
    }
    int n = argc - i;
    if (n < 1 || n > 3) usage();
    double first = 1, step = 1, last;
    int prec = 0;
    if (n == 1) last = parse_num(argv[i]);
    else if (n == 2) {
        first = parse_num(argv[i]);
        last = parse_num(argv[i + 1]);
        prec = decimals(argv[i]);
    } else {
        first = parse_num(argv[i]);
        step = parse_num(argv[i + 1]);
        last = parse_num(argv[i + 2]);
        prec = decimals(argv[i]);
        if (decimals(argv[i + 1]) > prec) prec = decimals(argv[i + 1]);
    }
    if (n >= 1 && decimals(argv[argc - 1]) > prec && n == 1) prec = decimals(argv[argc - 1]);
    if (step == 0) diex(1, TR("증가값이 0이면 안 됩니다", "the increment must not be zero"));
    int width = 0;
    if (equal) {
        char a[64], b[64];
        width = snprintf(a, sizeof a, "%.*f", prec, first);
        int wb = snprintf(b, sizeof b, "%.*f", prec, last);
        if (wb > width) width = wb;
    }
    bool any = false;
    for (long k = 0;; k++) {
        double v = first + (double)k * step;
        if (step > 0 ? v > last + 1e-9 * fabs(step) : v < last - 1e-9 * fabs(step)) break;
        if (any) fputs(sep, stdout);
        if (fmt) printf(fmt, v);
        else if (equal) printf("%0*.*f", width, prec, v);
        else printf("%.*f", prec, v);
        any = true;
        if (ferror(stdout)) return 1;
    }
    if (any) putchar('\n');
    return 0;
}

/* ---- yes ---- */

static int yes_main(int argc, char **argv)
{
    /* build a big buffer once, then write it until the reader goes away */
    char line[4096];
    size_t len = 0;
    if (argc < 2) {
        line[len++] = 'y';
    } else {
        for (int i = 1; i < argc; i++) {
            size_t l = strlen(argv[i]);
            if (len + l + 2 > sizeof line) break;
            if (i > 1) line[len++] = ' ';
            memcpy(line + len, argv[i], l);
            len += l;
        }
    }
    line[len++] = '\n';
    char buf[8192];
    size_t n = 0;
    while (n + len <= sizeof buf) {
        memcpy(buf + n, line, len);
        n += len;
    }
    signal(SIGPIPE, SIG_DFL);
    for (;;)
        if (!write_all(1, buf, n)) return errno == EPIPE ? 0 : 1;
}

/* ---- rev ---- */

static int rev_main(int argc, char **argv)
{
    int n = argc - 1;
    char **files = n ? argv + 1 : dash;
    if (!n) n = 1;
    int rc = 0;
    for (int i = 0; i < n; i++) {
        FILE *f = open_input(files[i]);
        if (!f) {
            rc = 1;
            continue;
        }
        size_t len;
        char *s;
        char *out = NULL;
        size_t cap = 0;
        while ((s = read_line(f, &len))) {
            bool nl = len && s[len - 1] == '\n';
            if (nl) len--;
            if (len + 1 > cap) {
                cap = len + 64;
                out = realloc(out, cap);
            }
            /* copy whole UTF-8 characters back to front */
            size_t w = len;
            for (size_t off = 0; off < len;) {
                int cl = u8len((unsigned char *)s + off, len - off);
                w -= (size_t)cl;
                memcpy(out + w, s + off, (size_t)cl);
                off += (size_t)cl;
            }
            fwrite(out, 1, len, stdout);
            if (nl) putchar('\n');
        }
        free(out);
        close_input(f);
    }
    return rc;
}

/* ---- more ---- */

static int tty_key(int fd)
{
    unsigned char c;
    ssize_t r;
    do r = read(fd, &c, 1);
    while (r < 0 && errno == EINTR);
    return r == 1 ? c : -1;
}

static int more_file(FILE *f, int tty, int rows, int cols, long total)
{
    int shown = 0;
    long done = 0;
    size_t len;
    char *s;
    int page = rows - 1;
    while ((s = read_line(f, &len))) {
        done += (long)len;
        /* a long line takes several screen rows */
        int w = text_width(s);
        int used = w > cols ? (w + cols - 1) / cols : 1;
        if (shown + used > page) {
            fflush(stdout);
            if (total > 0) printf(TR("\033[7m--더 보기-- (%ld%%)\033[0m", "\033[7m--More-- (%ld%%)\033[0m"), done * 100 / total);
            else printf(TR("\033[7m--더 보기--\033[0m", "\033[7m--More--\033[0m"));
            fflush(stdout);
            int k = tty_key(tty);
            printf("\r\033[K");
            if (k == 'q' || k == 'Q' || k < 0) return 1;
            if (k == '\r' || k == '\n' || k == 'j') shown = page - used;
            else if (k == 'd') shown = page / 2;
            else shown = 0;
        }
        fwrite(s, 1, len, stdout);
        shown += used;
    }
    return 0;
}

static int more_main(int argc, char **argv)
{
    int n = argc - 1;
    char **files = n ? argv + 1 : dash;
    if (!n) n = 1;
    if (!isatty(1)) {
        /* not a terminal: behave like cat */
        int rc = 0;
        for (int i = 0; i < n; i++) {
            FILE *f = open_input(files[i]);
            if (!f) { rc = 1; continue; }
            int c;
            while ((c = getc(f)) != EOF) putchar(c);
            close_input(f);
        }
        return rc;
    }
    int tty = open("/dev/tty", O_RDONLY | O_CLOEXEC);
    if (tty < 0) diee(1, "/dev/tty");
    struct winsize ws;
    int rows = 24, cols = 80;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_row) {
        rows = ws.ws_row;
        cols = ws.ws_col;
    }
    struct termios old, raw;
    bool have = tcgetattr(tty, &old) == 0;
    if (have) {
        raw = old;
        raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        tcsetattr(tty, TCSAFLUSH, &raw);
    }
    int rc = 0;
    for (int i = 0; i < n; i++) {
        FILE *f = open_input(files[i]);
        if (!f) { rc = 1; continue; }
        if (n > 1) printf("::::::::::::::\n%s\n::::::::::::::\n", files[i]);
        struct stat st;
        long total = fstat(fileno(f), &st) == 0 && S_ISREG(st.st_mode) ? (long)st.st_size : 0;
        int q = more_file(f, tty, rows, cols, total);
        close_input(f);
        if (q) break;
    }
    fflush(stdout);
    if (have) tcsetattr(tty, TCSAFLUSH, &old);
    close(tty);
    return rc;
}

/* ---- cksum: POSIX CRC (polynomial 0x04C11DB7) and the byte count ---- */

static uint32_t crc_table[256];

static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i << 24;
        for (int k = 0; k < 8; k++) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
        crc_table[i] = c;
    }
}

static int cksum_main(int argc, char **argv)
{
    struct opts o;
    opts_init(&o, argc, argv, "");
    while (next_opt(&o) != -1) usage();
    crc_init();
    int n = argc - o.ind;
    char **files = n ? argv + o.ind : dash;
    if (!n) n = 1;
    int rc = 0;
    static unsigned char buf[1 << 16];
    for (int i = 0; i < n; i++) {
        FILE *f = open_input(files[i]);
        if (!f) {
            rc = 1;
            continue;
        }
        uint32_t crc = 0;
        unsigned long long len = 0;
        size_t r;
        while ((r = fread(buf, 1, sizeof buf, f)) > 0) {
            for (size_t k = 0; k < r; k++) crc = (crc << 8) ^ crc_table[(crc >> 24) ^ buf[k]];
            len += r;
        }
        bool bad = ferror(f);
        if (bad) {
            warne("%s", files[i]);
            rc = 1;
        }
        if (f != stdin) fclose(f);
        if (bad) continue;
        for (unsigned long long l = len; l; l >>= 8) crc = (crc << 8) ^ crc_table[(crc >> 24) ^ (l & 0xFF)];
        crc = ~crc;
        if (argc - o.ind) printf("%u %llu %s\n", crc, len, files[i]);
        else printf("%u %llu\n", crc, len);
    }
    return rc;
}

/* ---- od ---- */

#define OD_MAX_TYPES 8
struct od_type {
    char fmt;                       /* x o d u c */
    int size;                       /* bytes per field */
    int width;                      /* characters per field, without the space */
};
static struct od_type od_types[OD_MAX_TYPES];
static int od_ntypes;
static char od_abase = 'o';
static FILE *od_in;
static char **od_files;
static int od_nfiles, od_next;
static int od_rc;

static bool od_add_type(const char *t)
{
    while (*t) {
        if (od_ntypes == OD_MAX_TYPES) return false;
        struct od_type ty = { .fmt = *t++ };
        if (ty.fmt == 'c' || ty.fmt == 'a') {
            ty.size = 1;
            ty.width = 3;
            ty.fmt = 'c';
        } else if (strchr("xodu", ty.fmt)) {
            ty.size = ty.fmt == 'o' || ty.fmt == 'x' ? 2 : 4;
            if (*t == 'C') { ty.size = 1; t++; }
            else if (*t == 'S') { ty.size = 2; t++; }
            else if (*t == 'I') { ty.size = 4; t++; }
            else if (*t == 'L') { ty.size = 8; t++; }
            else if (isdigit((unsigned char)*t)) ty.size = (int)strtol(t, (char **)&t, 10);
            if (ty.size != 1 && ty.size != 2 && ty.size != 4 && ty.size != 8) return false;
            static const int xw[9] = { 0, 2, 4, 0, 8, 0, 0, 0, 16 }, ow[9] = { 0, 3, 6, 0, 11, 0, 0, 0, 22 };
            static const int dw[9] = { 0, 4, 6, 0, 11, 0, 0, 0, 20 }, uw[9] = { 0, 3, 5, 0, 10, 0, 0, 0, 20 };
            ty.width = ty.fmt == 'x' ? xw[ty.size] : ty.fmt == 'o' ? ow[ty.size] : ty.fmt == 'd' ? dw[ty.size] : uw[ty.size];
        } else {
            return false;
        }
        od_types[od_ntypes++] = ty;
    }
    return true;
}

/* -N and -j: 100, 0x40, 1k, 2M, 3b (512-byte blocks) */
static unsigned long long od_size(const char *s, const char *what)
{
    char *end;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 0);
    if (end == s || errno) diex(2, "%s: 숫자가 아닙니다: %s", what, s);
    if (*end == 'b') v *= 512, end++;
    else if (*end == 'k' || *end == 'K') v <<= 10, end++;
    else if (*end == 'm' || *end == 'M') v <<= 20, end++;
    else if (*end == 'g' || *end == 'G') v <<= 30, end++;
    if (*end) diex(2, "%s: 숫자가 아닙니다: %s", what, s);
    return v;
}

static int od_getc(void)
{
    for (;;) {
        if (!od_in) {
            if (od_next >= od_nfiles) return EOF;
            od_in = open_input(od_files[od_next++]);
            if (!od_in) {
                od_rc = 1;
                continue;
            }
        }
        int c = getc(od_in);
        if (c != EOF) return c;
        if (ferror(od_in)) {
            warne("%s", od_files[od_next - 1]);
            od_rc = 1;
        }
        if (od_in != stdin) fclose(od_in);
        od_in = NULL;
    }
}

static void od_address(unsigned long long a)
{
    switch (od_abase) {
    case 'd': printf("%07llu", a); break;
    case 'x': printf("%06llx", a); break;
    case 'o': printf("%07llo", a); break;
    default: break;
    }
}

static void od_line(const unsigned char *b, int n, unsigned long long addr)
{
    static const char *const esc[256] = { ['\0'] = "\\0", ['\a'] = "\\a", ['\b'] = "\\b", ['\f'] = "\\f",
                                          ['\n'] = "\\n", ['\r'] = "\\r", ['\t'] = "\\t", ['\v'] = "\\v" };
    int aw = od_abase == 'n' ? 0 : od_abase == 'x' ? 6 : 7;
    for (int t = 0; t < od_ntypes; t++) {
        const struct od_type *ty = &od_types[t];
        int fw = ty->width + 1;     /* wide enough that every type's columns line up */
        for (int u = 0; u < od_ntypes; u++) {
            int w = ((od_types[u].width + 1) * ty->size + od_types[u].size - 1) / od_types[u].size;
            if (w > fw) fw = w;
        }
        if (t == 0) od_address(addr);
        else printf("%*s", aw, "");
        for (int i = 0; i < n; i += ty->size) {
            unsigned long long v = 0;
            for (int k = ty->size - 1; k >= 0; k--) v = v << 8 | (i + k < n ? b[i + k] : 0);
            printf("%*s", fw - ty->width, "");
            switch (ty->fmt) {
            case 'x': printf("%0*llx", ty->width, v); break;
            case 'o': printf("%0*llo", ty->width, v); break;
            case 'u': printf("%*llu", ty->width, v); break;
            case 'd': {
                int bits = ty->size * 8;
                long long sv = bits == 64 ? (long long)v : (long long)(v << (64 - bits)) >> (64 - bits);
                printf("%*lld", ty->width, sv);
                break;
            }
            case 'c':
                if (esc[b[i]]) printf("%3s", esc[b[i]]);
                else if (b[i] >= 0x20 && b[i] < 0x7F) printf("%3c", b[i]);
                else printf("%03o", b[i]);
                break;
            }
        }
        putchar('\n');
    }
}

static int od_main(int argc, char **argv)
{
    struct opts o;
    bool verbose = false;
    unsigned long long skip = 0, limit = ~0ull;
    int width = 16;
    od_ntypes = 0;
    od_abase = 'o';
    opts_init(&o, argc, argv, "A:t:N:j:w::vbcdxoC");
    int ch;
    while ((ch = next_opt(&o)) != -1) {
        switch (ch) {
        case 'A':
            if (!o.val[0] || o.val[1] || !strchr("doxn", o.val[0])) diex(2, "-A: d, o, x, n 중 하나입니다");
            od_abase = o.val[0];
            break;
        case 't':
            if (!od_add_type(o.val)) diex(2, "-t: 모르는 형식입니다: %s", o.val);
            break;
        case 'N': limit = od_size(o.val, "-N"); break;
        case 'j': skip = od_size(o.val, "-j"); break;
        case 'w': width = o.val ? (int)parse_long(o.val, "-w") : 32; break;
        case 'v': verbose = true; break;
        case 'b': od_add_type("o1"); break;
        case 'c': od_add_type("c"); break;
        case 'd': od_add_type("u2"); break;
        case 'x': od_add_type("x2"); break;
        case 'o': od_add_type("o2"); break;
        case 'C':                   /* hexdump -C, the bytes and their text side by side */
            od_add_type("x1");
            od_abase = 'X';
            break;
        default: usage();
        }
    }
    if (!od_ntypes) od_add_type("o2");
    if (width < 1 || width > 256) diex(2, "-w: 1에서 256 사이여야 합니다");
    for (int t = 0; t < od_ntypes; t++)
        if (width % od_types[t].size) diex(2, "-w %d는 %d바이트 칸으로 나누어떨어지지 않습니다", width, od_types[t].size);
    static char *dash[] = { "-" };
    od_nfiles = argc - o.ind;
    od_files = od_nfiles ? argv + o.ind : dash;
    if (!od_nfiles) od_nfiles = 1;
    od_next = 0;
    od_in = NULL;
    od_rc = 0;

    unsigned long long addr = 0;
    for (; addr < skip; addr++)
        if (od_getc() == EOF) {
            warnx("파일 끝을 넘어 건너뛸 수 없습니다");
            return 1;
        }
    unsigned char line[256], prev[256];
    bool have_prev = false, starred = false;
    bool canon = od_abase == 'X';
    for (;;) {
        int n = 0;
        while (n < width && addr - skip + (unsigned long long)n < limit) {
            int c = od_getc();
            if (c == EOF) break;
            line[n++] = (unsigned char)c;
        }
        if (!n) break;
        if (!verbose && have_prev && n == width && !memcmp(line, prev, (size_t)n)) {
            if (!starred) puts("*");
            starred = true;
        } else if (canon) {
            printf("%08llx ", addr);
            for (int i = 0; i < width; i++) {
                if (i % 8 == 0) putchar(' ');
                if (i < n) printf("%02x ", line[i]);
                else fputs("   ", stdout);
            }
            fputs(" |", stdout);
            for (int i = 0; i < n; i++) putchar(line[i] >= 0x20 && line[i] < 0x7F ? line[i] : '.');
            puts("|");
            starred = false;
        } else {
            od_line(line, n, addr);
            starred = false;
        }
        memcpy(prev, line, (size_t)n);
        have_prev = n == width;
        addr += (unsigned long long)n;
        if (n < width) break;
    }
    if (canon) printf("%08llx\n", addr);
    else if (od_abase != 'n') {
        od_address(addr);
        putchar('\n');
    }
    if (od_in && od_in != stdin) fclose(od_in);
    return od_rc;
}

/* hexdump: only -C and its relatives, which is what people type */
static int hexdump_main(int argc, char **argv)
{
    char *args[argc + 2];
    int n = 0;
    args[n++] = "od";
    args[n++] = "-C";
    bool ok = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-C")) { ok = true; continue; }
        if (!strcmp(argv[i], "-v") || !strncmp(argv[i], "-n", 2) || !strncmp(argv[i], "-s", 2) || argv[i][0] != '-' ||
            !strcmp(argv[i], "--")) {
            if (!strcmp(argv[i], "-n") || !strcmp(argv[i], "-s")) {
                if (i + 1 >= argc) usage();
                static char opt[64][3];
                char *buf = opt[n % 64];
                buf[0] = '-'; buf[1] = argv[i][1] == 'n' ? 'N' : 'j'; buf[2] = 0;
                args[n++] = buf;
                args[n++] = argv[++i];
                continue;
            }
            if (!strncmp(argv[i], "-n", 2) || !strncmp(argv[i], "-s", 2)) {
                argv[i][1] = argv[i][1] == 'n' ? 'N' : 'j';
            }
            args[n++] = argv[i];
            continue;
        }
        usage();
    }
    if (!ok) usage();
    args[n] = NULL;
    return od_main(n, args);
}

/* ---- the table ---- */

const struct command text_commands[] = {
    { "head", head_main, "[-n 줄수 | -c 바이트] [파일...]", "파일 앞부분을 보여 줍니다 (기본 10줄).\n  -n 5  다섯 줄    -n -5  끝 다섯 줄만 빼고    -c  바이트로",
      "Show the start of files (10 lines by default).\n  -n lines (negative: all but the last)  -c bytes  -q -v headers" },
    { "tail", tail_main, "[-n 줄수 | -c 바이트] [-f] [파일...]",
      "파일 끝부분을 보여 줍니다 (기본 10줄).\n  -n 5  끝 다섯 줄    -n +5  다섯째 줄부터    -f  늘어나는 내용을 계속 보기",
      "Show the end of files (10 lines by default).\n  -n lines (+N: from line N)  -c bytes  -f follow" },
    { "wc", wc_main, "[-lwcmL] [파일...]",
      "줄, 낱말, 바이트 수를 셉니다.\n  -l 줄  -w 낱말  -c 바이트  -m 글자 (한글 한 자가 한 글자)  -L 가장 긴 줄의 너비",
      "Count lines, words and bytes.\n  -l lines  -w words  -c bytes  -m characters  -L longest line width" },
    { "sort", sort_main, "[-rnufbhcV] [-k 키] [-t 구분자] [-o 파일] [파일...]",
      "줄을 정렬합니다. 한글은 가나다 순입니다.\n"
      "  -r 거꾸로  -n 숫자로  -h 1K 2M 같은 크기로  -u 같은 줄은 하나만  -f 대소문자 무시\n"
      "  -k 2  둘째 칸 기준 (-k 2,2n 처럼)  -t ,  칸 구분자  -o  결과를 파일로  -c  정렬되었는지만 확인",
      "Sort lines (Hangul in 가나다 order).\n  -r reverse  -n numeric  -h human sizes  -u unique  -f fold case\n"
      "  -k key  -t separator  -o output  -c check" },
    { "uniq", uniq_main, "[-cdui] [-f 칸] [입력 [출력]]",
      "바로 이웃한 같은 줄을 하나로 합칩니다 (보통 sort 다음에 씁니다).\n  -c 몇 번 나왔는지  -d 겹친 줄만  -u 한 번만 나온 줄만  -i 대소문자 무시  -f 앞 칸 건너뛰기",
      "Merge adjacent equal lines.\n  -c count  -d only repeated  -u only unique  -i ignore case  -f skip fields" },
    { "grep", grep_main, "[옵션] 패턴 [파일...]",
      "패턴과 맞는 줄을 찾습니다.\n"
      "  -i 대소문자 무시  -v 맞지 않는 줄  -n 줄 번호  -c 개수만  -l 파일 이름만  -L 없는 파일\n"
      "  -r 하위 디렉터리까지  -E 확장 정규식  -F 글자 그대로  -w 낱말로  -x 줄 전체  -o 맞는 부분만\n"
      "  -q 조용히 (결과는 종료 상태로)  -s 오류 숨김  -m N  N개까지  -e 패턴  --color",
      "Print lines matching a pattern.\n  -i -v -n -c -l -L -r -E -F -w -x -o -q -s -m N -e PATTERN --color" },
    { "tr", tr_main, "[-dsc] 집합1 [집합2]",
      "글자를 바꾸거나 지웁니다 (바이트 단위).\n  tr a-z A-Z  소문자를 대문자로    -d  지우기    -s  연속된 것을 하나로    -c  집합 밖의 글자\n"
      "  [:upper:] [:lower:] [:digit:] [:space:] 같은 종류와 \\n \\t 도 씁니다",
      "Translate or delete bytes.\n  -d delete  -s squeeze  -c complement  classes like [:upper:]" },
    { "cut", cut_main, "-f 목록 [-d 구분자] [-s] | -c 목록 | -b 목록 [파일...]",
      "줄에서 일부만 잘라 냅니다.\n  -f 1,3  첫째와 셋째 칸 (-d 로 구분자, 기본 탭)    -c 1-5  다섯 글자 (한글도 한 글자)\n  -b  바이트로    -s  구분자가 없는 줄은 빼기",
      "Cut parts of lines.\n  -f fields (with -d)  -c characters (UTF-8 aware)  -b bytes  -s only delimited" },
    { "tee", tee_main, "[-ai] [파일...]", "표준 입력을 화면과 파일에 함께 씁니다.\n  -a  파일 끝에 덧붙이기    -i  인터럽트 무시",
      "Copy standard input to standard output and files.\n  -a append  -i ignore interrupts" },
    { "seq", seq_main, "[-w] [-s 구분자] [-f 형식] [처음 [증가]] 끝",
      "숫자를 차례로 출력합니다.\n  seq 5  →  1부터 5까지    seq 2 2 10  →  2 4 6 8 10    -w  자릿수 맞추기    -s  구분자",
      "Print a sequence of numbers.\n  -w equal width  -s separator  -f printf format" },
    { "yes", yes_main, "[글]", "글(기본 y)을 멈출 때까지 계속 출력합니다.", "Repeat a line (y by default) forever." },
    { "cksum", cksum_main, "[파일...]",
      "파일의 CRC 검사합과 바이트 수를 보여 줍니다 (POSIX cksum과 같은 값). 디스크 전체(/dev/sda)도 됩니다.",
      "Print the POSIX CRC checksum and byte count of files (disks too, e.g. /dev/sda)." },
    { "od", od_main, "[-A 진법] [-t 형식] [-bcdxoCv] [-j 건너뛸바이트] [-N 바이트] [-w[폭]] [파일...]",
      "파일을 8진수·16진수·10진수나 글자로 보여 줍니다 (바이너리 살펴보기).\n"
      "  -t x1  바이트를 16진수로  -t d4  4바이트 부호 있는 정수  -t u2  -t o1  -t c  글자 (여러 개 겹쳐 쓸 수 있음)\n"
      "  -A d|o|x|n  주소 진법 (n: 주소 없음)  -j 100  앞 100바이트 건너뛰기  -N 16  16바이트만\n"
      "  -c  -t c와 같음  -b  -t o1  -x  -t x2  -d  -t u2  -C  hexdump -C 모양  -v  같은 줄도 다 보이기",
      "Dump files in octal, hex, decimal or characters.\n  -t TYPE (x1 o2 d4 u8 c ...)  -A d|o|x|n  -j skip  -N count  -w width  -v  -C canonical hex+ASCII" },
    { "hexdump", hexdump_main, "-C [-v] [-n 바이트] [-s 건너뛸바이트] [파일...]",
      "16진수와 글자를 나란히 보여 줍니다 (od -C 와 같음).",
      "Canonical hex+ASCII dump (-C only; same as od -C)." },
    { "rev", rev_main, "[파일...]", "각 줄을 글자 단위로 뒤집습니다. 한글도 깨지지 않습니다.", "Reverse each line, character by character." },
    { "sed", sed_main, "[-nEs] [-i[접미사]] {스크립트 | -e 스크립트 | -f 파일} [파일...]",
      "줄 단위로 글을 고칩니다 (스트림 편집기).\n  sed 's/옛/새/g' 파일    sed -n '3,5p'    sed '/^#/d'    sed -i.bak 's/a/b/' 파일\n"
      "  -n  자동 출력 끄기    -e  스크립트 추가    -f  파일에서 스크립트 읽기\n"
      "  -E  확장 정규식    -i  파일을 바로 고치기(접미사를 주면 백업)    -s  파일마다 따로 처리",
      "Stream editor: filter and transform text line by line.\n  -n quiet  -e add script  -f script file  -E extended regex\n  -i[SUFFIX] edit files in place  -s treat files separately" },
    { "more", more_main, "[파일...]",
      "긴 내용을 한 화면씩 보여 줍니다.\n  스페이스  다음 화면    엔터  한 줄 더    d  반 화면    q  끝내기",
      "Page through text one screen at a time.\n  space next page  enter one line  d half page  q quit" },
    { NULL, NULL, NULL, NULL, NULL },
};

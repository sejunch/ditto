/*
 * edit.c: the interactive line editor and the history.
 *
 * Hangul and other wide characters take two columns; the editor works on
 * whole UTF-8 characters, so ← and Backspace move over 한 글자 at a time,
 * never half of one.
 *
 * The history is a deck: new lines go on the front, the oldest fall off
 * the back once HISTSIZE is reached, and ↑ walks from the front.
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

#include "../lib/deck.h"
#include "sh.h"

/* ---- UTF-8 ---- */

/* Length of the UTF-8 sequence starting with byte c (1 for invalid). */
static int u8_len(unsigned char c)
{
    if (c < 0x80) return 1;
    if ((c & 0xe0) == 0xc0) return 2;
    if ((c & 0xf0) == 0xe0) return 3;
    if ((c & 0xf8) == 0xf0) return 4;
    return 1;
}

/* Decode one character; returns its length, stores the code point. */
static int u8_decode(const char *s, size_t n, unsigned *cp)
{
    unsigned char c = (unsigned char)s[0];
    int len = u8_len(c);
    if ((size_t)len > n) { *cp = c; return 1; }
    if (len == 1) { *cp = c; return 1; }
    unsigned v = c & (0x7f >> len);
    for (int i = 1; i < len; i++) {
        unsigned char d = (unsigned char)s[i];
        if ((d & 0xc0) != 0x80) { *cp = c; return 1; }
        v = (v << 6) | (d & 0x3f);
    }
    *cp = v;
    return len;
}

/* Columns a code point takes.  musl's wcwidth knows the East Asian wide
 * ranges; the Hangul syllables and jamo are listed here too so the
 * editor stays right even if the C library's table does not. */
static int cp_width(unsigned cp)
{
    if (cp == 0) return 0;
    if (cp < 32 || cp == 127) return 2;             /* shown as ^X */
    if ((cp >= 0x1100 && cp <= 0x115f) ||           /* Hangul Jamo leading */
        (cp >= 0x3130 && cp <= 0x318f) ||           /* compatibility jamo */
        (cp >= 0xac00 && cp <= 0xd7a3))             /* syllables 가-힣 */
        return 2;
    if (cp >= 0x1160 && cp <= 0x11ff) return 0;     /* medial/final jamo combine */
    int w = wcwidth((wchar_t)cp);
    return w < 0 ? 1 : w;
}

int str_width(const char *s, size_t n)
{
    int w = 0;
    size_t i = 0;
    while (i < n) {
        if (s[i] == '\033') {
            /* skip ESC [ ... letter (colors in a prompt) */
            i++;
            if (i < n && s[i] == '[') {
                i++;
                while (i < n && !((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z'))) i++;
                i++;
            }
            continue;
        }
        if (s[i] == '\001' || s[i] == '\002') { i++; continue; }   /* readline-style markers */
        unsigned cp;
        i += (size_t)u8_decode(s + i, n - i, &cp);
        w += cp_width(cp);
    }
    return w;
}

/* ---- history ---- */

struct hist {
    struct deck_node node;
    char *line;     /* without the trailing newline */
};

static struct deck history = DECK_INIT(history);
static int hist_base = 1;           /* number of the oldest entry */
static bool hist_loaded;

static long hist_max(void)
{
    const char *v = var_get("HISTSIZE");
    long n = v ? strtol(v, NULL, 10) : 1000;
    return n > 0 ? n : 1000;
}

static void hist_trim(void)
{
    long max = hist_max();
    while ((long)deck_count(&history) > max) {
        struct hist *h = deck_entry(deck_pop_back(&history), struct hist, node);
        free(h->line);
        free(h);
        hist_base++;
    }
}

static void hist_push(const char *line, size_t len)
{
    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) len--;
    if (!len) return;
    if (!deck_empty(&history)) {
        struct hist *top = deck_entry(deck_front(&history), struct hist, node);
        if (strlen(top->line) == len && memcmp(top->line, line, len) == 0) return;   /* no repeats */
    }
    struct hist *h = xzalloc(sizeof *h);
    h->line = xstrndup(line, len);
    deck_push_front(&history, &h->node);
    hist_trim();
}

void history_add(const char *line)
{
    if (!line || line[0] == ' ') return;   /* a leading space keeps it out */
    hist_push(line, strlen(line));
}

static char *hist_file(void)
{
    const char *f = var_get("HISTFILE");
    if (f && *f) return xstrdup(f);
    const char *home = var_get("HOME");
    if (!home || !*home) return NULL;
    struct str b = { 0 };
    str_printf(&b, "%s/.dsh_history", home);
    return str_take(&b);
}

void history_load(void)
{
    if (hist_loaded) return;
    hist_loaded = true;
    char *path = hist_file();
    if (!path) return;
    FILE *f = fopen(path, "re");
    free(path);
    if (!f) return;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) hist_push(line, (size_t)n);
    free(line);
    fclose(f);
}

void history_save(void)
{
    if (!hist_loaded || !sh.interactive) return;
    char *path = hist_file();
    if (!path) return;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    free(path);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return; }
    struct deck_node *pos, *tmp;
    deck_for_each_reverse(pos, tmp, &history) {
        fprintf(f, "%s\n", deck_entry(pos, struct hist, node)->line);
    }
    fclose(f);
}

void history_print(int last)
{
    int total = (int)deck_count(&history);
    int skip = last >= 0 && last < total ? total - last : 0;
    int num = hist_base;
    struct deck_node *pos, *tmp;
    deck_for_each_reverse(pos, tmp, &history) {
        if (skip > 0) { skip--; num++; continue; }
        printf("%5d  %s\n", num++, deck_entry(pos, struct hist, node)->line);
    }
}

/* The idx-th entry from the front (0 = newest), or NULL. */
static const char *hist_get(int idx)
{
    int i = 0;
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &history) {
        if (i++ == idx) return deck_entry(pos, struct hist, node)->line;
    }
    return NULL;
}

/* ---- the terminal ---- */

static struct termios saved_tio;
static bool raw_on;

static bool raw_enable(void)
{
    if (tcgetattr(0, &saved_tio) < 0) return false;
    struct termios t = saved_tio;
    t.c_iflag &= ~(unsigned)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    t.c_lflag &= ~(unsigned)(ECHO | ICANON | IEXTEN | ISIG);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSADRAIN, &t) < 0) return false;
    raw_on = true;
    return true;
}

static void raw_disable(void)
{
    if (raw_on) tcsetattr(0, TCSADRAIN, &saved_tio);
    raw_on = false;
}

static int term_cols(void)
{
    struct winsize ws;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) return ws.ws_col;
    const char *c = var_get("COLUMNS");
    int n = c ? atoi(c) : 0;
    return n > 10 ? n : 80;
}

static void out(const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(1, s, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return;
        }
        s += w;
        n -= (size_t)w;
    }
}

static void outs(const char *s) { out(s, strlen(s)); }

static int pushed_key = -1;       /* a key ^R search ended with */

/* Read one byte; -1 at end of input. */
static int getbyte(void)
{
    if (pushed_key >= 0) {
        int k = pushed_key;
        pushed_key = -1;
        return k;
    }
    for (;;) {
        unsigned char c;
        ssize_t r = read(0, &c, 1);
        if (r == 1) return c;
        if (r < 0 && errno == EINTR) continue;
        return -1;
    }
}

/* ---- the editor ---- */

struct ed {
    struct str buf;         /* the line, without a newline */
    size_t pos;             /* cursor, a byte index at a character start */
    const char *prompt;
    int prompt_w;
    int cols;
    int hist_idx;           /* -1: editing a new line */
    char *saved;            /* the new line while browsing history */
    char *kill;             /* last killed text, for ^Y */
    int last_key;
};

static size_t prev_char(const struct ed *e, size_t pos)
{
    if (pos == 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)e->buf.s[pos] & 0xc0) == 0x80) pos--;
    return pos;
}

static size_t next_char(const struct ed *e, size_t pos)
{
    if (pos >= e->buf.len) return e->buf.len;
    unsigned cp;
    return pos + (size_t)u8_decode(e->buf.s + pos, e->buf.len - pos, &cp);
}

/* Append the visible form of buf[from..to) to b. */
static void visible(struct str *b, const char *s, size_t from, size_t to)
{
    for (size_t i = from; i < to;) {
        unsigned char c = (unsigned char)s[i];
        if (c < 32 || c == 127) {
            str_putc(b, '^');
            str_putc(b, c == 127 ? '?' : (char)(c + '@'));
            i++;
            continue;
        }
        unsigned cp;
        int n = u8_decode(s + i, to - i, &cp);
        str_putn(b, s + i, (size_t)n);
        i += (size_t)n;
    }
}

/* Redraw the line.  Long lines scroll sideways so the cursor stays on
 * screen; nothing ever wraps, which keeps the cursor arithmetic exact. */
static void refresh(struct ed *e)
{
    str_cstr(&e->buf);
    int avail = e->cols - e->prompt_w - 1;
    if (avail < 8) avail = 8;
    /* choose the first byte to show */
    size_t start = 0;
    int before = str_width(e->buf.s, e->pos);
    if (before > avail - 4) {
        int drop = before - (avail - 4);
        while (start < e->pos && drop > 0) {
            size_t n = next_char(e, start);
            drop -= str_width(e->buf.s + start, n - start);
            start = n;
        }
    }
    size_t end = start;
    int w = 0;
    while (end < e->buf.len) {
        size_t n = next_char(e, end);
        int cw = str_width(e->buf.s + end, n - end);
        if (w + cw > avail) break;
        w += cw;
        end = n;
    }
    struct str b = { 0 };
    str_putc(&b, '\r');
    str_puts(&b, e->prompt);
    if (start > 0) str_putc(&b, '<');
    visible(&b, e->buf.s, start + (start > 0 ? next_char(e, start) - start : 0), end);
    str_puts(&b, "\033[K");
    int cursor_col = e->prompt_w + str_width(e->buf.s + start, e->pos - start);
    str_putc(&b, '\r');
    if (cursor_col > 0) str_printf(&b, "\033[%dC", cursor_col);
    out(b.s, b.len);
    str_free(&b);
}

static void set_line(struct ed *e, const char *s)
{
    e->buf.len = 0;
    str_puts(&e->buf, s);
    e->pos = e->buf.len;
}

static void insert(struct ed *e, const char *s, size_t n)
{
    str_cstr(&e->buf);
    size_t old = e->buf.len;
    for (size_t i = 0; i < n; i++) str_putc(&e->buf, 0);
    memmove(e->buf.s + e->pos + n, e->buf.s + e->pos, old - e->pos);
    memcpy(e->buf.s + e->pos, s, n);
    e->pos += n;
}

static void delete_range(struct ed *e, size_t from, size_t to, bool save)
{
    if (to <= from) return;
    if (save) {
        free(e->kill);
        e->kill = xstrndup(e->buf.s + from, to - from);
    }
    memmove(e->buf.s + from, e->buf.s + to, e->buf.len - to);
    e->buf.len -= to - from;
    if (e->pos > to) e->pos -= to - from;
    else if (e->pos > from) e->pos = from;
}

static bool is_word(char c) { return c && !strchr(" \t\n;|&<>()'\"`/=", c); }

static size_t word_left(const struct ed *e, size_t pos)
{
    while (pos > 0 && !is_word(e->buf.s[pos - 1])) pos--;
    while (pos > 0 && is_word(e->buf.s[pos - 1])) pos--;
    return pos;
}

static size_t word_right(const struct ed *e, size_t pos)
{
    while (pos < e->buf.len && !is_word(e->buf.s[pos])) pos++;
    while (pos < e->buf.len && is_word(e->buf.s[pos])) pos++;
    return pos;
}

static void hist_move(struct ed *e, int dir)
{
    int idx = e->hist_idx + dir;
    if (idx < -1) return;
    const char *line;
    if (idx == -1) {
        line = e->saved ? e->saved : "";
    } else {
        line = hist_get(idx);
        if (!line) return;
    }
    if (e->hist_idx == -1) {
        free(e->saved);
        str_cstr(&e->buf);
        e->saved = xstrdup(e->buf.s);
    }
    e->hist_idx = idx;
    set_line(e, line);
    if (idx == -1) {
        free(e->saved);
        e->saved = NULL;
    }
}

/* ^R: incremental search back through the history. */
static void hist_search(struct ed *e)
{
    struct str q = { 0 };
    int found = -1;
    for (;;) {
        const char *match = found >= 0 ? hist_get(found) : "";
        struct str b = { 0 };
        str_printf(&b, TR("\r(기록 찾기)'%s': %s\033[K", "\r(reverse-i-search)'%s': %s\033[K"), str_cstr(&q), match);
        out(b.s, b.len);
        str_free(&b);
        int c = getbyte();
        int start = found;
        if (c == 18) {          /* ^R again: older match */
            start = found + 1;
        } else if (c == 127 || c == 8) {
            if (q.len) {
                size_t p = q.len - 1;
                while (p > 0 && ((unsigned char)q.s[p] & 0xc0) == 0x80) p--;
                q.len = p;
            }
            start = 0;
        } else if (c >= 32 || c >= 0x80) {
            str_putc(&q, (char)c);
            start = found < 0 ? 0 : found;
        } else {
            /* any other key ends the search, keeping the match, and then
             * does its usual job (Enter runs the line); ^G and ^C cancel */
            if (found >= 0 && c != 3 && c != 7) {
                set_line(e, hist_get(found));
                e->hist_idx = found;
            }
            if (c != 3 && c != 7 && c >= 0) pushed_key = c;
            str_free(&q);
            return;
        }
        if (start < 0) start = 0;
        found = -1;
        for (int i = start; q.len; i++) {
            const char *h = hist_get(i);
            if (!h) break;
            if (strstr(h, str_cstr(&q))) { found = i; break; }
        }
    }
}

/* ---- completion ---- */

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void add_unique(struct strv *v, char *s)
{
    for (int i = 0; i < v->n; i++)
        if (strcmp(v->v[i], s) == 0) { free(s); return; }
    strv_push(v, s);
}

static void complete_commands(struct strv *out_v, const char *prefix)
{
    size_t pl = strlen(prefix);
    int n;
    const struct builtin *t = builtin_table(&n);
    for (int i = 0; i < n; i++)
        if (strncmp(t[i].name, prefix, pl) == 0) add_unique(out_v, xstrdup(t[i].name));
    const char *path = var_get("PATH");
    if (!path) return;
    char *copy = xstrdup(path);
    for (char *dir = strtok(copy, ":"); dir; dir = strtok(NULL, ":")) {
        DIR *d = opendir(dir);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.' || strncmp(de->d_name, prefix, pl) != 0) continue;
            struct str full = { 0 };
            str_printf(&full, "%s/%s", dir, de->d_name);
            struct stat st;
            if (stat(str_cstr(&full), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111))
                add_unique(out_v, xstrdup(de->d_name));
            str_free(&full);
        }
        closedir(d);
    }
    free(copy);
}

/* Files: the word may contain a directory part. */
static void complete_files(struct strv *out_v, const char *word, bool dirs_only)
{
    const char *slash = strrchr(word, '/');
    char *dir;
    const char *base;
    if (slash) {
        dir = slash == word ? xstrdup("/") : xstrndup(word, (size_t)(slash - word));
        base = slash + 1;
    } else {
        dir = xstrdup(".");
        base = word;
    }
    /* ~/ at the start */
    char *opened = dir;
    if (dir[0] == '~' && (dir[1] == 0 || dir[1] == '/')) {
        const char *home = var_get("HOME");
        struct str b = { 0 };
        str_printf(&b, "%s%s", home ? home : "", dir + 1);
        opened = str_take(&b);
    }
    DIR *d = opendir(opened);
    size_t bl = strlen(base);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strncmp(de->d_name, base, bl) != 0) continue;
            if (de->d_name[0] == '.' && base[0] != '.') continue;
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            struct str full = { 0 };
            str_printf(&full, "%s/%s", opened, de->d_name);
            struct stat st;
            bool isdir = stat(str_cstr(&full), &st) == 0 && S_ISDIR(st.st_mode);
            str_free(&full);
            if (dirs_only && !isdir) continue;
            struct str name = { 0 };
            if (slash) str_putn(&name, word, (size_t)(slash - word + 1));
            str_puts(&name, de->d_name);
            if (isdir) str_putc(&name, '/');
            strv_push(out_v, str_take(&name));
        }
        closedir(d);
    }
    if (opened != dir) free(opened);
    free(dir);
}

static void complete(struct ed *e)
{
    str_cstr(&e->buf);
    /* the word under the cursor */
    size_t start = e->pos;
    while (start > 0 && !strchr(" \t;|&<>()", e->buf.s[start - 1])) start--;
    char *word = xstrndup(e->buf.s + start, e->pos - start);
    /* first word of a command? */
    size_t k = start;
    while (k > 0 && (e->buf.s[k - 1] == ' ' || e->buf.s[k - 1] == '\t')) k--;
    bool command = k == 0 || strchr(";|&(", e->buf.s[k - 1]);
    bool dirs_only = false;
    if (!command) {
        /* `cd x<Tab>` wants directories */
        size_t ws = 0;
        while (ws < e->buf.len && e->buf.s[ws] == ' ') ws++;
        dirs_only = strncmp(e->buf.s + ws, "cd ", 3) == 0;
    }
    struct strv m = { 0 };
    if (word[0] == '$') {
        /* variable names */
        int n = 0;
        char **env = var_environ();
        for (; env && env[n]; n++) {
            const char *eq = strchr(env[n], '=');
            size_t len = eq ? (size_t)(eq - env[n]) : strlen(env[n]);
            if (len >= strlen(word + 1) && strncmp(env[n], word + 1, strlen(word + 1)) == 0) {
                struct str b = { 0 };
                str_putc(&b, '$');
                str_putn(&b, env[n], len);
                add_unique(&m, str_take(&b));
            }
        }
    } else if (command && !strchr(word, '/')) {
        complete_commands(&m, word);
    } else {
        complete_files(&m, word, dirs_only);
    }
    if (m.n == 0) {
        outs("\a");
    } else {
        qsort(m.v, (size_t)m.n, sizeof *m.v, cmp_str);
        /* the longest common prefix */
        size_t common = strlen(m.v[0]);
        for (int i = 1; i < m.n; i++) {
            size_t j = 0;
            while (j < common && m.v[i][j] == m.v[0][j]) j++;
            common = j;
        }
        /* don't split a UTF-8 character */
        while (common > 0 && common < strlen(m.v[0]) && ((unsigned char)m.v[0][common] & 0xc0) == 0x80) common--;
        size_t have = strlen(word);
        if (common > have) {
            insert(e, m.v[0] + have, common - have);
            if (m.n == 1) {
                size_t l = strlen(m.v[0]);
                if (m.v[0][l - 1] != '/') insert(e, " ", 1);
            }
        } else if (m.n == 1) {
            size_t l = strlen(m.v[0]);
            if (m.v[0][l - 1] != '/') insert(e, " ", 1);
        } else if (e->last_key == '\t') {
            /* second Tab: list the choices in columns */
            int widest = 0;
            for (int i = 0; i < m.n; i++) {
                int w = str_width(m.v[i], strlen(m.v[i]));
                if (w > widest) widest = w;
            }
            int per = e->cols / (widest + 2);
            if (per < 1) per = 1;
            struct str b = { 0 };
            str_putc(&b, '\n');
            for (int i = 0; i < m.n; i++) {
                str_puts(&b, m.v[i]);
                bool eol = (i + 1) % per == 0 || i == m.n - 1;
                if (eol) str_puts(&b, "\r\n");
                else {
                    int pad = widest + 2 - str_width(m.v[i], strlen(m.v[i]));
                    while (pad-- > 0) str_putc(&b, ' ');
                }
            }
            out(b.s, b.len);
            str_free(&b);
        } else {
            outs("\a");
        }
    }
    strv_free(&m);
    free(word);
}

/* ---- keys ---- */

enum {
    K_UP = 1000, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DEL,
    K_WLEFT, K_WRIGHT, K_WDEL, K_UNKNOWN,
};

/* After ESC: decode a CSI or SS3 sequence, or an Alt+key. */
static int read_escape(void)
{
    int c = getbyte();
    if (c == '[' || c == 'O') {
        int params[4] = { 0 };
        int np = 0;
        int d;
        for (;;) {
            d = getbyte();
            if (d < 0) return K_UNKNOWN;
            if (d >= '0' && d <= '9') {
                if (np == 0) np = 1;
                params[np - 1] = params[np - 1] * 10 + (d - '0');
            } else if (d == ';') {
                if (np == 0) np = 1;
                if (np < 4) np++;
            } else {
                break;
            }
        }
        bool ctrl = np >= 2 && (params[1] == 5 || params[1] == 3);
        switch (d) {
        case 'A': return K_UP;
        case 'B': return K_DOWN;
        case 'C': return ctrl ? K_WRIGHT : K_RIGHT;
        case 'D': return ctrl ? K_WLEFT : K_LEFT;
        case 'H': return K_HOME;
        case 'F': return K_END;
        case '~':
            switch (params[0]) {
            case 1: case 7: return K_HOME;
            case 4: case 8: return K_END;
            case 3: return K_DEL;
            }
            return K_UNKNOWN;
        }
        return K_UNKNOWN;
    }
    switch (c) {
    case 'b': case 'B': return K_WLEFT;
    case 'f': case 'F': return K_WRIGHT;
    case 'd': case 'D': return K_WDEL;
    case 127: case 8: return 23;     /* Alt-Backspace: like ^W */
    }
    return K_UNKNOWN;
}

/* Without a terminal: print the prompt and read a plain line. */
static char *plain_readline(const char *prompt)
{
    fputs(prompt, stderr);
    fflush(stderr);
    struct str b = { 0 };
    for (;;) {
        int c = getbyte();
        if (c < 0) break;
        str_putc(&b, (char)c);
        if (c == '\n') break;
    }
    if (b.len == 0) {
        str_free(&b);
        return NULL;
    }
    return str_take(&b);
}

char *edit_readline(const char *prompt)
{
    fflush(stdout);
    fflush(stderr);
    if (!hist_loaded) history_load();
    const char *term = var_get("TERM");
    if (!isatty(0) || (term && (strcmp(term, "dumb") == 0)) || !raw_enable())
        return plain_readline(prompt);

    struct ed e = { 0 };
    e.prompt = prompt;
    e.prompt_w = str_width(prompt, strlen(prompt));
    e.cols = term_cols();
    e.hist_idx = -1;
    str_cstr(&e.buf);
    refresh(&e);

    char *result = NULL;
    bool done = false;
    while (!done) {
        int c = getbyte();
        if (c < 0) {
            if (e.buf.len) { result = NULL; done = true; break; }
            done = true;
            break;
        }
        if (c == 27) c = read_escape();
        switch (c) {
        case '\r':
        case '\n':
            e.pos = e.buf.len;
            refresh(&e);
            outs("\r\n");
            str_putc(&e.buf, '\n');
            result = str_take(&e.buf);
            done = true;
            break;
        case 3:             /* ^C: give up on this line */
            outs("^C\r\n");
            e.buf.len = 0;
            e.pos = 0;
            sh.status = 130;
            got_sigint = 0;
            result = xstrdup("\n");
            done = true;
            break;
        case 4:             /* ^D */
            if (e.buf.len == 0) {
                if (sh.opt_ignoreeof) {
                    outs(TR("\r\n셸을 끝내려면 exit를 쓰세요.\r\n", "\r\nUse \"exit\" to leave the shell.\r\n"));
                    refresh(&e);
                    break;
                }
                outs("\r\n");
                done = true;
                break;
            }
            /* otherwise: delete under the cursor */
            __attribute__((fallthrough));
        case K_DEL:
            delete_range(&e, e.pos, next_char(&e, e.pos), false);
            break;
        case 127:
        case 8:
            delete_range(&e, prev_char(&e, e.pos), e.pos, false);
            break;
        case 1: case K_HOME: e.pos = 0; break;
        case 5: case K_END: e.pos = e.buf.len; break;
        case 2: case K_LEFT: e.pos = prev_char(&e, e.pos); break;
        case 6: case K_RIGHT: e.pos = next_char(&e, e.pos); break;
        case K_WLEFT: e.pos = word_left(&e, e.pos); break;
        case K_WRIGHT: e.pos = word_right(&e, e.pos); break;
        case 11: delete_range(&e, e.pos, e.buf.len, true); break;           /* ^K */
        case 21: delete_range(&e, 0, e.pos, true); break;                   /* ^U */
        case 23: delete_range(&e, word_left(&e, e.pos), e.pos, true); break;/* ^W */
        case K_WDEL: delete_range(&e, e.pos, word_right(&e, e.pos), true); break;
        case 25: if (e.kill) insert(&e, e.kill, strlen(e.kill)); break;     /* ^Y */
        case 20: {          /* ^T: swap the two characters before the cursor */
            if (e.pos == 0 || e.buf.len < 2) break;
            if (e.pos == e.buf.len) e.pos = prev_char(&e, e.pos);
            size_t a = prev_char(&e, e.pos), b = next_char(&e, e.pos);
            char *first = xstrndup(e.buf.s + a, e.pos - a);
            char *second = xstrndup(e.buf.s + e.pos, b - e.pos);
            size_t l1 = strlen(first), l2 = strlen(second);
            memcpy(e.buf.s + a, second, l2);
            memcpy(e.buf.s + a + l2, first, l1);
            e.pos = b;
            free(first);
            free(second);
            break;
        }
        case 12: outs("\033[H\033[2J"); break;     /* ^L */
        case 16: case K_UP: hist_move(&e, +1); break;
        case 14: case K_DOWN: hist_move(&e, -1); break;
        case 18: hist_search(&e); break;
        case '\t': complete(&e); break;
        case K_UNKNOWN: break;
        default:
            if (c >= 32 && c < 256) {
                /* gather a whole UTF-8 character before redrawing */
                char tmp[4] = { (char)c };
                int need = u8_len((unsigned char)c);
                int have = 1;
                while (have < need) {
                    int d = getbyte();
                    if (d < 0) break;
                    tmp[have++] = (char)d;
                }
                insert(&e, tmp, (size_t)have);
                /* Typing at the end of a line that still fits needs no
                 * redraw: the character itself is the whole change.  On
                 * a serial console this is the difference between one
                 * byte and the whole line per key. */
                e.cols = term_cols();
                int avail = e.cols - e.prompt_w - 1;
                if (avail < 8) avail = 8;
                if (e.pos == e.buf.len && c >= 32 && c != 127 &&
                    str_width(e.buf.s, e.buf.len) <= avail - 4) {
                    out(tmp, (size_t)have);
                    e.last_key = c;
                    continue;
                }
            }
        }
        e.last_key = c;
        if (!done) {
            e.cols = term_cols();
            refresh(&e);
        }
    }
    raw_disable();
    str_free(&e.buf);
    free(e.saved);
    free(e.kill);
    return result;
}

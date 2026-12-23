/*
 * screen.c: Ditto's screen for the tests that read it (see screen.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

/* ---- the font ---- */

/* A bitmap as 16 rows of up to 16 bits, and its character. */
struct glyph {
    uint16_t rows[16];
    uint32_t cp;
    bool used;
};

struct table {
    struct glyph *v;
    size_t cap, n;
};

struct glyphs {
    struct table narrow, wide;
};

static size_t hash_rows(const uint16_t *rows)
{
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 16; i++) {
        h ^= rows[i];
        h *= 1099511628211ull;
    }
    return (size_t)(h ^ h >> 29);
}

static struct glyph *slot(struct table *t, const uint16_t *rows)
{
    size_t i = hash_rows(rows) & (t->cap - 1);
    while (t->v[i].used && memcmp(t->v[i].rows, rows, sizeof t->v[i].rows)) i = (i + 1) & (t->cap - 1);
    return &t->v[i];
}

static void table_grow(struct table *t)
{
    if (t->n * 2 < t->cap) return;
    struct table n = {xcalloc(t->cap ? t->cap * 2 : 1024, sizeof(struct glyph)), t->cap ? t->cap * 2 : 1024, 0};
    for (size_t i = 0; i < t->cap; i++)
        if (t->v[i].used) {
            *slot(&n, t->v[i].rows) = t->v[i];
            n.n++;
        }
    free(t->v);
    *t = n;
}

/* the first character for a bitmap stays (setdefault); force replaces it */
static void table_put(struct table *t, const uint16_t *rows, uint32_t cp, bool force)
{
    table_grow(t);
    struct glyph *g = slot(t, rows);
    if (g->used && !force) return;
    if (!g->used) t->n++;
    memcpy(g->rows, rows, sizeof g->rows);
    g->cp = cp;
    g->used = true;
}

static const struct glyph *table_get(const struct table *t, const uint16_t *rows)
{
    if (!t->cap) return NULL;
    const struct glyph *g = slot((struct table *)t, rows);
    return g->used ? g : NULL;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

struct glyphs *load_glyphs(char *const *paths, int n)
{
    struct glyphs *g = xcalloc(1, sizeof *g);
    for (int i = 0; i < n; i++) {
        char *text = (char *)read_file(paths[i], NULL);
        for (char *line = text, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            rstrip(line);
            while (*line == ' ' || *line == '\t') line++;
            if (!*line || *line == '#') continue;
            char *colon = strchr(line, ':');
            if (!colon) continue;
            uint32_t cp = strtoul(line, NULL, 16);
            const char *bits = colon + 1;
            size_t len = strlen(bits);
            uint16_t rows[16] = {0};
            int per = len == 32 ? 2 : len == 64 ? 4 : 0;
            if (!per) continue;
            for (int r = 0; r < 16; r++)
                for (int k = 0; k < per; k++) rows[r] = rows[r] << 4 | hexval(bits[r * per + k]);
            table_put(per == 2 ? &g->narrow : &g->wide, rows, cp, false);
        }
        free(text);
    }
    uint16_t zero[16] = {0};
    table_put(&g->narrow, zero, ' ', true);
    /* U+3000 would read every blank pair */
    if (g->wide.cap) {
        struct glyph *z = slot(&g->wide, zero);
        if (z->used) {
            /* take it out and put the rest of its run back */
            z->used = false;
            g->wide.n--;
            struct table old = g->wide;
            g->wide = (struct table){xcalloc(old.cap, sizeof(struct glyph)), old.cap, 0};
            for (size_t i = 0; i < old.cap; i++)
                if (old.v[i].used) table_put(&g->wide, old.v[i].rows, old.v[i].cp, true);
            free(old.v);
        }
    }
    return g;
}

struct glyphs *load_tree_glyphs(void)
{
    char *dir = xasprintf("%s/fonts", src_dir());
    DIR *d = opendir(dir);
    if (!d) die_errno("%s", dir);
    char **paths = NULL;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (ends_with(e->d_name, ".hex")) {
            paths = xrealloc(paths, (n + 1) * sizeof *paths);
            paths[n++] = xasprintf("%s/%s", dir, e->d_name);
        }
    closedir(d);
    qsort(paths, n, sizeof *paths, cmp_strp);
    struct glyphs *g = load_glyphs(paths, n);
    for (int i = 0; i < n; i++) free(paths[i]);
    free(paths);
    free(dir);
    return g;
}

/* ---- pictures ---- */

static bool is_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

bool read_ppm(const char *path, struct image *im)
{
    memset(im, 0, sizeof *im);
    size_t len;
    uint8_t *data = try_read_file(path, &len);
    if (!data) return false;
    /* P6 <w> <h> <max>, white space between, one white space byte after */
    long v[4];
    size_t pos = 0;
    for (int i = 0; i < 4; i++) {
        while (pos < len && is_space(data[pos])) pos++;
        size_t start = pos;
        while (pos < len && !is_space(data[pos])) pos++;
        if (pos == start) {
            free(data);
            return false;
        }
        v[i] = i ? strtol((char *)data + start, NULL, 10) : (data[start] == 'P' && data[start + 1] == '6');
    }
    pos++;
    if (!v[0] || v[1] <= 0 || v[2] <= 0 || v[3] != 255 || pos > len) {
        free(data);
        return false;
    }
    im->w = v[1];
    im->h = v[2];
    size_t need = (size_t)v[1] * v[2] * 3;
    if (len - pos < need) {
        /* a dump still being written: what is missing reads as black */
        im->mem = xcalloc(1, need);
        memcpy(im->mem, data + pos, len - pos);
        free(data);
        im->rgb = im->mem;
        return true;
    }
    im->rgb = data + pos;
    im->mem = data;
    return true;
}

void free_image(struct image *im)
{
    free(im->mem);
    memset(im, 0, sizeof *im);
}

void write_ppm(const char *path, int w, int h, const uint8_t *rgb)
{
    struct buf b = {0};
    buf_printf(&b, "P6\n%d %d\n255\n", w, h);
    buf_add(&b, rgb, (size_t)w * h * 3);
    write_file(path, b.data, b.len);
    buf_free(&b);
}

struct rgb pixel(const struct image *im, int x, int y)
{
    if (x < 0 || y < 0 || x >= im->w || y >= im->h) return (struct rgb){0, 0, 0};
    const uint8_t *p = im->rgb + ((size_t)y * im->w + x) * 3;
    return (struct rgb){p[0], p[1], p[2]};
}

bool rgb_eq(struct rgb a, struct rgb b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

bool near(struct rgb c, struct rgb want, int tol)
{
    return abs(c.r - want.r) <= tol && abs(c.g - want.g) <= tol && abs(c.b - want.b) <= tol;
}

int rgb_max(struct rgb c)
{
    int m = c.r > c.g ? c.r : c.g;
    return m > c.b ? m : c.b;
}

int rgb_min(struct rgb c)
{
    int m = c.r < c.g ? c.r : c.g;
    return m < c.b ? m : c.b;
}

const char *rgb_str(struct rgb c)
{
    static char bufs[8][32];
    static int next;
    char *b = bufs[next++ & 7];
    snprintf(b, 32, "(%d, %d, %d)", c.r, c.g, c.b);
    return b;
}

/* ---- text ---- */

void lines_add(struct lines *l, const char *s)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = xstrdup(s);
}

void lines_free(struct lines *l)
{
    for (size_t i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = 0;
}

bool lines_has(const struct lines *l, const char *s)
{
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s)) return true;
    return false;
}

bool lines_any_has(const struct lines *l, const char *s)
{
    for (size_t i = 0; i < l->n; i++)
        if (strstr(l->v[i], s)) return true;
    return false;
}

bool lines_any_prefix(const struct lines *l, const char *prefix) { return lines_count_prefix(l, prefix) > 0; }

int lines_count_prefix(const struct lines *l, const char *prefix)
{
    int n = 0;
    for (size_t i = 0; i < l->n; i++) n += starts_with(l->v[i], prefix);
    return n;
}

static bool blank(const char *s)
{
    for (; *s; s++)
        if (!is_space(*s)) return false;
    return true;
}

struct lines lines_nonblank(const struct lines *l)
{
    struct lines r = {0};
    for (size_t i = 0; i < l->n; i++)
        if (!blank(l->v[i])) lines_add(&r, l->v[i]);
    return r;
}

static char *join(char *const *v, size_t n)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n; i++) {
        if (i) buf_addc(&b, '\n');
        buf_adds(&b, v[i]);
    }
    return (char *)b.data;
}

char *lines_tail(const struct lines *l, size_t n)
{
    size_t from = l->n > n ? l->n - n : 0;
    return join(l->v + from, l->n - from);
}

char *lines_head(const struct lines *l, size_t n) { return join(l->v, l->n < n ? l->n : n); }

char *lines_tail_nonblank(const struct lines *l, size_t n)
{
    struct lines nb = lines_nonblank(l);
    char *s = lines_tail(&nb, n);
    lines_free(&nb);
    return s;
}

static void put_utf8(struct buf *b, uint32_t c)
{
    if (c < 0x80) {
        buf_addc(b, c);
    } else if (c < 0x800) {
        buf_addc(b, 0xC0 | c >> 6);
        buf_addc(b, 0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        buf_addc(b, 0xE0 | c >> 12);
        buf_addc(b, 0x80 | (c >> 6 & 0x3F));
        buf_addc(b, 0x80 | (c & 0x3F));
    } else {
        buf_addc(b, 0xF0 | c >> 18);
        buf_addc(b, 0x80 | (c >> 12 & 0x3F));
        buf_addc(b, 0x80 | (c >> 6 & 0x3F));
        buf_addc(b, 0x80 | (c & 0x3F));
    }
}

/* The cell's bitmap: a pixel is set if it differs from the top-left pixel
   (glyphs leave their top row empty, so that is the background). */
static void cell_bits(const struct image *im, int cx, int cy, int width, uint16_t *rows)
{
    int px0 = cx * CELL_W, py0 = cy * CELL_H;
    const uint8_t *bg = im->rgb + ((size_t)py0 * im->w + px0) * 3;
    for (int y = 0; y < CELL_H; y++) {
        const uint8_t *p = im->rgb + ((size_t)(py0 + y) * im->w + px0) * 3;
        uint16_t r = 0;
        for (int x = 0; x < CELL_W * width; x++, p += 3) r = r << 1 | (p[0] != bg[0] || p[1] != bg[1] || p[2] != bg[2]);
        rows[y] = r;
    }
}

struct lines screen_text_image(const struct image *im, const struct glyphs *g)
{
    struct lines out = {0};
    int cols = im->w / CELL_W, nrows = im->h / CELL_H;
    struct buf line = {0};
    for (int cy = 0; cy < nrows; cy++) {
        line.len = 0;
        buf_reserve(&line, 0);
        for (int cx = 0; cx < cols;) {
            uint16_t rows[16];
            if (cx + 1 < cols) {
                cell_bits(im, cx, cy, 2, rows);
                const struct glyph *w = table_get(&g->wide, rows);
                if (w) {
                    put_utf8(&line, w->cp);
                    cx += 2;
                    continue;
                }
            }
            cell_bits(im, cx, cy, 1, rows);
            const struct glyph *n = table_get(&g->narrow, rows);
            put_utf8(&line, n ? n->cp : '?');
            cx++;
        }
        line.data[line.len] = 0;
        lines_add(&out, rstrip((char *)line.data));
    }
    buf_free(&line);
    return out;
}

struct lines screen_text(const char *ppm, const struct glyphs *g)
{
    struct image im;
    if (!read_ppm(ppm, &im)) die("%s: not a whole PPM picture", ppm);
    struct lines l = screen_text_image(&im, g);
    free_image(&im);
    return l;
}

/* ---- checks ---- */

int checks_total, checks_bad;

void check(const char *name, bool ok, const char *detail)
{
    checks_total++;
    checks_bad += !ok;
    printf("    %s %s\n", ok ? "ok  " : "FAIL", name);
    if (ok || !detail) return;
    char *copy = xstrdup(detail);
    for (char *line = copy, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        printf("         | %s\n", line);
    }
    free(copy);
}

void checkf(const char *name, bool ok, const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    check(name, ok, s);
    free(s);
}

/* ---- QEMU ---- */

/* the machines that run, stopped when the program exits (also by die()) */
static struct machine *running[8];

static void stop_all(void)
{
    for (int i = 0; i < 8; i++)
        if (running[i]) {
            /* the program ended early (die): its folder goes too */
            char *tmp = running[i]->tmp;
            machine_stop(running[i]);
            remove_tree(tmp);
        }
}

void machine_start(struct machine *m, const char *kernel, const char *initrd, const char *tmp,
                   const struct machine_opts *o)
{
    static bool hooked;
    if (!hooked) {
        atexit(stop_all);
        hooked = true;
    }
    memset(m, 0, sizeof *m);
    m->mon = -1;
    m->tmp = xstrdup(tmp);
    m->sock = xasprintf("%s/mon.sock", tmp);
    m->dump = xasprintf("%s/screen.ppm", tmp);
    m->serial = xasprintf("%s/serial.log", tmp);
    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    argv_add(&a, "-m");
    argv_add(&a, o && o->mem ? o->mem : "512M");
    argv_add(&a, "-smp");
    argv_add(&a, env_or("DITTO_CPUS", "1"));
    argv_add(&a, "-no-reboot");
    argv_add(&a, "-kernel");
    argv_add(&a, kernel);
    argv_add(&a, "-initrd");
    argv_add(&a, initrd);
    if (o && o->vga) {
        for (const char *const *v = o->vga; *v; v++) argv_add(&a, *v);
    } else {
        argv_add(&a, "-vga");
        argv_add(&a, "std");
    }
    argv_add(&a, "-display");
    argv_add(&a, "none");
    argv_add(&a, "-serial");
    argv_addf(&a, "file:%s", m->serial);
    argv_add(&a, "-monitor");
    argv_addf(&a, "unix:%s,server,nowait", m->sock);
    for (const char *const *d = o ? o->disks : NULL; d && *d; d++) {
        argv_add(&a, "-drive");
        argv_addf(&a, "file=%s,if=virtio,format=raw,snapshot=on", *d);
    }
    for (const char *const *x = o ? o->extra : NULL; x && *x; x++) argv_add(&a, *x);
    char **argv = argv_get(&a);
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die_errno("fork");
    if (pid == 0) {
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) dup2(null, 0), dup2(null, 1), dup2(null, 2);
        execvp(argv[0], argv);
        _exit(127);
    }
    m->pid = pid;
    for (int i = 0; i < 8; i++)
        if (!running[i]) {
            running[i] = m;
            break;
        }
    struct sockaddr_un sa = {.sun_family = AF_UNIX};
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", m->sock);
    for (int i = 0; i < 100; i++) {
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) die_errno("socket");
        if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0) {
            m->mon = fd;
            break;
        }
        close(fd);
        sleep_s(0.1);
    }
    if (m->mon < 0) die("no QEMU monitor");
    struct timeval tv = {5, 0};
    setsockopt(m->mon, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    free(machine_cmd(m, NULL));
}

/* the monitor's answer up to its prompt */
static char *read_prompt(struct machine *m)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    while (!strstr((char *)b.data, "(qemu)")) {
        char tmp[65536];
        ssize_t n = recv(m->mon, tmp, sizeof tmp, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) die("the QEMU monitor %s", n ? "did not answer within 5 s" : "went away");
        buf_add(&b, tmp, n);
        /* the answer is text */
        for (size_t i = b.len - n; i < b.len; i++)
            if (!b.data[i]) b.data[i] = ' ';
    }
    return (char *)b.data;
}

char *machine_cmd(struct machine *m, const char *c)
{
    if (c) {
        char *line = xasprintf("%s\n", c);
        size_t n = strlen(line);
        for (size_t off = 0; off < n;) {
            ssize_t w = send(m->mon, line + off, n - off, MSG_NOSIGNAL);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) die_errno("the QEMU monitor");
            off += w;
        }
        free(line);
    }
    return read_prompt(m);
}

void machine_cmdf(struct machine *m, const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    free(machine_cmd(m, s));
    free(s);
}

void machine_press(struct machine *m, const char *key)
{
    machine_cmdf(m, "sendkey %s", key);
    sleep_s(0.03);
}

static const char *const keynames[][2] = {
    {" ", "spc"}, {"-", "minus"}, {"=", "equal"}, {".", "dot"}, {",", "comma"}, {"/", "slash"},
    {";", "semicolon"}, {"'", "apostrophe"}, {"\n", "ret"}, {"_", "shift-minus"}, {"~", "shift-grave_accent"},
    {":", "shift-semicolon"}, {"\"", "shift-apostrophe"}, {"?", "shift-slash"}, {"!", "shift-1"},
    {"#", "shift-3"}, {"$", "shift-4"}, {"%", "shift-5"}, {"(", "shift-9"}, {")", "shift-0"},
    {"\\", "backslash"}, {"`", "grave_accent"}, {"*", "shift-8"}, {"+", "shift-equal"}, {"&", "shift-7"},
    {">", "shift-dot"}, {"<", "shift-comma"}, {"|", "shift-backslash"}, {"\b", "backspace"},
    {"^", "shift-6"}, {"@", "shift-2"}, {"[", "bracket_left"}, {"]", "bracket_right"},
};

void machine_type(struct machine *m, const char *text)
{
    for (const char *p = text; *p; p++) {
        const char *k = NULL;
        char one[16];
        for (size_t i = 0; i < sizeof keynames / sizeof keynames[0]; i++)
            if (keynames[i][0][0] == *p) k = keynames[i][1];
        if (!k && ((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z'))) {
            one[0] = *p, one[1] = 0;
            k = one;
        } else if (!k && *p >= 'A' && *p <= 'Z') {
            snprintf(one, sizeof one, "shift-%c", *p - 'A' + 'a');
            k = one;
        }
        if (!k) die("no key for %s", py_repr((char[]){*p, 0}));
        machine_press(m, k);
    }
}

struct lines machine_screen(struct machine *m, const struct glyphs *g)
{
    unlink(m->dump);
    machine_cmdf(m, "screendump %s", m->dump);
    for (int i = 0; i < 50; i++) {
        struct stat st;
        if (stat(m->dump, &st) == 0 && st.st_size > 0) break;
        sleep_s(0.05);
    }
    sleep_s(0.1);
    return screen_text(m->dump, g);
}

struct lines machine_wait_for(struct machine *m, const struct glyphs *g, lines_pred pred, const void *ctx,
                              double timeout)
{
    double end = now() + timeout;
    struct lines l = {0};
    while (now() < end) {
        lines_free(&l);
        l = machine_screen(m, g);
        if (pred(&l, ctx)) return l;
        sleep_s(0.3);
    }
    return l;
}

bool pred_prefix(const struct lines *l, const void *ctx) { return lines_any_prefix(l, ctx); }
bool pred_line(const struct lines *l, const void *ctx) { return lines_has(l, ctx); }
bool pred_holds(const struct lines *l, const void *ctx) { return lines_any_has(l, ctx); }

char *machine_serial(struct machine *m)
{
    size_t n;
    char *s = (char *)try_read_file(m->serial, &n);
    if (!s) return xstrdup("");
    for (size_t i = 0; i < n; i++)
        if (!s[i]) s[i] = ' ';
    return s;
}

bool machine_pixels(struct machine *m, struct image *im, size_t min)
{
    machine_cmdf(m, "screendump %s", m->dump);
    for (int i = 0; i < 50; i++) {
        struct stat st;
        if (stat(m->dump, &st) == 0 && (size_t)st.st_size >= (min ? min : 1)) break;
        sleep_s(0.05);
    }
    sleep_s(0.1);
    return read_ppm(m->dump, im);
}

void machine_stop(struct machine *m)
{
    for (int i = 0; i < 8; i++)
        if (running[i] == m) running[i] = NULL;
    if (m->mon >= 0) close(m->mon);
    m->mon = -1;
    if (m->pid > 0) {
        kill(m->pid, SIGKILL);
        while (waitpid(m->pid, NULL, 0) < 0 && errno == EINTR)
            ;
    }
    m->pid = 0;
}

/* ---- the window system's pointer ---- */

#define STEP 5                  /* below the server's acceleration threshold */

bool pointer_where(struct machine *m, int *x, int *y)
{
    char *s = machine_serial(m);
    char *at = NULL;
    for (char *p = s; (p = strstr(p, "dwin: pointer ")); p++) at = p;
    bool ok = at && sscanf(at + 14, "%d %d", x, y) == 2;
    free(s);
    return ok;
}

void pointer_to(struct machine *m, int x, int y)
{
    for (int i = 0; i < 2000; i++) {
        int nx, ny;
        if (!pointer_where(m, &nx, &ny)) {
            machine_cmdf(m, "mouse_move 1 0");
            sleep_s(0.1);
            continue;
        }
        if (nx == x && ny == y) return;
        int dx = x - nx, dy = y - ny;
        /* one count at a time when it does not settle (a pointer sped up
           or slowed down in Settings jumps past the target) */
        int step = i < 300 ? STEP : 1;
        dx = dx < -step ? -step : dx > step ? step : dx;
        dy = dy < -step ? -step : dy > step ? step : dy;
        machine_cmdf(m, "mouse_move %d %d", dx, dy);
        sleep_s(0.025);
    }
    int nx = -1, ny = -1;
    if (pointer_where(m, &nx, &ny)) die("pointer stuck at (%d, %d), wanted (%d, %d)", nx, ny, x, y);
    die("pointer stuck at None, wanted (%d, %d)", x, y);
}

void pointer_click(struct machine *m, int x, int y, int button)
{
    pointer_to(m, x, y);
    machine_cmdf(m, "mouse_button %d", button);
    sleep_s(0.15);
    machine_cmdf(m, "mouse_button 0");
    sleep_s(0.4);
}

void pointer_drag(struct machine *m, int x0, int y0, int x1, int y1)
{
    pointer_to(m, x0, y0);
    machine_cmdf(m, "mouse_button 1");
    sleep_s(0.15);
    pointer_to(m, x1, y1);
    sleep_s(0.15);
    machine_cmdf(m, "mouse_button 0");
    sleep_s(0.6);
}

bool desk_pixels(struct machine *m, struct image *im) { return machine_pixels(m, im, (size_t)WIN_W * WIN_H * 3); }

char *grep_tail_lines(const char *text, const char *a, const char *b, size_t n)
{
    struct lines l = {0};
    char *copy = xstrdup(text);
    for (char *line = copy, *next; line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) *next++ = 0;
        if (strstr(line, a) || (b && strstr(line, b))) lines_add(&l, line);
    }
    char *s = lines_tail(&l, n);
    lines_free(&l);
    free(copy);
    return s;
}

/* ---- PNG, through zlib ---- */

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

bool read_png(const char *path, struct image *im)
{
    memset(im, 0, sizeof *im);
    size_t len;
    uint8_t *d = try_read_file(path, &len);
    if (!d || len < 8 || memcmp(d, "\x89PNG\r\n\x1a\n", 8)) {
        free(d);
        return false;
    }
    uint32_t w = 0, h = 0;
    int depth = 0, type = 0, interlace = 0;
    uint8_t palette[768] = {0};
    struct buf z = {0};
    for (size_t p = 8; p + 12 <= len;) {
        uint32_t n = be32(d + p);
        const uint8_t *t = d + p + 4, *c = d + p + 8;
        if (p + 12 + (uint64_t)n > len) break;
        if (!memcmp(t, "IHDR", 4) && n >= 13) {
            w = be32(c), h = be32(c + 4), depth = c[8], type = c[9], interlace = c[12];
        } else if (!memcmp(t, "PLTE", 4)) {
            memcpy(palette, c, n < 768 ? n : 768);
        } else if (!memcmp(t, "IDAT", 4)) {
            buf_add(&z, c, n);
        } else if (!memcmp(t, "IEND", 4)) {
            break;
        }
        p += 12 + n;
    }
    free(d);
    int channels = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : type == 6 ? 4 : 0;
    if (!w || !h || !channels || (depth != 8 && !(depth == 16 && type != 3)) || interlace || w > 65536 || h > 65536) {
        buf_free(&z);
        return false;
    }
    size_t bpp = channels * depth / 8, stride = (size_t)w * bpp, raw_len = (stride + 1) * h;
    uint8_t *raw = xmalloc(raw_len);
    uLongf got = raw_len;
    if (uncompress(raw, &got, z.data, z.len) != Z_OK || got != raw_len) {
        free(raw);
        buf_free(&z);
        return false;
    }
    buf_free(&z);
    /* undo the filters */
    uint8_t *prev = xcalloc(stride, 1), *cur;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t f = raw[y * (stride + 1)];
        cur = raw + y * (stride + 1) + 1;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= bpp ? cur[x - bpp] : 0, b = prev[x], c = x >= bpp ? prev[x - bpp] : 0;
            switch (f) {
            case 1: cur[x] += a; break;
            case 2: cur[x] += b; break;
            case 3: cur[x] += (a + b) / 2; break;
            case 4: cur[x] += paeth(a, b, c); break;
            }
        }
        memcpy(prev, cur, stride);
    }
    free(prev);
    im->w = w, im->h = h;
    im->mem = im->rgb = xmalloc((size_t)w * h * 3);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *s = raw + y * (stride + 1) + 1 + x * bpp;
            uint8_t *o = im->rgb + ((size_t)y * w + x) * 3;
            int k = depth / 8;          /* the high byte of a 16-bit sample */
            if (type == 3) {
                memcpy(o, palette + 3 * s[0], 3);
            } else if (channels <= 2) {
                o[0] = o[1] = o[2] = s[0];
            } else {
                o[0] = s[0], o[1] = s[k], o[2] = s[2 * k];
            }
        }
    free(raw);
    return true;
}

static void png_chunk(struct buf *b, const char *type, const uint8_t *data, size_t n)
{
    uint8_t h[8] = {n >> 24, n >> 16, n >> 8, n, type[0], type[1], type[2], type[3]};
    buf_add(b, h, 8);
    buf_add(b, data, n);
    uLong crc = crc32(0, h + 4, 4);
    crc = crc32(crc, data, n);
    uint8_t c[4] = {crc >> 24, crc >> 16, crc >> 8, crc};
    buf_add(b, c, 4);
}

void write_png(const char *path, int w, int h, const uint8_t *rgb)
{
    size_t stride = (size_t)w * 3;
    uint8_t *raw = xmalloc((stride + 1) * h), *trial = xmalloc(stride);
    /* each row with the filter that leaves the smallest sum, as PNG
       encoders usually choose */
    for (int y = 0; y < h; y++) {
        const uint8_t *cur = rgb + y * stride, *prev = y ? rgb + (y - 1) * stride : NULL;
        long best = -1;
        for (int f = 0; f < 5; f++) {
            long sum = 0;
            for (size_t x = 0; x < stride; x++) {
                int a = x >= 3 ? cur[x - 3] : 0, b = prev ? prev[x] : 0, c = prev && x >= 3 ? prev[x - 3] : 0;
                int p = f == 0 ? 0 : f == 1 ? a : f == 2 ? b : f == 3 ? (a + b) / 2 : paeth(a, b, c);
                trial[x] = cur[x] - p;
                sum += trial[x] < 128 ? trial[x] : 256 - trial[x];
            }
            if (best < 0 || sum < best) {
                best = sum;
                raw[y * (stride + 1)] = f;
                memcpy(raw + y * (stride + 1) + 1, trial, stride);
            }
        }
    }
    free(trial);
    uLongf zl = compressBound((stride + 1) * h);
    uint8_t *z = xmalloc(zl);
    if (compress2(z, &zl, raw, (stride + 1) * h, 9) != Z_OK) die("%s: zlib could not compress", path);
    free(raw);
    struct buf b = {0};
    buf_add(&b, "\x89PNG\r\n\x1a\n", 8);
    uint8_t ihdr[13] = {w >> 24, w >> 16, w >> 8, w, h >> 24, h >> 16, h >> 8, h, 8, 2, 0, 0, 0};
    png_chunk(&b, "IHDR", ihdr, 13);
    png_chunk(&b, "IDAT", z, zl);
    png_chunk(&b, "IEND", NULL, 0);
    free(z);
    write_file(path, b.data, b.len);
    buf_free(&b);
}

/* ---- sound recorded by QEMU's wav audio backend ---- */

struct loudness wav_loudness(const char *path)
{
    struct loudness r = {0, 0, 0};
    size_t len;
    uint8_t *d = try_read_file(path, &len);
    if (!d) return r;
    if (len <= 44) {
        free(d);
        return r;
    }
    /* QEMU's header is always 44 bytes; it writes the sizes into it when
       it closes the file, so a QEMU that was killed leaves them 0 and the
       samples run to the end of the file. */
    unsigned ch = get16(d + 22), rate = get32(d + 24), bits = get16(d + 34);
    if (memcmp(d, "RIFF", 4) || bits != 16 || !ch || !rate) {
        free(d);
        return r;
    }
    size_t body = len - 44, size = get32(d + 40);
    if (size && size < body) body = size;
    size_t count = body / 2;
    const uint8_t *s = d + 44;
    double window = 0.01;
    size_t n = (size_t)(rate * window);
    n = (n ? n : 1) * ch;
    size_t whole = count / n, loud = 0;
    for (size_t w = 0; w < whole; w++) {
        double sum = 0;
        for (size_t i = w * n; i < (w + 1) * n; i++) {
            double v = (int16_t)get16(s + 2 * i);
            sum += v * v;
        }
        double rms = sqrt(sum / n) / 32768;
        loud += rms > 0.01;
        if (rms > r.peak) r.peak = rms;
    }
    r.secs = (double)count / ch / rate;
    r.loud = loud * window;
    free(d);
    return r;
}

void wav_card(struct argv *a, const char *path)
{
    argv_add(a, "-audiodev");
    argv_addf(a, "wav,id=snd0,path=%s", path);
    argv_add(a, "-device");
    argv_add(a, "AC97,audiodev=snd0");
}

/* ---- sets of colours ---- */

int colours_add(struct colours *c, struct rgb v)
{
    if (!c->bits) c->bits = xcalloc(1 << 21, 1);
    uint32_t k = (uint32_t)(v.r & 255) << 16 | (v.g & 255) << 8 | (v.b & 255);
    if (!(c->bits[k >> 3] & 1 << (k & 7))) {
        c->bits[k >> 3] |= 1 << (k & 7);
        c->n++;
    }
    return c->n;
}

void colours_free(struct colours *c)
{
    free(c->bits);
    c->bits = NULL;
    c->n = 0;
}

char *last_lines(const char *text, size_t n)
{
    struct lines l = {0};
    char *copy = xstrdup(text ? text : "");
    for (char *line = copy, *next; line && *line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) {
            if (*next == '\r' && next[1] == '\n') *next++ = 0;
            *next++ = 0;
        }
        lines_add(&l, line);
    }
    char *s = lines_tail(&l, n);
    lines_free(&l);
    free(copy);
    return s;
}

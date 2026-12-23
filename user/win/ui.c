/*
 * ui.c: pieces the desktop apps share (see ui.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "ui.h"
#include "../settings/settings.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CLIP_PATH "/tmp/.dwin-clipboard"

/* ---- the theme ---- */

/* The light look by default; ui_theme_load() runs before main(). */
struct ui_palette ui_pal = {
    0xffffff, 0xf3f4f6, 0xe5e7eb, 0x111827, 0x6b7280, 0x2563eb, 0xdbeafe, 0xeef2f7, 0xdc2626,
    0xd1d5db, 0x9ca3af, 0x93c5fd, false,
};

uint32_t ui_accent_rgb(const char *name, bool light)
{
    static const struct { const char *name; uint32_t c, hi; } acc[] = {
        { "blue", 0x2563eb, 0x60a5fa }, { "violet", 0x7c3aed, 0xa78bfa }, { "green", 0x059669, 0x34d399 },
        { "orange", 0xea580c, 0xfb923c }, { "pink", 0xdb2777, 0xf472b6 }, { "teal", 0x0d9488, 0x2dd4bf },
    };
    for (size_t i = 0; i < sizeof acc / sizeof acc[0]; i++)
        if (name && !strcmp(name, acc[i].name)) return light ? acc[i].hi : acc[i].c;
    return light ? acc[0].hi : acc[0].c;
}

/* a mixed with b, k of 256 parts b */
static uint32_t mix(uint32_t a, uint32_t b, int k)
{
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) {
        int x = (int)(a >> s & 255), y = (int)(b >> s & 255);
        o |= (uint32_t)(x + (y - x) * k / 256) << s;
    }
    return o;
}

void ui_theme_load(void)
{
    char theme[32], accent[32];
    st_get("display.theme", theme, sizeof theme);
    st_get("display.accent", accent, sizeof accent);
    if (!strcmp(theme, "dark")) {
        uint32_t a = ui_accent_rgb(accent, true);
        ui_pal = (struct ui_palette){ 0x1e2127, 0x262a31, 0x363b44, 0xe6e9ef, 0x9aa1ab, a, mix(0x1e2127, a, 70),
                                      0x2a2f37, 0xf87171, 0x454b56, 0x6b7280, mix(0x1e2127, a, 140), true };
    } else {
        uint32_t a = ui_accent_rgb(accent, false);
        ui_pal = (struct ui_palette){ 0xffffff, 0xf3f4f6, 0xe5e7eb, 0x111827, 0x6b7280, a, mix(0xffffff, a, 40),
                                      0xeef2f7, 0xdc2626, 0xd1d5db, 0x9ca3af, mix(0xffffff, a, 110), false };
        if (!strcmp(accent, "blue") || !accent[0]) { ui_pal.select = 0xdbeafe; ui_pal.accent_line = 0x93c5fd; }
    }
}

__attribute__((constructor)) static void ui_theme_init(void) { ui_theme_load(); }

void ui_button(surface *s, rect r, const char *label, bool on, bool enabled)
{
    uint32_t bg = on ? 0xFF000000 | UI_SELECT : 0xFF000000 | UI_BG;
    fill_round(s, r, 6, bg, CORNERS_ALL);
    frame_round(s, r, 6, 0xFF000000 | (on ? ui_pal.accent_line : ui_pal.border), CORNERS_ALL);
    int w = text_width(label);
    draw_text(s, r.x + (r.w - w) / 2, r.y + (r.h - FONT_H) / 2, label,
              !enabled ? ui_pal.disabled : on ? UI_ACCENT : UI_TEXT, r);
}

void ui_scrollbar(surface *s, rect r, int total, int shown, int first)
{
    if (total <= shown || total <= 0) return;
    int track = r.h - 4;
    int h = track * shown / total;
    if (h < 24) h = 24;
    int y = r.y + 2 + (int)((long long)(track - h) * first / (total - shown));
    fill_round(s, mkrect(r.x + r.w - 8, y, 5, h), 2, 0xFF9ca3af, CORNERS_ALL);
}

/* ---- utf-8 ---- */

int ui_prev_char(const char *s, int i)
{
    if (i <= 0) return 0;
    do i--; while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80);
    return i;
}

int ui_next_char(const char *s, int len, int i)
{
    if (i >= len) return len;
    do i++; while (i < len && ((unsigned char)s[i] & 0xC0) == 0x80);
    return i;
}

int ui_put_utf8(char *o, uint32_t c)
{
    if (c < 0x80) { o[0] = (char)c; o[1] = 0; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 63)); o[2] = 0; return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12);
        o[1] = (char)(0x80 | ((c >> 6) & 63));
        o[2] = (char)(0x80 | (c & 63));
        o[3] = 0;
        return 3;
    }
    o[0] = (char)(0xF0 | c >> 18);
    o[1] = (char)(0x80 | ((c >> 12) & 63));
    o[2] = (char)(0x80 | ((c >> 6) & 63));
    o[3] = (char)(0x80 | (c & 63));
    o[4] = 0;
    return 4;
}

/* ---- the field ---- */

void ui_field_set(ui_field *f, const char *text)
{
    snprintf(f->s, sizeof f->s, "%s", text);
    f->len = (int)strlen(f->s);
    f->cur = f->len;
    f->sel = f->len ? 0 : -1;
    f->pre = 0;
    f->scroll = 0;
}

static bool has_sel(const ui_field *f) { return f->sel >= 0 && f->sel != f->cur; }

static void cut_sel(ui_field *f)
{
    if (!has_sel(f)) { f->sel = -1; return; }
    int a = f->sel < f->cur ? f->sel : f->cur, b = f->sel < f->cur ? f->cur : f->sel;
    memmove(f->s + a, f->s + b, (size_t)(f->len - b + 1));
    f->len -= b - a;
    f->cur = a;
    f->sel = -1;
}

static void insert(ui_field *f, const char *t, int n)
{
    cut_sel(f);
    /* only what fits, and whole characters; no newlines in one line */
    int k = 0;
    while (k < n && f->len + k + 1 < (int)sizeof f->s) k = ui_next_char(t, n, k);
    if (f->len + k + 1 > (int)sizeof f->s) k = ui_prev_char(t, k);
    memmove(f->s + f->cur + k, f->s + f->cur, (size_t)(f->len - f->cur + 1));
    for (int i = 0; i < k; i++) f->s[f->cur + i] = (t[i] == '\n' || t[i] == '\r' || t[i] == '\t') ? ' ' : t[i];
    f->len += k;
    f->cur += k;
}

bool ui_field_key(ui_field *f, const struct dw_ev_key *k)
{
    if (!k->down) return false;
    bool shift = k->mods & DW_MOD_SHIFT, ctrl = k->mods & DW_MOD_CTRL;
    int old = f->cur;
    switch (k->code) {
    case KEY_LEFT: case KEY_RIGHT: case KEY_HOME: case KEY_END:
        if (shift && f->sel < 0) f->sel = f->cur;
        if (!shift && has_sel(f) && (k->code == KEY_LEFT || k->code == KEY_RIGHT)) {
            int a = f->sel < f->cur ? f->sel : f->cur, b = f->sel < f->cur ? f->cur : f->sel;
            f->cur = k->code == KEY_LEFT ? a : b;
            f->sel = -1;
            return true;
        }
        if (k->code == KEY_LEFT) f->cur = ui_prev_char(f->s, f->cur);
        else if (k->code == KEY_RIGHT) f->cur = ui_next_char(f->s, f->len, f->cur);
        else if (k->code == KEY_HOME) f->cur = 0;
        else f->cur = f->len;
        if (!shift) f->sel = -1;
        (void)old;
        return true;
    case KEY_BACKSPACE:
        if (has_sel(f)) cut_sel(f);
        else if (f->cur > 0) {
            f->sel = ui_prev_char(f->s, f->cur);
            cut_sel(f);
        }
        return true;
    case KEY_DELETE:
        if (has_sel(f)) cut_sel(f);
        else if (f->cur < f->len) {
            f->sel = ui_next_char(f->s, f->len, f->cur);
            cut_sel(f);
        }
        return true;
    case KEY_ENTER: case KEY_KPENTER: case KEY_ESC: case KEY_TAB: case KEY_UP: case KEY_DOWN:
    case KEY_PAGEUP: case KEY_PAGEDOWN:
        return false;
    }
    if (ctrl) {
        char c = k->text[0] | 0x20;
        if (c == 'a') { f->sel = 0; f->cur = f->len; return true; }
        if ((c == 'c' || c == 'x') && has_sel(f)) {
            int a = f->sel < f->cur ? f->sel : f->cur, b = f->sel < f->cur ? f->cur : f->sel;
            ui_clip_set("text", f->s + a, (size_t)(b - a));
            if (c == 'x') cut_sel(f);
            return true;
        }
        if (c == 'v') {
            size_t n;
            char *t = ui_clip_get("text", &n);
            if (t) { insert(f, t, (int)n); free(t); }
            return true;
        }
        return false;
    }
    unsigned char c0 = (unsigned char)k->text[0];
    if (c0 >= 0x20 && c0 != 0x7f) {
        insert(f, k->text, (int)strlen(k->text));
        return true;
    }
    return false;
}

void ui_field_preedit(ui_field *f, uint32_t cp)
{
    if (cp && has_sel(f)) cut_sel(f);
    f->pre = cp;
}

void ui_field_draw(surface *s, rect r, ui_field *f, bool focused)
{
    fill_round(s, r, 6, 0xFF000000 | UI_BG, CORNERS_ALL);
    frame_round(s, r, 6, 0xFF000000 | (focused ? UI_ACCENT : ui_pal.border), CORNERS_ALL);
    rect in = mkrect(r.x + 8, r.y + 1, r.w - 16, r.h - 2);
    char pre[8] = { 0 };
    if (f->pre) ui_put_utf8(pre, f->pre);
    /* the text with the syllable being typed put in at the cursor */
    char buf[UI_FIELD_MAX + 8];
    memcpy(buf, f->s, (size_t)f->cur);
    int pl = (int)strlen(pre);
    memcpy(buf + f->cur, pre, (size_t)pl);
    memcpy(buf + f->cur + pl, f->s + f->cur, (size_t)(f->len - f->cur + 1));
    char head[UI_FIELD_MAX + 8];
    memcpy(head, buf, (size_t)(f->cur + pl));
    head[f->cur + pl] = 0;
    int cx = text_width(head);
    if (cx - f->scroll > in.w - 2) f->scroll = cx - in.w + 2;
    if (cx - f->scroll < 0) f->scroll = cx;
    int x0 = in.x - f->scroll, ty = r.y + (r.h - FONT_H) / 2;
    if (has_sel(f)) {
        int a = f->sel < f->cur ? f->sel : f->cur, b = f->sel < f->cur ? f->cur : f->sel;
        char t[UI_FIELD_MAX];
        memcpy(t, f->s, (size_t)a);
        t[a] = 0;
        int xa = text_width(t);
        memcpy(t, f->s, (size_t)b);
        t[b] = 0;
        int xb = text_width(t);
        if (b > f->cur) xa += text_width(pre), xb += text_width(pre);
        fill(s, rect_and(mkrect(x0 + xa, ty - 1, xb - xa, FONT_H + 2), in), UI_SELECT);
    }
    draw_text(s, x0, ty, buf, UI_TEXT, in);
    if (f->pre) {
        int pw = text_width(pre);
        hline(s, x0 + cx - pw, ty + FONT_H, pw, UI_ACCENT);
    }
    if (focused) fill(s, rect_and(mkrect(x0 + cx, ty - 1, 2, FONT_H + 2), in), UI_ACCENT);
}

void ui_field_click(ui_field *f, rect r, int x)
{
    int want = x - (r.x + 8) + f->scroll;
    char t[UI_FIELD_MAX];
    int best = 0;
    for (int i = 0; i <= f->len; i = ui_next_char(f->s, f->len, i)) {
        memcpy(t, f->s, (size_t)i);
        t[i] = 0;
        int w = text_width(t);
        if (w > want) {
            /* nearer to this edge or the last one? */
            int pw = best;
            memcpy(t, f->s, (size_t)pw);
            t[pw] = 0;
            if (want - text_width(t) > w - want) best = i;
            break;
        }
        best = i;
        if (i == f->len) break;
    }
    f->cur = best;
    f->sel = -1;
}

/* ---- the clipboard ---- */

bool ui_clip_set(const char *kind, const char *data, size_t len)
{
    char tmp[64];
    snprintf(tmp, sizeof tmp, CLIP_PATH ".%d", (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = dprintf(fd, "%s\n", kind) > 0;
    for (size_t o = 0; ok && o < len;) {
        ssize_t w = write(fd, data + o, len - o);
        if (w <= 0) ok = false;
        else o += (size_t)w;
    }
    if (close(fd) < 0) ok = false;
    if (ok && rename(tmp, CLIP_PATH) < 0) ok = false;
    if (!ok) unlink(tmp);
    return ok;
}

char *ui_clip_get(const char *kind, size_t *len)
{
    int fd = open(CLIP_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap);
    for (;;) {
        if (!b) { close(fd); return NULL; }
        ssize_t r = read(fd, b + n, cap - n - 1);
        if (r <= 0) break;
        n += (size_t)r;
        if (cap - n < 2) b = realloc(b, cap *= 2);
    }
    close(fd);
    if (!b) return NULL;
    b[n] = 0;
    char *nl = memchr(b, '\n', n);
    size_t kl = strlen(kind);
    if (!nl || (size_t)(nl - b) != kl || memcmp(b, kind, kl)) { free(b); return NULL; }
    size_t dl = n - kl - 1;
    memmove(b, nl + 1, dl + 1);
    if (len) *len = dl;
    return b;
}

/* ---- programs ---- */

bool ui_spawn(const char *dir, const char *const argv[])
{
    /* A pipe that closes when the program starts: if exec fails, the
     * child writes errno into it instead. */
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return false;
    pid_t p = fork();
    if (p < 0) { close(pfd[0]); close(pfd[1]); return false; }
    if (p == 0) {
        /* A grandchild, so the program is nobody's zombie here. */
        if (fork() != 0) _exit(0);
        setsid();
        if (dir && chdir(dir) < 0) _exit(126);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        for (int fd = 3; fd < 64; fd++)
            if (fd != pfd[1]) close(fd);
        execvp(argv[0], (char *const *)argv);
        int e = errno;
        if (write(pfd[1], &e, sizeof e) < 0) _exit(126);
        _exit(127);
    }
    close(pfd[1]);
    waitpid(p, NULL, 0);
    int e = 0;
    ssize_t n;
    do n = read(pfd[0], &e, sizeof e); while (n < 0 && errno == EINTR);
    close(pfd[0]);
    if (n == (ssize_t)sizeof e) { errno = e; return false; }
    return true;
}

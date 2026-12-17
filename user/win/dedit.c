/*
 * dedit: the text editor.
 *
 * Opens UTF-8 text (Korean included, typed with the window system's
 * Hangul input, the syllable being typed shown where it goes), with line
 * numbers, selection with the mouse or Shift, the clipboard shared with
 * the other programs, undo and redo, find and replace, going to a line,
 * and saving that keeps the file's \r\n or \n and its permissions.  The
 * text itself lives in textbuf.c, which the tests check on their own.
 *
 *   Ctrl+N new window   Ctrl+O open     Ctrl+S save    Ctrl+Shift+S save as
 *   Ctrl+Z undo         Ctrl+Y redo     Ctrl+F find    Ctrl+H replace
 *   F3 / Shift+F3 next / previous match                Ctrl+G go to line
 *   Ctrl+A / C / X / V  (C and X with nothing selected take the whole line)
 *   Tab / Shift+Tab indent or unindent the selected lines
 *
 * usage: dedit [FILE]
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"
#include "textbuf.h"
#include "ui.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define BAR    40               /* the tool bar */
#define STATUS 26               /* the status line at the bottom */
#define PROMPT 44               /* the find/replace/... bar above it */
#define LH     20               /* a line of text */
#define TABW   32               /* a tab stop: four narrow characters */
#define MAX_FILE (64 << 20)

static dw_window *win;
static tbuf tb;
static tpos cur, anchor;        /* the cursor, and the selection's other end */
static bool selecting;          /* anchor means something */
static int goal_x = -1;         /* for up and down: the x to come back to */
static int top, hscroll;        /* first line shown, pixels scrolled sideways */
static uint32_t pre;            /* the Hangul syllable being typed */
static char path[PATH_MAX];     /* "" for a new text */
static char message[256];
static bool message_bad;
static bool typing;             /* the last edit was typing: join its undo step */
static bool dragging;
static bool shift_held;        /* for Shift+click */
static bool follow = true;     /* scroll to the cursor when drawing */
static long long last_click_ms;
static tpos last_click;

enum { P_NONE, P_FIND, P_REPLACE, P_OPEN, P_SAVEAS, P_GOTO, P_CLOSE };
static int prompt;
static ui_field f_find, f_with, f_path;
static int pfocus;              /* in P_REPLACE: 0 the find field, 1 the other */
static bool icase = true;
static bool close_after_save;

/* ---- layout ---- */

static int prompt_h(void) { return prompt ? PROMPT : 0; }

static int gutter_w(void)
{
    int digits = 1;
    for (int n = tb.n; n >= 10; n /= 10) digits++;
    if (digits < 3) digits = 3;
    return digits * 8 + 20;
}

static rect text_area(void)
{
    int g = gutter_w();
    return mkrect(g, BAR, win->pic.w - g, win->pic.h - BAR - STATUS - prompt_h());
}

static int rows(void)
{
    int r = text_area().h / LH;
    return r < 1 ? 1 : r;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- where characters are ---- */

static int char_w(uint32_t cp, int x)
{
    if (cp == '\t') return TABW - x % TABW;
    int w = 8;
    if (!font_glyph(cp, &w) && !font_glyph(0xFFFD, &w)) w = 8;
    return w;
}

/* x of the byte offset col in line i, from the text's left edge */
static int xpos(int i, int col)
{
    const tline *l = &tb.l[i];
    int x = 0;
    for (int c = 0; c < col && c < l->len;) {
        uint32_t cp;
        c += utf8_next(l->s + c, &cp);
        x += char_w(cp, x);
    }
    return x;
}

/* the byte offset in line i nearest to x */
static int col_at(int i, int x)
{
    const tline *l = &tb.l[i];
    int px = 0;
    for (int c = 0; c < l->len;) {
        uint32_t cp;
        int n = utf8_next(l->s + c, &cp);
        int w = char_w(cp, px);
        if (x < px + w / 2) return c;
        px += w;
        c += n;
    }
    return l->len;
}

static tpos pos_at(int mx, int my)
{
    rect a = text_area();
    int i = top + (my - a.y) / LH;
    if (my < a.y) i = top - 1;
    if (i < 0) return (tpos){ 0, 0 };
    if (i >= tb.n) return tb_end(&tb);
    return (tpos){ i, col_at(i, mx - a.x - 6 + hscroll) };
}

/* ---- the selection ---- */

static bool has_sel(void) { return selecting && tpos_cmp(anchor, cur) != 0; }

static void sel_range(tpos *a, tpos *e)
{
    if (tpos_cmp(anchor, cur) < 0) { *a = anchor; *e = cur; }
    else { *a = cur; *e = anchor; }
}

static void delete_sel(void)
{
    tpos a, e;
    sel_range(&a, &e);
    tb_delete(&tb, a, e);
    cur = a;
    selecting = false;
}

static void say(bool bad, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(bool bad, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    message_bad = bad;
}

/* ---- keeping the cursor in view ---- */

static void reveal(void)
{
    int r = rows();
    if (!follow) {
        if (top > tb.n - 1) top = tb.n - 1;
        if (top < 0) top = 0;
        return;
    }
    if (cur.line < top) top = cur.line;
    if (cur.line >= top + r) top = cur.line - r + 1;
    if (top > tb.n - 1) top = tb.n - 1;
    if (top < 0) top = 0;
    rect a = text_area();
    int x = xpos(cur.line, cur.col) + (pre ? 16 : 0);
    int room = a.w - 16;
    if (x - hscroll > room) hscroll = x - room + 40;
    if (x - hscroll < 0) hscroll = x > 40 ? x - 40 : 0;
}

/* ---- drawing ---- */

static void update_title(void)
{
    char t[DW_TITLE_MAX];
    const char *name = path[0] ? (strrchr(path, '/') ? strrchr(path, '/') + 1 : path) : "제목 없음";
    snprintf(t, sizeof t, "%s%.60s — 텍스트 편집기", tb_modified(&tb) ? "● " : "", name);
    dw_set_title(win, t);
}

static rect tool_button(int i)
{
    static const int x0[] = { 8, 68, 128, 200, 280, 344 };
    static const int w[] = { 56, 56, 56, 76, 60, 56 };
    return mkrect(x0[i], 7, w[i], 26);
}
static const char *const tool_label[] = { "새 창", "열기", "저장", "되돌리기", "다시", "찾기" };
#define NTOOLS 6

static void draw_toolbar(surface *s)
{
    fill(s, mkrect(0, 0, s->w, BAR), UI_PANEL);
    hline(s, 0, BAR - 1, s->w, UI_LINE);
    for (int i = 0; i < NTOOLS; i++) {
        bool en = i == 3 ? tb_can_undo(&tb) : i == 4 ? tb_can_redo(&tb) : true;
        ui_button(s, tool_button(i), tool_label[i], (i == 5 && (prompt == P_FIND || prompt == P_REPLACE)), en);
    }
    vline(s, 192, 10, 20, UI_LINE);
    vline(s, 336, 10, 20, UI_LINE);
}

static void draw_line(surface *s, rect a, int i, int y, tpos sa, tpos se, bool sel)
{
    const tline *l = &tb.l[i];
    int x0 = a.x + 6 - hscroll;
    /* the selection behind the text */
    if (sel && i >= sa.line && i <= se.line) {
        int xa = i == sa.line ? xpos(i, sa.col) : 0;
        int xb = i == se.line ? xpos(i, se.col) : xpos(i, l->len) + 8;
        fill(s, rect_and(mkrect(x0 + xa, y, xb - xa, LH), a), UI_SELECT);
    }
    int x = 0, ty = y + (LH - FONT_H) / 2;
    bool here = i == cur.line;
    for (int c = 0; c <= l->len;) {
        if (here && c == cur.col && pre) {
            draw_char(s, x0 + x, ty, pre, UI_TEXT, 0xFF000000, a);
            hline(s, x0 + x, ty + FONT_H, 16, UI_ACCENT);
            x += 16;
        }
        if (c == l->len) break;
        uint32_t cp;
        c += utf8_next(l->s + c, &cp);
        int w = char_w(cp, x);
        if (x0 + x > a.x + a.w) break;
        if (cp != '\t' && cp != ' ' && x0 + x + w >= a.x)
            draw_char(s, x0 + x, ty, cp < 0x20 ? 0x2400 + cp : cp, UI_TEXT, 0xFF000000, a);
        x += w;
    }
}

static void draw_prompt(surface *s)
{
    if (!prompt) return;
    int y = s->h - STATUS - PROMPT;
    fill(s, mkrect(0, y, s->w, PROMPT), UI_PANEL);
    hline(s, 0, y, s->w, UI_LINE);
    rect all = surface_rect(s);
    int ty = y + (PROMPT - FONT_H) / 2;
    switch (prompt) {
    case P_FIND: case P_REPLACE: {
        int fw = prompt == P_FIND ? 300 : 220;
        draw_text(s, 10, ty, "찾기", UI_MUTED, all);
        ui_field_draw(s, mkrect(50, y + 8, fw, 28), &f_find, pfocus == 0);
        int x = 50 + fw + 10;
        if (prompt == P_REPLACE) {
            draw_text(s, x, ty, "바꿀 말", UI_MUTED, all);
            ui_field_draw(s, mkrect(x + 60, y + 8, fw, 28), &f_with, pfocus == 1);
            x += 60 + fw + 10;
            ui_button(s, mkrect(x, y + 9, 64, 26), "바꾸기", false, true);
            ui_button(s, mkrect(x + 70, y + 9, 84, 26), "모두 바꾸기", false, true);
            x += 160;
        } else {
            ui_button(s, mkrect(x, y + 9, 52, 26), "이전", false, true);
            ui_button(s, mkrect(x + 58, y + 9, 52, 26), "다음", false, true);
            x += 116;
        }
        ui_button(s, mkrect(x, y + 9, 36, 26), "Aa", !icase, true);
        break;
    }
    case P_OPEN: case P_SAVEAS: case P_GOTO: {
        const char *label = prompt == P_OPEN ? "열 파일" : prompt == P_SAVEAS ? "저장할 곳" : "갈 줄";
        draw_text(s, 10, ty, label, UI_MUTED, all);
        int w = prompt == P_GOTO ? 120 : s->w - 100 - 90;
        ui_field_draw(s, mkrect(90, y + 8, w, 28), &f_path, true);
        draw_text(s, 90 + w + 10, ty, "Enter", UI_MUTED, all);
        break;
    }
    case P_CLOSE:
        draw_text(s, 10, ty, "바꾼 내용을 저장할까요?", UI_TEXT, all);
        ui_button(s, mkrect(220, y + 9, 64, 26), "저장", true, true);
        ui_button(s, mkrect(290, y + 9, 90, 26), "저장 안 함", false, true);
        ui_button(s, mkrect(386, y + 9, 56, 26), "취소", false, true);
        break;
    }
}

static void draw_status(surface *s)
{
    int y = s->h - STATUS;
    fill(s, mkrect(0, y, s->w, STATUS), UI_PANEL);
    hline(s, 0, y, s->w, UI_LINE);
    char right[128];
    int chars = 0;
    for (int c = 0; c < cur.col;) {
        uint32_t cp;
        c += utf8_next(tb.l[cur.line].s + c, &cp);
        chars++;
    }
    if (has_sel()) {
        tpos a, e;
        sel_range(&a, &e);
        size_t n;
        char *t = tb_text(&tb, a, e, &n);
        int k = 0;
        for (size_t i = 0; i < n; i++) k += ((unsigned char)t[i] & 0xC0) != 0x80;
        free(t);
        snprintf(right, sizeof right, "%d자 선택 · 줄 %d/%d, 칸 %d · UTF-8 · %s", k, cur.line + 1, tb.n,
                 chars + 1, tb.crlf ? "CRLF" : "LF");
    } else {
        snprintf(right, sizeof right, "줄 %d/%d, 칸 %d · UTF-8 · %s", cur.line + 1, tb.n, chars + 1,
                 tb.crlf ? "CRLF" : "LF");
    }
    rect all = surface_rect(s);
    int rw = text_width(right);
    draw_text(s, s->w - rw - 10, y + 5, right, UI_MUTED, all);
    char m[256];
    text_fit(message, s->w - rw - 30, m, sizeof m);
    draw_text(s, 10, y + 5, m, message_bad ? UI_DANGER : UI_TEXT, all);
}

static void redraw(void)
{
    surface *s = &win->pic;
    reveal();
    fill(s, surface_rect(s), UI_BG);
    draw_toolbar(s);
    rect a = text_area();
    rect gut = mkrect(0, a.y, a.x, a.h);
    fill(s, gut, 0xf9fafb);
    vline(s, a.x - 1, a.y, a.h, UI_LINE);
    tpos sa, se;
    bool sel = has_sel();
    if (sel) sel_range(&sa, &se);
    int r = rows() + 1;
    for (int k = 0; k < r && top + k < tb.n; k++) {
        int i = top + k, y = a.y + k * LH;
        if (i == cur.line && !sel) fill(s, rect_and(mkrect(a.x, y, a.w, LH), a), 0xf8fafc);
        char num[16];
        snprintf(num, sizeof num, "%d", i + 1);
        draw_text(s, a.x - 10 - text_width(num), y + (LH - FONT_H) / 2, num,
                  i == cur.line ? UI_TEXT : 0x9ca3af, gut);
        draw_line(s, a, i, y, sa, se, sel);
    }
    /* the cursor */
    if (cur.line >= top && cur.line < top + r) {
        int x = a.x + 6 - hscroll + xpos(cur.line, cur.col) + (pre ? 16 : 0);
        int y = a.y + (cur.line - top) * LH + 1;
        if (x >= a.x) fill(s, rect_and(mkrect(x, y, 2, LH - 2), a), UI_ACCENT);
    }
    ui_scrollbar(s, a, tb.n + rows() - 1, rows(), top);
    draw_prompt(s);
    draw_status(s);
    dw_damage(win, surface_rect(s));
    update_title();
}

/* ---- files ---- */

static bool load(const char *p)
{
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {      /* a new file, made when it is saved */
            tb_load(&tb, "", 0);
            snprintf(path, sizeof path, "%s", p);
            cur = (tpos){ 0, 0 };
            selecting = false;
            top = hscroll = 0;
            say(false, "새 파일입니다. 저장하면 만들어집니다.");
            return true;
        }
        say(true, "열 수 없습니다: %s (%s)", p, strerror(errno));
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) < 0 || S_ISDIR(st.st_mode)) {
        say(true, "폴더는 열 수 없습니다: %s", p);
        close(fd);
        return false;
    }
    if (st.st_size > MAX_FILE) {
        say(true, "너무 큰 파일입니다 (64 MB까지)");
        close(fd);
        return false;
    }
    size_t cap = (size_t)st.st_size + 1, n = 0;
    char *b = malloc(cap + 1);
    for (;;) {
        if (n + 1 >= cap) {
            cap *= 2;
            if (cap > MAX_FILE) break;
            b = realloc(b, cap + 1);
        }
        if (!b) break;
        ssize_t r = read(fd, b + n, cap - n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += (size_t)r;
    }
    close(fd);
    if (!b) { say(true, "메모리가 모자랍니다"); return false; }
    if (memchr(b, 0, n)) {
        free(b);
        say(true, "글자 파일이 아닙니다: %s", p);
        return false;
    }
    tb_load(&tb, b, n);
    free(b);
    if (p[0] == '/') snprintf(path, sizeof path, "%s", p);
    else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd)) cwd[0] = 0;
        snprintf(path, sizeof path, "%s/%s", strcmp(cwd, "/") ? cwd : "", p);
    }
    cur = (tpos){ 0, 0 };
    selecting = false;
    top = hscroll = 0;
    say(false, "%d줄을 열었습니다", tb.n);
    return true;
}

static bool save_to(const char *p)
{
    size_t n;
    char *t = tb_save_text(&tb, &n);
    struct stat st;
    mode_t mode = 0644;
    if (stat(p, &st) == 0) mode = st.st_mode & 07777;
    /* a new file beside it, then renamed over: the old file stays whole
     * if anything goes wrong */
    char tmp[PATH_MAX + 32];
    snprintf(tmp, sizeof tmp, "%s.dedit-%d", p, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    bool direct = fd < 0;
    if (direct) fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    int err = fd < 0 ? errno : 0;
    for (size_t o = 0; !err && o < n;) {
        ssize_t w = write(fd, t + o, n - o);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) err = w < 0 ? errno : EIO;
        else o += (size_t)w;
    }
    free(t);
    if (fd >= 0) {
        if (!err) fsync(fd);
        if (close(fd) < 0 && !err) err = errno;
        if (!direct) {
            if (!err) fchmodat(AT_FDCWD, tmp, mode, 0);
            if (!err && rename(tmp, p) < 0) err = errno;
            if (err) unlink(tmp);
        }
    }
    if (err) {
        say(true, "저장 못 했습니다: %s (%s)", p, strerror(err));
        return false;
    }
    if (p != path) snprintf(path, sizeof path, "%s", p);
    tb_mark_saved(&tb);
    typing = false;
    say(false, "저장했습니다 (%zu 바이트)", n);
    return true;
}

static void start_prompt(int kind, const char *text)
{
    prompt = kind;
    pfocus = 0;
    if (kind == P_FIND || kind == P_REPLACE) {
        if (has_sel()) {
            tpos a, e;
            sel_range(&a, &e);
            if (a.line == e.line) {
                size_t n;
                char *t = tb_text(&tb, a, e, &n);
                ui_field_set(&f_find, t);
                free(t);
            }
        } else if (text) ui_field_set(&f_find, text);
        else f_find.sel = 0, f_find.cur = f_find.len;
    } else {
        ui_field_set(&f_path, text ? text : "");
    }
}

static void save(void)
{
    if (!path[0]) {
        char d[PATH_MAX];
        snprintf(d, sizeof d, "%s/새 문서.txt", getenv("HOME") ? getenv("HOME") : "/tmp");
        start_prompt(P_SAVEAS, d);
        return;
    }
    if (save_to(path) && close_after_save) exit(0);
}

/* ---- editing ---- */

static void step(void) { tb_step(&tb); typing = false; }

static void type_text(const char *t, size_t n)
{
    bool word_break = n == 1 && (t[0] == ' ' || t[0] == '\n');
    if (!typing || has_sel() || word_break) tb_step(&tb);
    if (has_sel()) delete_sel();
    selecting = false;
    cur = tb_insert(&tb, cur, t, n);
    typing = !word_break;
    goal_x = -1;
}

static void newline(void)
{
    step();
    if (has_sel()) delete_sel();
    const tline *l = &tb.l[cur.line];
    char ind[256] = "\n";
    int k = 1;
    for (int i = 0; i < l->len && i < cur.col && (l->s[i] == ' ' || l->s[i] == '\t') && k < 255; i++)
        ind[k++] = l->s[i];
    cur = tb_insert(&tb, cur, ind, (size_t)k);
    selecting = false;
    step();
}

static void erase(bool forward, bool word)
{
    step();
    if (has_sel()) { delete_sel(); return; }
    tpos o = cur;
    if (forward) {
        if (word) o = tb_word_right(&tb, cur);
        else tb_right(&tb, &o);
    } else {
        if (word) o = tb_word_left(&tb, cur);
        else tb_left(&tb, &o);
    }
    tb_delete(&tb, cur, o);
    if (tpos_cmp(o, cur) < 0) cur = o;
    goal_x = -1;
}

static void indent_lines(bool out)
{
    tpos a = cur, e = cur;
    if (has_sel()) sel_range(&a, &e);
    if (has_sel() && e.col == 0 && e.line > a.line) e.line--;
    step();
    for (int i = a.line; i <= e.line; i++) {
        if (out) {
            int k = 0;
            while (k < 4 && k < tb.l[i].len && tb.l[i].s[k] == ' ') k++;
            if (k == 0 && tb.l[i].len && tb.l[i].s[0] == '\t') k = 1;
            tb_delete(&tb, (tpos){ i, 0 }, (tpos){ i, k });
            if (i == cur.line) cur.col = cur.col > k ? cur.col - k : 0;
            if (selecting && i == anchor.line) anchor.col = anchor.col > k ? anchor.col - k : 0;
        } else {
            if (!tb.l[i].len && has_sel()) continue;
            tb_insert(&tb, (tpos){ i, 0 }, "    ", 4);
            if (i == cur.line) cur.col += 4;
            if (selecting && i == anchor.line) anchor.col += 4;
        }
    }
    step();
}

static void tab(bool shift)
{
    tpos a, e;
    if (has_sel()) sel_range(&a, &e);
    if (shift || (has_sel() && a.line != e.line)) { indent_lines(shift); return; }
    int x = xpos(cur.line, cur.col) / 8;
    int n = 4 - x % 4;
    type_text("    ", (size_t)n);
    step();
}

static void copy(bool cut)
{
    tpos a, e;
    if (has_sel()) sel_range(&a, &e);
    else {                          /* the whole line, with its newline */
        a = (tpos){ cur.line, 0 };
        e = cur.line + 1 < tb.n ? (tpos){ cur.line + 1, 0 } : (tpos){ cur.line, tb.l[cur.line].len };
    }
    size_t n;
    char *t = tb_text(&tb, a, e, &n);
    if (!ui_clip_set("text", t, n)) say(true, "클립보드에 넣지 못했습니다");
    free(t);
    if (cut) {
        step();
        tb_delete(&tb, a, e);
        cur = a;
        selecting = false;
        step();
    }
}

static void paste(void)
{
    size_t n;
    char *t = ui_clip_get("text", &n);
    if (!t) { say(false, "클립보드에 글이 없습니다"); return; }
    /* \r\n from elsewhere becomes \n here */
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (!(t[i] == '\r' && i + 1 < n && t[i + 1] == '\n')) t[k++] = t[i];
    step();
    if (has_sel()) delete_sel();
    cur = tb_insert(&tb, cur, t, k);
    selecting = false;
    step();
    free(t);
}

/* ---- finding ---- */

static bool find(bool forward)
{
    if (!f_find.len) return false;
    tpos a, e, from = cur;
    if (has_sel()) {
        sel_range(&a, &e);
        from = forward ? e : a;
    }
    if (!tb_find(&tb, f_find.s, from, forward, icase, &a, &e)) {
        say(true, "찾지 못했습니다: %s", f_find.s);
        return false;
    }
    anchor = a;
    cur = e;
    selecting = true;
    goal_x = -1;
    say(false, "%d번째 줄", a.line + 1);
    /* a match near the middle of the screen is easier to see */
    if (cur.line < top || cur.line >= top + rows()) top = cur.line - rows() / 2;
    return true;
}

static void replace_one(void)
{
    tpos a, e;
    if (has_sel()) {
        sel_range(&a, &e);
        size_t n;
        char *t = tb_text(&tb, a, e, &n);
        bool match = n == (size_t)f_find.len &&
                     (icase ? strncasecmp(t, f_find.s, n) == 0 : memcmp(t, f_find.s, n) == 0);
        free(t);
        if (match) {
            step();
            tb_delete(&tb, a, e);
            cur = tb_insert(&tb, a, f_with.s, (size_t)f_with.len);
            selecting = false;
            step();
        }
    }
    find(true);
}

/* ---- the prompt's keys ---- */

static void prompt_enter(bool shift)
{
    switch (prompt) {
    case P_FIND: find(!shift); break;
    case P_REPLACE:
        if (pfocus == 0) find(!shift);
        else replace_one();
        break;
    case P_OPEN:
        if (f_path.len && load(f_path.s)) prompt = P_NONE;
        break;
    case P_SAVEAS:
        if (f_path.len && save_to(f_path.s)) {
            prompt = P_NONE;
            if (close_after_save) exit(0);
        }
        break;
    case P_GOTO: {
        int n = atoi(f_path.s);
        if (n < 1) n = 1;
        if (n > tb.n) n = tb.n;
        cur = (tpos){ n - 1, 0 };
        selecting = false;
        top = cur.line - rows() / 2;
        prompt = P_NONE;
        break;
    }
    case P_CLOSE:
        close_after_save = true;
        save();
        break;
    }
}

static ui_field *focused_field(void)
{
    switch (prompt) {
    case P_FIND: return &f_find;
    case P_REPLACE: return pfocus ? &f_with : &f_find;
    case P_OPEN: case P_SAVEAS: case P_GOTO: return &f_path;
    }
    return NULL;
}

static void close_request(void)
{
    if (!tb_modified(&tb)) exit(0);
    start_prompt(P_CLOSE, NULL);
}

static void open_window(void)
{
    const char *argv[] = { "dedit", NULL };
    if (!ui_spawn(NULL, argv)) say(true, "새 창을 열지 못했습니다");
}

/* ---- keys ---- */

static void move(tpos to, bool shift)
{
    if (shift && !selecting) { anchor = cur; selecting = true; }
    if (!shift) selecting = false;
    cur = to;
    typing = false;
}

static void vertical(int lines, bool shift)
{
    if (goal_x < 0) goal_x = xpos(cur.line, cur.col);
    int l = cur.line + lines;
    if (l < 0) { move((tpos){ 0, 0 }, shift); goal_x = -1; return; }
    if (l >= tb.n) { move(tb_end(&tb), shift); goal_x = -1; return; }
    int g = goal_x;
    move((tpos){ l, col_at(l, g) }, shift);
    goal_x = g;
}

static void key(const struct dw_ev_key *k)
{
    if (!k->down) return;
    bool ctrl = k->mods & DW_MOD_CTRL, shift = k->mods & DW_MOD_SHIFT, alt = k->mods & DW_MOD_ALT;
    char c = (char)(k->text[0] | 0x20);
    message[0] = 0;

    /* keys that work everywhere */
    if (ctrl && !alt) {
        if (c == 's' && shift) { start_prompt(P_SAVEAS, path[0] ? path : NULL); return; }
        if (c == 's') { save(); return; }
        if (c == 'o') {
            char d[PATH_MAX];
            snprintf(d, sizeof d, "%s/", getenv("HOME") ? getenv("HOME") : "");
            start_prompt(P_OPEN, path[0] ? path : d);
            return;
        }
        if (c == 'n') { open_window(); return; }
        if (c == 'f') { start_prompt(P_FIND, NULL); return; }
        if (c == 'h') { start_prompt(P_REPLACE, NULL); return; }
        if (c == 'g') { start_prompt(P_GOTO, NULL); return; }
    }
    if (k->code == KEY_F3) {
        if (!f_find.len) start_prompt(P_FIND, NULL);
        else find(!shift);
        return;
    }

    if (prompt) {
        if (k->code == KEY_ESC) { prompt = P_NONE; close_after_save = false; return; }
        if (prompt == P_CLOSE) {
            if (k->code == KEY_ENTER || k->code == KEY_KPENTER) prompt_enter(false);
            return;
        }
        if (k->code == KEY_ENTER || k->code == KEY_KPENTER) { prompt_enter(shift); return; }
        if (k->code == KEY_TAB) { if (prompt == P_REPLACE) pfocus ^= 1; return; }
        ui_field *f = focused_field();
        if (f && ui_field_key(f, k)) return;
        /* the rest (arrows up and down, page keys) still moves in the text */
    }

    switch (k->code) {
    case KEY_LEFT:
        if (!shift && has_sel()) { tpos a, e; sel_range(&a, &e); move(a, false); }
        else {
            tpos p = cur;
            if (ctrl) p = tb_word_left(&tb, p); else tb_left(&tb, &p);
            move(p, shift);
        }
        goal_x = -1;
        return;
    case KEY_RIGHT:
        if (!shift && has_sel()) { tpos a, e; sel_range(&a, &e); move(e, false); }
        else {
            tpos p = cur;
            if (ctrl) p = tb_word_right(&tb, p); else tb_right(&tb, &p);
            move(p, shift);
        }
        goal_x = -1;
        return;
    case KEY_UP:
        if (ctrl) { if (top > 0) top--; return; }
        vertical(-1, shift);
        return;
    case KEY_DOWN:
        if (ctrl) { if (top < tb.n - 1) top++; return; }
        vertical(1, shift);
        return;
    case KEY_PAGEUP: top -= rows() - 1; if (top < 0) top = 0; vertical(-(rows() - 1), shift); return;
    case KEY_PAGEDOWN: top += rows() - 1; vertical(rows() - 1, shift); return;
    case KEY_HOME: {
        if (ctrl) { move((tpos){ 0, 0 }, shift); goal_x = -1; return; }
        /* first to where the text starts, then to the very start */
        const tline *l = &tb.l[cur.line];
        int f = 0;
        while (f < l->len && (l->s[f] == ' ' || l->s[f] == '\t')) f++;
        move((tpos){ cur.line, cur.col == f ? 0 : f }, shift);
        goal_x = -1;
        return;
    }
    case KEY_END:
        move(ctrl ? tb_end(&tb) : (tpos){ cur.line, tb.l[cur.line].len }, shift);
        goal_x = -1;
        return;
    case KEY_BACKSPACE: erase(false, ctrl); return;
    case KEY_DELETE: erase(true, ctrl); return;
    case KEY_ENTER: case KEY_KPENTER: newline(); return;
    case KEY_TAB: if (!ctrl && !alt) tab(shift); return;
    case KEY_ESC: selecting = false; return;
    }
    if (ctrl && !alt) {
        if (c == 'a') { anchor = (tpos){ 0, 0 }; cur = tb_end(&tb); selecting = true; return; }
        if (c == 'c') { copy(false); return; }
        if (c == 'x') { copy(true); return; }
        if (c == 'v') { paste(); return; }
        if (c == 'z' && !shift) { tpos p; if (tb_undo(&tb, &p)) cur = p; selecting = false; typing = false; return; }
        if (c == 'y' || (c == 'z' && shift)) { tpos p; if (tb_redo(&tb, &p)) cur = p; selecting = false; typing = false; return; }
        return;
    }
    if (alt) return;
    unsigned char c0 = (unsigned char)k->text[0];
    if (c0 >= 0x20 && c0 != 0x7f) type_text(k->text, strlen(k->text));
}

/* ---- the mouse ---- */

static void tool(int i)
{
    switch (i) {
    case 0: open_window(); break;
    case 1: {
        char d[PATH_MAX];
        snprintf(d, sizeof d, "%s/", getenv("HOME") ? getenv("HOME") : "");
        start_prompt(P_OPEN, path[0] ? path : d);
        break;
    }
    case 2: save(); break;
    case 3: { tpos p; if (tb_undo(&tb, &p)) cur = p; selecting = false; break; }
    case 4: { tpos p; if (tb_redo(&tb, &p)) cur = p; selecting = false; break; }
    case 5: if (prompt == P_FIND) prompt = P_REPLACE; else if (prompt == P_REPLACE) prompt = P_NONE;
            else start_prompt(P_FIND, NULL);
            break;
    }
}

static void prompt_click(int x, int y)
{
    int py = win->pic.h - STATUS - PROMPT;
    if (y < py) return;
    rect b;
    switch (prompt) {
    case P_FIND: case P_REPLACE: {
        int fw = prompt == P_FIND ? 300 : 220;
        rect ff = mkrect(50, py + 8, fw, 28);
        if (rect_has(ff, x, y)) { pfocus = 0; ui_field_click(&f_find, ff, x); return; }
        int bx = 50 + fw + 10;
        if (prompt == P_REPLACE) {
            rect fw2 = mkrect(bx + 60, py + 8, fw, 28);
            if (rect_has(fw2, x, y)) { pfocus = 1; ui_field_click(&f_with, fw2, x); return; }
            bx += 60 + fw + 10;
            if (rect_has(mkrect(bx, py + 9, 64, 26), x, y)) { replace_one(); return; }
            if (rect_has(mkrect(bx + 70, py + 9, 84, 26), x, y)) {
                int n = tb_replace_all(&tb, f_find.s, f_with.s, icase);
                selecting = false;
                cur = tb_clamp(&tb, cur);
                say(false, n ? "%d곳을 바꿨습니다" : "바꿀 곳이 없습니다", n);
                return;
            }
            bx += 160;
        } else {
            if (rect_has(mkrect(bx, py + 9, 52, 26), x, y)) { find(false); return; }
            if (rect_has(mkrect(bx + 58, py + 9, 52, 26), x, y)) { find(true); return; }
            bx += 116;
        }
        if (rect_has(mkrect(bx, py + 9, 36, 26), x, y)) icase = !icase;
        return;
    }
    case P_OPEN: case P_SAVEAS: case P_GOTO:
        b = mkrect(90, py + 8, prompt == P_GOTO ? 120 : win->pic.w - 190, 28);
        if (rect_has(b, x, y)) ui_field_click(&f_path, b, x);
        return;
    case P_CLOSE:
        if (rect_has(mkrect(220, py + 9, 64, 26), x, y)) prompt_enter(false);
        if (rect_has(mkrect(290, py + 9, 90, 26), x, y)) exit(0);
        if (rect_has(mkrect(386, py + 9, 56, 26), x, y)) { prompt = P_NONE; close_after_save = false; }
        return;
    }
}

static void mouse(const struct dw_ev_mouse *m)
{
    rect a = text_area();
    rect gut = mkrect(0, a.y, a.x, a.h);
    if (m->kind == DW_MOUSE_WHEEL) {
        top -= m->wheel * 3;
        if (top > tb.n - 1) top = tb.n - 1;
        if (top < 0) top = 0;
        follow = false;         /* scrolling is not moving the cursor */
        return;
    }
    if (m->kind == DW_MOUSE_DOWN && m->button == DW_BUTTON_LEFT) {
        if (m->y < BAR) {
            for (int i = 0; i < NTOOLS; i++)
                if (rect_has(tool_button(i), m->x, m->y)) tool(i);
            return;
        }
        if (prompt && m->y >= win->pic.h - STATUS - PROMPT && m->y < win->pic.h - STATUS) {
            prompt_click(m->x, m->y);
            return;
        }
        if (prompt == P_CLOSE) return;
        if (rect_has(gut, m->x, m->y)) {        /* a line number: the whole line */
            tpos p = pos_at(a.x, m->y);
            anchor = (tpos){ p.line, 0 };
            cur = p.line + 1 < tb.n ? (tpos){ p.line + 1, 0 } : (tpos){ p.line, tb.l[p.line].len };
            selecting = true;
            dragging = false;
            return;
        }
        if (!rect_has(a, m->x, m->y)) return;
        tpos p = pos_at(m->x, m->y);
        long long t = now_ms();
        if (t - last_click_ms < 400 && !tpos_cmp(p, last_click)) {
            tb_word_at(&tb, p, &anchor, &cur);  /* a double click: the word */
            selecting = true;
            dragging = false;
            last_click_ms = 0;
            return;
        }
        last_click_ms = t;
        last_click = p;
        if (shift_held) move(p, true);   /* Shift+click: select up to here */
        else {
            move(p, false);
            anchor = cur;
            selecting = true;
        }
        dragging = true;
        goal_x = -1;
        if (prompt != P_NONE && prompt != P_FIND && prompt != P_REPLACE) prompt = P_NONE;
        return;
    }
    if (m->kind == DW_MOUSE_MOVE && dragging && (m->buttons & DW_BUTTON_LEFT)) {
        cur = pos_at(m->x, m->y);
        follow = true;
        return;
    }
    if (m->kind == DW_MOUSE_UP || m->kind == DW_MOUSE_LEAVE) dragging = false;
}

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")))) {
        printf("사용법: dedit [파일]\n글자 파일을 고치는 편집기입니다. 파일이 없으면 저장할 때 만듭니다.\n"
               "  Ctrl+S 저장  Ctrl+O 열기  Ctrl+F 찾기  Ctrl+H 바꾸기  Ctrl+G 줄로 가기\n"
               "  Ctrl+Z 되돌리기  Ctrl+Y 다시  Ctrl+N 새 창\n");
        return argc > 2 ? 2 : 0;
    }
    if (!font_load(FONT_PATH)) {
        fprintf(stderr, "dedit: 글꼴을 읽을 수 없습니다: %s\n", FONT_PATH);
        return 1;
    }
    tb_init(&tb);
    if (argc == 2 && !load(argv[1])) {
        fprintf(stderr, "dedit: %s\n", message);
        return 1;
    }
    if (dw_connect() < 0) {
        fprintf(stderr, "dedit: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    win = dw_create(760, 520, "텍스트 편집기", 0);
    if (!win) { perror("dedit"); return 1; }
    redraw();

    dw_event ev;
    int r;
    while ((r = dw_next(&ev, -1)) > 0) {
        bool draw = true;
        switch (ev.type) {
        case DW_EV_KEY:
            if (ev.u.key.code == KEY_LEFTSHIFT || ev.u.key.code == KEY_RIGHTSHIFT) {
                shift_held = ev.u.key.down;
                draw = false;
                break;
            }
            if (!ev.u.key.down) { draw = false; break; }
            follow = true;
            key(&ev.u.key);
            break;
        case DW_EV_PREEDIT: {
            follow = true;
            ui_field *f = focused_field();
            if (f) ui_field_preedit(f, ev.u.preedit.cp);
            else {
                if (ev.u.preedit.cp && !pre && has_sel()) { step(); delete_sel(); }
                pre = ev.u.preedit.cp;
            }
            break;
        }
        case DW_EV_MOUSE:
            if (ev.u.mouse.kind == DW_MOUSE_DOWN) follow = true;
            if (ev.u.mouse.kind == DW_MOUSE_MOVE && !dragging) draw = false;
            mouse(&ev.u.mouse);
            break;
        case DW_EV_FOCUS:
            if (!ev.u.focus.focused) shift_held = false;
            break;
        case DW_EV_RESIZE:
            break;
        case DW_EV_CLOSE:
            close_request();
            break;
        default:
            draw = false;
        }
        if (draw) redraw();
    }
    return 0;
}

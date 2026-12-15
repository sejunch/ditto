/*
 * term.c: VT100/ANSI terminal emulation.
 *
 * Supported: printable UTF-8, BS, HT, LF, CR, BEL (ignored), and the
 * escape sequences a shell, `ls --color` and a full-screen editor need:
 *
 *   CSI n A/B/C/D   cursor up/down/forward/back
 *   CSI r;c H / f   cursor position         CSI n G   column
 *   CSI n d         row                      CSI n J   erase in display
 *   CSI n K         erase in line            CSI n m   colors and attributes
 *   CSI t;b r       scroll region            CSI n S/T scroll up/down
 *   CSI n L/M       insert/delete lines      CSI n @/P insert/delete chars
 *   CSI n X         erase chars              CSI 6 n   cursor position report
 *   CSI ?25 h/l     show/hide cursor         CSI s/u, ESC 7/8  save/restore
 *   ESC c           reset                    ESC M     reverse index
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/term.h>
#include <lib/format.h>

static const struct cell_attr default_attr = { 7, 0 };

static struct cell_attr effective(const struct term *t)
{
    struct cell_attr a = t->attr;
    if (t->bold && a.fg < 8) a.fg += 8;
    if (t->reverse) {
        uint8_t f = a.fg;
        a.fg = a.bg;
        a.bg = f;
    }
    return a;
}

static void blank_cells(struct term *t, int y, int x0, int x1)
{
    struct cell_attr a = effective(t);
    a.fg = a.bg; /* blank: only the background shows */
    for (int x = x0; x < x1; x++) t->scr->put(t->scr, x, y, ' ', a);
}

static void blank_rows(struct term *t, int y0, int y1)
{
    for (int y = y0; y < y1; y++) blank_cells(t, y, 0, t->scr->cols);
}

/* Scroll the region [top, bottom] up by n rows (content moves up). */
static void scroll_up(struct term *t, int n)
{
    int top = t->scroll_top, bot = t->scroll_bottom;
    int h = bot - top + 1;
    if (n > h) n = h;
    if (n <= 0) return;
    if (h - n > 0) t->scr->move_rows(t->scr, top, top + n, h - n);
    blank_rows(t, bot - n + 1, bot + 1);
}

static void scroll_down(struct term *t, int n)
{
    int top = t->scroll_top, bot = t->scroll_bottom;
    int h = bot - top + 1;
    if (n > h) n = h;
    if (n <= 0) return;
    if (h - n > 0) t->scr->move_rows(t->scr, top + n, top, h - n);
    blank_rows(t, top, top + n);
}

static void clamp_cursor(struct term *t)
{
    if (t->x < 0) t->x = 0;
    if (t->x >= t->scr->cols) t->x = t->scr->cols - 1;
    if (t->y < 0) t->y = 0;
    if (t->y >= t->scr->rows) t->y = t->scr->rows - 1;
    t->wrap_pending = false;
}

static void newline(struct term *t)
{
    if (t->y == t->scroll_bottom) scroll_up(t, 1);
    else if (t->y < t->scr->rows - 1) t->y++;
}

static void update_cursor(struct term *t)
{
    if (t->scr->cursor) t->scr->cursor(t->scr, t->x, t->y, t->cursor_visible);
}

void term_clear(struct term *t)
{
    blank_rows(t, 0, t->scr->rows);
    t->x = t->y = 0;
    t->wrap_pending = false;
    update_cursor(t);
}

static void reset(struct term *t)
{
    t->attr = default_attr;
    t->saved_attr = default_attr;
    t->bold = t->reverse = false;
    t->cursor_visible = true;
    t->scroll_top = 0;
    t->scroll_bottom = t->scr->rows - 1;
    t->saved_x = t->saved_y = 0;
    t->state = T_NORMAL;
    t->utf8_need = 0;
    term_clear(t);
}

void term_init(struct term *t, struct screen *scr)
{
    t->scr = scr;
    t->reply = NULL;
    reset(t);
}

/* Map a codepoint to what the screen can show.  Screens with a full font
 * take any codepoint; the VGA backend narrows it to code page 437. */
static void put_char(struct term *t, uint32_t ch)
{
    if (t->wrap_pending) {
        t->x = 0;
        newline(t);
        t->wrap_pending = false;
    }
    t->scr->put(t->scr, t->x, t->y, ch, effective(t));
    if (t->x == t->scr->cols - 1) t->wrap_pending = true;
    else t->x++;
}

static int param(const struct term *t, int i, int def)
{
    if (i >= t->nparams || t->params[i] <= 0) return def;
    return t->params[i];
}

static void sgr(struct term *t)
{
    if (t->nparams == 0) t->params[t->nparams++] = 0;
    for (int i = 0; i < t->nparams; i++) {
        int p = t->params[i];
        if (p == 0) { t->attr = default_attr; t->bold = t->reverse = false; }
        else if (p == 1) t->bold = true;
        else if (p == 22) t->bold = false;
        else if (p == 7) t->reverse = true;
        else if (p == 27) t->reverse = false;
        else if (p >= 30 && p <= 37) t->attr.fg = (uint8_t)(p - 30);
        else if (p == 39) t->attr.fg = default_attr.fg;
        else if (p >= 40 && p <= 47) t->attr.bg = (uint8_t)(p - 40);
        else if (p == 49) t->attr.bg = default_attr.bg;
        else if (p >= 90 && p <= 97) t->attr.fg = (uint8_t)(p - 90 + 8);
        else if (p >= 100 && p <= 107) t->attr.bg = (uint8_t)(p - 100 + 8);
        else if ((p == 38 || p == 48) && i + 2 < t->nparams && t->params[i + 1] == 5) {
            /* 256-color: keep the 16 basic colors, approximate the rest. */
            int c = t->params[i + 2];
            uint8_t v = (uint8_t)(c < 16 ? c : 7);
            if (p == 38) t->attr.fg = v; else t->attr.bg = v;
            i += 2;
        }
    }
}

static void csi(struct term *t, char final)
{
    int cols = t->scr->cols, rows = t->scr->rows;
    int n = param(t, 0, 1);

    switch (final) {
    case 'A': t->y -= n; if (t->y < t->scroll_top && t->y + n >= t->scroll_top) t->y = t->scroll_top; clamp_cursor(t); break;
    case 'B': t->y += n; if (t->y > t->scroll_bottom && t->y - n <= t->scroll_bottom) t->y = t->scroll_bottom; clamp_cursor(t); break;
    case 'C': t->x += n; clamp_cursor(t); break;
    case 'D': t->x -= n; clamp_cursor(t); break;
    case 'E': t->x = 0; t->y += n; clamp_cursor(t); break;
    case 'F': t->x = 0; t->y -= n; clamp_cursor(t); break;
    case 'G': t->x = n - 1; clamp_cursor(t); break;
    case 'd': t->y = n - 1; clamp_cursor(t); break;
    case 'H':
    case 'f':
        t->y = param(t, 0, 1) - 1;
        t->x = param(t, 1, 1) - 1;
        clamp_cursor(t);
        break;
    case 'J': {
        int mode = t->nparams ? t->params[0] : 0;
        if (mode == 0) { blank_cells(t, t->y, t->x, cols); blank_rows(t, t->y + 1, rows); }
        else if (mode == 1) { blank_rows(t, 0, t->y); blank_cells(t, t->y, 0, t->x + 1); }
        else blank_rows(t, 0, rows);
        break;
    }
    case 'K': {
        int mode = t->nparams ? t->params[0] : 0;
        if (mode == 0) blank_cells(t, t->y, t->x, cols);
        else if (mode == 1) blank_cells(t, t->y, 0, t->x + 1);
        else blank_cells(t, t->y, 0, cols);
        break;
    }
    case 'X': blank_cells(t, t->y, t->x, MIN(cols, t->x + n)); break;
    case 'S': scroll_up(t, n); break;
    case 'T': scroll_down(t, n); break;
    case 'L':
    case 'M':
        if (t->y >= t->scroll_top && t->y <= t->scroll_bottom) {
            int save = t->scroll_top;
            t->scroll_top = t->y;
            if (final == 'L') scroll_down(t, n); else scroll_up(t, n);
            t->scroll_top = save;
            t->x = 0;
        }
        break;
    case 'm': sgr(t); break;
    case 'r': {
        int top = param(t, 0, 1) - 1, bot = param(t, 1, rows) - 1;
        if (top < bot && bot < rows) {
            t->scroll_top = top;
            t->scroll_bottom = bot;
            t->x = 0;
            t->y = 0;
        }
        break;
    }
    case 's': t->saved_x = t->x; t->saved_y = t->y; break;
    case 'u': t->x = t->saved_x; t->y = t->saved_y; clamp_cursor(t); break;
    case 'n':
        if (t->nparams && t->params[0] == 6 && t->reply) {
            char buf[32];
            int k = snprintf(buf, sizeof buf, "\033[%d;%dR", t->y + 1, t->x + 1);
            t->reply(t, buf, (size_t)k);
        }
        break;
    case 'h':
    case 'l':
        if (t->private_mode && t->nparams && t->params[0] == 25)
            t->cursor_visible = final == 'h';
        break;
    case '@':
    case 'P': {
        /* Insert/delete characters within the line: redraw is the backend's
         * job, so emulate by blanking (rarely used by our programs). */
        blank_cells(t, t->y, t->x, MIN(cols, t->x + n));
        break;
    }
    default:
        break;
    }
}

static void control(struct term *t, uint8_t c)
{
    switch (c) {
    case '\n':
    case '\v':
    case '\f':
        t->wrap_pending = false;
        newline(t);
        break;
    case '\r':
        t->x = 0;
        t->wrap_pending = false;
        break;
    case '\b':
        if (t->x > 0) t->x--;
        t->wrap_pending = false;
        break;
    case '\t':
        t->x = MIN((t->x / 8 + 1) * 8, t->scr->cols - 1);
        t->wrap_pending = false;
        break;
    case 0x1b:
        t->state = T_ESC;
        break;
    default:
        break; /* BEL and the rest: ignored */
    }
}

static void feed(struct term *t, uint8_t c)
{
    switch (t->state) {
    case T_ESC:
        t->state = T_NORMAL;
        switch (c) {
        case '[':
            t->state = T_CSI;
            t->nparams = 0;
            t->private_mode = false;
            for (int i = 0; i < TERM_MAX_PARAMS; i++) t->params[i] = 0;
            break;
        case ']': t->state = T_OSC; break;
        case '7': t->saved_x = t->x; t->saved_y = t->y; t->saved_attr = t->attr; break;
        case '8': t->x = t->saved_x; t->y = t->saved_y; t->attr = t->saved_attr; clamp_cursor(t); break;
        case 'c': reset(t); break;
        case 'D': newline(t); break;
        case 'E': t->x = 0; newline(t); break;
        case 'M':
            if (t->y == t->scroll_top) scroll_down(t, 1);
            else if (t->y > 0) t->y--;
            break;
        default: break;
        }
        return;
    case T_CSI:
        if (c == '?') { t->private_mode = true; return; }
        if (c >= '0' && c <= '9') {
            if (t->nparams == 0) t->nparams = 1;
            int *p = &t->params[t->nparams - 1];
            if (*p < 10000) *p = *p * 10 + (c - '0');
            return;
        }
        if (c == ';') {
            if (t->nparams == 0) t->nparams = 1;
            if (t->nparams < TERM_MAX_PARAMS) t->params[t->nparams++] = 0;
            return;
        }
        if (c >= 0x40 && c <= 0x7e) {
            t->state = T_NORMAL;
            csi(t, (char)c);
        } else if (c < 0x20) {
            control(t, c); /* controls are allowed inside sequences */
        }
        return;
    case T_OSC:
        /* Window title etc.: swallow until BEL or ESC \. */
        if (c == 7) t->state = T_NORMAL;
        else if (c == 0x1b) t->state = T_ESC;
        return;
    case T_NORMAL:
        break;
    }

    if (t->utf8_need) {
        if ((c & 0xC0) == 0x80) {
            t->utf8_cp = (t->utf8_cp << 6) | (c & 0x3F);
            if (--t->utf8_need == 0) put_char(t, t->utf8_cp);
            return;
        }
        t->utf8_need = 0;
        put_char(t, 0xFFFD);
        /* fall through and treat c as a fresh byte */
    }
    if (c < 0x20 || c == 0x7f) control(t, c);
    else if (c < 0x80) put_char(t, c);
    else if ((c & 0xE0) == 0xC0) { t->utf8_cp = c & 0x1F; t->utf8_need = 1; }
    else if ((c & 0xF0) == 0xE0) { t->utf8_cp = c & 0x0F; t->utf8_need = 2; }
    else if ((c & 0xF8) == 0xF0) { t->utf8_cp = c & 0x07; t->utf8_need = 3; }
    else put_char(t, 0xFFFD);
}

void term_write(struct term *t, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) feed(t, (uint8_t)s[i]);
    update_cursor(t);
}

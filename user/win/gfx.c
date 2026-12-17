/*
 * gfx.c: rectangles, lines, circles, copies and text on 32-bit surfaces.
 *
 * SPDX-License-Identifier: MIT
 */
#include "gfx.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ditto/font.h>

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

rect rect_and(rect a, rect b)
{
    int x0 = imax(a.x, b.x), y0 = imax(a.y, b.y);
    int x1 = imin(a.x + a.w, b.x + b.w), y1 = imin(a.y + a.h, b.y + b.h);
    if (x1 <= x0 || y1 <= y0) return mkrect(x0, y0, 0, 0);
    return mkrect(x0, y0, x1 - x0, y1 - y0);
}

rect rect_or(rect a, rect b)
{
    if (rect_empty(a)) return b;
    if (rect_empty(b)) return a;
    int x0 = imin(a.x, b.x), y0 = imin(a.y, b.y);
    int x1 = imax(a.x + a.w, b.x + b.w), y1 = imax(a.y + a.h, b.y + b.h);
    return mkrect(x0, y0, x1 - x0, y1 - y0);
}

void fill(surface *s, rect r, uint32_t c)
{
    r = rect_and(r, surface_rect(s));
    for (int y = r.y; y < r.y + r.h; y++) {
        uint32_t *p = s->px + (long)y * s->stride + r.x;
        for (int x = 0; x < r.w; x++) p[x] = c;
    }
}

static uint32_t blend(uint32_t dst, uint32_t argb)
{
    uint32_t a = argb >> 24, na = 255 - a;
    uint32_t r = (((argb >> 16) & 255) * a + ((dst >> 16) & 255) * na) / 255;
    uint32_t g = (((argb >> 8) & 255) * a + ((dst >> 8) & 255) * na) / 255;
    uint32_t b = ((argb & 255) * a + (dst & 255) * na) / 255;
    return r << 16 | g << 8 | b;
}

void fill_blend(surface *s, rect r, uint32_t argb)
{
    r = rect_and(r, surface_rect(s));
    for (int y = r.y; y < r.y + r.h; y++) {
        uint32_t *p = s->px + (long)y * s->stride + r.x;
        for (int x = 0; x < r.w; x++) p[x] = blend(p[x], argb);
    }
}

void hline(surface *s, int x, int y, int w, uint32_t c) { fill(s, mkrect(x, y, w, 1), c); }
void vline(surface *s, int x, int y, int h, uint32_t c) { fill(s, mkrect(x, y, 1, h), c); }

void frame(surface *s, rect r, uint32_t c)
{
    hline(s, r.x, r.y, r.w, c);
    hline(s, r.x, r.y + r.h - 1, r.w, c);
    vline(s, r.x, r.y, r.h, c);
    vline(s, r.x + r.w - 1, r.y, r.h, c);
}

void line(surface *s, int x0, int y0, int x1, int y1, uint32_t c, int thick)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy, h = thick / 2;
    for (;;) {
        fill(s, mkrect(x0 - h, y0 - h, thick, thick), c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void fill_circle(surface *s, int cx, int cy, int r, uint32_t c)
{
    for (int y = -r; y <= r; y++) {
        int w = 0;
        while ((w + 1) * (w + 1) + y * y <= r * r) w++;
        hline(s, cx - w, cy + y, 2 * w + 1, c);
    }
}

void fill_gradient(surface *s, rect r, uint32_t top, uint32_t bottom)
{
    for (int i = 0; i < r.h; i++) {
        uint32_t a = (uint32_t)(i * 255 / (r.h > 1 ? r.h - 1 : 1));
        hline(s, r.x, r.y + i, r.w, blend(top, a << 24 | (bottom & 0xFFFFFF)));
    }
}

void blit(surface *dst, int x, int y, const surface *src, rect from, rect clip)
{
    from = rect_and(from, surface_rect(src));
    rect to = rect_and(rect_and(mkrect(x, y, from.w, from.h), clip), surface_rect(dst));
    if (rect_empty(to)) return;
    int sx = from.x + (to.x - x), sy = from.y + (to.y - y);
    for (int r = 0; r < to.h; r++)
        memcpy(dst->px + (long)(to.y + r) * dst->stride + to.x,
               src->px + (long)(sy + r) * src->stride + sx, (size_t)to.w * 4);
}

void copy_rect(uint32_t *dst, int dst_stride, const surface *src, rect r)
{
    r = rect_and(r, surface_rect(src));
    for (int y = r.y; y < r.y + r.h; y++)
        memcpy(dst + (long)y * dst_stride + r.x, src->px + (long)y * src->stride + r.x, (size_t)r.w * 4);
}

/* ---- the font ---- */

static struct {
    const struct dfont_range *ranges;
    const uint8_t *data;
    uint32_t nranges;
    int ascii;
} font = { .ascii = -1 };

bool font_load(const char *path)
{
    if (font.ranges) return true;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    uint8_t *buf = NULL;
    bool ok = fstat(fd, &st) == 0 && st.st_size >= (off_t)sizeof(struct dfont_header) &&
              (buf = malloc((size_t)st.st_size)) != NULL;
    size_t got = 0;
    while (ok && got < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n <= 0) ok = false;
        else got += (size_t)n;
    }
    close(fd);
    const struct dfont_header *h = (const void *)buf;
    if (ok) {
        size_t need = sizeof *h + (size_t)h->nranges * sizeof(struct dfont_range);
        ok = !memcmp(h->magic, DFONT_MAGIC, 8) && h->height == FONT_H && need + h->data_size <= (size_t)st.st_size;
    }
    if (!ok) { free(buf); return false; }
    font.ranges = (const void *)(h + 1);
    font.nranges = h->nranges;
    font.data = (const uint8_t *)(font.ranges + h->nranges);
    for (uint32_t i = 0; i < font.nranges; i++)
        if (font.ranges[i].first <= ' ' && font.ranges[i].first + font.ranges[i].count > '~') font.ascii = (int)i;
    return true;
}

const uint8_t *font_glyph(uint32_t cp, int *width)
{
    const struct dfont_range *r = NULL;
    if (!font.ranges) return NULL;
    if (font.ascii >= 0 && cp >= ' ' && cp <= '~') {
        r = &font.ranges[font.ascii];
    } else {
        uint32_t lo = 0, hi = font.nranges;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            const struct dfont_range *m = &font.ranges[mid];
            if (cp < m->first) hi = mid;
            else if (cp >= m->first + m->count) lo = mid + 1;
            else { r = m; break; }
        }
        if (!r) return NULL;
    }
    *width = (int)r->width;
    return font.data + r->offset + (cp - r->first) * (FONT_H * (r->width / 8));
}

int utf8_next(const char *s, uint32_t *cp)
{
    const uint8_t *u = (const uint8_t *)s;
    int n = u[0] < 0x80 ? 1 : u[0] >= 0xF0 ? 4 : u[0] >= 0xE0 ? 3 : u[0] >= 0xC0 ? 2 : 1;
    uint32_t c = n == 1 ? u[0] : u[0] & (0x3F >> (n - 1));
    for (int i = 1; i < n; i++) {
        if ((u[i] & 0xC0) != 0x80) { *cp = 0xFFFD; return i; }
        c = c << 6 | (u[i] & 0x3F);
    }
    *cp = c;
    return n;
}

static int char_px(uint32_t cp)
{
    int w = 8;
    if (!font_glyph(cp, &w)) font_glyph(0xFFFD, &w);
    return w;
}

int text_width(const char *s)
{
    int w = 0;
    while (*s) {
        uint32_t cp;
        s += utf8_next(s, &cp);
        w += char_px(cp);
    }
    return w;
}

static void glyph_at(surface *s, int x, int y, uint32_t cp, uint32_t fg, uint32_t bg, int scale, rect clip)
{
    int w = 8;
    const uint8_t *g = font_glyph(cp, &w);
    if (!g && cp != ' ') g = font_glyph(0xFFFD, &w);
    clip = rect_and(clip, surface_rect(s));
    rect box = rect_and(mkrect(x, y, w * scale, FONT_H * scale), clip);
    if (rect_empty(box)) return;
    for (int py = box.y; py < box.y + box.h; py++) {
        int gy = (py - y) / scale;
        uint32_t bits = 0;
        if (g) bits = w == 16 ? (uint32_t)g[gy * 2] << 8 | g[gy * 2 + 1] : g[gy];
        uint32_t *row = s->px + (long)py * s->stride;
        for (int px = box.x; px < box.x + box.w; px++) {
            int gx = (px - x) / scale;
            if ((bits >> (w - 1 - gx)) & 1) row[px] = fg;
            else if (!(bg >> 24)) row[px] = bg;
        }
    }
}

void draw_char(surface *s, int x, int y, uint32_t cp, uint32_t fg, uint32_t bg, rect clip)
{
    glyph_at(s, x, y, cp, fg, bg, 1, clip);
}

int draw_text_scaled(surface *s, int x, int y, const char *text, uint32_t c, int scale, rect clip)
{
    while (*text) {
        uint32_t cp;
        text += utf8_next(text, &cp);
        glyph_at(s, x, y, cp, c, 0xFF000000, scale, clip);
        x += char_px(cp) * scale;
    }
    return x;
}

int draw_text(surface *s, int x, int y, const char *text, uint32_t c, rect clip)
{
    return draw_text_scaled(s, x, y, text, c, 1, clip);
}

void text_fit(const char *s, int maxw, char *out, int outlen)
{
    if (text_width(s) <= maxw) {
        int n = (int)strlen(s);
        if (n >= outlen) n = outlen - 1;
        memcpy(out, s, (size_t)n);
        out[n] = 0;
        return;
    }
    int w = 8, o = 0;                           /* room for "…" (narrow) */
    while (*s) {
        uint32_t cp;
        int n = utf8_next(s, &cp), cw = char_px(cp);
        if (w + cw > maxw || o + n + 4 > outlen) break;
        memcpy(out + o, s, (size_t)n);
        o += n;
        w += cw;
        s += n;
    }
    memcpy(out + o, "\xe2\x80\xa6", 4);
}

/* ---- rounded shapes ---- */

static uint32_t blend_cov(uint32_t dst, uint32_t argb, int cov)       /* cov of 16 */
{
    uint32_t a = ((argb >> 24) * (uint32_t)cov) >> 4;
    return blend(dst, a << 24 | (argb & 0xFFFFFF));
}

/* How much of pixel (x, y), of 16 samples, is inside r with its chosen
 * corners rounded by rad.  Pixels outside r: 0. */
static int coverage(rect r, int rad, int corners, int x, int y)
{
    if (!rect_has(r, x, y)) return 0;
    int cx, cy;
    if (x < r.x + rad && y < r.y + rad && (corners & CORNER_TL)) cx = r.x + rad, cy = r.y + rad;
    else if (x >= r.x + r.w - rad && y < r.y + rad && (corners & CORNER_TR)) cx = r.x + r.w - rad, cy = r.y + rad;
    else if (x < r.x + rad && y >= r.y + r.h - rad && (corners & CORNER_BL)) cx = r.x + rad, cy = r.y + r.h - rad;
    else if (x >= r.x + r.w - rad && y >= r.y + r.h - rad && (corners & CORNER_BR))
        cx = r.x + r.w - rad, cy = r.y + r.h - rad;
    else return 16;
    /* Sample on a 4x4 grid, in eighths of a pixel, against the circle
     * around the corner's centre. */
    int n = 0, rr = 64 * rad * rad;
    for (int j = 0; j < 4; j++) {
        int dy = 8 * (y - cy) + 2 * j + 1;
        for (int i = 0; i < 4; i++) {
            int dx = 8 * (x - cx) + 2 * i + 1;
            n += dx * dx + dy * dy <= rr;
        }
    }
    return n;
}

/* Which columns of row y fall in a rounded corner: [x0, x0 + rad) and
 * [x1, x1 + rad); the rest of the row is plain.  False if none. */
static bool round_row(rect r, int rad, int corners, int y, bool *left, bool *right)
{
    bool top = y < r.y + rad, bottom = y >= r.y + r.h - rad;
    *left = (top && (corners & CORNER_TL)) || (bottom && (corners & CORNER_BL));
    *right = (top && (corners & CORNER_TR)) || (bottom && (corners & CORNER_BR));
    return *left || *right;
}

void fill_round(surface *s, rect r, int rad, uint32_t argb, int corners)
{
    if (rad * 2 > r.w) rad = r.w / 2;
    if (rad * 2 > r.h) rad = r.h / 2;
    rect c = rect_and(r, surface_rect(s));
    bool solid = (argb >> 24) == 0xFF;
    for (int y = c.y; y < c.y + c.h; y++) {
        uint32_t *p = s->px + (long)y * s->stride;
        bool l, rt;
        bool edge = rad > 0 && round_row(r, rad, corners, y, &l, &rt);
        for (int x = c.x; x < c.x + c.w; x++) {
            int cov = 16;
            if (edge && ((l && x < r.x + rad) || (rt && x >= r.x + r.w - rad)))
                cov = coverage(r, rad, corners, x, y);
            if (cov == 16 && solid) p[x] = argb & 0xFFFFFF;
            else if (cov) p[x] = blend_cov(p[x], argb, cov);
        }
    }
}

void frame_round(surface *s, rect r, int rad, uint32_t argb, int corners)
{
    if (rad * 2 > r.w) rad = r.w / 2;
    if (rad * 2 > r.h) rad = r.h / 2;
    rect in = mkrect(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    int irad = rad > 1 ? rad - 1 : 0;
    rect c = rect_and(r, surface_rect(s));
    for (int y = c.y; y < c.y + c.h; y++) {
        uint32_t *p = s->px + (long)y * s->stride;
        bool band = y < r.y + rad + 1 || y >= r.y + r.h - rad - 1;
        for (int x = c.x; x < c.x + c.w; x++) {
            if (!band && x > r.x + rad && x < r.x + r.w - rad - 1) { x = r.x + r.w - rad - 2; continue; }
            int cov = coverage(r, rad, corners, x, y) - coverage(in, irad, corners, x, y);
            if (cov > 0) p[x] = blend_cov(p[x], argb, cov);
        }
    }
}

void blit_round(surface *dst, int x, int y, const surface *src, rect from, rect clip, int rad,
                int corners)
{
    from = rect_and(from, surface_rect(src));
    rect shape = mkrect(x, y, from.w, from.h);
    rect to = rect_and(rect_and(shape, clip), surface_rect(dst));
    if (rect_empty(to)) return;
    if (rad * 2 > shape.w) rad = shape.w / 2;
    if (rad * 2 > shape.h) rad = shape.h / 2;
    int sx = from.x + (to.x - x), sy = from.y + (to.y - y);
    for (int row = 0; row < to.h; row++) {
        int yy = to.y + row;
        uint32_t *d = dst->px + (long)yy * dst->stride;
        const uint32_t *sp = src->px + (long)(sy + row) * src->stride + sx - to.x;
        bool l, rt;
        if (rad <= 0 || !round_row(shape, rad, corners, yy, &l, &rt)) {
            memcpy(d + to.x, sp + to.x, (size_t)to.w * 4);
            continue;
        }
        for (int xx = to.x; xx < to.x + to.w; xx++) {
            int cov = 16;
            if ((l && xx < shape.x + rad) || (rt && xx >= shape.x + shape.w - rad))
                cov = coverage(shape, rad, corners, xx, yy);
            if (cov == 16) d[xx] = sp[xx];
            else if (cov) d[xx] = blend_cov(d[xx], 0xFF000000 | sp[xx], cov);
        }
    }
}

/* The shadow's darkness by squared distance (in half pixels) from the
 * rounded rect's inner box, worked out once for each shape of shadow. */
static struct { int rad, size, a; uint8_t *t; int n; } shade;

static const uint8_t *shade_table(int rad, int size, int a)
{
    if (shade.t && shade.rad == rad && shade.size == size && shade.a == a) return shade.t;
    int maxq = 2 * (rad + size) + 2;
    int n = maxq * maxq + 1;
    uint8_t *t = realloc(shade.t, (size_t)n);
    if (!t) return NULL;
    for (int q2 = 0; q2 < n; q2++) {
        int q = 0;                              /* half pixels: floor(sqrt(q2)) */
        while ((q + 1) * (q + 1) <= q2) q++;
        int d = q - 2 * rad;                    /* past the edge, in half pixels */
        int v;
        if (d <= 0) v = a;
        else if (d >= 2 * size) v = 0;
        else {
            int f = 2 * size - d;               /* fades as the square of the way left */
            v = a * f * f / (4 * size * size);
        }
        t[q2] = (uint8_t)v;
    }
    shade.t = t, shade.n = n, shade.rad = rad, shade.size = size, shade.a = a;
    return t;
}

void shadow_round(surface *s, rect r, int rad, int size, uint8_t a)
{
    const uint8_t *t = shade_table(rad, size, a);
    if (!t) return;
    rect out = mkrect(r.x - size, r.y - size, r.w + 2 * size, r.h + 2 * size);
    rect c = rect_and(out, surface_rect(s));
    /* The inner box: corners' centres.  Inside it, r covers everything. */
    int bx0 = r.x + rad, by0 = r.y + rad, bx1 = r.x + r.w - rad, by1 = r.y + r.h - rad;
    for (int y = c.y; y < c.y + c.h; y++) {
        uint32_t *p = s->px + (long)y * s->stride;
        int qy = 0, cy2 = 2 * y + 1;
        if (cy2 < 2 * by0) qy = 2 * by0 - cy2;
        else if (cy2 > 2 * by1) qy = cy2 - 2 * by1;
        for (int x = c.x; x < c.x + c.w; x++) {
            int cx2 = 2 * x + 1, qx = 0;
            if (cx2 < 2 * bx0) qx = 2 * bx0 - cx2;
            else if (cx2 > 2 * bx1) qx = cx2 - 2 * bx1;
            else if (qy == 0) { x = bx1 - 1; continue; }        /* under r */
            int q2 = qx * qx + qy * qy;
            if (q2 >= shade.n) continue;
            uint32_t v = t[q2];
            if (v) p[x] = blend(p[x], v << 24);
        }
    }
}

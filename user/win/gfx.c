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

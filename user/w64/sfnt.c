/*
 * sfnt.c: reading OpenType and TrueType font files, and drawing their
 * glyphs, for DirectWrite (dwrite.c).
 *
 * A font file is read where it lies (mapped, or in a buffer of the
 * program's): the table directory, then what DirectWrite reports from
 * the tables (names from 'name', weight, width and slope from 'OS/2',
 * metrics from 'head', 'hhea', 'OS/2' and 'post', character to glyph
 * from 'cmap' formats 4 and 12, advances from 'hmtx' and 'vmtx') and
 * the outlines of 'glyf' glyphs, composite ones included.  Fonts whose
 * outlines are in 'CFF ' are listed and measured but draw nothing.
 *
 * Outlines are drawn by summing, for each edge, the area it covers in
 * each pixel it crosses (as font-rs does), then a running sum along each
 * row: the coverage of every pixel, anti-aliased, nonzero winding for
 * contours that don't overlap and clamped where they do.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sfnt.h"

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static int16_t s16(const uint8_t *p) { return (int16_t)u16(p); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* the number of faces in a file: a collection (ttcf) has several */
int sfnt_face_count(const uint8_t *d, size_t n)
{
    if (n < 12) return 0;
    uint32_t tag = u32(d);
    if (tag == 0x74746366) {        /* 'ttcf' */
        uint32_t k = u32(d + 8);
        return n >= 12 + 4 * (size_t)k && k < 1000 ? (int)k : 0;
    }
    if (tag == 0x00010000 || tag == 0x4F54544F || tag == 0x74727565) return 1;     /* TrueType, 'OTTO', 'true' */
    return 0;
}

int sfnt_is_cff(const struct sfnt *f)
{
    return f->cff;
}

/* the table directory of face `index` */
int sfnt_open(struct sfnt *f, const uint8_t *d, size_t n, int index)
{
    memset(f, 0, sizeof *f);
    f->data = d;
    f->size = n;
    size_t off = 0;
    if (n >= 12 && u32(d) == 0x74746366) {
        if (index < 0 || (uint32_t)index >= u32(d + 8) || 12 + 4 * (size_t)index + 4 > n) return -1;
        off = u32(d + 12 + 4 * index);
    } else if (index != 0) {
        return -1;
    }
    if (off + 12 > n) return -1;
    f->cff = u32(d + off) == 0x4F54544F;
    int nt = u16(d + off + 4);
    if (off + 12 + 16 * (size_t)nt > n) return -1;
    f->dir = d + off + 12;
    f->ntables = nt;
    const uint8_t *head = sfnt_table(f, SFNT_TAG('h', 'e', 'a', 'd'), NULL);
    const uint8_t *maxp = sfnt_table(f, SFNT_TAG('m', 'a', 'x', 'p'), NULL);
    const uint8_t *hhea = sfnt_table(f, SFNT_TAG('h', 'h', 'e', 'a'), NULL);
    if (!head || !maxp) return -1;
    f->upem = u16(head + 18);
    if (f->upem < 16 || f->upem > 16384) f->upem = 1000;
    f->loca_long = s16(head + 50) != 0;
    f->xmin = s16(head + 36);
    f->ymin = s16(head + 38);
    f->xmax = s16(head + 40);
    f->ymax = s16(head + 42);
    f->mac_style = u16(head + 44);
    f->nglyphs = u16(maxp + 4);
    f->nhmetrics = hhea ? u16(hhea + 34) : 0;
    f->hhea_ascent = hhea ? s16(hhea + 4) : f->ymax;
    f->hhea_descent = hhea ? s16(hhea + 6) : f->ymin;
    f->hhea_gap = hhea ? s16(hhea + 8) : 0;
    const uint8_t *vhea = sfnt_table(f, SFNT_TAG('v', 'h', 'e', 'a'), NULL);
    f->nvmetrics = vhea ? u16(vhea + 34) : 0;
    f->glyf = sfnt_table(f, SFNT_TAG('g', 'l', 'y', 'f'), &f->glyf_len);
    f->loca = sfnt_table(f, SFNT_TAG('l', 'o', 'c', 'a'), &f->loca_len);
    f->hmtx = sfnt_table(f, SFNT_TAG('h', 'm', 't', 'x'), &f->hmtx_len);
    f->vmtx = sfnt_table(f, SFNT_TAG('v', 'm', 't', 'x'), &f->vmtx_len);
    f->os2 = sfnt_table(f, SFNT_TAG('O', 'S', '/', '2'), &f->os2_len);
    /* the best character map: full Unicode, then the BMP, then symbols */
    uint32_t cl;
    const uint8_t *cmap = sfnt_table(f, SFNT_TAG('c', 'm', 'a', 'p'), &cl);
    if (cmap && cl >= 4) {
        int best = 0;
        for (int i = 0, k = u16(cmap + 2); i < k && 4 + 8 * (size_t)i + 8 <= cl; i++) {
            const uint8_t *e = cmap + 4 + 8 * i;
            uint16_t pid = u16(e), eid = u16(e + 2);
            uint32_t so = u32(e + 4);
            if (so + 4 > cl) continue;
            uint16_t fmt = u16(cmap + so);
            int score = 0;
            if (fmt == 12 && ((pid == 3 && eid == 10) || pid == 0)) score = 4;
            else if (fmt == 4 && ((pid == 3 && eid == 1) || pid == 0)) score = 3;
            else if (fmt == 4 && pid == 3 && eid == 0) {
                score = 2;
            }
            if (score > best) {
                best = score;
                f->cmap = cmap + so;
                f->cmap_len = cl - so;
                f->symbol = score == 2;
            }
        }
    }
    return 0;
}

const uint8_t *sfnt_table(const struct sfnt *f, uint32_t tag, uint32_t *len)
{
    for (int i = 0; i < f->ntables; i++) {
        const uint8_t *e = f->dir + 16 * i;
        if (u32(e) != tag) continue;
        uint32_t off = u32(e + 8), l = u32(e + 12);
        if ((size_t)off + l > f->size) return NULL;
        if (len) *len = l;
        return f->data + off;
    }
    return NULL;
}

/* ---- characters to glyphs ---- */

uint16_t sfnt_glyph(const struct sfnt *f, uint32_t cp)
{
    const uint8_t *c = f->cmap;
    if (!c) return 0;
    if (f->symbol && cp < 0x100) cp |= 0xF000;      /* a symbol font's characters live at U+F0xx */
    uint16_t fmt = u16(c);
    if (fmt == 4) {
        if (cp > 0xffff || f->cmap_len < 14) return 0;
        int segs = u16(c + 6) / 2;
        if (14 + 8 * (size_t)segs + 2 > f->cmap_len) return 0;
        const uint8_t *ends = c + 14, *starts = ends + 2 * segs + 2, *deltas = starts + 2 * segs,
                      *ranges = deltas + 2 * segs;
        int lo = 0, hi = segs - 1;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (u16(ends + 2 * mid) < cp) lo = mid + 1;
            else hi = mid;
        }
        if (u16(ends + 2 * lo) < cp || u16(starts + 2 * lo) > cp) return 0;
        uint16_t ro = u16(ranges + 2 * lo);
        if (!ro) return (uint16_t)(cp + u16(deltas + 2 * lo));
        const uint8_t *g = ranges + 2 * lo + ro + 2 * (cp - u16(starts + 2 * lo));
        if (g + 2 > c + f->cmap_len) return 0;
        uint16_t v = u16(g);
        return v ? (uint16_t)(v + u16(deltas + 2 * lo)) : 0;
    }
    if (fmt == 12) {
        if (f->cmap_len < 16) return 0;
        uint32_t n = u32(c + 12);
        if (16 + 12 * (size_t)n > f->cmap_len) return 0;
        uint32_t lo = 0, hi = n;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            const uint8_t *g = c + 16 + 12 * mid;
            if (u32(g + 4) < cp) lo = mid + 1;
            else if (u32(g) > cp) hi = mid;
            else return (uint16_t)(u32(g + 8) + (cp - u32(g)));
        }
    }
    return 0;
}

/* ---- metrics ---- */

void sfnt_hmetrics(const struct sfnt *f, uint16_t g, int *advance, int *lsb)
{
    *advance = 0;
    *lsb = 0;
    if (!f->hmtx || !f->nhmetrics) return;
    uint32_t n = f->nhmetrics;
    if (g < n) {
        if (4 * (size_t)g + 4 <= f->hmtx_len) {
            *advance = u16(f->hmtx + 4 * g);
            *lsb = s16(f->hmtx + 4 * g + 2);
        }
    } else {
        if (4 * (size_t)n <= f->hmtx_len) *advance = u16(f->hmtx + 4 * (n - 1));
        size_t o = 4 * (size_t)n + 2 * (size_t)(g - n);
        if (o + 2 <= f->hmtx_len) *lsb = s16(f->hmtx + o);
    }
}

int sfnt_vmetrics(const struct sfnt *f, uint16_t g, int *advance, int *tsb)
{
    if (!f->vmtx || !f->nvmetrics) return 0;
    uint32_t n = f->nvmetrics;
    size_t i = g < n ? g : n - 1;
    if (4 * i + 4 > f->vmtx_len) return 0;
    *advance = u16(f->vmtx + 4 * i);
    *tsb = g < n ? s16(f->vmtx + 4 * i + 2) : 0;
    return 1;
}

/* the glyph's data in 'glyf', or NULL for an empty glyph */
static const uint8_t *glyph_data(const struct sfnt *f, uint16_t g, uint32_t *len)
{
    if (!f->glyf || !f->loca || g >= f->nglyphs) return NULL;
    uint32_t a, b;
    if (f->loca_long) {
        if (4 * (size_t)g + 8 > f->loca_len) return NULL;
        a = u32(f->loca + 4 * g);
        b = u32(f->loca + 4 * g + 4);
    } else {
        if (2 * (size_t)g + 4 > f->loca_len) return NULL;
        a = 2u * u16(f->loca + 2 * g);
        b = 2u * u16(f->loca + 2 * g + 2);
    }
    if (b <= a || b > f->glyf_len || b - a < 10) return NULL;
    *len = b - a;
    return f->glyf + a;
}

int sfnt_glyph_box(const struct sfnt *f, uint16_t g, int *xmin, int *ymin, int *xmax, int *ymax)
{
    uint32_t len;
    const uint8_t *p = glyph_data(f, g, &len);
    if (!p) {
        *xmin = *ymin = *xmax = *ymax = 0;
        return 0;
    }
    *xmin = s16(p + 2);
    *ymin = s16(p + 4);
    *xmax = s16(p + 6);
    *ymax = s16(p + 8);
    return 1;
}

/* ---- outlines ---- */

/* a point of an outline, transformed: x' = a*x + c*y + e, y' = b*x + d*y + f */
struct xf {
    float a, b, c, d, e, f;
};

static void emit_contour(const float *xs, const float *ys, const uint8_t *on, int n, const struct sfnt_sink *s)
{
    if (n < 2) return;
    /* start at an on-curve point, or between two off-curve ones */
    int start = -1;
    for (int i = 0; i < n; i++)
        if (on[i]) {
            start = i;
            break;
        }
    float sx, sy;
    if (start < 0) {
        sx = (xs[0] + xs[1]) / 2;
        sy = (ys[0] + ys[1]) / 2;
        start = 0;
    } else {
        sx = xs[start];
        sy = ys[start];
        start++;
    }
    s->move(s->ctx, sx, sy);
    float px = sx, py = sy;
    int have_ctrl = 0;
    float cx = 0, cy = 0;
    for (int k = 0; k < n; k++) {
        int i = (start + k) % n;
        float x = xs[i], y = ys[i];
        if (on[i]) {
            if (have_ctrl) s->quad(s->ctx, cx, cy, x, y);
            else s->line(s->ctx, x, y);
            have_ctrl = 0;
            px = x;
            py = y;
        } else {
            if (have_ctrl) {
                float mx = (cx + x) / 2, my = (cy + y) / 2;
                s->quad(s->ctx, cx, cy, mx, my);
                px = mx;
                py = my;
            }
            cx = x;
            cy = y;
            have_ctrl = 1;
        }
    }
    if (have_ctrl) s->quad(s->ctx, cx, cy, sx, sy);
    else if (px != sx || py != sy) s->line(s->ctx, sx, sy);
    s->close(s->ctx);
}

static int outline(const struct sfnt *f, uint16_t g, const struct xf *t, const struct sfnt_sink *s, int depth)
{
    uint32_t len;
    const uint8_t *p = glyph_data(f, g, &len);
    if (!p) return 0;
    const uint8_t *end = p + len;
    int nc = s16(p);
    if (nc >= 0) {
        const uint8_t *q = p + 10;
        if (q + 2 * (size_t)nc + 2 > end) return -1;
        int npts = nc ? u16(q + 2 * (nc - 1)) + 1 : 0;
        const uint8_t *ends = q;
        q += 2 * nc;
        q += 2 + u16(q);                /* the instructions */
        if (q > end || npts > 65535) return -1;
        uint8_t *flags = malloc((size_t)npts + 1);
        float *xs = malloc(sizeof(float) * ((size_t)npts + 1)), *ys = malloc(sizeof(float) * ((size_t)npts + 1));
        if (!flags || !xs || !ys) {
            free(flags), free(xs), free(ys);
            return -1;
        }
        for (int i = 0; i < npts;) {
            if (q >= end) goto bad;
            uint8_t fl = *q++;
            int rep = 1;
            if (fl & 8) {
                if (q >= end) goto bad;
                rep += *q++;
            }
            while (rep-- && i < npts) flags[i++] = fl;
        }
        int v = 0;
        for (int i = 0; i < npts; i++) {
            uint8_t fl = flags[i];
            if (fl & 2) {
                if (q >= end) goto bad;
                v += (fl & 16) ? *q : -*q;
                q++;
            } else if (!(fl & 16)) {
                if (q + 2 > end) goto bad;
                v += s16(q);
                q += 2;
            }
            xs[i] = (float)v;
        }
        v = 0;
        for (int i = 0; i < npts; i++) {
            uint8_t fl = flags[i];
            if (fl & 4) {
                if (q >= end) goto bad;
                v += (fl & 32) ? *q : -*q;
                q++;
            } else if (!(fl & 32)) {
                if (q + 2 > end) goto bad;
                v += s16(q);
                q += 2;
            }
            ys[i] = (float)v;
        }
        for (int i = 0; i < npts; i++) {
            float x = xs[i], y = ys[i];
            xs[i] = t->a * x + t->c * y + t->e;
            ys[i] = t->b * x + t->d * y + t->f;
            flags[i] &= 1;
        }
        int first = 0;
        for (int c = 0; c < nc; c++) {
            int last = u16(ends + 2 * c);
            if (last < first || last >= npts) break;
            emit_contour(xs + first, ys + first, flags + first, last - first + 1, s);
            first = last + 1;
        }
        free(flags), free(xs), free(ys);
        return 0;
    bad:
        free(flags), free(xs), free(ys);
        return -1;
    }
    /* a composite glyph: other glyphs, each moved and scaled */
    if (depth > 8) return -1;
    const uint8_t *q = p + 10;
    for (;;) {
        if (q + 4 > end) return -1;
        uint16_t fl = u16(q), cg = u16(q + 2);
        q += 4;
        float dx, dy;
        if (fl & 1) {
            if (q + 4 > end) return -1;
            dx = s16(q);
            dy = s16(q + 2);
            q += 4;
        } else {
            if (q + 2 > end) return -1;
            dx = (int8_t)q[0];
            dy = (int8_t)q[1];
            q += 2;
        }
        float a = 1, b = 0, c = 0, d = 1;
        if (fl & 8) {
            if (q + 2 > end) return -1;
            a = d = s16(q) / 16384.0f;
            q += 2;
        } else if (fl & 0x40) {
            if (q + 4 > end) return -1;
            a = s16(q) / 16384.0f;
            d = s16(q + 2) / 16384.0f;
            q += 4;
        } else if (fl & 0x80) {
            if (q + 8 > end) return -1;
            a = s16(q) / 16384.0f;
            b = s16(q + 2) / 16384.0f;
            c = s16(q + 4) / 16384.0f;
            d = s16(q + 6) / 16384.0f;
            q += 8;
        }
        if (!(fl & 2)) dx = dy = 0;     /* point matching: not supported; placed at the origin */
        struct xf u = {
            t->a * a + t->c * b, t->b * a + t->d * b, t->a * c + t->c * d, t->b * c + t->d * d,
            t->a * dx + t->c * dy + t->e, t->b * dx + t->d * dy + t->f,
        };
        if (outline(f, cg, &u, s, depth + 1) < 0) return -1;
        if (!(fl & 0x20)) break;
    }
    return 0;
}

int sfnt_outline(const struct sfnt *f, uint16_t g, float scale, float ox, float oy, int flip_y,
                 const struct sfnt_sink *s)
{
    struct xf t = {scale, 0, 0, flip_y ? -scale : scale, ox, oy};
    return outline(f, g, &t, s, 0);
}

/* ---- drawing ---- */

struct raster {
    float *acc;
    int w, h;
};

static void draw_line(struct raster *r, float x0, float y0, float x1, float y1)
{
    if (fabsf(y0 - y1) < 1e-6f) return;
    float dir = 1;
    if (y0 > y1) {
        float t;
        t = x0, x0 = x1, x1 = t;
        t = y0, y0 = y1, y1 = t;
        dir = -1;
    }
    float dxdy = (x1 - x0) / (y1 - y0);
    float x = x0;
    if (y0 < 0) {
        x -= y0 * dxdy;
        y0 = 0;
    }
    int ystart = (int)y0, yend = (int)ceilf(y1);
    if (yend > r->h) yend = r->h;
    for (int y = ystart; y < yend; y++) {
        float *row = r->acc + (size_t)y * (r->w + 2);
        float dy = fminf((float)(y + 1), y1) - fmaxf((float)y, y0);
        float xnext = x + dxdy * dy;
        float d = dy * dir;
        float xa = x < xnext ? x : xnext, xb = x < xnext ? xnext : x;
        if (xa < 0) xa = 0;
        if (xb < 0) xb = 0;
        if (xa > r->w) xa = (float)r->w;
        if (xb > r->w) xb = (float)r->w;
        float xaf = floorf(xa);
        int xai = (int)xaf;
        float xbc = ceilf(xb);
        int xbi = (int)xbc;
        if (xbi <= xai + 1) {
            float xmf = 0.5f * (xa + xb) - xaf;
            row[xai] += d - d * xmf;
            row[xai + 1] += d * xmf;
        } else {
            float s = 1.0f / (xb - xa);
            float x0f = xa - xaf;
            float a0 = 0.5f * s * (1 - x0f) * (1 - x0f);
            float x1f = xb - xbc + 1;
            float am = 0.5f * s * x1f * x1f;
            row[xai] += d * a0;
            if (xbi == xai + 2) {
                row[xai + 1] += d * (1 - a0 - am);
            } else {
                float a1 = s * (1.5f - x0f);
                row[xai + 1] += d * (a1 - a0);
                for (int xi = xai + 2; xi < xbi - 1; xi++) row[xi] += d * s;
                float a2 = a1 + (float)(xbi - xai - 3) * s;
                row[xbi - 1] += d * (1 - a2 - am);
            }
            row[xbi] += d * am;
        }
        x = xnext;
    }
}

struct pen {
    struct raster *r;
    float x, y, sx, sy;
};

static void r_move(void *c, float x, float y)
{
    struct pen *p = c;
    p->x = p->sx = x;
    p->y = p->sy = y;
}

static void r_line(void *c, float x, float y)
{
    struct pen *p = c;
    draw_line(p->r, p->x, p->y, x, y);
    p->x = x;
    p->y = y;
}

/* a quadratic curve as enough straight pieces to look smooth */
static void r_quad(void *c, float cx, float cy, float x, float y)
{
    struct pen *p = c;
    float ddx = p->x - 2 * cx + x, ddy = p->y - 2 * cy + y;
    float dd = sqrtf(ddx * ddx + ddy * ddy);
    int n = 1 + (int)sqrtf(dd * 4);
    if (n > 32) n = 32;
    float x0 = p->x, y0 = p->y;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        float nx = u * u * x0 + 2 * u * t * cx + t * t * x;
        float ny = u * u * y0 + 2 * u * t * cy + t * t * y;
        r_line(c, nx, ny);
    }
}

static void r_close(void *c)
{
    struct pen *p = c;
    if (p->x != p->sx || p->y != p->sy) r_line(c, p->sx, p->sy);
}

/* glyph g at scale (pixels per font unit), its origin at (ox, oy) in the
 * w x h coverage buffer `out` (one byte a pixel, added to what is there) */
int sfnt_draw(const struct sfnt *f, uint16_t g, float scale, float ox, float oy, uint8_t *out, int w, int h,
              long stride)
{
    struct raster r = {calloc((size_t)(w + 2) * ((size_t)h + 1), sizeof(float)), w, h};
    if (!r.acc) return -1;
    struct pen p = {&r, 0, 0, 0, 0};
    struct sfnt_sink s = {&p, r_move, r_line, r_quad, r_close};
    int rc = sfnt_outline(f, g, scale, ox, oy, 1, &s);
    for (int y = 0; y < h; y++) {
        float a = 0;
        const float *row = r.acc + (size_t)y * (w + 2);
        uint8_t *o = out + (long)y * stride;
        for (int x = 0; x < w; x++) {
            a += row[x];
            float v = fabsf(a);
            int c = v >= 1 ? 255 : (int)(v * 255 + 0.5f);
            int sum = o[x] + c;
            o[x] = (uint8_t)(sum > 255 ? 255 : sum);
        }
    }
    free(r.acc);
    return rc;
}

/* ---- names ---- */

/* each name record of the given ID: its platform, language and text as
 * UTF-16 (malloc'd), for cb; returns how many there were */
int sfnt_names(const struct sfnt *f, int id, void (*cb)(void *ctx, int platform, int lang, const uint16_t *s, int n),
               void *ctx)
{
    uint32_t len;
    const uint8_t *t = sfnt_table(f, SFNT_TAG('n', 'a', 'm', 'e'), &len);
    if (!t || len < 6) return 0;
    int count = u16(t + 2), strings = u16(t + 4), found = 0;
    for (int i = 0; i < count && 6 + 12 * (size_t)i + 12 <= len; i++) {
        const uint8_t *r = t + 6 + 12 * i;
        int pid = u16(r), eid = u16(r + 2), lang = u16(r + 4), nid = u16(r + 6), n = u16(r + 8), off = u16(r + 10);
        if (nid != id || (size_t)strings + off + n > len) continue;
        const uint8_t *s = t + strings + off;
        uint16_t buf[512];
        int k = 0;
        if (pid == 3 || pid == 0) {
            if (pid == 3 && eid != 1 && eid != 10 && eid != 0) continue;
            for (int j = 0; j + 1 < n && k < 511; j += 2) buf[k++] = u16(s + j);
        } else if (pid == 1 && eid == 0) {
            for (int j = 0; j < n && k < 511; j++) buf[k++] = s[j] < 0x80 ? s[j] : '?';
        } else {
            continue;
        }
        buf[k] = 0;
        cb(ctx, pid, lang, buf, k);
        found++;
    }
    return found;
}

/* ---- OS/2 ---- */

int sfnt_weight(const struct sfnt *f)
{
    if (f->os2 && f->os2_len >= 6) {
        int w = u16(f->os2 + 4);
        if (w >= 1 && w <= 9) w *= 100;     /* some old fonts give 1 to 9 */
        if (w >= 1 && w <= 999) return w;
    }
    return (f->mac_style & 1) ? 700 : 400;
}

int sfnt_width(const struct sfnt *f)
{
    if (f->os2 && f->os2_len >= 8) {
        int w = u16(f->os2 + 6);
        if (w >= 1 && w <= 9) return w;
    }
    return 5;
}

/* 0 upright, 1 oblique, 2 italic */
int sfnt_slope(const struct sfnt *f)
{
    if (f->os2 && f->os2_len >= 64) {
        uint16_t sel = u16(f->os2 + 62);
        if (sel & 0x200) return 1;
        if (sel & 1) return 2;
        return 0;
    }
    return (f->mac_style & 2) ? 2 : 0;
}

void sfnt_metrics(const struct sfnt *f, struct sfnt_metrics *m)
{
    memset(m, 0, sizeof *m);
    m->upem = f->upem;
    const uint8_t *o = f->os2;
    if (o && f->os2_len >= 78) {
        m->ascent = u16(o + 74);                    /* usWinAscent */
        m->descent = u16(o + 76);                   /* usWinDescent */
        int typo_asc = s16(o + 68), typo_desc = s16(o + 70);
        m->line_gap = (int)f->hhea_ascent - f->hhea_descent + f->hhea_gap - (m->ascent + m->descent);
        if (m->line_gap < 0) m->line_gap = 0;
        if (u16(o + 62) & 0x80) {                   /* USE_TYPO_METRICS */
            m->ascent = typo_asc;
            m->descent = -typo_desc;
            m->line_gap = s16(o + 72);
        }
        m->strike_size = (int)u16(o + 26);
        m->strike_pos = s16(o + 28);
        if (u16(o) >= 2 && f->os2_len >= 90) {
            m->x_height = s16(o + 86);
            m->cap_height = s16(o + 88);
        }
    } else {
        m->ascent = f->hhea_ascent;
        m->descent = -f->hhea_descent;
        m->line_gap = f->hhea_gap;
    }
    if (m->ascent <= 0 && m->descent <= 0) {
        m->ascent = f->ymax;
        m->descent = -f->ymin;
    }
    if (!m->cap_height) {
        int xa, ya, xb, yb;
        if (sfnt_glyph_box(f, sfnt_glyph(f, 'H'), &xa, &ya, &xb, &yb)) m->cap_height = yb;
        else m->cap_height = m->ascent * 7 / 10;
    }
    if (!m->x_height) {
        int xa, ya, xb, yb;
        if (sfnt_glyph_box(f, sfnt_glyph(f, 'x'), &xa, &ya, &xb, &yb)) m->x_height = yb;
        else m->x_height = m->cap_height * 2 / 3;
    }
    uint32_t pl;
    const uint8_t *post = sfnt_table(f, SFNT_TAG('p', 'o', 's', 't'), &pl);
    if (post && pl >= 12) {
        m->underline_pos = s16(post + 8);
        m->underline_size = s16(post + 10);
    }
    if (!m->underline_size) {
        m->underline_size = f->upem / 14;
        m->underline_pos = -(int)f->upem / 10;
    }
    if (!m->strike_size) {
        m->strike_size = m->underline_size;
        m->strike_pos = m->x_height / 2;
    }
}

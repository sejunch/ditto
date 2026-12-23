/*
 * sfnt.c: reading OpenType and TrueType font files, and drawing their
 * glyphs, for DirectWrite (dwrite.c).
 *
 * A font file is read where it lies (mapped, or in a buffer of the
 * program's): the table directory, then what DirectWrite reports from
 * the tables (names from 'name', weight, width and slope from 'OS/2',
 * metrics from 'head', 'hhea', 'OS/2' and 'post', character to glyph
 * from 'cmap' formats 4 and 12, advances from 'hmtx' and 'vmtx') and
 * the outlines of 'glyf' glyphs, composite ones included.  The outlines of
 * 'CFF ' fonts (Type 2 charstrings, CID-keyed ones included) are read too.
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

static void cff_init(struct sfnt *f);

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
    if (f->cff) cff_init(f);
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

static int cff_box(const struct sfnt *f, uint16_t g, int *xmin, int *ymin, int *xmax, int *ymax);

int sfnt_glyph_box(const struct sfnt *f, uint16_t g, int *xmin, int *ymin, int *xmax, int *ymax)
{
    if (f->cff) return cff_box(f, g, xmin, ymin, xmax, ymax);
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

/* ---- CFF outlines (the Compact Font Format, Adobe TN 5176, and Type 2
 * charstrings, TN 5177) ---- */

/* an INDEX at off: how many objects, and where object i lies */
static int idx_count(const struct sfnt *f, uint32_t off)
{
    if (!off || off + 2 > f->cff_len) return 0;
    return u16(f->cffd + off);
}

static uint32_t idx_offset(const uint8_t *p, int size)
{
    uint32_t v = 0;
    for (int i = 0; i < size; i++) v = v << 8 | p[i];
    return v;
}

static const uint8_t *idx_get(const struct sfnt *f, uint32_t off, int i, uint32_t *len)
{
    int n = idx_count(f, off);
    if (i < 0 || i >= n || off + 3 > f->cff_len) return NULL;
    int size = f->cffd[off + 2];
    if (size < 1 || size > 4) return NULL;
    uint32_t table = off + 3, data = table + (uint32_t)(n + 1) * size - 1;
    if (table + (uint32_t)(n + 1) * size > f->cff_len) return NULL;
    uint32_t a = idx_offset(f->cffd + table + (uint32_t)i * size, size);
    uint32_t b = idx_offset(f->cffd + table + (uint32_t)(i + 1) * size, size);
    if (b < a || (uint64_t)data + b > f->cff_len) return NULL;
    *len = b - a;
    return f->cffd + data + a;
}

/* the offset just after an INDEX */
static uint32_t idx_end(const struct sfnt *f, uint32_t off)
{
    int n = idx_count(f, off);
    if (!n) return off + 2;
    if (off + 3 > f->cff_len) return f->cff_len;
    int size = f->cffd[off + 2];
    if (size < 1 || size > 4 || off + 3 + (uint32_t)(n + 1) * size > f->cff_len) return f->cff_len;
    uint32_t last = idx_offset(f->cffd + off + 3 + (uint32_t)n * size, size);
    return off + 3 + (uint32_t)(n + 1) * size - 1 + last;
}

/* the operands of operator op in a DICT (two-byte operators as 1200 + b1);
 * how many there were, or -1 when op isn't there */
static int dict_find(const uint8_t *p, uint32_t len, int op, double *vals, int max)
{
    double st[48];
    int n = 0;
    const uint8_t *e = p + len;
    while (p < e) {
        int b = *p++;
        if (b <= 21) {
            int o = b;
            if (b == 12) {
                if (p >= e) break;
                o = 1200 + *p++;
            }
            if (o == op) {
                for (int i = 0; i < n && i < max; i++) vals[i] = st[i];
                return n;
            }
            n = 0;
        } else if (b == 28 || b == 29 || b == 30 || (b >= 32 && b <= 254)) {
            double v = 0;
            if (b == 28) {
                if (e - p < 2) break;
                v = (int16_t)u16(p);
                p += 2;
            } else if (b == 29) {
                if (e - p < 4) break;
                v = (int32_t)u32(p);
                p += 4;
            } else if (b == 30) {
                /* a real number, in nibbles: read, not needed exactly */
                char buf[64];
                int k = 0, done = 0;
                while (p < e && !done) {
                    int byte = *p++;
                    for (int h = 0; h < 2 && !done; h++) {
                        int nb = h ? byte & 15 : byte >> 4;
                        if (nb <= 9 && k < 60) buf[k++] = (char)('0' + nb);
                        else if (nb == 0xa && k < 60) buf[k++] = '.';
                        else if (nb == 0xb && k < 60) buf[k++] = 'E';
                        else if (nb == 0xc && k < 59) buf[k++] = 'E', buf[k++] = '-';
                        else if (nb == 0xe && k < 60) buf[k++] = '-';
                        else if (nb == 0xf) done = 1;
                    }
                }
                buf[k] = 0;
                v = strtod(buf, NULL);
            } else if (b <= 246) {
                v = b - 139;
            } else if (b <= 250) {
                if (p >= e) break;
                v = (b - 247) * 256 + *p++ + 108;
            } else {
                if (p >= e) break;
                v = -(b - 251) * 256 - *p++ - 108;
            }
            if (n < 48) st[n++] = v;
        } else {
            break;
        }
    }
    return -1;
}

/* the local subroutines of a Private DICT given as (size, offset) */
static uint32_t private_subrs(const struct sfnt *f, const uint8_t *dict, uint32_t len)
{
    double v[2];
    if (dict_find(dict, len, 18, v, 2) != 2) return 0;
    uint32_t size = (uint32_t)v[0], off = (uint32_t)v[1];
    if (off >= f->cff_len || size > f->cff_len - off) return 0;
    double s[1];
    if (dict_find(f->cffd + off, size, 19, s, 1) != 1) return 0;
    uint32_t subrs = off + (uint32_t)s[0];
    return subrs < f->cff_len ? subrs : 0;
}

static void cff_init(struct sfnt *f)
{
    f->cffd = sfnt_table(f, SFNT_TAG('C', 'F', 'F', ' '), &f->cff_len);
    if (!f->cffd || f->cff_len < 4 || f->cffd[0] != 1) {
        f->cffd = NULL;
        return;
    }
    uint32_t names = f->cffd[2];
    uint32_t top = idx_end(f, names);
    uint32_t strings = idx_end(f, top);
    f->gsubr_off = idx_end(f, strings);
    if (f->gsubr_off + 2 > f->cff_len) f->gsubr_off = 0;
    uint32_t tl;
    const uint8_t *td = idx_get(f, top, 0, &tl);
    double v[2];
    if (!td || dict_find(td, tl, 17, v, 1) != 1) {
        f->cffd = NULL;
        return;
    }
    f->cs_off = (uint32_t)v[0];
    if (dict_find(td, tl, 1206, v, 1) == 1 && v[0] != 2) {     /* CharstringType 1 isn't read */
        f->cffd = NULL;
        return;
    }
    f->lsubr_off = private_subrs(f, td, tl);
    if (dict_find(td, tl, 1236, v, 1) == 1) f->fdarray_off = (uint32_t)v[0];
    if (dict_find(td, tl, 1237, v, 1) == 1) f->fdselect_off = (uint32_t)v[0];
}

/* the local subroutines glyph g calls: a CID font's are its FD's */
static uint32_t glyph_subrs(const struct sfnt *f, uint16_t g)
{
    if (!f->fdarray_off || !f->fdselect_off || f->fdselect_off >= f->cff_len) return f->lsubr_off;
    const uint8_t *p = f->cffd + f->fdselect_off, *e = f->cffd + f->cff_len;
    int fd = -1;
    if (p[0] == 0) {
        if (p + 1 + g < e) fd = p[1 + g];
    } else if (p[0] == 3 && e - p >= 3) {
        int n = u16(p + 1);
        const uint8_t *r = p + 3;
        for (int i = 0; i < n && r + 5 <= e; i++, r += 3)
            if (g >= u16(r) && g < u16(r + 3)) {
                fd = r[2];
                break;
            }
    }
    if (fd < 0) return 0;
    uint32_t dl;
    const uint8_t *d = idx_get(f, f->fdarray_off, fd, &dl);
    return d ? private_subrs(f, d, dl) : 0;
}

static int subr_bias(int n)
{
    return n < 1240 ? 107 : n < 33900 ? 1131 : 32768;
}

struct cs {
    const struct sfnt *f;
    const struct xf *t;
    const struct sfnt_sink *s;
    uint32_t lsubrs;
    float st[48];
    int sp;
    float x, y;
    int nhints, open, width_done, ended;
};

static void cs_point(const struct cs *c, float x, float y, float *ox, float *oy)
{
    *ox = c->t->a * x + c->t->c * y + c->t->e;
    *oy = c->t->b * x + c->t->d * y + c->t->f;
}

static void cs_move(struct cs *c, float dx, float dy)
{
    if (c->open) c->s->close(c->s->ctx);
    c->x += dx;
    c->y += dy;
    float px, py;
    cs_point(c, c->x, c->y, &px, &py);
    c->s->move(c->s->ctx, px, py);
    c->open = 1;
}

static void cs_line(struct cs *c, float dx, float dy)
{
    c->x += dx;
    c->y += dy;
    float px, py;
    cs_point(c, c->x, c->y, &px, &py);
    c->s->line(c->s->ctx, px, py);
}

static void cs_curve(struct cs *c, float dx1, float dy1, float dx2, float dy2, float dx3, float dy3)
{
    float x1 = c->x + dx1, y1 = c->y + dy1;
    float x2 = x1 + dx2, y2 = y1 + dy2;
    c->x = x2 + dx3;
    c->y = y2 + dy3;
    float p[6];
    cs_point(c, x1, y1, &p[0], &p[1]);
    cs_point(c, x2, y2, &p[2], &p[3]);
    cs_point(c, c->x, c->y, &p[4], &p[5]);
    if (c->s->cubic) {
        c->s->cubic(c->s->ctx, p[0], p[1], p[2], p[3], p[4], p[5]);
    } else {
        /* the curve as straight pieces, for a sink that takes none */
        float sx, sy;
        cs_point(c, x1 - dx1, y1 - dy1, &sx, &sy);
        for (int i = 1; i <= 8; i++) {
            float t = i / 8.0f, u = 1 - t;
            float qx = u * u * u * sx + 3 * u * u * t * p[0] + 3 * u * t * t * p[2] + t * t * t * p[4];
            float qy = u * u * u * sy + 3 * u * u * t * p[1] + 3 * u * t * t * p[3] + t * t * t * p[5];
            c->s->line(c->s->ctx, qx, qy);
        }
    }
}

/* the width before the first stack-clearing operator, when there is one:
 * an operator that takes an even count of operands has it when the count
 * is odd (odd_width), one that takes an odd count when it is even */
static int cs_args(struct cs *c, int odd_width)
{
    int base = 0;
    if (!c->width_done) {
        if ((c->sp & 1) == odd_width) base = 1;
        c->width_done = 1;
    }
    return base;
}

static int cs_run(struct cs *c, const uint8_t *p, uint32_t len, int depth)
{
    if (depth > 10) return -1;
    const uint8_t *e = p + len;
    while (p < e && !c->ended) {
        int b = *p++;
        if (b >= 32 || b == 28 || b == 255) {
            float v;
            if (b == 28) {
                if (e - p < 2) return -1;
                v = (int16_t)u16(p);
                p += 2;
            } else if (b == 255) {
                if (e - p < 4) return -1;
                v = (int32_t)u32(p) / 65536.0f;
                p += 4;
            } else if (b <= 246) {
                v = (float)(b - 139);
            } else if (b <= 250) {
                if (p >= e) return -1;
                v = (float)((b - 247) * 256 + *p++ + 108);
            } else {
                if (p >= e) return -1;
                v = (float)(-(b - 251) * 256 - *p++ - 108);
            }
            if (c->sp >= 48) return -1;
            c->st[c->sp++] = v;
            continue;
        }
        float *a = c->st;
        int n = c->sp, i;
        switch (b) {
        case 1:                 /* hstem */
        case 3:                 /* vstem */
        case 18:                /* hstemhm */
        case 23:                /* vstemhm */
            i = cs_args(c, 1);
            c->nhints += (n - i) / 2;
            c->sp = 0;
            break;
        case 19:                /* hintmask */
        case 20:                /* cntrmask */
            i = cs_args(c, 1);
            c->nhints += (n - i) / 2;
            p += (c->nhints + 7) / 8;
            c->sp = 0;
            break;
        case 21:                /* rmoveto */
            i = cs_args(c, 1);
            if (n - i >= 2) cs_move(c, a[i], a[i + 1]);
            c->sp = 0;
            break;
        case 22:                /* hmoveto */
            i = cs_args(c, 0);
            if (n - i >= 1) cs_move(c, a[i], 0);
            c->sp = 0;
            break;
        case 4:                 /* vmoveto */
            i = cs_args(c, 0);
            if (n - i >= 1) cs_move(c, 0, a[i]);
            c->sp = 0;
            break;
        case 5:                 /* rlineto */
            for (i = 0; i + 1 < n; i += 2) cs_line(c, a[i], a[i + 1]);
            c->sp = 0;
            break;
        case 6:                 /* hlineto */
        case 7:                 /* vlineto */
            for (i = 0; i < n; i++) {
                if ((i & 1) == (b == 7)) cs_line(c, a[i], 0);
                else cs_line(c, 0, a[i]);
            }
            c->sp = 0;
            break;
        case 8:                 /* rrcurveto */
            for (i = 0; i + 5 < n; i += 6) cs_curve(c, a[i], a[i + 1], a[i + 2], a[i + 3], a[i + 4], a[i + 5]);
            c->sp = 0;
            break;
        case 24:                /* rcurveline */
            for (i = 0; i + 5 < n - 2; i += 6) cs_curve(c, a[i], a[i + 1], a[i + 2], a[i + 3], a[i + 4], a[i + 5]);
            if (i + 1 < n) cs_line(c, a[i], a[i + 1]);
            c->sp = 0;
            break;
        case 25:                /* rlinecurve */
            for (i = 0; i + 1 < n - 6; i += 2) cs_line(c, a[i], a[i + 1]);
            if (i + 5 < n) cs_curve(c, a[i], a[i + 1], a[i + 2], a[i + 3], a[i + 4], a[i + 5]);
            c->sp = 0;
            break;
        case 26:                /* vvcurveto */
            i = 0;
            {
                float dx1 = 0;
                if (n & 1) dx1 = a[i++];
                for (; i + 3 < n; i += 4) {
                    cs_curve(c, dx1, a[i], a[i + 1], a[i + 2], 0, a[i + 3]);
                    dx1 = 0;
                }
            }
            c->sp = 0;
            break;
        case 27:                /* hhcurveto */
            i = 0;
            {
                float dy1 = 0;
                if (n & 1) dy1 = a[i++];
                for (; i + 3 < n; i += 4) {
                    cs_curve(c, a[i], dy1, a[i + 1], a[i + 2], a[i + 3], 0);
                    dy1 = 0;
                }
            }
            c->sp = 0;
            break;
        case 30:                /* vhcurveto */
        case 31:                /* hvcurveto */
        {
            int h = b == 31;
            for (i = 0; i + 3 < n; i += 4) {
                float last = n - i == 5 ? a[i + 4] : 0;
                if (h) cs_curve(c, a[i], 0, a[i + 1], a[i + 2], last, a[i + 3]);
                else cs_curve(c, 0, a[i], a[i + 1], a[i + 2], a[i + 3], last);
                h = !h;
            }
            c->sp = 0;
            break;
        }
        case 10:                /* callsubr */
        case 29:                /* callgsubr */
        {
            if (!n) return -1;
            uint32_t base = b == 10 ? c->lsubrs : c->f->gsubr_off;
            int k = (int)a[--c->sp] + subr_bias(idx_count(c->f, base));
            uint32_t sl;
            const uint8_t *sp = idx_get(c->f, base, k, &sl);
            if (!sp || cs_run(c, sp, sl, depth + 1) < 0) return -1;
            break;
        }
        case 11:                /* return */
            return 0;
        case 14:                /* endchar */
            cs_args(c, 1);
            if (c->open) c->s->close(c->s->ctx);
            c->open = 0;
            c->ended = 1;
            c->sp = 0;
            return 0;
        case 12: {
            if (p >= e) return -1;
            int x = *p++;
            switch (x) {
            case 35:            /* flex */
                if (n >= 12) {
                    cs_curve(c, a[0], a[1], a[2], a[3], a[4], a[5]);
                    cs_curve(c, a[6], a[7], a[8], a[9], a[10], a[11]);
                }
                break;
            case 34:            /* hflex */
                if (n >= 7) {
                    cs_curve(c, a[0], 0, a[1], a[2], a[3], 0);
                    cs_curve(c, a[4], 0, a[5], -a[2], a[6], 0);
                }
                break;
            case 36:            /* hflex1 */
                if (n >= 9) {
                    cs_curve(c, a[0], a[1], a[2], a[3], a[4], 0);
                    cs_curve(c, a[5], 0, a[6], a[7], a[8], -(a[1] + a[3] + a[7]));
                }
                break;
            case 37:            /* flex1 */
                if (n >= 11) {
                    float dx = a[0] + a[2] + a[4] + a[6] + a[8], dy = a[1] + a[3] + a[5] + a[7] + a[9];
                    cs_curve(c, a[0], a[1], a[2], a[3], a[4], a[5]);
                    if (fabsf(dx) > fabsf(dy)) cs_curve(c, a[6], a[7], a[8], a[9], a[10], -dy);
                    else cs_curve(c, a[6], a[7], a[8], a[9], -dx, a[10]);
                }
                break;
            case 9:             /* abs */
                if (n) a[n - 1] = fabsf(a[n - 1]);
                continue;
            case 10:            /* add */
            case 11:            /* sub */
            case 12:            /* div */
            case 24:            /* mul */
                if (n >= 2) {
                    float r = x == 10 ? a[n - 2] + a[n - 1] : x == 11 ? a[n - 2] - a[n - 1]
                            : x == 24 ? a[n - 2] * a[n - 1] : (a[n - 1] ? a[n - 2] / a[n - 1] : 0);
                    a[n - 2] = r;
                    c->sp--;
                }
                continue;
            case 14:            /* neg */
                if (n) a[n - 1] = -a[n - 1];
                continue;
            case 18:            /* drop */
                if (n) c->sp--;
                continue;
            case 27:            /* dup */
                if (n && n < 48) a[c->sp++] = a[n - 1];
                continue;
            case 28:            /* exch */
                if (n >= 2) {
                    float t = a[n - 1];
                    a[n - 1] = a[n - 2];
                    a[n - 2] = t;
                }
                continue;
            default:            /* the rest (storage, conditions, random) aren't drawn */
                break;
            }
            c->sp = 0;
            break;
        }
        default:
            c->sp = 0;
            break;
        }
    }
    return 0;
}

static int cff_outline(const struct sfnt *f, uint16_t g, const struct xf *t, const struct sfnt_sink *s)
{
    uint32_t len;
    const uint8_t *p = f->cffd ? idx_get(f, f->cs_off, g, &len) : NULL;
    if (!p) return 0;
    struct cs c;
    memset(&c, 0, sizeof c);
    c.f = f;
    c.t = t;
    c.s = s;
    c.lsubrs = glyph_subrs(f, g);
    int r = cs_run(&c, p, len, 0);
    if (c.open) s->close(s->ctx);
    return r;
}

/* a CFF glyph's box: its outline's points, control points included */
struct bbox {
    float x0, y0, x1, y1;
    int any;
};

static void bb_add(void *ctx, float x, float y)
{
    struct bbox *b = ctx;
    if (!b->any || x < b->x0) b->x0 = x;
    if (!b->any || y < b->y0) b->y0 = y;
    if (!b->any || x > b->x1) b->x1 = x;
    if (!b->any || y > b->y1) b->y1 = y;
    b->any = 1;
}

static void bb_quad(void *ctx, float cx, float cy, float x, float y)
{
    bb_add(ctx, cx, cy);
    bb_add(ctx, x, y);
}

static void bb_cubic(void *ctx, float ax, float ay, float bx, float by, float x, float y)
{
    bb_add(ctx, ax, ay);
    bb_add(ctx, bx, by);
    bb_add(ctx, x, y);
}

static void bb_close(void *ctx)
{
}

static int cff_box(const struct sfnt *f, uint16_t g, int *xmin, int *ymin, int *xmax, int *ymax)
{
    struct bbox b = {0};
    struct sfnt_sink s = {&b, bb_add, bb_add, bb_quad, bb_close, bb_cubic};
    struct xf t = {1, 0, 0, 1, 0, 0};
    cff_outline(f, g, &t, &s);
    if (!b.any) {
        *xmin = *ymin = *xmax = *ymax = 0;
        return 0;
    }
    *xmin = (int)floorf(b.x0);
    *ymin = (int)floorf(b.y0);
    *xmax = (int)ceilf(b.x1);
    *ymax = (int)ceilf(b.y1);
    return 1;
}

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
    if (f->cff) return cff_outline(f, g, t, s);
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

/* a cubic curve as straight pieces, as many as its bend needs */
static void r_cubic(void *c, float ax, float ay, float bx, float by, float x, float y)
{
    struct pen *p = c;
    float x0 = p->x, y0 = p->y;
    float d1x = x0 - 2 * ax + bx, d1y = y0 - 2 * ay + by, d2x = ax - 2 * bx + x, d2y = ay - 2 * by + y;
    float dd = sqrtf(fmaxf(d1x * d1x + d1y * d1y, d2x * d2x + d2y * d2y));
    int n = 1 + (int)sqrtf(dd * 6);
    if (n > 48) n = 48;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        float nx = u * u * u * x0 + 3 * u * u * t * ax + 3 * u * t * t * bx + t * t * t * x;
        float ny = u * u * u * y0 + 3 * u * u * t * ay + 3 * u * t * t * by + t * t * t * y;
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
    struct sfnt_sink s = {&p, r_move, r_line, r_quad, r_close, r_cubic};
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

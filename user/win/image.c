/*
 * image.c: PPM, BMP and PNG files as pictures (image.h).  PNG needs
 * DEFLATE, done here after RFC 1951 the way Mark Adler's puff does it:
 * canonical Huffman codes decoded by counting.
 *
 * SPDX-License-Identifier: MIT
 */
#include "image.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIDE 8192

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rbe");
    if (!f) return NULL;
    size_t cap = 1 << 16, n = 0;
    char *b = malloc(cap);
    while (b) {
        size_t r = fread(b + n, 1, cap - n, f);
        n += r;
        if (r == 0) break;
        if (n == cap) {
            if (cap > (256u << 20)) { free(b); b = NULL; break; }
            char *nb = realloc(b, cap *= 2);
            if (!nb) { free(b); b = NULL; break; }
            b = nb;
        }
    }
    fclose(f);
    *len = n;
    return b;
}

static bool alloc_pic(surface *s, int w, int h)
{
    if (w <= 0 || h <= 0 || w > MAX_SIDE || h > MAX_SIDE) return false;
    s->px = malloc((size_t)w * h * 4);
    s->w = w;
    s->h = h;
    s->stride = w;
    return s->px != NULL;
}

/* ---- PPM ---- */

static bool ppm_num(const unsigned char *b, size_t len, size_t *p, int *out)
{
    for (;;) {
        while (*p < len && (b[*p] == ' ' || b[*p] == '\n' || b[*p] == '\r' || b[*p] == '\t')) (*p)++;
        if (*p < len && b[*p] == '#') {
            while (*p < len && b[*p] != '\n') (*p)++;
            continue;
        }
        break;
    }
    if (*p >= len || b[*p] < '0' || b[*p] > '9') return false;
    long v = 0;
    while (*p < len && b[*p] >= '0' && b[*p] <= '9' && v < 100000) v = v * 10 + (b[(*p)++] - '0');
    *out = (int)v;
    return true;
}

static bool load_ppm(const unsigned char *b, size_t len, surface *s)
{
    size_t p = 2;
    int w, h, max;
    bool text = b[1] == '3';
    if (!ppm_num(b, len, &p, &w) || !ppm_num(b, len, &p, &h) || !ppm_num(b, len, &p, &max) || max <= 0 ||
        max > 65535)
        return false;
    p++;                                        /* the one blank after max */
    if (!alloc_pic(s, w, h)) return false;
    int bps = max > 255 ? 2 : 1;
    for (long i = 0; i < (long)w * h; i++) {
        int c[3];
        for (int k = 0; k < 3; k++) {
            if (text) {
                if (!ppm_num(b, len, &p, &c[k])) c[k] = 0;
            } else if (p + (size_t)bps <= len) {
                c[k] = bps == 2 ? b[p] << 8 | b[p + 1] : b[p];
                p += (size_t)bps;
            } else {
                c[k] = 0;
            }
            c[k] = c[k] * 255 / max;
        }
        s->px[i] = (uint32_t)c[0] << 16 | (uint32_t)c[1] << 8 | (uint32_t)c[2];
    }
    return true;
}

/* ---- BMP ---- */

static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }

static bool load_bmp(const unsigned char *b, size_t len, surface *s)
{
    if (len < 54) return false;
    uint32_t off = le32(b + 10), hsize = le32(b + 14);
    int32_t w = (int32_t)le32(b + 18), h = (int32_t)le32(b + 22);
    uint16_t bpp = le16(b + 28);
    uint32_t comp = le32(b + 30);
    if (hsize < 40 || (bpp != 24 && bpp != 32) || (comp != 0 && comp != 3)) return false;
    bool up = h > 0;                            /* rows from the bottom */
    if (h < 0) h = -h;
    if (!alloc_pic(s, w, h)) return false;
    size_t row = ((size_t)w * bpp / 8 + 3) & ~(size_t)3;
    for (int y = 0; y < h; y++) {
        size_t at = off + (size_t)(up ? h - 1 - y : y) * row;
        for (int x = 0; x < w; x++) {
            size_t q = at + (size_t)x * (bpp / 8);
            s->px[(size_t)y * w + x] = q + 3 <= len ? (uint32_t)b[q + 2] << 16 | (uint32_t)b[q + 1] << 8 | b[q] : 0;
        }
    }
    return true;
}

/* ---- DEFLATE ---- */

struct inf {
    const unsigned char *in;
    size_t inlen, inpos;
    uint32_t bitbuf;
    int bitcnt;
    unsigned char *out;
    size_t outlen, outpos;
    bool bad;
};

static int bits(struct inf *s, int need)
{
    uint32_t v = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->inpos >= s->inlen) { s->bad = true; return 0; }
        v |= (uint32_t)s->in[s->inpos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = v >> need;
    s->bitcnt -= need;
    return (int)(v & ((1u << need) - 1));
}

struct huff {
    short count[16];
    short symbol[320];
};

static int decode(struct inf *s, const struct huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= bits(s, 1);
        if (s->bad) return -1;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->bad = true;
    return -1;
}

static int construct(struct huff *h, const short *length, int n)
{
    short offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[length[i]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int len = 1; len < 16; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (short)(offs[len] + h->count[len]);
    for (int i = 0; i < n; i++)
        if (length[i]) h->symbol[offs[length[i]]++] = (short)i;
    return left;
}

static bool put_byte(struct inf *s, unsigned char c)
{
    if (s->outpos >= s->outlen) { s->bad = true; return false; }
    s->out[s->outpos++] = c;
    return true;
}

static const short base_len[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const short extra_len[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                     3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const short base_dist[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                     257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const short extra_dist[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                      7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static bool codes(struct inf *s, const struct huff *lc, const struct huff *dc)
{
    for (;;) {
        int sym = decode(s, lc);
        if (sym < 0) return false;
        if (sym < 256) {
            if (!put_byte(s, (unsigned char)sym)) return false;
        } else if (sym == 256) {
            return true;
        } else {
            sym -= 257;
            if (sym >= 29) return false;
            int len = base_len[sym] + bits(s, extra_len[sym]);
            int d = decode(s, dc);
            if (d < 0 || d >= 30) return false;
            size_t dist = (size_t)(base_dist[d] + bits(s, extra_dist[d]));
            if (s->bad || dist > s->outpos) return false;
            while (len--)
                if (!put_byte(s, s->out[s->outpos - dist])) return false;
        }
    }
}

static bool inflate_raw(struct inf *s)
{
    int last;
    do {
        last = bits(s, 1);
        int type = bits(s, 2);
        if (s->bad) return false;
        if (type == 0) {                                /* stored */
            s->bitbuf = 0;
            s->bitcnt = 0;
            if (s->inpos + 4 > s->inlen) return false;
            unsigned n = s->in[s->inpos] | s->in[s->inpos + 1] << 8;
            s->inpos += 4;
            if (s->inpos + n > s->inlen) return false;
            for (unsigned i = 0; i < n; i++)
                if (!put_byte(s, s->in[s->inpos++])) return false;
        } else if (type == 1) {                         /* fixed codes */
            static struct huff lc, dc;
            static bool made;
            if (!made) {
                short l[288];
                for (int i = 0; i < 144; i++) l[i] = 8;
                for (int i = 144; i < 256; i++) l[i] = 9;
                for (int i = 256; i < 280; i++) l[i] = 7;
                for (int i = 280; i < 288; i++) l[i] = 8;
                construct(&lc, l, 288);
                for (int i = 0; i < 30; i++) l[i] = 5;
                construct(&dc, l, 30);
                made = true;
            }
            if (!codes(s, &lc, &dc)) return false;
        } else if (type == 2) {                         /* dynamic codes */
            static const short order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
            short lengths[320];
            int nlen = bits(s, 5) + 257, ndist = bits(s, 5) + 1, ncode = bits(s, 4) + 4;
            if (s->bad || nlen > 286 || ndist > 30) return false;
            int i;
            for (i = 0; i < ncode; i++) lengths[order[i]] = (short)bits(s, 3);
            for (; i < 19; i++) lengths[order[i]] = 0;
            struct huff lc, dc;
            if (construct(&lc, lengths, 19) != 0) return false;
            int idx = 0;
            while (idx < nlen + ndist) {
                int sym = decode(s, &lc);
                if (sym < 0) return false;
                if (sym < 16) {
                    lengths[idx++] = (short)sym;
                } else {
                    short len = 0;
                    int rep;
                    if (sym == 16) {
                        if (!idx) return false;
                        len = lengths[idx - 1];
                        rep = 3 + bits(s, 2);
                    } else if (sym == 17) rep = 3 + bits(s, 3);
                    else rep = 11 + bits(s, 7);
                    if (idx + rep > nlen + ndist) return false;
                    while (rep--) lengths[idx++] = len;
                }
            }
            if (lengths[256] == 0) return false;
            int e = construct(&lc, lengths, nlen);
            if (e < 0 || (e > 0 && nlen - lc.count[0] != 1)) return false;
            e = construct(&dc, lengths + nlen, ndist);
            if (e < 0 || (e > 0 && ndist - dc.count[0] != 1)) return false;
            if (!codes(s, &lc, &dc)) return false;
        } else {
            return false;
        }
    } while (!last && !s->bad);
    return !s->bad;
}

/* ---- PNG ---- */

static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

static bool load_png(const unsigned char *b, size_t len, surface *s, char *err, size_t errlen)
{
    size_t p = 8;
    uint32_t w = 0, h = 0;
    int depth = 0, ctype = 0, interlace = 0;
    unsigned char pal[256][3];
    memset(pal, 0, sizeof pal);
    size_t zcap = 0, zlen = 0;
    unsigned char *z = NULL;
    while (p + 12 <= len) {
        uint32_t n = be32(b + p);
        const unsigned char *t = b + p + 4, *d = b + p + 8;
        if (n > len - p - 12) break;
        if (!memcmp(t, "IHDR", 4) && n >= 13) {
            w = be32(d);
            h = be32(d + 4);
            depth = d[8];
            ctype = d[9];
            interlace = d[12];
        } else if (!memcmp(t, "PLTE", 4)) {
            for (uint32_t i = 0; i < n / 3 && i < 256; i++) memcpy(pal[i], d + i * 3, 3);
        } else if (!memcmp(t, "IDAT", 4)) {
            if (zlen + n > zcap) {
                zcap = (zlen + n) * 2;
                unsigned char *nz = realloc(z, zcap);
                if (!nz) { free(z); return false; }
                z = nz;
            }
            memcpy(z + zlen, d, n);
            zlen += n;
        } else if (!memcmp(t, "IEND", 4)) {
            break;
        }
        p += 12 + n;
    }
    int chans = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!z || !chans || depth != 8 || interlace || w == 0 || h == 0 || w > MAX_SIDE || h > MAX_SIDE) {
        free(z);
        if (err) snprintf(err, errlen, "이 PNG 형식은 읽지 못합니다 (8비트, 비월 주사가 아닌 것만)");
        return false;
    }
    size_t stride = (size_t)w * chans, rawlen = (stride + 1) * h;
    unsigned char *raw = malloc(rawlen);
    struct inf st = { z + 2, zlen > 6 ? zlen - 6 : 0, 0, 0, 0, raw, rawlen, 0, false };   /* zlib header, adler */
    bool ok = raw && zlen > 6 && (z[0] & 0x0f) == 8 && inflate_raw(&st) && st.outpos == rawlen;
    free(z);
    if (!ok || !alloc_pic(s, (int)w, (int)h)) {
        free(raw);
        if (err) snprintf(err, errlen, "PNG의 그림 자료가 망가졌습니다");
        return false;
    }
    /* undo the filters, row by row, in place */
    for (uint32_t y = 0; y < h; y++) {
        unsigned char *r = raw + y * (stride + 1), *line = r + 1;
        const unsigned char *prev = y ? raw + (y - 1) * (stride + 1) + 1 : NULL;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)chans ? line[x - chans] : 0, up = prev ? prev[x] : 0;
            int c = prev && x >= (size_t)chans ? prev[x - chans] : 0;
            switch (r[0]) {
            case 1: line[x] = (unsigned char)(line[x] + a); break;
            case 2: line[x] = (unsigned char)(line[x] + up); break;
            case 3: line[x] = (unsigned char)(line[x] + (a + up) / 2); break;
            case 4: line[x] = (unsigned char)(line[x] + paeth(a, up, c)); break;
            }
        }
        for (uint32_t x = 0; x < w; x++) {
            const unsigned char *q = line + (size_t)x * chans;
            int R, G, B, A = 255;
            switch (ctype) {
            case 0: R = G = B = q[0]; break;
            case 4: R = G = B = q[0]; A = q[1]; break;
            case 3: R = pal[q[0]][0]; G = pal[q[0]][1]; B = pal[q[0]][2]; break;
            case 2: R = q[0]; G = q[1]; B = q[2]; break;
            default: R = q[0]; G = q[1]; B = q[2]; A = q[3]; break;
            }
            /* see-through parts over black, as the desktop under them */
            R = R * A / 255, G = G * A / 255, B = B * A / 255;
            s->px[(size_t)y * w + x] = (uint32_t)R << 16 | (uint32_t)G << 8 | (uint32_t)B;
        }
    }
    free(raw);
    return true;
}

bool image_load(const char *path, surface *out, char *err, size_t errlen)
{
    memset(out, 0, sizeof *out);
    size_t len;
    unsigned char *b = (unsigned char *)slurp(path, &len);
    if (!b) {
        if (err) snprintf(err, errlen, "%s", strerror(errno));
        return false;
    }
    bool ok = false;
    if (len > 2 && b[0] == 'P' && (b[1] == '6' || b[1] == '3')) ok = load_ppm(b, len, out);
    else if (len > 2 && b[0] == 'B' && b[1] == 'M') ok = load_bmp(b, len, out);
    else if (len > 8 && !memcmp(b, "\x89PNG\r\n\x1a\n", 8)) ok = load_png(b, len, out, err, errlen);
    else if (err) snprintf(err, errlen, "PPM, BMP, PNG 그림이 아닙니다");
    if (!ok && err && !err[0]) snprintf(err, errlen, "그림을 읽지 못했습니다");
    if (!ok) { free(out->px); memset(out, 0, sizeof *out); }
    free(b);
    return ok;
}

/* ---- scaling ---- */

static uint32_t sample(const surface *s, double fx, double fy)
{
    if (fx < 0) fx = 0;
    if (fy < 0) fy = 0;
    int x0 = (int)fx, y0 = (int)fy;
    if (x0 >= s->w - 1) x0 = s->w - 1;
    if (y0 >= s->h - 1) y0 = s->h - 1;
    int x1 = x0 + 1 < s->w ? x0 + 1 : x0, y1 = y0 + 1 < s->h ? y0 + 1 : y0;
    int ax = (int)((fx - x0) * 256), ay = (int)((fy - y0) * 256);
    if (ax < 0) ax = 0;
    if (ay < 0) ay = 0;
    if (ax > 256) ax = 256;
    if (ay > 256) ay = 256;
    uint32_t p00 = s->px[(size_t)y0 * s->stride + x0], p10 = s->px[(size_t)y0 * s->stride + x1];
    uint32_t p01 = s->px[(size_t)y1 * s->stride + x0], p11 = s->px[(size_t)y1 * s->stride + x1];
    uint32_t o = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        int a = (int)(p00 >> sh & 255), b = (int)(p10 >> sh & 255), c = (int)(p01 >> sh & 255), d = (int)(p11 >> sh & 255);
        int top = a * (256 - ax) + b * ax, bot = c * (256 - ax) + d * ax;
        o |= (uint32_t)((top * (256 - ay) + bot * ay) >> 16) << sh;
    }
    return o;
}

void image_draw_fit(surface *dst, const surface *src, enum image_fit fit)
{
    if (!src->px || src->w <= 0 || src->h <= 0) return;
    double sx = (double)dst->w / src->w, sy = (double)dst->h / src->h;
    double kx = sx, ky = sy;
    if (fit == FIT_FILL) kx = ky = sx > sy ? sx : sy;
    else if (fit == FIT_FIT) kx = ky = sx < sy ? sx : sy;
    else if (fit == FIT_CENTER) kx = ky = 1;
    int w = (int)(src->w * kx + 0.5), h = (int)(src->h * ky + 0.5);
    int ox = (dst->w - w) / 2, oy = (dst->h - h) / 2;
    for (int y = oy < 0 ? 0 : oy; y < dst->h && y < oy + h; y++) {
        uint32_t *row = dst->px + (size_t)y * dst->stride;
        double fy = (y - oy + 0.5) / ky - 0.5;
        for (int x = ox < 0 ? 0 : ox; x < dst->w && x < ox + w; x++)
            row[x] = kx == 1 && ky == 1 ? src->px[(size_t)(y - oy) * src->stride + (x - ox)]
                                        : sample(src, (x - ox + 0.5) / kx - 0.5, fy);
    }
}

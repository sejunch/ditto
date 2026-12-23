/*
 * gdiplus.c: the basics of GDI+ (gdiplus.dll's flat API, which the C++
 * classes of gdiplus.h call): graphics on a DC, a window or a bitmap;
 * solid brushes and pens; rectangles, ellipses, lines and polygons;
 * bitmaps in memory, from a BMP or a PNG file, their pixels and
 * LockBits; drawing images; fonts and DrawString through GDI's text.
 *
 * A bitmap is 32-bit ARGB, top row first.  Drawing on one is done here
 * (scanline filling with alpha blending; text is drawn by GDI into a mask
 * and blended in); drawing on a DC is done with GDI.  World transforms
 * are kept to a translation and a scale.  Antialiasing, gradients,
 * paths, regions and the image encoders are not here yet.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gui.h"

typedef int GpStatus;
typedef float REAL;
typedef uint32_t ARGB;

enum {
    Ok, GenericError, InvalidParameter, OutOfMemory, ObjectBusy, InsufficientBuffer, NotImplemented, Win32Error,
    WrongState, Aborted, FileNotFound, ValueOverflow, AccessDenied, UnknownImageFormat, FontFamilyNotFound,
    FontStyleNotFound, NotTrueTypeFont, UnsupportedGdiplusVersion, GdiplusNotInitialized,
};

#define PixelFormat24bppRGB 0x00021808
#define PixelFormat32bppRGB 0x00022009
#define PixelFormat32bppARGB 0x0026200A
#define PixelFormat32bppPARGB 0x000E200B

extern WINAPI HANDLE user32_GetDC(HANDLE);
extern WINAPI int user32_ReleaseDC(HANDLE, HANDLE);
extern WINAPI int user32_DrawTextW(HANDLE, const WCHAR *, int, RECT *, UINT);
extern WINAPI HANDLE gdi32_CreateCompatibleDC(HANDLE);
extern WINAPI BOOL gdi32_DeleteDC(HANDLE);
extern WINAPI HANDLE gdi32_CreateDIBSection(HANDLE, const void *, UINT, void **, HANDLE, DWORD);
extern WINAPI HANDLE gdi32_SelectObject(HANDLE, HANDLE);
extern WINAPI BOOL gdi32_DeleteObject(HANDLE);
extern WINAPI HANDLE gdi32_CreateSolidBrush(COLORREF);
extern WINAPI HANDLE gdi32_CreatePen(int, int, COLORREF);
extern WINAPI HANDLE gdi32_GetStockObject(int);
extern WINAPI BOOL gdi32_Polygon(HANDLE, const POINT *, int);
extern WINAPI BOOL gdi32_Polyline(HANDLE, const POINT *, int);
extern WINAPI COLORREF gdi32_SetTextColor(HANDLE, COLORREF);
extern WINAPI int gdi32_SetBkMode(HANDLE, int);
extern WINAPI HANDLE gdi32_CreateFontW(int, int, int, int, int, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD,
                                      const WCHAR *);
extern WINAPI int gdi32_StretchDIBits(HANDLE, int, int, int, int, int, int, int, int, const void *, const void *, UINT,
                                      DWORD);
extern WINAPI BOOL gdi32_AlphaBlend(HANDLE, int, int, int, int, HANDLE, int, int, int, int, DWORD);
extern WINAPI int gdi32_GetObjectW(HANDLE, int, void *);
extern WINAPI int gdi32_GetDIBits(HANDLE, HANDLE, UINT, UINT, void *, void *, UINT);
extern WINAPI BOOL gdi32_GetTextExtentPoint32W(HANDLE, const WCHAR *, int, SIZE *);
extern WINAPI BOOL gdi32_GetTextMetricsW(HANDLE, void *);
extern WINAPI void *k32_CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, void *);

/* BITMAPINFOHEADER */
typedef struct {
    DWORD size;
    LONG w, h;
    WORD planes, bits;
    DWORD compression, image_size;
    LONG xppm, yppm;
    DWORD used, important;
} BITMAPINFOHEADER;

static int started;

/* ---- the objects ---- */

enum { O_IMAGE = 0x6d1, O_GRAPHICS, O_BRUSH, O_PEN, O_FAMILY, O_FONT, O_FORMAT };

struct gp_image {
    int kind;
    int w, h;
    uint32_t *px;               /* ARGB, top row first, w pixels a row */
    int format;
    BYTE *locked_user;          /* LockBits with a buffer of the program's */
    int lock_mode, lock_x, lock_y, lock_w, lock_h, lock_format, lock_stride;
    void *lock_buf;
};

struct gp_graphics {
    int kind;
    HANDLE dc, hwnd;            /* drawing on a DC (from a window: released with it) */
    struct gp_image *img;       /* or on a bitmap */
    REAL dx, dy, sx, sy;        /* the world transform: scale, then move */
    int smoothing, text_hint, interp, page_unit;
};

struct gp_brush {
    int kind;
    ARGB color;
};

struct gp_pen {
    int kind;
    ARGB color;
    REAL width;
};

struct gp_family {
    int kind;
    WCHAR name[32];
};

struct gp_font {
    int kind;
    WCHAR name[32];
    REAL size;                  /* in pixels */
    int style;                  /* bold 1, italic 2, underline 4, strikeout 8 */
};

struct gp_format {
    int kind;
    int flags, align, line_align;
};

typedef struct {
    REAL x, y, w, h;
} RectF;

typedef struct {
    REAL x, y;
} PointF;

static void *obj(void *p, int kind)
{
    return p && *(int *)p == kind ? p : NULL;
}

/* ---- startup ---- */

WINAPI GpStatus gdiplus_GdiplusStartup(ULONG_PTR *token, const void *input, void *output)
{
    if (!token || !input) return InvalidParameter;
    UINT version = *(const UINT *)input;
    if (version < 1 || version > 3) return UnsupportedGdiplusVersion;
    started++;
    *token = 0x6d1;
    if (output) memset(output, 0, 2 * sizeof(void *));     /* no hooks to call */
    return Ok;
}

WINAPI void gdiplus_GdiplusShutdown(ULONG_PTR token)
{
    (void)token;
    if (started) started--;
}

WINAPI void *gdiplus_GdipAlloc(SIZE_T n) { return malloc(n ? n : 1); }
WINAPI void gdiplus_GdipFree(void *p) { free(p); }

/* ---- images ---- */

static struct gp_image *image_new(int w, int h, int format)
{
    if (w <= 0 || h <= 0 || (long long)w * h > (1ll << 28)) return NULL;
    struct gp_image *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->px = calloc((size_t)w * (size_t)h, 4);
    if (!im->px) {
        free(im);
        return NULL;
    }
    im->kind = O_IMAGE;
    im->w = w;
    im->h = h;
    im->format = format;
    if (format != PixelFormat32bppARGB && format != PixelFormat32bppPARGB)
        for (long i = 0; i < (long)w * h; i++) im->px[i] = 0xff000000u;      /* without alpha: opaque */
    return im;
}

/* pixels of a format to ARGB, and back */
static uint32_t from_format(const BYTE *p, int format)
{
    switch (format) {
    case PixelFormat24bppRGB: return 0xff000000u | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
    case PixelFormat32bppRGB: return 0xff000000u | (*(const uint32_t *)p & 0xffffff);
    case PixelFormat32bppPARGB: {
        uint32_t v = *(const uint32_t *)p, a = v >> 24;
        if (!a) return 0;
        uint32_t r = ((v >> 16 & 255) * 255 + a / 2) / a, g = ((v >> 8 & 255) * 255 + a / 2) / a, b = ((v & 255) * 255 + a / 2) / a;
        return a << 24 | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
    }
    default: return *(const uint32_t *)p;
    }
}

static void to_format(BYTE *p, uint32_t v, int format)
{
    switch (format) {
    case PixelFormat24bppRGB:
        p[0] = (BYTE)v;
        p[1] = (BYTE)(v >> 8);
        p[2] = (BYTE)(v >> 16);
        break;
    case PixelFormat32bppRGB: *(uint32_t *)p = v | 0xff000000u; break;
    case PixelFormat32bppPARGB: {
        uint32_t a = v >> 24;
        *(uint32_t *)p = a << 24 | ((v >> 16 & 255) * a / 255) << 16 | ((v >> 8 & 255) * a / 255) << 8 | (v & 255) * a / 255;
        break;
    }
    default: *(uint32_t *)p = v;
    }
}

static int format_bytes(int format) { return format == PixelFormat24bppRGB ? 3 : 4; }

static int format_known(int format)
{
    return format == PixelFormat24bppRGB || format == PixelFormat32bppRGB || format == PixelFormat32bppARGB ||
           format == PixelFormat32bppPARGB;
}

WINAPI GpStatus gdiplus_GdipCreateBitmapFromScan0(int w, int h, int stride, int format, BYTE *scan0, struct gp_image **out)
{
    if (!out) return InvalidParameter;
    if (!format_known(format)) format = PixelFormat32bppARGB;     /* the others: kept as ARGB */
    struct gp_image *im = image_new(w, h, format);
    if (!im) return w <= 0 || h <= 0 ? InvalidParameter : OutOfMemory;
    if (scan0)
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                im->px[(size_t)y * w + x] = from_format(scan0 + (long)y * stride + x * format_bytes(format), format);
    *out = im;
    return Ok;
}

/* -- BMP -- */

static struct gp_image *load_bmp(const BYTE *d, size_t n)
{
    if (n < 54 || d[0] != 'B' || d[1] != 'M') return NULL;
    uint32_t off = *(const uint32_t *)(d + 10), hs = *(const uint32_t *)(d + 14);
    int32_t w = *(const int32_t *)(d + 18), h = *(const int32_t *)(d + 22);
    int bits = *(const uint16_t *)(d + 28), comp = (int)*(const uint32_t *)(d + 30);
    if (w <= 0 || !h || (comp != 0 && comp != 3) || off >= n) return NULL;
    int top_down = h < 0;
    if (top_down) h = -h;
    struct gp_image *im = image_new(w, h, bits == 32 ? PixelFormat32bppARGB : PixelFormat32bppRGB);
    if (!im) return NULL;
    const BYTE *pal = d + 14 + hs;
    long stride = ((long)w * bits + 31) / 32 * 4;
    int alpha = 0;
    for (int y = 0; y < h; y++) {
        size_t row = off + (size_t)(top_down ? y : h - 1 - y) * (size_t)stride;
        if (row + (size_t)stride > n) break;
        const BYTE *s = d + row;
        for (int x = 0; x < w; x++) {
            uint32_t v;
            if (bits == 32) {
                v = *(const uint32_t *)(s + x * 4);
                if (v >> 24) alpha = 1;
            } else if (bits == 24) {
                v = 0xff000000u | (uint32_t)s[x * 3 + 2] << 16 | (uint32_t)s[x * 3 + 1] << 8 | s[x * 3];
            } else if (bits == 8 || bits == 4 || bits == 1) {
                int i = bits == 8 ? s[x] : bits == 4 ? (s[x / 2] >> (x & 1 ? 0 : 4) & 15) : (s[x / 8] >> (7 - x % 8) & 1);
                const BYTE *c = pal + i * 4;
                v = (size_t)(c - d) + 4 <= n ? 0xff000000u | (uint32_t)c[2] << 16 | (uint32_t)c[1] << 8 | c[0] : 0xff000000u;
            } else {
                v = 0xff000000u;
            }
            im->px[(size_t)y * w + x] = v;
        }
    }
    if (bits == 32 && !alpha)           /* no alpha written: opaque */
        for (long i = 0; i < (long)w * h; i++) im->px[i] |= 0xff000000u;
    return im;
}

/* -- PNG: zlib's inflate, then the filters -- */

struct bits {
    const BYTE *p;
    size_t n, pos;
    uint32_t buf;
    int count;
};

static int getbit(struct bits *b, int k)
{
    while (b->count < k) {
        if (b->pos >= b->n) return -1;
        b->buf |= (uint32_t)b->p[b->pos++] << b->count;
        b->count += 8;
    }
    int v = (int)(b->buf & ((1u << k) - 1));
    b->buf >>= k;
    b->count -= k;
    return v;
}

struct huff {
    uint16_t count[16], sym[320];
};

static void huff_build(struct huff *h, const BYTE *len, int n)
{
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    for (int i = 0; i < n; i++)
        if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
}

static int huff_decode(struct bits *b, const struct huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        int bit = getbit(b, 1);
        if (bit < 0) return -1;
        code |= bit;
        int count = h->count[len];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static const uint16_t len_base[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

/* the zlib stream src into out (cap bytes); its length, or -1 */
static long inflate_zlib(const BYTE *src, size_t n, BYTE *out, size_t cap)
{
    if (n < 2 || (src[0] & 15) != 8 || ((src[0] << 8 | src[1]) % 31)) return -1;
    struct bits b = {src + 2, n - 2, 0, 0, 0};
    size_t o = 0;
    int last = 0;
    while (!last) {
        last = getbit(&b, 1);
        int type = getbit(&b, 2);
        if (last < 0 || type < 0) return -1;
        if (type == 0) {
            b.buf = 0;
            b.count = 0;
            if (b.pos + 4 > b.n) return -1;
            unsigned len = b.p[b.pos] | b.p[b.pos + 1] << 8;
            b.pos += 4;
            if (b.pos + len > b.n || o + len > cap) return -1;
            memcpy(out + o, b.p + b.pos, len);
            b.pos += len;
            o += len;
            continue;
        }
        struct huff lit, dist;
        BYTE lens[320];
        if (type == 1) {
            for (int i = 0; i < 288; i++) lens[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            huff_build(&lit, lens, 288);
            for (int i = 0; i < 30; i++) lens[i] = 5;
            huff_build(&dist, lens, 30);
        } else if (type == 2) {
            int hlit = getbit(&b, 5) + 257, hdist = getbit(&b, 5) + 1, hclen = getbit(&b, 4) + 4;
            static const BYTE order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            BYTE cl[19] = {0};
            for (int i = 0; i < hclen; i++) cl[order[i]] = (BYTE)getbit(&b, 3);
            struct huff ch;
            huff_build(&ch, cl, 19);
            int i = 0;
            while (i < hlit + hdist) {
                int s = huff_decode(&b, &ch);
                if (s < 0) return -1;
                if (s < 16) {
                    lens[i++] = (BYTE)s;
                } else {
                    int rep = 0;
                    BYTE v = 0;
                    if (s == 16) {
                        if (!i) return -1;
                        v = lens[i - 1];
                        rep = 3 + getbit(&b, 2);
                    } else if (s == 17) {
                        rep = 3 + getbit(&b, 3);
                    } else {
                        rep = 11 + getbit(&b, 7);
                    }
                    if (i + rep > hlit + hdist) return -1;
                    while (rep--) lens[i++] = v;
                }
            }
            huff_build(&lit, lens, hlit);
            huff_build(&dist, lens + hlit, hdist);
        } else {
            return -1;
        }
        for (;;) {
            int s = huff_decode(&b, &lit);
            if (s < 0) return -1;
            if (s < 256) {
                if (o >= cap) return -1;
                out[o++] = (BYTE)s;
            } else if (s == 256) {
                break;
            } else {
                s -= 257;
                if (s >= 29) return -1;
                int len = len_base[s] + getbit(&b, len_extra[s]);
                int ds = huff_decode(&b, &dist);
                if (ds < 0 || ds >= 30) return -1;
                size_t d = dist_base[ds] + (size_t)getbit(&b, dist_extra[ds]);
                if (d > o || o + (size_t)len > cap) return -1;
                for (int k = 0; k < len; k++, o++) out[o] = out[o - d];
            }
        }
    }
    return (long)o;
}

static uint32_t be32(const BYTE *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

static struct gp_image *load_png(const BYTE *d, size_t n)
{
    static const BYTE sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    if (n < 33 || memcmp(d, sig, 8)) return NULL;
    uint32_t w = 0, h = 0;
    int depth = 0, ctype = 0, interlace = 0;
    BYTE pal[256][4];
    int npal = 0;
    int trns_gray = -1, trns_r = -1, trns_g = -1, trns_b = -1;
    BYTE *idat = NULL;
    size_t ilen = 0;
    for (size_t p = 8; p + 12 <= n;) {
        uint32_t len = be32(d + p);
        const BYTE *type = d + p + 4, *data = d + p + 8;
        if (len > n - p - 12) break;
        if (!memcmp(type, "IHDR", 4) && len >= 13) {
            w = be32(data);
            h = be32(data + 4);
            depth = data[8];
            ctype = data[9];
            interlace = data[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            npal = (int)(len / 3 > 256 ? 256 : len / 3);
            for (int i = 0; i < npal; i++) {
                pal[i][0] = data[i * 3];
                pal[i][1] = data[i * 3 + 1];
                pal[i][2] = data[i * 3 + 2];
                pal[i][3] = 255;
            }
        } else if (!memcmp(type, "tRNS", 4)) {
            if (ctype == 3)
                for (uint32_t i = 0; i < len && i < 256; i++) pal[i][3] = data[i];
            else if (ctype == 0 && len >= 2)
                trns_gray = data[0] << 8 | data[1];
            else if (ctype == 2 && len >= 6) {
                trns_r = data[0] << 8 | data[1];
                trns_g = data[2] << 8 | data[3];
                trns_b = data[4] << 8 | data[5];
            }
        } else if (!memcmp(type, "IDAT", 4)) {
            BYTE *ni = realloc(idat, ilen + len);
            if (!ni) {
                free(idat);
                return NULL;
            }
            idat = ni;
            memcpy(idat + ilen, data, len);
            ilen += len;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        p += 12 + len;
    }
    int chans = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!w || !h || !chans || !idat || (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16) ||
        w > 32768 || h > 32768) {
        free(idat);
        return NULL;
    }
    int bpp = (chans * depth + 7) / 8;  /* bytes a pixel, for the filters */
    /* the passes of Adam7, or one */
    static const int ax[7] = {0, 4, 0, 2, 0, 1, 0}, ay[7] = {0, 0, 4, 0, 2, 0, 1}, dxs[7] = {8, 8, 4, 4, 2, 2, 1},
                     dys[7] = {8, 8, 8, 4, 4, 2, 2};
    size_t cap = 0;
    for (int pass = 0; pass < (interlace ? 7 : 1); pass++) {
        size_t pw = interlace ? (w - (uint32_t)ax[pass] + (uint32_t)dxs[pass] - 1) / (uint32_t)dxs[pass] : w;
        size_t ph = interlace ? (h - (uint32_t)ay[pass] + (uint32_t)dys[pass] - 1) / (uint32_t)dys[pass] : h;
        if (pw && ph) cap += ph * (1 + (pw * (size_t)chans * (size_t)depth + 7) / 8);
    }
    BYTE *raw = malloc(cap + 1);
    struct gp_image *im = raw ? image_new((int)w, (int)h, ctype == 4 || ctype == 6 || npal || trns_gray >= 0 || trns_r >= 0
                                                              ? PixelFormat32bppARGB
                                                              : PixelFormat32bppRGB)
                              : NULL;
    long got = im ? inflate_zlib(idat, ilen, raw, cap) : -1;
    free(idat);
    if (got < (long)cap) {
        free(raw);
        if (im) {
            free(im->px);
            free(im);
        }
        return NULL;
    }
    size_t at = 0;
    for (int pass = 0; pass < (interlace ? 7 : 1); pass++) {
        uint32_t x0 = interlace ? (uint32_t)ax[pass] : 0, y0 = interlace ? (uint32_t)ay[pass] : 0;
        uint32_t sx = interlace ? (uint32_t)dxs[pass] : 1, sy = interlace ? (uint32_t)dys[pass] : 1;
        if (x0 >= w || y0 >= h) continue;
        size_t pw = (w - x0 + sx - 1) / sx, ph = (h - y0 + sy - 1) / sy;
        size_t stride = (pw * (size_t)chans * (size_t)depth + 7) / 8;
        BYTE *prev = NULL;
        for (size_t row = 0; row < ph; row++) {
            BYTE ft = raw[at], *cur = raw + at + 1;
            for (size_t i = 0; i < stride; i++) {
                int a = i >= (size_t)bpp ? cur[i - (size_t)bpp] : 0, b = prev ? prev[i] : 0,
                    c = prev && i >= (size_t)bpp ? prev[i - (size_t)bpp] : 0;
                switch (ft) {
                case 1: cur[i] = (BYTE)(cur[i] + a); break;
                case 2: cur[i] = (BYTE)(cur[i] + b); break;
                case 3: cur[i] = (BYTE)(cur[i] + (a + b) / 2); break;
                case 4: cur[i] = (BYTE)(cur[i] + paeth(a, b, c)); break;
                }
            }
            for (size_t x = 0; x < pw; x++) {
                uint32_t r, g, bl, al = 255;
                int s16 = depth == 16;
                if (ctype == 3 || (ctype == 0 && depth < 8)) {
                    int per = 8 / depth, shift = (int)(8 - depth - (x % (size_t)per) * (size_t)depth);
                    int v = cur[x / (size_t)per] >> shift & ((1 << depth) - 1);
                    if (ctype == 3) {
                        r = pal[v][0];
                        g = pal[v][1];
                        bl = pal[v][2];
                        al = pal[v][3];
                    } else {
                        r = g = bl = (uint32_t)(v * 255 / ((1 << depth) - 1));
                        if (v == trns_gray) al = 0;
                    }
                } else {
                    const BYTE *q = cur + x * (size_t)chans * (s16 ? 2 : 1);
                    int k = s16 ? 2 : 1;
                    int v0 = s16 ? q[0] << 8 | q[1] : q[0];
                    if (ctype == 0 || ctype == 4) {
                        r = g = bl = q[0];
                        if (ctype == 4) al = q[k];
                        else if (v0 == trns_gray) al = 0;
                    } else {
                        r = q[0];
                        g = q[k];
                        bl = q[2 * k];
                        if (ctype == 6) al = q[3 * k];
                        else if (v0 == trns_r && (s16 ? q[2] << 8 | q[3] : q[1]) == trns_g &&
                                 (s16 ? q[4] << 8 | q[5] : q[2]) == trns_b)
                            al = 0;
                    }
                }
                im->px[(size_t)(y0 + row * sy) * w + x0 + x * sx] = al << 24 | r << 16 | g << 8 | bl;
            }
            prev = cur;
            at += 1 + stride;
        }
    }
    free(raw);
    return im;
}

static BYTE *read_file(const WCHAR *path, size_t *n)
{
    /* C:\x\y and x/y alike: winrun's own mapping, through CreateFileW */
    extern WINAPI BOOL k32_ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
    extern WINAPI BOOL k32_GetFileSizeEx(HANDLE, int64_t *);
    extern WINAPI BOOL k32_CloseHandle(HANDLE);
    HANDLE f = k32_CreateFileW(path, 0x80000000u, 1, NULL, 3, 0, NULL);
    if (!f || f == (HANDLE)(intptr_t)-1) return NULL;
    int64_t size = 0;
    BYTE *d = NULL;
    if (k32_GetFileSizeEx(f, &size) && size > 0 && size < (1ll << 30) && (d = malloc((size_t)size))) {
        DWORD got = 0;
        if (!k32_ReadFile(f, d, (DWORD)size, &got, NULL) || got != (DWORD)size) {
            free(d);
            d = NULL;
        }
        *n = (size_t)size;
    }
    k32_CloseHandle(f);
    return d;
}

WINAPI GpStatus gdiplus_GdipCreateBitmapFromFile(const WCHAR *path, struct gp_image **out)
{
    if (!path || !out) return InvalidParameter;
    size_t n = 0;
    BYTE *d = read_file(path, &n);
    if (!d) return FileNotFound;
    struct gp_image *im = load_png(d, n);
    if (!im) im = load_bmp(d, n);
    free(d);
    if (!im) return UnknownImageFormat;
    *out = im;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipLoadImageFromFile(const WCHAR *path, struct gp_image **out)
{
    return gdiplus_GdipCreateBitmapFromFile(path, out);
}

WINAPI GpStatus gdiplus_GdipCreateBitmapFromFileICM(const WCHAR *path, struct gp_image **out)
{
    return gdiplus_GdipCreateBitmapFromFile(path, out);
}

WINAPI GpStatus gdiplus_GdipLoadImageFromFileICM(const WCHAR *path, struct gp_image **out)
{
    return gdiplus_GdipCreateBitmapFromFile(path, out);
}

WINAPI GpStatus gdiplus_GdipCreateBitmapFromHBITMAP(HANDLE hbm, HANDLE pal, struct gp_image **out)
{
    (void)pal;
    struct {
        LONG type, w, h, stride;
        WORD planes, bits;
        void *bits_p;
    } bm;
    if (!out || !gdi32_GetObjectW(hbm, sizeof bm, &bm) || bm.w <= 0 || bm.h <= 0) return InvalidParameter;
    struct gp_image *im = image_new((int)bm.w, (int)bm.h, PixelFormat32bppRGB);
    if (!im) return OutOfMemory;
    BITMAPINFOHEADER bi = {sizeof bi, bm.w, -bm.h, 1, 32, 0, 0, 0, 0, 0, 0};
    HANDLE dc = user32_GetDC(NULL);
    gdi32_GetDIBits(dc, hbm, 0, (UINT)bm.h, im->px, &bi, 0);
    user32_ReleaseDC(NULL, dc);
    for (long i = 0; i < (long)bm.w * bm.h; i++) im->px[i] |= 0xff000000u;
    *out = im;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCreateHBITMAPFromBitmap(struct gp_image *im, HANDLE *out, ARGB bg)
{
    if (!obj(im, O_IMAGE) || !out) return InvalidParameter;
    BITMAPINFOHEADER bi = {sizeof bi, im->w, -im->h, 1, 32, 0, 0, 0, 0, 0, 0};
    void *bits = NULL;
    HANDLE hbm = gdi32_CreateDIBSection(NULL, &bi, 0, &bits, NULL, 0);
    if (!hbm || !bits) return OutOfMemory;
    uint32_t *p = bits;
    for (long i = 0; i < (long)im->w * im->h; i++) {
        /* over the background, premultiplied (as AlphaBlend wants) */
        uint32_t v = im->px[i], a = v >> 24, ba = bg >> 24;
        uint32_t r = ((v >> 16 & 255) * a + (bg >> 16 & 255) * (255 - a) * ba / 255) / 255;
        uint32_t g = ((v >> 8 & 255) * a + (bg >> 8 & 255) * (255 - a) * ba / 255) / 255;
        uint32_t b = ((v & 255) * a + (bg & 255) * (255 - a) * ba / 255) / 255;
        uint32_t oa = a + (255 - a) * ba / 255;
        p[i] = oa << 24 | r << 16 | g << 8 | b;
    }
    *out = hbm;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipDisposeImage(struct gp_image *im)
{
    if (!obj(im, O_IMAGE)) return InvalidParameter;
    im->kind = 0;
    free(im->px);
    free(im->lock_buf);
    free(im);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCloneImage(struct gp_image *im, struct gp_image **out)
{
    if (!obj(im, O_IMAGE) || !out) return InvalidParameter;
    struct gp_image *c = image_new(im->w, im->h, im->format);
    if (!c) return OutOfMemory;
    memcpy(c->px, im->px, (size_t)im->w * (size_t)im->h * 4);
    *out = c;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetImageWidth(struct gp_image *im, UINT *w)
{
    if (!obj(im, O_IMAGE) || !w) return InvalidParameter;
    *w = (UINT)im->w;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetImageHeight(struct gp_image *im, UINT *h)
{
    if (!obj(im, O_IMAGE) || !h) return InvalidParameter;
    *h = (UINT)im->h;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetImageDimension(struct gp_image *im, REAL *w, REAL *h)
{
    if (!obj(im, O_IMAGE) || !w || !h) return InvalidParameter;
    *w = (REAL)im->w;
    *h = (REAL)im->h;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetImagePixelFormat(struct gp_image *im, int *f)
{
    if (!obj(im, O_IMAGE) || !f) return InvalidParameter;
    *f = im->format;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetImageType(struct gp_image *im, int *t)
{
    if (!obj(im, O_IMAGE) || !t) return InvalidParameter;
    *t = 1;                             /* ImageTypeBitmap */
    return Ok;
}

WINAPI GpStatus gdiplus_GdipBitmapGetPixel(struct gp_image *im, int x, int y, ARGB *c)
{
    if (!obj(im, O_IMAGE) || !c || x < 0 || y < 0 || x >= im->w || y >= im->h) return InvalidParameter;
    *c = im->px[(size_t)y * im->w + x];
    return Ok;
}

WINAPI GpStatus gdiplus_GdipBitmapSetPixel(struct gp_image *im, int x, int y, ARGB c)
{
    if (!obj(im, O_IMAGE) || x < 0 || y < 0 || x >= im->w || y >= im->h) return InvalidParameter;
    im->px[(size_t)y * im->w + x] = im->format == PixelFormat32bppRGB || im->format == PixelFormat24bppRGB ? c | 0xff000000u : c;
    return Ok;
}

/* BitmapData: Width, Height, Stride, PixelFormat, Scan0, Reserved */
struct bitmap_data {
    UINT w, h;
    int stride, format;
    void *scan0;
    ULONG_PTR reserved;
};

WINAPI GpStatus gdiplus_GdipBitmapLockBits(struct gp_image *im, const int *rect, UINT mode, int format, struct bitmap_data *bd)
{
    if (!obj(im, O_IMAGE) || !bd) return InvalidParameter;
    if (im->lock_mode) return WrongState;
    int x = rect ? rect[0] : 0, y = rect ? rect[1] : 0, w = rect ? rect[2] : im->w, h = rect ? rect[3] : im->h;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > im->w || y + h > im->h) return InvalidParameter;
    if (!format_known(format)) return NotImplemented;
    int bpp = format_bytes(format), stride = (w * bpp + 3) & ~3;
    BYTE *buf;
    if (mode & 4) {                     /* ImageLockModeUserInputBuf: the program's buffer */
        buf = bd->scan0;
        stride = bd->stride;
        if (!buf) return InvalidParameter;
    } else {
        buf = malloc((size_t)stride * (size_t)h);
        if (!buf) return OutOfMemory;
        free(im->lock_buf);
        im->lock_buf = buf;
    }
    if (mode & 1)                       /* ImageLockModeRead */
        for (int r = 0; r < h; r++)
            for (int c = 0; c < w; c++) to_format(buf + (long)r * stride + c * bpp, im->px[(size_t)(y + r) * im->w + x + c], format);
    im->lock_mode = (int)(mode ? mode : 1);
    im->lock_x = x;
    im->lock_y = y;
    im->lock_w = w;
    im->lock_h = h;
    im->lock_format = format;
    im->lock_stride = stride;
    bd->w = (UINT)w;
    bd->h = (UINT)h;
    bd->stride = stride;
    bd->format = format;
    bd->scan0 = buf;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipBitmapUnlockBits(struct gp_image *im, struct bitmap_data *bd)
{
    if (!obj(im, O_IMAGE) || !bd) return InvalidParameter;
    if (!im->lock_mode) return WrongState;
    if (im->lock_mode & 2) {            /* ImageLockModeWrite: back into the bitmap */
        const BYTE *buf = bd->scan0;
        int bpp = format_bytes(im->lock_format);
        for (int r = 0; r < im->lock_h; r++)
            for (int c = 0; c < im->lock_w; c++) {
                uint32_t v = from_format(buf + (long)r * im->lock_stride + c * bpp, im->lock_format);
                if (im->format == PixelFormat32bppRGB || im->format == PixelFormat24bppRGB) v |= 0xff000000u;
                im->px[(size_t)(im->lock_y + r) * im->w + im->lock_x + c] = v;
            }
    }
    im->lock_mode = 0;
    if (!(bd->scan0 != im->lock_buf)) {
        free(im->lock_buf);
        im->lock_buf = NULL;
    }
    return Ok;
}

/* ---- brushes, pens ---- */

WINAPI GpStatus gdiplus_GdipCreateSolidFill(ARGB c, struct gp_brush **out)
{
    if (!out) return InvalidParameter;
    struct gp_brush *b = calloc(1, sizeof *b);
    if (!b) return OutOfMemory;
    b->kind = O_BRUSH;
    b->color = c;
    *out = b;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipSetSolidFillColor(struct gp_brush *b, ARGB c)
{
    if (!obj(b, O_BRUSH)) return InvalidParameter;
    b->color = c;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetSolidFillColor(struct gp_brush *b, ARGB *c)
{
    if (!obj(b, O_BRUSH) || !c) return InvalidParameter;
    *c = b->color;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCloneBrush(struct gp_brush *b, struct gp_brush **out)
{
    if (!obj(b, O_BRUSH)) return InvalidParameter;
    return gdiplus_GdipCreateSolidFill(b->color, out);
}

WINAPI GpStatus gdiplus_GdipDeleteBrush(struct gp_brush *b)
{
    if (!obj(b, O_BRUSH)) return InvalidParameter;
    b->kind = 0;
    free(b);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCreatePen1(ARGB c, REAL width, int unit, struct gp_pen **out)
{
    (void)unit;
    if (!out) return InvalidParameter;
    struct gp_pen *p = calloc(1, sizeof *p);
    if (!p) return OutOfMemory;
    p->kind = O_PEN;
    p->color = c;
    p->width = width;
    *out = p;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCreatePen2(struct gp_brush *b, REAL width, int unit, struct gp_pen **out)
{
    if (!obj(b, O_BRUSH)) return InvalidParameter;
    return gdiplus_GdipCreatePen1(b->color, width, unit, out);
}

WINAPI GpStatus gdiplus_GdipDeletePen(struct gp_pen *p)
{
    if (!obj(p, O_PEN)) return InvalidParameter;
    p->kind = 0;
    free(p);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipSetPenColor(struct gp_pen *p, ARGB c)
{
    if (!obj(p, O_PEN)) return InvalidParameter;
    p->color = c;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetPenColor(struct gp_pen *p, ARGB *c)
{
    if (!obj(p, O_PEN) || !c) return InvalidParameter;
    *c = p->color;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipSetPenWidth(struct gp_pen *p, REAL w)
{
    if (!obj(p, O_PEN)) return InvalidParameter;
    p->width = w;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetPenWidth(struct gp_pen *p, REAL *w)
{
    if (!obj(p, O_PEN) || !w) return InvalidParameter;
    *w = p->width;
    return Ok;
}

/* the pen's look beyond colour and width (dashes, caps, joins): kept as solid, square ends */
WINAPI GpStatus gdiplus_GdipSetPenDashStyle(struct gp_pen *p, int s) { (void)s; return obj(p, O_PEN) ? Ok : InvalidParameter; }
WINAPI GpStatus gdiplus_GdipSetPenStartCap(struct gp_pen *p, int s) { (void)s; return obj(p, O_PEN) ? Ok : InvalidParameter; }
WINAPI GpStatus gdiplus_GdipSetPenEndCap(struct gp_pen *p, int s) { (void)s; return obj(p, O_PEN) ? Ok : InvalidParameter; }
WINAPI GpStatus gdiplus_GdipSetPenLineJoin(struct gp_pen *p, int s) { (void)s; return obj(p, O_PEN) ? Ok : InvalidParameter; }

/* ---- graphics ---- */

static GpStatus graphics_new(HANDLE dc, HANDLE hwnd, struct gp_image *img, struct gp_graphics **out)
{
    if (!out) return InvalidParameter;
    struct gp_graphics *g = calloc(1, sizeof *g);
    if (!g) return OutOfMemory;
    g->kind = O_GRAPHICS;
    g->dc = dc;
    g->hwnd = hwnd;
    g->img = img;
    g->sx = g->sy = 1;
    *out = g;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCreateFromHDC(HANDLE dc, struct gp_graphics **out)
{
    if (!dc) return OutOfMemory;
    return graphics_new(dc, NULL, NULL, out);
}

WINAPI GpStatus gdiplus_GdipCreateFromHDC2(HANDLE dc, HANDLE device, struct gp_graphics **out)
{
    (void)device;
    return gdiplus_GdipCreateFromHDC(dc, out);
}

WINAPI GpStatus gdiplus_GdipCreateFromHWND(HANDLE hwnd, struct gp_graphics **out)
{
    HANDLE dc = user32_GetDC(hwnd);
    if (!dc) return OutOfMemory;
    GpStatus s = graphics_new(dc, hwnd, NULL, out);
    if (s) user32_ReleaseDC(hwnd, dc);
    return s;
}

WINAPI GpStatus gdiplus_GdipGetImageGraphicsContext(struct gp_image *im, struct gp_graphics **out)
{
    if (!obj(im, O_IMAGE)) return InvalidParameter;
    return graphics_new(NULL, NULL, im, out);
}

WINAPI GpStatus gdiplus_GdipDeleteGraphics(struct gp_graphics *g)
{
    if (!obj(g, O_GRAPHICS)) return InvalidParameter;
    if (g->hwnd) user32_ReleaseDC(g->hwnd, g->dc);
    g->kind = 0;
    free(g);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetDC(struct gp_graphics *g, HANDLE *dc)
{
    if (!obj(g, O_GRAPHICS) || !dc || !g->dc) return obj(g, O_GRAPHICS) && dc ? NotImplemented : InvalidParameter;
    *dc = g->dc;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipReleaseDC(struct gp_graphics *g, HANDLE dc)
{
    (void)dc;
    return obj(g, O_GRAPHICS) ? Ok : InvalidParameter;
}

/* settings the drawing keeps (antialiasing and the like: drawn without) */
#define SETTER(name, field)                                                                                            \
    WINAPI GpStatus gdiplus_Gdip##name(struct gp_graphics *g, int v)                                                   \
    {                                                                                                                  \
        if (!obj(g, O_GRAPHICS)) return InvalidParameter;                                                              \
        g->field = v;                                                                                                  \
        return Ok;                                                                                                     \
    }
#define GETTER(name, field)                                                                                            \
    WINAPI GpStatus gdiplus_Gdip##name(struct gp_graphics *g, int *v)                                                  \
    {                                                                                                                  \
        if (!obj(g, O_GRAPHICS) || !v) return InvalidParameter;                                                        \
        *v = g->field;                                                                                                 \
        return Ok;                                                                                                     \
    }
SETTER(SetSmoothingMode, smoothing)
GETTER(GetSmoothingMode, smoothing)
SETTER(SetTextRenderingHint, text_hint)
GETTER(GetTextRenderingHint, text_hint)
SETTER(SetInterpolationMode, interp)
GETTER(GetInterpolationMode, interp)
SETTER(SetPageUnit, page_unit)
GETTER(GetPageUnit, page_unit)

WINAPI GpStatus gdiplus_GdipSetPixelOffsetMode(struct gp_graphics *g, int v) { (void)v; return obj(g, O_GRAPHICS) ? Ok : InvalidParameter; }
WINAPI GpStatus gdiplus_GdipSetCompositingMode(struct gp_graphics *g, int v) { (void)v; return obj(g, O_GRAPHICS) ? Ok : InvalidParameter; }
WINAPI GpStatus gdiplus_GdipSetCompositingQuality(struct gp_graphics *g, int v) { (void)v; return obj(g, O_GRAPHICS) ? Ok : InvalidParameter; }

WINAPI GpStatus gdiplus_GdipTranslateWorldTransform(struct gp_graphics *g, REAL dx, REAL dy, int order)
{
    if (!obj(g, O_GRAPHICS)) return InvalidParameter;
    if (order) {                        /* MatrixOrderAppend: after the scale */
        g->dx += dx;
        g->dy += dy;
    } else {
        g->dx += dx * g->sx;
        g->dy += dy * g->sy;
    }
    return Ok;
}

WINAPI GpStatus gdiplus_GdipScaleWorldTransform(struct gp_graphics *g, REAL sx, REAL sy, int order)
{
    if (!obj(g, O_GRAPHICS)) return InvalidParameter;
    if (order) {
        g->dx *= sx;
        g->dy *= sy;
    }
    g->sx *= sx;
    g->sy *= sy;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipResetWorldTransform(struct gp_graphics *g)
{
    if (!obj(g, O_GRAPHICS)) return InvalidParameter;
    g->dx = g->dy = 0;
    g->sx = g->sy = 1;
    return Ok;
}

static void map(const struct gp_graphics *g, REAL x, REAL y, REAL *ox, REAL *oy)
{
    *ox = x * g->sx + g->dx;
    *oy = y * g->sy + g->dy;
}

/* -- on a bitmap: filling polygons, blending -- */

static void blend(uint32_t *d, ARGB c)
{
    uint32_t a = c >> 24;
    if (a == 255) {
        *d = c;
        return;
    }
    if (!a) return;
    uint32_t v = *d, da = v >> 24;
    uint32_t oa = a + da * (255 - a) / 255;
    if (!oa) {
        *d = 0;
        return;
    }
    uint32_t r = ((c >> 16 & 255) * a + (v >> 16 & 255) * da * (255 - a) / 255) / oa;
    uint32_t gg = ((c >> 8 & 255) * a + (v >> 8 & 255) * da * (255 - a) / 255) / oa;
    uint32_t b = ((c & 255) * a + (v & 255) * da * (255 - a) / 255) / oa;
    *d = oa << 24 | r << 16 | gg << 8 | b;
}

/* fill the polygon pts[n] (already in device space) with c: pixel centres inside, even-odd or winding */
static void fill_poly(struct gp_image *im, const PointF *pts, int n, ARGB c, int winding)
{
    if (n < 3) return;
    REAL ymin = pts[0].y, ymax = pts[0].y;
    for (int i = 1; i < n; i++) {
        if (pts[i].y < ymin) ymin = pts[i].y;
        if (pts[i].y > ymax) ymax = pts[i].y;
    }
    int y0 = (int)floorf(ymin), y1 = (int)ceilf(ymax);
    if (y0 < 0) y0 = 0;
    if (y1 > im->h) y1 = im->h;
    REAL *xs = malloc((size_t)n * sizeof *xs);
    int *dir = malloc((size_t)n * sizeof *dir);
    if (!xs || !dir) {
        free(xs);
        free(dir);
        return;
    }
    for (int y = y0; y < y1; y++) {
        REAL sy = (REAL)y + 0.5f;
        int k = 0;
        for (int i = 0; i < n; i++) {
            PointF a = pts[i], b = pts[(i + 1) % n];
            if ((a.y <= sy && b.y > sy) || (b.y <= sy && a.y > sy)) {
                xs[k] = a.x + (sy - a.y) * (b.x - a.x) / (b.y - a.y);
                dir[k++] = b.y > a.y ? 1 : -1;
            }
        }
        /* sorted crossings */
        for (int i = 1; i < k; i++)
            for (int j = i; j > 0 && xs[j - 1] > xs[j]; j--) {
                REAL t = xs[j];
                xs[j] = xs[j - 1];
                xs[j - 1] = t;
                int d = dir[j];
                dir[j] = dir[j - 1];
                dir[j - 1] = d;
            }
        int wind = 0;
        for (int i = 0; i + 1 < k; i++) {
            wind += dir[i];
            int inside = winding ? wind != 0 : (i % 2) == 0;
            if (!inside) continue;
            int xa = (int)ceilf(xs[i] - 0.5f), xb = (int)ceilf(xs[i + 1] - 0.5f);
            if (xa < 0) xa = 0;
            if (xb > im->w) xb = im->w;
            uint32_t *row = im->px + (size_t)y * im->w;
            for (int x = xa; x < xb; x++) blend(&row[x], c);
        }
    }
    free(xs);
    free(dir);
}

/* a line as a filled quad, at least a pixel wide */
static void line_on_image(struct gp_image *im, PointF a, PointF b, REAL w, ARGB c)
{
    REAL dx = b.x - a.x, dy = b.y - a.y, len = sqrtf(dx * dx + dy * dy);
    if (w < 1) w = 1;
    if (len < 1e-6f) {
        PointF q[4] = {{a.x - w / 2, a.y - w / 2}, {a.x + w / 2, a.y - w / 2}, {a.x + w / 2, a.y + w / 2}, {a.x - w / 2, a.y + w / 2}};
        fill_poly(im, q, 4, c, 1);
        return;
    }
    REAL nx = -dy / len * w / 2, ny = dx / len * w / 2;
    /* half a pixel on, so the ends are covered as GDI+ does with flat caps on a 1-pixel line */
    REAL ex = dx / len * 0.5f, ey = dy / len * 0.5f;
    PointF q[4] = {{a.x + nx - ex, a.y + ny - ey}, {b.x + nx + ex, b.y + ny + ey}, {b.x - nx + ex, b.y - ny + ey}, {a.x - nx - ex, a.y - ny - ey}};
    fill_poly(im, q, 4, c, 1);
}

/* -- on a DC: GDI -- */

static COLORREF cref(ARGB c) { return (c >> 16 & 255) | (c & 0xff00) | (c & 255) << 16; }

static void to_points(const struct gp_graphics *g, const PointF *in, int n, POINT *out)
{
    for (int i = 0; i < n; i++) {
        REAL x, y;
        map(g, in[i].x, in[i].y, &x, &y);
        out[i].x = (LONG)lrintf(x);
        out[i].y = (LONG)lrintf(y);
    }
}

static void dc_fill(struct gp_graphics *g, const PointF *pts, int n, ARGB c)
{
    POINT stack[64], *p = n <= 64 ? stack : malloc((size_t)n * sizeof *p);
    if (!p) return;
    to_points(g, pts, n, p);
    HANDLE br = gdi32_CreateSolidBrush(cref(c)), ob = gdi32_SelectObject(g->dc, br);
    HANDLE op = gdi32_SelectObject(g->dc, gdi32_GetStockObject(8 /* NULL_PEN */));
    gdi32_Polygon(g->dc, p, n);
    gdi32_SelectObject(g->dc, op);
    gdi32_SelectObject(g->dc, ob);
    gdi32_DeleteObject(br);
    if (p != stack) free(p);
}

static void dc_lines(struct gp_graphics *g, const PointF *pts, int n, struct gp_pen *pen, int closed)
{
    POINT stack[65], *p = n + 1 <= 65 ? stack : malloc((size_t)(n + 1) * sizeof *p);
    if (!p) return;
    to_points(g, pts, n, p);
    if (closed) p[n++] = p[0];
    int w = (int)lrintf(pen->width * (g->sx > g->sy ? g->sx : g->sy));
    HANDLE hp = gdi32_CreatePen(0, w < 1 ? 1 : w, cref(pen->color)), op = gdi32_SelectObject(g->dc, hp);
    gdi32_Polyline(g->dc, p, n);
    gdi32_SelectObject(g->dc, op);
    gdi32_DeleteObject(hp);
    if (p != stack) free(p);
}

/* -- either -- */

static GpStatus fill_shape(struct gp_graphics *g, struct gp_brush *b, const PointF *pts, int n, int winding)
{
    if (!obj(g, O_GRAPHICS) || !obj(b, O_BRUSH) || !pts || n < 0) return InvalidParameter;
    if (n < 3) return Ok;
    if (g->img) {
        PointF stack[64], *d = n <= 64 ? stack : malloc((size_t)n * sizeof *d);
        if (!d) return OutOfMemory;
        for (int i = 0; i < n; i++) map(g, pts[i].x, pts[i].y, &d[i].x, &d[i].y);
        fill_poly(g->img, d, n, b->color, winding);
        if (d != stack) free(d);
    } else {
        dc_fill(g, pts, n, b->color);
    }
    return Ok;
}

static GpStatus draw_lines(struct gp_graphics *g, struct gp_pen *pen, const PointF *pts, int n, int closed)
{
    if (!obj(g, O_GRAPHICS) || !obj(pen, O_PEN) || !pts || n < 0) return InvalidParameter;
    if (n < 2) return Ok;
    if (g->img) {
        REAL w = pen->width * (g->sx > g->sy ? g->sx : g->sy);
        for (int i = 0; i + 1 < n + (closed ? 1 : 0); i++) {
            PointF a, b;
            map(g, pts[i].x, pts[i].y, &a.x, &a.y);
            map(g, pts[(i + 1) % n].x, pts[(i + 1) % n].y, &b.x, &b.y);
            /* a line at a whole coordinate goes through the pixels' centres, as with GDI+'s default pixel offset */
            a.x += 0.5f, a.y += 0.5f, b.x += 0.5f, b.y += 0.5f;
            line_on_image(g->img, a, b, w, pen->color);
        }
    } else {
        dc_lines(g, pts, n, pen, closed);
    }
    return Ok;
}

static void rect_pts(REAL x, REAL y, REAL w, REAL h, PointF *p)
{
    p[0] = (PointF){x, y};
    p[1] = (PointF){x + w, y};
    p[2] = (PointF){x + w, y + h};
    p[3] = (PointF){x, y + h};
}

#define ELLIPSE_N 64
static void ellipse_pts(REAL x, REAL y, REAL w, REAL h, PointF *p)
{
    for (int i = 0; i < ELLIPSE_N; i++) {
        double t = 2 * M_PI * i / ELLIPSE_N;
        p[i] = (PointF){x + w / 2 + (REAL)(w / 2 * cos(t)), y + h / 2 + (REAL)(h / 2 * sin(t))};
    }
}

WINAPI GpStatus gdiplus_GdipGraphicsClear(struct gp_graphics *g, ARGB c)
{
    if (!obj(g, O_GRAPHICS)) return InvalidParameter;
    if (g->img) {
        if (g->img->format == PixelFormat32bppRGB || g->img->format == PixelFormat24bppRGB) c |= 0xff000000u;
        for (long i = 0; i < (long)g->img->w * g->img->h; i++) g->img->px[i] = c;
        return Ok;
    }
    RECT r = {-100000, -100000, 100000, 100000};
    HANDLE br = gdi32_CreateSolidBrush(cref(c));
    extern WINAPI int user32_FillRect(HANDLE, const RECT *, HANDLE);
    user32_FillRect(g->dc, &r, br);
    gdi32_DeleteObject(br);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipFillRectangle(struct gp_graphics *g, struct gp_brush *b, REAL x, REAL y, REAL w, REAL h)
{
    PointF p[4];
    rect_pts(x, y, w, h, p);
    return fill_shape(g, b, p, 4, 0);
}

WINAPI GpStatus gdiplus_GdipFillRectangleI(struct gp_graphics *g, struct gp_brush *b, int x, int y, int w, int h)
{
    return gdiplus_GdipFillRectangle(g, b, (REAL)x, (REAL)y, (REAL)w, (REAL)h);
}

WINAPI GpStatus gdiplus_GdipFillRectangles(struct gp_graphics *g, struct gp_brush *b, const RectF *r, int n)
{
    for (int i = 0; i < n; i++) {
        GpStatus s = gdiplus_GdipFillRectangle(g, b, r[i].x, r[i].y, r[i].w, r[i].h);
        if (s) return s;
    }
    return Ok;
}

WINAPI GpStatus gdiplus_GdipDrawRectangle(struct gp_graphics *g, struct gp_pen *pen, REAL x, REAL y, REAL w, REAL h)
{
    PointF p[4];
    rect_pts(x, y, w, h, p);
    return draw_lines(g, pen, p, 4, 1);
}

WINAPI GpStatus gdiplus_GdipDrawRectangleI(struct gp_graphics *g, struct gp_pen *pen, int x, int y, int w, int h)
{
    return gdiplus_GdipDrawRectangle(g, pen, (REAL)x, (REAL)y, (REAL)w, (REAL)h);
}

WINAPI GpStatus gdiplus_GdipFillEllipse(struct gp_graphics *g, struct gp_brush *b, REAL x, REAL y, REAL w, REAL h)
{
    PointF p[ELLIPSE_N];
    ellipse_pts(x, y, w, h, p);
    return fill_shape(g, b, p, ELLIPSE_N, 0);
}

WINAPI GpStatus gdiplus_GdipFillEllipseI(struct gp_graphics *g, struct gp_brush *b, int x, int y, int w, int h)
{
    return gdiplus_GdipFillEllipse(g, b, (REAL)x, (REAL)y, (REAL)w, (REAL)h);
}

WINAPI GpStatus gdiplus_GdipDrawEllipse(struct gp_graphics *g, struct gp_pen *pen, REAL x, REAL y, REAL w, REAL h)
{
    PointF p[ELLIPSE_N];
    ellipse_pts(x, y, w, h, p);
    return draw_lines(g, pen, p, ELLIPSE_N, 1);
}

WINAPI GpStatus gdiplus_GdipDrawEllipseI(struct gp_graphics *g, struct gp_pen *pen, int x, int y, int w, int h)
{
    return gdiplus_GdipDrawEllipse(g, pen, (REAL)x, (REAL)y, (REAL)w, (REAL)h);
}

WINAPI GpStatus gdiplus_GdipDrawLine(struct gp_graphics *g, struct gp_pen *pen, REAL x1, REAL y1, REAL x2, REAL y2)
{
    PointF p[2] = {{x1, y1}, {x2, y2}};
    return draw_lines(g, pen, p, 2, 0);
}

WINAPI GpStatus gdiplus_GdipDrawLineI(struct gp_graphics *g, struct gp_pen *pen, int x1, int y1, int x2, int y2)
{
    return gdiplus_GdipDrawLine(g, pen, (REAL)x1, (REAL)y1, (REAL)x2, (REAL)y2);
}

static PointF *points_of_ints(const POINT *p, int n)
{
    PointF *f = malloc((size_t)(n > 0 ? n : 1) * sizeof *f);
    if (f)
        for (int i = 0; i < n; i++) f[i] = (PointF){(REAL)p[i].x, (REAL)p[i].y};
    return f;
}

WINAPI GpStatus gdiplus_GdipDrawLines(struct gp_graphics *g, struct gp_pen *pen, const PointF *p, int n)
{
    return draw_lines(g, pen, p, n, 0);
}

WINAPI GpStatus gdiplus_GdipDrawLinesI(struct gp_graphics *g, struct gp_pen *pen, const POINT *p, int n)
{
    PointF *f = points_of_ints(p, n);
    if (!f) return OutOfMemory;
    GpStatus s = draw_lines(g, pen, f, n, 0);
    free(f);
    return s;
}

WINAPI GpStatus gdiplus_GdipDrawPolygon(struct gp_graphics *g, struct gp_pen *pen, const PointF *p, int n)
{
    return draw_lines(g, pen, p, n, 1);
}

WINAPI GpStatus gdiplus_GdipDrawPolygonI(struct gp_graphics *g, struct gp_pen *pen, const POINT *p, int n)
{
    PointF *f = points_of_ints(p, n);
    if (!f) return OutOfMemory;
    GpStatus s = draw_lines(g, pen, f, n, 1);
    free(f);
    return s;
}

WINAPI GpStatus gdiplus_GdipFillPolygon(struct gp_graphics *g, struct gp_brush *b, const PointF *p, int n, int mode)
{
    return fill_shape(g, b, p, n, mode == 1 /* FillModeWinding */);
}

WINAPI GpStatus gdiplus_GdipFillPolygonI(struct gp_graphics *g, struct gp_brush *b, const POINT *p, int n, int mode)
{
    PointF *f = points_of_ints(p, n);
    if (!f) return OutOfMemory;
    GpStatus s = fill_shape(g, b, f, n, mode == 1);
    free(f);
    return s;
}

WINAPI GpStatus gdiplus_GdipFillPolygon2(struct gp_graphics *g, struct gp_brush *b, const PointF *p, int n)
{
    return fill_shape(g, b, p, n, 0);
}

WINAPI GpStatus gdiplus_GdipFillPolygon2I(struct gp_graphics *g, struct gp_brush *b, const POINT *p, int n)
{
    return gdiplus_GdipFillPolygonI(g, b, p, n, 0);
}

/* ---- images drawn ---- */

static GpStatus draw_image(struct gp_graphics *g, struct gp_image *im, REAL x, REAL y, REAL w, REAL h, int sx, int sy,
                           int sw, int sh)
{
    if (!obj(g, O_GRAPHICS) || !obj(im, O_IMAGE)) return InvalidParameter;
    REAL dx0, dy0, dx1, dy1;
    map(g, x, y, &dx0, &dy0);
    map(g, x + w, y + h, &dx1, &dy1);
    int x0 = (int)lrintf(dx0), y0 = (int)lrintf(dy0), x1 = (int)lrintf(dx1), y1 = (int)lrintf(dy1);
    if (x1 <= x0 || y1 <= y0 || sw <= 0 || sh <= 0) return Ok;
    if (g->img) {
        struct gp_image *d = g->img;
        for (int yy = y0 < 0 ? 0 : y0; yy < y1 && yy < d->h; yy++) {
            int syy = sy + (int)((long long)(yy - y0) * sh / (y1 - y0));
            if (syy < 0 || syy >= im->h) continue;
            for (int xx = x0 < 0 ? 0 : x0; xx < x1 && xx < d->w; xx++) {
                int sxx = sx + (int)((long long)(xx - x0) * sw / (x1 - x0));
                if (sxx < 0 || sxx >= im->w) continue;
                blend(&d->px[(size_t)yy * d->w + xx], im->px[(size_t)syy * im->w + sxx]);
            }
        }
        return Ok;
    }
    /* on a DC: premultiplied into a DIB section, then AlphaBlend */
    HANDLE hbm = NULL;
    if (gdiplus_GdipCreateHBITMAPFromBitmap(im, &hbm, 0)) return OutOfMemory;
    HANDLE mdc = gdi32_CreateCompatibleDC(g->dc), old = gdi32_SelectObject(mdc, hbm);
    gdi32_AlphaBlend(g->dc, x0, y0, x1 - x0, y1 - y0, mdc, sx, sy, sw, sh, 0x01FF0000u /* AC_SRC_OVER, 255, AC_SRC_ALPHA */);
    gdi32_SelectObject(mdc, old);
    gdi32_DeleteDC(mdc);
    gdi32_DeleteObject(hbm);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipDrawImage(struct gp_graphics *g, struct gp_image *im, REAL x, REAL y)
{
    if (!obj(im, O_IMAGE)) return InvalidParameter;
    return draw_image(g, im, x, y, (REAL)im->w, (REAL)im->h, 0, 0, im->w, im->h);
}

WINAPI GpStatus gdiplus_GdipDrawImageI(struct gp_graphics *g, struct gp_image *im, int x, int y)
{
    return gdiplus_GdipDrawImage(g, im, (REAL)x, (REAL)y);
}

WINAPI GpStatus gdiplus_GdipDrawImageRect(struct gp_graphics *g, struct gp_image *im, REAL x, REAL y, REAL w, REAL h)
{
    if (!obj(im, O_IMAGE)) return InvalidParameter;
    return draw_image(g, im, x, y, w, h, 0, 0, im->w, im->h);
}

WINAPI GpStatus gdiplus_GdipDrawImageRectI(struct gp_graphics *g, struct gp_image *im, int x, int y, int w, int h)
{
    return gdiplus_GdipDrawImageRect(g, im, (REAL)x, (REAL)y, (REAL)w, (REAL)h);
}

/* the part (sx, sy, sw, sh) of the image, in src_unit (pixels), into the rectangle */
WINAPI GpStatus gdiplus_GdipDrawImageRectRect(struct gp_graphics *g, struct gp_image *im, REAL x, REAL y, REAL w, REAL h,
                                              REAL sx, REAL sy, REAL sw, REAL sh, int unit, const void *attrs,
                                              void *abort_cb, void *abort_data)
{
    (void)unit, (void)attrs, (void)abort_cb, (void)abort_data;
    return draw_image(g, im, x, y, w, h, (int)sx, (int)sy, (int)sw, (int)sh);
}

WINAPI GpStatus gdiplus_GdipDrawImageRectRectI(struct gp_graphics *g, struct gp_image *im, int x, int y, int w, int h,
                                               int sx, int sy, int sw, int sh, int unit, const void *attrs,
                                               void *abort_cb, void *abort_data)
{
    (void)unit, (void)attrs, (void)abort_cb, (void)abort_data;
    return draw_image(g, im, (REAL)x, (REAL)y, (REAL)w, (REAL)h, sx, sy, sw, sh);
}

/* ---- text ---- */

WINAPI GpStatus gdiplus_GdipCreateFontFamilyFromName(const WCHAR *name, void *collection, struct gp_family **out)
{
    (void)collection;
    if (!name || !out) return InvalidParameter;
    struct gp_family *f = calloc(1, sizeof *f);
    if (!f) return OutOfMemory;
    f->kind = O_FAMILY;
    size_t n = wlen(name);
    if (n > 31) n = 31;
    memcpy(f->name, name, n * sizeof(WCHAR));
    *out = f;
    return Ok;
}

static GpStatus generic_family(const char *name, struct gp_family **out)
{
    WCHAR w[32];
    int i = 0;
    for (; name[i] && i < 31; i++) w[i] = (WCHAR)name[i];
    w[i] = 0;
    return gdiplus_GdipCreateFontFamilyFromName(w, NULL, out);
}

WINAPI GpStatus gdiplus_GdipGetGenericFontFamilySansSerif(struct gp_family **out) { return generic_family("Microsoft Sans Serif", out); }
WINAPI GpStatus gdiplus_GdipGetGenericFontFamilySerif(struct gp_family **out) { return generic_family("Times New Roman", out); }
WINAPI GpStatus gdiplus_GdipGetGenericFontFamilyMonospace(struct gp_family **out) { return generic_family("Courier New", out); }

WINAPI GpStatus gdiplus_GdipDeleteFontFamily(struct gp_family *f)
{
    if (!obj(f, O_FAMILY)) return InvalidParameter;
    f->kind = 0;
    free(f);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCloneFontFamily(struct gp_family *f, struct gp_family **out)
{
    if (!obj(f, O_FAMILY)) return InvalidParameter;
    return gdiplus_GdipCreateFontFamilyFromName(f->name, NULL, out);
}

WINAPI GpStatus gdiplus_GdipGetFamilyName(struct gp_family *f, WCHAR *name, WORD lang)
{
    (void)lang;
    if (!obj(f, O_FAMILY) || !name) return InvalidParameter;
    memcpy(name, f->name, sizeof f->name);
    return Ok;
}

/* the size in pixels: UnitWorld 0, UnitPixel 2, UnitPoint 3, UnitInch 4, UnitDocument 5, UnitMillimeter 6 */
static REAL to_pixels(REAL v, int unit)
{
    switch (unit) {
    case 3: return v * 96.0f / 72.0f;
    case 4: return v * 96.0f;
    case 5: return v * 96.0f / 300.0f;
    case 6: return v * 96.0f / 25.4f;
    default: return v;
    }
}

WINAPI GpStatus gdiplus_GdipCreateFont(struct gp_family *f, REAL size, int style, int unit, struct gp_font **out)
{
    if (!obj(f, O_FAMILY) || !out || size <= 0) return InvalidParameter;
    struct gp_font *ft = calloc(1, sizeof *ft);
    if (!ft) return OutOfMemory;
    ft->kind = O_FONT;
    memcpy(ft->name, f->name, sizeof ft->name);
    ft->size = to_pixels(size, unit);
    ft->style = style;
    *out = ft;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCreateFontFromDC(HANDLE dc, struct gp_font **out)
{
    if (!out) return InvalidParameter;
    LONG tm[16] = {0};
    gdi32_GetTextMetricsW(dc, tm);
    struct gp_font *ft = calloc(1, sizeof *ft);
    if (!ft) return OutOfMemory;
    ft->kind = O_FONT;
    ft->size = tm[0] > 0 ? (REAL)(tm[0] - tm[3]) : 12.0f;      /* the height less the internal leading */
    *out = ft;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipDeleteFont(struct gp_font *f)
{
    if (!obj(f, O_FONT)) return InvalidParameter;
    f->kind = 0;
    free(f);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipGetFontSize(struct gp_font *f, REAL *size)
{
    if (!obj(f, O_FONT) || !size) return InvalidParameter;
    *size = f->size;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipCreateStringFormat(int flags, WORD lang, struct gp_format **out)
{
    (void)lang;
    if (!out) return InvalidParameter;
    struct gp_format *f = calloc(1, sizeof *f);
    if (!f) return OutOfMemory;
    f->kind = O_FORMAT;
    f->flags = flags;
    *out = f;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipStringFormatGetGenericDefault(struct gp_format **out) { return gdiplus_GdipCreateStringFormat(0, 0, out); }
WINAPI GpStatus gdiplus_GdipStringFormatGetGenericTypographic(struct gp_format **out) { return gdiplus_GdipCreateStringFormat(0x6004, 0, out); }

WINAPI GpStatus gdiplus_GdipDeleteStringFormat(struct gp_format *f)
{
    if (!obj(f, O_FORMAT)) return InvalidParameter;
    f->kind = 0;
    free(f);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipSetStringFormatAlign(struct gp_format *f, int a)
{
    if (!obj(f, O_FORMAT)) return InvalidParameter;
    f->align = a;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipSetStringFormatLineAlign(struct gp_format *f, int a)
{
    if (!obj(f, O_FORMAT)) return InvalidParameter;
    f->line_align = a;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipSetStringFormatFlags(struct gp_format *f, int flags)
{
    if (!obj(f, O_FORMAT)) return InvalidParameter;
    f->flags = flags;
    return Ok;
}

WINAPI GpStatus gdiplus_GdipSetStringFormatTrimming(struct gp_format *f, int t) { (void)t; return obj(f, O_FORMAT) ? Ok : InvalidParameter; }

static HANDLE gdi_font(const struct gp_font *f, REAL scale)
{
    int px = (int)lrintf(f->size * scale);
    return gdi32_CreateFontW(-(px > 0 ? px : 1), 0, 0, 0, (f->style & 1) ? 700 : 400, (f->style & 2) != 0,
                             (f->style & 4) != 0, (f->style & 8) != 0, 1, 0, 0, 0, 0, f->name[0] ? f->name : NULL);
}

/* DrawText's flags for a format (StringAlignmentNear 0, Center 1, Far 2) */
static UINT dt_flags(const struct gp_format *fmt, int has_box)
{
    UINT f = 0;
    if (fmt) {
        f |= fmt->align == 1 ? 1u : fmt->align == 2 ? 2u : 0u;
        if (fmt->flags & 0x1000) f |= 0x20;         /* StringFormatFlagsNoWrap: one line */
        else if (has_box) f |= 0x10;                /* DT_WORDBREAK */
        if (fmt->line_align && (f & 0x20)) f |= fmt->line_align == 1 ? 4u : 8u;
    } else if (has_box) {
        f |= 0x10;
    }
    if (!has_box) f |= 0x100;                       /* DT_NOCLIP */
    return f;
}

WINAPI GpStatus gdiplus_GdipDrawString(struct gp_graphics *g, const WCHAR *s, int len, struct gp_font *font,
                                       const RectF *layout, struct gp_format *fmt, struct gp_brush *brush)
{
    if (!obj(g, O_GRAPHICS) || !s || !obj(font, O_FONT) || !layout || !obj(brush, O_BRUSH)) return InvalidParameter;
    if (fmt && !obj(fmt, O_FORMAT)) return InvalidParameter;
    if (len < 0) len = (int)wlen(s);
    REAL x0, y0, x1, y1;
    map(g, layout->x, layout->y, &x0, &y0);
    map(g, layout->x + layout->w, layout->y + layout->h, &x1, &y1);
    int has_box = layout->w > 0 && layout->h > 0;
    RECT r = {(LONG)lrintf(x0), (LONG)lrintf(y0), has_box ? (LONG)lrintf(x1) : 100000, has_box ? (LONG)lrintf(y1) : 100000};
    UINT flags = dt_flags(fmt, has_box);
    HANDLE hf = gdi_font(font, g->sy);
    if (!g->img) {
        HANDLE of = gdi32_SelectObject(g->dc, hf);
        gdi32_SetBkMode(g->dc, 1);
        COLORREF old = gdi32_SetTextColor(g->dc, cref(brush->color));
        user32_DrawTextW(g->dc, s, len, &r, flags);
        gdi32_SetTextColor(g->dc, old);
        gdi32_SelectObject(g->dc, of);
        gdi32_DeleteObject(hf);
        return Ok;
    }
    /* on a bitmap: white on black into a mask the bitmap's size, then the brush through it */
    struct gp_image *im = g->img;
    BITMAPINFOHEADER bi = {sizeof bi, im->w, -im->h, 1, 32, 0, 0, 0, 0, 0, 0};
    void *bits = NULL;
    HANDLE mbm = gdi32_CreateDIBSection(NULL, &bi, 0, &bits, NULL, 0);
    if (!mbm || !bits) {
        gdi32_DeleteObject(hf);
        return OutOfMemory;
    }
    memset(bits, 0, (size_t)im->w * (size_t)im->h * 4);
    HANDLE mdc = gdi32_CreateCompatibleDC(NULL), ob = gdi32_SelectObject(mdc, mbm), of = gdi32_SelectObject(mdc, hf);
    gdi32_SetBkMode(mdc, 1);
    gdi32_SetTextColor(mdc, 0xffffff);
    user32_DrawTextW(mdc, s, len, &r, flags);
    gdi32_SelectObject(mdc, of);
    gdi32_SelectObject(mdc, ob);
    gdi32_DeleteDC(mdc);
    gdi32_DeleteObject(hf);
    const uint32_t *m = bits;
    uint32_t a = brush->color >> 24;
    for (long i = 0; i < (long)im->w * im->h; i++) {
        uint32_t v = m[i] & 0xffffff;
        if (!v) continue;
        uint32_t cov = ((v >> 16 & 255) + (v >> 8 & 255) + (v & 255)) / 3;
        blend(&im->px[i], (cov * a / 255) << 24 | (brush->color & 0xffffff));
    }
    gdi32_DeleteObject(mbm);
    return Ok;
}

WINAPI GpStatus gdiplus_GdipMeasureString(struct gp_graphics *g, const WCHAR *s, int len, struct gp_font *font,
                                          const RectF *layout, struct gp_format *fmt, RectF *box, int *chars, int *lines)
{
    if (!obj(g, O_GRAPHICS) || !s || !obj(font, O_FONT) || !layout || !box) return InvalidParameter;
    if (len < 0) len = (int)wlen(s);
    int has_box = layout->w > 0 && layout->h > 0;
    RECT r = {0, 0, has_box ? (LONG)lrintf(layout->w) : 100000, has_box ? (LONG)lrintf(layout->h) : 100000};
    HANDLE dc = user32_GetDC(NULL), hf = gdi_font(font, 1), of = gdi32_SelectObject(dc, hf);
    int h = user32_DrawTextW(dc, s, len, &r, dt_flags(fmt, has_box) | 0x400 /* DT_CALCRECT */);
    LONG tm[16] = {0};
    gdi32_GetTextMetricsW(dc, tm);
    gdi32_SelectObject(dc, of);
    gdi32_DeleteObject(hf);
    user32_ReleaseDC(NULL, dc);
    *box = (RectF){layout->x, layout->y, (REAL)(r.right - r.left), (REAL)h};
    if (chars) *chars = len;
    if (lines) *lines = tm[0] > 0 ? (h + (int)tm[0] - 1) / (int)tm[0] : 1;
    return Ok;
}

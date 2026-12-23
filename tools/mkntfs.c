/*
 * mkntfs: make an NTFS volume from a host directory, for testing.
 *
 *   mkntfs IMAGE SIZE_MB --from DIR [options]
 *
 * No NTFS tools exist on the build host (no ntfs-3g, no mkntfs, no Linux
 * kernel), so this writes NTFS 3.1 from the published descriptions of the
 * format (the Linux-NTFS project's documentation, as ntfs-3g and Linux's
 * ntfs3 read it), independently of Ditto's driver.  It makes what a
 * reading driver meets on a Windows disk:
 *
 *   - the boot sector and its backup in the volume's last sector;
 *   - the MFT with the 16 system files, $MFTMirr, $Bitmap, $UpCase,
 *     $Volume (label, version, dirty flag), $AttrDef, $Boot, $BadClus,
 *     $Secure and $Extend, with update sequence (fixup) arrays;
 *   - small files kept inside their MFT records (resident), the rest in
 *     clusters described by run lists;
 *   - directories as B-trees ordered by $UpCase: resident roots, INDX
 *     blocks, several levels (--node-entries forces small nodes), and the
 *     root directory's own "." entry and system file entries;
 *   - long and short (8.3) names (--dos), or POSIX names;
 *   - hard links (host files with several links), symbolic links (host
 *     symlinks) and junctions (--junction NAME=C:\PATH) as reparse points,
 *     and WSL symlinks (--lxlink NAME=TARGET);
 *   - fragmented files (--frag GLOB, scattered runs), a fragmented MFT
 *     (--frag-mft), sparse files (--sparse GLOB), LZNT1-compressed files
 *     (--compress GLOB), EFS-flagged files (--encrypt GLOB, data left
 *     plain), and attribute lists with extension records when a file's
 *     runs don't fit one record (--attrlist GLOB, or by itself).
 *
 * Other options: --label LABEL, --cluster BYTES, --dirty (the volume is
 * marked as Windows leaves it after a crash), --seed N (the scattering;
 * the same seed gives the same volume).
 *
 * What it does not make: a valid $LogFile (it is zeroed; Windows would
 * reset it), security descriptors ($Secure is empty), object ids, quotas,
 * or alternate data streams.  Nothing here is checked by Windows.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ntfs.h"

#include <dirent.h>
#include <fnmatch.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wctype.h>

#define SECTOR 512
#define REC 1024
#define IDX 4096
#define NT_EPOCH 11644473600.0

/* attribute types */
enum { SI = 0x10, ALIST = 0x20, FN = 0x30, OBJID = 0x40, SECDESC = 0x50, VOLNAME = 0x60, VOLINFO = 0x70, DATA = 0x80,
       IROOT = 0x90, IALLOC = 0xA0, BITMAP = 0xB0, REPARSE = 0xC0 };
#define END 0xFFFFFFFFu

/* file attribute flags */
#define FA_HIDDEN 0x2
#define FA_SYSTEM 0x4
#define FA_ARCHIVE 0x20
#define FA_SPARSE 0x200
#define FA_REPARSE 0x400
#define FA_COMPRESSED 0x800
#define FA_ENCRYPTED 0x4000
#define FA_DIR 0x10000000u          /* in $FILE_NAME: the record has a $I30 index */

/* attribute header flags */
#define AF_COMPRESSED 0x0001
#define AF_ENCRYPTED 0x4000
#define AF_SPARSE 0x8000

#define TAG_SYMLINK 0xA000000Cu
#define TAG_MOUNT 0xA0000003u
#define TAG_LX 0xA000001Du

enum { NS_POSIX, NS_WIN32, NS_DOS, NS_BOTH };

static size_t a8(size_t n) { return (n + 7) & ~(size_t)7; }

static uint64_t nt_time(double t) { return (uint64_t)llrint((t + NT_EPOCH) * 10000000.0); }

static uint16_t UPCASE[65536];

/* ---- options ---- */

struct globs {
    char **v;
    int n;
};

static struct {
    const char *image, *src, *label;
    long size_mb;
    uint32_t cs;
    bool dos, frag_mft, dirty;
    struct globs frag, sparse, compress, encrypt, attrlist, junction, lxlink;
    int node_entries;
    long seed;
} opt;

static void glob_add(struct globs *g, const char *s)
{
    g->v = xrealloc(g->v, (g->n + 1) * sizeof *g->v);
    g->v[g->n++] = xstrdup(s);
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static bool match(const struct globs *g, const char *rel)
{
    for (int i = 0; i < g->n; i++)
        if (!fnmatch(g->v[i], rel, 0) || !fnmatch(g->v[i], base_name(rel), 0)) return true;
    return false;
}

__attribute__((noreturn, format(printf, 1, 2))) static void quit(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

/* ---- runs ---- */

struct run {
    int64_t lcn;                    /* -1: sparse */
    uint64_t n;
};

struct runs {
    struct run *v;
    size_t n;
};

static void runs_add(struct runs *r, int64_t lcn, uint64_t n)
{
    r->v = xrealloc(r->v, (r->n + 1) * sizeof *r->v);
    r->v[r->n++] = (struct run){lcn, n};
}

static void runs_cat(struct runs *r, const struct runs *more)
{
    for (size_t i = 0; i < more->n; i++) runs_add(r, more->v[i].lcn, more->v[i].n);
}

static uint64_t runs_total(const struct runs *r)
{
    uint64_t t = 0;
    for (size_t i = 0; i < r->n; i++) t += r->v[i].n;
    return t;
}

static int bytes_for(uint64_t n)
{
    int b = 0;
    while (n) b++, n >>= 8;
    return b ? b : 1;
}

static void encode_runs(const struct runs *r, struct buf *out)
{
    int64_t prev = 0;
    for (size_t i = 0; i < r->n; i++) {
        uint64_t n = r->v[i].n;
        int lb = bytes_for(n);
        if (r->v[i].lcn < 0) {
            buf_addc(out, lb);
            for (int k = 0; k < lb; k++) buf_addc(out, n >> (8 * k));
            continue;
        }
        int64_t d = r->v[i].lcn - prev;
        int ob = 1;
        while (!(d >= -((int64_t)1 << (8 * ob - 1)) && d < ((int64_t)1 << (8 * ob - 1)))) ob++;
        buf_addc(out, ob << 4 | lb);
        for (int k = 0; k < lb; k++) buf_addc(out, n >> (8 * k));
        for (int k = 0; k < ob; k++) buf_addc(out, (uint64_t)d >> (8 * k));
        prev = r->v[i].lcn;
    }
    buf_addc(out, 0);
}

static struct runs merge_runs(const struct runs *in)
{
    struct runs out = {0};
    for (size_t i = 0; i < in->n; i++) {
        if (out.n) {
            struct run *p = &out.v[out.n - 1];
            if ((p->lcn < 0 && in->v[i].lcn < 0) || (p->lcn >= 0 && in->v[i].lcn >= 0 && p->lcn + (int64_t)p->n == in->v[i].lcn)) {
                p->n += in->v[i].n;
                continue;
            }
        }
        runs_add(&out, in->v[i].lcn, in->v[i].n);
    }
    return out;
}

/* ---- the volume ---- */

static struct {
    uint64_t size, total_sectors, clusters, cursor;
    uint32_t cs;
    uint8_t *img, *used;
    struct mt rnd;
} v;

static void mark(uint64_t lcn, uint64_t n)
{
    for (uint64_t c = lcn; c < lcn + n; c++) {
        if (c >= v.clusters) quit("mkntfs: cluster %llu is past the volume", (unsigned long long)c);
        if (v.used[c]) quit("mkntfs: cluster %llu given out twice", (unsigned long long)c);
        v.used[c] = 1;
    }
}

/* n clusters -> runs */
static struct runs alloc_at(uint64_t n, int64_t at, bool frag)
{
    struct runs r = {0};
    if (!n) return r;
    if (at >= 0) {
        mark(at, n);
        runs_add(&r, at, n);
        return r;
    }
    if (!frag) {
        uint64_t run = 0;
        for (uint64_t c = v.cursor; c < v.clusters; c++) {
            run = v.used[c] ? 0 : run + 1;
            if (run == n) {
                uint64_t lcn = c - n + 1;
                mark(lcn, n);
                v.cursor = c + 1;
                runs_add(&r, lcn, n);
                return r;
            }
        }
        quit("mkntfs: the volume is full");
    }
    uint64_t c = v.cursor, left = n;
    while (left) {
        while (c < v.clusters && v.used[c]) c++;
        if (c >= v.clusters) quit("mkntfs: the volume is full");
        uint64_t take = mt_randint(&v.rnd, 1, 3);
        if (take > left) take = left;
        uint64_t k = 0;
        while (k < take && c + k < v.clusters && !v.used[c + k]) k++;
        mark(c, k);
        runs_add(&r, c, k);
        left -= k;
        c += k + mt_randint(&v.rnd, 1, 2);      /* leave a free gap */
    }
    struct runs m = merge_runs(&r);
    free(r.v);
    return m;
}

static struct runs alloc(uint64_t n, bool frag) { return alloc_at(n, -1, frag); }

static void write_runs(const struct runs *r, const uint8_t *data, size_t len)
{
    uint64_t p = 0;
    for (size_t i = 0; i < r->n; i++) {
        if (r->v[i].lcn >= 0 && p < len) {
            uint64_t n = r->v[i].n * v.cs;
            if (n > len - p) n = len - p;
            memcpy(v.img + r->v[i].lcn * v.cs, data + p, n);
        }
        p += r->v[i].n * v.cs;
    }
}

/* ---- attributes and records ---- */

struct attr {
    uint32_t type;
    const char *name;                   /* ASCII */
    bool resident;
    uint8_t *value;
    size_t vlen;
    struct runs runs;
    int64_t start_vcn, last_vcn, alloc, size, init;
    uint16_t flags;
    uint8_t cu;
    bool has_comp;
    int64_t comp_size;
    bool indexed;
    uint16_t id;
};

static struct attr *attr_new(uint32_t type, const char *name)
{
    struct attr *a = xcalloc(1, sizeof *a);
    a->type = type;
    a->name = name ? name : "";
    a->resident = true;
    a->last_vcn = -1;
    return a;
}

static struct attr *resident(uint32_t type, const char *name, const void *value, size_t n, bool indexed)
{
    struct attr *a = attr_new(type, name);
    a->value = xmalloc(n + 1);
    memcpy(a->value, value, n);
    a->vlen = n;
    a->indexed = indexed;
    return a;
}

static struct attr *resident_buf(uint32_t type, const char *name, struct buf *b, bool indexed)
{
    struct attr *a = resident(type, name, b->data ? b->data : (uint8_t *)"", b->len, indexed);
    buf_free(b);
    return a;
}

static void attr_encode(const struct attr *a, struct buf *out)
{
    size_t nl = strlen(a->name), start = out->len;
    if (a->resident) {
        size_t name_off = 24, val_off = a8(name_off + 2 * nl), length = a8(val_off + a->vlen);
        buf_zero(out, length);
        uint8_t *b = out->data + start;
        put32(b, a->type);
        put32(b + 4, length);
        b[8] = 0;
        b[9] = nl;
        put16(b + 10, nl ? name_off : 0);
        put16(b + 12, a->flags);
        put16(b + 14, a->id);
        put32(b + 16, a->vlen);
        put16(b + 20, val_off);
        b[22] = a->indexed;
        for (size_t i = 0; i < nl; i++) put16(b + name_off + 2 * i, (uint8_t)a->name[i]);
        if (a->vlen) memcpy(b + val_off, a->value, a->vlen);
        return;
    }
    size_t hdr = a->has_comp ? 72 : 64, name_off = hdr;
    struct buf pairs = {0};
    encode_runs(&a->runs, &pairs);
    size_t run_off = a8(name_off + 2 * nl), length = a8(run_off + pairs.len);
    buf_zero(out, length);
    uint8_t *b = out->data + start;
    put32(b, a->type);
    put32(b + 4, length);
    b[8] = 1;
    b[9] = nl;
    put16(b + 10, nl ? name_off : 0);
    put16(b + 12, a->flags);
    put16(b + 14, a->id);
    put64(b + 16, a->start_vcn);
    put64(b + 24, a->last_vcn);
    put16(b + 32, run_off);
    b[34] = a->cu;
    put64(b + 40, a->alloc);
    put64(b + 48, a->size);
    put64(b + 56, a->init);
    if (a->has_comp) put64(b + 64, a->comp_size);
    for (size_t i = 0; i < nl; i++) put16(b + name_off + 2 * i, (uint8_t)a->name[i]);
    memcpy(b + run_off, pairs.data, pairs.len);
    buf_free(&pairs);
}

static size_t attr_len(const struct attr *a)
{
    struct buf b = {0};
    attr_encode(a, &b);
    size_t n = b.len;
    buf_free(&b);
    return n;
}

struct attrs {
    struct attr **v;
    size_t n;
};

static void attrs_add(struct attrs *l, struct attr *a)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = a;
}

/* A 1 KiB FILE record holding attrs, or NULL if they don't fit. */
static uint8_t *make_record(uint64_t recno, uint16_t seq, const struct attrs *attrs, uint16_t flags, uint64_t base,
                            uint16_t links)
{
    int usa_cnt = REC / SECTOR + 1;
    size_t off = a8(0x30 + 2 * usa_cnt);
    struct buf body = {0};
    for (size_t i = 0; i < attrs->n; i++) {
        attrs->v[i]->id = i;
        attr_encode(attrs->v[i], &body);
    }
    size_t used = off + body.len + 8;
    if (used > REC) {
        buf_free(&body);
        return NULL;
    }
    uint8_t *b = xcalloc(REC, 1);
    memcpy(b, "FILE", 4);
    put16(b + 4, 0x30);
    put16(b + 6, usa_cnt);
    put64(b + 8, 0);
    put16(b + 16, seq);
    put16(b + 18, links);
    put16(b + 20, off);
    put16(b + 22, flags);
    put32(b + 24, used);
    put32(b + 28, REC);
    put64(b + 32, base);
    put16(b + 40, attrs->n);
    put16(b + 42, 0);
    put32(b + 44, recno);
    if (body.len) memcpy(b + off, body.data, body.len);
    put32(b + off + body.len, END);
    put32(b + off + body.len + 4, 0);
    ntfs_fixup_write(b, 1);
    buf_free(&body);
    return b;
}

static void si_value(struct buf *b, double mtime, double atime, uint32_t fa)
{
    uint8_t s[72] = {0};
    uint64_t t = nt_time(mtime), a = nt_time(atime);
    put64(s, t);
    put64(s + 8, t);
    put64(s + 16, t);
    put64(s + 24, a);
    put32(s + 32, fa);
    put32(s + 52, 0x100);
    buf_add(b, s, 72);
}

static void fn_value(struct buf *b, uint64_t parent_ref, const char *name, int ns, double mtime, int64_t alloc,
                     int64_t size, uint32_t fa, uint32_t reparse_tag)
{
    uint16_t units[512];
    size_t nu = utf8_to_utf16(name, units, 512);
    uint8_t s[66] = {0};
    uint64_t t = nt_time(mtime);
    put64(s, parent_ref);
    put64(s + 8, t);
    put64(s + 16, t);
    put64(s + 24, t);
    put64(s + 32, t);
    put64(s + 40, alloc);
    put64(s + 48, size);
    put32(s + 56, fa);
    put32(s + 60, reparse_tag);
    s[64] = nu;
    s[65] = ns;
    buf_add(b, s, 66);
    for (size_t i = 0; i < nu; i++) buf_addc(b, units[i] & 0xFF), buf_addc(b, units[i] >> 8);
}

/* index entries; subnode -1: none */
static void index_entry(struct buf *b, uint64_t ref, const uint8_t *key, size_t kl, int64_t subnode)
{
    size_t length = a8(16 + kl) + (subnode >= 0 ? 8 : 0), start = b->len;
    buf_zero(b, length);
    uint8_t *e = b->data + start;
    put64(e, ref);
    put16(e + 8, length);
    put16(e + 10, kl);
    put16(e + 12, subnode >= 0 ? 1 : 0);
    memcpy(e + 16, key, kl);
    if (subnode >= 0) put64(e + length - 8, subnode);
}

static void end_entry(struct buf *b, int64_t subnode)
{
    size_t length = 16 + (subnode >= 0 ? 8 : 0), start = b->len;
    buf_zero(b, length);
    uint8_t *e = b->data + start;
    put16(e + 8, length);
    put16(e + 12, 2 | (subnode >= 0 ? 1 : 0));
    if (subnode >= 0) put64(e + 16, subnode);
}

static void index_header(struct buf *out, const struct buf *entries, bool large)
{
    uint8_t h[16] = {0};
    size_t total = 16 + entries->len;
    put32(h, 16);
    put32(h + 4, total);
    put32(h + 8, total);
    h[12] = large;
    buf_add(out, h, 16);
    buf_add(out, entries->data, entries->len);
}

static void iroot_head(struct buf *out, uint8_t per_block)
{
    uint8_t h[16] = {0};
    put32(h, FN);
    put32(h + 4, 1);
    put32(h + 8, IDX);
    h[12] = per_block;
    buf_add(out, h, 16);
}

/* ---- names ---- */

/* the code points of UTF-8 text */
static size_t code_points(const char *s, uint32_t *out, size_t max)
{
    uint16_t u[1024];
    size_t nu = utf8_to_utf16(s, u, 1024), n = 0;
    for (size_t i = 0; i < nu && n < max; i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < nu) c = 0x10000 + ((c - 0xD800) << 10) + (u[++i] - 0xDC00);
        out[n++] = c;
    }
    return n;
}

/* A character in upper case by Unicode's full case mapping (some become
   two or three characters, as SpecialCasing.txt says). */
static size_t full_upper(uint32_t c, uint32_t *out)
{
    static const struct {
        uint32_t c;
        const char *up;
    } special[] = {{0xDF, "SS"}, {0x17F, "S"}, {0x131, "I"}, {0xFB00, "FF"}, {0xFB01, "FI"}, {0xFB02, "FL"},
                   {0xFB03, "FFI"}, {0xFB04, "FFL"}, {0xFB05, "ST"}, {0xFB06, "ST"}};
    if (c < 0x80) {
        out[0] = c >= 'a' && c <= 'z' ? c - 32 : c;
        return 1;
    }
    for (size_t i = 0; i < sizeof special / sizeof special[0]; i++)
        if (special[i].c == c) {
            size_t n = strlen(special[i].up);
            for (size_t k = 0; k < n; k++) out[k] = special[i].up[k];
            return n;
        }
    static const uint32_t two[][3] = {{0x149, 0x2BC, 'N'}, {0x1F0, 'J', 0x30C}, {0x1E96, 'H', 0x331},
                                      {0x1E97, 'T', 0x308}, {0x1E98, 'W', 0x30A}, {0x1E99, 'Y', 0x30A},
                                      {0x1E9A, 'A', 0x2BE}};
    for (size_t i = 0; i < sizeof two / sizeof two[0]; i++)
        if (two[i][0] == c) {
            out[0] = two[i][1], out[1] = two[i][2];
            return 2;
        }
    out[0] = c < 0x10000 ? UPCASE[c] : (uint32_t)towupper(c);
    return 1;
}

static void put_cp(struct buf *b, uint32_t c)
{
    uint16_t u[2];
    size_t n = 0;
    if (c >= 0x10000) u[n++] = 0xD800 + ((c - 0x10000) >> 10), u[n++] = 0xDC00 + ((c - 0x10000) & 0x3FF);
    else u[n++] = c;
    char *s = utf16_to_utf8(u, n);
    buf_adds(b, s);
    free(s);
}

static char *upper_str(const char *s)
{
    uint32_t cp[1024], up[3];
    size_t n = code_points(s, cp, 1024);
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n; i++) {
        size_t k = full_upper(cp[i], up);
        for (size_t j = 0; j < k; j++) put_cp(&b, up[j]);
    }
    return (char *)b.data;
}

static const char SHORT_OK[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&";

static bool dos_name_ok(const char *name)
{
    if (!strcmp(name, ".") || !strcmp(name, "..")) return false;
    const char *dot = strchr(name, '.');
    size_t bl = dot ? (size_t)(dot - name) : strlen(name);
    const char *ext = dot ? dot + 1 : "";
    if (!bl || bl > 8 || strlen(ext) > 3 || strchr(ext, '.')) return false;
    for (const char *p = name; *p; p++)
        if (*p != '.' && (!strchr(SHORT_OK, *p) || !*p)) return false;
    return true;
}

struct taken {
    char **v;
    size_t n;
};

static bool is_taken(const struct taken *t, const char *s)
{
    for (size_t i = 0; i < t->n; i++)
        if (!strcmp(t->v[i], s)) return true;
    return false;
}

static void take(struct taken *t, const char *s)
{
    t->v = xrealloc(t->v, (t->n + 1) * sizeof *t->v);
    t->v[t->n++] = xstrdup(s);
}

static char *clean(const uint32_t *cp, size_t n)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n; i++) {
        uint32_t up[3];
        size_t k = full_upper(cp[i], up);
        for (size_t j = 0; j < k; j++) {
            uint32_t c = up[j];
            if (c == ' ' || c == '.') continue;
            bool alnum = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
            buf_addc(&b, c < 0x80 && (alnum || strchr("$%'-_@~`!(){}^#&", c)) ? (int)c : '_');
        }
    }
    return (char *)b.data;
}

/* Windows' 8.3 form of a long name: BASE~N.EXT, unique in its directory. */
static char *make_short(const char *name, struct taken *taken)
{
    uint32_t cp[1024];
    size_t n = code_points(name, cp, 1024), lead = 0;
    while (lead < n && cp[lead] == '.') lead++;
    bool has_dot = false;
    for (size_t i = lead; i < n; i++) has_dot |= cp[i] == '.';
    size_t bn = n, es = n;                  /* the base: cp[0..bn), the extension: cp[es..n) */
    if (has_dot) {
        size_t last = n;
        for (size_t i = 0; i < n; i++)
            if (cp[i] == '.') last = i;
        bn = last, es = last + 1;
    }
    if (!bn) bn = n, es = n;
    char *b = clean(cp, bn), *e = clean(cp + es, n - es);
    if (strlen(e) > 3) e[3] = 0;
    if (!*b) {
        free(b);
        b = xstrdup("FILE");
    }
    char *plain = *e ? xasprintf("%s.%s", b, e) : xstrdup(b);
    char *upper = upper_str(name);
    if (strlen(b) <= 8 && !strcmp(plain, upper) && !is_taken(taken, plain)) {
        take(taken, plain);
        free(b), free(e), free(upper);
        return plain;
    }
    free(plain), free(upper);
    for (int k = 1; k < 1000000; k++) {
        char tail[16];
        snprintf(tail, sizeof tail, "~%d", k);
        int keep = 8 - (int)strlen(tail);
        char *cand = *e ? xasprintf("%.*s%s.%s", keep, b, tail, e) : xasprintf("%.*s%s", keep, b, tail);
        char *cu = upper_str(cand);
        if (!is_taken(taken, cu)) {
            take(taken, cu);
            free(cu), free(b), free(e);
            return cand;
        }
        free(cu), free(cand);
    }
    quit("mkntfs: too many short names");
}

/* ---- the host side: files, directories, links ---- */

enum kind { K_DIR, K_FILE, K_LINK, K_JUNCTION, K_LXLINK };

struct node;
struct link_name {
    struct node *parent;
    char *name;
};
struct child {
    char *name;
    struct node *node;
};
struct short_name {
    struct node *parent;
    char *name, *short_;
};

struct node {
    char *host, *rel, *target;
    enum kind kind;
    struct link_name *names;
    size_t nnames;
    uint64_t recno;
    uint16_t seq;
    struct child *children;
    size_t nchildren;
    double mtime, atime;
    uint32_t fa, fn_flags, reparse_tag;
    int64_t alloc, size;
    struct short_name *shorts;
    size_t nshorts;
    /* the link: tag, substitute and print names, flags (-1: none) */
    uint32_t ltag;
    char *lsubst, *lprint;
    int lflags;
    /* the data */
    uint8_t *data;
    uint16_t data_flags;
    struct runs runs;
    bool resident, has_comp;
    int64_t comp_size;
    uint8_t cu;
    dev_t dev;
    ino_t ino;
};

static uint64_t ref_of(const struct node *n) { return n->recno | (uint64_t)n->seq << 48; }

static struct node *node_new(const char *host, const char *name, struct node *parent, enum kind kind)
{
    struct node *n = xcalloc(1, sizeof *n);
    n->host = host ? xstrdup(host) : NULL;
    n->kind = kind;
    n->names = xmalloc(sizeof *n->names);
    n->names[0] = (struct link_name){parent, xstrdup(name)};
    n->nnames = 1;
    n->seq = 1;
    struct stat st;
    if (host && lstat(host, &st) == 0) {
        n->mtime = (double)st.st_mtim.tv_sec + st.st_mtim.tv_nsec * 1e-9;
        n->atime = (double)st.st_atim.tv_sec + st.st_atim.tv_nsec * 1e-9;
    } else {
        n->mtime = n->atime = 1700000000;
    }
    n->fa = FA_ARCHIVE;
    n->lflags = -1;
    return n;
}

static void add_child(struct node *d, const char *name, struct node *c)
{
    d->children = xrealloc(d->children, (d->nchildren + 1) * sizeof *d->children);
    d->children[d->nchildren++] = (struct child){xstrdup(name), c};
}

static struct node **nodes;
static size_t nnodes;
static struct node **by_inode;
static size_t nby_inode;

static void add_node(struct node *n)
{
    nodes = xrealloc(nodes, (nnodes + 1) * sizeof *nodes);
    nodes[nnodes++] = n;
}

static void scan(struct node *node, const char *rel)
{
    DIR *d = opendir(node->host);
    if (!d) die_errno("%s", node->host);
    char **names = NULL;
    size_t n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        names = xrealloc(names, (n + 1) * sizeof *names);
        names[n++] = xstrdup(e->d_name);
    }
    closedir(d);
    qsort(names, n, sizeof *names, cmp_strp);
    for (size_t i = 0; i < n; i++) {
        char *p = xasprintf("%s/%s", node->host, names[i]);
        char *r = *rel ? xasprintf("%s/%s", rel, names[i]) : xstrdup(names[i]);
        struct stat st, fst;
        if (lstat(p, &st)) die_errno("%s", p);
        enum kind kind;
        if (S_ISLNK(st.st_mode)) {
            kind = K_LINK;
        } else if (stat(p, &fst) == 0 && S_ISDIR(fst.st_mode)) {
            kind = K_DIR;
        } else {
            kind = K_FILE;
            struct node *other = NULL;
            for (size_t k = 0; st.st_nlink > 1 && k < nby_inode && !other; k++)
                if (by_inode[k]->dev == st.st_dev && by_inode[k]->ino == st.st_ino) other = by_inode[k];
            if (other) {
                other->names = xrealloc(other->names, (other->nnames + 1) * sizeof *other->names);
                other->names[other->nnames++] = (struct link_name){node, xstrdup(names[i])};
                add_child(node, names[i], other);
                free(p), free(r);
                continue;
            }
        }
        struct node *c = node_new(p, names[i], node, kind);
        c->rel = r;
        if (kind == K_FILE && st.st_nlink > 1) {
            c->dev = st.st_dev, c->ino = st.st_ino;
            by_inode = xrealloc(by_inode, (nby_inode + 1) * sizeof *by_inode);
            by_inode[nby_inode++] = c;
        }
        add_child(node, names[i], c);
        add_node(c);
        if (kind == K_DIR) scan(c, r);
        free(p);
    }
    for (size_t i = 0; i < n; i++) free(names[i]);
    free(names);
}

static struct node *parent_for(struct node *root, const char *rel)
{
    struct node *d = root;
    char *copy = xstrdup(rel), *last = strrchr(copy, '/');
    if (!last) {
        free(copy);
        return d;
    }
    *last = 0;
    char *save;
    for (char *part = strtok_r(copy, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
        struct node *next = NULL;
        for (size_t i = 0; i < d->nchildren && !next; i++)
            if (!strcmp(d->children[i].name, part) && d->children[i].node->kind == K_DIR) next = d->children[i].node;
        if (!next) quit("mkntfs: %s: no such directory", rel);
        d = next;
    }
    free(copy);
    return d;
}

static const char *short_of(const struct node *n, const struct node *parent, const char *name)
{
    for (size_t i = 0; i < n->nshorts; i++)
        if (n->shorts[i].parent == parent && !strcmp(n->shorts[i].name, name)) return n->shorts[i].short_;
    return NULL;
}

/* ---- index entries, sorted as $UpCase has it ---- */

struct ient {
    uint16_t *up, *units;
    size_t nu;
    uint64_t ref;
    uint8_t *key;
    size_t klen;
    size_t order;
};

struct ients {
    struct ient *v;
    size_t n;
};

static void ient_add(struct ients *l, const char *name, uint64_t ref, struct buf *key)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    struct ient *e = &l->v[l->n];
    uint16_t units[512];
    e->nu = utf8_to_utf16(name, units, 512);
    e->units = xmalloc(e->nu * 2 + 2);
    e->up = xmalloc(e->nu * 2 + 2);
    for (size_t i = 0; i < e->nu; i++) e->units[i] = units[i], e->up[i] = UPCASE[units[i]];
    e->ref = ref;
    e->key = key->data;
    e->klen = key->len;
    e->order = l->n++;
    key->data = NULL;
    key->len = key->cap = 0;
}

static int cmp_units(const uint16_t *a, size_t an, const uint16_t *b, size_t bn)
{
    for (size_t i = 0; i < an && i < bn; i++)
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    return an < bn ? -1 : an > bn;
}

static int cmp_ient(const void *pa, const void *pb)
{
    const struct ient *a = pa, *b = pb;
    int c = cmp_units(a->up, a->nu, b->up, b->nu);
    if (!c) c = cmp_units(a->units, a->nu, b->units, b->nu);
    if (!c) c = a->order < b->order ? -1 : a->order > b->order;
    return c;
}

/* The index entries of directory d. */
static void entries_of(struct node *d, struct ients *out)
{
    struct taken taken = {0};
    for (size_t i = 0; i < d->nchildren; i++)
        if (opt.dos && dos_name_ok(d->children[i].name)) {
            char *u = upper_str(d->children[i].name);
            take(&taken, u);
            free(u);
        }
    for (size_t i = 0; i < d->nchildren; i++) {
        const char *name = d->children[i].name;
        struct node *c = d->children[i].node;
        int64_t alloc = c->kind != K_FILE ? 0 : c->alloc, size = c->kind != K_FILE ? 0 : c->size;
        uint32_t fa = c->fa | c->fn_flags;
        const char *nm[2];
        int ns[2], k = 0;
        if (opt.dos) {
            if (dos_name_ok(name)) {
                nm[k] = name, ns[k++] = NS_BOTH;
            } else {
                char *s = make_short(name, &taken);
                c->shorts = xrealloc(c->shorts, (c->nshorts + 1) * sizeof *c->shorts);
                c->shorts[c->nshorts++] = (struct short_name){d, xstrdup(name), s};
                nm[k] = name, ns[k++] = NS_WIN32;
                nm[k] = s, ns[k++] = NS_DOS;
            }
        } else {
            nm[k] = name, ns[k++] = NS_POSIX;
        }
        for (int j = 0; j < k; j++) {
            struct buf key = {0};
            fn_value(&key, ref_of(d), nm[j], ns[j], c->mtime, alloc, size, fa, c->reparse_tag);
            ient_add(out, nm[j], ref_of(c), &key);
        }
    }
    for (size_t i = 0; i < taken.n; i++) free(taken.v[i]);
    free(taken.v);
}

/* ---- the B-trees ---- */

#define USA_IDX (IDX / SECTOR + 1)
static size_t idx_entries_off(void) { return a8(0x28 + 2 * USA_IDX); }
static uint32_t vcn_unit;

struct raw {
    uint64_t ref;
    const uint8_t *key;
    size_t klen;
};

/* the root's entries with optional child pointers; false if too big */
static bool try_root(const struct raw *raw, size_t n, const int64_t *child, long budget, struct buf *out)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n; i++) index_entry(&b, raw[i].ref, raw[i].key, raw[i].klen, child ? child[i] : -1);
    end_entry(&b, child ? child[n] : -1);
    if ((long)b.len > budget) {
        buf_free(&b);
        return false;
    }
    *out = b;
    return true;
}

struct blocks {
    uint8_t **v;
    size_t n;
};

/* A B-tree of raw: the root's entries (and whether it is large), and the blocks. */
static bool build_tree(const struct raw *raw0, size_t n0, long budget, long large_budget, struct buf *root,
                       struct blocks *blocks)
{
    blocks->v = NULL;
    blocks->n = 0;
    if ((!opt.node_entries || n0 <= (size_t)opt.node_entries) && try_root(raw0, n0, NULL, budget, root)) return false;
    size_t idx_room = IDX - idx_entries_off();
    const struct raw *items = raw0;
    size_t n = n0;
    int64_t *child = NULL;
    struct raw *seps_prev = NULL;
    for (;;) {
        size_t *starts = NULL, *ends = NULL, nn = 0;
        struct raw *seps = NULL;
        size_t ns = 0;
        size_t cap = opt.node_entries ? (size_t)opt.node_entries : (size_t)1 << 30;
        for (size_t i = 0; i < n;) {
            size_t start = i, size = 16 + (child ? 8 : 0);
            while (i < n && i - start < cap) {
                size_t es = a8(16 + items[i].klen) + (child ? 8 : 0);
                if (size + es > idx_room) break;
                size += es;
                i++;
            }
            if (i == start) quit("mkntfs: an index entry doesn't fit a block");
            if (n - i == 1 && i - start > 1) i--;
            starts = xrealloc(starts, (nn + 1) * sizeof *starts);
            ends = xrealloc(ends, (nn + 1) * sizeof *ends);
            starts[nn] = start, ends[nn++] = i;
            if (i < n) {
                seps = xrealloc(seps, (ns + 1) * sizeof *seps);
                seps[ns++] = items[i];
                i++;
            }
        }
        int64_t *vcns = xmalloc((nn + 1) * sizeof *vcns);
        for (size_t k = 0; k < nn; k++) {
            int64_t vcn = blocks->n * IDX / vcn_unit;
            struct buf ents = {0};
            for (size_t j = starts[k]; j < ends[k]; j++)
                index_entry(&ents, items[j].ref, items[j].key, items[j].klen, child ? child[j] : -1);
            end_entry(&ents, child ? child[ends[k]] : -1);
            uint8_t *blk = xcalloc(IDX, 1);
            memcpy(blk, "INDX", 4);
            put16(blk + 4, 0x28);
            put16(blk + 6, USA_IDX);
            put64(blk + 8, 0);
            put64(blk + 16, vcn);
            size_t eo = idx_entries_off();
            put32(blk + 24, eo - 24);
            put32(blk + 28, eo - 24 + ents.len);
            put32(blk + 32, IDX - 24);
            blk[36] = child ? 1 : 0;
            memcpy(blk + eo, ents.data, ents.len);
            buf_free(&ents);
            blocks->v = xrealloc(blocks->v, (blocks->n + 1) * sizeof *blocks->v);
            blocks->v[blocks->n++] = blk;
            vcns[k] = vcn;
        }
        free(starts), free(ends);
        /* the separators and the new nodes, one level up */
        if ((!opt.node_entries || ns <= (size_t)opt.node_entries) && try_root(seps, ns, vcns, large_budget, root))
            return true;
        free(seps_prev);
        free(child);
        items = seps, n = ns, child = vcns, seps_prev = seps;
        if (!n) {
            root->data = NULL;
            root->len = root->cap = 0;
            end_entry(root, vcns[0]);
            return true;
        }
    }
}

/* ---- main ---- */

static struct attr *nonres(uint32_t type, const char *name, const struct runs *runs, int64_t size)
{
    struct attr *a = attr_new(type, name);
    a->resident = false;
    a->runs = *runs;
    uint64_t nclu = runs_total(runs);
    a->last_vcn = nclu - 1;
    a->alloc = nclu * v.cs;
    a->size = size;
    a->init = size;
    return a;
}

static uint8_t **records;
static uint64_t nrecords_cap;
static size_t nrecords;
static uint64_t ext_next, ext_end;

static void put_record(uint64_t r, uint8_t *rec)
{
    if (r >= nrecords_cap) quit("mkntfs: record %llu past the records kept", (unsigned long long)r);
    if (!records[r]) nrecords++;
    else free(records[r]);
    records[r] = rec;
}

static long record_budget(const struct attrs *before)
{
    long used = a8(0x30 + 2 * (REC / SECTOR + 1)) + 8;
    for (size_t i = 0; i < before->n; i++) used += attr_len(before->v[i]);
    return (long)REC - used;
}

/* Write node n's records, moving attributes to extension records under an
   attribute list when they don't fit. */
static void emit(struct node *n, struct attrs *attrs, uint16_t flags, uint16_t links)
{
    uint8_t *base = make_record(n->recno, n->seq, attrs, flags, 0, links);
    bool force = n->kind == K_FILE && match(&opt.attrlist, n->rel);
    if (base && !force) {
        put_record(n->recno, base);
        return;
    }
    free(base);
    /* split: SI and FN stay; $DATA pieces go to extension records */
    struct attrs keep = {0}, pieces = {0};
    for (size_t i = 0; i < attrs->n; i++) {
        struct attr *a = attrs->v[i];
        if (a->type == SI || a->type == FN || a->type == IROOT) {
            attrs_add(&keep, a);
            continue;
        }
        if (a->resident || a->type != DATA) {
            attrs_add(&pieces, a);
            continue;
        }
        /* split the runs so each piece fits a record */
        size_t per = force ? 12 : 60;
        int64_t vcn = 0;
        for (size_t k = 0; k < a->runs.n; k += per) {
            struct runs part = {0};
            for (size_t j = k; j < k + per && j < a->runs.n; j++) runs_add(&part, a->runs.v[j].lcn, a->runs.v[j].n);
            int64_t nvcn = runs_total(&part);
            struct attr *p = attr_new(DATA, a->name);
            p->resident = false;
            p->runs = part;
            p->start_vcn = vcn;
            p->last_vcn = vcn + nvcn - 1;
            p->flags = a->flags;
            p->cu = a->cu;
            if (vcn == 0) {
                p->alloc = a->alloc, p->size = a->size, p->init = a->init;
                p->has_comp = a->has_comp, p->comp_size = a->comp_size;
            } else {
                p->has_comp = a->has_comp, p->comp_size = 0;
            }
            attrs_add(&pieces, p);
            vcn += nvcn;
        }
    }
    uint64_t *ext_rec = xmalloc((pieces.n + 1) * sizeof *ext_rec);
    for (size_t i = 0; i < pieces.n; i++) {
        if (ext_next >= ext_end) quit("mkntfs: out of extension records");
        ext_rec[i] = ext_next++;
    }
    struct attr *al = resident(ALIST, NULL, "", 0, false);
    struct attrs base_attrs = {0};
    attrs_add(&base_attrs, keep.v[0]);
    attrs_add(&base_attrs, al);
    for (size_t i = 1; i < keep.n; i++) attrs_add(&base_attrs, keep.v[i]);
    /* the attribute list sits second: its entries, sorted */
    struct alent {
        uint32_t type;
        const char *name;
        int64_t vcn;
        uint64_t ref;
        uint16_t id;
        size_t order;
    } *ents = NULL;
    size_t ne = 0;
    for (size_t i = 0; i < base_attrs.n; i++) {
        if (base_attrs.v[i] == al) continue;
        ents = xrealloc(ents, (ne + 1) * sizeof *ents);
        ents[ne] = (struct alent){base_attrs.v[i]->type, base_attrs.v[i]->name, 0, ref_of(n), i, ne};
        ne++;
    }
    for (size_t i = 0; i < pieces.n; i++) {
        struct attr *a = pieces.v[i];
        ents = xrealloc(ents, (ne + 1) * sizeof *ents);
        ents[ne] = (struct alent){a->type, a->name, a->resident ? 0 : a->start_vcn, ext_rec[i] | (uint64_t)1 << 48, 0, ne};
        ne++;
    }
    /* a stable sort by type, name and first VCN */
    for (size_t i = 1; i < ne; i++)
        for (size_t j = i; j > 0; j--) {
            struct alent *x = &ents[j - 1], *y = &ents[j];
            int c = x->type != y->type ? (x->type < y->type ? -1 : 1) : strcmp(x->name, y->name);
            if (!c) c = x->vcn < y->vcn ? -1 : x->vcn > y->vcn;
            if (c <= 0) break;
            struct alent t = *x;
            *x = *y;
            *y = t;
        }
    struct buf lb = {0};
    for (size_t i = 0; i < ne; i++) {
        size_t nl = strlen(ents[i].name), ln = a8(26 + 2 * nl), start = lb.len;
        buf_zero(&lb, ln);
        uint8_t *e = lb.data + start;
        put32(e, ents[i].type);
        put16(e + 4, ln);
        e[6] = nl;
        e[7] = 26;
        put64(e + 8, ents[i].vcn);
        put64(e + 16, ents[i].ref);
        put16(e + 24, ents[i].id);
        for (size_t k = 0; k < nl; k++) put16(e + 26 + 2 * k, (uint8_t)ents[i].name[k]);
    }
    free(al->value);
    al->value = lb.data ? lb.data : xcalloc(1, 1);
    al->vlen = lb.len;
    base = make_record(n->recno, n->seq, &base_attrs, flags, 0, links);
    if (!base) quit("mkntfs: %s: its names and attribute list don't fit a record", n->rel);
    put_record(n->recno, base);
    for (size_t i = 0; i < pieces.n; i++) {
        struct attrs one = {0};
        attrs_add(&one, pieces.v[i]);
        uint8_t *rec = make_record(ext_rec[i], 1, &one, 1, ref_of(n), 0);
        if (!rec) quit("mkntfs: %s: an extension record overflows", n->rel);
        put_record(ext_rec[i], rec);
        free(one.v);
    }
    free(ents), free(ext_rec), free(keep.v), free(pieces.v), free(base_attrs.v);
}

static void reparse_value(const struct node *n, struct buf *out)
{
    struct buf body = {0};
    if (n->ltag == TAG_LX) {
        uint8_t h[4];
        put32(h, 2);
        buf_add(&body, h, 4);
        buf_adds(&body, n->lsubst);
    } else {
        uint16_t s[4096], p[4096];
        size_t sl = utf8_to_utf16(n->lsubst, s, 4096) * 2, pl = utf8_to_utf16(n->lprint, p, 4096) * 2;
        uint8_t h[12] = {0};
        if (n->ltag == TAG_SYMLINK) {
            put16(h, 0), put16(h + 2, sl), put16(h + 4, sl), put16(h + 6, pl), put32(h + 8, n->lflags);
            buf_add(&body, h, 12);
            for (size_t i = 0; i < sl / 2; i++) buf_addc(&body, s[i] & 0xFF), buf_addc(&body, s[i] >> 8);
            for (size_t i = 0; i < pl / 2; i++) buf_addc(&body, p[i] & 0xFF), buf_addc(&body, p[i] >> 8);
        } else {
            put16(h, 0), put16(h + 2, sl), put16(h + 4, sl + 2), put16(h + 6, pl);
            buf_add(&body, h, 8);
            for (size_t i = 0; i < sl / 2; i++) buf_addc(&body, s[i] & 0xFF), buf_addc(&body, s[i] >> 8);
            buf_zero(&body, 2);
            for (size_t i = 0; i < pl / 2; i++) buf_addc(&body, p[i] & 0xFF), buf_addc(&body, p[i] >> 8);
            buf_zero(&body, 2);
        }
    }
    uint8_t h[8];
    put32(h, n->ltag);
    put16(h + 4, body.len);
    put16(h + 6, 0);
    buf_add(out, h, 8);
    buf_add(out, body.data, body.len);
    buf_free(&body);
}

static void fn_attrs(struct node *n, struct attrs *out)
{
    for (size_t i = 0; i < n->nnames; i++) {
        struct node *parent = n->names[i].parent;
        const char *name = n->names[i].name;
        int64_t alloc = n->kind != K_FILE ? 0 : n->alloc, size = n->kind != K_FILE ? 0 : n->size;
        uint32_t fa = n->fa | n->fn_flags;
        const char *s = short_of(n, parent, name);
        int ns = opt.dos && dos_name_ok(name) ? NS_BOTH : opt.dos ? NS_WIN32 : NS_POSIX;
        struct buf b = {0};
        fn_value(&b, ref_of(parent), name, ns, n->mtime, alloc, size, fa, n->reparse_tag);
        attrs_add(out, resident_buf(FN, NULL, &b, true));
        if (s) {
            fn_value(&b, ref_of(parent), s, NS_DOS, n->mtime, alloc, size, fa, n->reparse_tag);
            attrs_add(out, resident_buf(FN, NULL, &b, true));
        }
    }
}

static uint8_t per_block_field(void) { return v.cs <= IDX ? IDX / v.cs : IDX / SECTOR; }

static void dir_attrs(struct node *n, const struct attrs *fixed, struct ients *extra, struct attrs *out)
{
    struct ients ents = {0};
    if (n->kind == K_DIR) entries_of(n, &ents);
    for (size_t i = 0; extra && i < extra->n; i++) {
        ents.v = xrealloc(ents.v, (ents.n + 1) * sizeof *ents.v);
        ents.v[ents.n] = extra->v[i];
        ents.v[ents.n].order = ents.n;
        ents.n++;
    }
    qsort(ents.v, ents.n, sizeof *ents.v, cmp_ient);
    struct raw *raw = xmalloc((ents.n + 1) * sizeof *raw);
    for (size_t i = 0; i < ents.n; i++) raw[i] = (struct raw){ents.v[i].ref, ents.v[i].key, ents.v[i].klen};
    long budget = record_budget(fixed) - (24 + 8 + 16 + 16);         /* the root's own headers */
    struct buf root = {0};
    struct blocks blocks;
    bool large = build_tree(raw, ents.n, budget, budget - 240, &root, &blocks);    /* room for $INDEX_ALLOCATION, $BITMAP */
    struct buf ir = {0};
    iroot_head(&ir, per_block_field());
    index_header(&ir, &root, large);
    buf_free(&root);
    attrs_add(out, resident_buf(IROOT, "$I30", &ir, false));
    if (blocks.n) {
        uint64_t nclu = (blocks.n * IDX + v.cs - 1) / v.cs;
        struct runs runs = alloc(nclu, n->rel && *n->rel ? match(&opt.frag, n->rel) : false);
        uint8_t *data = xcalloc(blocks.n * IDX, 1);
        for (size_t k = 0; k < blocks.n; k++) {
            ntfs_fixup_write(blocks.v[k], 1);
            memcpy(data + k * IDX, blocks.v[k], IDX);
            free(blocks.v[k]);
        }
        write_runs(&runs, data, blocks.n * IDX);
        free(data);
        struct attr *ia = attr_new(IALLOC, "$I30");
        ia->resident = false;
        ia->runs = runs;
        ia->last_vcn = nclu - 1;
        ia->alloc = nclu * v.cs;
        ia->size = ia->init = blocks.n * IDX;
        attrs_add(out, ia);
        struct buf bm = {0};
        buf_zero(&bm, a8((blocks.n + 7) / 8));
        for (size_t k = 0; k < blocks.n; k++) bm.data[k / 8] |= 1 << (k % 8);
        attrs_add(out, resident_buf(BITMAP, "$I30", &bm, false));
    }
    free(blocks.v);
    free(raw);
}

static void make_attrdef(struct buf *out)
{
    static const struct {
        const char *name;
        uint32_t type, flags;
        int64_t mn, mx;
    } rows[] = {{"$STANDARD_INFORMATION", SI, 0x40, 48, 72}, {"$ATTRIBUTE_LIST", ALIST, 0x80, 0, -1},
                {"$FILE_NAME", FN, 0x42, 68, 578}, {"$OBJECT_ID", OBJID, 0x40, 0, 256},
                {"$SECURITY_DESCRIPTOR", SECDESC, 0x80, 0, -1}, {"$VOLUME_NAME", VOLNAME, 0x40, 2, 256},
                {"$VOLUME_INFORMATION", VOLINFO, 0x40, 12, 12}, {"$DATA", DATA, 0x00, 0, -1},
                {"$INDEX_ROOT", IROOT, 0x40, 0, -1}, {"$INDEX_ALLOCATION", IALLOC, 0x80, 0, -1},
                {"$BITMAP", BITMAP, 0x80, 0, -1}, {"$REPARSE_POINT", REPARSE, 0x80, 0, 16384},
                {"$EA_INFORMATION", 0xD0, 0x40, 8, 8}, {"$EA", 0xE0, 0x00, 0, 65536},
                {"$LOGGED_UTILITY_STREAM", 0x100, 0x80, 0, 65536}};
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        uint8_t e[160] = {0};
        for (size_t k = 0; rows[i].name[k]; k++) put16(e + 2 * k, (uint8_t)rows[i].name[k]);
        put32(e + 128, rows[i].type);
        put32(e + 132, 0);
        put32(e + 136, rows[i].type != FN ? 0 : 1);
        put32(e + 140, rows[i].flags);
        put64(e + 144, rows[i].mn);
        put64(e + 152, rows[i].mx);
        buf_add(out, e, 160);
    }
}

static bool all_zero(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (p[i]) return false;
    return true;
}

static void usage(void)
{
    quit("usage: mkntfs IMAGE SIZE_MB --from DIR [--label LABEL] [--cluster BYTES] [--dos] [--frag GLOB] [--frag-mft]\n"
         "       [--sparse GLOB] [--compress GLOB] [--encrypt GLOB] [--attrlist GLOB] [--junction NAME=C:\\PATH]\n"
         "       [--lxlink NAME=TARGET] [--node-entries N] [--dirty] [--seed N]");
}

int main(int argc, char **argv)
{
    tool_name = "mkntfs";
    opt.label = "Ditto NTFS";
    opt.cs = 4096;
    opt.seed = 1;
    opt.size_mb = -1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool more = i + 1 < argc;
        if (!strcmp(a, "--from") && more) opt.src = argv[++i];
        else if (!strcmp(a, "--label") && more) opt.label = argv[++i];
        else if (!strcmp(a, "--cluster") && more) opt.cs = atoi(argv[++i]);
        else if (!strcmp(a, "--dos")) opt.dos = true;
        else if (!strcmp(a, "--frag") && more) glob_add(&opt.frag, argv[++i]);
        else if (!strcmp(a, "--frag-mft")) opt.frag_mft = true;
        else if (!strcmp(a, "--sparse") && more) glob_add(&opt.sparse, argv[++i]);
        else if (!strcmp(a, "--compress") && more) glob_add(&opt.compress, argv[++i]);
        else if (!strcmp(a, "--encrypt") && more) glob_add(&opt.encrypt, argv[++i]);
        else if (!strcmp(a, "--attrlist") && more) glob_add(&opt.attrlist, argv[++i]);
        else if (!strcmp(a, "--junction") && more) glob_add(&opt.junction, argv[++i]);
        else if (!strcmp(a, "--lxlink") && more) glob_add(&opt.lxlink, argv[++i]);
        else if (!strcmp(a, "--node-entries") && more) opt.node_entries = atoi(argv[++i]);
        else if (!strcmp(a, "--dirty")) opt.dirty = true;
        else if (!strcmp(a, "--seed") && more) opt.seed = atol(argv[++i]);
        else if (a[0] == '-' && a[1]) usage();
        else if (!opt.image) opt.image = a;
        else if (opt.size_mb < 0) opt.size_mb = atol(a);
        else usage();
    }
    if (!opt.image || opt.size_mb < 0 || !opt.src) usage();
    uint32_t cs = opt.cs;
    if ((cs & (cs - 1)) || cs < SECTOR || cs > 65536) quit("mkntfs: cluster size must be a power of two from 512 to 65536");
    if (opt.compress.n && cs > 4096) quit("mkntfs: NTFS compresses only with clusters up to 4 KiB");
    unicode_upcase(UPCASE);
    v.size = (uint64_t)opt.size_mb * 1024 * 1024;
    v.cs = cs;
    v.img = xcalloc(v.size, 1);
    v.total_sectors = v.size / SECTOR - 1;              /* the last one holds the backup boot sector */
    v.clusters = v.total_sectors * SECTOR / cs;
    v.used = xcalloc(v.clusters, 1);
    mt_seed(&v.rnd, (uint32_t)(opt.seed < 0 ? -opt.seed : opt.seed));
    vcn_unit = cs <= IDX ? cs : SECTOR;

    /* ---- the host tree ---- */
    struct node *root = node_new(opt.src, ".", NULL, K_DIR);
    root->names[0].parent = root;
    root->seq = 5;
    root->rel = "";
    add_node(root);
    scan(root, "");
    for (int pass = 0; pass < 2; pass++) {
        const struct globs *g = pass ? &opt.lxlink : &opt.junction;
        for (int i = 0; i < g->n; i++) {
            char *eq = strchr(g->v[i], '=');
            char *rel = eq ? xstrndup(g->v[i], eq - g->v[i]) : xstrdup(g->v[i]);
            struct node *d = parent_for(root, rel);
            struct node *j = node_new(NULL, base_name(rel), d, pass ? K_LXLINK : K_JUNCTION);
            j->rel = rel;
            j->target = xstrdup(eq ? eq + 1 : "");
            add_child(d, base_name(rel), j);
            add_node(j);
        }
    }

    /* ---- record numbers ---- */
    uint64_t recno = 24;
    for (size_t i = 0; i < nnodes; i++) nodes[i]->recno = nodes[i] == root ? 5 : recno++;
    ext_next = recno;
    ext_end = recno + 4096;
    uint64_t n_user_records = recno;
    uint64_t mft_records = ((n_user_records + 4096 / 8) + 63) / 64 * 64;
    if (mft_records < 64) mft_records = 64;
    /* Reserve extension records generously: they're cheap, and the count
       isn't known until the runs are. */
    if (mft_records < n_user_records + 256) mft_records = n_user_records + 256;
    nrecords_cap = (ext_end > mft_records ? ext_end : mft_records) + 16;
    records = xcalloc(nrecords_cap, sizeof *records);

    /* ---- system areas ---- */
    uint64_t boot_clusters = 8192 / cs ? 8192 / cs : 1;
    free(alloc_at(boot_clusters, 0, false).v);
    uint64_t mft_bytes = mft_records * REC, mft_clusters = (mft_bytes + cs - 1) / cs;
    uint64_t mft_lcn0 = v.clusters * cs > 64ull * 1024 * 1024 ? 4ull * 1024 * 1024 / cs : 16;
    if (mft_lcn0 < boot_clusters) mft_lcn0 = boot_clusters;
    struct runs mft_runs = {0};
    if (opt.frag_mft) {
        uint64_t third = mft_clusters / 3 ? mft_clusters / 3 : 1;
        struct runs a = alloc_at(third, mft_lcn0, false), b = alloc_at(third, mft_lcn0 + third + 7, false),
                    c = alloc_at(mft_clusters - 2 * third, mft_lcn0 + 2 * third + 19, false);
        runs_cat(&mft_runs, &a), runs_cat(&mft_runs, &b), runs_cat(&mft_runs, &c);
        v.cursor = mft_lcn0 + mft_clusters + 40;
    } else {
        mft_runs = alloc_at(mft_clusters, mft_lcn0, false);
        v.cursor = mft_lcn0 + mft_clusters;
    }
    uint64_t mirr_clusters = (4 * REC + cs - 1) / cs ? (4 * REC + cs - 1) / cs : 1;
    uint64_t mirr_lcn = v.clusters / 2;
    struct runs mirr_runs = alloc_at(mirr_clusters, mirr_lcn, false);
    uint64_t lf = v.clusters * cs / 64;
    if (lf < cs) lf = cs;
    if (lf > 256 * 1024) lf = 256 * 1024;
    uint64_t logfile_size = lf / cs * cs;
    struct runs log_runs = alloc(logfile_size / cs, false);
    uint64_t bitmap_size = a8((v.clusters + 7) / 8);
    struct runs bitmap_runs = alloc((bitmap_size + cs - 1) / cs, false);
    uint8_t upcase_data[131072];
    for (int i = 0; i < 65536; i++) put16(upcase_data + 2 * i, UPCASE[i]);
    struct runs upcase_runs = alloc((sizeof upcase_data + cs - 1) / cs, false);
    uint64_t mftbmp_size = a8((mft_records + 7) / 8);
    struct runs mftbmp_runs = alloc((mftbmp_size + cs - 1) / cs, false);
    struct buf attrdef = {0};
    make_attrdef(&attrdef);
    struct runs attrdef_runs = alloc((attrdef.len + cs - 1) / cs, false);

    /* ---- file data ---- */
    const size_t resident_max = 600;
    for (size_t ni = 0; ni < nnodes; ni++) {
        struct node *n = nodes[ni];
        if (n->kind == K_DIR) {
            n->fn_flags = FA_DIR;
            n->fa = 0x10;
            continue;
        }
        if (n->kind == K_LINK) {
            char target[4096];
            ssize_t tl = readlink(n->host, target, sizeof target - 1);
            if (tl < 0) die_errno("%s", n->host);
            target[tl] = 0;
            struct buf t = {0};
            buf_reserve(&t, 0);
            if (target[0] == '/') buf_adds(&t, "C:");
            for (char *p = target; *p; p++) buf_addc(&t, *p == '/' ? '\\' : *p);
            if (target[0] == '/') {
                n->lsubst = xasprintf("\\??\\%s", (char *)t.data);
                n->lprint = xstrdup((char *)t.data);
                n->lflags = 0;
            } else {
                n->lsubst = xstrdup((char *)t.data);
                n->lprint = xstrdup((char *)t.data);
                n->lflags = 1;
            }
            buf_free(&t);
            n->ltag = TAG_SYMLINK;
            n->fa = FA_ARCHIVE | FA_REPARSE;
            n->reparse_tag = TAG_SYMLINK;
            continue;
        }
        if (n->kind == K_LXLINK) {
            n->ltag = TAG_LX;
            n->lsubst = n->target;
            n->fa = FA_ARCHIVE | FA_REPARSE;
            n->reparse_tag = TAG_LX;
            continue;
        }
        if (n->kind == K_JUNCTION) {
            n->ltag = TAG_MOUNT;
            n->lsubst = xasprintf("\\??\\%s", n->target);
            n->lprint = n->target;
            n->fa = FA_HIDDEN | FA_SYSTEM | FA_REPARSE | 0x10;
            n->fn_flags = FA_DIR;
            n->reparse_tag = TAG_MOUNT;
            continue;
        }
        size_t len;
        uint8_t *data = read_file(n->host, &len);
        n->data = data;
        n->size = len;
        bool frag = match(&opt.frag, n->rel) || match(&opt.attrlist, n->rel);
        if (match(&opt.encrypt, n->rel)) {
            n->fa |= FA_ENCRYPTED;
            n->data_flags = AF_ENCRYPTED;
        } else {
            n->data_flags = 0;
        }
        if (match(&opt.compress, n->rel) && len > resident_max) {
            uint64_t unit = 16 * cs, uclu = unit / cs, comp_total = 0;
            struct runs runs = {0};
            for (uint64_t off = 0; off < len; off += unit) {
                size_t ul = len - off < unit ? len - off : unit;
                const uint8_t *u = data + off;
                if (all_zero(u, ul)) {
                    runs_add(&runs, -1, uclu);
                    continue;
                }
                struct buf comp = {0};
                lznt1_compress(u, ul, &comp);
                uint8_t *check = lznt1_decompress(comp.data, comp.len, ul);
                if (memcmp(check, u, ul)) die("LZNT1 round trip");
                free(check);
                uint64_t need = (comp.len + cs - 1) / cs;
                if (need < uclu) {
                    struct runs r = alloc(need, frag);
                    buf_zero(&comp, need * cs - comp.len);
                    write_runs(&r, comp.data, comp.len);
                    runs_cat(&runs, &r);
                    runs_add(&runs, -1, uclu - need);
                    comp_total += need;
                    free(r.v);
                } else {
                    struct runs r = alloc(uclu, frag);
                    uint8_t *pad = xcalloc(uclu * cs, 1);
                    memcpy(pad, u, ul);
                    write_runs(&r, pad, uclu * cs);
                    free(pad);
                    runs_cat(&runs, &r);
                    comp_total += uclu;
                    free(r.v);
                }
                buf_free(&comp);
            }
            n->runs = merge_runs(&runs);
            free(runs.v);
            n->alloc = (len + unit - 1) / unit * unit;
            n->has_comp = true;
            n->comp_size = comp_total * cs;
            n->data_flags |= AF_COMPRESSED;
            n->cu = 4;
            n->fa |= FA_COMPRESSED;
            n->resident = false;
        } else if (match(&opt.sparse, n->rel) && len > resident_max) {
            uint64_t nclu = (len + cs - 1) / cs, used = 0;
            struct runs runs = {0};
            for (uint64_t c = 0; c < nclu; c++) {
                size_t cl = len - c * cs < cs ? len - c * cs : cs;
                if (all_zero(data + c * cs, cl)) {
                    runs_add(&runs, -1, 1);
                } else {
                    struct runs r = alloc(1, frag);
                    write_runs(&r, data + c * cs, cl);
                    runs_cat(&runs, &r);
                    free(r.v);
                    used++;
                }
            }
            n->runs = merge_runs(&runs);
            free(runs.v);
            n->alloc = nclu * cs;
            n->has_comp = true;
            n->comp_size = used * cs;
            n->data_flags |= AF_SPARSE;
            n->cu = 0;
            n->fa |= FA_SPARSE;
            n->resident = false;
        } else if (len <= resident_max) {
            n->resident = true;
            n->alloc = a8(len);
        } else {
            uint64_t nclu = (len + cs - 1) / cs;
            n->runs = alloc(nclu, frag);
            write_runs(&n->runs, data, len);
            n->alloc = nclu * cs;
            n->has_comp = false;
            n->cu = 0;
            n->resident = false;
        }
    }

    /* the root directory lists itself and the system files */
    static const struct {
        int r;
        const char *name;
    } sysfiles[] = {{0, "$MFT"}, {1, "$MFTMirr"}, {2, "$LogFile"}, {3, "$Volume"}, {4, "$AttrDef"}, {5, "."},
                    {6, "$Bitmap"}, {7, "$Boot"}, {8, "$BadClus"}, {9, "$Secure"}, {10, "$UpCase"}, {11, "$Extend"}};
#define ROUNDED(n) (((n) + cs - 1) / cs * cs)
    int64_t sys_alloc[16] = {0}, sys_size[16] = {0};
    sys_alloc[0] = mft_clusters * cs, sys_size[0] = mft_bytes;
    sys_alloc[1] = mirr_clusters * cs, sys_size[1] = 4 * REC;
    sys_alloc[2] = logfile_size, sys_size[2] = logfile_size;
    sys_alloc[4] = ROUNDED(attrdef.len), sys_size[4] = attrdef.len;
    sys_alloc[6] = ROUNDED(bitmap_size), sys_size[6] = bitmap_size;
    sys_alloc[7] = boot_clusters * cs, sys_size[7] = boot_clusters * cs;
    sys_alloc[10] = ROUNDED(sizeof upcase_data), sys_size[10] = sizeof upcase_data;
    const double now_ = 1700000000;
#define SYS_FN(b, recno, name)                                                                                        \
    fn_value(b, 5 | (uint64_t)5 << 48, name, (recno) != 5 ? NS_BOTH : NS_WIN32, now_, sys_alloc[recno], sys_size[recno], \
             FA_HIDDEN | FA_SYSTEM | ((recno) == 5 || (recno) == 11 ? FA_DIR : 0), 0)

    /* ---- attributes for each node ---- */
    for (size_t ni = 0; ni < nnodes; ni++) {
        struct node *n = nodes[ni];
        struct buf b = {0};
        si_value(&b, n->mtime, n->atime, n->kind != K_DIR ? n->fa : 0x10);
        struct attrs attrs = {0};
        attrs_add(&attrs, resident_buf(SI, NULL, &b, false));
        if (n == root) {
            fn_value(&b, 5 | (uint64_t)5 << 48, ".", NS_BOTH, n->mtime, 0, 0, FA_HIDDEN | FA_SYSTEM | FA_DIR, 0);
            attrs_add(&attrs, resident_buf(FN, NULL, &b, true));
            struct ients extra = {0};
            for (size_t k = 0; k < sizeof sysfiles / sizeof sysfiles[0]; k++) {
                int r = sysfiles[k].r;
                if (r == 5) fn_value(&b, 5 | (uint64_t)5 << 48, ".", NS_BOTH, n->mtime, 0, 0, FA_HIDDEN | FA_SYSTEM | FA_DIR, 0);
                else SYS_FN(&b, r, sysfiles[k].name);
                ient_add(&extra, sysfiles[k].name, r | (uint64_t)(r ? r : 1) << 48, &b);
            }
            struct attrs more = {0};
            dir_attrs(n, &attrs, &extra, &more);
            for (size_t k = 0; k < more.n; k++) attrs_add(&attrs, more.v[k]);
            emit(n, &attrs, 3, 1);
            continue;
        }
        fn_attrs(n, &attrs);
        if (n->kind == K_DIR) {
            struct attrs more = {0};
            dir_attrs(n, &attrs, NULL, &more);
            for (size_t k = 0; k < more.n; k++) attrs_add(&attrs, more.v[k]);
            emit(n, &attrs, 3, n->nnames);
            continue;
        }
        if (n->kind == K_JUNCTION) {
            struct buf ir = {0}, ents = {0};
            iroot_head(&ir, 1);
            end_entry(&ents, -1);
            index_header(&ir, &ents, false);
            buf_free(&ents);
            attrs_add(&attrs, resident_buf(IROOT, "$I30", &ir, false));
            reparse_value(n, &b);
            attrs_add(&attrs, resident_buf(REPARSE, NULL, &b, false));
            emit(n, &attrs, 3, 1);
            continue;
        }
        if (n->kind == K_LINK || n->kind == K_LXLINK) {
            attrs_add(&attrs, resident(DATA, NULL, "", 0, false));
            reparse_value(n, &b);
            attrs_add(&attrs, resident_buf(REPARSE, NULL, &b, false));
            emit(n, &attrs, 1, n->nnames);
            continue;
        }
        uint16_t links = 0;
        for (size_t k = 0; k < attrs.n; k++) links += attrs.v[k]->type == FN;
        if (n->resident) {
            struct attr *d = resident(DATA, NULL, n->data, n->size, false);
            d->flags = n->data_flags;
            attrs_add(&attrs, d);
        } else {
            uint64_t nclu = runs_total(&n->runs);
            struct attr *d = attr_new(DATA, NULL);
            d->resident = false;
            d->runs = n->runs;
            d->last_vcn = nclu - 1;
            d->alloc = n->alloc;
            d->size = n->size;
            d->init = n->size;
            d->flags = n->data_flags;
            d->cu = n->cu;
            d->has_comp = n->has_comp;
            d->comp_size = n->comp_size;
            attrs_add(&attrs, d);
        }
        emit(n, &attrs, 1, links);
    }

    /* ---- system records ---- */
    uint8_t *mft_bitmap = xcalloc(mftbmp_size, 1);
    for (uint64_t r = 0; r < nrecords_cap; r++)
        if (records[r] || r < 16) {
            if (r / 8 >= mftbmp_size) quit("mkntfs: record %llu past the MFT's bitmap", (unsigned long long)r);
            mft_bitmap[r / 8] |= 1 << (r % 8);
        }
#define SYS_RECORD(recno, name, flags, seq, ...)                                                                       \
    do {                                                                                                               \
        struct attrs a_ = {0};                                                                                         \
        struct buf b_ = {0};                                                                                           \
        si_value(&b_, now_, now_, FA_HIDDEN | FA_SYSTEM);                                                              \
        attrs_add(&a_, resident_buf(SI, NULL, &b_, false));                                                            \
        SYS_FN(&b_, recno, name);                                                                                      \
        attrs_add(&a_, resident_buf(FN, NULL, &b_, true));                                                             \
        struct attr *more_[] = {__VA_ARGS__};                                                                          \
        for (size_t k_ = 0; k_ < sizeof more_ / sizeof more_[0]; k_++) attrs_add(&a_, more_[k_]);                      \
        uint8_t *rec_ = make_record(recno, seq, &a_, flags, 0, 1);                                                     \
        if (!rec_) quit("mkntfs: system file %s overflows its record", name);                                         \
        put_record(recno, rec_);                                                                                       \
    } while (0)
    SYS_RECORD(0, "$MFT", 1, 1, nonres(DATA, NULL, &mft_runs, mft_bytes), nonres(BITMAP, NULL, &mftbmp_runs, mftbmp_size));
    SYS_RECORD(1, "$MFTMirr", 1, 1, nonres(DATA, NULL, &mirr_runs, 4 * REC));
    SYS_RECORD(2, "$LogFile", 1, 2, nonres(DATA, NULL, &log_runs, logfile_size));
    uint16_t lab[512];
    size_t ll = utf8_to_utf16(opt.label, lab, 512);
    uint8_t labb[1024], volinfo[16] = {0};
    for (size_t i = 0; i < ll; i++) put16(labb + 2 * i, lab[i]);
    volinfo[8] = 3, volinfo[9] = 1;
    put16(volinfo + 10, opt.dirty ? 1 : 0);
    SYS_RECORD(3, "$Volume", 1, 3, resident(VOLNAME, NULL, labb, 2 * ll, false), resident(VOLINFO, NULL, volinfo, 16, false),
               resident(DATA, NULL, "", 0, false));
    SYS_RECORD(4, "$AttrDef", 1, 4, nonres(DATA, NULL, &attrdef_runs, attrdef.len));
    SYS_RECORD(6, "$Bitmap", 1, 6, nonres(DATA, NULL, &bitmap_runs, bitmap_size));
    struct runs boot_runs = {0};
    runs_add(&boot_runs, 0, boot_clusters);
    SYS_RECORD(7, "$Boot", 1, 7, nonres(DATA, NULL, &boot_runs, boot_clusters * cs));
    struct runs bad_runs = {0};
    runs_add(&bad_runs, -1, v.clusters);
    struct attr *bad = nonres(DATA, "$Bad", &bad_runs, v.clusters * cs);
    SYS_RECORD(8, "$BadClus", 1, 8, resident(DATA, NULL, "", 0, false), bad);
    SYS_RECORD(9, "$Secure", 1, 9, resident(DATA, "$SDS", "", 0, false));
    SYS_RECORD(10, "$UpCase", 1, 10, nonres(DATA, NULL, &upcase_runs, sizeof upcase_data));
    {
        struct buf ir = {0}, ents = {0};
        iroot_head(&ir, per_block_field());
        end_entry(&ents, -1);
        index_header(&ir, &ents, false);
        buf_free(&ents);
        SYS_RECORD(11, "$Extend", 3, 11, resident_buf(IROOT, "$I30", &ir, false));
    }
    for (int r = 12; r < 16; r++) {
        struct buf b = {0};
        si_value(&b, now_, now_, FA_HIDDEN | FA_SYSTEM);
        struct attrs a = {0};
        attrs_add(&a, resident_buf(SI, NULL, &b, false));
        put_record(r, make_record(r, r, &a, 1, 0, 0));
    }

    /* ---- the MFT, its mirror, the bitmaps ---- */
    uint8_t *mft = xcalloc(mft_bytes, 1);
    for (uint64_t r = 0; r < mft_records; r++) {
        if (r < nrecords_cap && records[r]) {
            memcpy(mft + r * REC, records[r], REC);
        } else {
            /* a free record: a valid header, not in use */
            struct attrs none = {0};
            uint8_t *rec = make_record(r, 0, &none, 0, 0, 0);
            memcpy(mft + r * REC, rec, REC);
            free(rec);
        }
    }
    write_runs(&mft_runs, mft, mft_bytes);
    write_runs(&mirr_runs, mft, 4 * REC);
    write_runs(&mftbmp_runs, mft_bitmap, mftbmp_size);
    write_runs(&upcase_runs, upcase_data, sizeof upcase_data);
    write_runs(&attrdef_runs, attrdef.data, attrdef.len);
    uint8_t *bm = xcalloc(bitmap_size, 1);
    uint64_t used = 0;
    for (uint64_t c = 0; c < v.clusters; c++)
        if (v.used[c]) bm[c / 8] |= 1 << (c % 8), used++;
    write_runs(&bitmap_runs, bm, bitmap_size);

    /* ---- boot sectors ---- */
    uint8_t boot[SECTOR] = {0};
    memcpy(boot, "\xEB\x52\x90" "NTFS    ", 11);
    int rec_field = REC >= cs ? REC / cs : (256 - __builtin_ctz(REC)) & 0xFF;
    int idx_field = IDX >= cs ? IDX / cs : (256 - __builtin_ctz(IDX)) & 0xFF;
    put16(boot + 11, SECTOR);
    boot[13] = cs / SECTOR;
    put16(boot + 14, 0);
    boot[21] = 0xF8;
    put16(boot + 24, 63);
    put16(boot + 26, 255);
    put32(boot + 28, 0);
    put32(boot + 36, 0x00800080);
    put64(boot + 40, v.total_sectors);
    put64(boot + 48, mft_runs.v[0].lcn);
    put64(boot + 56, mirr_lcn);
    boot[64] = rec_field;
    boot[68] = idx_field;
    put64(boot + 72, mt_bits(&v.rnd, 64));
    put32(boot + 80, 0);
    boot[510] = 0x55, boot[511] = 0xAA;
    memcpy(v.img, boot, SECTOR);
    memcpy(v.img + v.total_sectors * SECTOR, boot, SECTOR);
    write_file(opt.image, v.img, v.size);
    printf("mkntfs: %s: %llu clusters of %u bytes, %llu free, %zu files and directories, %zu MFT records\n", opt.image,
           (unsigned long long)v.clusters, cs, (unsigned long long)(v.clusters - used), nnodes, nrecords);
    return 0;
}

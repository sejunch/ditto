/*
 * ntfs.c: NTFS for the tools that make and read test volumes (see ntfs.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "ntfs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- fixups ---- */

void ntfs_fixup_write(uint8_t *block, uint16_t usn)
{
    uint16_t off = get16(block + 4), cnt = get16(block + 6);
    put16(block + off, usn);
    for (int i = 1; i < cnt; i++) {
        size_t end = (size_t)i * NTFS_SECTOR - 2;
        memcpy(block + off + 2 * i, block + end, 2);
        put16(block + end, usn);
    }
}

/* ---- LZNT1 ---- */

/* The token stream of at most 4096 bytes, or false when it would not be
   smaller.  Matches are looked for among the 48 latest places that start
   with the same three bytes, the nearest first. */
static bool lznt1_chunk(const uint8_t *data, size_t n, struct buf *out)
{
    enum { BUCKETS = 4096 };
    int head[BUCKETS], prev[4096];
    for (int i = 0; i < BUCKETS; i++) head[i] = -1;
    size_t start = out->len;
    size_t p = 0;
    while (p < n) {
        size_t flag_pos = out->len;
        buf_addc(out, 0);
        uint8_t flags = 0;
        for (int bit = 0; bit < 8 && p < n; bit++) {
            int lg = 0;
            for (long i = (long)p - 1; i >= 0x10; i >>= 1) lg++;
            size_t maxback = p < (1u << (4 + lg)) ? p : 1u << (4 + lg);
            size_t maxlen = (0xFFFu >> lg) + 3;
            if (n - p < maxlen) maxlen = n - p;
            size_t best_len = 0, best_back = 0;
            if (maxlen >= 3) {
                uint32_t key = data[p] | data[p + 1] << 8 | data[p + 2] << 16;
                int seen = 0;
                for (int q = head[(key * 2654435761u) >> 20 & (BUCKETS - 1)]; q >= 0 && seen < 48; q = prev[q]) {
                    if ((uint32_t)(data[q] | data[q + 1] << 8 | data[q + 2] << 16) != key) continue;
                    seen++;
                    size_t back = p - q;
                    if (back > maxback) break;
                    size_t ln = 3;
                    while (ln < maxlen && data[q + ln] == data[p + ln]) ln++;
                    if (ln > best_len) {
                        best_len = ln, best_back = back;
                        if (ln == maxlen) break;
                    }
                }
            }
            size_t step;
            if (best_len >= 3) {
                uint16_t pt = (uint16_t)((best_back - 1) << (12 - lg) | (best_len - 3));
                buf_addc(out, pt & 0xFF);
                buf_addc(out, pt >> 8);
                flags |= 1 << bit;
                step = best_len;
            } else {
                buf_addc(out, data[p]);
                step = 1;
            }
            for (size_t k = p; k < p + step && k + 2 < n; k++) {
                uint32_t key = data[k] | data[k + 1] << 8 | data[k + 2] << 16;
                uint32_t h = (key * 2654435761u) >> 20 & (BUCKETS - 1);
                prev[k] = head[h];
                head[h] = k;
            }
            p += step;
        }
        out->data[flag_pos] = flags;
        if (out->len - start >= 4096) return false;
    }
    return true;
}

void lznt1_compress(const uint8_t *unit, size_t n, struct buf *out)
{
    for (size_t off = 0; off < n; off += 4096) {
        size_t len = n - off < 4096 ? n - off : 4096;
        struct buf toks = {0};
        if (lznt1_chunk(unit + off, len, &toks)) {
            uint16_t h = 0xB000 | (toks.len + 2 - 3);
            buf_addc(out, h & 0xFF), buf_addc(out, h >> 8);
            buf_add(out, toks.data, toks.len);
        } else {
            uint16_t h = 0x3000 | (4096 + 2 - 3);
            buf_addc(out, h & 0xFF), buf_addc(out, h >> 8);
            buf_add(out, unit + off, len);
            buf_zero(out, 4096 - len);
        }
        buf_free(&toks);
    }
}

uint8_t *lznt1_decompress(const uint8_t *comp, size_t n, size_t size)
{
    struct buf out = {0};
    buf_reserve(&out, 0);
    size_t p = 0;
    while (p + 2 <= n && out.len < size) {
        uint16_t h = get16(comp + p);
        if (!h) break;
        size_t end = p + (h & 0xFFF) + 3;
        if (end > n) end = n;
        p += 2;
        size_t start = out.len;
        if (!(h & 0x8000)) {
            buf_add(&out, comp + p, end - p);
            p = end;
            continue;
        }
        while (p < end) {
            uint8_t flags = comp[p++];
            for (int bit = 0; bit < 8 && p < end; bit++) {
                if (!(flags >> bit & 1)) {
                    buf_addc(&out, comp[p++]);
                    continue;
                }
                if (p + 2 > n) {
                    p = end;
                    break;
                }
                uint16_t pt = get16(comp + p);
                p += 2;
                size_t pos = out.len - start;
                int lg = 0;
                for (long i = (long)pos - 1; i >= 0x10; i >>= 1) lg++;
                size_t back = (pt >> (12 - lg)) + 1, ln = (pt & (0xFFFu >> lg)) + 3;
                for (size_t k = 0; k < ln; k++) buf_addc(&out, back <= out.len ? out.data[out.len - back] : 0);
            }
        }
        if (out.len - start < 4096) buf_zero(&out, 4096 - (out.len - start));
    }
    uint8_t *r = xcalloc(size + 1, 1);
    memcpy(r, out.data, out.len < size ? out.len : size);
    buf_free(&out);
    return r;
}

/* ---- the Mersenne Twister (MT19937, seeded by init_by_array) ---- */

static void mt_init(struct mt *m, uint32_t s)
{
    m->s[0] = s;
    for (int i = 1; i < 624; i++) m->s[i] = 1812433253u * (m->s[i - 1] ^ (m->s[i - 1] >> 30)) + i;
    m->i = 624;
}

void mt_seed(struct mt *m, uint32_t seed)
{
    /* init_by_array with the key [seed], as random.seed(int) does */
    uint32_t key[1] = {seed};
    mt_init(m, 19650218u);
    int i = 1, j = 0;
    for (int k = 624; k; k--) {
        m->s[i] = (m->s[i] ^ ((m->s[i - 1] ^ (m->s[i - 1] >> 30)) * 1664525u)) + key[j] + j;
        i++, j++;
        if (i >= 624) m->s[0] = m->s[623], i = 1;
        if (j >= 1) j = 0;
    }
    for (int k = 623; k; k--) {
        m->s[i] = (m->s[i] ^ ((m->s[i - 1] ^ (m->s[i - 1] >> 30)) * 1566083941u)) - i;
        i++;
        if (i >= 624) m->s[0] = m->s[623], i = 1;
    }
    m->s[0] = 0x80000000u;
    m->i = 624;
}

uint32_t mt_next(struct mt *m)
{
    if (m->i >= 624) {
        for (int k = 0; k < 624; k++) {
            uint32_t y = (m->s[k] & 0x80000000u) | (m->s[(k + 1) % 624] & 0x7fffffffu);
            m->s[k] = m->s[(k + 397) % 624] ^ (y >> 1) ^ (y & 1 ? 0x9908b0dfu : 0);
        }
        m->i = 0;
    }
    uint32_t y = m->s[m->i++];
    y ^= y >> 11;
    y ^= (y << 7) & 0x9d2c5680u;
    y ^= (y << 15) & 0xefc60000u;
    y ^= y >> 18;
    return y;
}

uint64_t mt_bits(struct mt *m, int k)
{
    if (k <= 32) return mt_next(m) >> (32 - k);
    uint64_t lo = mt_next(m), hi = mt_next(m) >> (64 - k);
    return lo | hi << 32;
}

int64_t mt_randint(struct mt *m, int64_t a, int64_t b)
{
    uint64_t n = b - a + 1;
    int k = 64 - __builtin_clzll(n);
    uint64_t r = mt_bits(m, k);
    while (r >= n) r = mt_bits(m, k);
    return a + (int64_t)r;
}

/* ---- reading ---- */

__attribute__((noreturn, format(printf, 2, 3))) static void err(struct ntfs *v, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v->error, sizeof v->error, fmt, ap);
    va_end(ap);
    if (!v->on_error) die("ntfs: %s", v->error);
    longjmp(*v->on_error, 1);
}

/* n bytes from pos (zeros past the end of the image) */
static uint8_t *rd(struct ntfs *v, uint64_t pos, size_t n)
{
    uint8_t *b = xcalloc(n + 1, 1);
    if (fseeko(v->f, pos, SEEK_SET) == 0 && n) {
        size_t got = fread(b, 1, n, v->f);
        (void)got;
    }
    return b;
}

void ntfs_fixup_read(struct ntfs *v, uint8_t *b, size_t n)
{
    if (n < 8) err(v, "torn block (update sequence mismatch)");
    uint16_t off = get16(b + 4), cnt = get16(b + 6);
    if (off + 2u * cnt > n) err(v, "torn block (update sequence mismatch)");
    for (int i = 1; i < cnt; i++) {
        size_t end = (size_t)i * NTFS_SECTOR - 2;
        if (end + 2 > n || memcmp(b + end, b + off, 2)) err(v, "torn block (update sequence mismatch)");
        memcpy(b + end, b + off + 2 * i, 2);
    }
}

static struct ntfs_run *decode_runs(struct ntfs *v, const uint8_t *b, size_t len, size_t p, size_t *count)
{
    struct ntfs_run *runs = NULL;
    size_t n = 0;
    int64_t prev = 0;
    for (;;) {
        if (p >= len) err(v, "a run list past its record");
        uint8_t h = b[p];
        if (!h) break;
        int lb = h & 15, ob = h >> 4;
        uint64_t k = 0;
        for (int i = 0; i < lb && i < 8; i++) k |= (uint64_t)(p + 1 + i < len ? b[p + 1 + i] : 0) << (8 * i);
        runs = xrealloc(runs, (n + 1) * sizeof *runs);
        if (ob) {
            uint64_t d = 0;
            for (int i = 0; i < ob && i < 8; i++) d |= (uint64_t)(p + 1 + lb + i < len ? b[p + 1 + lb + i] : 0) << (8 * i);
            if (ob < 8 && (d >> (8 * ob - 1) & 1)) d |= ~0ull << (8 * ob);
            prev += (int64_t)d;
            runs[n++] = (struct ntfs_run){prev, k};
        } else {
            runs[n++] = (struct ntfs_run){-1, k};
        }
        p += 1 + lb + ob;
    }
    *count = n;
    return runs;
}

struct ntfs_attrs ntfs_attrs_in(struct ntfs *v, const uint8_t *rec)
{
    struct ntfs_attrs out = {0};
    size_t len = v->rec;
    size_t p = get16(rec + 20);
    for (;;) {
        if (p + 8 > len) err(v, "an attribute past its record");
        uint32_t t = get32(rec + p), ln = get32(rec + p + 4);
        if (t == 0xFFFFFFFF) return out;
        if (p + 24 > len || ln < 16) err(v, "an attribute past its record");
        struct ntfs_attr a = {0};
        uint8_t nonres = rec[p + 8], nlen = rec[p + 9];
        uint16_t noff = get16(rec + p + 10);
        a.type = t;
        a.flags = get16(rec + p + 12);
        a.id = get16(rec + p + 14);
        a.resident = !nonres;
        uint16_t units[256];
        size_t nu = 0;
        for (size_t i = 0; i < nlen && p + noff + 2 * i + 1 < len; i++) units[nu++] = get16(rec + p + noff + 2 * i);
        a.name = utf16_to_utf8(units, nu);
        if (nonres) {
            if (p + 64 > len) err(v, "an attribute past its record");
            a.start = (int64_t)get64(rec + p + 16);
            a.last = (int64_t)get64(rec + p + 24);
            uint16_t ro = get16(rec + p + 32);
            a.cu = rec[p + 34];
            a.alloc = (int64_t)get64(rec + p + 40);
            a.size = (int64_t)get64(rec + p + 48);
            a.init = (int64_t)get64(rec + p + 56);
            a.runs = decode_runs(v, rec, len, p + ro, &a.nruns);
        } else {
            uint32_t vl = get32(rec + p + 16);
            uint16_t vo = get16(rec + p + 20);
            size_t from = p + vo < len ? p + vo : len, to = p + vo + (uint64_t)vl < len ? p + vo + vl : len;
            a.vlen = to - from;
            a.value = xmalloc(a.vlen + 1);
            memcpy(a.value, rec + from, a.vlen);
        }
        out.v = xrealloc(out.v, (out.n + 1) * sizeof *out.v);
        out.v[out.n++] = a;
        p += ln;
    }
}

uint64_t ntfs_record_pos(struct ntfs *v, uint64_t n)
{
    uint64_t vcn = n * v->rec / v->cs, off = n * v->rec % v->cs, at = 0;
    for (size_t i = 0; i < v->mft_nruns; i++) {
        if (vcn < at + v->mft_runs[i].n) return (v->mft_runs[i].lcn + vcn - at) * v->cs + off;
        at += v->mft_runs[i].n;
    }
    err(v, "record %llu past the MFT", (unsigned long long)n);
}

uint8_t *ntfs_record(struct ntfs *v, uint64_t n)
{
    uint8_t *out = xmalloc(v->rec + 1);
    size_t got = 0;
    uint64_t pos = n * v->rec;
    while (got < v->rec) {
        uint64_t vcn = pos / v->cs, off = pos % v->cs, at = 0;
        int64_t lcn = -2;
        for (size_t i = 0; i < v->mft_nruns && lcn == -2; i++) {
            if (vcn < at + v->mft_runs[i].n) lcn = v->mft_runs[i].lcn + vcn - at;
            at += v->mft_runs[i].n;
        }
        if (lcn == -2) err(v, "record %llu past the MFT", (unsigned long long)n);
        size_t take = v->cs - off < v->rec - got ? v->cs - off : v->rec - got;
        uint8_t *b = rd(v, lcn * v->cs + off, take);
        memcpy(out + got, b, take);
        free(b);
        got += take;
        pos += take;
    }
    if (memcmp(out, "FILE", 4)) err(v, "record %llu: no FILE magic", (unsigned long long)n);
    ntfs_fixup_read(v, out, v->rec);
    return out;
}

/* the bytes of runs, size of them (zeros for sparse runs and past the end) */
static uint8_t *read_runs(struct ntfs *v, const struct ntfs_run *runs, size_t nruns, uint64_t size)
{
    uint8_t *out = xcalloc(size + 1, 1);
    uint64_t at = 0;
    for (size_t i = 0; i < nruns && at < size; i++) {
        uint64_t n = runs[i].n * v->cs;
        if (n > size - at) n = size - at;
        if (runs[i].lcn >= 0) {
            uint8_t *b = rd(v, runs[i].lcn * v->cs, n);
            memcpy(out + at, b, n);
            free(b);
        }
        at += runs[i].n * v->cs;
    }
    return out;
}

struct ntfs_attrs ntfs_all_attrs(struct ntfs *v, uint64_t n)
{
    uint8_t *rec = ntfs_record(v, n);
    struct ntfs_attrs base = ntfs_attrs_in(v, rec);
    free(rec);
    struct ntfs_attr *al = NULL;
    for (size_t i = 0; i < base.n && !al; i++)
        if (base.v[i].type == 0x20) al = &base.v[i];
    if (!al) return base;
    size_t dl = al->resident ? al->vlen : (size_t)al->size;
    uint8_t *data = al->resident ? al->value : read_runs(v, al->runs, al->nruns, al->size);
    struct ntfs_attrs out = {0};
    /* the records read so far */
    uint64_t *crn = NULL;
    struct ntfs_attrs *cache = NULL;
    size_t nc = 0;
    for (size_t p = 0; p + 26 <= dl;) {
        uint32_t t = get32(data + p);
        uint16_t ln = get16(data + p + 4), aid = get16(data + p + 24);
        uint64_t rn = get64(data + p + 16) & ((1ull << 48) - 1);
        if (!ln) err(v, "an attribute list entry of length 0");
        struct ntfs_attrs *c = NULL;
        if (rn == n) c = &base;
        for (size_t k = 0; k < nc && !c; k++)
            if (crn[k] == rn) c = &cache[k];
        if (!c) {
            crn = xrealloc(crn, (nc + 1) * sizeof *crn);
            cache = xrealloc(cache, (nc + 1) * sizeof *cache);
            uint8_t *r = ntfs_record(v, rn);
            crn[nc] = rn;
            cache[nc] = ntfs_attrs_in(v, r);
            free(r);
            c = &cache[nc++];
        }
        for (size_t k = 0; k < c->n; k++)
            if (c->v[k].type == t && c->v[k].id == aid) {
                out.v = xrealloc(out.v, (out.n + 1) * sizeof *out.v);
                out.v[out.n++] = c->v[k];
            }
        p += ln;
    }
    return out;
}

static int by_start(const void *a, const void *b)
{
    int64_t x = (*(struct ntfs_attr *const *)a)->start, y = (*(struct ntfs_attr *const *)b)->start;
    return x < y ? -1 : x > y;
}

uint8_t *ntfs_stream(struct ntfs *v, uint64_t n, uint32_t type, const char *name, size_t *len)
{
    struct ntfs_attrs attrs = ntfs_all_attrs(v, n);
    struct ntfs_attr **parts = NULL;
    size_t np = 0;
    for (size_t i = 0; i < attrs.n; i++)
        if (attrs.v[i].type == type && !strcmp(attrs.v[i].name, name)) {
            parts = xrealloc(parts, (np + 1) * sizeof *parts);
            parts[np++] = &attrs.v[i];
        }
    if (!np) return NULL;
    if (parts[0]->resident) {
        *len = parts[0]->vlen;
        uint8_t *r = xmalloc(*len + 1);
        memcpy(r, parts[0]->value, *len);
        return r;
    }
    /* a stable sort by the first VCN */
    for (size_t i = 1; i < np; i++)
        for (size_t j = i; j > 0 && by_start(&parts[j - 1], &parts[j]) > 0; j--) {
            struct ntfs_attr *t = parts[j];
            parts[j] = parts[j - 1];
            parts[j - 1] = t;
        }
    struct ntfs_run *runs = NULL;
    size_t nr = 0;
    for (size_t i = 0; i < np; i++)
        for (size_t k = 0; k < parts[i]->nruns; k++) {
            runs = xrealloc(runs, (nr + 1) * sizeof *runs);
            runs[nr++] = parts[i]->runs[k];
        }
    struct ntfs_attr *first = parts[0];
    uint64_t size = first->size, init = first->init;
    uint8_t *data;
    if (first->flags & 1) {
        uint64_t unit = ((uint64_t)1 << first->cu) * v->cs, per = unit / v->cs;
        struct buf out = {0};
        int64_t *cl = NULL;
        size_t ncl = 0;
        for (size_t i = 0; i < nr; i++)
            for (uint64_t c = 0; c < runs[i].n; c++) {
                if (ncl % 4096 == 0) cl = xrealloc(cl, (ncl + 4096) * sizeof *cl);
                cl[ncl++] = runs[i].lcn < 0 ? -1 : runs[i].lcn + (int64_t)c;
            }
        for (size_t u = 0; u < ncl && out.len < size; u += per) {
            size_t k = ncl - u < per ? ncl - u : per, sparse = 0;
            for (size_t i = 0; i < k; i++) sparse += cl[u + i] < 0;
            if (sparse == k) {
                buf_zero(&out, unit);
            } else {
                struct buf comp = {0};
                for (size_t i = 0; i < k; i++)
                    if (cl[u + i] >= 0) {
                        uint8_t *b = rd(v, cl[u + i] * v->cs, v->cs);
                        buf_add(&comp, b, v->cs);
                        free(b);
                    }
                if (!sparse) {
                    buf_add(&out, comp.data, comp.len);
                } else {
                    uint8_t *d = lznt1_decompress(comp.data, comp.len, unit);
                    buf_add(&out, d, unit);
                    free(d);
                }
                buf_free(&comp);
            }
        }
        data = xcalloc(size + 1, 1);
        memcpy(data, out.data, out.len < size ? out.len : size);
        buf_free(&out);
        free(cl);
    } else {
        data = read_runs(v, runs, nr, size);
    }
    if (init < size) memset(data + init, 0, size - init);
    free(runs);
    free(parts);
    *len = size;
    return data;
}

struct walk_ctx {
    struct ntfs *v;
    const uint8_t *alloc;
    size_t alen;
    uint64_t unit;
    struct ntfs_entry *out;
    size_t n;
    int depth;
};

static void index_walk(struct walk_ctx *w, const uint8_t *buf, size_t blen, size_t p, size_t end);

static void index_node(struct walk_ctx *w, int64_t vcn)
{
    struct ntfs *v = w->v;
    if (++w->depth > 64) err(v, "an index B-tree deeper than 64 levels (a loop?)");
    if (!w->alloc) err(v, "an index entry points into a missing $INDEX_ALLOCATION");
    uint64_t from = vcn * w->unit;
    size_t n = from < w->alen ? (w->alen - from < v->idx ? w->alen - from : v->idx) : 0;
    uint8_t *b = xcalloc(v->idx + 1, 1);
    memcpy(b, w->alloc + from, n);
    ntfs_fixup_read(v, b, n);
    if (memcmp(b, "INDX", 4)) err(v, "bad INDX block");
    uint32_t eo = get32(b + 24), tot = get32(b + 28);
    index_walk(w, b, n, 24 + eo, 24 + tot);
    free(b);
    w->depth--;
}

static void index_walk(struct walk_ctx *w, const uint8_t *buf, size_t blen, size_t p, size_t end)
{
    struct ntfs *v = w->v;
    while (p < end) {
        if (p + 16 > blen) err(v, "an index entry past its block");
        uint64_t ref = get64(buf + p);
        uint16_t ln = get16(buf + p + 8), kl = get16(buf + p + 10), fl = get16(buf + p + 12);
        if (fl & 1) {
            if (ln < 8 || p + ln > blen) err(v, "an index entry past its block");
            index_node(w, (int64_t)get64(buf + p + ln - 8));
        }
        if (fl & 2) return;
        if (!ln || p + 16 + kl > blen || kl < 66) err(v, "an index entry past its block");
        const uint8_t *k = buf + p + 16;
        uint8_t nl = k[64], ns = k[65];
        uint16_t units[256];
        size_t nu = 0;
        for (size_t i = 0; i < nl && 66 + 2 * i + 1 < kl; i++) units[nu++] = get16(k + 66 + 2 * i);
        w->out = xrealloc(w->out, (w->n + 1) * sizeof *w->out);
        uint8_t *key = xmalloc(kl + 1);
        memcpy(key, k, kl);
        w->out[w->n++] = (struct ntfs_entry){utf16_to_utf8(units, nu), ns, ref, key, kl};
        p += ln;
    }
}

struct ntfs_entry *ntfs_entries(struct ntfs *v, uint64_t n, size_t *count)
{
    size_t rl, al = 0;
    uint8_t *root = ntfs_stream(v, n, 0x90, "$I30", &rl);
    if (!root) err(v, "record %llu has no $INDEX_ROOT", (unsigned long long)n);
    uint8_t *alloc = ntfs_stream(v, n, 0xA0, "$I30", &al);
    struct walk_ctx w = {v, alloc, al, v->cs <= v->idx ? v->cs : NTFS_SECTOR, NULL, 0, 0};
    if (rl < 24) err(v, "a short $INDEX_ROOT");
    uint32_t eo = get32(root + 16), tot = get32(root + 20);
    index_walk(&w, root, rl, 16 + eo, 16 + tot);
    free(root), free(alloc);
    *count = w.n;
    return w.out;
}

bool ntfs_reparse(struct ntfs *v, uint64_t n, uint32_t *tag, char **sub, uint32_t *flags)
{
    size_t len;
    uint8_t *d = ntfs_stream(v, n, 0xC0, "", &len);
    if (!d) return false;
    if (len < 8) err(v, "a short reparse point");
    *tag = get32(d);
    uint16_t dlen = get16(d + 4);
    if (*tag == 0xA000001D) {
        size_t to = 8 + (size_t)dlen < len ? 8 + dlen : len;
        *sub = xstrndup(to > 12 ? (char *)d + 12 : "", to > 12 ? to - 12 : 0);
        *flags = 1;
        free(d);
        return true;
    }
    if (len < 16) err(v, "a short reparse point");
    uint16_t so = get16(d + 8), sl = get16(d + 10);
    size_t base = *tag == 0xA000000C ? 20 : 16;
    *flags = *tag == 0xA000000C && len >= 20 ? get32(d + 16) : 0;
    uint16_t units[4096];
    size_t nu = 0;
    for (size_t i = 0; i + 1 < sl && nu < 4096 && base + so + i + 1 < len; i += 2) units[nu++] = get16(d + base + so + i);
    *sub = utf16_to_utf8(units, nu);
    free(d);
    return true;
}

static int cmp_entry(const void *a, const void *b)
{
    const struct ntfs_entry *x = a, *y = b;
    int c = strcmp(x->name, y->name);
    if (c) return c;
    if (x->ns != y->ns) return x->ns < y->ns ? -1 : 1;
    if (x->ref != y->ref) return x->ref < y->ref ? -1 : 1;
    c = memcmp(x->key, y->key, x->klen < y->klen ? x->klen : y->klen);
    if (c) return c;
    return x->klen < y->klen ? -1 : x->klen > y->klen;
}

static void walk_dir(struct ntfs *v, uint64_t n, const char *rel, int depth, struct ntfs_item **out, size_t *count)
{
    size_t ne;
    struct ntfs_entry *e = ntfs_entries(v, n, &ne);
    qsort(e, ne, sizeof *e, cmp_entry);
    for (size_t i = 0; i < ne; i++) {
        uint64_t r = e[i].ref & ((1ull << 48) - 1);
        if (e[i].ns == 2 || r < 16 || !strcmp(e[i].name, ".")) continue;
        uint32_t fa = e[i].klen >= 60 ? get32(e[i].key + 56) : 0;
        char *path = xasprintf("%s/%s", rel, e[i].name);
        uint32_t tag, flags;
        char *sub;
        *out = xrealloc(*out, (*count + 1) * sizeof **out);
        if ((fa & 0x400) && ntfs_reparse(v, r, &tag, &sub, &flags)) {
            char *t;
            if (tag == 0xA000001D) {
                t = xstrdup(sub);
            } else {
                bool drive = starts_with(sub, "\\??\\") && strlen(sub) > 6 && sub[5] == ':';
                struct buf b = {0};
                buf_reserve(&b, 0);
                if (drive)
                    for (int k = 0; k < depth; k++) buf_adds(&b, "../");
                for (const char *s = drive ? sub + 7 : sub; *s; s++) buf_addc(&b, *s == '\\' ? '/' : *s);
                t = (char *)b.data;
            }
            free(sub);
            (*out)[(*count)++] = (struct ntfs_item){"link", path, 0, t};
        } else if (fa & 0x10000000) {
            (*out)[(*count)++] = (struct ntfs_item){"dir", path, r, NULL};
            walk_dir(v, r, path, depth + 1, out, count);
        } else {
            (*out)[(*count)++] = (struct ntfs_item){"file", path, r, NULL};
        }
    }
}

struct ntfs_item *ntfs_walk(struct ntfs *v, size_t *count)
{
    struct ntfs_item *out = NULL;
    *count = 0;
    walk_dir(v, 5, "", 0, &out, count);
    return out;
}

bool ntfs_open(struct ntfs *v, const char *path)
{
    memset(v, 0, sizeof *v);
    v->f = fopen(path, "rb");
    if (!v->f) {
        snprintf(v->error, sizeof v->error, "%s: cannot open", path);
        return false;
    }
    bool ok;
    NTFS_TRY(v, ok, {
        uint8_t *boot = rd(v, 0, NTFS_SECTOR);
        if (memcmp(boot + 3, "NTFS    ", 8)) err(v, "not NTFS");
        uint16_t bps = get16(boot + 11);
        uint8_t spc = boot[13];
        v->cs = (uint64_t)bps * (spc <= 0x80 ? spc : 1u << (256 - spc));
        v->mft_lcn = (int64_t)get64(boot + 48);
        int8_t r = (int8_t)boot[64], i = (int8_t)boot[68];
        v->rec = r > 0 ? r * v->cs : 1ull << -r;
        v->idx = i > 0 ? i * v->cs : 1ull << -i;
        free(boot);
        if (!v->cs || v->rec < 512 || v->rec > 65536) err(v, "a boot sector with sizes NTFS doesn't have");
        uint8_t *rec0 = rd(v, v->mft_lcn * v->cs, v->rec);
        ntfs_fixup_read(v, rec0, v->rec);
        struct ntfs_attrs a = ntfs_attrs_in(v, rec0);
        for (size_t k = 0; k < a.n; k++)
            if (a.v[k].type == 0x80 && !a.v[k].name[0]) v->mft_runs = a.v[k].runs, v->mft_nruns = a.v[k].nruns;
        free(rec0);
        size_t ul;
        uint8_t *up = ntfs_stream(v, 10, 0x80, "", &ul);
        if (!up) err(v, "no $UpCase");
        v->nupcase = ul / 2;
        v->upcase = xmalloc(v->nupcase * 2 + 2);
        for (size_t k = 0; k < v->nupcase; k++) v->upcase[k] = get16(up + 2 * k);
        free(up);
    });
    return ok;
}

void ntfs_close(struct ntfs *v)
{
    if (v->f) fclose(v->f);
    v->f = NULL;
    free(v->upcase);
}

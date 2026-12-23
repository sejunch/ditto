/*
 * exfat.c: exFAT for the tools that make and check volumes (see exfat.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

uint16_t exfat_csum16(const uint8_t *data, size_t n)
{
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) {
        if (i == 2 || i == 3) continue;
        c = (((c & 1) << 15) | (c >> 1)) + data[i];
    }
    return c;
}

uint32_t exfat_csum32(const uint8_t *data, size_t n, const size_t *skip, size_t nskip)
{
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++) {
        bool s = false;
        for (size_t k = 0; k < nskip; k++) s |= skip[k] == i;
        if (s) continue;
        c = (((c & 1) << 31) | (c >> 1)) + data[i];
    }
    return c;
}

size_t utf8_to_utf16(const char *s, uint16_t *out, size_t max)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t n = 0;
    while (*p) {
        uint32_t c = *p;
        if (c < 0x80) p++;
        else if (c < 0xE0 && p[1]) c = (c & 0x1F) << 6 | (p[1] & 0x3F), p += 2;
        else if (c < 0xF0 && p[1] && p[2]) c = (c & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F), p += 3;
        else if (p[1] && p[2] && p[3])
            c = (c & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F), p += 4;
        else c = 0xFFFD, p++;
        if (c >= 0x10000) {
            if (n + 2 > max) break;
            c -= 0x10000;
            out[n++] = 0xD800 + (c >> 10);
            out[n++] = 0xDC00 + (c & 0x3FF);
        } else {
            if (n + 1 > max) break;
            out[n++] = c;
        }
    }
    return n;
}

char *utf16_to_utf8(const uint16_t *u, size_t n)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n; i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (u[++i] - 0xDC00);
        else if (c >= 0xD800 && c < 0xE000)
            c = 0xFFFD;
        if (c < 0x80) {
            buf_addc(&b, c);
        } else if (c < 0x800) {
            buf_addc(&b, 0xC0 | c >> 6);
            buf_addc(&b, 0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            buf_addc(&b, 0xE0 | c >> 12);
            buf_addc(&b, 0x80 | (c >> 6 & 0x3F));
            buf_addc(&b, 0x80 | (c & 0x3F));
        } else {
            buf_addc(&b, 0xF0 | c >> 18);
            buf_addc(&b, 0x80 | (c >> 12 & 0x3F));
            buf_addc(&b, 0x80 | (c >> 6 & 0x3F));
            buf_addc(&b, 0x80 | (c & 0x3F));
        }
    }
    return (char *)b.data;
}

/* ---- the volume ---- */

bool exfat_open(struct exfat *v, const char *path, char **err)
{
    memset(v, 0, sizeof *v);
    v->data = try_read_file(path, &v->len);
    if (!v->data) {
        *err = xasprintf("%s", strerror(errno));
        return false;
    }
    const uint8_t *bs = v->data;
    if (v->len < 512 || memcmp(bs + 3, "EXFAT   ", 8)) {
        *err = xstrdup("no exFAT boot sector");
        return false;
    }
    v->part_off = get64(bs + 64);
    v->vol_len = get64(bs + 72);
    v->fat_off = get32(bs + 80);
    v->fat_len = get32(bs + 84);
    v->heap_off = get32(bs + 88);
    v->count = get32(bs + 92);
    v->root = get32(bs + 96);
    v->serial = get32(bs + 100);
    v->rev = get16(bs + 104);
    v->flags = get16(bs + 106);
    v->sshift = bs[108];
    v->cshift = bs[109];
    v->nfats = bs[110];
    v->drive = bs[111];
    v->percent = bs[112];
    v->ss = 1u << v->sshift;
    v->cs = 1u << (v->sshift + v->cshift);
    v->fat_base = (uint64_t)v->fat_off * v->ss;
    if (v->nfats == 2 && (v->flags & 1)) v->fat_base += (uint64_t)v->fat_len * v->ss;
    return true;
}

uint32_t exfat_fat(const struct exfat *v, uint32_t c)
{
    uint64_t at = v->fat_base + (uint64_t)c * 4;
    return at + 4 <= v->len ? get32(v->data + at) : 0;
}

uint64_t exfat_cpos(const struct exfat *v, uint32_t c) { return (uint64_t)v->heap_off * v->ss + (uint64_t)(c - 2) * v->cs; }

uint8_t *exfat_read(const struct exfat *v, const uint32_t *cl, size_t n, uint64_t length, size_t *got)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n && b.len < length; i++) {
        uint64_t p = exfat_cpos(v, cl[i]);
        if (p >= v->len) continue;
        uint64_t k = v->len - p < v->cs ? v->len - p : v->cs;
        buf_add(&b, v->data + p, k);
    }
    if (b.len > length) b.len = length;
    *got = b.len;
    return b.data;
}

/* ---- the checker ---- */

__attribute__((format(printf, 2, 3))) static void bad(struct exfat_check *ck, const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    ck->problems = xrealloc(ck->problems, (ck->nproblems + 1) * sizeof *ck->problems);
    ck->problems[ck->nproblems++] = s;
}

static void own(struct exfat_check *ck, const uint32_t *cl, size_t n, const char *who)
{
    for (size_t i = 0; i < n; i++) {
        uint32_t c = cl[i];
        if (ck->owner[c]) bad(ck, "cluster %u belongs to both %s and %s", c, ck->owner[c], who);
        else ck->owner[c] = who;
    }
}

/* The n clusters of a chained file (n -1: until the end mark). */
static uint32_t *chain(struct exfat_check *ck, uint32_t first, int64_t n, const char *who, size_t *count)
{
    struct exfat *v = ck->v;
    uint32_t *out = NULL;
    size_t k = 0, cap = 0;
    uint32_t c = first;
    /* clusters already seen, for loops */
    uint8_t *seen = xcalloc(v->count + 2, 1);
    for (;;) {
        if (!exfat_valid(v, c)) {
            bad(ck, "%s: chain leaves the volume at %u (after %zu clusters)", who, c, k);
            break;
        }
        if (seen[c]) {
            bad(ck, "%s: chain has a loop at cluster %u", who, c);
            break;
        }
        seen[c] = 1;
        if (k == cap) out = xrealloc(out, (cap = cap ? cap * 2 : 16) * sizeof *out);
        out[k++] = c;
        uint32_t next = exfat_fat(v, c);
        if (n >= 0 && (int64_t)k == n) {
            if (next != EXFAT_EOC) bad(ck, "%s: chain is longer than the size says (%lld clusters)", who, (long long)n);
            break;
        }
        if (next == EXFAT_EOC) {
            if (n >= 0) bad(ck, "%s: chain ends after %zu clusters, the size needs %lld", who, k, (long long)n);
            break;
        }
        if (next == 0xFFFFFFF7) {
            bad(ck, "%s: chain runs into a bad cluster after %u", who, c);
            break;
        }
        c = next;
    }
    free(seen);
    *count = k;
    return out ? out : xcalloc(1, sizeof *out);
}

static void boot(struct exfat_check *ck)
{
    struct exfat *v = ck->v;
    static const size_t skip[] = {106, 107, 112};
    for (int base = 0; base <= 12; base += 12) {
        const char *what = base ? "backup" : "main";
        uint64_t off = (uint64_t)base * v->ss, n = 12 * (uint64_t)v->ss;
        if (off + n > v->len) {
            bad(ck, "%s boot region: checksum is wrong", what);
            continue;
        }
        const uint8_t *region = v->data + off;
        uint32_t s = exfat_csum32(region, 11 * v->ss, skip, 3);
        bool sums = true;
        for (uint32_t k = 0; k < v->ss / 4; k++) sums &= get32(region + 11 * v->ss + 4 * k) == s;
        if (!sums) bad(ck, "%s boot region: checksum is wrong", what);
        if (region[510] != 0x55 || region[511] != 0xAA) bad(ck, "%s boot sector: no 55 AA signature", what);
        for (int k = 1; k < 9; k++)
            if (region[k * v->ss + v->ss - 2] != 0x55 || region[k * v->ss + v->ss - 1] != 0xAA)
                bad(ck, "%s extended boot sector %d: no signature", what, k);
    }
    const uint8_t *main_ = v->data, *backup = v->len >= 12 * (uint64_t)v->ss + 512 ? v->data + 12 * v->ss : NULL;
    bool differ = !backup;
    for (int i = 0; backup && i < 512; i++)
        if (i != 106 && i != 107 && i != 112 && main_[i] != backup[i]) differ = true;
    if (differ) bad(ck, "the main and backup boot sectors differ");
    bool nonzero = false;
    for (int i = 11; i < 64; i++) nonzero |= main_[i] != 0;
    if (nonzero) bad(ck, "MustBeZero bytes are not zero");
    if (v->nfats != 1 && v->nfats != 2) bad(ck, "NumberOfFats is %d", v->nfats);
    if ((uint64_t)v->heap_off * v->ss + (uint64_t)v->count * v->cs > v->len || v->vol_len * v->ss > v->len)
        bad(ck, "the volume is larger than the image");
    if ((uint64_t)v->fat_len * v->ss < ((uint64_t)v->count + 2) * 4) bad(ck, "the FAT is too short for the cluster count");
    if (exfat_fat(v, 0) != 0xFFFFFFF8 || exfat_fat(v, 1) != 0xFFFFFFFF)
        bad(ck, "FAT entries 0 and 1 are %08x %08x", exfat_fat(v, 0), exfat_fat(v, 1));
    if ((v->flags & 2) && !ck->allow_dirty) bad(ck, "VolumeDirty is set (not cleanly unmounted)");
}

/* the entries of a directory's clusters */
static uint8_t *entries(struct exfat_check *ck, const uint32_t *cl, size_t n, uint64_t length, size_t *count)
{
    size_t got;
    uint8_t *raw = exfat_read(ck->v, cl, n, length, &got);
    *count = got / 32;
    return raw;
}

struct item {
    bool special;
    int type;
    const uint8_t *e;
    char *name;
    uint16_t attr;
    uint8_t flags;
    uint64_t valid, size;
    uint32_t first;
};

static struct item *walk(struct exfat_check *ck, const uint8_t *ents, size_t count, const char *path, bool root,
                         size_t *nitems)
{
    const char *p = *path ? path : "/";
    struct item *out = NULL;
    size_t no = 0;
    /* the names so far, through the up-case table, for duplicates */
    uint16_t **keys = NULL;
    size_t *klen = NULL;
    char **knames = NULL;
    size_t nk = 0;
    for (size_t i = 0; i < count;) {
        const uint8_t *e = ents + 32 * i;
        int t = e[0];
        if (t == 0) {
            for (size_t j = i + 1; j < count; j++)
                if (ents[32 * j]) {
                    bad(ck, "%s: entry %zu is used after the end-of-directory mark", p, j);
                    break;
                }
            break;
        }
        if (!(t & 0x80)) {
            i++;
            continue;
        }
        if (t == 0x81 || t == 0x82 || t == 0x83) {
            if (!root) bad(ck, "%s: a root-only entry 0x%02x in a subdirectory", path, t);
            out = xrealloc(out, (no + 1) * sizeof *out);
            out[no++] = (struct item){.special = true, .type = t, .e = e};
            i++;
            continue;
        }
        if (t == 0xA0 || (t >= 0xA1 && t <= 0xBF)) {
            i += 1 + e[1];
            continue;
        }
        if (t & 0x40) {
            bad(ck, "%s: stray secondary entry 0x%02x at %zu", p, t, i);
            i++;
            continue;
        }
        if (t != 0x85) {
            bad(ck, "%s: unknown critical entry 0x%02x at %zu", p, t, i);
            i++;
            continue;
        }
        size_t n = e[1] + 1;
        if (n < 3 || n > 19 || i + n > count) {
            bad(ck, "%s: entry set at %zu has a bad secondary count %d", p, i, e[1]);
            i++;
            continue;
        }
        if (exfat_csum16(e, 32 * n) != get16(e + 2)) bad(ck, "%s: entry set at %zu has a wrong checksum", p, i);
        uint16_t attr = get16(e + 4);
        const uint8_t *s = e + 32;
        if (s[0] != 0xC0) {
            bad(ck, "%s: entry set at %zu has no stream extension", p, i);
            i += n;
            continue;
        }
        uint8_t flags = s[1], nlen = s[3];
        uint16_t nhash = get16(s + 4);
        uint64_t valid = get64(s + 8), size = get64(s + 24);
        uint32_t first = get32(s + 20);
        size_t parts = (nlen + 14) / 15;
        if (nlen < 1 || parts > n - 2) {
            bad(ck, "%s: entry set at %zu: name length %d does not fit", p, i, nlen);
            i += n;
            continue;
        }
        uint16_t units[19 * 15];
        for (size_t k = 0; k < parts; k++) {
            const uint8_t *ne = e + 32 * (2 + k);
            if (ne[0] != 0xC1) bad(ck, "%s: entry set at %zu: name entry %zu has type 0x%02x", p, i, k, ne[0]);
            for (int j = 0; j < 15; j++) units[15 * k + j] = get16(ne + 2 + 2 * j);
        }
        for (size_t k = 2 + parts; k < n; k++)
            if ((e[32 * k] & 0xC0) != 0xC0) bad(ck, "%s: entry set at %zu: entry %zu is not a secondary entry", p, i, k);
        char *name = utf16_to_utf8(units, nlen);
        bool forbidden = false;
        for (size_t k = 0; k < nlen; k++) forbidden |= units[k] < 0x20 || (units[k] < 0x80 && strchr("\"*/:<>?\\|", units[k]));
        if (forbidden) bad(ck, "%s/%s: name has a forbidden character", path, name);
        uint16_t h = 0;
        for (size_t k = 0; k < nlen; k++) {
            uint16_t c = ck->up[units[k]];
            h = (((h & 1) << 15) | (h >> 1)) + (c & 0xFF);
            h = (((h & 1) << 15) | (h >> 1)) + (c >> 8);
        }
        if (h != nhash) bad(ck, "%s/%s: name hash %04x, should be %04x", path, name, nhash, h);
        uint16_t *key = xmalloc(nlen * sizeof *key);
        for (size_t k = 0; k < nlen; k++) key[k] = ck->up[units[k]];
        size_t dup = nk;
        for (size_t k = 0; k < nk && dup == nk; k++)
            if (klen[k] == nlen && !memcmp(keys[k], key, nlen * sizeof *key)) dup = k;
        if (dup < nk) {
            bad(ck, "%s/%s: same name (ignoring case) as %s", path, name, knames[dup]);
            free(knames[dup]);
            knames[dup] = xstrdup(name);
            free(key);
        } else {
            keys = xrealloc(keys, (nk + 1) * sizeof *keys);
            klen = xrealloc(klen, (nk + 1) * sizeof *klen);
            knames = xrealloc(knames, (nk + 1) * sizeof *knames);
            keys[nk] = key, klen[nk] = nlen, knames[nk] = xstrdup(name);
            nk++;
        }
        out = xrealloc(out, (no + 1) * sizeof *out);
        out[no++] = (struct item){.name = name, .attr = attr, .flags = flags, .valid = valid, .first = first, .size = size};
        i += n;
    }
    for (size_t k = 0; k < nk; k++) free(keys[k]), free(knames[k]);
    free(keys), free(klen), free(knames);
    *nitems = no;
    return out;
}

static uint32_t *clusters_of(struct exfat_check *ck, const char *who, uint8_t flags, uint32_t first, uint64_t size,
                             size_t *count)
{
    struct exfat *v = ck->v;
    int64_t n = (size + v->cs - 1) / v->cs;
    *count = 0;
    if (!first) {
        if (size) bad(ck, "%s: size %llu but no first cluster", who, (unsigned long long)size);
        return xcalloc(1, sizeof(uint32_t));
    }
    if (!(flags & 1)) bad(ck, "%s: has clusters but AllocationPossible is clear", who);
    if (flags & 2) {
        if (!n) n = 1;
        uint64_t last = (uint64_t)first + n - 1;
        if (!(exfat_valid(v, first) && last < (uint64_t)v->count + 2)) {
            bad(ck, "%s: contiguous clusters %u..%llu leave the volume", who, first, (unsigned long long)first + n - 1);
            return xcalloc(1, sizeof(uint32_t));
        }
        uint32_t *cl = xmalloc(n * sizeof *cl);
        for (int64_t i = 0; i < n; i++) cl[i] = first + i;
        *count = n;
        return cl;
    }
    if (!n) {
        bad(ck, "%s: size 0 but a first cluster %u", who, first);
        n = -1;
    }
    return chain(ck, first, n, who, count);
}

static void tree(struct exfat_check *ck, const uint32_t *cl, size_t ncl, uint64_t length, const char *path, int depth)
{
    if (depth > 64) {
        bad(ck, "%s: directories nested too deep (a loop?)", path);
        return;
    }
    size_t count, nitems;
    uint8_t *ents = entries(ck, cl, ncl, length, &count);
    struct item *items = walk(ck, ents, count, path, depth == 0, &nitems);
    for (size_t i = 0; i < nitems; i++) {
        struct item *it = &items[i];
        if (it->special) continue;
        char *p = xasprintf("%s/%s", path, it->name);
        size_t n;
        uint32_t *c = clusters_of(ck, p, it->flags, it->first, it->size, &n);
        own(ck, c, n, p);
        if (it->valid > it->size)
            bad(ck, "%s: valid data length %llu is past the size %llu", p, (unsigned long long)it->valid,
                (unsigned long long)it->size);
        ck->files = xrealloc(ck->files, (ck->nfiles + 1) * sizeof *ck->files);
        ck->files[ck->nfiles++] = (struct exfat_file){p, it->attr, it->size, it->valid, it->first, (it->flags & 2) != 0, c, n};
        if (it->attr & 0x10) {
            if (it->size % ck->v->cs || !it->size)
                bad(ck, "%s: directory size %llu is not a whole number of clusters", p, (unsigned long long)it->size);
            if (it->valid != it->size)
                bad(ck, "%s: directory valid length %llu differs from its size %llu", p, (unsigned long long)it->valid,
                    (unsigned long long)it->size);
            tree(ck, c, n, it->size, p, depth + 1);
        }
        free(it->name);
    }
    free(items);
    free(ents);
}

void exfat_check(struct exfat_check *ck, struct exfat *v, bool allow_dirty)
{
    memset(ck, 0, sizeof *ck);
    ck->v = v;
    ck->allow_dirty = allow_dirty;
    ck->free = -1;
    for (uint32_t i = 0; i < 65536; i++) ck->up[i] = i;
    ck->owner = xcalloc((size_t)v->count + 2, sizeof *ck->owner);
    boot(ck);
    if (!exfat_valid(v, v->root)) {
        bad(ck, "the root cluster is out of range");
        return;
    }
    size_t nroot;
    uint32_t *root = chain(ck, v->root, -1, "/", &nroot);
    own(ck, root, nroot, "/");
    size_t count;
    uint8_t *rents = entries(ck, root, nroot, (uint64_t)nroot * v->cs, &count);
    /* bitmap and up-case table first: names need the table */
    uint8_t *bitmap = NULL, *up = NULL;
    for (size_t i = 0; i < count; i++) {
        const uint8_t *e = rents + 32 * i;
        if (e[0] == 0x81 && (e[1] & 1) == (v->nfats == 2 ? v->flags & 1 : 0) && !bitmap) {
            uint32_t first = get32(e + 20);
            uint64_t length = get64(e + 24);
            if (length < (v->count + 7) / 8)
                bad(ck, "the allocation bitmap holds %llu bytes, %u needed", (unsigned long long)length, (v->count + 7) / 8);
            size_t n, got;
            uint32_t *cl = chain(ck, first, (length + v->cs - 1) / v->cs, "allocation bitmap", &n);
            own(ck, cl, n, "allocation bitmap");
            bitmap = exfat_read(v, cl, n, length, &got);
            free(cl);
        } else if (e[0] == 0x82 && !up) {
            uint32_t want = get32(e + 4), first = get32(e + 20);
            uint64_t length = get64(e + 24);
            size_t n, got;
            uint32_t *cl = chain(ck, first, (length + v->cs - 1) / v->cs, "up-case table", &n);
            own(ck, cl, n, "up-case table");
            up = exfat_read(v, cl, n, length, &got);
            free(cl);
            if (exfat_csum32(up, got, NULL, 0) != want) bad(ck, "the up-case table's checksum is wrong");
            size_t nv = got / 2, k = 0;
            uint32_t at = 0;
            while (k < nv && at < 65536) {
                uint16_t val = get16(up + 2 * k);
                if (val == 0xFFFF && k + 1 < nv) {
                    at += get16(up + 2 * k + 2);
                    k += 2;
                } else {
                    ck->up[at++] = val;
                    k++;
                }
            }
        } else if (e[0] == 0x83) {
            int n = e[1];
            if (n > 11) bad(ck, "the volume label says %d characters (at most 11)", n);
            uint16_t u[11];
            for (int k = 0; k < 11; k++) u[k] = get16(e + 2 + 2 * k);
            free(ck->label);
            ck->label = utf16_to_utf8(u, n < 11 ? n : 11);
        }
    }
    if (!bitmap) bad(ck, "no allocation bitmap");
    if (!up) bad(ck, "no up-case table");
    tree(ck, root, nroot, (uint64_t)nroot * v->cs, "", 0);
    free(rents);
    free(root);
    free(up);
    if (!bitmap) return;
    uint32_t marked = 0, lost = 0, lost8[8];
    for (uint32_t c = 2; c < v->count + 2; c++) {
        bool m = bitmap[(c - 2) / 8] >> ((c - 2) % 8) & 1;
        marked += m;
        if (ck->owner[c] && !m) bad(ck, "cluster %u of %s is not marked in use in the bitmap", c, ck->owner[c]);
        if (m && !ck->owner[c] && lost++ < 8) lost8[lost - 1] = c;
    }
    if (lost) {
        struct buf b = {0};
        buf_adds(&b, "[");
        for (uint32_t i = 0; i < lost && i < 8; i++) buf_printf(&b, "%s%u", i ? ", " : "", lost8[i]);
        buf_adds(&b, "]");
        bad(ck, "%u lost clusters (marked in use, owned by nothing), e.g. %s", lost, (char *)b.data);
        buf_free(&b);
    }
    ck->free = v->count - marked;
    if (v->percent != 0xFF && v->percent != (uint64_t)marked * 100 / v->count && !(v->flags & 2))
        bad(ck, "PercentInUse is %d, the bitmap says %llu", v->percent, (unsigned long long)marked * 100 / v->count);
    free(bitmap);
}

static void mkdirs(const char *path)
{
    char *p = xstrdup(path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0755);
            *s = '/';
        }
    mkdir(p, 0755);
    free(p);
}

void exfat_extract(const struct exfat_check *ck, const char *out)
{
    for (size_t i = 0; i < ck->nfiles; i++) {
        const struct exfat_file *f = &ck->files[i];
        const char *rel = f->path;
        while (*rel == '/') rel++;
        char *dst = xasprintf("%s/%s", out, rel);
        if (f->attr & 0x10) {
            mkdirs(dst);
        } else {
            char *slash = strrchr(dst, '/');
            if (slash) {
                *slash = 0;
                mkdirs(dst);
                *slash = '/';
            }
            size_t got;
            uint8_t *data = exfat_read(ck->v, f->cl, f->ncl, f->valid, &got);
            struct buf b = {0};
            buf_add(&b, data, got);
            if (f->size > f->valid) buf_zero(&b, f->size - f->valid);
            write_file(dst, b.data, b.len);
            buf_free(&b);
            free(data);
        }
        free(dst);
    }
}

/*
 * dir.c: FAT directories: 32-byte entries, long names, and short (8.3)
 * aliases.
 *
 * A long name is stored as UTF-16 in entries placed just before its
 * short entry, last part first, each carrying a checksum of the short
 * name so that a DOS program that renamed the short entry orphans the
 * long one instead of mismatching it.  Names are compared without
 * regard to case for ASCII letters, as Windows does for those (Windows
 * also folds other alphabets; Ditto compares those exactly).
 *
 * A name that fits 8.3 gets only a short entry, using Windows NT's
 * lower-case flags for an all-lower-case name or extension; any other
 * gets a long name and a generated alias: up to six characters and ~1 to
 * ~4, then two characters, four hex digits of a hash of the long name
 * and ~1 to ~9, as Windows does.
 *
 * Offsets in a directory (what lseek and getdents see) are entry
 * indexes plus 2: 0 and 1 are "." and "..", which the root directory
 * does not have on disk.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fat.h"

#include <kernel/errno.h>
#include <kernel/slab.h>
#include <lib/string.h>
#include <lib/utf8.h>

#define NAMEBUF 1024

static const uint16_t cp437_high[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
    0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
    0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

static bool fixed_root(struct fat_fs *fs, struct inode *dir)
{
    return fs->bits != 32 && !FII(dir)->ipos;
}

/* Entry idx of the directory; with `extend`, the directory grows (with
 * zeroed clusters) to hold it.  -ENOENT past the end. */
static struct fat_dirent *ent(struct fat_fs *fs, struct inode *dir, uint32_t idx, bool extend,
                              struct buf **b, uint64_t *pos)
{
    uint64_t p;
    if (fixed_root(fs, dir)) {
        if (idx >= fs->root_entries) return ERR_PTR(extend ? -ENOSPC : -ENOENT);
        p = fs->root_start + (uint64_t)idx * 32;
    } else {
        uint32_t per = fs->cluster_size / 32, clu;
        if ((uint64_t)idx * 32 >= 0xFFFFFFFFull - fs->cluster_size) return ERR_PTR(extend ? -ENOSPC : -ENOENT);
        int r = fat_bmap(fs, dir, idx / per, extend, &clu, NULL);
        if (r) return ERR_PTR(r);
        if (!clu) return ERR_PTR(-ENOENT);
        p = fat_cluster_pos(fs, clu) + (uint64_t)(idx % per) * 32;
        uint64_t need = ((uint64_t)idx / per + 1) * fs->cluster_size;
        if (dir->size < need) {
            dir->size = need;
            dir->blocks = need / 512;
        }
    }
    uint8_t *d = fat_map(fs, p, true, b);
    if (!d) return ERR_PTR(-EIO);
    if (pos) *pos = p;
    return (struct fat_dirent *)d;
}

static uint8_t lfn_checksum(const uint8_t name[11])
{
    uint8_t s = 0;
    for (int i = 0; i < 11; i++) s = (uint8_t)(((s & 1) << 7) + (s >> 1) + name[i]);
    return s;
}

static bool is_dot(const struct fat_dirent *de)
{
    return de->name[0] == '.' && (de->name[1] == ' ' || (de->name[1] == '.' && de->name[2] == ' '));
}

/* ---- names ---- */

static int put_cp(char *out, size_t *n, uint32_t cp)
{
    char tmp[4];
    int k = utf8_encode(cp, tmp);
    if (*n + (size_t)k >= NAMEBUF) return -1;
    memcpy(out + *n, tmp, (size_t)k);
    *n += (size_t)k;
    return 0;
}

static void short_to_utf8(const struct fat_dirent *de, char *out)
{
    size_t n = 0;
    int bl = 8, el = 3;
    while (bl > 0 && de->name[bl - 1] == ' ') bl--;
    while (el > 0 && de->name[8 + el - 1] == ' ') el--;
    for (int i = 0; i < bl + el; i++) {
        if (i == bl) out[n++] = '.';
        uint8_t c = de->name[i < bl ? i : 8 + (i - bl)];
        if (i == 0 && c == 0x05) c = 0xE5;
        bool lower = i < bl ? (de->lcase & LCASE_BASE) : (de->lcase & LCASE_EXT);
        if (c >= 'A' && c <= 'Z' && lower) c = (uint8_t)(c + 32);
        if (c < 0x80) out[n++] = (char)c;
        else put_cp(out, &n, cp437_high[c - 0x80]);
    }
    out[n] = 0;
}

/* UTF-16 (up to a NUL) to UTF-8; -1 if it would not fit in NAME_MAX. */
static int utf16_to_utf8(const uint16_t *s, int len, char *out)
{
    size_t n = 0;
    for (int i = 0; i < len && s[i]; i++) {
        uint32_t cp = s[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < len && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            i++;
        }
        if (put_cp(out, &n, cp)) return -1;
    }
    out[n] = 0;
    return n > NAME_MAX ? -1 : 0;
}

static int utf8_to_utf16(const char *s, size_t len, uint16_t *out, int max)
{
    int n = 0;
    for (size_t i = 0; i < len;) {
        uint32_t cp;
        i += (size_t)utf8_decode((const uint8_t *)s + i, len - i, &cp);
        if (cp >= 0x10000) {
            if (n + 2 > max) return -ENAMETOOLONG;
            cp -= 0x10000;
            out[n++] = (uint16_t)(0xD800 + (cp >> 10));
            out[n++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        } else {
            if (n + 1 > max) return -ENAMETOOLONG;
            out[n++] = (uint16_t)cp;
        }
    }
    return n;
}

static int fold(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static bool name_eq(const char *a, size_t alen, const char *b)
{
    size_t i = 0;
    for (; i < alen && b[i]; i++)
        if (fold((unsigned char)a[i]) != fold((unsigned char)b[i])) return false;
    return i == alen && !b[i];
}

/* Checks a name for FAT and returns its length without trailing dots and
 * spaces, which Windows drops ("a." is "a"). */
int fat_name_check(const char *name, size_t *len)
{
    size_t n = strlen(name);
    while (n && (name[n - 1] == '.' || name[n - 1] == ' ')) n--;
    if (!n) return -EINVAL;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || strchr("\"*/:<>?\\|", c)) return -EINVAL;
    }
    *len = n;
    return 0;
}

/* ---- reading entries ---- */

struct walk {
    uint32_t idx;                   /* next entry to read */
    uint16_t lfn[20 * LFN_CHARS + 1];
    int expect;                     /* long-name parts still to come; -1: none started */
    int parts;
    uint8_t sum;
    uint32_t first;
};

/* The next file in the directory: 1 with *s and its name filled in, 0 at
 * the end, or -errno.  Skips ".", "..", deleted entries and labels. */
static int next_file(struct fat_fs *fs, struct inode *dir, struct walk *w, struct fat_slot *s, char *name,
                     bool want_dots)
{
    for (;;) {
        struct buf *b;
        uint64_t pos;
        uint32_t idx = w->idx;
        struct fat_dirent *de = ent(fs, dir, idx, false, &b, &pos);
        if (IS_ERR(de)) return PTR_ERR(de) == -ENOENT ? 0 : (int)PTR_ERR(de);
        struct fat_dirent copy = *de;
        brelse(b);
        if (copy.name[0] == DIR_END) return 0;
        w->idx++;
        if (copy.name[0] == DIR_FREE) { w->expect = -1; continue; }
        if ((copy.attr & 0x3F) == ATTR_LFN) {
            struct fat_lfn *l = (struct fat_lfn *)&copy;
            int ord = l->ord & 0x3F;
            if (l->ord & LFN_LAST) {
                if (ord < 1 || ord > 20) { w->expect = -1; continue; }
                w->expect = ord;
                w->parts = ord;
                w->sum = l->checksum;
                w->first = idx;
                w->lfn[ord * LFN_CHARS] = 0;
            } else if (w->expect < 1 || ord != w->expect || l->checksum != w->sum) {
                w->expect = -1;
                continue;
            }
            uint16_t *d = &w->lfn[(ord - 1) * LFN_CHARS];
            memcpy(d, l->name1, 10);
            memcpy(d + 5, l->name2, 12);
            memcpy(d + 11, l->name3, 4);
            w->expect = ord - 1;
            continue;
        }
        bool have_lfn = w->expect == 0 && lfn_checksum(copy.name) == w->sum;
        uint32_t first = have_lfn ? w->first : idx;
        w->expect = -1;
        if (copy.attr & ATTR_VOLUME) continue;
        if (is_dot(&copy) && !want_dots) continue;
        s->first = first;
        s->index = idx;
        s->ipos = pos;
        s->de = copy;
        if (name) {
            if (!have_lfn || utf16_to_utf8(w->lfn, w->parts * LFN_CHARS, name) || !name[0])
                short_to_utf8(&copy, name);
        }
        return 1;
    }
}

static void walk_start(struct walk *w, uint32_t idx)
{
    w->idx = idx;
    w->expect = -1;
}

int fat_dir_lookup(struct fat_fs *fs, struct inode *dir, const char *name, struct fat_slot *out)
{
    size_t len;
    if (fat_name_check(name, &len)) return -ENOENT;
    struct walk *w = kmalloc(sizeof *w + NAMEBUF * 2);
    if (!w) return -ENOMEM;
    char *got = (char *)(w + 1), *sn = got + NAMEBUF;
    walk_start(w, 0);
    int r;
    while ((r = next_file(fs, dir, w, out, got, false)) == 1) {
        if (name_eq(name, len, got)) break;
        short_to_utf8(&out->de, sn);
        if (name_eq(name, len, sn)) break;
    }
    kfree(w);
    return r == 1 ? 0 : r ? r : -ENOENT;
}

int fat_dir_empty(struct fat_fs *fs, struct inode *dir)
{
    struct walk w;
    struct fat_slot s;
    walk_start(&w, 0);
    int r = next_file(fs, dir, &w, &s, NULL, false);
    return r < 0 ? r : !r;
}

int fat_dir_count_subdirs(struct fat_fs *fs, struct inode *dir)
{
    struct walk w;
    struct fat_slot s;
    int n = 0, r;
    walk_start(&w, 0);
    while ((r = next_file(fs, dir, &w, &s, NULL, false)) == 1)
        if (s.de.attr & ATTR_DIR) n++;
    return r < 0 ? r : n;
}

int fat_dir_set_parent(struct fat_fs *fs, struct inode *dir, uint32_t parent_start)
{
    struct buf *b;
    struct fat_dirent *de = ent(fs, dir, 1, false, &b, NULL);
    if (IS_ERR(de)) return (int)PTR_ERR(de);
    if (de->name[0] == '.' && de->name[1] == '.') {
        de->start_lo = (uint16_t)parent_start;
        de->start_hi = fs->bits == 32 ? (uint16_t)(parent_start >> 16) : 0;
        fat_dirty(fs, b, de, 32);
    }
    brelse(b);
    return 0;
}

int64_t fat_dir_getdents(struct fat_fs *fs, struct inode *dir, uint64_t *pos, void *buf, uint64_t len)
{
    uint64_t used = 0;
    while (*pos < 2) {
        size_t n = dirent_emit((uint8_t *)buf + used, len - used, *pos ? FAT_ROOT_INO : dir->ino, (int64_t)*pos + 1,
                               DT_DIR, *pos ? ".." : ".");
        if (!n) return used ? (int64_t)used : -EINVAL;
        used += n;
        (*pos)++;
    }
    struct walk *w = kmalloc(sizeof *w + NAMEBUF);
    if (!w) return used ? (int64_t)used : -ENOMEM;
    char *name = (char *)(w + 1);
    walk_start(w, *pos > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(*pos - 2));
    struct fat_slot s;
    int r;
    int64_t err = 0;
    while ((r = next_file(fs, dir, w, &s, name, false)) == 1) {
        int e = 0;
        struct inode *ino = fat_iget(fs, s.ipos, &s.de, &e);
        if (!ino) { err = e; break; }
        uint64_t inum = ino->ino;
        inode_put(ino);
        size_t n = dirent_emit((uint8_t *)buf + used, len - used, inum, (int64_t)w->idx + 2,
                               (s.de.attr & ATTR_DIR) ? DT_DIR : DT_REG, name);
        if (!n) break;
        used += n;
        *pos = (uint64_t)w->idx + 2;
    }
    if (r < 0) err = r;
    if (r == 0) *pos = (uint64_t)w->idx + 2;
    kfree(w);
    if (used) return (int64_t)used;
    return err;
}

/* ---- adding and removing entries ---- */

static bool short_char(uint32_t c)
{
    if (c >= 'A' && c <= 'Z') return true;
    if (c >= '0' && c <= '9') return true;
    return c < 0x80 && c > 0x20 && strchr("!#$%&'()-@^_`{}~", (int)c);
}

/* If the name fits 8.3 exactly (one case per part), its short form. */
static bool exact_83(const char *name, size_t len, uint8_t out[11], uint8_t *lcase)
{
    memset(out, ' ', 11);
    *lcase = 0;
    const char *dot = NULL;
    for (size_t i = 0; i < len; i++)
        if (name[i] == '.') {
            if (dot) return false;
            dot = name + i;
        }
    size_t bl = dot ? (size_t)(dot - name) : len, el = dot ? len - bl - 1 : 0;
    if (bl < 1 || bl > 8 || el > 3 || (dot && el == 0)) return false;
    for (int part = 0; part < 2; part++) {
        const char *p = part ? dot + 1 : name;
        size_t n = part ? el : bl;
        bool up = false, low = false;
        for (size_t i = 0; i < n; i++) {
            unsigned char c = (unsigned char)p[i];
            if (c >= 'a' && c <= 'z') { low = true; c = (unsigned char)(c - 32); }
            else if (c >= 'A' && c <= 'Z') up = true;
            if (!short_char(c)) return false;
            out[(part ? 8 : 0) + i] = c;
        }
        if (up && low) return false;
        if (low) *lcase |= part ? LCASE_EXT : LCASE_BASE;
    }
    if (out[0] == 0xE5) out[0] = 0x05;
    return true;
}

/* The basis for a generated alias (Microsoft's algorithm): upper case,
 * no spaces or extra dots, other characters as '_'. */
static void alias_basis(const uint16_t *u, int n, char base[9], int *blen, char ext[4], int *elen)
{
    int last_dot = -1;
    for (int i = 0; i < n; i++)
        if (u[i] == '.') last_dot = i;
    if (last_dot == 0) last_dot = -1;               /* ".profile": all base */
    *blen = *elen = 0;
    for (int i = 0; i < n && *blen < 8; i++) {
        if (i == last_dot) break;
        uint32_t c = u[i];
        if (c == ' ' || c == '.') continue;
        if (c >= 'a' && c <= 'z') c -= 32;
        base[(*blen)++] = short_char(c) ? (char)c : '_';
    }
    if (last_dot >= 0)
        for (int i = last_dot + 1; i < n && *elen < 3; i++) {
            uint32_t c = u[i];
            if (c == ' ' || c == '.') continue;
            if (c >= 'a' && c <= 'z') c -= 32;
            ext[(*elen)++] = short_char(c) ? (char)c : '_';
        }
    if (*blen == 0) base[(*blen)++] = '_';
}

static void make_alias(const char *base, int blen, const char *ext, int elen, const char *tail, uint8_t out[11])
{
    memset(out, ' ', 11);
    int tl = (int)strlen(tail), keep = MIN(blen, 8 - tl);
    memcpy(out, base, (size_t)keep);
    memcpy(out + keep, tail, (size_t)tl);
    memcpy(out + 8, ext, (size_t)elen);
}

#define CANDIDATES 13

static int pick_alias(struct fat_fs *fs, struct inode *dir, const uint16_t *u, int n, uint8_t out[11])
{
    char base[9], ext[4];
    int blen, elen;
    alias_basis(u, n, base, &blen, ext, &elen);
    uint8_t cand[CANDIDATES][11];
    uint16_t h = 0;
    for (int i = 0; i < n; i++) h = (uint16_t)((h * 37u + u[i]) ^ (h >> 11));
    for (int i = 0; i < CANDIDATES; i++) {
        char tail[12];
        if (i < 4) {
            tail[0] = '~'; tail[1] = (char)('1' + i); tail[2] = 0;
            make_alias(base, blen, ext, elen, tail, cand[i]);
        } else {
            static const char hex[] = "0123456789ABCDEF";
            char b2[9];
            int l2 = MIN(blen, 2);
            memcpy(b2, base, (size_t)l2);
            for (int k = 0; k < 4; k++) b2[l2 + k] = hex[(h >> (12 - 4 * k)) & 15];
            tail[0] = '~'; tail[1] = (char)('1' + (i - 4)); tail[2] = 0;
            make_alias(b2, l2 + 4, ext, elen, tail, cand[i]);
        }
    }
    bool used[CANDIDATES] = { 0 };
    for (int round = 0; round < 64; round++) {
        struct walk w;
        struct fat_slot s;
        int r;
        walk_start(&w, 0);
        while ((r = next_file(fs, dir, &w, &s, NULL, true)) == 1)
            for (int i = 0; i < CANDIDATES; i++)
                if (!memcmp(s.de.name, cand[i], 11)) used[i] = true;
        if (r < 0) return r;
        for (int i = 0; i < CANDIDATES; i++)
            if (!used[i]) {
                memcpy(out, cand[i], 11);
                return 0;
            }
        /* All taken: another hash. */
        h = (uint16_t)(h * 31 + 7 + round);
        for (int i = 4; i < CANDIDATES; i++) {
            static const char hex[] = "0123456789ABCDEF";
            for (int k = 0; k < 4; k++) cand[i][MIN(blen, 2) + k] = (uint8_t)hex[(h >> (12 - 4 * k)) & 15];
            used[i] = false;
        }
    }
    return -ENOSPC;
}

/* `count` free entries in a row: their first index. */
static int find_free(struct fat_fs *fs, struct inode *dir, int count, uint32_t *at)
{
    uint32_t run = 0, start = 0;
    for (uint32_t idx = 0;; idx++) {
        struct buf *b;
        struct fat_dirent *de = ent(fs, dir, idx, true, &b, NULL);
        if (IS_ERR(de)) return (int)PTR_ERR(de);
        uint8_t c = de->name[0];
        brelse(b);
        if (c == DIR_FREE || c == DIR_END) {
            if (!run) start = idx;
            if (++run == (uint32_t)count) { *at = start; return 0; }
            if (c == DIR_END) {
                /* Everything after the end mark is free: grow the directory if needed. */
                uint32_t last = start + (uint32_t)count - 1;
                struct fat_dirent *e2 = ent(fs, dir, last, true, &b, NULL);
                if (IS_ERR(e2)) return (int)PTR_ERR(e2);
                brelse(b);
                *at = start;
                return 0;
            }
        } else {
            run = 0;
        }
    }
}

int fat_dir_add(struct fat_fs *fs, struct inode *dir, const char *name, struct fat_dirent *de, uint64_t *ipos)
{
    size_t len;
    int r = fat_name_check(name, &len);
    if (r) return r;
    uint16_t *u = kmalloc(sizeof(uint16_t) * (FAT_NAME_MAX + 1 + LFN_CHARS));
    if (!u) return -ENOMEM;
    int n = utf8_to_utf16(name, len, u, FAT_NAME_MAX);
    if (n < 0) { kfree(u); return n; }
    int parts = 0;
    uint8_t lcase = 0;
    if (exact_83(name, len, de->name, &lcase)) {
        struct fat_slot s;
        /* Someone else's alias may already be this name. */
        struct walk w;
        walk_start(&w, 0);
        bool clash = false;
        while ((r = next_file(fs, dir, &w, &s, NULL, true)) == 1)
            if (!memcmp(s.de.name, de->name, 11)) clash = true;
        if (r < 0) { kfree(u); return r; }
        if (!clash) {
            de->lcase = lcase;
            goto place;
        }
    }
    de->lcase = 0;
    if ((r = pick_alias(fs, dir, u, n, de->name))) { kfree(u); return r; }
    parts = (n + LFN_CHARS - 1) / LFN_CHARS;
place:;
    uint32_t at;
    if ((r = find_free(fs, dir, parts + 1, &at))) { kfree(u); return r; }
    if (parts) {
        for (int i = n; i < parts * LFN_CHARS; i++) u[i] = i == n ? 0 : 0xFFFF;
        uint8_t sum = lfn_checksum(de->name);
        for (int k = 0; k < parts; k++) {
            int ord = parts - k;
            struct buf *b;
            struct fat_lfn *l = (struct fat_lfn *)ent(fs, dir, at + (uint32_t)k, true, &b, NULL);
            if (IS_ERR(l)) { kfree(u); return (int)PTR_ERR(l); }
            memset(l, 0, sizeof *l);
            l->ord = (uint8_t)(ord | (k == 0 ? LFN_LAST : 0));
            l->attr = ATTR_LFN;
            l->checksum = sum;
            const uint16_t *src = u + (ord - 1) * LFN_CHARS;
            memcpy(l->name1, src, 10);
            memcpy(l->name2, src + 5, 12);
            memcpy(l->name3, src + 11, 4);
            fat_dirty(fs, b, l, 32);
            brelse(b);
        }
    }
    kfree(u);
    struct buf *b;
    uint64_t pos;
    struct fat_dirent *d = ent(fs, dir, at + (uint32_t)parts, true, &b, &pos);
    if (IS_ERR(d)) return (int)PTR_ERR(d);
    *d = *de;
    fat_dirty(fs, b, d, 32);
    brelse(b);
    *ipos = pos;
    return 0;
}

int fat_dir_remove(struct fat_fs *fs, struct inode *dir, const struct fat_slot *s)
{
    for (uint32_t i = s->first; i <= s->index; i++) {
        struct buf *b;
        struct fat_dirent *de = ent(fs, dir, i, false, &b, NULL);
        if (IS_ERR(de)) return (int)PTR_ERR(de);
        de->name[0] = DIR_FREE;
        fat_dirty(fs, b, de, 32);
        brelse(b);
    }
    return 0;
}

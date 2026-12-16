/*
 * dir.c: exFAT directories: entry sets, names, the up-case table, and
 * the special entries of the root directory.
 *
 * Every entry is 32 bytes; its type's top bit says whether it is in use
 * (a deleted entry keeps its type with the bit cleared) and 0x00 ends the
 * directory.  A file is a File entry, a Stream Extension and its name
 * entries, all covered by one checksum; a set whose checksum is wrong is
 * reported and skipped, and the volume goes read-only.
 *
 * Names are UTF-16 and compare through the volume's up-case table, which
 * is kept compressed on the disk (0xFFFF and a count stand for a run of
 * characters that map to themselves).  The Stream Extension keeps a hash
 * of the up-cased name so that a lookup can skip most sets.
 *
 * Offsets in a directory (what lseek and getdents see) are entry indexes
 * plus 2: 0 and 1 are "." and "..", which exFAT does not store.
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"

#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <lib/string.h>
#include <lib/utf8.h>

#define NAMEBUF 1024
#define EX_DIR_MAX (256u << 20)         /* the specification's limit on a directory */

/* ---- names ---- */

uint16_t ex_upcase(struct exfat_fs *fs, uint16_t c)
{
    if (fs->upcase) return fs->upcase[c];
    return c >= 'a' && c <= 'z' ? (uint16_t)(c - 32) : c;
}

uint16_t ex_name_hash(struct exfat_fs *fs, const uint16_t *name, int len)
{
    uint16_t h = 0;
    for (int i = 0; i < len; i++) {
        uint16_t c = ex_upcase(fs, name[i]);
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c & 0xFF));
        h = (uint16_t)(((h & 1) ? 0x8000 : 0) + (h >> 1) + (c >> 8));
    }
    return h;
}

uint16_t ex_set_checksum(const uint8_t *entries, int n)
{
    uint16_t c = 0;
    for (int i = 0; i < n * 32; i++) {
        if (i == 2 || i == 3) continue;
        c = (uint16_t)(((c & 1) ? 0x8000 : 0) + (c >> 1) + entries[i]);
    }
    return c;
}

static int put_cp(char *out, size_t *n, uint32_t cp)
{
    char tmp[4];
    int k = utf8_encode(cp, tmp);
    if (*n + (size_t)k >= NAMEBUF) return -1;
    memcpy(out + *n, tmp, (size_t)k);
    *n += (size_t)k;
    return 0;
}

/* UTF-16 to UTF-8; -1 if it would not fit in NAME_MAX bytes. */
static int utf16_to_utf8(const uint16_t *s, int len, char *out)
{
    size_t n = 0;
    for (int i = 0; i < len; i++) {
        uint32_t cp = s[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < len && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (s[i + 1] - 0xDC00);
            i++;
        }
        if (put_cp(out, &n, cp)) return -1;
    }
    out[n] = 0;
    return n > NAME_MAX || !n ? -1 : 0;
}

/* Checks a name for exFAT and converts it; trailing dots are dropped, as
 * Windows and Linux do ("a." is "a"). */
int ex_name_to_utf16(const char *name, uint16_t *out, int *len)
{
    size_t n = strlen(name);
    while (n && name[n - 1] == '.') n--;
    if (!n) return -EINVAL;
    int k = 0;
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || strchr("\"*/:<>?\\|", c)) return -EINVAL;
        uint32_t cp;
        i += (size_t)utf8_decode((const uint8_t *)name + i, n - i, &cp);
        if (cp >= 0x10000) {
            if (k + 2 > EX_NAME_MAX) return -ENAMETOOLONG;
            cp -= 0x10000;
            out[k++] = (uint16_t)(0xD800 + (cp >> 10));
            out[k++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        } else {
            if (k + 1 > EX_NAME_MAX) return -ENAMETOOLONG;
            out[k++] = (uint16_t)cp;
        }
    }
    *len = k;
    return 0;
}

static bool names_eq(struct exfat_fs *fs, const uint16_t *a, const uint16_t *b, int len)
{
    for (int i = 0; i < len; i++)
        if (ex_upcase(fs, a[i]) != ex_upcase(fs, b[i])) return false;
    return true;
}

/* ---- entries ---- */

int ex_dir_entry_pos(struct exfat_fs *fs, struct inode *dir, uint32_t idx, bool grow, uint64_t *pos)
{
    uint64_t off = (uint64_t)idx * 32;
    uint32_t cs = fs->cluster_size, cidx = (uint32_t)(off / cs);
    if (off >= dir->size) {
        if (!grow) return -ENOENT;
        if (off >= EX_DIR_MAX) return -ENOSPC;
    }
    uint32_t c;
    int r = ex_bmap(fs, dir, cidx, off >= dir->size, &c);
    if (r) return r;
    if (!c) {
        ex_error(fs, "a directory is shorter than its size, at byte", off);
        return -EIO;
    }
    if (off >= dir->size) {
        dir->size = ((uint64_t)cidx + 1) * cs;
        dir->blocks = dir->size / 512;
        EXII(dir)->valid = dir->size;
        if ((r = ex_write_inode(fs, dir))) return r;
    }
    *pos = ex_cluster_pos(fs, c) + off % cs;
    return 0;
}

static int read_entry(struct exfat_fs *fs, struct inode *dir, uint32_t idx, uint8_t e[32], uint64_t *pos)
{
    uint64_t p;
    int r = ex_dir_entry_pos(fs, dir, idx, false, &p);
    if (r) return r;
    struct buf *b;
    uint8_t *d = ex_map(fs, p, true, &b);
    if (!d) return -EIO;
    memcpy(e, d, 32);
    brelse(b);
    if (pos) *pos = p;
    return 0;
}

/* The next primary entry in use, from *idx on: 1 with its type, and for a
 * File entry its whole set in *s (other types: the raw entry in s->file);
 * 0 at the end of the directory; or -errno.  Damaged sets are reported
 * and skipped. */
static int next_entry(struct exfat_fs *fs, struct inode *dir, uint32_t *idx, struct ex_set *s, uint8_t *type)
{
    for (;;) {
        uint8_t e[32];
        uint64_t pos;
        uint32_t i = *idx;
        int r = read_entry(fs, dir, i, e, &pos);
        if (r) return r == -ENOENT ? 0 : r;
        if (e[0] == EX_END) return 0;
        (*idx)++;
        if (!(e[0] & EX_INUSE) || (e[0] & 0x40)) continue;     /* free, or a stray secondary */
        if (e[0] != EX_FILE) {
            if (e[0] >= 0xA0 && e[0] <= 0xBF) *idx += e[1];   /* benign primary: skip its secondaries */
            memcpy(&s->file, e, 32);
            s->index = i;
            s->n = 1;
            s->pos[0] = pos;
            *type = e[0];
            return 1;
        }
        int n = e[1] + 1;
        if (n < 3 || n > EX_SET_MAX) {
            ex_error(fs, "a file's entry set has a bad length, at byte", pos);
            continue;
        }
        uint8_t raw[EX_SET_MAX * 32];
        memcpy(raw, e, 32);
        s->pos[0] = pos;
        bool bad = false;
        for (int k = 1; k < n; k++) {
            r = read_entry(fs, dir, i + (uint32_t)k, raw + k * 32, &s->pos[k]);
            if (r) return r == -ENOENT ? 0 : r;
            uint8_t t = raw[k * 32];
            if ((k == 1 && t != EX_STREAM) || (k > 1 && (t & 0xC0) != 0xC0)) { bad = true; break; }
        }
        if (bad) {
            ex_error(fs, "a file's entry set is incomplete, at byte", pos);
            continue;
        }
        uint16_t want = (uint16_t)(raw[2] | raw[3] << 8);
        if (ex_set_checksum(raw, n) != want) {
            ex_error(fs, "a file's entry set has a bad checksum, at byte", pos);
            *idx = i + 1;
            continue;
        }
        memcpy(&s->file, raw, 32);
        memcpy(&s->stream, raw + 32, 32);
        int len = s->stream.name_len, parts = (len + 14) / 15;
        if (len < 1 || parts > n - 2) {
            ex_error(fs, "a file's name is longer than its entries, at byte", pos);
            *idx = i + (uint32_t)n;
            continue;
        }
        for (int k = 0; k < parts; k++) {
            const struct ex_name *nm = (const struct ex_name *)(raw + (2 + k) * 32);
            if (nm->type != EX_NAME) { bad = true; break; }
            memcpy(s->name + k * 15, nm->name, 30);
        }
        if (bad) {
            ex_error(fs, "a file's name entries are missing, at byte", pos);
            *idx = i + (uint32_t)n;
            continue;
        }
        s->name[len] = 0;
        s->n = (uint8_t)n;
        s->index = i;
        *idx = i + (uint32_t)n;
        *type = EX_FILE;
        return 1;
    }
}

/* The next file: 1 with *s, 0 at the end, or -errno. */
static int next_file(struct exfat_fs *fs, struct inode *dir, uint32_t *idx, struct ex_set *s)
{
    uint8_t type;
    int r;
    while ((r = next_entry(fs, dir, idx, s, &type)) == 1)
        if (type == EX_FILE) return 1;
    return r;
}

int ex_dir_lookup(struct exfat_fs *fs, struct inode *dir, const char *name, struct ex_set *out)
{
    uint16_t *want = kmalloc(sizeof(uint16_t) * (EX_NAME_MAX + 1));
    if (!want) return -ENOMEM;
    int len, r = ex_name_to_utf16(name, want, &len);
    if (r) { kfree(want); return r == -ENAMETOOLONG ? r : -ENOENT; }
    uint16_t hash = ex_name_hash(fs, want, len);
    uint32_t idx = 0;
    while ((r = next_file(fs, dir, &idx, out)) == 1) {
        if (out->stream.name_len != len) continue;
        if (fs->upcase && out->stream.name_hash != hash) continue;
        if (names_eq(fs, out->name, want, len)) break;
    }
    kfree(want);
    return r == 1 ? 0 : r ? r : -ENOENT;
}

int ex_dir_empty(struct exfat_fs *fs, struct inode *dir)
{
    struct ex_set *s = kmalloc(sizeof *s);
    if (!s) return -ENOMEM;
    uint32_t idx = 0;
    int r = next_file(fs, dir, &idx, s);
    kfree(s);
    return r < 0 ? r : !r;
}

int ex_dir_count_subdirs(struct exfat_fs *fs, struct inode *dir)
{
    struct ex_set *s = kmalloc(sizeof *s);
    if (!s) return -ENOMEM;
    uint32_t idx = 0;
    int n = 0, r;
    while ((r = next_file(fs, dir, &idx, s)) == 1)
        if (s->file.attr & EX_ATTR_DIR) n++;
    kfree(s);
    return r < 0 ? r : n;
}

int64_t ex_dir_getdents(struct exfat_fs *fs, struct inode *dir, uint64_t *pos, void *buf, uint64_t len)
{
    uint64_t used = 0;
    while (*pos < 2) {
        uint64_t ino = *pos ? EXII(dir)->parent : dir->ino;
        size_t n = dirent_emit((uint8_t *)buf + used, len - used, ino, (int64_t)*pos + 1, DT_DIR,
                               *pos ? ".." : ".");
        if (!n) return used ? (int64_t)used : -EINVAL;
        used += n;
        (*pos)++;
    }
    struct ex_set *s = kmalloc(sizeof *s + NAMEBUF);
    if (!s) return used ? (int64_t)used : -ENOMEM;
    char *name = (char *)(s + 1);
    uint32_t idx = *pos - 2 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)(*pos - 2);
    int r;
    int64_t err = 0;
    while ((r = next_file(fs, dir, &idx, s)) == 1) {
        if (utf16_to_utf8(s->name, s->stream.name_len, name)) {
            *pos = (uint64_t)idx + 2;
            continue;                       /* longer than NAME_MAX bytes: not reachable here */
        }
        int e = 0;
        struct inode *ino = ex_iget(fs, s, dir->ino, &e);
        if (!ino) { err = e; break; }
        uint64_t inum = ino->ino;
        inode_put(ino);
        size_t n = dirent_emit((uint8_t *)buf + used, len - used, inum, (int64_t)idx + 2,
                               (s->file.attr & EX_ATTR_DIR) ? DT_DIR : DT_REG, name);
        if (!n) break;
        used += n;
        *pos = (uint64_t)idx + 2;
    }
    if (r < 0) err = r;
    if (r == 0) *pos = (uint64_t)idx + 2;
    kfree(s);
    if (used) return (int64_t)used;
    return err;
}

/* ---- adding and removing ---- */

/* `count` free entries in a row (growing the directory if needed): their
 * first index. */
static int find_free(struct exfat_fs *fs, struct inode *dir, int count, uint32_t *at)
{
    uint32_t run = 0, start = 0;
    for (uint32_t idx = 0;; idx++) {
        uint64_t pos;
        int r = ex_dir_entry_pos(fs, dir, idx, true, &pos);
        if (r) return r;
        struct buf *b;
        uint8_t *d = ex_map(fs, pos, true, &b);
        if (!d) return -EIO;
        uint8_t t = d[0];
        brelse(b);
        if (t == EX_END || !(t & EX_INUSE)) {
            if (!run) start = idx;
            if (++run == (uint32_t)count) { *at = start; return 0; }
            if (t == EX_END) {
                /* Everything after the end is free: make sure the directory reaches far enough. */
                r = ex_dir_entry_pos(fs, dir, start + (uint32_t)count - 1, true, &pos);
                if (r) return r;
                *at = start;
                return 0;
            }
        } else {
            run = 0;
        }
    }
}

int ex_dir_add(struct exfat_fs *fs, struct inode *dir, const char *name, struct ex_set *s)
{
    int len, r = ex_name_to_utf16(name, s->name, &len);
    if (r) return r;
    int parts = (len + 14) / 15, n = 2 + parts;
    uint32_t at;
    if ((r = find_free(fs, dir, n, &at))) return r;
    uint8_t raw[EX_SET_MAX * 32];
    memset(raw, 0, sizeof raw);
    s->file.type = EX_FILE;
    s->file.secondary = (uint8_t)(n - 1);
    s->stream.type = EX_STREAM;
    s->stream.name_len = (uint8_t)len;
    s->stream.name_hash = ex_name_hash(fs, s->name, len);
    memcpy(raw, &s->file, 32);
    memcpy(raw + 32, &s->stream, 32);
    for (int k = 0; k < parts; k++) {
        struct ex_name *nm = (struct ex_name *)(raw + (2 + k) * 32);
        nm->type = EX_NAME;
        for (int j = 0; j < 15 && k * 15 + j < len; j++) nm->name[j] = s->name[k * 15 + j];
    }
    s->file.checksum = ex_set_checksum(raw, n);
    raw[2] = (uint8_t)s->file.checksum;
    raw[3] = (uint8_t)(s->file.checksum >> 8);
    for (int k = 0; k < n; k++) {
        if ((r = ex_dir_entry_pos(fs, dir, at + (uint32_t)k, true, &s->pos[k]))) return r;
        struct buf *b;
        uint8_t *d = ex_map(fs, s->pos[k], true, &b);
        if (!d) return -EIO;
        memcpy(d, raw + k * 32, 32);
        ex_dirty(fs, b, d, 32);
        brelse(b);
    }
    s->n = (uint8_t)n;
    s->index = at;
    s->name[len] = 0;
    return 0;
}

int ex_dir_remove(struct exfat_fs *fs, const uint64_t *pos, int n)
{
    for (int k = 0; k < n; k++) {
        struct buf *b;
        uint8_t *d = ex_map(fs, pos[k], true, &b);
        if (!d) return -EIO;
        d[0] &= (uint8_t)~EX_INUSE;
        ex_dirty(fs, b, d, 1);
        brelse(b);
    }
    return 0;
}

/* ---- the root's special entries ---- */

/* `bytes` of a chained system file into buf (or just its clusters into clu). */
static int read_chain(struct exfat_fs *fs, uint32_t first, uint64_t bytes, uint8_t *buf, uint32_t *clu)
{
    uint32_t c = first, cs = fs->cluster_size;
    uint64_t n = (bytes + cs - 1) / cs;
    for (uint64_t i = 0; i < n; i++) {
        if (!ex_valid(fs, c)) {
            ex_error(fs, "a system file's chain leaves the volume, at cluster", c);
            return -EIO;
        }
        if (clu) clu[i] = c;
        if (buf) {
            for (uint64_t off = 0; off < cs && i * cs + off < bytes;) {
                uint64_t p = ex_cluster_pos(fs, c) + off;
                uint64_t k = MIN(MIN((uint64_t)BC_SIZE - p % BC_SIZE, cs - off), bytes - i * cs - off);
                struct buf *b;
                uint8_t *d = ex_map(fs, p, true, &b);
                if (!d) return -EIO;
                memcpy(buf + i * cs + off, d, k);
                brelse(b);
                off += k;
            }
        }
        if (i + 1 < n) {
            uint32_t next;
            if (ex_fat_get(fs, c, &next)) return -EIO;
            if (next == EX_EOC) {
                ex_error(fs, "a system file's chain ends early, at cluster", c);
                return -EIO;
            }
            c = next;
        }
    }
    return 0;
}

static int load_upcase(struct exfat_fs *fs, uint32_t first, uint64_t bytes, uint32_t want)
{
    if (bytes < 2 || bytes > 1u << 20 || (bytes & 1)) {
        printk("exfat: %s: the up-case table has a strange size (%lu bytes)\n", fs->bd->name, (unsigned long)bytes);
        return -EINVAL;
    }
    uint8_t *raw = kmalloc(bytes);
    if (!raw) return -ENOMEM;
    int r = read_chain(fs, first, bytes, raw, NULL);
    if (r) { kfree(raw); return r; }
    uint32_t sum = 0;
    for (uint64_t i = 0; i < bytes; i++) sum = ((sum & 1) ? 0x80000000u : 0) + (sum >> 1) + raw[i];
    if (sum != want) {
        printk("exfat: %s: the up-case table's checksum is wrong; comparing names by ASCII only, read-only\n",
               fs->bd->name);
        kfree(raw);
        fs->readonly = true;
        return 0;
    }
    uint16_t *t = kmalloc(65536 * sizeof(uint16_t));
    if (!t) { kfree(raw); return -ENOMEM; }
    for (uint32_t i = 0; i < 65536; i++) t[i] = (uint16_t)i;
    uint32_t at = 0;
    for (uint64_t i = 0; i + 1 < bytes && at < 65536; i += 2) {
        uint16_t v = (uint16_t)(raw[i] | raw[i + 1] << 8);
        if (v == 0xFFFF && i + 3 < bytes) {
            at += (uint16_t)(raw[i + 2] | raw[i + 3] << 8);
            i += 2;
        } else {
            t[at++] = v;
        }
    }
    kfree(raw);
    fs->upcase = t;
    return 0;
}

int ex_dir_scan_root(struct exfat_fs *fs)
{
    struct inode *root = fs->sb->root;
    struct ex_set *s = kmalloc(sizeof *s);
    if (!s) return -ENOMEM;
    uint32_t idx = 0;
    uint8_t type;
    int r;
    bool have_bitmap = false, have_upcase = false;
    uint32_t which = (fs->vol_flags & 1);
    while ((r = next_entry(fs, root, &idx, s, &type)) == 1) {
        const uint8_t *e = (const uint8_t *)&s->file;
        uint32_t first = e[20] | e[21] << 8 | e[22] << 16 | (uint32_t)e[23] << 24;
        uint64_t len = 0;
        for (int k = 7; k >= 0; k--) len = len << 8 | e[24 + k];
        if (type == EX_BITMAP && !have_bitmap && (e[1] & 1) == which) {
            uint64_t need = (fs->clusters + 7) / 8;
            if (len < need) {
                printk("exfat: %s: the allocation bitmap is too short\n", fs->bd->name);
                r = -EINVAL;
                break;
            }
            fs->bitmap_n = (uint32_t)((need + fs->cluster_size - 1) / fs->cluster_size);
            fs->bitmap = kmalloc(sizeof(uint32_t) * fs->bitmap_n);
            if (!fs->bitmap) { r = -ENOMEM; break; }
            if ((r = read_chain(fs, first, need, NULL, fs->bitmap))) break;
            have_bitmap = true;
        } else if (type == EX_UPCASE && !have_upcase) {
            uint32_t sum = e[4] | e[5] << 8 | e[6] << 16 | (uint32_t)e[7] << 24;
            if ((r = load_upcase(fs, first, len, sum))) break;
            have_upcase = true;
        } else if (type == EX_LABEL) {
            uint16_t u[11];
            int n = MIN(e[1], 11);
            memcpy(u, e + 2, (size_t)n * 2);
            char *tmp = kmalloc(NAMEBUF);
            if (tmp) {
                if (n && !utf16_to_utf8(u, n, tmp)) strlcpy(fs->label, tmp, sizeof fs->label);
                kfree(tmp);
            }
        }
    }
    kfree(s);
    if (r < 0) return r;
    if (!have_bitmap || !have_upcase) {
        printk("exfat: %s: the root directory has no %s\n", fs->bd->name,
               have_bitmap ? "up-case table" : "allocation bitmap");
        return -EINVAL;
    }
    return 0;
}

/*
 * fat32.c: write a small FAT32 file system image (see fat32.h).
 *
 * The host may have no mkfs.fat or mtools, so this writes the format
 * itself: 512-byte sectors, one sector per cluster (FAT32 wants at least
 * 65525 clusters, which 32 MiB already has), two FATs, the FSInfo sector
 * and the backup boot sector at 6, as Microsoft's specification lays
 * out.  Names must already be 8.3 and upper case (BOOTX64.EFI,
 * DITTO.BIN): with those no long-name entries are needed, and every
 * firmware reads them.  Every timestamp is the same fixed one, so the
 * image is reproducible.
 *
 * SPDX-License-Identifier: MIT
 */
#include "fat32.h"
#include "tool.h"

#include <stdlib.h>
#include <string.h>

#define SECTOR 512
#define RESERVED 32
#define NFATS 2
#define EOC 0x0FFFFFFFu
/* 2026-01-01 00:00:00 in FAT's packed form */
#define FAT_DATE (((2026 - 1980) << 9) | (1 << 5) | 1)
#define FAT_TIME 0

/* the tree of folders and files, children sorted by name */
struct node {
    char *name;
    const struct fat32_file *file;      /* NULL for a folder */
    struct node **kids;
    size_t nkids;
    uint32_t cluster;
};

static uint8_t *img;
static uint32_t *fat;
static uint32_t clusters, data0, nxt;

static void short_name(const char *name, uint8_t out[11])
{
    static const char ok[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-~!#$%&'()@^`{}";
    const char *dot = strchr(name, '.');
    size_t blen = dot ? (size_t)(dot - name) : strlen(name);
    const char *ext = dot ? dot + 1 : "";
    if (blen < 1 || blen > 8 || strlen(ext) > 3) die("'%s' is not an upper-case 8.3 name", name);
    for (const char *p = name; *p; p++) {
        if (p == dot) continue;
        if (*p >= 'a' && *p <= 'z') die("'%s' is not an upper-case 8.3 name", name);
        if (!strchr(ok, *p) || !*p) die("'%s' has characters 8.3 names cannot hold", name);
    }
    memset(out, ' ', 11);
    memcpy(out, name, blen);
    memcpy(out + 8, ext, strlen(ext));
}

static void dir_entry(uint8_t *e, const uint8_t name11[11], uint8_t attr, uint32_t cluster, uint32_t size)
{
    memset(e, 0, 32);
    memcpy(e, name11, 11);
    e[11] = attr;
    put16(e + 14, FAT_TIME), put16(e + 16, FAT_DATE), put16(e + 18, FAT_DATE);
    put16(e + 20, cluster >> 16), put16(e + 22, FAT_TIME), put16(e + 24, FAT_DATE);
    put16(e + 26, cluster & 0xFFFF), put32(e + 28, size);
}

static uint32_t alloc(size_t nbytes)
{
    uint32_t n = nbytes ? (nbytes + SECTOR - 1) / SECTOR : 1;
    uint32_t first = nxt;
    if ((uint64_t)first + n > clusters + 2) die("the files do not fit");
    for (uint32_t c = first; c < first + n - 1; c++) fat[c] = c + 1;
    fat[first + n - 1] = EOC;
    nxt += n;
    return first;
}

static void put(uint32_t cluster, const void *data, size_t len)
{
    memcpy(img + (size_t)(data0 + cluster - 2) * SECTOR, data, len);
}

static int by_name(const void *a, const void *b)
{
    return strcmp((*(struct node *const *)a)->name, (*(struct node *const *)b)->name);
}

static struct node *child(struct node *d, const char *name, size_t len)
{
    for (size_t i = 0; i < d->nkids; i++)
        if (strlen(d->kids[i]->name) == len && !memcmp(d->kids[i]->name, name, len)) return d->kids[i];
    struct node *n = xcalloc(1, sizeof *n);
    n->name = xstrndup(name, len);
    d->kids = xrealloc(d->kids, (d->nkids + 1) * sizeof *d->kids);
    d->kids[d->nkids++] = n;
    return n;
}

static void label11(const char *label, uint8_t out[11])
{
    memset(out, ' ', 11);
    for (size_t i = 0; i < 11 && label[i]; i++)
        out[i] = label[i] >= 'a' && label[i] <= 'z' ? label[i] - 32 : label[i];
}

/* Write folder d, whose own cluster is `cluster` (2 for the root), after
   giving every entry in it its clusters; then the folders in it. */
static void fill(struct node *d, uint32_t cluster, uint32_t parent, size_t reserved_bytes, const char *label)
{
    size_t n = 0;
    uint8_t *blob = xcalloc(d->nkids + 3, 32), name11[11];
    if (cluster != 2) {
        dir_entry(blob + 32 * n++, (const uint8_t *)".          ", 0x10, cluster, 0);
        dir_entry(blob + 32 * n++, (const uint8_t *)"..         ", 0x10, parent == 2 ? 0 : parent, 0);
    } else {
        label11(label, name11);
        dir_entry(blob + 32 * n++, name11, 0x08, 0, 0);
    }
    for (size_t i = 0; i < d->nkids; i++) {
        struct node *k = d->kids[i];
        short_name(k->name, name11);
        if (!k->file) {
            /* size its cluster run by its entries: 32 bytes each, plus . and .. */
            k->cluster = alloc((k->nkids + 2 + 1) * 32);
            dir_entry(blob + 32 * n++, name11, 0x10, k->cluster, 0);
        } else {
            uint32_t c = k->file->size ? alloc(k->file->size) : 0;
            if (k->file->size) put(c, k->file->data, k->file->size);
            dir_entry(blob + 32 * n++, name11, 0x20, c, k->file->size);
        }
    }
    if (n * 32 + 32 > reserved_bytes) die("a folder outgrew its clusters");
    put(cluster, blob, n * 32);
    free(blob);
    for (size_t i = 0; i < d->nkids; i++) {
        struct node *k = d->kids[i];
        if (!k->file) fill(k, k->cluster, cluster, (k->nkids + 3) * 32 / SECTOR * SECTOR + SECTOR, label);
    }
}

static void sort_tree(struct node *d)
{
    qsort(d->kids, d->nkids, sizeof *d->kids, by_name);
    for (size_t i = 0; i < d->nkids; i++)
        if (!d->kids[i]->file) sort_tree(d->kids[i]);
}

uint8_t *make_fat32(size_t size, const struct fat32_file *files, size_t nfiles, const char *label, uint32_t hidden,
                    uint32_t volume_id)
{
    uint32_t total = size / SECTOR;
    /* FAT size: clusters = total - reserved - nfats*fatsz, fatsz = ceil((clusters+2)*4/SECTOR) */
    uint32_t fatsz = 1;
    int64_t cl;
    for (;;) {
        cl = (int64_t)total - RESERVED - NFATS * (int64_t)fatsz;
        int64_t need = ((cl + 2) * 4 + SECTOR - 1) / SECTOR;
        if (need <= fatsz) break;
        fatsz = need;
    }
    if (cl < 65525) die("%zu bytes is too small for FAT32 (%lld clusters)", size, (long long)cl);
    clusters = cl;
    data0 = RESERVED + NFATS * fatsz;   /* first sector of cluster 2 */
    fat = xcalloc(clusters + 2, sizeof *fat);
    fat[0] = 0x0FFFFFF8;
    fat[1] = EOC;
    img = xcalloc(size, 1);
    nxt = 2;

    struct node root = {0};
    for (size_t i = 0; i < nfiles; i++) {
        const char *p = files[i].path;
        while (*p == '/') p++;
        struct node *d = &root;
        for (const char *slash; (slash = strchr(p, '/')); p = slash + 1) {
            d = child(d, p, slash - p);
            if (d->file) die("%.*s is both a file and a folder", (int)(slash - p), p);
        }
        struct node *f = child(d, p, strlen(p));
        if (f->nkids) die("%s is both a file and a folder", p);
        f->file = &files[i];
    }
    sort_tree(&root);

    size_t root_entries = root.nkids + 2;
    if (alloc(root_entries * 32) != 2) die("the root is not cluster 2");
    fill(&root, 2, 0, (root_entries * 32 + SECTOR - 1) / SECTOR * SECTOR, label);

    uint32_t used = nxt - 2;
    /* the boot sector */
    uint8_t bs[SECTOR] = {0}, l11[11];
    memcpy(bs, "\xEB\x58\x90" "DITTO   ", 11);
    put16(bs + 11, SECTOR), bs[13] = 1, put16(bs + 14, RESERVED), bs[16] = NFATS;
    put16(bs + 17, 0), put16(bs + 19, 0), bs[21] = 0xF8, put16(bs + 22, 0), put16(bs + 24, 63), put16(bs + 26, 255);
    put32(bs + 28, hidden), put32(bs + 32, total);
    put32(bs + 36, fatsz), put16(bs + 40, 0), put16(bs + 42, 0), put32(bs + 44, 2), put16(bs + 48, 1), put16(bs + 50, 6);
    bs[64] = 0x80, bs[65] = 0, bs[66] = 0x29, put32(bs + 67, volume_id);
    label11(label, l11);
    memcpy(bs + 71, l11, 11);
    memcpy(bs + 82, "FAT32   ", 8);
    /* no boot code: a BIOS that tries this partition gets a message and a halt */
    static const char msg[] = "This is Ditto's EFI system partition, not a BIOS boot sector.\r\n";
    uint8_t code[24];
    memset(code, 0x90, sizeof code);
    memcpy(code, "\xFA\x31\xC0\x8E\xD8\xBE", 6);        /* cli; xor ax,ax; mov ds,ax; mov si, */
    put16(code + 6, 0x7C00 + 90 + 24);
    memcpy(code + 8, "\xAC\x08\xC0\x74\x06\xB4\x0E\xCD\x10\xEB\xF5\xF4\xEB\xFD", 14);    /* print loop, hlt */
    memcpy(bs + 90, code, 24);
    memcpy(bs + 90 + 24, msg, sizeof msg);
    bs[510] = 0x55, bs[511] = 0xAA;
    memcpy(img, bs, SECTOR);
    memcpy(img + 6 * SECTOR, bs, SECTOR);
    /* FSInfo */
    uint8_t fsi[SECTOR] = {0};
    put32(fsi, 0x41615252);
    put32(fsi + 484, 0x61417272), put32(fsi + 488, clusters - used), put32(fsi + 492, nxt);
    put32(fsi + 508, 0xAA550000);
    memcpy(img + SECTOR, fsi, SECTOR);
    memcpy(img + 7 * SECTOR, fsi, SECTOR);
    /* the FATs */
    for (int i = 0; i < NFATS; i++) {
        uint8_t *t = img + (size_t)(RESERVED + i * fatsz) * SECTOR;
        for (uint32_t c = 0; c < clusters + 2; c++) put32(t + 4 * c, fat[c]);
    }
    free(fat);
    uint8_t *out = img;
    img = NULL;
    return out;
}

/* ---- a reader, for the self-check and for tests ---- */

struct reader {
    const uint8_t *img;
    uint32_t bps, spc, data0, fat_off;
    struct fat32_file *files;
    size_t n;
};

static uint8_t *read_chain(struct reader *r, uint32_t c, size_t *len)
{
    struct buf b = {0};
    size_t csize = (size_t)r->spc * r->bps;
    while (c >= 2 && c < 0x0FFFFFF8) {
        buf_add(&b, r->img + (size_t)(r->data0 + (c - 2) * r->spc) * r->bps, csize);
        c = get32(r->img + r->fat_off + 4 * (size_t)c) & 0x0FFFFFFF;
    }
    *len = b.len;
    return b.data;
}

static void walk(struct reader *r, uint32_t c, const char *prefix)
{
    size_t len;
    uint8_t *d = read_chain(r, c, &len);
    for (size_t i = 0; i + 32 <= len; i += 32) {
        const uint8_t *e = d + i;
        if (e[0] == 0) break;
        if (e[0] == 0xE5 || e[11] & 0x08 || e[0] == '.') continue;
        int bl = 8, el = 3;
        while (bl && e[bl - 1] == ' ') bl--;
        while (el && e[8 + el - 1] == ' ') el--;
        char *full = xasprintf("%s%.*s%s%.*s", prefix, bl, (const char *)e, el ? "." : "", el, (const char *)e + 8);
        uint32_t cl = (uint32_t)get16(e + 20) << 16 | get16(e + 26), size = get32(e + 28);
        if (e[11] & 0x10) {
            char *p = xasprintf("%s/", full);
            walk(r, cl, p);
            free(p);
            free(full);
        } else {
            r->files = xrealloc(r->files, (r->n + 1) * sizeof *r->files);
            uint8_t *data = NULL;
            size_t dl = 0;
            if (cl) {
                data = read_chain(r, cl, &dl);
                if (dl > size) dl = size;
            }
            r->files[r->n++] = (struct fat32_file){full, data, cl ? dl : 0};
        }
    }
    free(d);
}

struct fat32_file *read_fat32(const uint8_t *img, size_t *nfiles)
{
    struct reader r = {img, get16(img + 11), img[13], 0, 0, NULL, 0};
    uint32_t res = get16(img + 14), nfats = img[16], fatsz = get32(img + 36), rootc = get32(img + 44);
    r.data0 = res + nfats * fatsz;
    r.fat_off = res * r.bps;
    walk(&r, rootc, "");
    *nfiles = r.n;
    return r.files;
}

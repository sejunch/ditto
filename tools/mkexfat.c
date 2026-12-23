/*
 * mkexfat: makes an exFAT volume, written from Microsoft's exFAT
 * specification (2019), and fills it from a host directory.
 *
 *   mkexfat IMAGE SIZE_MB [--from DIR] [--label LABEL] [--cluster BYTES]
 *           [--chains] [--tz QUARTERS] [--vdl NAME=BYTES ...] [--percent]
 *
 * The layout is the one the specification recommends: the main and backup
 * boot regions (twelve sectors each, with the checksum sector), one FAT,
 * and the cluster heap starting with the allocation bitmap, the up-case
 * table and the root directory.
 *
 * Files and directories are stored the way Windows stores them,
 * contiguous and marked "no FAT chain", unless --chains is given; then
 * every other one is given a FAT chain through scattered clusters, so that
 * both ways, and fragmented files, are on the same volume.
 *
 *   --tz QUARTERS  writes times as local time QUARTERS * 15 minutes east
 *                  of UTC with that offset recorded (a reader must still
 *                  get the host's times back);
 *   --vdl N=B      gives the file named N a valid data length of B bytes
 *                  and fills the rest of its clusters with 0xA5: a reader
 *                  must return zeros there (the host file should hold zeros
 *                  there too, so that the two compare equal);
 *   --percent      fills in PercentInUse (otherwise 0xFF, unknown).
 *
 * The up-case table maps each character to its Unicode upper case when
 * that is one character (the C library's towupper, without the
 * characters whose full upper case is longer), compressed as the
 * specification describes.
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"

#include <dirent.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <wctype.h>

#define SECTOR 512

struct vdl {
    char *name;
    uint64_t valid;
};

static struct {
    uint64_t size, total;
    uint32_t cs, spc_shift, fat_off, fat_len, heap_off, count, root;
    bool chains, percent;
    int quarters;
    const char *label;
    uint32_t *fat;
    uint8_t *used, *img;
    uint16_t up[65536];
    unsigned nfiles;
    struct vdl vdl[16];
    int nvdl;
} v;

/* ---- the up-case table ---- */

/* characters whose full upper case (Unicode's SpecialCasing) is more than
   one character: they map to themselves */
static bool upper_is_longer(uint32_t c)
{
    static const uint16_t one[] = {0x00DF, 0x0149, 0x01F0, 0x0390, 0x03B0, 0x0587, 0x1E96, 0x1E97, 0x1E98, 0x1E99,
                                   0x1E9A, 0x1F50, 0x1F52, 0x1F54, 0x1F56, 0x1FB2, 0x1FB3, 0x1FB4, 0x1FB6, 0x1FB7,
                                   0x1FBC, 0x1FC2, 0x1FC3, 0x1FC4, 0x1FC6, 0x1FC7, 0x1FCC, 0x1FD2, 0x1FD3, 0x1FD6,
                                   0x1FD7, 0x1FE2, 0x1FE3, 0x1FE4, 0x1FE6, 0x1FE7, 0x1FF2, 0x1FF3, 0x1FF4, 0x1FF6,
                                   0x1FF7, 0x1FFC};
    if ((c >= 0x1F80 && c <= 0x1FAF) || (c >= 0xFB00 && c <= 0xFB06) || (c >= 0xFB13 && c <= 0xFB17)) return true;
    for (size_t i = 0; i < sizeof one / sizeof one[0]; i++)
        if (one[i] == c) return true;
    return false;
}

static void upcase_map(void)
{
    if (!setlocale(LC_CTYPE, "C.UTF-8") && !setlocale(LC_CTYPE, "C.utf8") && !setlocale(LC_CTYPE, "en_US.UTF-8"))
        die("no UTF-8 locale for the up-case table");
    for (uint32_t i = 0; i < 65536; i++) {
        v.up[i] = i;
        if (i >= 0xD800 && i < 0xE000) continue;
        wint_t u = towupper(i);
        if (u != i && u < 0x10000 && !upper_is_longer(i)) v.up[i] = u;
    }
}

static void compress_upcase(struct buf *out)
{
    for (uint32_t i = 0; i < 65536;) {
        uint8_t b[4];
        if (v.up[i] == i) {
            uint32_t j = i;
            while (j < 65536 && v.up[j] == j) j++;
            put16(b, 0xFFFF);
            put16(b + 2, j - i);
            buf_add(out, b, 4);
            i = j;
        } else {
            put16(b, v.up[i++]);
            buf_add(out, b, 2);
        }
    }
}

/* ---- clusters ---- */

static bool is_used(uint32_t c) { return v.used[(c - 2) / 8] >> ((c - 2) % 8) & 1; }

static void mark(uint32_t c)
{
    if (is_used(c)) die("cluster %u given out twice", c);
    v.used[(c - 2) / 8] |= 1 << ((c - 2) % 8);
}

/* n clusters: a contiguous run, or a chain through every other free one
   (the chain is written in the FAT) */
static uint32_t *alloc(uint32_t n, bool contig)
{
    uint32_t *got = xcalloc(n + 1, sizeof *got);
    if (!n) return got;
    if (contig) {
        uint32_t run = 0, start = 2;
        for (uint32_t c = 2; c < v.count + 2; c++) {
            if (is_used(c)) {
                run = 0;
                continue;
            }
            if (!run) start = c;
            if (++run == n) {
                for (uint32_t k = 0; k < n; k++) {
                    got[k] = start + k;
                    mark(start + k);
                }
                return got;
            }
        }
        fprintf(stderr, "mkexfat: volume full\n");
        exit(1);
    }
    uint32_t c = 2, k = 0;
    while (k < n) {
        if (c >= v.count + 2) {
            c = 2;
            bool all = true;
            for (uint32_t x = 2; x < v.count + 2 && all; x++) all = is_used(x);
            if (all) {
                fprintf(stderr, "mkexfat: volume full\n");
                exit(1);
            }
        }
        if (!is_used(c)) {
            mark(c);
            got[k++] = c;
            c += 2;                 /* leave a hole for someone else */
        } else {
            c++;
        }
    }
    for (uint32_t i = 0; i + 1 < n; i++) v.fat[got[i]] = got[i + 1];
    v.fat[got[n - 1]] = EXFAT_EOC;
    return got;
}

static void chain_eoc(const uint32_t *got, uint32_t n)
{
    for (uint32_t i = 0; i + 1 < n; i++) v.fat[got[i]] = got[i + 1];
    if (n) v.fat[got[n - 1]] = EXFAT_EOC;
}

static uint64_t cpos(uint32_t c) { return (uint64_t)v.heap_off * SECTOR + (uint64_t)(c - 2) * v.cs; }

static void write_clusters(const uint32_t *clusters, uint32_t n, const uint8_t *data, size_t len, int fill)
{
    for (uint32_t i = 0; i < n; i++) {
        uint64_t off = (uint64_t)i * v.cs;
        size_t chunk = off >= len ? 0 : len - off < v.cs ? len - off : v.cs;
        uint8_t *p = v.img + cpos(clusters[i]);
        memcpy(p, data + off, chunk);
        if (chunk < v.cs) memset(p + chunk, fill, v.cs - chunk);
    }
}

/* ---- entries ---- */

static void ex_time(const struct timespec *t, uint32_t *ts, uint8_t *ms10, uint8_t *off)
{
    time_t s = t->tv_sec + v.quarters * 15 * 60;
    struct tm lt;
    gmtime_r(&s, &lt);
    int y = lt.tm_year + 1900 < 1980 ? 1980 : lt.tm_year + 1900;
    *ts = (uint32_t)(y - 1980) << 25 | (uint32_t)(lt.tm_mon + 1) << 21 | lt.tm_mday << 16 | lt.tm_hour << 11 |
          lt.tm_min << 5 | lt.tm_sec / 2;
    *ms10 = (lt.tm_sec % 2) * 100 + t->tv_nsec / 10000000;
    *off = 0x80 | (v.quarters & 0x7F);
}

static uint16_t name_hash(const uint16_t *units, size_t n)
{
    uint16_t h = 0;
    for (size_t i = 0; i < n; i++) {
        uint16_t c = v.up[units[i]];
        h = (((h & 1) << 15) | (h >> 1)) + (c & 0xFF);
        h = (((h & 1) << 15) | (h >> 1)) + (c >> 8);
    }
    return h;
}

/* a file's entry set, added to out */
static void file_set(struct buf *out, const char *name, uint16_t attr, uint32_t first, uint64_t size, uint64_t valid,
                     bool nofat, const struct timespec *mtime)
{
    uint16_t units[512];
    size_t nu = utf8_to_utf16(name, units, 512);
    if (nu < 1 || nu > 255) die("%s: a name of %zu UTF-16 units", name, nu);
    size_t parts = (nu + 14) / 15;
    uint8_t set[32 * 19] = {0};
    uint32_t ts;
    uint8_t ms, off;
    ex_time(mtime, &ts, &ms, &off);
    uint8_t *f = set;
    f[0] = 0x85;
    f[1] = 1 + parts;
    put16(f + 4, attr);
    put32(f + 8, ts);
    put32(f + 12, ts);
    put32(f + 16, ts);
    f[20] = ms, f[21] = ms;
    f[22] = off, f[23] = off, f[24] = off;
    uint8_t *s = set + 32;
    uint8_t flags = 0x01 | (nofat ? 0x02 : 0);
    if (!first) flags = 0x01;
    s[0] = 0xC0;
    s[1] = flags;
    s[3] = nu;
    put16(s + 4, name_hash(units, nu));
    put64(s + 8, valid);
    put32(s + 20, first);
    put64(s + 24, size);
    for (size_t k = 0; k < parts; k++) {
        uint8_t *e = set + 64 + 32 * k;
        e[0] = 0xC1;
        for (size_t j = 0; j < 15; j++) put16(e + 2 + 2 * j, 15 * k + j < nu ? units[15 * k + j] : 0);
    }
    size_t len = 32 * (2 + parts);
    put16(set + 2, exfat_csum16(set, len));
    buf_add(out, set, len);
}

static const struct vdl *vdl_of(const char *name)
{
    for (int i = 0; i < v.nvdl; i++)
        if (!strcmp(v.vdl[i].name, name)) return &v.vdl[i];
    return NULL;
}

/* Writes the files of a host directory; their entry sets go into out. */
static void add_tree(const char *host, struct buf *out)
{
    DIR *d = opendir(host);
    if (!d) die_errno("%s", host);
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
        char *p = xasprintf("%s/%s", host, names[i]);
        struct stat st, lst;
        if (lstat(p, &lst)) die_errno("%s", p);
        bool nofat = !(v.chains && v.nfiles % 2 == 1);
        v.nfiles++;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            struct buf sub = {0};
            add_tree(p, &sub);
            uint32_t nc = (sub.len + 32 + v.cs - 1) / v.cs;
            if (!nc) nc = 1;
            uint32_t *got = alloc(nc, nofat);
            write_clusters(got, nc, sub.data, sub.len, 0);
            file_set(out, names[i], 0x10, got[0], (uint64_t)nc * v.cs, (uint64_t)nc * v.cs, nofat, &lst.st_mtim);
            free(got);
            buf_free(&sub);
        } else if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) {
            size_t len;
            uint8_t *data = read_file(p, &len);
            uint32_t nc = (len + v.cs - 1) / v.cs;
            uint32_t *got = alloc(nc, nofat);
            uint64_t valid = len;
            int fill = 0;
            const struct vdl *vd = vdl_of(names[i]);
            if (vd) {
                valid = vd->valid;
                for (size_t k = valid; k < len; k++)
                    if (data[k]) die("%s: the host file must hold zeros past %llu", names[i], (unsigned long long)valid);
                for (size_t k = valid; k < len; k++) data[k] = 0xA5;
                fill = 0xA5;
            }
            write_clusters(got, nc, data, len, fill);
            uint16_t attr = 0x20 | (lst.st_mode & 0200 ? 0 : 0x01);
            file_set(out, names[i], attr, got[0], len, valid, nofat && nc > 0, &lst.st_mtim);
            free(got);
            free(data);
        }
        free(p);
        free(names[i]);
    }
    free(names);
}

static uint32_t build(const char *src)
{
    uint32_t bitmap_bytes = (v.count + 7) / 8, bm_n = (bitmap_bytes + v.cs - 1) / v.cs;
    uint32_t *bm = alloc(bm_n, true);
    chain_eoc(bm, bm_n);
    struct buf uptab = {0};
    compress_upcase(&uptab);
    uint32_t up_n = (uptab.len + v.cs - 1) / v.cs;
    uint32_t *upc = alloc(up_n, true);
    chain_eoc(upc, up_n);
    write_clusters(upc, up_n, uptab.data, uptab.len, 0);
    /* The root is always a FAT chain (it has no stream entry to say otherwise). */
    struct buf files = {0};
    if (src) add_tree(src, &files);
    struct buf root = {0};
    uint8_t e[32] = {0};
    uint16_t lab[512];
    size_t nl = utf8_to_utf16(v.label, lab, 512);
    if (nl > 11) nl = 11;
    e[0] = 0x83;
    e[1] = nl;
    for (size_t i = 0; i < 11; i++) put16(e + 2 + 2 * i, i < nl ? lab[i] : 0);
    buf_add(&root, e, 32);
    memset(e, 0, 32);
    e[0] = 0x81;
    put32(e + 20, bm[0]);
    put64(e + 24, bitmap_bytes);
    buf_add(&root, e, 32);
    memset(e, 0, 32);
    e[0] = 0x82;
    put32(e + 4, exfat_csum32(uptab.data, uptab.len, NULL, 0));
    put32(e + 20, upc[0]);
    put64(e + 24, uptab.len);
    buf_add(&root, e, 32);
    buf_add(&root, files.data, files.len);
    uint32_t root_n = (root.len + 32 + v.cs - 1) / v.cs;
    if (!root_n) root_n = 1;
    /* through scattered clusters when chains are asked for */
    uint32_t *rgot = alloc(root_n, !v.chains);
    chain_eoc(rgot, root_n);
    write_clusters(rgot, root_n, root.data, root.len, 0);
    v.root = rgot[0];
    /* the bitmap */
    write_clusters(bm, bm_n, v.used, bitmap_bytes, 0);
    /* the FAT */
    for (uint32_t i = 0; i < v.count + 2; i++) put32(v.img + (uint64_t)v.fat_off * SECTOR + 4 * i, v.fat[i]);
    /* the boot regions */
    uint32_t used = 0;
    for (uint32_t i = 0; i < bitmap_bytes; i++) used += __builtin_popcount(v.used[i]);
    for (int base = 0; base <= 12; base += 12) {
        uint8_t region[12 * SECTOR] = {0};
        uint8_t *bs = region;
        memcpy(bs, "\xEB\x76\x90" "EXFAT   ", 11);
        put64(bs + 64, 0);
        put64(bs + 72, v.total);
        put32(bs + 80, v.fat_off);
        put32(bs + 84, v.fat_len);
        put32(bs + 88, v.heap_off);
        put32(bs + 92, v.count);
        put32(bs + 96, v.root);
        put32(bs + 100, 0x20261216);
        put16(bs + 104, 0x0100);
        put16(bs + 106, 0);
        bs[108] = 9;
        bs[109] = v.spc_shift;
        bs[110] = 1;
        bs[111] = 0x80;
        bs[112] = v.percent ? used * 100 / v.count : 0xFF;
        bs[510] = 0x55, bs[511] = 0xAA;
        for (int k = 1; k < 9; k++) region[k * SECTOR + 510] = 0x55, region[k * SECTOR + 511] = 0xAA;
        static const size_t skip[] = {106, 107, 112};
        uint32_t s = exfat_csum32(region, 11 * SECTOR, skip, 3);
        for (int k = 0; k < SECTOR / 4; k++) put32(region + 11 * SECTOR + 4 * k, s);
        memcpy(v.img + (uint64_t)base * SECTOR, region, sizeof region);
    }
    free(bm), free(upc), free(rgot);
    buf_free(&uptab), buf_free(&files), buf_free(&root);
    return used;
}

int main(int argc, char **argv)
{
    tool_name = "mkexfat";
    const char *image = NULL, *src = NULL;
    long size_mb = -1;
    v.label = "DITTO";
    v.cs = 4096;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--from") && i + 1 < argc) src = argv[++i];
        else if (!strcmp(a, "--label") && i + 1 < argc) v.label = argv[++i];
        else if (!strcmp(a, "--cluster") && i + 1 < argc) v.cs = atoi(argv[++i]);
        else if (!strcmp(a, "--chains")) v.chains = true;
        else if (!strcmp(a, "--tz") && i + 1 < argc) v.quarters = atoi(argv[++i]);
        else if (!strcmp(a, "--percent")) v.percent = true;
        else if (!strcmp(a, "--vdl") && i + 1 < argc) {
            char *eq = strrchr(argv[++i], '=');
            if (!eq || v.nvdl == 16) die("--vdl NAME=BYTES");
            v.vdl[v.nvdl].name = xstrndup(argv[i], eq - argv[i]);
            v.vdl[v.nvdl++].valid = strtoull(eq + 1, NULL, 10);
        } else if (a[0] == '-' && a[1]) die("unknown option %s", a);
        else if (!image) image = a;
        else if (size_mb < 0) size_mb = atol(a);
        else die("too many arguments");
    }
    if (!image || size_mb <= 0 || v.cs < SECTOR || (v.cs & (v.cs - 1)))
        die("usage: mkexfat IMAGE SIZE_MB [--from DIR] [--label LABEL] [--cluster BYTES] [--chains] [--tz QUARTERS] "
            "[--vdl NAME=BYTES ...] [--percent]");
    v.size = (uint64_t)size_mb << 20;
    v.spc_shift = __builtin_ctz(v.cs / SECTOR);
    v.total = v.size / SECTOR;
    v.fat_off = 128;
    uint32_t heap_align = v.cs / SECTOR, count = (v.total - v.fat_off) / (v.cs / SECTOR), fat_len, heap;
    for (;;) {
        fat_len = ((count + 2) * 4 + SECTOR - 1) / SECTOR;
        heap = v.fat_off + fat_len;
        heap = (heap + heap_align - 1) / heap_align * heap_align;
        uint32_t n = (v.total - heap) / (v.cs / SECTOR);
        if (n >= count) break;
        count = n;
    }
    v.count = count, v.fat_len = fat_len, v.heap_off = heap;
    v.fat = xcalloc(count + 2, sizeof *v.fat);
    v.fat[0] = 0xFFFFFFF8, v.fat[1] = 0xFFFFFFFF;
    v.used = xcalloc((count + 7) / 8, 1);
    v.img = xcalloc(v.size, 1);
    upcase_map();
    uint32_t used = build(src);
    write_file(image, v.img, v.size);
    printf("mkexfat: %s: %u clusters of %u bytes, %u free, %u files and directories\n", image, v.count, v.cs,
           v.count - used, v.nfiles);
    return 0;
}

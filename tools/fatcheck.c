/*
 * fatcheck: an independent FAT12/16/32 checker and reader, written from
 * the Microsoft FAT specification (fatgen103) and not from Ditto's driver.
 *
 *   fatcheck check IMAGE            fsck-style checks
 *   fatcheck ls IMAGE               list every path
 *   fatcheck extract IMAGE DIR      copy the tree out
 *   fatcheck layout IMAGE           where the FATs are, and each entry's first
 *                                   cluster, size and path (for tests)
 *
 * IMAGE may be a bare volume or a disk with an MBR; the first FAT
 * partition is used.  check exits 0 when the volume is consistent and
 * prints one line per problem otherwise:
 *
 *   - the boot sector's fields and the FAT type, decided by cluster count;
 *   - every FAT copy is identical;
 *   - every chain ends in end-of-chain, has no loops, no free or bad links;
 *   - no cluster belongs to two chains (cross-link) and no allocated
 *     cluster is unreachable (lost);
 *   - each file's chain holds exactly ceil(size / cluster) clusters, and
 *     a directory's chain is not empty;
 *   - "." and ".." in every subdirectory point at the right clusters;
 *   - long-name entries are in order and their checksum matches the short
 *     name; no two names in a directory collide, ignoring case;
 *   - on FAT32, the FSInfo free count, when set, matches the real count;
 *   - FAT[1]'s clean bit is set (the volume was unmounted).
 *
 * SPDX-License-Identifier: MIT
 */
#include "tool.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ATTR_VOL 8
#define ATTR_DIR 16
#define ATTR_LFN 0x0F

static int fd;
static uint64_t base;
static uint32_t bps, spc, reserved, nfats, root_entries, media, total, fat_size, root_sectors, data_sector;
static uint32_t clusters, bits, csize, root_cluster, fsinfo;
static uint8_t **fats;

/* cp437's upper half, as UTF-8 */
static const char *const CP437[128] = {
    "Ç", "ü", "é", "â", "ä", "à", "å", "ç", "ê", "ë", "è", "ï", "î", "ì", "Ä", "Å", "É", "æ", "Æ", "ô", "ö", "ò",
    "û", "ù", "ÿ", "Ö", "Ü", "¢", "£", "¥", "₧", "ƒ", "á", "í", "ó", "ú", "ñ", "Ñ", "ª", "º", "¿", "⌐", "¬", "½",
    "¼", "¡", "«", "»", "░", "▒", "▓", "│", "┤", "╡", "╢", "╖", "╕", "╣", "║", "╗", "╝", "╜", "╛", "┐", "└", "┴",
    "┬", "├", "─", "┼", "╞", "╟", "╚", "╔", "╩", "╦", "╠", "═", "╬", "╧", "╨", "╤", "╥", "╙", "╘", "╒", "╓", "╫",
    "╪", "┘", "┌", "█", "▄", "▌", "▐", "▀", "α", "ß", "Γ", "π", "Σ", "σ", "µ", "τ", "Φ", "Θ", "Ω", "δ", "∞", "φ",
    "ε", "∩", "≡", "±", "≥", "≤", "⌠", "⌡", "÷", "≈", "°", "∙", "·", "√", "ⁿ", "²", "■", "\u00a0",
};

static uint8_t *read_at(uint64_t off, size_t n)
{
    uint8_t *b = xcalloc(n ? n : 1, 1);
    ssize_t r = pread(fd, b, n, base + off);
    (void)r;
    return b;
}

static bool looks_like_bpb(const uint8_t *b)
{
    uint32_t s = get16(b + 11), c = b[13];
    return (s == 512 || s == 1024 || s == 2048 || s == 4096) && c && !(c & (c - 1)) && (b[21] == 0xF0 || b[21] >= 0xF8);
}

static void open_volume(const char *path)
{
    fd = open(path, O_RDONLY);
    if (fd < 0) die_errno("%s", path);
    uint8_t *b = read_at(0, 512);
    if (!looks_like_bpb(b) && b[510] == 0x55 && b[511] == 0xAA) {
        for (int i = 0; i < 4; i++) {
            const uint8_t *e = b + 446 + 16 * i;
            if (e[4] == 0x01 || e[4] == 0x04 || e[4] == 0x06 || e[4] == 0x0B || e[4] == 0x0C || e[4] == 0x0E ||
                e[4] == 0xEF) {
                base = (uint64_t)get32(e + 8) * 512;
                break;
            }
        }
        free(b);
        b = read_at(0, 512);
    }
    if (!looks_like_bpb(b)) {
        fprintf(stderr, "fatcheck: no FAT boot sector found\n");
        exit(1);
    }
    bps = get16(b + 11), spc = b[13], reserved = get16(b + 14), nfats = b[16], root_entries = get16(b + 17);
    uint32_t tot16 = get16(b + 19), fsz16 = get16(b + 22), tot32 = get32(b + 32);
    media = b[21];
    total = tot16 ? tot16 : tot32;
    fat_size = fsz16 ? fsz16 : get32(b + 36);
    root_sectors = (root_entries * 32 + bps - 1) / bps;
    data_sector = reserved + nfats * fat_size + root_sectors;
    clusters = (total - data_sector) / spc;
    bits = clusters < 4085 ? 12 : clusters < 65525 ? 16 : 32;
    csize = bps * spc;
    root_cluster = bits == 32 ? get32(b + 44) : 0;
    fsinfo = bits == 32 ? get16(b + 48) : 0;
    free(b);
    fats = xcalloc(nfats ? nfats : 1, sizeof *fats);
    for (uint32_t i = 0; i < nfats; i++) fats[i] = read_at((uint64_t)reserved * bps + (uint64_t)i * fat_size * bps, (size_t)fat_size * bps + 4);
}

static uint32_t entry(uint32_t n)
{
    const uint8_t *t = fats[0];
    size_t lim = (size_t)fat_size * bps;
    if (bits == 12) {
        size_t o = (size_t)n * 3 / 2;
        if (o + 2 > lim) return 0;
        uint32_t v = get16(t + o);
        return n & 1 ? v >> 4 : v & 0xFFF;
    }
    if (bits == 16) return (size_t)n * 2 + 2 <= lim ? get16(t + n * 2) : 0;
    return (size_t)n * 4 + 4 <= lim ? get32(t + n * 4) & 0x0FFFFFFF : 0;
}

static bool is_eoc(uint32_t v) { return v >= (bits == 12 ? 0xFF8u : bits == 16 ? 0xFFF8u : 0x0FFFFFF8u); }
static uint32_t bad(void) { return bits == 12 ? 0xFF7 : bits == 16 ? 0xFFF7 : 0x0FFFFFF7; }

static uint8_t *cluster(uint32_t c)
{
    return read_at(((uint64_t)data_sector + (uint64_t)(c - 2) * spc) * bps, csize);
}

/* ---- the checker ---- */

static char **problems;
static size_t nproblems;
static char **owner;            /* cluster -> path */

struct file {
    char *path;
    int attr;
    uint32_t size, first;
};
static struct file *files;
static size_t nfiles;

__attribute__((format(printf, 1, 2))) static void problem(const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    problems = xrealloc(problems, (nproblems + 1) * sizeof *problems);
    problems[nproblems++] = s;
}

static uint32_t *chain(uint32_t first, const char *path, size_t *n)
{
    uint32_t *out = NULL;
    *n = 0;
    uint32_t c = first;
    uint8_t *seen = xcalloc(clusters + 2, 1);
    for (;;) {
        if (c < 2 || c >= clusters + 2) {
            problem("%s: chain points outside the volume (0x%x)", path, c);
            break;
        }
        if (seen[c]) {
            problem("%s: chain loops at cluster %u", path, c);
            break;
        }
        seen[c] = 1;
        if (owner[c]) problem("%s: cluster %u is also used by %s", path, c, owner[c]);
        else owner[c] = xstrdup(path);
        out = xrealloc(out, (*n + 1) * sizeof *out);
        out[(*n)++] = c;
        uint32_t nx = entry(c);
        if (is_eoc(nx)) break;
        if (nx == 0) {
            problem("%s: chain runs into a free cluster after %u", path, c);
            break;
        }
        if (nx == bad()) {
            problem("%s: chain runs into a bad cluster after %u", path, c);
            break;
        }
        c = nx;
    }
    free(seen);
    return out;
}

static uint8_t *dir_data(uint32_t first, const char *path, size_t *len)
{
    if (first == 0) {
        *len = (size_t)root_entries * 32;
        return read_at((uint64_t)(reserved + nfats * fat_size) * bps, *len);
    }
    size_t n;
    uint32_t *cl = chain(first, path, &n);
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n; i++) {
        uint8_t *d = cluster(cl[i]);
        buf_add(&b, d, csize);
        free(d);
    }
    free(cl);
    *len = b.len;
    return b.data;
}

static uint8_t lfn_checksum(const uint8_t *s)
{
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = (((sum & 1) << 7) + (sum >> 1) + s[i]) & 0xFF;
    return sum;
}

static void add_cp437(struct buf *b, const uint8_t *s, size_t n, bool low)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c >= 0x80) buf_adds(b, CP437[c - 0x80]);
        else buf_addc(b, low && c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
}

static char *short_name(const uint8_t *raw, uint8_t lcase)
{
    uint8_t base[8], ext[3];
    memcpy(base, raw, 8), memcpy(ext, raw + 8, 3);
    size_t bl = 8, el = 3;
    while (bl && base[bl - 1] == ' ') bl--;
    while (el && ext[el - 1] == ' ') el--;
    if (bl && base[0] == 0x05) base[0] = 0xE5;
    struct buf b = {0};
    buf_reserve(&b, 0);
    add_cp437(&b, base, bl, lcase & 0x08);
    if (el) {
        buf_addc(&b, '.');
        add_cp437(&b, ext, el, lcase & 0x10);
    }
    return (char *)b.data;
}

static void add_utf8(struct buf *b, uint32_t c)
{
    if (c < 0x80) buf_addc(b, c);
    else if (c < 0x800) buf_addc(b, 0xC0 | c >> 6), buf_addc(b, 0x80 | (c & 0x3F));
    else if (c < 0x10000) buf_addc(b, 0xE0 | c >> 12), buf_addc(b, 0x80 | ((c >> 6) & 0x3F)), buf_addc(b, 0x80 | (c & 0x3F));
    else
        buf_addc(b, 0xF0 | c >> 18), buf_addc(b, 0x80 | ((c >> 12) & 0x3F)), buf_addc(b, 0x80 | ((c >> 6) & 0x3F)),
            buf_addc(b, 0x80 | (c & 0x3F));
}

/* UTF-16LE units up to the first NUL, as UTF-8 */
static char *utf16_name(const uint16_t *u, size_t n)
{
    struct buf b = {0};
    buf_reserve(&b, 0);
    for (size_t i = 0; i < n && u[i]; i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (u[i + 1] - 0xDC00);
            i++;
        }
        add_utf8(&b, c);
    }
    return (char *)b.data;
}

static char *lower_key(const char *s)
{
    char *k = xstrdup(s);
    for (char *p = k; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p += 32;
    return k;
}

static void walk(uint32_t first, const char *path, uint32_t parent_cluster, int depth)
{
    const char *shown = *path ? path : "/";
    if (depth > 64) {
        problem("%s: directories nested too deep (a loop?)", path);
        return;
    }
    char **names = NULL;
    size_t nnames = 0;
    uint16_t lfn[31 * 13];
    int nlfn = 0;               /* parts of a long name, last first */
    int lfn_sum = -1, expect_seq = -1;
    size_t len;
    uint8_t *data = dir_data(first, shown, &len);
    for (size_t off = 0; off + 32 <= len; off += 32) {
        const uint8_t *raw = data + off;
        if (raw[0] == 0) break;
        if (raw[0] == 0xE5) {
            nlfn = 0;
            continue;
        }
        uint8_t attr = raw[11];
        if ((attr & 0x3F) == ATTR_LFN) {
            int seq = raw[0];
            if (seq & 0x40) {
                nlfn = 0;
                expect_seq = seq & 0x1F;
                lfn_sum = raw[13];
            } else if (expect_seq < 0 || seq != expect_seq || raw[13] != lfn_sum) {
                problem("%s: long name entry out of order", shown);
                nlfn = 0;
                expect_seq = -1;
                continue;
            }
            /* this part goes before the ones already held */
            if (nlfn < 31) {
                memmove(lfn + 13, lfn, (size_t)nlfn * 13 * sizeof *lfn);
                static const int at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                for (int k = 0; k < 13; k++) lfn[k] = get16(raw + at[k]);
                nlfn++;
            }
            expect_seq = (seq & 0x1F) - 1;
            continue;
        }
        if (attr & ATTR_VOL) {
            nlfn = 0;
            continue;
        }
        char *name = short_name(raw, raw[12]);
        if (nlfn) {
            if (expect_seq != 0) {
                problem("%s/%s: long name is missing parts", shown, name);
            } else if (lfn_checksum(raw) != lfn_sum) {
                problem("%s/%s: long name checksum does not match", shown, name);
            } else {
                free(name);
                name = utf16_name(lfn, (size_t)nlfn * 13);
            }
        }
        nlfn = 0;
        expect_seq = -1;
        uint32_t hi = bits == 32 ? get16(raw + 20) : 0;
        uint32_t first_c = hi << 16 | get16(raw + 26), size = get32(raw + 28);
        if (!strcmp(name, ".") || !strcmp(name, "..")) {
            if (!*path) {
                problem("/: root directory holds a '%s' entry", name);
                continue;
            }
            uint32_t want = !strcmp(name, ".") ? first : parent_cluster;
            if (!strcmp(name, "..") && want == root_cluster && bits == 32) want = 0;
            if (first_c != want) problem("%s/%s: points at cluster %u, not %u", path, name, first_c, want);
            continue;
        }
        char *key = lower_key(name);
        bool dup = false;
        for (size_t i = 0; i < nnames && !dup; i++) dup = !strcmp(names[i], key);
        if (dup) problem("%s: two entries named '%s' (ignoring case)", shown, name);
        names = xrealloc(names, (nnames + 1) * sizeof *names);
        names[nnames++] = key;
        char *full = xasprintf("%s/%s", path, name);
        if (attr & ATTR_DIR) {
            if (first_c == 0) {
                problem("%s: directory with no clusters", full);
                continue;
            }
            files = xrealloc(files, (nfiles + 1) * sizeof *files);
            files[nfiles++] = (struct file){full, attr, 0, first_c};
            walk(first_c, full, *path ? first : (bits == 32 ? root_cluster : 0), depth + 1);
        } else {
            files = xrealloc(files, (nfiles + 1) * sizeof *files);
            files[nfiles++] = (struct file){full, attr, size, first_c};
            if (size == 0) {
                if (first_c) problem("%s: empty file owns cluster %u", full, first_c);
                continue;
            }
            if (first_c == 0) {
                problem("%s: %u bytes but no clusters", full, size);
                continue;
            }
            size_t got;
            free(chain(first_c, full, &got));
            uint32_t want = (size + csize - 1) / csize;
            if (got != want) problem("%s: %u bytes need %u clusters, chain has %zu", full, size, want, got);
        }
    }
    free(data);
}

static uint32_t free_count;

static void run_checks(void)
{
    owner = xcalloc(clusters + 2, sizeof *owner);
    for (uint32_t i = 1; i < nfats; i++)
        if (memcmp(fats[i], fats[0], (size_t)fat_size * bps)) problem("FAT copy %u differs from FAT 1", i + 1);
    if (bits == 32) walk(root_cluster, "", root_cluster, 0);
    else walk(0, "", 0, 0);
    uint32_t used = 0, nbad = 0;
    for (uint32_t c = 2; c < clusters + 2; c++) {
        uint32_t e = entry(c);
        if (e == bad()) nbad++;
        if (e != 0 && e != bad()) {
            used++;
            if (!owner[c]) problem("cluster %u is allocated but belongs to no file (lost)", c);
        }
    }
    free_count = clusters - used - nbad;
    if (bits == 32 && fsinfo) {
        uint8_t *fi = read_at((uint64_t)fsinfo * 512, 512);
        if (get32(fi) == 0x41615252 && get32(fi + 484) == 0x61417272) {
            uint32_t n = get32(fi + 488);
            if (n != 0xFFFFFFFF && n != free_count)
                problem("FSInfo says %u free clusters, the FAT has %u", n, free_count);
        } else {
            problem("FSInfo sector has bad signatures");
        }
        free(fi);
    }
    if (bits == 16 && !(get16(fats[0] + 2) & 0x8000)) problem("the volume is marked as not cleanly unmounted");
    if (bits == 32 && !(get32(fats[0] + 4) & 0x08000000)) problem("the volume is marked as not cleanly unmounted");
}

static void extract_file(const struct file *f, const char *path)
{
    FILE *out = fopen(path, "wb");
    if (!out) die_errno("%s", path);
    uint32_t c = f->first;
    int64_t size = f->size;
    while (size > 0 && c >= 2 && c < clusters + 2) {
        uint8_t *d = cluster(c);
        fwrite(d, 1, size < csize ? (size_t)size : csize, out);
        free(d);
        size -= csize;
        c = entry(c);
    }
    if (fclose(out)) die_errno("%s", path);
}

static void usage(void)
{
    printf("usage: fatcheck check IMAGE | ls IMAGE | extract IMAGE DIR\n");
    exit(2);
}

int main(int argc, char **argv)
{
    tool_name = "fatcheck";
    if (argc < 3) usage();
    const char *cmd = argv[1];
    open_volume(argv[2]);
    run_checks();
    if (!strcmp(cmd, "check")) {
        printf("fatcheck: FAT%u, %u clusters of %u bytes, %u free, %zu files and directories\n", bits, clusters, csize,
               free_count, nfiles);
        for (size_t i = 0; i < nproblems; i++) printf("fatcheck: %s\n", problems[i]);
        if (nproblems) printf("fatcheck: %zu problems\n", nproblems);
        else printf("fatcheck: clean\n");
        return nproblems ? 1 : 0;
    }
    if (!strcmp(cmd, "ls")) {
        for (size_t i = 0; i < nfiles; i++)
            printf("%s%10u %s\n", files[i].attr & ATTR_DIR ? "d " : "- ", files[i].size, files[i].path);
        return 0;
    }
    if (!strcmp(cmd, "layout")) {
        /* for tests that damage a volume: where its FATs are, and each entry's first cluster */
        printf("layout %llu %u %u %u %u\n", (unsigned long long)base, reserved, fat_size, bps, nfats);
        for (size_t i = 0; i < nfiles; i++) printf("%u %u %s\n", files[i].first, files[i].size, files[i].path);
        return 0;
    }
    if (!strcmp(cmd, "extract") && argc > 3) {
        for (size_t i = 0; i < nfiles; i++) {
            const char *rel = files[i].path;
            while (*rel == '/') rel++;
            char *p = xasprintf("%s/%s", argv[3], rel);
            char *mk = xasprintf("mkdir -p \"$(dirname '%s')\"", p);
            if (files[i].attr & ATTR_DIR) {
                free(mk);
                mk = xasprintf("mkdir -p '%s'", p);
            }
            if (system(mk)) die("cannot make the folders for %s", p);
            if (!(files[i].attr & ATTR_DIR)) extract_file(&files[i], p);
            free(p), free(mk);
        }
        return 0;
    }
    usage();
}

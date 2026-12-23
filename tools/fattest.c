/*
 * fattest: checks Ditto's FAT12/16/32 driver against independent tools.
 *
 *   fattest build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress
 *
 *   - QEMU's vvfat driver makes FAT12, FAT16 and floppy volumes out of a
 *     host directory, and with fat:rw writes the guest's changes back to it;
 *   - busybox mkdosfs formats FAT32;
 *   - tools/fatcheck.c, written from Microsoft's FAT specification, checks
 *     a volume (chains, cross-links, lost clusters, ".." links, long-name
 *     checksums, FSInfo, the clean bit) and copies its files out.
 *
 * For FAT12, FAT16 and FAT32 the test
 *
 *   1. reads a reference tree Ditto did not write (Korean, long,
 *      mixed-case and 8.3 names, cluster-boundary sizes, a 3 MB file, a
 *      directory of 120 long names) and compares a CRC-32 of every file
 *      with the host's;
 *   2. runs fsstress, unmounts, mounts again and checks what it wrote;
 *   3. has fatcheck check the volume: it must be clean, and its free count
 *      must be the one Ditto reported when it mounted;
 *   4. compares Ditto's view of the whole volume with fatcheck's copy.
 *
 * Then it reads a 1.44 MB floppy (no partition table), writes through
 * vvfat back to a host directory and compares the result there (QEMU
 * 8.2's vvfat does not carry deletions back to the host, whoever deletes,
 * so deleting is checked with fatcheck on the volumes above instead), and
 * mounts a corrupted volume: Ditto must report it, switch to read-only and
 * keep going.  DITTO_TOOLS names the folder with fatcheck (build/host).
 *
 * SPDX-License-Identifier: MIT
 */
#include "disks.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *KERNEL, *INITRD, *FSSTRESS;
static char *FATCHECK;
static int failures;

struct lines {
    char **v;
    size_t n;
};

static void lines_add(struct lines *l, char *s)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = s;
}

static void fail(const char *what, const char *detail)
{
    failures++;
    printf("fattest: FAIL: %s\n", what);
    if (detail && *detail) print_last_lines("    ", detail, 25);
}

static void ok(const char *what) { printf("fattest: ok    %s\n", what); }

static void put(const char *root, const char *rel, const void *data, size_t n)
{
    char *p = xasprintf("%s/%s", root, rel), *d = dir_of(p), *cmd = xasprintf("mkdir -p '%s'", d);
    if (run_sh(cmd, NULL)) die("mkdir %s failed", d);
    write_file(p, data, n);
    free(p), free(d), free(cmd);
}

static void puts_(const char *root, const char *rel, const char *s) { put(root, rel, s, strlen(s)); }

static void make_ref(const char *root, bool big, bool many)
{
    uint64_t seed = 1983;
    puts_(root, "readme.txt", "Ditto reads FAT.\n");
    puts_(root, "HELLO.TXT", "HELLO FROM AN 8.3 NAME\n");
    puts_(root, "MixedCase.Txt", "mixed case\n");
    puts_(root, "한글 이름.txt", "디토 운영체제의 한글 파일\n");
    struct buf b = {0};
    for (int i = 0; i < 100; i++) buf_adds(&b, "long\n");
    put(root, "a very long file name with spaces and more.text", b.data, b.len);
    uint8_t *r = random_bytes(seed++, 777);
    put(root, "dots.in.the.name.tar.gz", r, 777);
    puts_(root, "Sub Dir/nested/deeper/deepest/file.txt", "deep\n");
    b.len = 0;
    for (int i = 0; i < 50; i++) buf_adds(&b, "문서\n");
    put(root, "한글폴더/문서.txt", b.data, b.len);
    puts_(root, "empty.dat", "");
    static const int sizes[] = {1, 4095, 4096, 4097, 8191, 8192, 8193, 65537};
    for (int i = 0; i < 8; i++) {
        char *rel = xasprintf("sizes/size-%d.bin", sizes[i]);
        r = random_bytes(seed++, sizes[i]);
        put(root, rel, r, sizes[i]);
        free(rel), free(r);
    }
    if (many)
        for (int i = 0; i < 120; i++) {
            char *rel = xasprintf("many/file number %03d.txt", i);
            struct buf c = {0};
            for (int k = 0; k < i + 1; k++) buf_printf(&c, "%d\n", i);
            put(root, rel, c.data, c.len);
            free(rel), buf_free(&c);
        }
    if (big) {
        size_t n = 3 * 1024 * 1024 + 123;
        r = random_bytes(seed++, n);
        put(root, "big.bin", r, n);
        free(r);
    }
}

static void host_walk(const char *dir, const char *rel, struct lines *out)
{
    DIR *dp = opendir(dir);
    if (!dp) die_errno("%s", dir);
    for (struct dirent *e; (e = readdir(dp));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *p = xasprintf("%s/%s", dir, e->d_name);
        struct stat st;
        stat(p, &st);
        if (S_ISDIR(st.st_mode)) {
            lines_add(out, xasprintf("dir %s/%s", rel, e->d_name));
            char *sub = xasprintf("%s/%s", rel, e->d_name);
            host_walk(p, sub, out);
            free(sub);
        } else {
            size_t len;
            uint8_t *d = read_file(p, &len);
            lines_add(out, xasprintf("%08x %zu %s/%s", crc32_ieee(d, len), len, rel, e->d_name));
            free(d);
        }
        free(p);
    }
    closedir(dp);
}

static struct lines host_sum(const char *root)
{
    struct lines l = {0};
    host_walk(root, "", &l);
    qsort(l.v, l.n, sizeof *l.v, cmp_strp);
    return l;
}

static struct lines ditto_sum(struct vm *vm, const char *fs, const char *path, int *st, char **out)
{
    char *cmd = xasprintf("%s sum %s", fs, path);
    *out = ditto_run(vm, cmd, 600, st);
    struct lines l = {0};
    char *c = xstrdup(*out);
    for (char *line = c, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (re_find("^([0-9a-f]{8} [0-9]+|dir) /", line, NULL, 0)) lines_add(&l, xstrdup(line));
    }
    qsort(l.v, l.n, sizeof *l.v, cmp_strp);
    return l;
}

static bool in(const struct lines *l, const char *s)
{
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s)) return true;
    return false;
}

static void compare(const char *what, const struct lines *want, const struct lines *got, const char *out)
{
    bool same = want->n == got->n;
    for (size_t i = 0; same && i < want->n; i++) same = !strcmp(want->v[i], got->v[i]);
    if (same) {
        ok(what);
        return;
    }
    struct buf d = {0};
    buf_reserve(&d, 0);
    int k = 0;
    for (size_t i = 0; i < want->n && k < 10; i++)
        if (!in(got, want->v[i]) && (i == 0 || strcmp(want->v[i], want->v[i - 1])))
            buf_printf(&d, "%sonly on the host: %s", d.len ? "\n" : "", want->v[i]), k++;
    k = 0;
    for (size_t i = 0; i < got->n && k < 10; i++)
        if (!in(want, got->v[i]) && (i == 0 || strcmp(got->v[i], got->v[i - 1])))
            buf_printf(&d, "%sonly in Ditto:   %s", d.len ? "\n" : "", got->v[i]), k++;
    if (out && *out) buf_printf(&d, "\n%s", out);
    fail(what, (char *)d.data);
}

/* "mounted FATn ... N of M free" on one line: n and N */
static void free_from(const char *out, int *bits, long *nfree)
{
    *bits = -1, *nfree = -1;
    regmatch_t m[3];
    const char *p = out;
    while (re_find("mounted FAT([0-9]+)", p, m, 2)) {
        const char *at = p + m[0].rm_eo;
        size_t eol = strcspn(at, "\n");
        char *line = xstrndup(at, eol);
        regmatch_t g[2];
        if (re_find("([0-9]+) of [0-9]+ free", line, g, 2)) {
            *bits = atoi(p + m[1].rm_so);
            *nfree = atol(line + g[1].rm_so);
            free(line);
            return;
        }
        free(line);
        p = at;
    }
}

static void qemu_img(const char *spec, const char *img)
{
    char *a[] = {"qemu-img", "convert", "-O", "raw", (char *)spec, (char *)img, NULL};
    struct buf o = {0};
    if (run_prog(a, &o, ERR_MERGE)) die("qemu-img convert %s failed: %s", spec, o.data);
    buf_free(&o);
}

static void boot(struct vm *vm, const char *const *disks, const char *const *drives)
{
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .disks = disks, .drives = drives};
    if (!ditto_boot(vm, &o)) die("Ditto did not boot to a shell");
}

static char *volume(const char *tmp, int bits)
{
    char *src = xasprintf("%s/src%d", tmp, bits), *ref = xasprintf("%s/ref", src);
    make_ref(ref, true, true);
    char *f = xasprintf("%s/fsstress", src);
    copy_file(FSSTRESS, f);
    char *img = xasprintf("%s/fat%d.img", tmp, bits), *spec;
    const char *disks[3] = {img, NULL, NULL}, *dev, *fs;
    if (bits != 32) {
        spec = xasprintf("fat:%d:%s", bits, src);
        qemu_img(spec, img);
        dev = "/dev/vda1", fs = "/mnt/fsstress";
    } else {
        char *srcimg = xasprintf("%s/src32.img", tmp);
        spec = xasprintf("fat:16:%s", src);
        qemu_img(spec, srcimg);
        FILE *fp = fopen(img, "wb");
        if (!fp || ftruncate(fileno(fp), 300 << 20) || fclose(fp)) die_errno("%s", img);
        char *a[] = {"busybox", "mkdosfs", "-n", "DITTO32", img, NULL};
        struct buf o = {0};
        if (run_prog(a, &o, ERR_MERGE)) die("mkdosfs failed: %s", o.data);
        disks[1] = srcimg;
        dev = "/dev/vda", fs = "/src/fsstress";
    }
    char name[16];
    snprintf(name, sizeof name, "FAT%d", bits);
    struct vm vm;
    boot(&vm, disks, NULL);
    int st, st2;
    char *out, *w;
    if (bits == 32) {
        free(ditto_run(&vm, "mkdir /src", 300, &st));
        out = ditto_run(&vm, "mount /dev/vdb1 /src", 300, &st);
        if (st) {
            w = xasprintf("%s: mount the source disk", name);
            fail(w, out);
            vm_close(&vm);
            return NULL;
        }
    }
    char *mount = xasprintf("mount %s /mnt", dev);
    out = ditto_run(&vm, mount, 300, &st);
    int got_bits;
    long nfree;
    free_from(out, &got_bits, &nfree);
    if (st || got_bits != bits) {
        w = xasprintf("%s: mount", name);
        fail(w, out);
        vm_close(&vm);
        return NULL;
    }
    w = xasprintf("%s: mounted as FAT%d", name, got_bits);
    ok(w);
    if (bits == 32) {
        out = ditto_run(&vm, "cp -r /src/ref /mnt/ref", 600, &st);
        if (st) {
            w = xasprintf("%s: cp -r the reference tree onto the volume", name);
            fail(w, out);
        }
    }
    char *sout;
    struct lines lines = ditto_sum(&vm, fs, "/mnt/ref", &st, &sout), want = host_sum(ref);
    w = xasprintf("%s: reads every file %s wrote (names, sizes, CRC-32)", name, bits != 32 ? "QEMU's vvfat" : "Ditto's cp -r");
    compare(w, &want, &lines, st ? sout : "");
    char *c = xasprintf("%s write /mnt fat", fs);
    out = ditto_run(&vm, c, 600, &st);
    if (st) {
        w = xasprintf("%s: fsstress write", name);
        fail(w, out);
    }
    free(ditto_run(&vm, "umount /mnt", 300, &st));
    out = ditto_run(&vm, mount, 300, &st);
    c = xasprintf("%s verify /mnt fat", fs);
    char *out2 = ditto_run(&vm, c, 600, &st2);
    if (st || st2) {
        w = xasprintf("%s: fsstress verify after a remount", name);
        char *d = xasprintf("%s\n%s", out, out2);
        fail(w, d);
    } else {
        w = xasprintf("%s: fsstress wrote, remounted and verified", name);
        ok(w);
    }
    static const char *const rms[] = {"rm '/mnt/ref/a very long file name with spaces and more.text'",
                                      "rm -r '/mnt/ref/Sub Dir'"};
    for (int i = 0; i < 2; i++) {
        out = ditto_run(&vm, rms[i], 300, &st);
        if (st) {
            w = xasprintf("%s: %s", name, rms[i]);
            fail(w, out);
        }
    }
    struct lines whole = ditto_sum(&vm, fs, "/mnt", &st, &sout);
    if (st) {
        w = xasprintf("%s: read the whole volume", name);
        fail(w, sout);
    }
    free(ditto_run(&vm, "umount /mnt", 300, &st));
    out = ditto_run(&vm, mount, 300, &st);
    free_from(out, &got_bits, &nfree);
    out = ditto_run(&vm, "umount /mnt", 300, &st);
    if (st) {
        w = xasprintf("%s: umount", name);
        fail(w, out);
    }
    if (bits == 32) free(ditto_run(&vm, "umount /src", 300, &st));
    vm_close(&vm);

    char *ca[] = {FATCHECK, "check", img, NULL};
    struct buf res = {0}, err = {0};
    int rc = run_prog2(ca, &res, &err);
    regmatch_t m[2];
    if (rc) {
        w = xasprintf("%s: fatcheck finds problems", name);
        fail(w, (char *)res.data);
    } else if (!re_find("([0-9]+) free", (char *)res.data, m, 2) || atol((char *)res.data + m[1].rm_so) != nfree) {
        w = xasprintf("%s: free clusters: Ditto said %ld", name, nfree);
        fail(w, (char *)res.data);
    } else {
        w = xasprintf("%s: fatcheck: clean, %ld free clusters as Ditto reported", name, nfree);
        ok(w);
    }
    char *out_dir = xasprintf("%s/out%d", tmp, bits);
    char *ea[] = {FATCHECK, "extract", img, out_dir, NULL};
    if (run_prog(ea, NULL, ERR_KEEP)) die("fatcheck extract failed");
    static const char *const gone_paths[] = {"ref/a very long file name with spaces and more.text", "ref/Sub Dir"};
    struct buf gone = {0};
    for (int i = 0; i < 2; i++) {
        char *p = xasprintf("%s/%s", out_dir, gone_paths[i]);
        struct stat sb;
        if (!lstat(p, &sb)) buf_printf(&gone, "%s'%s'", gone.len ? ", " : "[", gone_paths[i]);
        free(p);
    }
    if (gone.len) {
        buf_addc(&gone, ']');
        w = xasprintf("%s: deleted entries are still on the volume", name);
        fail(w, (char *)gone.data);
    }
    struct lines hw = host_sum(out_dir);
    w = xasprintf("%s: Ditto's view of the whole volume equals fatcheck's (after deleting a long name and a nested folder)",
                  name);
    compare(w, &hw, &whole, "");
    return img;
}

static void floppy(const char *tmp)
{
    char *src = xasprintf("%s/floppy", tmp), *img = xasprintf("%s/floppy.img", tmp);
    make_ref(src, false, false);
    char *spec = xasprintf("fat:12:floppy:%s", src);
    qemu_img(spec, img);
    char *fsdir = xasprintf("%s/fsbin", tmp), *f = xasprintf("%s/fsstress", fsdir), *cmd = xasprintf("mkdir -p '%s'", fsdir);
    if (run_sh(cmd, NULL)) die("mkdir failed");
    copy_file(FSSTRESS, f);
    char *fsimg = xasprintf("%s/fsbin.img", tmp);
    spec = xasprintf("fat:16:%s", fsdir);
    qemu_img(spec, fsimg);
    struct vm vm;
    const char *disks[] = {img, fsimg, NULL};
    boot(&vm, disks, NULL);
    int st;
    free(ditto_run(&vm, "mkdir /src", 300, &st));
    free(ditto_run(&vm, "mount /dev/vdb1 /src", 300, &st));
    char *out = ditto_run(&vm, "mount /dev/vda /mnt", 300, &st);
    if (st || !has(out, "FAT12")) {
        fail("floppy: mount a 1.44 MB FAT12 floppy with no partition table", out);
        vm_close(&vm);
        return;
    }
    char *sout;
    struct lines lines = ditto_sum(&vm, "/src/fsstress", "/mnt", &st, &sout), want = host_sum(src);
    compare("floppy: 1.44 MB FAT12 without a partition table reads back", &want, &lines, st ? sout : "");
    free(ditto_run(&vm, "umount /mnt", 300, &st));
    vm_close(&vm);
}

static void collect(const char *root, const char *rel, struct lines *names, struct buf *datas, size_t **lens)
{
    char *dir = *rel ? xasprintf("%s/%s", root, rel) : xstrdup(root);
    DIR *dp = opendir(dir);
    if (!dp) die_errno("%s", dir);
    for (struct dirent *e; (e = readdir(dp));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *r = *rel ? xasprintf("%s/%s", rel, e->d_name) : xstrdup(e->d_name), *p = xasprintf("%s/%s", root, r);
        struct stat st;
        stat(p, &st);
        if (S_ISDIR(st.st_mode)) {
            collect(root, r, names, datas, lens);
        } else {
            size_t n;
            uint8_t *d = read_file(p, &n);
            lines_add(names, r);
            *lens = xrealloc(*lens, names->n * sizeof **lens);
            (*lens)[names->n - 1] = n;
            buf_add(&datas[0], d, n);
            free(d);
        }
        free(p);
    }
    closedir(dp);
    free(dir);
}

static void writeback(const char *tmp)
{
    char *d = xasprintf("%s/rw", tmp);
    put(d, "keep.txt", "keep\n", 5);
    put(d, "old.txt", "old\n", 4);
    put(d, "sub/inner.txt", "inner\n", 6);
    char *drive = xasprintf("file=fat:rw:16:%s,if=virtio,format=raw", d);
    const char *drives[] = {drive, NULL};
    struct vm vm;
    boot(&vm, NULL, drives);
    static const char *const cmds[] = {"mount /dev/vda1 /mnt",
                                       "mkdir '/mnt/새 폴더'",
                                       "echo '안녕하세요 Ditto' > '/mnt/새 폴더/인사.txt'",
                                       "seq 1 30000 > '/mnt/Numbers From Ditto.txt'",
                                       "mv /mnt/keep.txt '/mnt/sub/Renamed Keep.txt'",
                                       "echo appended >> /mnt/sub/inner.txt",
                                       "mv /mnt/old.txt /mnt/Old.TXT",
                                       "cat /mnt/OLD.txt",
                                       "umount /mnt"};
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        int st;
        char *out = ditto_run(&vm, cmds[i], 300, &st);
        if (st) {
            char *w = xasprintf("vvfat write-back: %s", cmds[i]);
            fail(w, out);
        }
    }
    if (!ditto_poweroff(&vm, 60)) {
        fail("vvfat write-back: Ditto did not power off", NULL);
        return;
    }
    struct buf numbers = {0};
    for (int i = 1; i <= 30000; i++) buf_printf(&numbers, "%d\n", i);
    struct {
        const char *path;
        const char *data;
    } want[] = {
        {"새 폴더/인사.txt", "안녕하세요 Ditto\n"},
        {"Numbers From Ditto.txt", (char *)numbers.data},
        {"sub/Renamed Keep.txt", "keep\n"},
        {"sub/inner.txt", "inner\nappended\n"},
        {"Old.TXT", "old\n"},
    };
    struct lines names = {0};
    struct buf datas = {0};
    size_t *lens = NULL;
    collect(d, "", &names, &datas, &lens);
    bool same = names.n == 5;
    struct buf detail = {0};
    for (size_t i = 0; i < 5; i++) {
        size_t off = 0, k;
        for (k = 0; k < names.n && strcmp(names.v[k], want[i].path); k++) off += lens[k];
        bool good = k < names.n && lens[k] == strlen(want[i].data) && !memcmp(datas.data + off, want[i].data, lens[k]);
        if (!good) {
            same = false;
            buf_printf(&detail, "%s%s: differs", detail.len ? "\n" : "", want[i].path);
        }
    }
    if (same) {
        ok("vvfat write-back: QEMU's FAT driver reads what Ditto wrote "
           "(Korean folder, 169 KB file, move, append, case-only rename)");
    } else {
        struct buf msg = {0};
        buf_adds(&msg, "got ");
        for (size_t i = 0; i < names.n; i++) buf_printf(&msg, "%s'%s'", i ? ", " : "[", names.v[i]);
        buf_printf(&msg, "]\n%s", detail.data ? (char *)detail.data : "");
        fail("vvfat write-back: the host directory differs", (char *)msg.data);
    }
}

static void corrupt(const char *tmp, const char *img)
{
    char *bad = xasprintf("%s/bad.img", tmp);
    copy_file(img, bad);
    char *la[] = {FATCHECK, "layout", bad, NULL};
    struct buf lay = {0};
    if (run_prog(la, &lay, ERR_NULL)) die("fatcheck layout failed");
    unsigned long long vbase;
    unsigned reserved, fat_size, bps, nfats;
    if (sscanf((char *)lay.data, "layout %llu %u %u %u %u", &vbase, &reserved, &fat_size, &bps, &nfats) != 5)
        die("fatcheck layout: %s", lay.data);
    uint32_t first = 0;
    for (char *line = strchr((char *)lay.data, '\n'), *next; line && *++line; line = next) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        unsigned f, size;
        char path[1024];
        if (sscanf(line, "%u %u %1023[^\n]", &f, &size, path) == 3 && !strcmp(path, "/ref/big.bin")) first = f;
        if (!next) break;
    }
    size_t len;
    uint8_t *data = read_file(bad, &len);
    uint64_t fat0 = vbase + (uint64_t)reserved * bps;
#define FAT16(c) get16(data + fat0 + (uint64_t)(c) * 2)
    /* a loop in big.bin's chain */
    uint32_t c2 = FAT16(FAT16(first));
    for (unsigned i = 0; i < nfats; i++) put16(data + vbase + (uint64_t)(reserved + i * fat_size) * bps + c2 * 2, first);
#undef FAT16
    /* a directory entry with this short name, at a 32-byte boundary */
    for (int k = 0; k < 2; k++) {
        const char *short_name = k ? "HELLO   TXT" : "README  TXT";
        uint8_t *p = data;
        while ((p = memmem(p, data + len - p, short_name, 11)) && (p - data - vbase) % 32) p++;
        if (!p) die("no %s on the volume", short_name);
        if (k) put16(p + 26, 0xFFF0);           /* HELLO.TXT starts past the end of the volume */
        else put32(p + 28, 1 << 20);            /* readme.txt claims 1 MB but owns one cluster */
    }
    write_file(bad, data, len);
    free(data);

    struct vm vm;
    const char *disks[] = {bad, NULL};
    boot(&vm, disks, NULL);
    int st;
    char *out = ditto_run(&vm, "mount /dev/vda1 /mnt", 300, &st);
    if (st) {
        fail("damaged volume: mount", out);
        vm_close(&vm);
        return;
    }
    static const char *const cmds[] = {"cat /mnt/ref/readme.txt", "cat /mnt/ref/HELLO.TXT", "cat /mnt/ref/big.bin > /dev/null",
                                       "/mnt/fsstress sum /mnt/ref", "touch /mnt/after-error", "echo still-alive"};
    struct buf text = {0};
    int sts[6];
    char *last = NULL;
    for (int k = 0; k < 6; k++) {
        out = ditto_try_run(&vm, cmds[k], 120, &sts[k]);
        if (!out) {
            char *w = xasprintf("damaged volume: no answer to %s", cmds[k]), *e = xasprintf("no answer to: %s", cmds[k]);
            fail(w, e);
            vm_close(&vm);
            return;
        }
        buf_printf(&text, "%s$ %s [%d]\n%s", k ? "\n" : "", cmds[k], sts[k], out);
        last = out;
    }
    char *low = xstrdup((char *)text.data);
    for (char *p = low; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p += 32;
    char *s = rstrip(xstrdup(last));
    while (*s == ' ' || *s == '\n') s++;
    if (has(low, "panic")) fail("damaged volume: the kernel panicked", (char *)text.data);
    else if (strcmp(s, "still-alive")) fail("damaged volume: the shell stopped answering", (char *)text.data);
    else if (!has((char *)text.data, "error") || sts[4] == 0)
        fail("damaged volume: the error was not reported, or the volume stayed writable", (char *)text.data);
    else ok("damaged volume (chain loop, short chain, cluster past the end): reported, now read-only, no hang");
    free(ditto_run(&vm, "umount /mnt", 300, &st));
    vm_close(&vm);
}

int main(int argc, char **argv)
{
    tool_name = "fattest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: fattest KERNEL INITRD FSSTRESS");
    KERNEL = argv[1], INITRD = argv[2], FSSTRESS = argv[3];
    FATCHECK = xasprintf("%s/fatcheck", env_or("DITTO_TOOLS", "build/host"));
    static const char *const need[] = {"qemu-img", "busybox"};
    for (int i = 0; i < 2; i++)
        if (!have_prog(need[i])) {
            printf("fattest: skipped, %s is missing\n", need[i]);
            return 0;
        }
    char *tmp = make_temp_dir("fattest-");
    volume(tmp, 12);
    char *img16 = volume(tmp, 16);
    volume(tmp, 32);
    floppy(tmp);
    writeback(tmp);
    if (img16) corrupt(tmp, img16);
    remove_tree(tmp);
    if (failures) printf("fattest: %d failures\n", failures);
    else printf("fattest: ok\n");
    return failures ? 1 : 0;
}

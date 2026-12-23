/*
 * ntfstest: checks Ditto's NTFS driver (read-only).
 *
 *   ntfstest build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress
 *
 * No NTFS implementation is installed on the build host (no ntfs-3g, no
 * mkntfs, no Linux kernel), so the volumes come from tools/mkntfs.c and
 * are cross-checked with the reader in tools/ntfs.c (ntfsls), both written
 * from the format's published description independently of the kernel
 * driver.  Neither has been checked against Windows; that is said in the
 * README too.
 *
 * Volumes:
 *
 *   A  4 KiB clusters, long and 8.3 names, a Korean label, LZNT1-compressed
 *      files, sparse files, scattered files, a file whose runs fill an
 *      attribute list and extension records, hard links, symbolic links
 *      (relative and absolute), junctions at two depths, a WSL symlink, an
 *      EFS-flagged file, and directories as B-trees three levels deep;
 *   B  512-byte clusters, POSIX names only, a fragmented MFT, compression
 *      units of 8 KiB, sizes around every cluster and record edge, and a
 *      directory of 3000 names in a B-tree grown the natural way;
 *   C  64 KiB clusters: index blocks smaller than a cluster.
 *
 * For each, Ditto must show the same tree as the host's (names, sizes,
 * CRC-32, link targets) and as ntfsls, the host's modification times,
 * case-insensitive and short-name lookups, link counts, sparse and
 * compressed block counts, free space as mkntfs left it, and refuse writes.
 *
 * Then damaged volumes: a torn MFT record, a broken first MFT record (read
 * through $MFTMirr), a broken boot sector (its backup), a run outside the
 * volume, a stale directory entry, an index B-tree that points back at
 * itself, and a volume Windows left dirty: each reported, nothing hangs.
 *
 * With NTFSTEST_VERBOSE set, a failure shows all its detail.
 *
 * SPDX-License-Identifier: MIT
 */
#include "ntfs.h"
#include "vm.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

static const char *KERNEL, *INITRD, *FSSTRESS;
static int failures;
static struct vm vm;

static void fail(const char *what, const char *detail)
{
    failures++;
    printf("ntfstest: FAIL: %s\n", what);
    if (detail && *detail) print_last_lines("    ", detail, getenv("NTFSTEST_VERBOSE") ? (size_t)-1 : 25);
}

static void ok(const char *what) { printf("ntfstest: ok    %s\n", what); }

__attribute__((format(printf, 2, 3))) static void failf(const char *detail, const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    fail(s, detail);
    free(s);
}

__attribute__((format(printf, 1, 2))) static void okf(const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    ok(s);
    free(s);
}

static char *tail(const char *s, size_t n)
{
    size_t l = strlen(s);
    return (char *)(l > n ? s + l - n : s);
}

/* ---- the reference trees ---- */

static uint64_t rng;

static uint8_t *rnd_bytes(size_t n)
{
    uint8_t *p = xmalloc(n + 1);
    for (size_t i = 0; i < n; i++) {
        uint64_t z = (rng += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        p[i] = z ^ (z >> 31);
    }
    return p;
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

static void put(const char *root, const char *rel, const void *data, size_t n, time_t mtime)
{
    char *p = xasprintf("%s/%s", root, rel), *slash = strrchr(p, '/');
    *slash = 0;
    mkdirs(p);
    *slash = '/';
    write_file(p, data, n);
    if (mtime) {
        struct utimbuf t = {mtime, mtime};
        utime(p, &t);
    }
    free(p);
}

static void put_buf(const char *root, const char *rel, struct buf *b)
{
    put(root, rel, b->data ? b->data : (uint8_t *)"", b->len, 0);
    buf_free(b);
}

static void put_rnd(const char *root, const char *rel, size_t n)
{
    uint8_t *d = rnd_bytes(n);
    put(root, rel, d, n, 0);
    free(d);
}

static void make_ref(const char *root, char variant)
{
    rng = 2026;
    struct buf b = {0};
    put(root, "readme.txt", "Ditto reads NTFS.\n", 18, 1700000000);
    put(root, "MixedCase.Txt", "mixed case\n", 11, 0);
    buf_adds(&b, "디토 운영체제의 한글 파일\n");
    put_buf(root, "한글 이름.txt", &b);
    for (int i = 0; i < 50; i++) buf_adds(&b, "문서\n");
    put_buf(root, "한글폴더/열다섯 글자를 훌쩍 넘는 아주 긴 한글 파일 이름.txt", &b);
    for (int i = 0; i < 300; i++) buf_adds(&b, "long\n");
    put_buf(root, "Long File Name With Spaces.document", &b);
    char c255[256];
    memset(c255, 'c', 255);
    c255[255] = 0;
    buf_adds(&b, "the longest name NTFS holds\n");
    put_buf(root, c255, &b);
    buf_adds(&b, "a surrogate pair in the name\n");
    put_buf(root, "emoji 🎉 name.txt", &b);
    put(root, "Sub Dir/nested/deeper/deepest/file.txt", "deep\n", 5, 0);
    put(root, "empty.dat", "", 0, 0);
    char *ed = xasprintf("%s/empty dir", root);
    mkdirs(ed);
    free(ed);
    static const int sizes[] = {1, 511, 512, 513, 600, 601, 1023, 1024, 1025, 4095, 4096, 4097, 65535, 65536, 65537, 131073};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        char *rel = xasprintf("sizes/size-%d.bin", sizes[i]);
        put_rnd(root, rel, sizes[i]);
        free(rel);
    }
    if (variant == 'A') {
        put_rnd(root, "big.bin", 3 * 1024 * 1024 + 321);
        for (int i = 0; i < 30000; i++) buf_printf(&b, "line %d of a log that compresses well\n", i);
        put_buf(root, "text.log", &b);
        uint8_t *r1 = rnd_bytes(70000), *r2 = rnd_bytes(5000);
        buf_add(&b, r1, 70000);
        for (int i = 0; i < 200000; i++) buf_addc(&b, 'z');
        buf_zero(&b, 140000);
        buf_add(&b, r2, 5000);
        free(r1), free(r2);
        put_buf(root, "mixed.cmp", &b);
        put_rnd(root, "scattered.bin", 300 * 1024);
        put_rnd(root, "listed.bin", 600 * 1024);
        buf_adds(&b, "head");
        buf_zero(&b, 9 * 1024 * 1024);
        for (int i = 0; i < 1000; i++) buf_adds(&b, "tail");
        buf_zero(&b, 2 * 1024 * 1024);
        put_buf(root, "sparse.img", &b);
        for (int i = 0; i < 100; i++) buf_adds(&b, "not really encrypted\n");
        put_buf(root, "secret.efs", &b);
        for (int i = 0; i < 250; i++) {
            for (int k = 0; k < i % 50 + 1; k++) buf_printf(&b, "%d\n", i);
            char *rel = xasprintf("many/file %04d.txt", i);
            put_buf(root, rel, &b);
            free(rel);
        }
        char *a = xasprintf("%s/readme.txt", root), *l = xasprintf("%s/Sub Dir/readme link.txt", root);
        if (link(a, l)) die_errno("link %s", l);
        free(a), free(l);
        static const char *const links[][2] = {{"readme.txt", "link-to-readme"},
                                               {"../../MixedCase.Txt", "Sub Dir/nested/up two"},
                                               {"/Sub Dir/nested/deeper", "Sub Dir/absolute"}};
        for (int i = 0; i < 3; i++) {
            char *p = xasprintf("%s/%s", root, links[i][1]);
            if (symlink(links[i][0], p)) die_errno("symlink %s", p);
            free(p);
        }
    } else if (variant == 'B') {
        for (int i = 0; i < 20000; i++) buf_printf(&b, "line %d of a log\n", i);
        put_buf(root, "text.log", &b);
        put_rnd(root, "big.bin", 1024 * 1024 + 7);
        for (int i = 0; i < 3000; i++) {
            char x[41];
            memset(x, 'x', i % 40);
            x[i % 40] = 0;
            char *rel = xasprintf("thousands/name-%05d-%s.txt", i, x);
            buf_printf(&b, "%d\n", i);
            put_buf(root, rel, &b);
            free(rel);
        }
    } else {
        put_rnd(root, "big.bin", 2 * 1024 * 1024 + 5);
        for (int i = 0; i < 400; i++) {
            for (int k = 0; k < 3; k++) buf_printf(&b, "%d\n", i);
            char *rel = xasprintf("many/file %04d.txt", i);
            put_buf(root, rel, &b);
            free(rel);
        }
    }
}

static const struct volume {
    char name;
    int size, cluster;
    const char *label;
    const char *opts[24];
} VOLUMES[] = {
    {'A', 96, 4096, "디토 NTFS",
     {"--dos", "--compress", "text.log", "--compress", "mixed.cmp", "--sparse", "sparse.img", "--frag", "scattered.bin",
      "--attrlist", "listed.bin", "--encrypt", "secret.efs", "--junction", "Documents and Settings=C:\\Users",
      "--junction", "Sub Dir/nested/to deeper=C:\\Sub Dir\\nested\\deeper", "--lxlink", "wsl-link=readme.txt",
      "--node-entries", "6", NULL}},
    {'B', 64, 512, "B", {"--frag-mft", "--compress", "text.log", NULL}},
    {'C', 128, 65536, "C", {NULL}},
};

/* ---- sums: "dir", "link" and "crc32 size" lines, sorted ---- */

struct lines {
    char **v;
    size_t n;
};

static void add_line(struct lines *l, char *s)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = s;
}

static void sort_lines(struct lines *l) { qsort(l->v, l->n, sizeof *l->v, cmp_strp); }

static void drop_ending(struct lines *l, const char *end)
{
    size_t k = 0;
    for (size_t i = 0; i < l->n; i++)
        if (!ends_with(l->v[i], end)) l->v[k++] = l->v[i];
    l->n = k;
}

static void walk_sum(const char *dir, const char *rel, int depth, struct lines *out)
{
    DIR *d = opendir(dir);
    if (!d) die_errno("%s", dir);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *p = xasprintf("%s/%s", dir, e->d_name), *r = xasprintf("%s/%s", rel, e->d_name);
        struct stat st;
        if (lstat(p, &st)) die_errno("%s", p);
        if (S_ISLNK(st.st_mode)) {
            char t[4096];
            ssize_t n = readlink(p, t, sizeof t - 1);
            t[n < 0 ? 0 : n] = 0;
            if (t[0] == '/') {
                struct buf b = {0};
                buf_reserve(&b, 0);
                for (int k = 0; k < depth; k++) buf_adds(&b, "../");
                buf_adds(&b, t + 1);
                add_line(out, xasprintf("link %s -> %s", r, (char *)b.data));
                buf_free(&b);
            } else {
                add_line(out, xasprintf("link %s -> %s", r, t));
            }
        } else if (S_ISDIR(st.st_mode)) {
            add_line(out, xasprintf("dir %s", r));
            walk_sum(p, r, depth + 1, out);
        } else {
            size_t n;
            uint8_t *data = read_file(p, &n);
            add_line(out, xasprintf("%08x %zu %s", crc32_ieee(data, n), n, r));
            free(data);
        }
        free(p), free(r);
    }
    closedir(d);
}

static struct lines host_sum(const char *root, const char *const *extra)
{
    struct lines l = {0};
    walk_sum(root, "", 0, &l);
    for (const char *const *x = extra; x && *x; x++) add_line(&l, xstrdup(*x));
    sort_lines(&l);
    return l;
}

static struct lines ntfsls_sum(const char *img)
{
    struct lines l = {0};
    struct ntfs v;
    if (!ntfs_open(&v, img)) die("%s: %s", img, v.error);
    size_t n;
    struct ntfs_item *items = ntfs_walk(&v, &n);
    for (size_t i = 0; i < n; i++) {
        struct ntfs_item *it = &items[i];
        if (!strcmp(it->kind, "dir")) {
            add_line(&l, xasprintf("dir %s", it->path));
        } else if (!strcmp(it->kind, "link")) {
            add_line(&l, xasprintf("link %s -> %s", it->path, it->target));
        } else {
            uint8_t *data = NULL;
            size_t len = 0;
            bool okr;
            NTFS_TRY(&v, okr, data = ntfs_stream(&v, it->recno, 0x80, "", &len));
            if (!okr || !data) continue;        /* a file that cannot be read is left out */
            add_line(&l, xasprintf("%08x %zu %s", crc32_ieee(data, len), len, it->path));
            free(data);
        }
    }
    ntfs_close(&v);
    sort_lines(&l);
    return l;
}

/* fsstress sum PATH in Ditto: the status, the sum lines, and all it said */
static struct lines ditto_sum(const char *path, int *st, char **out)
{
    char *c = xasprintf("/t/fsstress sum %s", path);
    char *raw = ditto_run(&vm, c, 600, st);
    free(c);
    /* the kernel's own messages out */
    struct buf b = {0};
    buf_reserve(&b, 0);
    regmatch_t m[1];
    const char *p = raw;
    while (re_find("ntfs: [^ \t\n]+: [^\n]*", p, m, 1)) {
        buf_add(&b, p, m[0].rm_so);
        p += m[0].rm_eo;
    }
    buf_adds(&b, p);
    free(raw);
    *out = (char *)b.data;
    struct lines l = {0};
    char *copy = xstrdup(*out);
    for (char *line = copy, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (re_find("^([0-9a-f]{8} [0-9]+|dir|link) /", line, NULL, 0)) add_line(&l, xstrdup(line));
    }
    free(copy);
    sort_lines(&l);
    return l;
}

static bool in_lines(const struct lines *l, const char *s) { return bsearch(&s, l->v, l->n, sizeof *l->v, cmp_strp) != NULL; }

static bool compare(const char *what, const struct lines *want, const struct lines *got, const char *out)
{
    bool same = want->n == got->n;
    for (size_t i = 0; same && i < want->n; i++) same = !strcmp(want->v[i], got->v[i]);
    if (same) {
        ok(what);
        return true;
    }
    struct buf d = {0};
    buf_reserve(&d, 0);
    int k = 0;
    for (size_t i = 0; i < want->n && k < 10; i++)
        if (!in_lines(got, want->v[i]) && (i == 0 || strcmp(want->v[i], want->v[i - 1])))
            buf_printf(&d, "%sonly on the host: %s", d.len ? "\n" : "", want->v[i]), k++;
    k = 0;
    for (size_t i = 0; i < got->n && k < 10; i++)
        if (!in_lines(want, got->v[i]) && (i == 0 || strcmp(got->v[i], got->v[i - 1])))
            buf_printf(&d, "%sonly in Ditto:    %s", d.len ? "\n" : "", got->v[i]), k++;
    if (out && *out) buf_printf(&d, "\n%s", tail(out, 1500));
    fail(what, (char *)d.data);
    buf_free(&d);
    return false;
}

/* ---- the machine ---- */

/* A small ext2 disk holding the static fsstress, mounted at /t. */
static char *tools_disk(const char *tmp)
{
    char *d = xasprintf("%s/tools", tmp), *f = xasprintf("%s/fsstress", d), *img = xasprintf("%s/tools.img", tmp);
    mkdirs(d);
    copy_file(FSSTRESS, f);
    char *argv[] = {"mke2fs", "-q", "-F", "-t", "ext2", "-d", d, img, "8M", NULL};
    struct buf o = {0};
    if (run_prog(argv, &o, ERR_MERGE)) die("mke2fs failed: %s", (char *)o.data);
    buf_free(&o);
    free(d), free(f);
    return img;
}

static void mkntfs_run(const char *img, const char *src, int size, int cluster, const char *label,
                       const char *const *opts, long *clusters, long *free_)
{
    struct argv a = {0};
    argv_addf(&a, "%s/mkntfs", env_or("DITTO_TOOLS", "build/host"));
    argv_add(&a, img);
    argv_addf(&a, "%d", size);
    argv_add(&a, "--from");
    argv_add(&a, src);
    argv_add(&a, "--cluster");
    argv_addf(&a, "%d", cluster);
    argv_add(&a, "--label");
    argv_add(&a, label);
    for (const char *const *o = opts; *o; o++) argv_add(&a, *o);
    struct buf out = {0};
    if (run_prog(argv_get(&a), &out, ERR_MERGE)) die("mkntfs failed: %s", (char *)out.data);
    regmatch_t m[4];
    if (!re_find("([0-9]+) clusters of ([0-9]+) bytes, ([0-9]+) free", (char *)out.data, m, 4)) die("mkntfs said %s", out.data);
    *clusters = atol((char *)out.data + m[1].rm_so);
    *free_ = atol((char *)out.data + m[3].rm_so);
    buf_free(&out);
}

static void boot(const char *img, const char *tools)
{
    const char *disks[] = {tools, img, NULL};
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .disks = disks};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    free(ditto_run(&vm, "mkdir -p /t /mnt", 300, NULL));
    free(ditto_run(&vm, "mount /dev/vda /t", 300, NULL));
}

static char *run(const char *cmd, int *st) { return ditto_run(&vm, cmd, 300, st); }

static char *strip(char *s)
{
    while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') s++;
    return rstrip(s);
}

static char *check_volume(const char *tmp, const struct volume *v, const char *tools)
{
    char *src = xasprintf("%s/src%c", tmp, v->name), *img = xasprintf("%s/%c.img", tmp, v->name);
    mkdirs(src);
    make_ref(src, v->name);
    long clusters, free_;
    mkntfs_run(img, src, v->size, v->cluster, v->label, v->opts, &clusters, &free_);
    static const char *const extra_a[] = {"link /Documents and Settings -> Users",
                                          "link /Sub Dir/nested/to deeper -> ../../Sub Dir/nested/deeper",
                                          "link /wsl-link -> readme.txt", NULL};
    bool is_a = v->name == 'A';
    struct lines want = host_sum(src, is_a ? extra_a : NULL);
    char *tag = xasprintf("%c (%d-byte clusters)", v->name, v->cluster);
    struct lines ls_view = ntfsls_sum(img), ls_cmp = want;
    ls_cmp.v = xmalloc((want.n + 1) * sizeof *ls_cmp.v);
    memcpy(ls_cmp.v, want.v, want.n * sizeof *want.v);
    if (is_a) {
        drop_ending(&ls_cmp, "/secret.efs");
        drop_ending(&ls_view, "/secret.efs");
    }
    char *w = xasprintf("%s: ntfsls, read separately on the host, sees the host's tree", tag);
    compare(w, &ls_cmp, &ls_view, NULL);
    free(w);
    boot(img, tools);
    int st;
    char *out = run("mount /dev/vdb /mnt", &st), *quoted = xasprintf("\"%s\"", v->label);
    if (st || !has(out, "read-only") || !has(out, quoted)) {
        failf(out, "%s: mount", tag);
        vm_close(&vm);
        return NULL;
    }
    free(out), free(quoted);
    okf("%s: mounted read-only, label read", tag);
    struct lines got = ditto_sum("/mnt", &st, &out), want_cmp = want;
    want_cmp.v = xmalloc((want.n + 1) * sizeof *want_cmp.v);
    memcpy(want_cmp.v, want.v, want.n * sizeof *want.v);
    if (is_a) {
        /* The EFS file lists but can't be read: fsstress reports it. */
        if (!has(out, "secret.efs")) fail("A: the EFS-flagged file is listed", tail(out, 800));
        drop_ending(&got, "/secret.efs");
        drop_ending(&want_cmp, "/secret.efs");
    }
    w = xasprintf("%s: every name, size, CRC-32 and link target as the host has them", tag);
    compare(w, &want_cmp, &got, st && !is_a ? out : "");
    free(w), free(out);

    out = run("stat -c '%Y' /mnt/readme.txt", &st);
    if (!strcmp(strip(out), "1700000000")) okf("%s: modification time read back", tag);
    else failf(out, "%s: modification time", tag);
    free(out);
    out = run("cat /mnt/README.TXT /mnt/mixedcase.txt /mnt/SUB\\ DIR/Nested/DEEPER/deepest/File.txt", &st);
    if (st == 0 && !strcmp(out, "Ditto reads NTFS.\nmixed case\ndeep")) okf("%s: names found without regard to case", tag);
    else failf(out, "%s: case-insensitive lookups", tag);
    free(out);
    out = run("df -k /mnt | tail -1", &st);
    {
        char f[4][64] = {"", "", "", ""};
        int nf = sscanf(out, "%63s %63s %63s %63s", f[0], f[1], f[2], f[3]);
        long total = clusters * v->cluster / 1024, fr = free_ * v->cluster / 1024;
        char *e1, *e3;
        long t1 = nf >= 4 ? strtol(f[1], &e1, 10) : -1, t3 = nf >= 4 ? strtol(f[3], &e3, 10) : -1;
        if (nf >= 4 && !*e1 && !*e3 && t1 == total && t3 == fr) {
            okf("%s: df shows the size and free space mkntfs left", tag);
        } else {
            char *d = xasprintf("%s\nwant %ld total, %ld free", out, total, fr);
            failf(d, "%s: df", tag);
            free(d);
        }
    }
    free(out);
    static const char *const writes[] = {"touch /mnt/new", "sh -c 'echo x > /mnt/readme.txt'", "mkdir /mnt/d",
                                         "rm /mnt/readme.txt", "mv /mnt/readme.txt /mnt/r2"};
    bool refused[5], all = true;
    for (int i = 0; i < 5; i++) {
        int s2;
        free(run(writes[i], &s2));
        refused[i] = s2 != 0;
        all &= refused[i];
    }
    out = run("ls /mnt/new /mnt/d /mnt/r2; cat /mnt/readme.txt", &st);
    {
        char *copy = rstrip(xstrdup(out));
        if (all && ends_with(copy, "Ditto reads NTFS.")) {
            okf("%s: writes refused, nothing changed (read-only)", tag);
        } else {
            char *d = xasprintf("[%s, %s, %s, %s, %s]\n%s", refused[0] ? "True" : "False", refused[1] ? "True" : "False",
                                refused[2] ? "True" : "False", refused[3] ? "True" : "False",
                                refused[4] ? "True" : "False", out);
            failf(d, "%s: writes refused", tag);
            free(d);
        }
        free(copy);
    }
    free(out);

    if (is_a) {
        out = run("cat /mnt/LONGFI~1.DOC | head -1; ls /mnt | grep -c '~'", &st);
        if (starts_with(out, "long\n0") && (out[6] == 0 || out[6] == '\n'))
            ok("A: an 8.3 short name finds the file, and listings don't show short names");
        else
            fail("A: short names", out);
        free(out);
        out = run("stat -c '%i %h' /mnt/readme.txt '/mnt/Sub Dir/readme link.txt'", &st);
        {
            char *nl = strchr(out, '\n');
            bool same = nl && !strncmp(out, nl + 1, nl - out) && (nl[1 + (nl - out)] == 0 || nl[1 + (nl - out)] == '\n') &&
                        nl - out >= 2 && !strncmp(nl - 2, " 2", 2);
            if (same) ok("A: hard links: one inode, link count 2");
            else fail("A: hard links", out);
        }
        free(out);
        out = run("stat -c '%s %b' /mnt/sparse.img /mnt/text.log /mnt/big.bin", &st);
        {
            long r[3][2];
            int nr = 0;
            bool parsed = true;
            char *copy = xstrdup(out);
            for (char *line = copy, *next; line; line = next) {
                next = strchr(line, '\n');
                if (next) *next++ = 0;
                long a, b;
                char extra;
                if (sscanf(line, "%ld %ld %c", &a, &b, &extra) != 2) {
                    parsed = false;
                    continue;
                }
                if (nr < 3) r[nr][0] = a, r[nr][1] = b;
                nr++;
            }
            free(copy);
            if (parsed && nr == 3 && r[0][1] * 512 < 64 * 1024 && r[1][1] * 512 < r[1][0] / 2 && r[2][1] * 512 >= r[2][0])
                ok("A: sparse and compressed files take fewer blocks than their size");
            else
                fail("A: block counts", out);
        }
        free(out);
        out = run("cat /mnt/secret.efs", &st);
        if (st && (has(out, "허가 거부") || has(out, "Permission denied") || has(out, "권한")))
            ok("A: an EFS-encrypted file says permission denied, with a message");
        else
            fail("A: EFS file", out);
        free(out);
        out = run("ls /mnt/many | wc -l; ls -la /mnt/many/file\\ 0123.txt /mnt/MANY/FILE\\ 0249.TXT", &st);
        {
            char *nl = strchr(out, '\n');
            char *first = nl ? xstrndup(out, nl - out) : xstrdup(out);
            if (!strcmp(strip(first), "250") && st == 0) ok("A: a directory in a three-level B-tree: listed whole, found by name");
            else fail("A: deep B-tree", out);
            free(first);
        }
        free(out);
        out = run("cat '/mnt/Sub Dir/nested/to deeper/deepest/file.txt' '/mnt/Sub Dir/absolute/deepest/file.txt'", &st);
        if (!strcmp(out, "deep\ndeep")) ok("A: a junction and an absolute symlink lead where Windows would, relative to the mount");
        else fail("A: junction paths", out);
        free(out);
    }
    if (v->name == 'B') {
        char x[40];
        memset(x, 'X', 2999 % 40);
        x[2999 % 40] = 0;
        char *c = xasprintf("ls /mnt/thousands | wc -l; cat /mnt/thousands/NAME-02999-%s.TXT", x);
        out = run(c, &st);
        if (!strcmp(out, "3000\n2999")) ok("B: 3000 names in one directory: listed whole, found by name");
        else fail("B: big directory", out);
        free(out), free(c);
    }
    out = run("umount /mnt && echo gone", &st);
    if (!has(out, "gone")) failf(out, "%s: umount", tag);
    free(out);
    vm_close(&vm);
    free(src), free(tag);
    return img;
}

/* ---- damaged volumes ---- */

static uint8_t *read_img(const char *img, size_t *n) { return read_file(img, n); }

/* fn(record bytes, without fixups) and the record written back with fixups */
static void patch_record(const char *img, uint64_t n, void (*fn)(uint8_t *rec))
{
    struct ntfs v;
    if (!ntfs_open(&v, img)) die("%s: %s", img, v.error);
    uint64_t pos = ntfs_record_pos(&v, n);
    size_t len;
    uint8_t *data = read_img(img, &len);
    uint8_t *rec = data + pos;
    ntfs_fixup_read(&v, rec, v.rec);
    fn(rec);
    ntfs_fixup_write(rec, 1);
    write_file(img, data, len);
    free(data);
    ntfs_close(&v);
}

static uint64_t recno_of(const char *img, const char *path)
{
    struct ntfs v;
    if (!ntfs_open(&v, img)) die("%s: %s", img, v.error);
    uint64_t n = 5;
    char *copy = xstrdup(path), *save;
    for (char *part = strtok_r(copy, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
        size_t ne;
        struct ntfs_entry *e = ntfs_entries(&v, n, &ne);
        bool found = false;
        for (size_t i = 0; i < ne && !found; i++)
            if (!strcmp(e[i].name, part)) n = e[i].ref & ((1ull << 48) - 1), found = true;
        if (!found) die("%s: no %s", img, path);
    }
    free(copy);
    ntfs_close(&v);
    return n;
}

static size_t first_attr(const uint8_t *rec, uint32_t type)
{
    size_t p = get16(rec + 20);
    for (;;) {
        uint32_t t = get32(rec + p), ln = get32(rec + p + 4);
        if (t == type) return p;
        if (t == 0xFFFFFFFF || !ln) die("no attribute 0x%x", type);
        p += ln;
    }
}

static void far(uint8_t *rec)
{
    size_t p = first_attr(rec, 0x80);
    uint16_t ro = get16(rec + p + 32);
    uint8_t h = rec[p + ro];
    int lb = h & 15, ob = h >> 4;
    uint64_t big = ((uint64_t)1 << (8 * ob - 1)) - 1;
    for (int i = 0; i < ob; i++) rec[p + ro + 1 + lb + i] = big >> (8 * i);
}

static void stale(uint8_t *rec) { put16(rec + 16, 77); }

static char *copy_img(const char *tmp, const char *base, const char *name)
{
    char *p = xasprintf("%s/%s", tmp, name);
    copy_file(base, p);
    return p;
}

struct dcase {
    const char *what;
    char *img;
    const char *cmd;
    const char *needles[2];
};

static void damaged(const char *tmp, const char *base, const char *tools)
{
    struct dcase cases[7];
    int nc = 0;
    size_t len;
    uint8_t *data;

    /* 1. a torn record: one sector's last bytes don't match the update sequence */
    char *a = copy_img(tmp, base, "torn.img");
    {
        uint64_t n = recno_of(a, "big.bin");
        struct ntfs v;
        if (!ntfs_open(&v, a)) die("%s: %s", a, v.error);
        uint64_t pos = ntfs_record_pos(&v, n);
        ntfs_close(&v);
        data = read_img(a, &len);
        data[pos + 510] ^= 0x55;
        write_file(a, data, len);
        free(data);
    }
    cases[nc++] = (struct dcase){"a torn MFT record", a, "cat /mnt/big.bin > /dev/null; cat /mnt/readme.txt",
                                 {"torn write", "Ditto reads NTFS."}};

    /* 2. the first MFT record damaged: read $MFT's runs from $MFTMirr */
    char *b = copy_img(tmp, base, "mirr.img");
    {
        struct ntfs v;
        if (!ntfs_open(&v, b)) die("%s: %s", b, v.error);
        uint64_t pos = v.mft_lcn * v.cs;
        ntfs_close(&v);
        data = read_img(b, &len);
        memcpy(data + pos, "BAAD", 4);
        write_file(b, data, len);
        free(data);
    }
    cases[nc++] = (struct dcase){"the first MFT record broken", b, "cat /mnt/readme.txt", {"trying $MFTMirr", "Ditto reads NTFS."}};

    /* 3. the boot sector broken: its backup in the last sector */
    char *c = copy_img(tmp, base, "boot.img");
    data = read_img(c, &len);
    data[11] = data[12] = 0;
    write_file(c, data, len);
    free(data);
    cases[nc++] = (struct dcase){"the boot sector broken", c, "cat /mnt/readme.txt", {"using its backup", "Ditto reads NTFS."}};

    /* 4. a run pointing outside the volume */
    char *d = copy_img(tmp, base, "run.img");
    patch_record(d, recno_of(d, "scattered.bin"), far);
    cases[nc++] = (struct dcase){"a run outside the volume", d, "cat /mnt/scattered.bin > /dev/null; cat /mnt/readme.txt",
                                 {"outside the volume", "Ditto reads NTFS."}};

    /* 5. a stale entry: the record's sequence number moved on */
    char *e = copy_img(tmp, base, "stale.img");
    patch_record(e, recno_of(e, "MixedCase.Txt"), stale);
    cases[nc++] = (struct dcase){"a stale directory entry", e, "cat /mnt/MixedCase.Txt; cat /mnt/readme.txt",
                                 {"is stale", "Ditto reads NTFS."}};

    /* 6. an index block whose subnodes point back at itself */
    char *f = copy_img(tmp, base, "loop.img");
    {
        uint64_t n = recno_of(f, "many");
        struct ntfs v;
        if (!ntfs_open(&v, f)) die("%s: %s", f, v.error);
        struct ntfs_attrs attrs = ntfs_all_attrs(&v, n);
        struct ntfs_attr *ia = NULL;
        for (size_t i = 0; i < attrs.n && !ia; i++)
            if (attrs.v[i].type == 0xA0) ia = &attrs.v[i];
        if (!ia) die("many: no $INDEX_ALLOCATION");
        data = read_img(f, &len);
        int64_t *clusters = NULL;
        size_t ncl = 0;
        for (size_t r = 0; r < ia->nruns; r++)
            for (uint64_t k = 0; k < ia->runs[r].n; k++) {
                clusters = xrealloc(clusters, (ncl + 1) * sizeof *clusters);
                clusters[ncl++] = ia->runs[r].lcn + k;
            }
        uint64_t per = v.idx / v.cs;
        bool looped = false;
        for (uint64_t bi = 0; per && bi < ncl / per && !looped; bi++) {
            uint64_t pos = clusters[bi * per] * v.cs;
            uint8_t *blk = xmalloc(v.idx);
            memcpy(blk, data + pos, v.idx);
            ntfs_fixup_read(&v, blk, v.idx);
            if (memcmp(blk, "INDX", 4) || !(blk[24 + 12] & 1)) {
                free(blk);
                continue;
            }
            uint64_t own = get64(blk + 16);
            uint32_t eo = get32(blk + 24), tot = get32(blk + 28);
            for (size_t p = 24 + eo; p < 24 + tot;) {
                uint16_t ln = get16(blk + p + 8), fl = get16(blk + p + 12);
                if (fl & 1) put64(blk + p + ln - 8, own);
                if (fl & 2) break;
                p += ln;
            }
            ntfs_fixup_write(blk, 1);
            memcpy(data + pos, blk, v.idx);
            free(blk);
            looped = true;
        }
        if (!looped) die("no inner index node to loop");
        write_file(f, data, len);
        free(data), free(clusters);
        ntfs_close(&v);
    }
    cases[nc++] = (struct dcase){"an index B-tree that loops", f,
                                 "ls /mnt/many/zzz-missing; ls /mnt/many > /dev/null; cat /mnt/readme.txt",
                                 {"levels (a loop?)", "Ditto reads NTFS."}};

    /* 7. Windows didn't shut down cleanly */
    char *g = xasprintf("%s/dirty.img", tmp), *src = xasprintf("%s/srcdirty", tmp);
    mkdirs(src);
    put(src, "readme.txt", "Ditto reads NTFS.\n", 18, 0);
    static const char *const dirty[] = {"--dirty", NULL};
    long cl, fr;
    mkntfs_run(g, src, 16, 4096, "dirty", dirty, &cl, &fr);
    cases[nc++] = (struct dcase){"a volume Windows left dirty", g, "cat /mnt/readme.txt",
                                 {"didn't shut this volume down cleanly", "Ditto reads NTFS."}};

    for (int i = 0; i < nc; i++) {
        boot(cases[i].img, tools);
        int st, s2, s3;
        char *o1 = ditto_try_run(&vm, "mount /dev/vdb /mnt", 300, &st), *o2 = o1 ? ditto_try_run(&vm, cases[i].cmd, 60, &s2) : NULL,
             *o3 = o2 ? ditto_try_run(&vm, "dmesg | grep ntfs | tail -8", 300, &s3) : NULL;
        if (!o3) {
            char *w = xasprintf("damaged: %s: no answer (a hang?)", cases[i].what);
            fail(w, "no answer");
            free(w);
        } else {
            char *text = xasprintf("%s%s%s", o1, o2, o3);
            struct buf missing = {0};
            buf_adds(&missing, "[");
            int nm = 0;
            for (int k = 0; k < 2; k++)
                if (!has(text, cases[i].needles[k])) buf_printf(&missing, "%s'%s'", nm++ ? ", " : "", cases[i].needles[k]);
            buf_adds(&missing, "]");
            if (st == 0 && !nm) {
                okf("damaged: %s: reported, the rest still reads, no hang", cases[i].what);
            } else {
                char *dd = xasprintf("missing %s\n%s", (char *)missing.data, text), *w = xasprintf("damaged: %s", cases[i].what);
                fail(w, dd);
                free(dd), free(w);
            }
            buf_free(&missing);
            free(text);
        }
        free(o1), free(o2), free(o3);
        vm_close(&vm);
    }
}

int main(int argc, char **argv)
{
    tool_name = "ntfstest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: ntfstest KERNEL INITRD FSSTRESS");
    KERNEL = argv[1], INITRD = argv[2], FSSTRESS = argv[3];
    char *tmp = make_temp_dir("ntfstest.");
    char *tools = tools_disk(tmp), *base = NULL;
    for (int i = 0; i < 3; i++) {
        char *img = check_volume(tmp, &VOLUMES[i], tools);
        if (VOLUMES[i].name == 'A') base = img;
    }
    if (base) damaged(tmp, base, tools);
    remove_tree(tmp);
    if (failures) printf("ntfstest: %d failures\n", failures);
    else printf("ntfstest: ok\n");
    return failures ? 1 : 0;
}

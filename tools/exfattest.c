/*
 * exfattest: checks Ditto's exFAT driver.
 *
 *   exfattest build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress
 *
 * No exFAT implementation is installed on the build host (no exfatprogs,
 * no Linux kernel to mount with), so the two other parties here are
 * written from Microsoft's exFAT specification for this test,
 * independently of the kernel driver: tools/mkexfat.c formats and fills
 * volumes, and tools/exfatcheck.c (tools/exfat.c) checks them and copies
 * their files out.
 *
 * Volumes:
 *
 *   A  4 KiB clusters, contiguous ("no FAT chain") files and directories
 *      as Windows writes them, times recorded at UTC-5, a Korean label,
 *      and a file whose valid data length is shorter than its size;
 *   B  512-byte clusters, every other file and directory in a scattered
 *      FAT chain, times recorded at UTC+9;
 *   C  128 KiB clusters.
 *
 * For each, Ditto must read every file (names, sizes, CRC-32) as the host
 * has them, give back the host's modification times whatever offset they
 * were written with, find names without regard to case, and, after
 * fsstress, appends that turn a contiguous file into a chain, a case-only
 * rename, a move, and deletions, leave a volume exfatcheck calls clean,
 * with the free count Ditto reports, and whose files are what Ditto showed.
 *
 * Then: a full volume (ENOSPC, then deleting gives everything back), a
 * boot region with a broken checksum (mounted from the backup, read-only),
 * and a damaged volume (a chain that leaves the volume, a contiguous file
 * past the end, a broken entry set checksum): Ditto must report it, go
 * read-only and keep working.
 *
 * With EXFATTEST_VERBOSE set, a failure shows all its detail.
 *
 * SPDX-License-Identifier: MIT
 */
#include "exfat.h"
#include "vm.h"

#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

static const char *KERNEL, *INITRD, *FSSTRESS;
static int failures;
static struct vm vm;

static void fail(const char *what, const char *detail)
{
    failures++;
    printf("exfattest: FAIL: %s\n", what);
    if (detail && *detail) print_last_lines("    ", detail, getenv("EXFATTEST_VERBOSE") ? (size_t)-1 : 25);
}

static void ok(const char *what) { printf("exfattest: ok    %s\n", what); }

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

/* ---- the reference files ---- */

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

static void puts_(const char *root, const char *rel, const char *text) { put(root, rel, text, strlen(text), 0); }

static void make_ref(const char *root, bool big)
{
    rng = 2026;
    put(root, "readme.txt", "Ditto reads exFAT.\n", 19, 1700000000);
    puts_(root, "MixedCase.Txt", "mixed case\n");
    puts_(root, "한글 이름.txt", "디토 운영체제의 한글 파일\n");
    struct buf b = {0};
    for (int i = 0; i < 50; i++) buf_adds(&b, "문서\n");
    put(root, "한글폴더/열다섯 글자를 훌쩍 넘는 아주 긴 한글 파일 이름.txt", b.data, b.len, 0);
    buf_free(&b);
    char name[300];
    memset(name, 'a', 15);
    strcpy(name + 15, ".txt");
    puts_(root, name, "fifteen and more\n");
    memset(name, 'b', 15);
    name[15] = 0;
    puts_(root, name, "exactly fifteen units\n");
    memset(name, 'c', 255);
    name[255] = 0;
    puts_(root, name, "the longest name exFAT holds\n");
    puts_(root, "emoji 🎉 name.txt", "a surrogate pair in the name\n");
    puts_(root, "Sub Dir/nested/deeper/deepest/file.txt", "deep\n");
    put(root, "empty.dat", "", 0, 0);
    uint8_t *vdl = xcalloc(25000, 1);
    memset(vdl, 'V', 5000);
    put(root, "vdl.bin", vdl, 25000, 0);
    free(vdl);
    static const int sizes[] = {1, 511, 512, 513, 4095, 4096, 4097, 131071, 131072, 131073};
    for (int i = 0; i < 10; i++) {
        uint8_t *d = rnd_bytes(sizes[i]);
        char *rel = xasprintf("sizes/size-%d.bin", sizes[i]);
        put(root, rel, d, sizes[i], 0);
        free(rel), free(d);
    }
    for (int i = 0; i < 150; i++) {
        struct buf t = {0};
        for (int k = 0; k <= i; k++) buf_printf(&t, "%d\n", i);
        char *rel = xasprintf("many/file number %03d.txt", i);
        put(root, rel, t.data, t.len, 0);
        free(rel);
        buf_free(&t);
    }
    if (big) {
        size_t n = 5 * 1024 * 1024 + 321;
        uint8_t *d = rnd_bytes(n);
        put(root, "big.bin", d, n, 0);
        free(d);
    }
}

/* ---- sums: "dir /path" and "crc32 size /path" lines, sorted ---- */

struct lines {
    char **v;
    size_t n;
};

static void add_line(struct lines *l, char *s)
{
    l->v = xrealloc(l->v, (l->n + 1) * sizeof *l->v);
    l->v[l->n++] = s;
}

static void free_lines(struct lines *l)
{
    for (size_t i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = 0;
}

static void walk_sum(const char *dir, const char *rel, struct lines *out)
{
    DIR *d = opendir(dir);
    if (!d) die_errno("%s", dir);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *p = xasprintf("%s/%s", dir, e->d_name), *r = xasprintf("%s/%s", rel, e->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            add_line(out, xasprintf("dir %s", r));
            walk_sum(p, r, out);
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

static struct lines host_sum(const char *root)
{
    struct lines l = {0};
    walk_sum(root, "", &l);
    qsort(l.v, l.n, sizeof *l.v, cmp_strp);
    return l;
}

/* fsstress sum PATH in Ditto: its status, the sum lines, and all it said */
static struct lines ditto_sum(const char *path, int *st, char **out)
{
    char *c = xasprintf("/mnt/fsstress sum %s", path);
    *out = ditto_run(&vm, c, 600, st);
    free(c);
    struct lines l = {0};
    char *copy = xstrdup(*out);
    for (char *line = copy, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (re_find("^([0-9a-f]{8} [0-9]+|dir) /", line, NULL, 0)) add_line(&l, xstrdup(line));
    }
    free(copy);
    qsort(l.v, l.n, sizeof *l.v, cmp_strp);
    return l;
}

static bool in_lines(const struct lines *l, const char *s)
{
    return bsearch(&s, l->v, l->n, sizeof *l->v, cmp_strp) != NULL;
}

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
            buf_printf(&d, "%sonly in Ditto:   %s", d.len ? "\n" : "", got->v[i]), k++;
    if (out && *out) buf_printf(&d, "\n%s", out);
    fail(what, (char *)d.data);
    buf_free(&d);
    return false;
}

/* the free clusters Ditto's mount message gives, -1 when none */
static long free_from(const char *out)
{
    regmatch_t m[3];
    for (const char *p = out; re_find("exfat: [^ \t\n]+: mounted", p, m, 1); p += m[0].rm_eo) {
        const char *rest = p + m[0].rm_eo, *eol = strchr(rest, '\n');
        char *line = eol ? xstrndup(rest, eol - rest) : xstrdup(rest);
        long r = -1;
        if (re_find("([0-9]+) of ([0-9]+) free", line, m, 3)) r = atol(line + m[1].rm_so);
        free(line);
        return r;
    }
    return -1;
}

static const char *tools(void) { return env_or("DITTO_TOOLS", "build/host"); }

static void mkexfat(const char *img, int size_mb, const char *const *args)
{
    struct argv a = {0};
    argv_addf(&a, "%s/mkexfat", tools());
    argv_add(&a, img);
    argv_addf(&a, "%d", size_mb);
    for (const char *const *p = args; *p; p++) argv_add(&a, *p);
    struct buf o = {0};
    if (run_prog(argv_get(&a), &o, ERR_MERGE)) die("mkexfat failed: %s", (char *)o.data);
    buf_free(&o);
}

/* exfatcheck check: its status, the free count (-1: none), what it said */
static int check(const char *img, long *free_, char **out)
{
    struct argv a = {0};
    argv_addf(&a, "%s/exfatcheck", tools());
    argv_add(&a, "check");
    argv_add(&a, img);
    struct buf o = {0};
    int r = run_prog(argv_get(&a), &o, ERR_NULL);
    regmatch_t m[2];
    *free_ = re_find("([0-9]+) free", (char *)o.data, m, 2) ? atol((char *)o.data + m[1].rm_so) : -1;
    *out = (char *)o.data;
    return r;
}

static char *run(const char *cmd, double t, int *st) { return ditto_run(&vm, cmd, t, st); }

static void boot(const char *img)
{
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .disks = disks};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
}

static uint8_t *read_or_null(const char *dir, const char *rel, size_t *n)
{
    char *p = xasprintf("%s/%s", dir, rel);
    uint8_t *d = try_read_file(p, n);
    free(p);
    return d;
}

static bool file_is(const char *dir, const char *rel, const void *want, size_t wl)
{
    size_t n;
    uint8_t *d = read_or_null(dir, rel, &n);
    bool same = d && n == wl && !memcmp(d, want, wl);
    free(d);
    return same;
}

static bool exists(const char *dir, const char *rel)
{
    char *p = xasprintf("%s/%s", dir, rel);
    struct stat st;
    bool e = lstat(p, &st) == 0;
    free(p);
    return e;
}

/* "+g" of an offset in hours, as UTC-5 or UTC+9 or UTC+0 */
static char *tz_str(int quarters)
{
    double h = quarters / 4.0;
    return xasprintf("%+g", h);
}

static char *volume(const char *tmp, const char *name, int size_mb, int cluster, int tz, bool chains, bool fsstress)
{
    char *src = xasprintf("%s/src%s", tmp, name), *ref = xasprintf("%s/ref", src);
    make_ref(ref, true);
    char *fs = xasprintf("%s/fsstress", src);
    copy_file(FSSTRESS, fs);
    free(fs);
    char *img = xasprintf("%s/%s.img", tmp, name), *cl = xasprintf("%d", cluster), *tzs = xasprintf("%d", tz);
    const char *args[] = {"--from", src, "--cluster", cl, "--tz", tzs, "--label", "디토 exFAT", "--vdl", "vdl.bin=5000",
                          chains ? "--chains" : NULL, NULL};
    mkexfat(img, size_mb, args);
    long fr;
    char *out;
    if (check(img, &fr, &out)) {
        failf(out, "%s: exfatcheck finds problems on the freshly made volume", name);
        return NULL;
    }
    free(out);
    char *tzh = tz_str(tz);
    char *what = xasprintf("%s (%d-byte clusters, %s, UTC%s)", name, cluster, chains ? "scattered chains" : "contiguous", tzh);
    int st, st2;
    boot(img);
    out = run("mount /dev/vda /mnt", 300, &st);
    if (st || free_from(out) < 0 || !has(out, "디토 exFAT")) {
        failf(out, "%s: mount", what);
        vm_close(&vm);
        return NULL;
    }
    free(out);
    okf("%s: mounted, label read", what);
    struct lines want = host_sum(ref);
    struct lines lines = ditto_sum("/mnt/ref", &st, &out);
    char *cw = xasprintf("%s: reads every file mkexfat wrote (names up to 255 units, Korean, a surrogate pair, sizes "
                         "around cluster edges, valid data length)",
                         name);
    compare(cw, &want, &lines, st ? out : "");
    free(cw), free(out);
    free_lines(&want), free_lines(&lines);
    char *readme = xasprintf("%s/readme.txt", ref);
    struct stat sb;
    stat(readme, &sb);
    free(readme);
    out = run("stat -c %Y /mnt/ref/readme.txt", 300, &st);
    char *s = rstrip(out);
    while (*s == ' ' || *s == '\n') s++;
    char *wants = xasprintf("%lld", (long long)sb.st_mtime);
    if (strcmp(s, wants))
        failf(NULL, "%s: modification time written at UTC%s: Ditto says %s, the host %s", name, tzh, s, wants);
    else
        okf("%s: modification time written at UTC%s reads back as the host's", name, tzh);
    free(out), free(wants);
    out = run("cat /mnt/REF/MIXEDCASE.TXT /mnt/ref/한글폴더/열다섯*", 300, &st);
    if (st || !has(out, "mixed case")) failf(out, "%s: names found without regard to case", name);
    else okf("%s: names found without regard to case", name);
    free(out);
    if (fsstress) {
        out = run("/mnt/fsstress write /mnt fat", 900, &st);
        if (st) failf(out, "%s: fsstress write", name);
        free(out);
        free(run("umount /mnt", 300, NULL));
        out = run("mount /dev/vda /mnt", 300, &st);
        char *out2 = run("/mnt/fsstress verify /mnt fat", 900, &st2);
        if (st || st2) {
            char *dd = xasprintf("%s\n%s", out, out2);
            failf(dd, "%s: fsstress verify after a remount", name);
            free(dd);
        } else {
            okf("%s: fsstress wrote, remounted and verified", name);
        }
        free(out), free(out2);
    }
    char c255[256];
    memset(c255, 'c', 255);
    c255[255] = 0;
    char *rm255 = xasprintf("rm /mnt/ref/%s", c255);
    const char *cmds[] = {"seq 1 3000 >> /mnt/ref/readme.txt",          /* contiguous -> chain */
                          "cat /mnt/ref/sizes/size-4097.bin >> /mnt/ref/sizes/size-4096.bin",
                          "echo more >> /mnt/ref/vdl.bin",              /* zeros past the valid length first */
                          "mv /mnt/ref/MixedCase.Txt /mnt/ref/mixedcase.txt",
                          "mkdir /mnt/ref/Photos && echo p > /mnt/ref/Photos/p && mv /mnt/ref/Photos /mnt/ref/photos",
                          "mv '/mnt/ref/한글 이름.txt' '/mnt/ref/한글폴더/옮긴 이름.txt'",
                          rm255,
                          "rm -r '/mnt/ref/Sub Dir'",
                          "mkdir /mnt/ref/new && echo new > /mnt/ref/new/file"};
    for (size_t i = 0; i < sizeof cmds / sizeof cmds[0]; i++) {
        out = run(cmds[i], 300, &st);
        if (st) failf(out, "%s: %.60s", name, cmds[i]);
        free(out);
    }
    free(rm255);
    struct lines whole = ditto_sum("/mnt", &st, &out);
    if (st) failf(out, "%s: read the whole volume", name);
    free(out);
    free(run("umount /mnt", 300, NULL));
    out = run("mount /dev/vda /mnt", 300, &st);
    long free_ditto = free_from(out);
    free(out);
    out = run("umount /mnt", 300, &st);
    if (st) failf(out, "%s: umount", name);
    free(out);
    vm_close(&vm);
    long got_free;
    st = check(img, &got_free, &out);
    if (st) failf(out, "%s: exfatcheck finds problems after Ditto wrote", name);
    else if (got_free != free_ditto) failf(out, "%s: free clusters: Ditto said %ld", name, free_ditto);
    else okf("%s: exfatcheck: clean, %ld free clusters as Ditto reported", name, free_ditto);
    free(out);
    char *out_dir = xasprintf("%s/out%s", tmp, name);
    {
        struct argv a = {0};
        argv_addf(&a, "%s/exfatcheck", tools());
        argv_add(&a, "extract");
        argv_add(&a, img);
        argv_add(&a, out_dir);
        struct buf o = {0};
        if (run_prog(argv_get(&a), &o, ERR_MERGE) < 0) die("exfatcheck extract did not run");
        buf_free(&o);
    }
    struct lines ext = host_sum(out_dir);
    char *cv = xasprintf("%s: Ditto's view of the whole volume equals exfatcheck's", name);
    compare(cv, &ext, &whole, NULL);
    free(cv);
    free_lines(&ext), free_lines(&whole);
    char *o = xasprintf("%s/ref", out_dir);
    struct buf seq = {0};
    buf_adds(&seq, "Ditto reads exFAT.\n");
    for (int i = 1; i <= 3000; i++) buf_printf(&seq, "%d\n", i);
    size_t l4096, l4097;
    uint8_t *s4096 = read_or_null(ref, "sizes/size-4096.bin", &l4096), *s4097 = read_or_null(ref, "sizes/size-4097.bin", &l4097);
    struct buf both = {0};
    buf_add(&both, s4096, l4096);
    buf_add(&both, s4097, l4097);
    struct buf vd = {0};
    for (int i = 0; i < 5000; i++) buf_addc(&vd, 'V');
    buf_zero(&vd, 20000);
    buf_adds(&vd, "more\n");
    static const char moved[] = "디토 운영체제의 한글 파일\n";
    struct {
        const char *what;
        bool ok;
    } checks[] = {
        {"an append to a contiguous file", file_is(o, "readme.txt", seq.data, seq.len)},
        {"a second append", file_is(o, "sizes/size-4096.bin", both.data, both.len)},
        {"an append past the valid data length", file_is(o, "vdl.bin", vd.data, vd.len)},
        {"a case-only rename", exists(o, "mixedcase.txt") && !exists(o, "MixedCase.Txt")},
        {"a case-only rename of a folder", exists(o, "photos") && !exists(o, "Photos") && file_is(o, "photos/p", "p\n", 2)},
        {"a move between folders",
         file_is(o, "한글폴더/옮긴 이름.txt", moved, strlen(moved)) && !exists(o, "한글 이름.txt")},
        {"deleting a 255-unit name", !exists(o, c255)},
        {"deleting a nested folder", !exists(o, "Sub Dir")},
        {"a new folder", file_is(o, "new/file", "new\n", 4)},
    };
    struct buf badl = {0};
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; i++)
        if (!checks[i].ok) buf_printf(&badl, "%s%s", badl.len ? ", " : "", checks[i].what);
    if (badl.len) failf(NULL, "%s: exfatcheck's copy shows wrong results for: %s", name, (char *)badl.data);
    else okf("%s: appends (contiguous to chained), a case-only rename, a move and deletions read back right with exfatcheck", name);
    buf_free(&badl), buf_free(&seq), buf_free(&both), buf_free(&vd);
    free(s4096), free(s4097), free(o), free(out_dir);
    free(src), free(ref), free(cl), free(tzs), free(tzh), free(what);
    return img;
}

static void full(const char *tmp)
{
    char *src = xasprintf("%s/srcfull", tmp), *img = xasprintf("%s/full.img", tmp);
    mkdir(src, 0755);
    const char *args[] = {"--from", src, "--cluster", "4096", NULL};
    mkexfat(img, 8, args);
    int st;
    boot(img);
    char *out = run("mount /dev/vda /mnt", 300, &st);
    long before = free_from(out);
    free(out);
    out = run("seq 1 3000000 > /mnt/huge.txt; echo status=$?", 300, &st);
    bool nospc = st != 0 || !has(out, "status=0");
    free(out);
    free(run("rm /mnt/huge.txt", 300, NULL));
    free(run("umount /mnt", 300, NULL));
    out = run("mount /dev/vda /mnt", 300, &st);
    long after = free_from(out);
    free(out);
    free(run("umount /mnt", 300, NULL));
    vm_close(&vm);
    long got;
    st = check(img, &got, &out);
    if (!nospc) fail("full volume: writing 20 MB onto 8 MB did not fail", NULL);
    else if (before != after) failf(out, "full volume: %ld clusters free before, %ld after deleting", before, after);
    else if (st || got != after) fail("full volume: exfatcheck finds problems", out);
    else okf("full volume: ENOSPC, then deleting gives all %ld clusters back; exfatcheck clean", after);
    free(out), free(src), free(img);
}

static void backup_boot(const char *tmp, const char *img)
{
    char *badp = xasprintf("%s/bootbad.img", tmp);
    copy_file(img, badp);
    {
        FILE *f = fopen(badp, "r+b");
        if (!f) die_errno("%s", badp);
        fseek(f, 100, SEEK_SET);            /* the serial number: covered by the checksum */
        fwrite("\x12\x34\x56\x78", 1, 4, f);
        fclose(f);
    }
    int st, st2, st3;
    boot(badp);
    char *out = run("mount /dev/vda /mnt", 300, &st), *out2 = run("cat /mnt/ref/readme.txt", 300, &st2),
         *out3 = run("touch /mnt/x", 300, &st3);
    free(run("umount /mnt", 300, NULL));
    vm_close(&vm);
    if (st || !has(out, "backup") || !has(out, "read-only")) {
        fail("broken boot checksum: not mounted from the backup, read-only", out);
    } else if (st2 || !has(out2, "Ditto reads exFAT.") || st3 == 0) {
        char *d = xasprintf("%s%s", out2, out3);
        fail("broken boot checksum: reading or refusing writes", d);
        free(d);
    } else {
        ok("broken boot checksum: mounted from the backup boot region, read-only");
    }
    free(out), free(out2), free(out3), free(badp);
}

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static void corrupt(const char *tmp, const char *img)
{
    char *badp = xasprintf("%s/bad.img", tmp);
    copy_file(img, badp);
    struct exfat v;
    char *err;
    if (!exfat_open(&v, badp, &err)) die("%s: %s", badp, err);
    struct exfat_check ck;
    exfat_check(&ck, &v, false);
    const struct exfat_file *chained = NULL;
    const char *victim = NULL;
    for (size_t i = 0; i < ck.nfiles; i++) {
        const struct exfat_file *f = &ck.files[i];
        if (!chained && !f->nofat && f->ncl > 3 && starts_with(f->path, "/ref/sizes")) chained = f;
        if (!victim && f->nofat && starts_with(f->path, "/ref/many/") && strcmp(base_name(f->path), "file number 100") >= 0)
            victim = f->path;
    }
    if (!chained || !victim) die("the damaged volume: no file to damage");
    uint8_t *data = v.data;
    size_t len = v.len;
    /* a chained file whose chain leaves the volume */
    put32(data + v.fat_base + (uint64_t)chained->cl[2] * 4, v.count + 50);
    /* a contiguous file that starts at the last cluster but needs several */
    uint16_t units[300];
    size_t nu = utf8_to_utf16(base_name(victim), units, 300);
    uint8_t raw[60];
    size_t rl = nu < 15 ? nu * 2 : 30;
    for (size_t i = 0; i < rl / 2; i++) put16(raw + 2 * i, units[i]);
    uint8_t *at = memmem(data, len, raw, rl);
    if (!at) die("the damaged volume: %s not found", victim);
    size_t stream = at - data - 2 - 32;
    if (data[stream] != 0xC0) die("the damaged volume: 0x%x where the stream entry should be", data[stream]);
    put32(data + stream + 20, v.count + 1);
    put64(data + stream + 24, 5 * (uint64_t)v.cs);
    put64(data + stream + 8, 5 * (uint64_t)v.cs);
    size_t fe = stream - 32;
    put16(data + fe + 2, exfat_csum16(data + fe, 32 * (data[fe + 1] + 1)));
    /* a broken checksum on readme.txt's entry set */
    nu = utf8_to_utf16("readme.txt", units, 300);
    for (size_t i = 0; i < nu; i++) put16(raw + 2 * i, units[i]);
    at = memmem(data, len, raw, 2 * nu);
    if (at) *at ^= 0x20;
    write_file(badp, data, len);
    int st;
    boot(badp);
    char *out = run("mount /dev/vda /mnt", 300, &st);
    if (st) {
        fail("damaged volume: mount", out);
        vm_close(&vm);
        return;
    }
    char *c0 = xasprintf("cat '/mnt%s' > /dev/null", chained->path), *c1 = xasprintf("cat '/mnt%s'", victim);
    const char *cmds[] = {c0, c1, "ls /mnt/ref", "/mnt/fsstress sum /mnt/ref", "touch /mnt/after-error", "echo still-alive"};
    char *outs[6];
    int sts[6];
    struct buf text = {0};
    buf_adds(&text, out);
    for (int i = 0; i < 6; i++) {
        outs[i] = ditto_try_run(&vm, cmds[i], 120, &sts[i]);
        if (!outs[i]) {
            char *w = xasprintf("damaged volume: no answer to %s", cmds[i]), *e = xasprintf("no answer to: %s", cmds[i]);
            fail(w, e);
            free(w), free(e);
            vm_close(&vm);
            return;
        }
        buf_printf(&text, "\n$ %s [%d]\n%s", cmds[i], sts[i], outs[i]);
    }
    char *lower = xstrdup((char *)text.data);
    for (char *p = lower; *p; p++) *p = tolower((unsigned char)*p);
    char *alive = xstrdup(outs[5]);
    rstrip(alive);
    const char *t = (char *)text.data;
    if (has(lower, "panic")) fail("damaged volume: the kernel panicked", t);
    else if (strcmp(alive, "still-alive")) fail("damaged volume: the shell stopped answering", t);
    else if (!has(t, "outside the volume") || !has(t, "past the end") || !has(t, "checksum") || sts[4] == 0)
        fail("damaged volume: a problem was not reported, or the volume stayed writable", t);
    else if (has(outs[2], "readme.txt")) fail("damaged volume: the set with a broken checksum was listed", t);
    else
        ok("damaged volume (a chain leaving the volume, a contiguous file past the end, broken set checksum): "
           "each reported, now read-only, no hang");
    free(run("umount /mnt", 300, NULL));
    vm_close(&vm);
    for (int i = 0; i < 6; i++) free(outs[i]);
    free(lower), free(alive), free(c0), free(c1), free(out), free(badp);
    buf_free(&text);
}

int main(int argc, char **argv)
{
    tool_name = "exfattest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: exfattest KERNEL INITRD FSSTRESS");
    KERNEL = argv[1], INITRD = argv[2], FSSTRESS = argv[3];
    char *tmp = make_temp_dir("exfattest-");
    char *a = volume(tmp, "A", 160, 4096, -20, false, true);
    char *b = volume(tmp, "B", 96, 512, 36, true, true);
    free(volume(tmp, "C", 256, 131072, 0, false, false));
    full(tmp);
    if (a) backup_boot(tmp, a);
    if (b) corrupt(tmp, b);
    remove_tree(tmp);
    if (failures) printf("exfattest: %d failures\n", failures);
    else printf("exfattest: ok\n");
    return failures ? 1 : 0;
}

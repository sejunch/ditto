/*
 * isotest: checks Ditto's ISO 9660 driver.
 *
 *   isotest build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress
 *
 * The images come from tools/mkiso.c, written from ECMA-119, Joliet and
 * RRIP/SUSP independently of the kernel driver.  For each kind of volume
 * Ditto runs fsstress's "sum" over the mounted disc and the result must
 * equal the same listing made on the host from the source directory:
 *
 *   - Rock Ridge + Joliet, with deep directories relocated (CL/PL/RE),
 *     files stored as several extents, long symlink targets and long
 *     names in continuation areas (CE): names, every byte (CRC-32),
 *     modes, link counts, owners and symlink targets;
 *   - Joliet only: Unicode names (Korean), contents;
 *   - plain ISO 9660 (8.3 names): names shown in lower case, contents,
 *     lookups that ignore case.
 *
 * It also checks that the volume is read-only, that a script on the disc
 * runs, and that a damaged disc is reported without hanging the system.
 * DITTO_TOOLS names the folder with mkiso (build/host).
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

static void lines_sort(struct lines *l) { qsort(l->v, l->n, sizeof *l->v, cmp_strp); }

static void fail(const char *what, const char *detail)
{
    failures++;
    printf("isotest: FAIL: %s\n", what);
    if (detail && *detail) print_last_lines("    ", detail, 25);
}

static void ok(const char *what) { printf("isotest: ok    %s\n", what); }

static void put(const char *root, const char *rel, const void *data, size_t n, int mode)
{
    char *p = xasprintf("%s/%s", root, rel), *d = dir_of(p), *cmd = xasprintf("mkdir -p '%s'", d);
    if (run_sh(cmd, NULL)) die("mkdir %s failed", d);
    write_file(p, data, n);
    chmod(p, mode);
    free(p), free(d), free(cmd);
}

static void puts_(const char *root, const char *rel, const char *text, int mode)
{
    put(root, rel, text, strlen(text), mode);
}

static void copy_exec(const char *root, const char *rel)
{
    size_t n;
    uint8_t *d = read_file(FSSTRESS, &n);
    put(root, rel, d, n, 0755);
    free(d);
}

static void link_at(const char *target, const char *root, const char *rel)
{
    char *p = xasprintf("%s/%s", root, rel);
    if (symlink(target, p)) die_errno("%s", p);
    free(p);
}

static void unix_tree(const char *root)
{
    uint64_t seed = 9660;
    puts_(root, "README.TXT", "Ditto reads CDs.\n", 0644);
    puts_(root, "한글 이름.txt", "디토 운영체제의 한글 파일\n", 0644);
    struct buf b = {0};
    for (int i = 0; i < 100; i++) buf_adds(&b, "long\n");
    put(root, "a very long file name with spaces and more characters.text", b.data, b.len, 0644);
    puts_(root, "MixedCase.Name", "mixed\n", 0644);
    puts_(root, "secret.bin", "xxxxxxxxxx", 0600);
    puts_(root, "run.sh", "#!/bin/sh\necho ran-from-cd\n", 0755);
    puts_(root, "empty", "", 0644);
    char x230[231];
    memset(x230, 'x', 230);
    x230[230] = 0;
    puts_(root, x230, "a name of 230 characters\n", 0644);
    static const int sizes[] = {1, 2047, 2048, 2049, 4096, 65537};
    for (int i = 0; i < 6; i++) {
        char *rel = xasprintf("sizes/size-%d.bin", sizes[i]);
        uint8_t *r = random_bytes(seed++, sizes[i]);
        put(root, rel, r, sizes[i], 0644);
        free(rel), free(r);
    }
    for (int i = 0; i < 150; i++) {
        char *rel = xasprintf("many/file number %03d.txt", i);
        struct buf c = {0};
        for (int k = 0; k < i + 1; k++) buf_printf(&c, "%d\n", i);
        put(root, rel, c.data, c.len, 0644);
        free(rel), buf_free(&c);
    }
    size_t bl = 3 * 1024 * 1024 + 99;
    uint8_t *big = random_bytes(seed++, bl);
    put(root, "big.bin", big, bl, 0644);
    struct buf deep = {0};
    buf_adds(&deep, "deep");
    for (int i = 1; i < 13; i++) buf_printf(&deep, "/level%d", i);
    buf_adds(&deep, "/bottom.txt");
    puts_(root, (char *)deep.data, "bottom\n", 0644);
    puts_(root, "deep/level1/level2/level3/level4/level5/level6/level7/level8/side.txt", "side\n", 0644);
    link_at("README.TXT", root, "link-rel");
    link_at("/etc/passwd", root, "link-abs");
    link_at("../sizes/size-1.bin", root, "many/link-up");
    struct buf lt = {0};
    buf_adds(&lt, "a/");
    for (int i = 0; i < 220; i++) buf_addc(&lt, 'b');
    buf_adds(&lt, "/c");
    link_at((char *)lt.data, root, "link-long");
    char *a = xasprintf("%s/README.TXT", root), *h = xasprintf("%s/hardlink.txt", root);
    if (link(a, h)) die_errno("%s", h);
    copy_exec(root, "fsstress");
}

static void joliet_tree(const char *root)
{
    uint64_t seed = 1;
    struct buf b = {0};
    for (int i = 0; i < 40; i++) buf_adds(&b, "문서\n");
    put(root, "한글 폴더/문서 하나.txt", b.data, b.len, 0644);
    puts_(root, "Mixed Case Name.Text", "mixed\n", 0644);
    char name[65];
    snprintf(name, sizeof name, "%s", "sixty-four characters long name ........................ x.txt");
    puts_(root, name, "64\n", 0644);
    static const int sizes[] = {0, 1, 2048, 70000};
    for (int i = 0; i < 4; i++) {
        char *rel = xasprintf("sizes/size %d.bin", sizes[i]);
        uint8_t *r = random_bytes(seed++, sizes[i] ? sizes[i] : 1);
        put(root, rel, r, sizes[i], 0644);
        free(rel), free(r);
    }
    copy_exec(root, "fsstress");
}

static void plain_tree(const char *root)
{
    puts_(root, "README.TXT", "plain iso\n", 0644);
    puts_(root, "NOEXT", "no extension\n", 0644);
    uint8_t *r = random_bytes(2, 5000);
    put(root, "DATA/FILE1.BIN", r, 5000, 0644);
    puts_(root, "DATA/SUB/DEEP/X.TXT", "deep\n", 0644);
    copy_exec(root, "FSSTRESS");
}

static void lower(char *s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z') *s += 32;
}

static void host_walk(const char *root, const char *dir, const char *rel, bool full, bool low, struct lines *out)
{
    DIR *dp = opendir(dir);
    if (!dp) die_errno("%s", dir);
    char **names = NULL;
    size_t n = 0;
    for (struct dirent *e; (e = readdir(dp));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        names = xrealloc(names, (n + 1) * sizeof *names);
        names[n++] = xstrdup(e->d_name);
    }
    closedir(dp);
    char *lrel = xstrdup(rel);
    if (low) lower(lrel);
    for (size_t i = 0; i < n; i++) {
        char *p = xasprintf("%s/%s", dir, names[i]), *x = xstrdup(names[i]);
        if (low) lower(x);
        char *name = xasprintf("%s/%s", lrel, x);
        struct stat st;
        lstat(p, &st);
        if (S_ISLNK(st.st_mode)) {
            char t[4096];
            ssize_t l = readlink(p, t, sizeof t - 1);
            t[l < 0 ? 0 : l] = 0;
            lines_add(out, xasprintf("link %s -> %s", name, t));
            continue;
        }
        if (full)
            lines_add(out, xasprintf("meta %s %o %lu %u %u", name, st.st_mode & 07777, (unsigned long)st.st_nlink,
                                     st.st_uid, st.st_gid));
        if (S_ISDIR(st.st_mode)) {
            lines_add(out, xasprintf("dir %s", name));
            char *sub = xasprintf("%s/%s", rel, names[i]);
            host_walk(root, p, sub, full, low, out);
        } else {
            size_t len;
            uint8_t *d = read_file(p, &len);
            lines_add(out, xasprintf("%08x %zu %s", crc32_ieee(d, len), len, name));
            free(d);
        }
    }
    free(lrel);
}

static struct lines host_sum(const char *root, bool full, bool low)
{
    struct lines l = {0};
    host_walk(root, root, "", full, low, &l);
    lines_sort(&l);
    return l;
}

static struct lines ditto_sum(struct vm *vm, const char *path, bool full, int *st, char **out)
{
    char *cmd = xasprintf("/mnt/fsstress sum %s%s", path, full ? " full" : "");
    *out = ditto_run(vm, cmd, 600, st);
    struct lines l = {0};
    char *c = xstrdup(*out);
    for (char *line = c, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (re_find("^([0-9a-f]{8} [0-9]+|dir|meta|link) /", line, NULL, 0)) lines_add(&l, xstrdup(line));
    }
    lines_sort(&l);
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
        if (!in(got, want->v[i]) && (i == 0 || strcmp(want->v[i], want->v[i - 1]))) {
            buf_printf(&d, "%sonly on the host: %s", d.len ? "\n" : "", want->v[i]);
            k++;
        }
    k = 0;
    for (size_t i = 0; i < got->n && k < 10; i++)
        if (!in(want, got->v[i]) && (i == 0 || strcmp(got->v[i], got->v[i - 1]))) {
            buf_printf(&d, "%sonly in Ditto:   %s", d.len ? "\n" : "", got->v[i]);
            k++;
        }
    if (out && *out) {
        size_t n = strlen(out);
        buf_printf(&d, "\n%s", n > 1500 ? out + n - 1500 : out);
    }
    fail(what, (char *)d.data);
}

static void mkiso(const char *src, const char *out, const char *const *opts)
{
    struct argv a = {0};
    argv_addf(&a, "%s/mkiso", env_or("DITTO_TOOLS", "build/host"));
    for (; opts && *opts; opts++) argv_add(&a, *opts);
    argv_add(&a, src);
    argv_add(&a, out);
    struct buf o = {0};
    if (run_prog(argv_get(&a), &o, ERR_MERGE)) die("mkiso failed: %s", o.data);
    buf_free(&o);
}

static bool boot(struct vm *vm, const char *img)
{
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .disks = disks};
    if (!ditto_boot(vm, &o)) die("Ditto did not boot to a shell");
    return true;
}

static char *strip(const char *s)
{
    while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') s++;
    return rstrip(xstrdup(s));
}

static char *rock(const char *tmp)
{
    char *src = xasprintf("%s/rock", tmp), *img = xasprintf("%s/rock.iso", tmp);
    unix_tree(src);
    const char *opts[] = {"--rock", "--joliet", "--relocate", "--split", "1048576", "--label", "디토 CD", NULL};
    mkiso(src, img, opts);
    struct vm vm;
    boot(&vm, img);
    int st;
    char *out = ditto_run(&vm, "mount /dev/vda /mnt", 300, &st);
    if (st || !has(out, "Rock Ridge")) {
        fail("Rock Ridge: mount (the type found by itself)", out);
        vm_close(&vm);
        return NULL;
    }
    {
        /* out.split(": ", 2)[-1] */
        const char *p = out, *q;
        for (int k = 0; k < 2 && (q = strstr(p, ": ")); k++) p = q + 2;
        char *s = strip(p), *w = xasprintf("Rock Ridge: mounted: %s", s);
        ok(w);
    }
    char *sout;
    struct lines got = ditto_sum(&vm, "/mnt", true, &st, &sout), kept = {0};
    for (size_t i = 0; i < got.n; i++)
        if (!has(got.v[i], "/rr_moved")) lines_add(&kept, got.v[i]);
    struct lines want = host_sum(src, true, false);
    compare("Rock Ridge: names, contents, modes, link counts, owners, symlinks "
            "(deep folders relocated, files in 4 extents, CE areas)",
            &want, &kept, st ? sout : "");
    out = ditto_run(&vm, "/mnt/run.sh", 300, &st);
    char *s = strip(out);
    if (st || strcmp(s, "ran-from-cd")) fail("Rock Ridge: run a script from the disc", out);
    else ok("Rock Ridge: a script on the disc runs");
    out = ditto_run(&vm, "cat /mnt/link-rel", 300, &st);
    s = strip(out);
    if (strcmp(s, "Ditto reads CDs.")) fail("Rock Ridge: follow a symlink on the disc", out);
    static const char *const cmds[] = {"touch /mnt/new", "rm /mnt/README.TXT", "mkdir /mnt/d"};
    bool refused = true;
    for (int i = 0; i < 3; i++) {
        out = ditto_run(&vm, cmds[i], 300, &st);
        if (st == 0) {
            char *w = xasprintf("Rock Ridge: '%s' should fail on a read-only disc", cmds[i]);
            fail(w, out);
            refused = false;
            break;
        }
    }
    if (refused) ok("Rock Ridge: the disc is read-only (create, remove, mkdir refused)");
    free(ditto_run(&vm, "mount -o remount,rw /mnt", 300, &st));
    free(ditto_run(&vm, "umount /mnt", 300, &st));
    vm_close(&vm);
    return img;
}

static void joliet(const char *tmp)
{
    char *src = xasprintf("%s/joliet", tmp), *img = xasprintf("%s/joliet.iso", tmp);
    joliet_tree(src);
    const char *opts[] = {"--joliet", "--label", "한글 라벨", NULL};
    mkiso(src, img, opts);
    struct vm vm;
    boot(&vm, img);
    int st;
    char *out = ditto_run(&vm, "mount /dev/vda /mnt", 300, &st);
    if (st || !has(out, "Joliet") || !has(out, "한글 라벨")) {
        fail("Joliet: mount, with its Korean label", out);
        vm_close(&vm);
        return;
    }
    ok("Joliet: mounted with the Korean label");
    char *sout;
    struct lines got = ditto_sum(&vm, "/mnt", false, &st, &sout), want = host_sum(src, false, false);
    compare("Joliet: Unicode names and contents", &want, &got, st ? sout : "");
    out = ditto_run(&vm, "cat '/mnt/MIXED CASE NAME.TEXT'", 300, &st);
    char *s = strip(out);
    if (st || strcmp(s, "mixed")) fail("Joliet: lookups ignore case, as on Windows", out);
    else ok("Joliet: lookups ignore case, as on Windows");
    free(ditto_run(&vm, "umount /mnt", 300, &st));
    vm_close(&vm);
}

static void plain(const char *tmp)
{
    char *src = xasprintf("%s/plain", tmp), *img = xasprintf("%s/plain.iso", tmp);
    plain_tree(src);
    mkiso(src, img, NULL);
    struct vm vm;
    boot(&vm, img);
    int st;
    char *out = ditto_run(&vm, "mount /dev/vda /mnt", 300, &st);
    if (st || !has(out, "ISO 9660 names")) {
        fail("plain: mount", out);
        vm_close(&vm);
        return;
    }
    char *sout;
    struct lines got = ditto_sum(&vm, "/mnt", false, &st, &sout), want = host_sum(src, false, true);
    compare("plain ISO 9660: 8.3 names in lower case, ';1' removed, contents", &want, &got, st ? sout : "");
    out = ditto_run(&vm, "cat /mnt/ReadMe.Txt /mnt/data/sub/DEEP/x.txt", 300, &st);
    char w1[64] = "", w2[64] = "", w3[64] = "", w4[64] = "";
    int nw = sscanf(out, "%63s %63s %63s %63s", w1, w2, w3, w4);
    if (st || nw != 3 || strcmp(w1, "plain") || strcmp(w2, "iso") || strcmp(w3, "deep"))
        fail("plain ISO 9660: lookups ignore case", out);
    else ok("plain ISO 9660: lookups ignore case");
    free(ditto_run(&vm, "umount /mnt", 300, &st));
    vm_close(&vm);
}

static void damaged(const char *tmp, const char *img)
{
    char *bad = xasprintf("%s/bad.iso", tmp);
    size_t len;
    uint8_t *data = read_file(img, &len);
    /* the PVD's root, then the first record past "." and ".." in it */
    size_t i = (size_t)get32(data + 16 * 2048 + 156 + 2) * 2048;
    for (int k = 0; k < 2; k++) i += data[i];
    data[i] = 20;           /* shorter than any directory record can be */
    /* every continuation area now points past the end of the disc */
    for (size_t j = 1; j + 12 <= len; j++)
        if (!memcmp(data + j, "CE\x1c\x01", 4)) {
            put32(data + j + 4, 0x7FFFFFF0);
            data[j + 8] = 0x7F, data[j + 9] = 0xFF, data[j + 10] = 0xFF, data[j + 11] = 0xF0;
        }
    write_file(bad, data, len);
    free(data);
    struct vm vm;
    boot(&vm, bad);
    static const char *const cmds[] = {"mount /dev/vda /mnt", "ls /mnt", "cat /mnt/README.TXT", "ls /mnt/many | wc -l",
                                       "echo still-alive"};
    struct buf text = {0};
    char *last = NULL;
    for (int k = 0; k < 5; k++) {
        int st;
        char *out = ditto_try_run(&vm, cmds[k], 120, &st);
        if (!out) {
            char *w = xasprintf("damaged disc: no answer to %s", cmds[k]), *e = xasprintf("no answer to: %s", cmds[k]);
            fail(w, e);
            vm_close(&vm);
            return;
        }
        buf_printf(&text, "%s$ %s [%d]\n%s", k ? "\n" : "", cmds[k], st, out);
        last = out;
    }
    char *low = xstrdup((char *)text.data);
    for (char *p = low; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p += 32;
    char *s = strip(last);
    if (has(low, "panic") || strcmp(s, "still-alive")) fail("damaged disc: the system stopped answering", (char *)text.data);
    else if (!has((char *)text.data, "bad directory record"))
        fail("damaged disc: the bad record was not reported", (char *)text.data);
    else
        ok("damaged disc (a 20-byte directory record, continuation areas past the end): reported, no hang");
    vm_close(&vm);
}

int main(int argc, char **argv)
{
    tool_name = "isotest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: isotest KERNEL INITRD FSSTRESS");
    KERNEL = argv[1], INITRD = argv[2], FSSTRESS = argv[3];
    char *tmp = make_temp_dir("isotest-");
    char *img = rock(tmp);
    joliet(tmp);
    plain(tmp);
    if (img) damaged(tmp, img);
    remove_tree(tmp);
    if (failures) printf("isotest: %d failures\n", failures);
    else printf("isotest: ok\n");
    return failures ? 1 : 0;
}

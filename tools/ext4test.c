/*
 * ext4test: Ditto reads and writes ext2, ext3 and ext4 disks made by
 * Linux's mke2fs.
 *
 *   ext4test build/ditto.bin build/ditto-initramfs.cpio build/host/fsstress
 *
 * For each kind of file system, mke2fs (the host's, e2fsprogs) makes an
 * image holding fsstress (tools/fsstress.c, a static Linux program) and a
 * directory of 2000 files that e2fsck -D turns into a hashed (htree) one.
 * Ditto boots with the image as a virtio disk and, from its own shell:
 *
 *   1. mounts it and runs fsstress from the disk: fragmented files with
 *      deep extent trees (or indirect blocks), holes, truncation,
 *      directories with hundreds of names, renames, links, deletes;
 *   2. unmounts, mounts again and checks everything fsstress wrote;
 *   3. reads, adds to and removes from the hashed directory.
 *
 * Then, on the host, e2fsck -fn must find the image clean (block and inode
 * counts, bitmaps, checksums, directory structure, link counts) and
 * debugfs must read fsstress's file back byte for byte.
 *
 * File systems Ditto must not write (a journal waiting to be replayed,
 * inline data) are mounted read-only: the image must not change at all.
 *
 * SPDX-License-Identifier: MIT
 */
#include "disks.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *KERNEL, *INITRD, *FSSTRESS;
static int failures;
static struct vm vm;
static jmp_buf oops;            /* a machine that stopped answering */
static char *oops_msg;

static const struct config {
    const char *name;
    const char *opts[6];
    bool rw;
} CONFIGS[] = {
    {"ext4", {"-t", "ext4"}, true},
    {"ext4, 1 KiB blocks", {"-t", "ext4", "-b", "1024"}, true},
    {"ext4 without metadata_csum", {"-t", "ext4", "-O", "^metadata_csum,uninit_bg"}, true},
    {"ext3", {"-t", "ext3"}, true},
    {"ext2", {"-t", "ext2"}, true},
    {"ext4 with inline_data", {"-t", "ext4", "-O", "inline_data"}, false},
    {"ext4 with a journal to replay", {"-t", "ext4"}, false},
};

static void fail(const char *what, const char *detail)
{
    failures++;
    printf("  FAIL: %s\n", what);
    if (detail && *detail) {
        while (*detail == ' ' || *detail == '\n' || *detail == '\t' || *detail == '\r') detail++;
        char *s = rstrip(xstrdup(detail));
        size_t n = strlen(s);
        printf("    ");
        for (const char *p = n > 3000 ? s + n - 3000 : s; *p; p++) {
            putchar(*p);
            if (*p == '\n') printf("    ");
        }
        printf("\n");
        free(s);
    }
}

static uint8_t *pattern(uint64_t seed, size_t n)
{
    uint8_t *out = xmalloc(n);
    for (size_t o = 0; o < n; o++) {
        uint64_t x = (uint64_t)(o >> 12) * 2654435761ull + seed * 40503;
        out[o] = ((x >> 7) & 0xFF) ^ ((o * 13) & 0xFF);
    }
    return out;
}

static char *run(const char *cmd, double t, int *st)
{
    int s;
    char *out = ditto_try_run(&vm, cmd, t, &s);
    if (!out) {
        oops_msg = xasprintf("no answer to: %s", cmd);
        longjmp(oops, 1);
    }
    if (st) *st = s;
    return out;
}

static void boot(const char *img)
{
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = KERNEL, .initrd = INITRD, .mem = "512M", .cpus = 1, .disks = disks};
    if (!ditto_boot(&vm, &o)) {
        oops_msg = xstrdup("Ditto did not boot to a shell");
        longjmp(oops, 1);
    }
}

/* the last word of out */
static bool last_word_is(const char *out, const char *w)
{
    char *c = rstrip(xstrdup(out));
    char *p = c + strlen(c);
    while (p > c && !strchr(" \t\n", p[-1])) p--;
    bool same = !strcmp(p, w);
    free(c);
    return same;
}

static char *make_image(const char *tmp, const char *const *opts, bool needs_recovery)
{
    char *src = xasprintf("%s/src", tmp), *cmd = xasprintf("rm -rf '%s' && mkdir -p '%s/hashed'", src, src);
    if (run_sh(cmd, NULL)) die("mkdir failed");
    char *p = xasprintf("%s/fsstress", src);
    copy_file(FSSTRESS, p);
    for (int i = 1; i <= 2000; i++) {
        char *f = xasprintf("%s/hashed/h%04d", src, i), num[16];
        snprintf(num, sizeof num, "%d\n", i);
        write_file(f, num, strlen(num));
        free(f);
    }
    p = xasprintf("%s/small", src);
    static const char small[] = "small file kept in the inode when inline_data is on\n";
    write_file(p, small, strlen(small));
    char *img = xasprintf("%s/disk.img", tmp);
    unlink(img);
    FILE *f = fopen(img, "wb");
    if (!f || ftruncate(fileno(f), 256 << 20) || fclose(f)) die_errno("%s", img);
    struct argv a = {0};
    argv_add(&a, "mkfs.ext4");
    argv_add(&a, "-q");
    argv_add(&a, "-F");
    for (; *opts; opts++) argv_add(&a, *opts);
    argv_add(&a, "-d");
    argv_add(&a, src);
    argv_add(&a, img);
    struct buf o = {0};
    if (run_prog(argv_get(&a), &o, ERR_MERGE)) die("mkfs.ext4 failed: %s", o.data);
    char *e2[] = {"e2fsck", "-fyD", img, NULL};
    o.len = 0;
    run_prog(e2, &o, ERR_MERGE);
    if (needs_recovery) {
        char *df[] = {"debugfs", "-w", "-R", "feature needs_recovery", img, NULL};
        o.len = 0;
        run_prog(df, &o, ERR_MERGE);
    }
    buf_free(&o);
    return img;
}

static bool fsck(const char *img)
{
    char *a[] = {"e2fsck", "-fn", (char *)img, NULL};
    struct buf out = {0}, err = {0};
    int rc = run_prog2(a, &out, &err);
    bool questions = false;
    char *c = xstrdup((char *)out.data);
    for (char *line = c, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (ends_with(rstrip(line), "? no")) questions = true;
    }
    free(c);
    if (rc != 0 || questions) {
        buf_add(&out, err.data, err.len);
        fail("e2fsck -fn does not find the file system clean", (char *)out.data);
        return false;
    }
    return true;
}

static struct buf debugfs(const char *img, const char *req)
{
    char *a[] = {"debugfs", "-R", (char *)req, (char *)img, NULL};
    struct buf out = {0};
    run_prog(a, &out, ERR_NULL);
    buf_reserve(&out, 0);
    return out;
}

static void writable(const struct config *c, const char *tmp)
{
    char *img = make_image(tmp, c->opts, false);
    {
        char *a[] = {"dumpe2fs", "-h", img, NULL};
        struct buf o = {0};
        run_prog(a, &o, ERR_NULL);
        char *f = strstr((char *)o.data, "Filesystem features:");
        char *line = f ? xstrdup(f + strlen("Filesystem features:")) : xstrdup("");
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        const char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        printf("  %s: %s\n", c->name, rstrip((char *)s));
    }
    boot(img);
    char fstype[16];
    snprintf(fstype, sizeof fstype, "%.*s", (int)strcspn(c->name, " ,"), c->name);
    int st;
    char *cmd = xasprintf("mount -t %s /dev/vda /mnt", fstype);
    char *out = run(cmd, 300, &st);
    if (st || has(out, "read-only")) {
        fail("mount", out);
        vm_close(&vm);
        return;
    }
    out = run("/mnt/fsstress write /mnt", 600, &st);
    if (st || !has(out, "write /mnt: ok")) fail("fsstress write", out);
    run("umount /mnt", 300, NULL);
    run(cmd, 300, NULL);
    out = run("/mnt/fsstress verify /mnt", 600, &st);
    if (st || !has(out, "verify /mnt: ok")) fail("fsstress verify after a remount", out);
    out = run("ls /mnt/hashed | wc -l", 300, NULL);
    if (!last_word_is(out, "2000")) fail("the hashed directory does not list 2000 names", out);
    out = run("cat /mnt/hashed/h1234 /mnt/hashed/h0001", 300, NULL);
    {
        char a[32] = "", b[32] = "", x[8] = "";
        if (sscanf(out, "%31s %31s %7s", a, b, x) != 2 || strcmp(a, "1234") || strcmp(b, "1"))
            fail("files in the hashed directory read wrong", out);
    }
    run("rm /mnt/hashed/h0005 /mnt/hashed/h1999", 300, NULL);
    run("echo added > /mnt/hashed/added", 300, NULL);
    out = run("ls /mnt/hashed | wc -l", 300, NULL);
    if (!last_word_is(out, "1999")) fail("the hashed directory has the wrong names after changes", out);
    out = run("umount /mnt", 300, &st);
    if (st) fail("umount", out);
    vm_close(&vm);
    if (fsck(img)) printf("    e2fsck -fn: clean\n");
    struct buf data = debugfs(img, "cat /frag_a");
    size_t n = 1500 * 4096;
    uint8_t *want = pattern(1, n);
    if (data.len != n || memcmp(data.data, want, n)) {
        char *w = xasprintf("debugfs reads frag_a wrong (%zu bytes)", data.len);
        fail(w, NULL);
    }
    struct buf ls = debugfs(img, "ls -p /hashed");
    for (size_t i = 0; i < ls.len; i++)
        if (ls.data[i] == '/') ls.data[i] = ' ';
    if (!has_word((char *)ls.data, "added") || has_word((char *)ls.data, "h0005") || !has_word((char *)ls.data, "h1234"))
        fail("debugfs sees the wrong names in /hashed", NULL);
    struct buf flags = debugfs(img, "stat /hashed");
    if (!has((char *)flags.data, "Flags: 0x80000") && !has((char *)flags.data, "Flags: 0x0")) {
        char *f = strstr((char *)flags.data, "Flags:");
        char word[64] = "?";
        if (f) sscanf(f + 6, "%63s", word);
        printf("    note: /hashed flags: %s\n", word);
    }
}

static void readonly(const struct config *c, const char *tmp)
{
    char *img = make_image(tmp, c->opts, has(c->name, "journal"));
    size_t blen, alen;
    uint8_t *before = read_file(img, &blen);
    boot(img);
    int st;
    char *out = run("mount -t ext4 /dev/vda /mnt", 300, &st);
    if (st) {
        fail("mount", out);
        vm_close(&vm);
        return;
    }
    if (!has(out, "read-only") && !has(out, "읽기 전용")) fail("mounted without saying read-only", out);
    out = run("cat /mnt/small", 300, NULL);
    if (!has(out, "small file kept in the inode")) fail("small file reads wrong", out);
    out = run("ls /mnt/hashed | wc -l", 300, NULL);
    if (!last_word_is(out, "2000")) fail("the hashed directory does not list 2000 names", out);
    out = run("echo x > /mnt/new", 300, &st);
    if (st == 0) fail("writing to a read-only ext4 succeeded", NULL);
    run("umount /mnt", 300, NULL);
    vm_close(&vm);
    uint8_t *after = read_file(img, &alen);
    if (alen != blen || memcmp(before, after, blen)) fail("the image changed though Ditto mounted it read-only", NULL);
    else printf("    image unchanged\n");
    free(before), free(after);
}

int main(int argc, char **argv)
{
    tool_name = "ext4test";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: ext4test KERNEL INITRD FSSTRESS");
    KERNEL = argv[1], INITRD = argv[2], FSSTRESS = argv[3];
    if (!have_prog("mkfs.ext4") || !have_prog("e2fsck")) {
        printf("ext4test: e2fsprogs (mkfs.ext4, e2fsck, debugfs) is not installed; skipped\n");
        return 0;
    }
    char *tmp = make_temp_dir("ext4test-");
    size_t n = sizeof CONFIGS / sizeof CONFIGS[0];
    for (size_t i = 0; i < n; i++) {
        printf("[ %s ]\n", CONFIGS[i].name);
        if (setjmp(oops)) {
            vm_close(&vm);
            char *w = xasprintf("%s: %s", CONFIGS[i].name, oops_msg);
            fail(w, NULL);
            continue;
        }
        if (CONFIGS[i].rw) writable(&CONFIGS[i], tmp);
        else readonly(&CONFIGS[i], tmp);
    }
    remove_tree(tmp);
    printf("ext4test: %zu file systems, %d failures\n", n, failures);
    return failures ? 1 : 0;
}

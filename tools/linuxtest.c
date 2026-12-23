/*
 * linuxtest: Ubuntu's own programs, unmodified, run on Ditto.
 *
 *   linuxtest build/ditto.bin build/ditto-initramfs.cpio
 *
 * tools/mkrootfs.c copies a small Ubuntu (bash, coreutils, python3, perl,
 * git, gcc, make, vim, ...) from the build host into an ext4 image.  Ditto
 * boots with the image as a virtio disk and, from its own shell, mounts
 * it, binds /dev, mounts /proc and a /tmp, and runs tools/linux-check.sh
 * inside `chroot /mnt /bin/bash`.  Every line of that script must pass.
 * Then the disk is unmounted and the host's e2fsck must find it clean.
 *
 * The host must be Debian or Ubuntu (dpkg) with the packages installed;
 * elsewhere the test is skipped.  DITTO_TOOLS names the folder of the
 * build tools (build/host).
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>

#define MIN_TESTS 40

static struct strs {
    char **v;
    size_t n;
} failures;

static void fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fail(const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    failures.v = xrealloc(failures.v, (failures.n + 1) * sizeof *failures.v);
    failures.v[failures.n++] = s;
}

static const char *tail(const char *s, size_t n)
{
    size_t len = strlen(s);
    return len > n ? s + len - n : s;
}

static void debugfs_w(const char *cmd, const char *img)
{
    char *argv[] = {"debugfs", "-w", "-R", (char *)cmd, (char *)img, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, true)) die("debugfs %s failed: %s", cmd, out.data);
    buf_free(&out);
}

static bool linux_disk_ok(const char *o)
{
    char *l = last_line(o);
    bool ok = !strcmp(l, "/.linux");
    free(l);
    return ok;
}

int main(int argc, char **argv)
{
    tool_name = "linuxtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: linuxtest KERNEL INITRD");
    const char *kernel = argv[1], *initrd = argv[2];
    if (!have_prog("dpkg-query") || !have_prog("mkfs.ext4") || !have_prog("gcc")) {
        printf("linuxtest: skipped (needs a Debian or Ubuntu host with gcc and e2fsprogs)\n");
        return 0;
    }
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("linuxtest-");
    char *img = xasprintf("%s/ubuntu.img", tmp);
    char *mkrootfs = xasprintf("%s/mkrootfs", tools);
    {
        struct buf out = {0};
        char *a[] = {mkrootfs, img, "1024", "--with-gcc", NULL};
        if (run_prog(a, &out, false)) die("mkrootfs failed");
        buf_free(&out);
    }
    char *cmd = xasprintf("write %s/tools/linux-check.sh /root/check.sh", src_dir());
    debugfs_w(cmd, img);
    free(cmd);
    /* mkdist puts ditto/x.sh on the disk; rootfs/lib/ditto/linux-disk
       knows the disk by it. */
    debugfs_w("mkdir /ditto", img);
    cmd = xasprintf("write %s/tools/dist/x.sh /ditto/x.sh", src_dir());
    debugfs_w(cmd, img);
    free(cmd);

    struct vm vm;
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks};
    if (!ditto_boot(&vm, &o)) {
        remove_tree(tmp);
        die("Ditto did not boot to a shell");
    }
    static const char *const mounts[] = {"mount /dev/vda /mnt", "mount --bind /dev /mnt/dev",
                                         "mount -t proc proc /mnt/proc", "mount -t tmpfs tmpfs /mnt/tmp"};
    int st;
    for (int i = 0; i < 4; i++) {
        char *out = ditto_run(&vm, mounts[i], 300, &st);
        if (st) fail("%s: %s", mounts[i], out);
        free(out);
    }
    char *out = ditto_run(&vm, "chroot /mnt /bin/bash /root/check.sh", 1500, &st);
    {
        char *c = xstrdup(out);
        for (char *line = c, *next; line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            if (starts_with(line, "ok ") || starts_with(line, "FAIL ")) printf("  %s\n", line);
        }
        free(c);
    }
    regmatch_t m[3];
    if (!re_find("check\\.sh: ([0-9]+) passed, ([0-9]+) failed", out, m, 3)) {
        fail("linux-check.sh did not finish:\n%s", tail(out, 2000));
    } else {
        int passed = atoi(out + m[1].rm_so), nfailed = atoi(out + m[2].rm_so);
        if (nfailed || passed < MIN_TESTS) fail("%d passed, %d failed", passed, nfailed);
    }
    free(out);
    static const char *const umounts[] = {"/mnt/tmp", "/mnt/proc", "/mnt/dev", "/mnt"};
    for (int i = 0; i < 4; i++) {
        char *c = xasprintf("umount %s", umounts[i]);
        char *o2 = ditto_run(&vm, c, 300, &st);
        if (st) fail("umount %s: %s", umounts[i], o2);
        free(c), free(o2);
    }
    /* The disk is Ditto's own business: mounted out of sight, named Ditto
       inside, its licenses one command away. */
    struct {
        const char *cmd;
        int kind;
    } hidden[] = {
        {"sh /lib/ditto/linux-disk", 0}, {"mount", 1}, {"df", 2}, {"ls /", 2},
        {"cat /.linux/etc/hostname", 3}, {"grep ^ID= /.linux/etc/os-release", 4}, {"notices", 5},
        {"notices ditto", 6}, {"notices bash", 7}, {"umount /.linux", 8},
    };
    for (size_t i = 0; i < sizeof hidden / sizeof hidden[0]; i++) {
        char *o2 = ditto_run(&vm, hidden[i].cmd, 300, &st);
        char *stripped = xstrdup(o2);
        rstrip(stripped);
        const char *s = stripped;
        while (*s == ' ' || *s == '\n' || *s == '\t') s++;
        bool good;
        switch (hidden[i].kind) {
        case 0: good = linux_disk_ok(o2); break;
        case 1: good = !has(o2, ".linux") && !has(o2, "vda"); break;
        case 2: good = !has(o2, ".linux"); break;
        case 3: good = !strcmp(s, "ditto"); break;
        case 4: good = !strcmp(s, "ID=ditto"); break;
        case 5: good = has(o2, "ditto") && has(o2, "bash") && has(o2, "coreutils"); break;
        case 6: good = has(o2, "MIT License"); break;
        case 7: good = has(o2, "Copyright"); break;
        default: good = true;
        }
        if (st || !good) fail("%s (status %d): %s", hidden[i].cmd, st, tail(o2, 400));
        else printf("  ok   hidden disk: %s\n", hidden[i].cmd);
        free(o2), free(stripped);
    }
    vm_close(&vm);
    struct buf fsck = {0};
    char *e2[] = {"e2fsck", "-fn", img, NULL};
    if (run_prog(e2, &fsck, ERR_NULL)) fail("e2fsck -fn:\n%s", tail((char *)fsck.data, 2000));
    else printf("  e2fsck -fn: clean\n");
    remove_tree(tmp);
    for (size_t i = 0; i < failures.n; i++) printf("  FAIL: %s\n", failures.v[i]);
    if (failures.n) printf("linuxtest: %zu failure(s)\n", failures.n);
    else printf("linuxtest: ok\n");
    return failures.n ? 1 : 0;
}

/*
 * fusetest: FUSE with Ubuntu's own tools, as a desktop user uses it.
 *
 *   fusetest KERNEL INITRD MBR LOADER FUSE-PROGRAM
 *
 * A Ditto disk (tools/mkrootfs.c) with Ubuntu's fuse3 (fusermount3,
 * set-user-id root), libfuse3, libfuse2 (FUSE_DEBS) and squashfuse
 * (SQUASHFUSE_DEBS), the test's own daemon (user/tests/fuse.c, as
 * /usr/local/bin/fuse-demo) and a SquashFS image of a folder made here
 * (tools/mksqfs.c) boots in QEMU.  The user (uid 1000) then mounts
 * through fusermount3 with no help from root: the daemon's tree (read,
 * write, what /proc/mounts says, root kept out without allow_other,
 * allow_other refused until /etc/fuse.conf has user_allow_other, then
 * let in), fusermount3 -u ending the daemon, squashfuse showing the image
 * byte for byte as the folder it came from (and how fast it reads), a
 * killed daemon's mount going away by itself, and a lazy unmount (-z)
 * keeping an open file readable.  Skipped without the packages.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char SCRIPT[] =
    "#!/bin/sh\n"
    "# check-fuse's steps, run as root on the console (tools/fusetest.c)\n"
    "U=$(getent passwd 1000 | cut -d: -f1)\n"
    "H=$(getent passwd 1000 | cut -d: -f6)\n"
    "D=/opt/fusetest\n"
    "ok() { echo \"ok   fuse.$1\"; }\n"
    "no() { echo \"FAIL fuse.$1 $2\"; }\n"
    "check() { n=$1; shift; if eval \"$@\"; then ok $n; else no $n \"($*)\"; fi; }\n"
    "asuser() { /usr/lib/ditto/bin/chroot --user=$U / /usr/bin/env -i HOME=$H USER=$U \\\n"
    "    PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin /bin/sh -c \"cd; $1\"; }\n"
    "mounted() { grep -q \" $1 fuse\" /proc/mounts; }\n"
    "waitfor() { i=0; while [ $i -lt 100 ]; do eval \"$1\" && return 0; sleep 0.1; i=$((i + 1)); done; return 1; }\n"
    "\n"
    "check dev_fuse '[ -c /dev/fuse ] && [ \"$(stat -c %a /dev/fuse)\" = 666 ]'\n"
    "check fusermount3_setuid '[ \"$(stat -c %a:%U /usr/bin/fusermount3)\" = 4755:root ]'\n"
    "check etc_mtab '[ -L /etc/mtab ] && grep -q \" / \" /etc/mtab'\n"
    "check fusectl 'grep -q \" /sys/fs/fuse/connections fusectl\" /proc/mounts'\n"
    "\n"
    "# the test's daemon, mounted by the user through fusermount3\n"
    "asuser 'mkdir -p m s; fuse-demo --serve-fusermount $HOME/m > /tmp/demo.log 2>&1 &'\n"
    "check user_mounts 'waitfor \"mounted $H/m\"'\n"
    "check mount_line 'grep \" $H/m fuse.ditto-test\" /proc/mounts | grep -q \"rw,nosuid,nodev,relatime,user_id=1000,group_id=1000\"'\n"
    "check user_reads '[ \"$(asuser \"cat m/hello\")\" = \"Hello, FUSE!\" ]'\n"
    "check user_writes '[ \"$(asuser \"echo written > m/new && cat m/new\")\" = written ]'\n"
    "check ls_l 'asuser \"ls -l m\" | grep -q \"^lrwxrwxrwx .* link -> hello\"'\n"
    "check root_kept_out '! cat $H/m/hello > /dev/null 2>&1'\n"
    "check fusermount_u 'asuser \"fusermount3 -u m\" && waitfor \"! mounted $H/m\"'\n"
    "check daemon_ended 'waitfor \"! pgrep -f fuse-demo > /dev/null\"'\n"
    "\n"
    "# allow_other only with user_allow_other in /etc/fuse.conf\n"
    "asuser 'fuse-demo --serve-fusermount $HOME/m allow_other > /tmp/demo2.log 2>&1'\n"
    "check allow_other_refused 'grep -q user_allow_other /tmp/demo2.log && ! mounted $H/m'\n"
    "echo user_allow_other >> /etc/fuse.conf\n"
    "asuser 'fuse-demo --serve-fusermount $HOME/m allow_other > /tmp/demo3.log 2>&1 &'\n"
    "check allow_other 'waitfor \"mounted $H/m\" && [ \"$(cat $H/m/hello)\" = \"Hello, FUSE!\" ]'\n"
    "asuser 'fusermount3 -u m'\n"
    "\n"
    "# squashfuse (libfuse3): the image is the folder\n"
    "check squashfuse 'asuser \"squashfuse $D/data.sqfs s\" && waitfor \"mounted $H/s\"'\n"
    "check same_tree 'asuser \"diff -r $D/data s\" > /tmp/diff.log 2>&1'\n"
    "check many_names '[ \"$(asuser \"ls s/many | wc -l\")\" = 2000 ]'\n"
    "t0=$(date +%s.%N)\n"
    "asuser 'cat s/big > /dev/null'\n"
    "t1=$(date +%s.%N)\n"
    "echo \"fuse: 32 MiB through squashfuse in $(echo \"$t1 - $t0\" | bc) s\"\n"
    "t0=$(date +%s.%N)\n"
    "asuser 'cat s/big > /dev/null'\n"
    "t1=$(date +%s.%N)\n"
    "echo \"fuse: again (squashfuse opens without keep_cache: read anew) in $(echo \"$t1 - $t0\" | bc) s\"\n"
    "check killed_daemon_unmounts 'pkill -9 squashfuse; waitfor \"! mounted $H/s\"'\n"
    "\n"
    "# lazy unmount: an open file stays readable until it is closed\n"
    "asuser \"squashfuse $D/data.sqfs s\" > /tmp/sq2.log 2>&1\n"
    "waitfor \"mounted $H/s\"\n"
    "asuser 'exec 3< s/small; fusermount3 -u -z s; cat <&3' > /tmp/lazy.log 2>&1\n"
    "check lazy_umount '[ \"$(cat /tmp/lazy.log)\" = small ] && ! mounted $H/s'\n"
    "check lazy_daemon_ends 'waitfor \"! pgrep squashfuse > /dev/null\"'\n"
    "echo fuse: done\n";

int main(int argc, char **argv)
{
    tool_name = "fusetest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 6) die("usage: fusetest KERNEL INITRD MBR LOADER FUSE-PROGRAM");
    const char *kernel = argv[1], *initrd = argv[2], *mbr = argv[3], *loader = argv[4], *prog = argv[5];
    const char *fuse = getenv("FUSE_DEBS"), *sq = getenv("SQUASHFUSE_DEBS");
    if (!have_prog("dpkg-query") || !have_prog("mke2fs") || !fuse || !*fuse || !sq || !*sq) {
        printf("fusetest: skipped (needs a Debian or Ubuntu host and FUSE_DEBS, SQUASHFUSE_DEBS)\n");
        return 0;
    }
    struct argv mk = {0};
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("fusetest.");
    char *tree = xasprintf("%s/tree", tmp), *img = xasprintf("%s/linux.img", tmp), *disk = xasprintf("%s/ditto.img", tmp);
    argv_addf(&mk, "%s/mkrootfs", tools);
    argv_add(&mk, tree);
    argv_add(&mk, "--tree");
    for (char *c = xstrdup(sq), *save = NULL, *t = strtok_r(c, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        if (access(t, R_OK)) { printf("fusetest: skipped (%s is missing)\n", t); return 0; }
        argv_addf(&mk, "--deb=%s", t);
    }
    for (char *c = xstrdup(fuse), *save = NULL, *t = strtok_r(c, " ", &save); t; t = strtok_r(NULL, " ", &save))
        if (access(t, R_OK)) { printf("fusetest: skipped (%s is missing)\n", t); return 0; }
    struct buf o = {0};
    if (run_prog(argv_get(&mk), &o, ERR_MERGE)) die("mkrootfs failed: %s", o.data);

    /* the daemon, the folder and its image, the steps */
    char *bin = xasprintf("%s/usr/local/bin", tree);
    dirs_make(bin);
    char *demo = xasprintf("%s/fuse-demo", bin);
    copy_file(prog, demo);
    chmod(demo, 0755);
    char *d = xasprintf("%s/opt/fusetest/data", tree);
    char *many = xasprintf("%s/many", d), *deep = xasprintf("%s/a/b/c", d);
    dirs_make(many);
    dirs_make(deep);
    for (int i = 0; i < 2000; i++) {
        char *f = xasprintf("%s/file-%04d.txt", many, i), *t = xasprintf("%d\n", i);
        write_file(f, t, strlen(t));
        free(f), free(t);
    }
    char *small = xasprintf("%s/small", d);
    write_file(small, "small", 5);
    char *bigp = xasprintf("%s/big", d);
    size_t bn = 32u << 20;
    uint8_t *big = xmalloc(bn);
    uint32_t x = 12345;
    for (size_t i = 0; i < bn; i++) { x = x * 1103515245u + 12345u; big[i] = (uint8_t)(x >> 16); }
    write_file(bigp, big, bn);
    free(big);
    char *deepf = xasprintf("%s/deep.txt", deep);
    write_file(deepf, "deep\n", 5);
    char *ln = xasprintf("%s/link", d);
    if (symlink("a/b/c/deep.txt", ln)) die_errno("symlink");
    char *sqfs = xasprintf("%s/opt/fusetest/data.sqfs", tree), *mksq = xasprintf("%s/mksqfs", tools);
    char *ms[] = {mksq, d, sqfs, NULL};
    if (run_prog(ms, &o, ERR_MERGE)) die("mksqfs failed");
    char *script = xasprintf("%s/opt/fusetest/run.sh", tree);
    write_file(script, SCRIPT, sizeof SCRIPT - 1);
    ext4_from_dir(img, "ditto-linux", tree, 2048);
    remove_tree(tree);
    char *md[] = {xasprintf("%s/mkdisk", tools), "--mbr", (char *)mbr, "--loader", (char *)loader, "--kernel",
                  (char *)kernel, "--initrd", (char *)initrd, "--data", img, "-o", disk, NULL};
    if (run_prog(md, &o, ERR_MERGE)) die("mkdisk failed: %s", o.data);
    unlink(img);

    struct vm vm;
    const char *disks[] = {disk, NULL};
    struct ditto_opts opts = {.kernel = kernel, .initrd = initrd, .disks = disks, .mem = "1536M"};
    if (!ditto_boot(&vm, &opts)) die("Ditto did not boot");
    int st;
    char *out = ditto_run(&vm, "sh /opt/fusetest/run.sh", 600, &st);
    int pass = 0, fail = 0;
    bool done = has(out, "fuse: done");
    for (char *line = out, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        rstrip(line);
        if (starts_with(line, "ok   ")) pass++;
        else if (starts_with(line, "FAIL ")) fail++;
        else if (!starts_with(line, "fuse: ")) continue;
        printf("    %s\n", line);
    }
    if (!done) { printf("    FAIL fuse.script did not finish\n"); fail++; }
    if (fail) {
        char *log = ditto_try_run(&vm, "cat /tmp/demo.log /tmp/demo2.log /tmp/demo3.log /tmp/diff.log /tmp/lazy.log /tmp/sq2.log 2>&1 | tail -30", 30, &st);
        if (log) print_last_lines("    | ", log, 30);
    }
    ditto_poweroff(&vm, 60);
    vm_close(&vm);
    remove_tree(tmp);
    printf("fusetest: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}

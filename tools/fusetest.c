/*
 * fusetest: FUSE with Ubuntu's own tools, as a desktop user uses it.
 *
 *   fusetest KERNEL INITRD MBR LOADER FUSE-PROGRAM
 *
 * A Ditto disk (tools/mkrootfs.c) with Ubuntu's fuse3 (fusermount3,
 * set-user-id root), libfuse3, libfuse2 (FUSE_DEBS), squashfuse, sshfs and
 * OpenSSH's sftp-server (SQUASHFUSE_DEBS), the test's own daemon
 * (user/tests/fuse.c, as /usr/local/bin/fuse-demo) and a SquashFS image
 * of a folder made here
 * (tools/mksqfs.c) boots in QEMU.  The user (uid 1000) then mounts
 * through fusermount3 with no help from root: the daemon's tree (read,
 * write, what /proc/mounts says, root kept out without allow_other,
 * allow_other refused until /etc/fuse.conf has user_allow_other, then
 * let in), fusermount3 -u ending the daemon, squashfuse showing the image
 * byte for byte as the folder it came from (and how fast it reads), a
 * killed daemon's mount going away by itself; sshfs over sftp-server on a
 * pipe (no network) writing, appending, truncating, renaming, linking,
 * chmod, utimes, removing, copying a tree and a git commit, all seen on
 * the folder it serves; a stopped daemon whose users are still killed
 * while the rest of the system goes on; and a lazy unmount (-z) keeping
 * an open file readable.  Skipped without the packages.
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
    "# sshfs (libfuse3, the write operations an editor, cp and git use), talking\n"
    "# to sftp-server over a pipe where it would run ssh: no network\n"
    "asuser 'mkdir -p remote r; sshfs -o ssh_command=/opt/fusetest/sftp.sh x:$HOME/remote $HOME/r' > /tmp/sshfs.log 2>&1\n"
    "check sshfs 'waitfor \"mounted $H/r\" && grep -q \" $H/r fuse.sshfs \" /proc/mounts'\n"
    "check sshfs_writes '[ \"$(asuser \"echo hi > r/a && cat remote/a\")\" = hi ]'\n"
    "check sshfs_big_write 'asuser \"head -c 5000000 $D/data/big > r/big && cmp r/big remote/big && cmp -n 5000000 r/big $D/data/big\"'\n"
    "check sshfs_append_truncate 'asuser \"echo more >> r/a && truncate -s 2 r/big\" && [ \"$(wc -l < $H/remote/a)\" = 2 ] && [ \"$(stat -c %s $H/remote/big)\" = 2 ]'\n"
    "check sshfs_mkdir_rename_symlink '[ \"$(asuser \"mkdir r/d && mv r/a r/d/b && ln -s d/b r/l && tail -n 1 r/l\")\" = more ] && [ -f $H/remote/d/b ] && [ \"$(readlink $H/remote/l)\" = d/b ]'\n"
    "check sshfs_chmod_utimes 'asuser \"chmod 640 r/d/b && touch -d @1600000000 r/d/b\" && [ \"$(stat -c %a:%Y $H/remote/d/b)\" = 640:1600000000 ] && [ \"$(asuser \"stat -c %a:%Y r/d/b\")\" = 640:1600000000 ]'\n"
    "check sshfs_remove 'asuser \"rm r/l r/d/b && rmdir r/d\" && [ ! -e $H/remote/d ] && [ ! -e $H/remote/l ]'\n"
    "check sshfs_copy_tree 'asuser \"cp -r $D/data/a r/a && diff -r $D/data/a remote/a\"'\n"
    "if asuser 'command -v git' > /dev/null; then\n"
    "  asuser 'cd r && timeout 120 sh -c \"git init -q g && cd g && echo x > f && git add f && git -c user.name=t -c user.email=t@ditto.invalid commit -qm one && git log --oneline\"' > /tmp/git.log 2>&1\n"
    "  check sshfs_git '[ \"$(wc -l < /tmp/git.log)\" = 1 ] && grep -q one /tmp/git.log'\n"
    "fi\n"
    "# a daemon that does not answer: its users can still be killed, the rest goes on\n"
    "pkill -STOP -x sshfs\n"
    "t0=$(date +%s)\n"
    "asuser 'timeout -s KILL 2 cat r/not-yet' > /dev/null 2>&1; rc=$?\n"
    "t1=$(date +%s)\n"
    "check frozen_daemon_killable '[ $rc = 137 ] && [ $((t1 - t0)) -lt 8 ]'\n"
    "check frozen_daemon_holds_up_only_its_users 'timeout 3 ls /opt/fusetest > /dev/null'\n"
    "pkill -CONT -x sshfs\n"
    "check sshfs_answers_again '[ \"$(asuser \"timeout 20 cat r/a/b/c/deep.txt\")\" = deep ]'\n"
    "asuser 'timeout 30 fusermount3 -u r' > /tmp/sshfs-u.log 2>&1; urc=$?\n"
    "check sshfs_unmount '[ $urc = 0 ] && waitfor \"! mounted $H/r\"'\n"
    "check sshfs_daemon_ends 'waitfor \"! pgrep -x sshfs > /dev/null\"'\n"
    "if mounted $H/r || pgrep -x sshfs > /dev/null; then\n"
    "  { cat /tmp/sshfs-u.log; grep \" $H/r \" /proc/mounts; grep . /sys/fs/fuse/connections/*/waiting\n"
    "    for p in $(pgrep -x sshfs) $(pgrep -f sftp-server); do for t in /proc/$p/task/*; do echo \"$t $(cut -d\\  -f3 $t/stat) $(cat $t/syscall)\"; done; ls -l /proc/$p/fd; done; grep -l fuse.sshfs /proc/[0-9]*/mounts; ls -l /proc/*/cwd 2>/dev/null | grep \" $H/r\"; } > /tmp/sshfs-dbg.log 2>&1\n"
    "fi\n"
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
    /* sshfs runs this where it would run ssh (its arguments name a host): the
       SFTP server on sshfs's pipes */
    char *sftp = xasprintf("%s/opt/fusetest/sftp.sh", tree);
    static const char SFTP[] = "#!/bin/sh\nexec /usr/lib/openssh/sftp-server\n";
    write_file(sftp, SFTP, sizeof SFTP - 1);
    chmod(sftp, 0755);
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
    char *out = ditto_try_run(&vm, "sh /opt/fusetest/run.sh", 600, &st);
    if (!out) {
        /* a step that never ended: the steps it got through say which */
        char *seen = xstrndup((const char *)vm.seen.data, vm.seen.len);
        print_last_lines("    | ", seen, 25);
        vm_close(&vm);
        die("the steps did not finish");
    }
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
        char *log = ditto_try_run(&vm, "cat /tmp/demo.log /tmp/demo2.log /tmp/demo3.log /tmp/diff.log /tmp/lazy.log /tmp/sq2.log /tmp/sshfs.log /tmp/git.log /tmp/sshfs-dbg.log 2>&1 | tail -60", 30, &st);
        if (log) print_last_lines("    | ", log, 60);
    }
    ditto_poweroff(&vm, 60);
    vm_close(&vm);
    remove_tree(tmp);
    printf("fusetest: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}

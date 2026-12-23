/*
 * roottest: Ditto's root on the disk (user/sbin/init.c, rootsetup.h).
 *
 *   roottest KERNEL INITRD MBR LOADER
 *
 * A Ditto disk as it shipped before the one tree: partition 2 holds the
 * Linux programs' files (tools/mkrootfs.c, with fish when FISH_DEBS has
 * it), /ditto/x.sh, and something in root's 다운로드.  Five boots of it:
 *
 *   1. the first boot of the new Ditto moves it: partition 2 becomes "/",
 *      Ditto's system hangs at /run/ditto/system, Linux programs run with
 *      no chroot, the old /ditto is kept aside, the downloads are the
 *      user's, the user's home has its Korean folders, fish is the login
 *      shell; things are changed for the next boot, and it powers off
 *   2. the changes are still there (/etc, /root, the home); a file of /etc
 *      that Ditto installed and nobody touched follows a new image, one
 *      that was changed stays and gets NAME.ditto-new; e2fsck finds the
 *      file system clean after each power-off
 *   3. ditto.root=ram: the disk is not used
 *   4. the file system marked as having errors: Ditto comes up from the
 *      image, says why and how to recover, and the disk is untouched
 *   5. repaired (the mark taken off), the disk is the root again
 *
 * Needs a Debian or Ubuntu host (mkrootfs, debugfs, e2fsck); skipped
 * elsewhere.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct vm vm;
static const char *kernel, *initrd;
static char *disk, *part;

static char *run(const char *cmd, int *st)
{
    int s;
    char *o = ditto_run(&vm, cmd, 300, &s);
    if (st) *st = s;
    return o;
}

static void debugfs_w(const char *img, const char *cmd)
{
    char *argv[] = {"debugfs", "-w", "-R", (char *)cmd, (char *)img, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, true)) die("debugfs %s failed: %s", cmd, out.data);
    buf_free(&out);
}

/* Partition 2's place in the disk image: its first sector and its count. */
static void part2(uint32_t *lba, uint32_t *n)
{
    int fd = open(disk, O_RDONLY);
    uint8_t mbr[512];
    if (fd < 0 || pread(fd, mbr, 512, 0) != 512) die("%s: cannot read", disk);
    close(fd);
    *lba = get32(mbr + 446 + 16 + 8);
    *n = get32(mbr + 446 + 16 + 12);
}

/* Partition 2 out of the disk and back (debugfs and e2fsck work on it). */
static void take_part(void)
{
    uint32_t lba, n;
    part2(&lba, &n);
    char *ifo = xasprintf("if=%s", disk), *ofo = xasprintf("of=%s", part), *sk = xasprintf("skip=%u", lba),
         *co = xasprintf("count=%u", n);
    char *dd[] = {"dd", ifo, ofo, "bs=512", sk, co, "conv=sparse", "status=none", NULL};
    if (run_prog(dd, NULL, false)) die("dd failed");
}

static void put_part(void)
{
    uint32_t lba, n;
    part2(&lba, &n);
    char *ifo = xasprintf("if=%s", part), *ofo = xasprintf("of=%s", disk), *se = xasprintf("seek=%u", lba);
    char *dd[] = {"dd", ifo, ofo, "bs=512", se, "conv=notrunc,sparse", "status=none", NULL};
    if (run_prog(dd, NULL, false)) die("dd failed");
}

static void fsck_clean(const char *when)
{
    take_part();
    struct buf out = {0};
    char *e2[] = {"e2fsck", "-fn", part, NULL};
    int st = run_prog(e2, &out, ERR_MERGE);
    char *name = xasprintf("e2fsck -fn after %s: clean", when);
    vm_check(name, st == 0, (char *)out.data);
    buf_free(&out);
}

static bool boot(const char *append, const char **console)
{
    const char *disks[] = {disk, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks, .append = append};
    if (!ditto_boot(&vm, &o)) return false;
    if (console) *console = (const char *)vm.seen.data;
    return true;
}

static void poweroff(void)
{
    if (!ditto_poweroff(&vm, 60)) vm_check("powers off", false, "");
}

int main(int argc, char **argv)
{
    tool_name = "roottest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 5) die("usage: roottest KERNEL INITRD MBR LOADER");
    kernel = argv[1], initrd = argv[2];
    const char *mbr = argv[3], *loader = argv[4];
    if (!have_prog("dpkg-query") || !have_prog("mkfs.ext4") || !have_prog("debugfs")) {
        printf("roottest: skipped (needs a Debian or Ubuntu host with e2fsprogs)\n");
        return 0;
    }
    check_prefix = "root";
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("roottest-");
    char *img = xasprintf("%s/linux.img", tmp), *mkrootfs = xasprintf("%s/mkrootfs", tools);
    part = xasprintf("%s/part.img", tmp);
    disk = xasprintf("%s/ditto.img", tmp);
    {
        char *mk[] = {mkrootfs, img, "1024", NULL};
        struct buf o = {0};
        if (run_prog(mk, &o, false)) die("mkrootfs failed");
        buf_free(&o);
    }
    bool fish = false;
    {
        char *argv2[] = {"debugfs", "-R", "stat /usr/bin/fish", img, NULL};
        struct buf o = {0};
        fish = run_prog(argv2, &o, ERR_MERGE) == 0 && has((char *)o.data, "Type: regular");
        buf_free(&o);
    }
    if (!fish) printf("roottest: no fish on the disk (FISH_DEBS); its checks are skipped\n");
    /* the old layout: /ditto/x.sh, and root's downloads */
    debugfs_w(img, "mkdir /ditto");
    char *x = xasprintf("write %s/tools/dist/x.sh /ditto/x.sh", src_dir());
    debugfs_w(img, x);
    char *f = xasprintf("%s/old.txt", tmp);
    write_file(f, "from before\n", 12);
    debugfs_w(img, "mkdir /root/다운로드");
    char *w = xasprintf("write %s /root/다운로드/old.txt", f);
    debugfs_w(img, w);
    char *mkdisk = xasprintf("%s/mkdisk", tools);
    char *md[] = {mkdisk, "--mbr", (char *)mbr, "--loader", (char *)loader, "--kernel", (char *)kernel,
                  "--initrd", (char *)initrd, "--data", img, "-o", disk, NULL};
    struct buf o3 = {0};
    if (run_prog(md, &o3, true)) die("mkdisk failed: %s", o3.data);
    unlink(img);

    /* ---- 1. the first boot: the old disk becomes the root ---- */
    printf("  1. 첫 부팅: 예전 디스크가 루트로\n");
    const char *con;
    if (!boot(NULL, &con)) die("Ditto did not boot to a shell");
    if (getenv("ROOTTEST_DUMP")) printf("%s\n", con);
    vm_check("the move is announced", has(con, "예전 리눅스 프로그램 디스크를 Ditto의 루트로 옮깁니다"), con);
    int st;
    char *r = run("cat /run/ditto/root; grep ' / ' /proc/mounts", &st);
    vm_check("partition 2 is /", has(r, "/dev/vda2\n") && has(r, "/dev/vda2 / ext4 rw"), r);
    r = run("readlink /usr/lib/ditto; ls /usr/lib/ditto/bin/dsh /usr/lib/ditto/first/mount /run/ditto/system/sbin/init", &st);
    vm_check("Ditto's system is the image at /run/ditto/system", st == 0 && has(r, "/run/ditto/system/lib/ditto"), r);
    r = run("readlink /bin; ls -l /usr/bin/bash | cut -c1; readlink /usr/bin/dwin; readlink /usr/bin/hwinfo", &st);
    vm_check("one tree: /bin is /usr/bin, Linux's files there, Ditto's commands linked in",
             has(r, "usr/bin\n-\n/run/ditto/system/bin/dwin\n/run/ditto/system/bin/hwinfo"), r);
    r = run("bash -c 'echo bash $BASH_VERSINFO; ls --version | head -n 1'", &st);
    vm_check("Linux programs run straight from /", st == 0 && has(r, "bash 5") && has(r, "GNU coreutils"), r);
    r = run("echo $PATH; command -v mount ls", &st);
    vm_check("PATH: Ditto's first/, then Linux's, then Ditto's own",
             has(r, "/usr/lib/ditto/first:") && has(r, ":/usr/lib/ditto/bin") && has(r, "/usr/lib/ditto/first/mount") &&
             has(r, "/usr/bin/ls"), r);
    r = run("linux id; linux sh -c 'echo $HOME'", &st);
    vm_check("linux runs programs as the user, without chroot", has(r, "uid=1000(user)") && has(r, "/home/user"), r);
    r = run("ls -a / | grep -c -x -e ditto -e .linux; ls /var/lib/ditto/legacy", &st);
    vm_check("the old /ditto is kept out of sight", has(r, "0\n") && has(r, "x.sh"), r);
    r = run("ls -l /home/user/다운로드; cat /home/user/다운로드/old.txt; ls /root/다운로드 | wc -l", &st);
    vm_check("root's downloads are the user's now", has(r, " user ") && has(r, "from before") && has(r, "\n0"), r);
    r = run("ls /home/user; grep DOWNLOAD /home/user/.config/user-dirs.dirs", &st);
    vm_check("the home has its Korean folders",
             has(r, "다운로드") && has(r, "문서") && has(r, "사진") && has(r, "음악") && has(r, "동영상") &&
             has(r, "바탕화면") && has(r, "XDG_DOWNLOAD_DIR=\"$HOME/다운로드\""), r);
    r = run("grep -c ditto /etc/profile; ls /var/lib/ditto/old-etc", &st);
    vm_check("Ditto's /etc/profile, the old one kept", has(r, "profile"), r);
    r = run("ls -l /usr/lib/ditto/bin/sudo | cut -c1-10; linux sudo -n id -u", &st);
    vm_check("sudo: set-user-id, and the user becomes root", has(r, "-rwsr-xr-x") && has(r, "\n0"), r);
    if (fish) {
        r = run("grep -e ^root: -e ^user: /etc/passwd | cut -d: -f7", &st);
        vm_check("fish is the login shell of root and the user", has(r, "/usr/bin/fish\n/usr/bin/fish"), r);
        r = run("fish -c 'echo 안녕 (math 6 \\* 7); set -q fish_greeting; and echo greeting-set (count $fish_greeting); "
                "complete -C\"pkg ins\"; functions -q fish_prompt; and echo prompt'", &st);
        vm_check("fish runs, with Ditto's settings (no greeting, pkg completion)",
                 has(r, "안녕 42") && has(r, "greeting-set 0") && has(r, "install") && has(r, "prompt"), r);
        r = run("chsh -s /bin/bash user && grep ^user: /etc/passwd && chsh -s fish user && grep ^user: /etc/passwd", &st);
        vm_check("chsh changes the login shell", has(r, ":/bin/bash\n") && has(r, ":/usr/bin/fish"), r);
    }
    /* changes for the next boot */
    run("echo kept > /etc/ditto-test; mkdir -p /root/p && echo r > /root/p/f; "
        "echo mine > /home/user/문서/a.txt && chown user:user /home/user/문서/a.txt", NULL);
    /* as if the image before had other versions of rc and motd: rc was not
       touched (it follows the new image), motd was (it stays) */
    run("echo '# an older rc' > /etc/rc && cp /etc/rc /var/lib/ditto/etc/etc/rc; "
        "echo 'older motd' > /var/lib/ditto/etc/etc/motd; echo 'my motd' > /etc/motd; sync", NULL);
    poweroff();
    fsck_clean("the first boot");

    /* ---- 2. what was changed stays ---- */
    printf("  2. 다시 켜기: 바꾼 것이 남음\n");
    if (!boot(NULL, &con)) die("Ditto did not boot to a shell the second time");
    vm_check("no second move", !has(con, "처음 한 번"), con);
    r = run("cat /etc/ditto-test /root/p/f /home/user/문서/a.txt", &st);
    vm_check("/etc, /root and the home kept their changes", has(r, "kept\nr\nmine"), r);
    r = run("grep -c 'an older rc' /etc/rc; grep -c dhcp /etc/rc; cat /etc/motd; ls /etc/motd.ditto-new", &st);
    vm_check("/etc: the untouched rc follows the image, the changed motd stays beside motd.ditto-new",
             has(r, "0\n") && has(r, "my motd") && has(r, "/etc/motd.ditto-new"), r);
    vm_check("and that is said on the console", has(con, "motd.ditto-new"), con);
    run("rm -f /etc/motd.ditto-new; cp /run/ditto/system/etc/motd /etc/motd", NULL);
    poweroff();
    fsck_clean("the second boot");

    /* ---- 3. ditto.root=ram ---- */
    printf("  3. ditto.root=ram\n");
    if (!boot("console=ttyS0 ditto.root=ram ditto.shell=/bin/sh", &con)) die("Ditto did not boot with ditto.root=ram");
    r = run("grep ' / ' /proc/mounts; test -e /run/ditto/root || echo no-disk-root; cat /etc/ditto-test 2>&1", &st);
    vm_check("the image is the root, the disk unused", has(r, "ramfs / ramfs") && has(r, "no-disk-root") && !has(r, "kept"), r);
    vm_ask(&vm, "no fallback message", "cat /run/ditto/fallback 2>/dev/null | wc -l", "0", 30);
    poweroff();

    /* ---- 4. a damaged file system: the image root, and how to recover ---- */
    printf("  4. 손상된 파일 시스템: 메모리로 켜고 고치는 법 안내\n");
    take_part();
    debugfs_w(part, "ssv state 3");         /* valid, with errors */
    put_part();
    if (!boot(NULL, &con)) die("Ditto did not boot with a damaged root");
    vm_check("the console says the disk root could not be used, and how to recover",
             has(con, "디스크의 루트를 쓰지 못해 메모리에서 켰습니다") && has(con, "e2fsck") &&
             has(con, "ditto.root=ram") && has(con, "/dev/vda2"), con);
    r = run("grep ' / ' /proc/mounts; cat /run/ditto/fallback; ls /home/user", &st);
    vm_check("Ditto runs from the image, with a home of its own",
             has(r, "ramfs / ramfs") && has(r, "/dev/vda2") && has(r, "다운로드"), r);
    r = run("mkdir -p /mnt/disk && mount -r /dev/vda2 /mnt/disk && cat /mnt/disk/etc/ditto-test; umount /mnt/disk", &st);
    vm_check("the disk is untouched and can be read", has(r, "kept"), r);
    poweroff();

    /* ---- 5. repaired ---- */
    printf("  5. 고친 뒤\n");
    take_part();
    debugfs_w(part, "ssv state 1");
    put_part();
    if (!boot(NULL, &con)) die("Ditto did not boot after the repair");
    r = run("grep ' / ' /proc/mounts; cat /etc/ditto-test", &st);
    vm_check("the disk is the root again", has(r, "/dev/vda2 / ext4 rw") && has(r, "kept"), r);
    poweroff();
    fsck_clean("the last boot");

    remove_tree(tmp);
    printf("roottest: %d개 중 %d개 통과, %d개 실패\n", checks_passed + checks_failed, checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}

/*
 * apttest: installing Linux programs in Ditto with pkg (apt and dpkg).
 *
 *   apttest build/ditto.bin build/ditto-initramfs.cpio MBR LOADER
 *
 * tools/mkrootfs.c makes the Linux programs' disk, which carries apt, dpkg
 * and dpkg's record of what is on it.  This builds a small package here
 * (ditto-hello: a program, a maintainer script that runs at install, and
 * a dependency on bash, which the disk has), puts it in a package archive
 * served over HTTP from this machine, and in Ditto: points apt at it,
 * runs pkg update, pkg install (bash must not be fetched again, the
 * record says it is there), runs the program with linux, finds its
 * .desktop tile in the start menu's list (dwin --apps), lists, removes,
 * and checks that pkg's output names no archive address.  The files sit
 * as they ship: partition 2 of a Ditto disk (tools/mkdisk.c --data), which
 * the boot makes "/" (one tree, user/sbin/rootsetup.h).  e2fsck checks that
 * partition after Ditto powers off.  The build host must be Debian or Ubuntu (dpkg-deb).
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int nresults, npassed;
static struct vm vm;
static char **said;
static size_t nsaid;

static void apt_check(const char *name, bool ok, const char *detail)
{
    nresults++;
    npassed += ok;
    printf("    %s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok && detail && *detail) print_last_lines("         | ", detail, 12);
}

static char *run(const char *cmd, int *st)
{
    int s;
    char *o = ditto_run(&vm, cmd, 600, &s);
    said = xrealloc(said, (nsaid + 1) * sizeof *said);
    said[nsaid++] = xstrdup(o);
    if (st) *st = s;
    return o;
}

static void mkdirs(const char *p)
{
    char *cmd = xasprintf("mkdir -p '%s'", p);
    if (run_sh(cmd, NULL)) die("mkdir %s failed", p);
    free(cmd);
}

static void put(const char *dir, const char *name, const char *text, int mode)
{
    char *p = xasprintf("%s/%s", dir, name);
    write_file(p, text, strlen(text));
    if (mode) chmod(p, mode);
    free(p);
}

/* The archive's index: Packages, and the Release that gives its hash
   (apt checks it even for a trusted source). */
static void write_index(const char *repo, const char *packages)
{
    put(repo, "Packages", packages, 0);
    char *psum = sha256_hex(packages, strlen(packages));
    char *release = xasprintf("Origin: ditto-test\nLabel: ditto-test\nSuite: stable\nCodename: stable\n"
                              "Architectures: amd64 all\nDate: Tue, 22 Dec 2026 00:00:00 UTC\n"
                              "SHA256:\n %s %zu Packages\n",
                              psum, strlen(packages));
    put(repo, "Release", release, 0);
    free(psum);
    free(release);
}

/* The index's stanza for the package that appears in the archive only
   after Ditto fetched its lists: ditto-later, a program. */
static char *make_later(const char *tmp, const char *repo)
{
    char *root = xasprintf("%s/later", tmp), *d;
    d = xasprintf("%s/DEBIAN", root), mkdirs(d), free(d);
    d = xasprintf("%s/usr/bin", root), mkdirs(d), free(d);
    put(root, "DEBIAN/control",
        "Package: ditto-later\nVersion: 1.0\nArchitecture: all\nMaintainer: Ditto <noreply@example.invalid>\n"
        "Description: a package added to the archive later\n", 0);
    put(root, "usr/bin/ditto-later", "#!/bin/sh\necho later package here\n", 0755);
    char *deb = xasprintf("%s/ditto-later_1.0_all.deb", repo);
    char *argv[] = {"dpkg-deb", "--root-owner-group", "-Zxz", "--build", root, deb, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, true)) die("dpkg-deb failed: %s", out.data);
    size_t dlen;
    uint8_t *data = read_file(deb, &dlen);
    char *dsum = sha256_hex(data, dlen);
    return xasprintf("Package: ditto-later\nVersion: 1.0\nArchitecture: all\n"
                     "Maintainer: Ditto <noreply@example.invalid>\n"
                     "Filename: ./ditto-later_1.0_all.deb\nSize: %zu\nSHA256: %s\n"
                     "Description: a package added to the archive later\n\n",
                     dlen, dsum);
}

static char *packages1;

static char *make_deb(const char *tmp)
{
    char *root = xasprintf("%s/pkg", tmp), *d;
    d = xasprintf("%s/DEBIAN", root), mkdirs(d), free(d);
    d = xasprintf("%s/usr/bin", root), mkdirs(d), free(d);
    d = xasprintf("%s/usr/share/applications", root), mkdirs(d), free(d);
    put(root, "usr/share/applications/ditto-hello.desktop",
        "[Desktop Entry]\nType=Application\nName=Hello\nName[ko]=안녕 프로그램\nExec=ditto-hello %U\n"
        "Terminal=true\nKeywords=greeting;\n", 0);
    put(root, "DEBIAN/control",
        "Package: ditto-hello\nVersion: 1.0\nArchitecture: all\nMaintainer: Ditto <noreply@example.invalid>\n"
        "Depends: bash\nDescription: a test package for Ditto's pkg\n", 0);
    put(root, "DEBIAN/postinst", "#!/bin/sh\nset -e\necho installed > /var/lib/ditto-hello-postinst\n", 0755);
    put(root, "usr/bin/ditto-hello", "#!/bin/bash\necho \"hello from a package, bash $BASH_VERSINFO\"\n", 0755);
    char *repo = xasprintf("%s/repo", tmp);
    mkdirs(repo);
    char *deb = xasprintf("%s/ditto-hello_1.0_all.deb", repo);
    char *argv[] = {"dpkg-deb", "--root-owner-group", "-Zxz", "--build", root, deb, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, true)) die("dpkg-deb failed: %s", out.data);
    size_t dlen;
    uint8_t *data = read_file(deb, &dlen);
    char *dsum = sha256_hex(data, dlen);
    char *packages = xasprintf("Package: ditto-hello\nVersion: 1.0\nArchitecture: all\n"
                               "Maintainer: Ditto <noreply@example.invalid>\n"
                               "Depends: bash\nFilename: ./ditto-hello_1.0_all.deb\nSize: %zu\nSHA256: %s\n"
                               "Description: a test package for Ditto's pkg\n\n",
                               dlen, dsum);
    write_index(repo, packages);
    packages1 = packages;
    return repo;
}

static void write_disk_file(const char *img, const char *src, const char *dst)
{
    char *cmd = xasprintf("write %s %s", src, dst);
    char *argv[] = {"debugfs", "-w", "-R", cmd, (char *)img, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, true)) die("debugfs failed");
    buf_free(&out);
    free(cmd);
}

int main(int argc, char **argv)
{
    tool_name = "apttest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 5) die("usage: apttest KERNEL INITRD MBR LOADER");
    const char *kernel = argv[1], *initrd = argv[2], *mbr = argv[3], *loader = argv[4];
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    if (!have_prog("dpkg-deb") || !have_prog("mkfs.ext4")) {
        printf("apttest: skipped (needs a Debian or Ubuntu host)\n");
        return 0;
    }
    char *tmp = make_temp_dir("apttest-");
    char *repo = make_deb(tmp);
    int port = http_serve_dir(repo, false);
    char *img = xasprintf("%s/linux.img", tmp), *mkrootfs = xasprintf("%s/mkrootfs", tools);
    struct buf out = {0};
    char *mk[] = {mkrootfs, img, "1024", NULL};
    if (run_prog(mk, &out, false)) die("mkrootfs failed");
    for (char *line = (char *)out.data, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (strstr(line, "dpkg knows")) printf("    %s\n", line);
    }
    {
        char *argv2[] = {"debugfs", "-w", "-R", "mkdir /ditto", img, NULL};
        struct buf o2 = {0};
        if (run_prog(argv2, &o2, true)) die("debugfs failed");
        char *x = xasprintf("%s/tools/dist/x.sh", src_dir());
        write_disk_file(img, x, "/ditto/x.sh");
        /* as if a user other than root had made the disk: its files theirs */
        static const char *const own[] = {"sif /usr/bin uid 1234", "sif /usr/bin/bash uid 1234",
                                          "sif /usr/bin/bash gid 1234", "sif /usr/bin/su uid 1234"};
        for (int i = 0; i < 4; i++) {
            char *a4[] = {"debugfs", "-w", "-R", (char *)own[i], img, NULL};
            run_prog(a4, NULL, ERR_NULL);
        }
    }
    char *disk = xasprintf("%s/ditto.img", tmp), *mkdisk = xasprintf("%s/mkdisk", tools);
    char *md[] = {mkdisk, "--mbr", (char *)mbr, "--loader", (char *)loader, "--kernel", (char *)kernel,
                  "--initrd", (char *)initrd, "--data", img, "-o", disk, NULL};
    struct buf o3 = {0};
    if (run_prog(md, &o3, true)) die("mkdisk failed: %s", o3.data);
    unlink(img);

    const char *disks[] = {disk, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks};
    if (!ditto_boot(&vm, &o)) {
        remove_tree(tmp);
        die("Ditto did not boot to a shell");
    }
    int st;
    char *r = run("sh /lib/ditto/linux-disk", &st), *l = last_line(r);
    bool ok = !strcmp(l, "/");
    if (ok) ok = has(run("grep ' / ' /proc/mounts", NULL), "/dev/vda2 / ext4");
    apt_check("the files are the root: the Ditto disk's partition 2 is /", ok, r);
    run("rm -f /etc/apt/sources.list.d/ditto.sources", NULL);
    char *c = xasprintf("echo 'deb [trusted=yes] http://10.0.2.2:%d ./' > /etc/apt/sources.list.d/test.list", port);
    run(c, NULL);
    r = run("pkg update", &st);
    apt_check("pkg update reads the archive", st == 0 && !has(r, "Err") && has(r, "Reading package lists"), r);
    r = run("pkg install ditto-hello", &st);
    apt_check("pkg install ditto-hello", st == 0 && has(r, "Setting up ditto-hello"), r);
    {
        /* what apt says it gets: after "NEW packages", before "upgraded" */
        const char *p = r, *q;
        while ((q = strstr(p, "NEW packages"))) p = q + strlen("NEW packages");
        char *part = xstrdup(p == r ? r : p), *u = strstr(part, "upgraded");
        if (u) *u = 0;
        struct buf b = {0};
        buf_reserve(&b, 0);
        for (char *s = part; *s;) {
            if (starts_with(s, "ditto-hello")) s += strlen("ditto-hello");
            else buf_addc(&b, *s++);
        }
        apt_check("bash not fetched again (dpkg's record has it)", !has((char *)b.data, "bash"), r);
    }
    r = run("linux ditto-hello", &st);
    apt_check("the installed program runs", has(r, "hello from a package, bash 5"), r);
    /* Programs run as the disk's user, as on Linux; --root as root. */
    r = run("linux id", &st);
    apt_check("linux runs programs as the user",
              has(r, "uid=1000(user) gid=1000(user)") && has(r, "(audio)") && has(r, "(video)") && has(r, "(input)"), r);
    r = run("linux --root id -u", &st);
    l = last_line(r);
    apt_check("linux --root runs them as root", !strcmp(l, "0"), r);
    r = run("linux sh -c 'echo $HOME; touch ~/made && stat -c %u:%g ~/made; touch /etc/made'", &st);
    apt_check("the user has a home of its own and no more",
              has(r, "/home/user\n") && has(r, "1000:1000") && has(r, "Permission denied"), r);
    r = run("linux sh -c 'grep -E \"^(Uid|Gid|CapEff)\" /proc/self/status; ls -ld $XDG_RUNTIME_DIR'", &st);
    apt_check("its ids as Linux shows them",
              has(r, "Uid:\t1000\t1000\t1000\t1000") && has(r, "CapEff:\t0000000000000000") &&
              has(r, "drwx------") && has(r, "/run/user/1000"), r);
    /* A program that refuses root, as Steam's launcher does. */
    run("mkdir -p /usr/local/bin && printf '#!/bin/sh\\nif [ \"$(id -u)\" = 0 ]; then echo \"Error: Cannot run as root user\"; exit 1; fi\\n"
        "echo running as $(id -un)\\n' > /usr/local/bin/noroot && chmod 755 /usr/local/bin/noroot", NULL);
    r = run("linux noroot", &st);
    apt_check("a program that refuses root runs", has(r, "running as user") && st == 0, r);
    r = run("user rename gamer && linux id -un && ls /home", &st);
    apt_check("user rename gives the user another name", st == 0 && has(r, "gamer\ngamer"), r);
    r = run("user rename user && linux id -un && ls -l /home", &st);
    apt_check("and back", st == 0 && has(r, "user\n") && has(r, " user ") && !has(r, "gamer"), r);
    r = run("linux --root stat -c '%n %u:%g %a' /usr/bin /usr/bin/bash /usr/bin/su", &st);
    apt_check("a disk made by another user gets root's system files back, set-user-id kept",
              has(r, "/usr/bin 0:0 755") && has(r, "/usr/bin/bash 0:0 755") && has(r, "/usr/bin/su 0:0 4755"), r);
    r = run("cat /etc/apt/apt.conf.d/98ditto-cache; linux --root dpkg --print-foreign-architectures", &st);
    apt_check("apt's cache has room for the archive, and i386 packages are known",
              has(r, "APT::Cache-Start \"209715200\"") && has(r, "i386"), r);
    r = run("dwin --apps", &st);
    apt_check("the start menu shows it, run in a terminal", has(r, "안녕 프로그램\t터미널: ditto-hello"), r);
    r = run("cat /var/lib/ditto-hello-postinst", &st);
    apt_check("its install script ran", has(r, "installed"), r);
    r = run("pkg list | grep -c ditto-hello", &st);
    l = last_line(r);
    apt_check("pkg list shows it", !strcmp(l, "1"), r);
    r = run("pkg search ditto", &st);
    apt_check("pkg search finds it", has(r, "ditto-hello"), r);
    r = run("pkg remove ditto-hello", &st);
    apt_check("pkg remove ditto-hello", st == 0 && has(r, "Removing ditto-hello"), r);
    r = run("linux ditto-hello", &st);
    apt_check("and it is gone", !has(r, "hello from a package"), r);
    r = run("dwin --apps", &st);
    apt_check("from the start menu too", !has(r, "안녕 프로그램") && has(r, "터미널\t"), r);

    /* apt's lists.  An update that could not reach the archive leaves
       only apt's own auxfiles/ and partial/ behind; that is no lists. */
    run("rm -rf /var/lib/apt/lists; mkdir -p /var/lib/apt/lists/auxfiles /var/lib/apt/lists/partial", NULL);
    r = run("pkg install ditto-hello; echo st=$?; ls /var/lib/apt/lists | grep -c '_Packages$'", &st);
    apt_check("lists holding only apt's own folders are no lists: pkg fetches them, then installs",
              has(r, "Setting up ditto-hello") && has(r, "st=0") && strcmp(last_line(r), "0") &&
                  !has(r, "기본 저장소에 없는 것"), r);
    /* a package the archive gained after the lists were fetched */
    char *later = make_later(tmp, repo), *both = xasprintf("%s%s", packages1, later);
    write_index(repo, both);
    r = run("pkg install ditto-later; echo st=$?; linux ditto-later", &st);
    {
        int n = 0;
        for (const char *p = r; (p = strstr(p, "꾸러미 목록을 새로 받습니다")); p++) n++;
        apt_check("a package the lists lack: the lists fetched once more, then it installs",
                  n == 1 && has(r, "Setting up ditto-later") && has(r, "st=0") && has(r, "later package here") &&
                      !has(r, "기본 저장소에 없는 것"), r);
    }
    r = run("echo n | pkg install ditto-nothing; echo st=$?", &st);
    {
        int n = 0;
        for (const char *p = r; (p = strstr(p, "꾸러미 목록을 새로 받습니다")); p++) n++;
        apt_check("a package the archive does not have: one more fetch, then said missing (the Arch side offered)",
                  n == 1 && has(r, "기본 저장소에 없는 것: ditto-nothing") && has(r, "st=1"), r);
    }
    /* no lists, and the archive cannot be reached */
    run("mv /etc/apt/sources.list.d/test.list /root/test.list.off; "
        "echo 'deb [trusted=yes] http://10.0.2.2:1 ./' > /etc/apt/sources.list.d/dead.list; "
        "rm -rf /var/lib/apt/lists; mkdir -p /var/lib/apt/lists/auxfiles /var/lib/apt/lists/partial", NULL);
    r = run("pkg install ditto-hello < /dev/null; echo st=$?", &st);
    apt_check("no lists and no archive: pkg says the lists could not be fetched, and why",
              has(r, "꾸러미 목록을 받지 못했습니다: 저장소 서버에 연결하지 못했습니다") && has(r, "(apt: Could not connect") &&
                  has(r, "st=1") && !has(r, "기본 저장소에 없는 것") && !has(r, "깔까요") && !has(r, "10.0.2.2"), r);
    r = run("pkg update; echo st=$?", &st);
    apt_check("pkg update says so too", has(r, "꾸러미 목록을 받지 못했습니다") && has(r, "st=1"), r);
    run("rm -f /etc/apt/sources.list.d/dead.list; mv /root/test.list.off /etc/apt/sources.list.d/test.list", NULL);
    r = run("pkg update && pkg remove ditto-hello ditto-later; echo st=$?", &st);
    apt_check("and with the archive back, all is well again", has(r, "Removing ditto-later") && has(r, "st=0"), r);

    struct buf leak = {0};
    buf_reserve(&leak, 0);
    for (size_t i = 3; i < nsaid; i++) {
        const char *x = said[i];
        if (!has(x, "Reading package lists") && !has(x, "Setting up") && !has(x, "Removing")) continue;
        char *cc = xstrdup(x);
        for (char *line = cc, *next; line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            if (has(line, "http://") || has(line, "10.0.2.2")) {
                if (leak.len) buf_addc(&leak, '\n');
                buf_adds(&leak, line);
            }
        }
        free(cc);
    }
    apt_check("pkg's output names no archive address", !leak.len, (char *)leak.data);
    /* powered off: the root written out and marked clean */
    if (!ditto_poweroff(&vm, 60)) apt_check("powers off", false, "");

    size_t dl;
    uint8_t *d = read_file(disk, &dl);
    if (dl < 512) die("%s: too short", disk);
    uint32_t lba = get32(d + 446 + 16 + 8), n = get32(d + 446 + 16 + 12);
    free(d);
    char *ifo = xasprintf("if=%s", disk), *ofo = xasprintf("of=%s", img), *sk = xasprintf("skip=%u", lba),
         *co = xasprintf("count=%u", n);
    char *dd[] = {"dd", ifo, ofo, "bs=512", sk, co, "conv=sparse", "status=none", NULL};
    if (run_prog(dd, NULL, false)) die("dd failed");
    struct buf fsck = {0};
    char *e2[] = {"e2fsck", "-fn", img, NULL};
    st = run_prog(e2, &fsck, ERR_NULL);
    apt_check("e2fsck -fn: clean", st == 0, (char *)fsck.data);
    remove_tree(tmp);
    printf("apttest: %d개 중 %d개 통과, %d개 실패\n", nresults, npassed, nresults - npassed);
    return npassed == nresults ? 0 : 1;
}

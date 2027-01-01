/*
 * updatetest: `ditto update` on a disk made before the boot menu, then on
 * the menu it made, through both boot loaders and through power cuts.
 *
 *   updatetest KERNEL INITRD MBR LOADER EFI|- V1DIR
 *
 * V1DIR holds the boot loaders and mkdisk as they were before this layout
 * (built from git by make check-update: mbr.bin, loader.bin, BOOTX64.EFI,
 * mkdisk).  Three kernels that tell themselves apart by their version
 * string (uname -r): KERNEL as it is (6.6.0-ditto, "-dev" below), and
 * copies saying 6.6.0-dold0 ("-old") and 6.6.0-dv3x0 ("-v3x").
 *
 *   1. an old disk (one loader, one kernel: -old, an ext4 root on
 *      partition 2, no room at its end) boots through the BIOS
 *   2. tools/dist/run.sh update grows it, boots the new kernel with the
 *      update file as a second disk, and ditto update moves the disk to
 *      the menu: -dev first, -old second, in a new partition 4
 *   3. the BIOS loader boots -dev, and -old when 2 is pressed; ditto
 *      update --list says which one runs; UEFI boots -dev and -old too
 *   4. an update to -v3x cut off after writing the kernel, and again
 *      after writing the loader's other copy: the disk boots -dev each
 *      time; then the update done whole boots -v3x, with -dev second
 *   5. while it runs, with a network card: no server (a clear message,
 *      Settings shows it), bundles refused with the menu unchanged (signed
 *      by another key, a damaged UPDATE.IMG, older than the running
 *      Ditto), --find, then a signed bundle from a server on 127.0.0.1
 *      (10.0.2.2 to the guest) downloaded, checked and installed with a
 *      program still running; the next boot starts it, 2 the one before;
 *      then a bundle on a FAT stick, with no server
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static struct vm vm;
static const char *ovmf_code, *ovmf_vars;
static char *tmp;
static const char *const APPEND = "console=ttyS0 ditto.shell=/usr/lib/ditto/bin/dsh ditto.root=/dev/vda2";

/* A copy of the kernel whose uname -r says 6.6.0-VER (VER as long as "ditto"). */
static char *kernel_variant(const char *kernel, const char *ver)
{
    size_t n;
    uint8_t *k = read_file(kernel, &n);
    int hits = 0;
    for (size_t i = 0; i + 11 <= n; i++)
        if (!memcmp(k + i, "6.6.0-ditto", 11)) {
            memcpy(k + i + 6, ver, 5);
            hits++;
        }
    if (!hits) die("no version string in %s", kernel);
    char *out = xasprintf("%s/ditto-%s.bin", tmp, ver);
    write_file(out, k, n);
    free(k);
    return out;
}

static bool net_on;                     /* boot_disk with a network card */
static const char *extra_drive;         /* and a second disk */

static void spawn(struct argv *a)
{
    if (net_on) {
        argv_add(a, "-netdev");
        argv_add(a, "user,id=n0");
        argv_add(a, "-device");
        argv_add(a, "virtio-net-pci,netdev=n0");
    }
    if (extra_drive) {
        argv_add(a, "-drive");
        argv_addf(a, "file=%s,format=raw,if=virtio,readonly=on", extra_drive);
    }
    const char *tail[] = {"-display", "none", "-serial", "stdio", "-monitor", "none", "-m", "1024M", "-no-reboot"};
    for (int i = 0; i < 9; i++) argv_add(a, tail[i]);
    vm_spawn(&vm, argv_get(a));
    if (getenv("UPDATETEST_DUMP")) vm.log = stdout;
}

/* Boot the disk the way a PC does; key (when not 0) is pressed in the
   loader's menu.  uefi: through OVMF and BOOTX64.EFI. */
static bool boot_disk(const char *disk, char key, bool uefi)
{
    struct argv a = {0};
    argv_add(&a, env_or("QEMU", "qemu-system-x86_64"));
    if (uefi) {
        char *vars = xasprintf("%s/vars.fd", tmp);
        copy_file(ovmf_vars, vars);
        argv_add(&a, "-machine");
        argv_add(&a, "q35");
        argv_add(&a, "-drive");
        argv_addf(&a, "if=pflash,format=raw,readonly=on,file=%s", ovmf_code);
        argv_add(&a, "-drive");
        argv_addf(&a, "if=pflash,format=raw,file=%s", vars);
    }
    argv_add(&a, "-drive");
    argv_addf(&a, "file=%s,format=raw,if=virtio", disk);
    spawn(&a);
    if (key) {
        const char *menu = uefi ? "to choose, E to edit the command line" : "2-4: boot that one";
        if (!vm_wait_str(&vm, menu, 120)) return false;
        char k[2] = {key, 0};
        vm_puts(&vm, k);
    }
    char *out = ditto_wait(&vm, "# ", 180);
    if (!out) return false;
    free(out);
    return true;
}

/* Boot KERNEL directly (as KERNEL=1 does) with the disk and the update file. */
static bool boot_kernel(const char *kernel, const char *initrd, const char *disk, const char *upd)
{
    const char *disks[] = {disk, NULL};
    char *d = xasprintf("file=%s,format=raw,if=virtio,readonly=on", upd);
    const char *drives[] = {d, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks, .drives = drives,
                           .append = APPEND, .mem = "1024M"};
    if (!ditto_boot(&vm, &o)) return false;
    if (getenv("UPDATETEST_DUMP")) vm.log = stdout;
    return true;
}

static char *run(const char *cmd, int *st)
{
    int s;
    char *o = ditto_run(&vm, cmd, 300, &s);
    if (st) *st = s;
    return o;
}

static void off(void)
{
    if (!ditto_poweroff(&vm, 90)) vm_close(&vm);
}

/* The power cut: QEMU killed with no warning. */
static void cut_power(void)
{
    kill(vm.pid, SIGKILL);
    vm_wait_exit(&vm, 30);
}

/* Which kernel runs, from its version: "old", "dev" or "v3x". */
static char *running(void)
{
    char *r = run("uname -r", NULL);
    char *nl = strchr(r, '\n');
    if (nl) *nl = 0;
    return r;
}

static void run_tool(const char **args)
{
    struct argv a = {0};
    for (int i = 0; args[i]; i++) argv_add(&a, args[i]);
    struct buf o = {0};
    if (run_prog(argv_get(&a), &o, ERR_MERGE)) die("%s failed: %s", args[0], o.data ? (char *)o.data : "");
    buf_free(&o);
}

/* An update file for kernel, labelled label. */
static char *make_update(const char *mkupdate, const char *kernel, const char *initrd, const char *mbr,
                         const char *loader, const char *efi, const char *label)
{
    char *out = xasprintf("%s/%s.img", tmp, label + 6);
    const char *a[] = { mkupdate, "--kernel", kernel, "--initrd", initrd, "--mbr", mbr, "--loader", loader,
                        "--label", label, "-o", out, efi ? "--efi" : NULL, efi, NULL };
    run_tool(a);
    return out;
}

/* A signed bundle (tools/mkbundle.c) of upd, in tmp/bundle-NAME. */
static char *make_bundle(const char *mkbundle, const char *key, const char *upd, const char *name, const char *when,
                         const char *fat)
{
    char *out = xasprintf("%s/bundle-%s", tmp, name);
    const char *a[] = { mkbundle, "--key", key, "--update", upd, "--commit", "test", "--time", when, "-o", out,
                        fat ? "--fat" : NULL, fat, NULL };
    run_tool(a);
    return out;
}

/* What the test server gives: the bundle in dir. */
static void serve(const char *srv, const char *dir)
{
    static const char *const f[] = { "MANIFEST", "MANIFEST.SIG", "UPDATE.IMG" };
    for (int i = 0; i < 3; i++) {
        char *a = xasprintf("%s/%s", dir, f[i]), *b = xasprintf("%s/%s", srv, f[i]);
        copy_file(a, b);
        free(a), free(b);
    }
}

int main(int argc, char **argv)
{
    tool_name = "updatetest";
    check_prefix = "update";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 7) die("usage: updatetest KERNEL INITRD MBR LOADER EFI|- V1DIR");
    /* absolute: run.sh works from its own folder */
    char *kernel = realpath(argv[1], NULL), *initrd = realpath(argv[2], NULL);
    if (!kernel || !initrd) die_errno("%s", argv[1]);
    const char *mbr = argv[3], *loader = argv[4], *efi = argv[5], *v1 = argv[6];
    if (!strcmp(efi, "-")) efi = NULL;
    ovmf_code = getenv("OVMF_CODE"), ovmf_vars = getenv("OVMF_VARS");
    bool uefi = efi && ovmf_code && *ovmf_code && ovmf_vars && *ovmf_vars;
    if (!have_prog("mkfs.ext4") || !have_prog("qemu-img")) {
        printf("updatetest: skipped (needs mkfs.ext4 and qemu-img)\n");
        return 0;
    }
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    tmp = make_temp_dir("updatetest-");
    char *k_old = kernel_variant(kernel, "dold0"), *k_v3 = kernel_variant(kernel, "dv3x0");
    char *mkupdate = xasprintf("%s/mkupdate", tools);
    char *mkbundle = xasprintf("%s/mkbundle", tools);
    char *upd = xasprintf("%s/ditto-update.img", tmp), *upd3 = xasprintf("%s/ditto-update-v3.img", tmp);
    for (int i = 0; i < 2; i++) {
        struct argv a = {0};
        argv_add(&a, mkupdate);
        const char *f[] = {"--kernel", i ? k_v3 : kernel, "--initrd", initrd, "--mbr", mbr, "--loader", loader,
                           "--label", i ? "Ditto v3" : "Ditto new", "-o", i ? upd3 : upd};
        for (int j = 0; j < 12; j++) argv_add(&a, f[j]);
        if (efi) {
            argv_add(&a, "--efi");
            argv_add(&a, efi);
        }
        struct buf o = {0};
        if (run_prog(argv_get(&a), &o, ERR_MERGE)) die("mkupdate failed: %s", o.data);
        buf_free(&o);
    }

    /* the old disk: the old mkdisk, loader and UEFI loader, an ext4 root */
    char *root = xasprintf("%s/root.img", tmp), *disk = xasprintf("%s/ditto.img", tmp);
    {
        char *mk[] = {"mkfs.ext4", "-q", "-F", "-L", "ditto", root, "256M", NULL};
        struct buf o = {0};
        if (run_prog(mk, &o, ERR_MERGE)) die("mkfs.ext4 failed: %s", o.data);
        buf_free(&o);
        char *v1mkdisk = xasprintf("%s/mkdisk", v1), *v1mbr = xasprintf("%s/mbr.bin", v1);
        char *v1loader = xasprintf("%s/loader.bin", v1), *v1efi = xasprintf("%s/BOOTX64.EFI", v1);
        struct argv a = {0};
        const char *f[] = {v1mkdisk, "--mbr", v1mbr, "--loader", v1loader, "--kernel", k_old, "--initrd", initrd,
                           "--cmdline", APPEND, "--timeout", "2", "--data", root, "-o", disk};
        for (int j = 0; j < 17; j++) argv_add(&a, f[j]);
        if (efi && access(v1efi, R_OK) == 0) {
            argv_add(&a, "--efi");
            argv_add(&a, v1efi);
        }
        if (run_prog(argv_get(&a), &o, ERR_MERGE)) die("the old mkdisk failed: %s", o.data);
        buf_free(&o);
        unlink(root);
    }
    int st;
    char *r;

    /* ---- 1. the old disk as it was ---- */
    vm_check("an old disk (one loader, one kernel) boots through the BIOS", boot_disk(disk, 0, false), "");
    r = running();
    vm_check("it runs its kernel (-old)", !strcmp(r, "6.6.0-dold0"), r);
    r = run("ditto update --list", &st);
    vm_check("ditto update --list reads the old layout", st == 0 && has(r, "Ditto (before the update)") && has(r, "옛 형식"), r);
    r = run("ditto update --check /dev/vdb; echo rc=$?", &st);
    vm_check("with no update file there is nothing to check", has(r, "rc=1") || has(r, "rc=2"), r);
    off();

    /* ---- 2. run.sh update: room, the new kernel, the update ---- */
    {
        struct buf o = {0};
        char *cmd = xasprintf("cd %s && HEADLESS=1 NET=0 TABLET=0 CPUS=1 MEM=1024M DISK='%s' UPDATE_IMG='%s' "
                              "KERNEL_BIN='%s' KERNEL_INITRD='%s' APPEND='console=ttyS0 ditto.root=/dev/vda2' "
                              "timeout 900 sh tools/dist/run.sh update < /dev/null",
                              src_dir(), disk, upd, kernel, initrd);
        int rc = run_sh(cmd, &o);
        if (getenv("UPDATETEST_DUMP")) fwrite(o.data, 1, o.len, stdout);
        char *od = o.data ? (char *)o.data : "";
        char *tail = o.len > 3000 ? od + o.len - 3000 : od;
        vm_check("run.sh update grows the disk that has no room", has(od, "256 MiB 늘립니다"), tail);
        vm_check("the new kernel puts itself on the disk, in a new boot partition 4",
                 rc == 0 && has(od, "ditto-update: done") && has(od, "새 부트 파티션 4") &&
                     has(od, "부트로더의 다른 벌") && has(od, "끝났습니다"),
                 tail);
        buf_free(&o);
    }

    /* ---- 3. the menu ---- */
    vm_check("the disk boots through the BIOS loader's menu", boot_disk(disk, 0, false), "");
    r = running();
    vm_check("the default is the new kernel (-dev)", !strcmp(r, "6.6.0-ditto"), r);
    r = run("cat /proc/cmdline; ditto update --list", &st);
    vm_check("the menu: the new kernel first and running, the old one second",
             st == 0 && has(r, "ditto.boot=2") && re_find("1\\. Ditto new +\\[기본\\] +\\[지금 켠 것\\]", r, NULL, 0) &&
                 has(r, "2. Ditto (before the update)") && has(r, "새 형식"),
             r);
    r = run("ls /usr/lib/ditto/bin/ditto && ditto update /dev/vdb; echo rc=$?", &st);
    vm_check("ditto update with no update disk says so", has(r, "rc=1"), r);
    off();
    vm_check("pressing 2 in the BIOS menu boots the old kernel", boot_disk(disk, '2', false), "");
    r = running();
    vm_check("... which is -old, as before the update", !strcmp(r, "6.6.0-dold0"), r);
    r = run("cat /proc/cmdline", NULL);
    vm_check("... and knows it is entry 2's (ditto.boot=1)", has(r, "ditto.boot=1"), r);
    off();
    if (uefi) {
        vm_check("UEFI: the new BOOTX64.EFI reads the same menu", boot_disk(disk, 0, true), "");
        r = running();
        vm_check("UEFI: the default is -dev", !strcmp(r, "6.6.0-ditto"), r);
        off();
        vm_check("UEFI: 2 in its menu", boot_disk(disk, '2', true), "");
        r = running();
        vm_check("UEFI: boots -old", !strcmp(r, "6.6.0-dold0"), r);
        off();
    } else {
        printf("updatetest: UEFI skipped (needs clang, lld-link and OVMF)\n");
    }

    /* ---- 4. power cuts ---- */
    static const char *const steps[] = {"data", "loader"};
    for (int i = 0; i < 2; i++) {
        char *what = xasprintf("power cut after the %s step", steps[i]);
        vm_check(what, boot_kernel(kernel, initrd, disk, upd3), "");
        char *cmd = xasprintf("DITTO_UPDATE_STOP=%s ditto update --later\n", steps[i]);
        vm_puts(&vm, cmd);
        char *stop = xasprintf("ditto-update: stopped after %s", steps[i]);
        char *pat = xasprintf("%s|ditto update: [^\r\n]*", stop);
        struct vm_match m;
        bool stopped = vm_wait_re(&vm, pat, 300, &m) && has(vm_group(&vm, &m, 0), "stopped after");
        vm_check(stop, stopped, (char *)vm.seen.data + (vm.seen.len > 2000 ? vm.seen.len - 2000 : 0));
        cut_power();
        char *after = xasprintf("after a %s: the disk still boots -dev", what);
        bool booted = boot_disk(disk, 0, false);
        r = booted ? running() : xstrdup("");
        vm_check(after, booted && !strcmp(r, "6.6.0-ditto"), r);
        if (booted) {
            r = run("ditto update --list", &st);
            vm_check("... with the same menu", st == 0 && has(r, "1. Ditto new") && !has(r, "v3"), r);
            off();
        }
    }
    vm_check("the update again, whole", boot_kernel(kernel, initrd, disk, upd3), "");
    r = run("ditto update --check /dev/vdb && ditto update --later", &st);
    vm_check("ditto update finds the update disk, checks it and installs it",
             st == 0 && has(r, "Ditto v3") && has(r, "SHA-256") && has(r, "끝났습니다"), r);
    r = run("ditto update --later", &st);
    vm_check("a second time there is nothing to do", st == 0 && has(r, "바꿀 것이 없습니다"), r);
    off();
    vm_check("the disk boots -v3x", boot_disk(disk, 0, false) && !strcmp(running(), "6.6.0-dv3x0"), "");
    r = run("ditto update --list", &st);
    vm_check("the menu: v3 first, the kernel that was the default second",
             has(r, "1. Ditto v3") && has(r, "2. Ditto new") && !has(r, "before the update"), r);
    off();
    vm_check("2 boots -dev", boot_disk(disk, '2', false) && !strcmp(running(), "6.6.0-ditto"), "");
    off();

    /* ---- 5. while Ditto runs: a signed bundle from a server, a stick ---- */
    const char *key = getenv("UPDATE_KEY");
    if (!key || access(key, R_OK)) {
        printf("updatetest: the signed bundles skipped (no UPDATE_KEY: make check-update sets it)\n");
    } else {
        char *k_v4 = kernel_variant(kernel, "dv4x0"), *k_v5 = kernel_variant(kernel, "dv5x0");
        char *upd4 = make_update(mkupdate, k_v4, initrd, mbr, loader, efi, "Ditto v4");
        char *upd5 = make_update(mkupdate, k_v5, initrd, mbr, loader, efi, "Ditto v5");
        char *other = xasprintf("%s/other.key", tmp), *other_pub = xasprintf("%s/other.pub", tmp);
        run_tool((const char *[]){ mkbundle, "--genkey", other, other_pub, NULL });
        long long now = (long long)time(NULL);
        char *when = xasprintf("%lld", now), *fat = xasprintf("%s/stick.img", tmp);
        char *b_good = make_bundle(mkbundle, key, upd4, "good", when, NULL);
        char *b_bad = make_bundle(mkbundle, other, upd4, "badsig", when, NULL);
        char *b_old = make_bundle(mkbundle, key, upd4, "old", "1", NULL);
        free(make_bundle(mkbundle, key, upd5, "usb", when, fat));
        /* a copy of the good one, one byte of UPDATE.IMG changed */
        char *b_bad_img = xasprintf("%s/bundle-corrupt", tmp);
        tree_copy(b_good, b_bad_img);
        {
            char *p = xasprintf("%s/UPDATE.IMG", b_bad_img);
            size_t n;
            uint8_t *d = read_file(p, &n);
            d[n / 2] ^= 0x40;
            write_file(p, d, n);
            free(d);
        }
        char *srv = xasprintf("%s/srv", tmp);
        dirs_make(srv);
        int port = http_serve_dir_port(srv, false, 0);

        net_on = true;
        vm_check("the disk boots -v3x with a network card", boot_disk(disk, 0, false) && !strcmp(running(), "6.6.0-dv3x0"), "");
        r = run("ditto update --later; echo rc=$?", &st);
        vm_check("no server at the default address: a clear message, nothing changed",
                 has(r, "rc=1") && has(r, "새 판을 찾지 못했습니다") && has(r, "10.0.2.2:8790") && has(r, "닿지 않습니다"), r);
        r = run("settings get update.state; settings get update.error", &st);
        vm_check("... and Settings shows it failed, with the reason", has(r, "실패했습니다") && has(r, "닿지 않습니다"), r);
        char *conf = xasprintf("mkdir -p /etc/ditto && echo 'url = http://10.0.2.2:%d/' > /etc/ditto/update.conf", port);
        run(conf, NULL);
        struct { const char *dir, *what, *want; } bad[] = {
            { b_bad, "a bundle signed by another key is refused", "서명이 맞지 않습니다" },
            { b_bad_img, "a damaged UPDATE.IMG (its SHA-256) is refused", "SHA-256이 MANIFEST와 다릅니다" },
            { b_old, "a bundle older than the running Ditto is refused", "오래된 판" },
        };
        for (int i = 0; i < 3; i++) {
            serve(srv, bad[i].dir);
            r = run("ditto update --later; echo rc=$?; ditto update --list", &st);
            vm_check(bad[i].what, has(r, "rc=1") && has(r, bad[i].want), r);
            vm_check("... and the boot menu is as it was", has(r, "1. Ditto v3") && !re_find("[0-9]\\. Ditto v4", r, NULL, 0), r);
        }
        r = run("settings get update.error", &st);
        vm_check("Settings shows the last error", has(r, "오래된 판"), r);
        serve(srv, b_good);
        r = run("ditto update --find; echo rc=$?; settings get update.state; settings get update.source", &st);
        vm_check("ditto update --find finds the new one at the server, without installing it",
                 has(r, "rc=0") && has(r, "새 판이 있습니다") && has(r, "Ditto v4") && has(r, "10.0.2.2"), r);
        r = run("sleep 900 & p=$!; ditto update --later; echo rc=$?; kill -0 $p && echo still-running; kill $p; "
                "settings get update.state; ditto update --list", &st);
        vm_check("the bundle is downloaded, checked and installed while Ditto runs",
                 has(r, "rc=0") && has(r, "받는 중") && has(r, "서명과 SHA-256 모두 맞음") && has(r, "끝났습니다"), r);
        vm_check("... a program running before it is still running after it", has(r, "still-running"), r);
        vm_check("... Settings says it is in place for the next boot", has(r, "Ditto v4를 넣었습니다"), r);
        vm_check("... the menu: v4 first, the running v3 second", has(r, "1. Ditto v4") && has(r, "2. Ditto v3"), r);
        r = run("ditto update --later; echo rc=$?", &st);
        vm_check("asking again: already on the disk, no download", has(r, "rc=0") && has(r, "이미 디스크에 넣었습니다") && !has(r, "받는 중"), r);
        off();
        vm_check("the next boot starts v4", boot_disk(disk, 0, false) && !strcmp(running(), "6.6.0-dv4x0"), "");
        r = run("ditto update --later; echo rc=$?", &st);
        vm_check("v4 asks the server: already up to date", has(r, "rc=0") && has(r, "이미 최신입니다"), r);
        off();
        vm_check("2 in the menu still boots v3", boot_disk(disk, '2', false) && !strcmp(running(), "6.6.0-dv3x0"), "");
        off();

        /* a USB stick: the bundle on a FAT file system, no server */
        net_on = false;
        extra_drive = fat;
        vm_check("v4 boots with a stick attached", boot_disk(disk, 0, false) && !strcmp(running(), "6.6.0-dv4x0"), "");
        r = run("ditto update --later; echo rc=$?; ditto update --list; grep -c update/usb /proc/mounts", &st);
        vm_check("ditto update finds the bundle on the stick (mounted read-only for the time) and installs it",
                 has(r, "rc=0") && has(r, "/dev/vdb") && has(r, "끝났습니다") && has(r, "1. Ditto v5") && has(r, "2. Ditto v4"), r);
        vm_check("... and lets go of the stick afterwards", re_find("(^|\n)0\r?($|\n)", r, NULL, 0), r);
        off();
        extra_drive = NULL;
        vm_check("the next boot starts v5", boot_disk(disk, 0, false) && !strcmp(running(), "6.6.0-dv5x0"), "");
        off();
    }

    remove_tree(tmp);
    printf("updatetest: %d개 중 %d개 통과, %d개 실패\n", checks_passed + checks_failed, checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}

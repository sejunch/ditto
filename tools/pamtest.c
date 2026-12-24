/*
 * pamtest: Ubuntu's own sudo, su, login, passwd, chpasswd, chsh and
 * useradd on Ditto, through PAM (Linux-PAM with pam_unix, as the build
 * host ships them).
 *
 *   pamtest KERNEL INITRD MBR LOADER
 *
 * A Ditto disk whose root holds the Linux programs' files (tools/mkrootfs.c)
 * with Ubuntu's sudo, passwd and login packages added.  One boot:
 *
 *   - the image's /etc gives the disk the PAM stacks that Ubuntu's
 *     pam-auth-update would write (/etc/pam.d/common-*), and Ubuntu's sudo
 *     comes first in PATH once it is installed
 *   - sudo: the desktop user without a password (/etc/sudoers.d/ditto-user),
 *     with Ditto's commands on its secure_path; a member of wheel with
 *     their own password, and a wrong password refused
 *   - a password set by the Settings app (SHA-512, $6$) lets the user in
 *     through su and login; one set by Ubuntu's passwd and chpasswd is
 *     $6$ too, and Settings checks it
 *   - login on the console: the session, its loginuid and its tty
 *   - useradd, chsh as root, unix_chkpwd (set-group-id shadow)
 *
 * PAMTEST_DUMP=1 prints the console.  Needs a Debian or Ubuntu host with
 * those packages installed (mkrootfs copies them); skipped elsewhere.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static struct vm vm;

static char *run(const char *cmd, int *st)
{
    int s;
    char *o = ditto_run(&vm, cmd, 300, &s);
    if (st) *st = s;
    return o;
}

/* Run cmd, answering each prompt in turn (typed after it shows), and
   return its cleaned output and exit status, as ditto_run does. */
static char *converse(const char *cmd, const char *const *prompts, const char *const *answers, int *st)
{
    char *line = xasprintf("%s; echo __S$?__E''ND__\n", cmd);
    vm_puts(&vm, line);
    free(line);
    for (int i = 0; prompts[i]; i++) {
        if (!vm_wait_str(&vm, prompts[i], 60)) {
            char *why = xasprintf("no prompt \"%s\" from: %s", prompts[i], cmd);
            vm_check(why, false, (char *)vm.seen.data + (vm.seen.len > 2000 ? vm.seen.len - 2000 : 0));
            break;
        }
        sleep_s(0.3);
        vm_type(&vm, answers[i]);
    }
    char *out = ditto_wait(&vm, "__END__", 120);
    if (!out) {
        vm_close(&vm);
        die("no answer to: %s", cmd);
    }
    /* the same cleaning as ditto_run, done by asking it on an empty command */
    int s = -1;
    char *p = strstr(out, "__S");
    char *last = NULL;
    while (p) {
        last = p;
        p = strstr(p + 1, "__S");
    }
    if (last) {
        s = atoi(last + 3);
        *last = 0;
    }
    if (st) *st = s;
    return out;
}

int main(int argc, char **argv)
{
    tool_name = "pamtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 5) die("usage: pamtest KERNEL INITRD MBR LOADER");
    const char *kernel = argv[1], *initrd = argv[2], *mbr = argv[3], *loader = argv[4];
    if (!have_prog("dpkg-query") || !have_prog("mkfs.ext4") || access("/usr/bin/sudo", X_OK) ||
        access("/usr/bin/passwd", X_OK) || access("/usr/bin/login", X_OK)) {
        printf("pamtest: skipped (needs a Debian or Ubuntu host with sudo, passwd, login and e2fsprogs)\n");
        return 0;
    }
    check_prefix = "pam";
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("pamtest-");
    char *img = xasprintf("%s/linux.img", tmp), *disk = xasprintf("%s/ditto.img", tmp);
    char *mkrootfs = xasprintf("%s/mkrootfs", tools), *mkdisk = xasprintf("%s/mkdisk", tools);
    {
        char *mk[] = {mkrootfs, img, "1024", "--with=sudo,passwd,login", NULL};
        struct buf o = {0};
        if (run_prog(mk, &o, false)) die("mkrootfs failed");
        buf_free(&o);
    }
    char *md[] = {mkdisk, "--mbr", (char *)mbr, "--loader", (char *)loader, "--kernel", (char *)kernel,
                  "--initrd", (char *)initrd, "--data", img, "-o", disk, NULL};
    struct buf o3 = {0};
    if (run_prog(md, &o3, true)) die("mkdisk failed: %s", o3.data);
    unlink(img);

    const char *disks[] = {disk, NULL};
    struct ditto_opts opt = {.kernel = kernel, .initrd = initrd, .disks = disks, .mem = "1024M"};
    if (!ditto_boot(&vm, &opt)) die("Ditto did not boot to a shell");
    if (getenv("PAMTEST_DUMP")) vm.log = stdout;
    int st;
    char *r;

    /* ---- the stacks, and which programs come first ---- */
    r = run("ls /etc/pam.d/common-auth /etc/pam.d/common-account /etc/pam.d/common-password "
            "/etc/pam.d/common-session /etc/pam.d/common-session-noninteractive; "
            "grep -h pam_unix /etc/pam.d/common-auth /etc/pam.d/common-password", &st);
    vm_check("/etc/pam.d has the common stacks, pam_unix hashing with SHA-512",
             st == 0 && has(r, "pam_unix.so nullok") && has(r, "sha512"), r);
    r = run("command -v sudo su passwd login chpasswd useradd", &st);
    vm_check("Ubuntu's sudo, su, passwd and login come first in PATH",
             has(r, "/usr/bin/sudo\n/usr/bin/su\n/usr/bin/passwd\n/usr/bin/login"), r);

    /* ---- why it failed before: no package ships common-* (libpam-runtime's
       postinst has pam-auth-update write them, and mkrootfs runs no
       maintainer scripts), and an @include of a missing file makes
       Linux-PAM give up with PAM_ABORT ---- */
    r = run("mv /etc/pam.d/common-account /tmp/ca; linux sudo -n true; echo rc=$?; "
            "mv /tmp/ca /etc/pam.d/common-account", &st);
    vm_check("without /etc/pam.d/common-account, sudo stops with PAM's Critical error",
             has(r, "Critical error") && !has(r, "rc=0"), r);

    /* ---- sudo ---- */
    r = run("linux sudo -n id -u; linux sudo -n sh -c 'echo $PATH'; linux sudo -n sh -c 'command -v mount'", &st);
    vm_check("sudo: the desktop user is root without a password, Ditto's commands on its PATH",
             st == 0 && has(r, "0\n") && has(r, "/usr/lib/ditto/first") && has(r, "/usr/lib/ditto/first/mount"), r);
    r = run("linux sudo -n -u nobody id -un; linux sudo -n -i sh -c 'echo $HOME'", &st);
    vm_check("sudo -u and sudo -i", has(r, "nobody\n") && has(r, "/root"), r);

    /* ---- accounts: useradd, Settings' password, chpasswd ---- */
    r = run("useradd -m -s /bin/bash -G wheel ana && id ana && ls -d /home/ana && grep ^ana: /etc/shadow | cut -c1-6", &st);
    vm_check("useradd makes an account with a home", st == 0 && has(r, "(wheel)") && has(r, "/home/ana") && has(r, "ana:!"), r);
    r = run("echo 'pw-of-ana' | settings user passwd ana --stdin && grep ^ana: /etc/shadow | cut -d: -f2 | cut -c1-3", &st);
    vm_check("the Settings app sets a SHA-512 password", st == 0 && has(r, "$6$"), r);

    /* su as ana to the user with the user's password: first the user gets one from chpasswd */
    r = run("echo 'user:pw-of-user' | chpasswd && grep ^user: /etc/shadow | cut -d: -f2 | cut -c1-3", &st);
    vm_check("chpasswd writes SHA-512 too", st == 0 && has(r, "$6$"), r);
    {
        const char *p[] = {"Password:", NULL}, *a[] = {"pw-of-user", NULL};
        r = converse("su ana -c \"su user -c 'id -un; echo in-su'\"", p, a, &st);
        vm_check("su: ana becomes the user with the user's password", st == 0 && has(r, "user\r\nin-su"), r);
    }
    {
        const char *p[] = {"Password:", NULL}, *a[] = {"wrong", NULL};
        r = converse("su ana -c \"su user -c 'echo in-su'\"", p, a, &st);
        vm_check("su: a wrong password is refused", st != 0 && has(r, "Authentication failure") && !has(r, "in-su\r\n"), r);
    }

    /* ---- passwd: the user changes their own; Settings checks the new one ---- */
    {
        const char *p[] = {"password:", "New password:", "Retype new password:", NULL};
        const char *a[] = {"pw-of-user", "Ditto-2026-new", "Ditto-2026-new", NULL};
        r = converse("linux passwd", p, a, &st);
        vm_check("passwd: the user changes their own password", st == 0 && has(r, "successfully"), r);
    }
    r = run("grep ^user: /etc/shadow | cut -d: -f2 | cut -c1-3; "
            "printf 'Ditto-2026-new\\n' | linux settings --password-stdin user shell user /bin/bash && echo settings-ok; "
            "printf 'pw-of-user\\n' | linux settings --password-stdin user shell user /bin/bash; echo old=$?", &st);
    vm_check("the new password is SHA-512 and the Settings app takes it (and not the old one)",
             has(r, "$6$") && has(r, "settings-ok") && has(r, "old=3"), r);

    /* ---- chsh, unix_chkpwd ---- */
    r = run("/usr/bin/chsh -s /bin/sh ana && grep ^ana: /etc/passwd | cut -d: -f7", &st);
    vm_check("chsh: root changes a login shell", st == 0 && has(r, "/bin/sh"), r);
    r = run("ls -l /usr/sbin/unix_chkpwd | cut -c1-10; ls -l /etc/shadow | cut -c1-10; "
            "/usr/bin/printf 'Ditto-2026-new\\0' | linux /usr/sbin/unix_chkpwd user nullok; echo right=$?; "
            "/usr/bin/printf 'nope\\0' | linux /usr/sbin/unix_chkpwd user nullok; echo wrong=$?", &st);
    vm_check("unix_chkpwd, set-group-id shadow, checks the user's own password",
             has(r, "-rwxr-sr-x") && has(r, "-rw-r-----") && has(r, "right=0") && !has(r, "wrong=0"), r);

    /* ---- login on the console, as ana (the password Settings gave the account): the
       session, its loginuid and tty, and sudo asking on that tty ---- */
    {
        const char *p[] = {"login:", "Password:", NULL}, *a[] = {"ana", "pw-of-ana", NULL};
        vm_puts(&vm, "login; echo __S$?__E''ND__\n");
        bool ok = true;
        for (int i = 0; p[i] && ok; i++) {
            ok = vm_wait_str(&vm, p[i], 60);
            sleep_s(0.3);
            if (ok) vm_type(&vm, a[i]);
        }
        vm_check("login asks for the name and the password", ok,
                 (char *)vm.seen.data + (vm.seen.len > 3000 ? vm.seen.len - 3000 : 0));
        ok = vm_wait_str(&vm, "$ ", 60);
        size_t motd_from = vm.pos > 4000 ? vm.pos - 4000 : 0;
        char *motd = xstrndup((char *)vm.seen.data + motd_from, vm.pos - motd_from);
        vm_check("the login shell starts, and nothing it shows names the distribution",
                 ok && !re_find("[Uu][Bb][Uu][Nn][Tt][Uu]", motd, NULL, 0), motd);
        vm_type(&vm, "echo LOGGED-IN $(id -un) $(cat /proc/self/loginuid) $(id -u) $(tty)");
        vm_check("login: a session as ana, with that loginuid and a tty",
                 vm_wait_re(&vm, "LOGGED-IN ana 1001 1001 /dev/", 60, NULL), "");
        vm_type(&vm, "sudo -k; sudo id -u; echo sudo=$?");
        ok = vm_wait_str(&vm, "password for ana:", 60);
        sleep_s(0.3);
        vm_type(&vm, "pw-of-ana");
        vm_check("sudo asks ana for the account's own password on the tty, then runs as root",
                 ok && vm_wait_re(&vm, "\n0\r*\nsudo=0", 60, NULL), "");
        vm_type(&vm, "sudo -k; /usr/lib/ditto/bin/sudo -n id -u; echo dsudo=$?");
        vm_check("Ditto's own sudo, run by name, leaves the decision to Ubuntu's (which wants a password)",
                 vm_wait_re(&vm, "password is required[^\n]*\r?\n(\r?\n)*dsudo=1", 60, NULL), "");
        vm_type(&vm, "exit");
        char *out = ditto_wait(&vm, "__END__", 120);
        if (!out) die("login did not end");
    }

    ditto_poweroff(&vm, 60);
    remove_tree(tmp);
    printf("pamtest: %d개 중 %d개 통과, %d개 실패\n", checks_passed + checks_failed, checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}

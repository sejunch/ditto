/*
 * sbxtest: the sandboxes of real Linux programs, on Ditto.
 *
 *   sbxtest build/ditto.bin build/ditto-initramfs.cpio BUBBLEWRAP.deb [firefox.tar.xz]
 *
 * tools/mkrootfs.c makes a small Ubuntu with Ubuntu's own bubblewrap
 * package (unmodified; the build host need not have it) and, given the
 * tarball, Mozilla's Firefox.  Ditto boots with that disk as its root (the
 * one tree, no chroot), and the ordinary user runs:
 *
 *   - bwrap as Flatpak and the like use it: --unshare-all (a user, pid,
 *     network, IPC, UTS and cgroup namespace), --ro-bind / /, --dev /dev
 *     (a devpts of its own), --proc /proc, --tmpfs; what the sandbox sees
 *     (its own pid 1 and pids, no way to write the system, no terminals of
 *     outside, a loopback-only network, its own host name) and that what it
 *     does stays inside;
 *   - root's bwrap too (no user namespace needed);
 *   - Firefox, headless, with its sandboxes on (Ditto sets no
 *     MOZ_DISABLE_*_SANDBOX): every process it starts under a seccomp
 *     filter, the content processes in user namespaces of their own,
 *     the page drawn, and Firefox ending by itself.
 *
 * SBXTEST_KEEP=1 keeps the disk, with Firefox's logs in /root.
 *
 * The host must be Debian or Ubuntu (dpkg, e2fsprogs); elsewhere, or
 * without the package, the test is skipped.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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
    printf("  FAIL %s\n", s);
}

static const char *tail(const char *s, size_t n)
{
    if (!s) return "";
    size_t len = strlen(s);
    return len > n ? s + len - n : s;
}


static struct vm vm;

/* Run cmd on Ditto; ok when every string of want is in its output. */
static void expect(const char *name, const char *cmd, double t, const char *const *want)
{
    int st = 0;
    char *out = ditto_run(&vm, cmd, t, &st);
    bool good = true;
    for (; want && *want; want++)
        if (!has(out, *want)) good = false;
    if (!good) fail("%s: %s\n    -> %s", name, cmd, tail(out, 1200));
    else printf("  ok   %s\n", name);
    free(out);
}

#define BW "bwrap --unshare-all --ro-bind / / --dev /dev --proc /proc --tmpfs /tmp"

int main(int argc, char **argv)
{
    tool_name = "sbxtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: sbxtest KERNEL INITRD BUBBLEWRAP.deb [firefox.tar.xz]");
    const char *kernel = argv[1], *initrd = argv[2], *deb = argv[3];
    const char *firefox = argc > 4 ? argv[4] : NULL;
    struct stat st_;
    if (!have_prog("dpkg-query") || !have_prog("mkfs.ext4")) {
        printf("sbxtest: skipped (needs a Debian or Ubuntu host with e2fsprogs)\n");
        return 0;
    }
    if (stat(deb, &st_) != 0) {
        printf("sbxtest: skipped (no bubblewrap package at %s)\n", deb);
        return 0;
    }
    if (firefox && (stat(firefox, &st_) != 0 || !S_ISREG(st_.st_mode))) firefox = NULL;
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("sbxtest-");
    char *img = xasprintf("%s/ubuntu.img", tmp);
    char *mkrootfs = xasprintf("%s/mkrootfs", tools);
    char *debarg = xasprintf("--deb=%s", deb);
    char *ffabs = firefox ? realpath(firefox, NULL) : NULL;
    char *ffarg = ffabs ? xasprintf("--firefox=%s", ffabs) : NULL;
    {
        struct buf out = {0};
        char *a[] = {mkrootfs, img, ffarg ? "2560" : "1024", debarg, ffarg, NULL};
        if (run_prog(a, &out, false)) die("mkrootfs failed:\n%s", tail((char *)out.data, 2000));
        buf_free(&out);
    }
    if (ffarg) {
        /* Firefox headless, as the user, while every second its
         * processes' confinement is noted: seccomp mode and namespaces */
        static const char script[] =
            "rm -f /tmp/ff.png /tmp/sbx.txt\n"
            "( while sleep 1; do for p in /proc/[0-9]*; do c=$(cat $p/comm 2>/dev/null)\n"
            "  case \"$c\" in \"Web Content\"|\"Isolated Web Co\"|WebExtensions|\"RDD Process\"|\"Utility Process\"|\"Socket Process\"|\"Privileged Cont\")\n"
            "    echo \"${p#/proc/} [$c] $(grep ^Seccomp: $p/status | tr -d '\\t') $(readlink $p/ns/user) $(readlink $p/ns/pid)\" >> /tmp/sbx.txt;;\n"
            "  esac; done; done ) &\n"
            "w=$!\n"
            "linux sh -c 'cd /tmp && HOME=/tmp/ffhome MOZ_CRASHREPORTER_DISABLE=1 MOZ_SANDBOX_LOGGING=1 timeout 400 /opt/firefox/firefox --headless "
            "--screenshot /tmp/ff.png file:///etc/os-release > /tmp/ff.log 2>&1'\n"
            "echo ffexit=$?\n"
            "kill $w\n"
            "test -s /tmp/ff.png && echo drew-ok\n"
            /* Every child process it started was filtered: seen under a
             * seccomp filter, or said so itself ("[pid] Sandbox: using
             * seccomp") when it lived too short for the probe; and the
             * content processes in a user namespace other than ours. */
            "awk -v me=\"$(readlink /proc/self/ns/user)\" '"
            " FILENAME ~ /ff.log$/ { if ($0 ~ /^\\[[0-9]+\\] Sandbox: using seccomp/) ok[substr($1, 2, length($1) - 2)] = 1; next }"
            " { seen[$1] = 1; u = \"\"; k = split($0, f, \" \"); for (i = 1; i <= k; i++) if (f[i] ~ /^user:/) u = f[i];"
            "   if ($0 ~ /Seccomp:2/) { ok[$1] = 1; if (u == me && $0 ~ /Web|Privileged/) { bad++; print \"own namespace: \" $0 } } }"
            " END { n = 0; for (p in seen) { n++; if (!ok[p]) { bad++; print \"unfiltered: \" p } }"
            "   print \"processes=\" n \" unconfined=\" bad + 0; if (n > 0 && !bad) print \"confined-ok\" }' /tmp/ff.log /tmp/sbx.txt\n";
        char *sf = xasprintf("%s/ffsbx.sh", tmp);
        write_file(sf, script, strlen(script));
        char *cmd = xasprintf("write %s /root/ffsbx.sh", sf);
        char *dargv[] = {"debugfs", "-w", "-R", cmd, img, NULL};
        struct buf dout = {0};
        if (run_prog(dargv, &dout, true)) die("debugfs %s failed: %s", cmd, dout.data);
        buf_free(&dout);
        free(cmd), free(sf);
    }
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks,
                           .mem = ffarg ? "3072M" : NULL,
                           .append = "console=ttyS0 ditto.root=/dev/vda ditto.shell=/usr/lib/ditto/bin/dsh"};
    if (!ditto_boot(&vm, &o)) {
        remove_tree(tmp);
        die("Ditto did not boot with the disk as its root");
    }

    printf("  bubblewrap, as the user\n");
    expect("bwrap runs a program in every namespace", "linux " BW " true && echo bwrap-ok", 300,
           (const char *const[]){"bwrap-ok", NULL});
    expect("its own ids, pid namespace and host name",
           "linux " BW " --hostname sbx sh -c 'id -u; echo $$; uname -n; cat /proc/1/comm'",
           300, (const char *const[]){"1000\n2\nsbx\nbwrap", NULL});
    expect("the system is read-only inside",
           "linux " BW " sh -c 'touch /usr/x 2>&1; echo rc=$?; touch /tmp/x && echo tmp-ok'", 300,
           (const char *const[]){"Read-only file system", "rc=1", "tmp-ok", NULL});
    expect("its own /dev: devices bound in, a devpts of its own, none of the terminals outside",
           "linux " BW " sh -c 'echo x > /dev/null && echo null-ok; echo pts: $(ls /dev/pts); readlink /dev/ptmx'", 300,
           (const char *const[]){"null-ok", "pts: ptmx\n", "pts/ptmx", NULL});
    expect("only a loopback network, set up",
           "linux " BW " sh -c 'cut -d: -f1 /proc/net/dev | tail -n +3 | tr -d \" \" | tr \"\\n\" \",\"; echo; "
           "grep -c . /proc/net/route'", 300,
           (const char *const[]){"lo,\n1", NULL});
    expect("a --bind of the home writes through, the rest stays inside",
           "linux " BW " --bind /home/user /home/user sh -c 'echo hi > /home/user/from-bwrap; echo t > /tmp/x'; "
           "cat /home/user/from-bwrap; test -e /tmp/x || echo tmp-gone; rm /home/user/from-bwrap", 300,
           (const char *const[]){"hi\n", "tmp-gone", NULL});

    expect("no way back to the user's own privileges",
           "linux " BW " sh -c 'grep -E \"^(NoNewPrivs|CapEff)\" /proc/self/status'", 300,
           (const char *const[]){"NoNewPrivs:\t1", "CapEff:\t0000000000000000", NULL});
    expect("and the outside is untouched",
           "grep -c bwrap /proc/mounts; ls /dev/pts | grep -c ptmx; echo outside-ok", 60,
           (const char *const[]){"0\n0\noutside-ok", NULL});

    printf("  bubblewrap, as root\n");
    expect("root's bwrap", BW " sh -c 'id -u; readlink /proc/self' && echo root-ok", 300,
           (const char *const[]){"root-ok", NULL});

    if (ffarg) {
        printf("  Firefox, sandboxes on\n");
        /* it draws, exits by itself (Firefox crashes itself when its
         * shutdown hangs), and its child processes were confined */
        expect("Firefox draws a page headless with its sandboxes on", "bash /root/ffsbx.sh", 900,
               (const char *const[]){"ffexit=0", "drew-ok", "confined-ok", NULL});

        int st;
        char *seen = ditto_run(&vm, "sort /tmp/sbx.txt | uniq -c", 60, &st);
        printf("    (what the probe saw:\n%s)\n", seen);
        free(seen);
        char *log = ditto_run(&vm, "grep 'Sandbox:' /tmp/ff.log | grep -v -e 'SandboxBroker: denied' -e 'Failed errno' -e 'policy for' -e 'removing redundant' -e 'Adding paths' -e 'Parent path' -e 'fixing recursive' | head -n 40", 60, &st);
        printf("    (Firefox about its sandbox:\n%s)\n", tail(log, 4000));
        free(log);
    }

    /* SBXTEST_KEEP=1: keep the disk, with the logs, to look into */
    if (getenv("SBXTEST_KEEP")) {
        int st;
        free(ditto_run(&vm, "cp /tmp/*.log /tmp/*.txt /root/ 2>/dev/null; sync", 60, &st));
    }
    if (!ditto_poweroff(&vm, 60)) fail("Ditto did not power off");
    if (getenv("SBXTEST_KEEP")) printf("    (kept: %s, the logs in /root)\n", img);
    else remove_tree(tmp);
    for (size_t i = 0; i < failures.n; i++) printf("  FAIL: %s\n", failures.v[i]);
    if (failures.n) printf("sbxtest: %zu failure(s)\n", failures.n);
    else printf("sbxtest: ok\n");
    return failures.n ? 1 : 0;
}

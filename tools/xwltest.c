/*
 * xwltest: X programs in Ditto windows, through dwl and Xwayland.
 *
 *   XWAYLAND_DEBS="xwayland_*.deb libxcvt0_*.deb" xwltest KERNEL INITRD XCLIENT
 *
 * The Linux programs' disk is made with tools/mkrootfs.c --with-x, the
 * given packages unpacked over it (Ubuntu's xwayland and what this
 * machine lacks of its libraries: libxcvt0), and tools/x11/xclient.c,
 * an X11 program speaking the protocol itself.  Ditto boots with its
 * window system; dwl (DWL_DEBUG) listens for X on display :0 in the
 * disk; xclient runs through rootfs/lib/ditto/linux-run as the disk's
 * user.  Checked from what dwl and xclient print on the serial line:
 * dwl starts Xwayland when the program connects, as the user, its window
 * manager (user/win/xwm.c) takes over, the program finds it and its
 * window is mapped with WM_STATE, becomes a Ditto window with its title
 * and size showing the program's blue, gets the input focus, an
 * override-redirect popup is drawn into it at its place, and a resize
 * the program asks for gives a window of the new size, a key typed on
 * the keyboard (QEMU's QMP) reaches it, and a Wayland program (wltest)
 * still gets its window beside it.
 *
 * Without XWAYLAND_DEBS, or on a host without dpkg-deb, it is skipped.
 *
 * SPDX-License-Identifier: MIT
 */
#include "vm.h"

#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static struct vm vm;

static const char *tail_of(const char *s, size_t n)
{
    size_t len = strlen(s);
    return len > n ? s + len - n : s;
}

/* QEMU's QMP socket: type a key on the guest's keyboard. */
static bool qmp_key(const char *sock, const char *qcode)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", sock);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) < 0) return false;
    char cmd[256];
    snprintf(cmd, sizeof cmd, "{\"execute\":\"qmp_capabilities\"}\n"
             "{\"execute\":\"send-key\",\"arguments\":{\"keys\":[{\"type\":\"qcode\",\"data\":\"%s\"}]}}\n", qcode);
    bool ok = write(fd, cmd, strlen(cmd)) == (ssize_t)strlen(cmd);
    /* the greeting and both answers */
    char buf[4096];
    size_t got = 0;
    for (int i = 0; i < 20 && ok; i++) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 250) <= 0) continue;
        ssize_t n = read(fd, buf + got, sizeof buf - 1 - got);
        if (n <= 0) break;
        got += (size_t)n;
        buf[got] = 0;
        char *r = strstr(buf, "\"return\"");
        if (r && strstr(r + 1, "\"return\"")) break;
    }
    close(fd);
    return ok;
}

static void debugfs_w(const char *cmd, const char *img)
{
    char *argv[] = {"debugfs", "-w", "-R", (char *)cmd, (char *)img, NULL};
    struct buf out = {0};
    if (run_prog(argv, &out, true)) die("debugfs %s failed: %s", cmd, out.data);
    buf_free(&out);
}

int main(int argc, char **argv)
{
    tool_name = "xwltest";
    check_prefix = "xwl";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: xwltest KERNEL INITRD XCLIENT");
    const char *kernel = argv[1], *initrd = argv[2], *xclient = argv[3];
    const char *debs = getenv("XWAYLAND_DEBS");
    if (!debs || !*debs || !have_prog("dpkg-deb") || !have_prog("mkfs.ext4")) {
        printf("xwltest: skipped (XWAYLAND_DEBS names Ubuntu's xwayland package and libxcvt0)\n");
        return 0;
    }
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("xwltest-");
    char *img = xasprintf("%s/linux.img", tmp);
    struct argv mk = {0};
    argv_add(&mk, xasprintf("%s/mkrootfs", tools));
    argv_add(&mk, img);
    argv_add(&mk, "1536");
    argv_add(&mk, "--with-x");
    struct argv dl = {0};
    argv_split(&dl, debs);
    for (char **d = argv_get(&dl); *d; d++) argv_add(&mk, xasprintf("--deb=%s", *d));
    struct buf out = {0};
    if (run_prog(argv_get(&mk), &out, ERR_MERGE)) die("mkrootfs failed:\n%s", out.data);
    print_last_lines("    ", (char *)out.data, 3);
    debugfs_w("mkdir /ditto", img);
    char *c = xasprintf("write %s/tools/dist/x.sh /ditto/x.sh", src_dir());
    debugfs_w(c, img);
    debugfs_w("mkdir /usr/local", img);
    debugfs_w("mkdir /usr/local/bin", img);
    c = xasprintf("write %s /usr/local/bin/ditto-xclient", xclient);
    debugfs_w(c, img);
    debugfs_w("sif /usr/local/bin/ditto-xclient mode 0100755", img);

    char *qmp = xasprintf("%s/qmp.sock", tmp);
    char *qmparg = xasprintf("unix:%s,server=on,wait=off", qmp);
    const char *extra[] = {"-qmp", qmparg, NULL};
    const char *disks[] = {img, NULL};
    /* the disk is the root (one tree, user/sbin/rootsetup.h) */
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks, .extra = extra,
                           .append = "console=ttyS0 ditto.root=/dev/vda ditto.shell=/usr/lib/ditto/bin/dsh"};
    if (!ditto_boot(&vm, &o)) {
        remove_tree(tmp);
        die("Ditto did not boot to a shell");
    }
    int st;
    char *r = ditto_run(&vm, "sh /lib/ditto/linux-disk && ls /usr/bin/Xwayland", 300, &st);
    vm_check("the disk has Xwayland", st == 0 && has(r, "/usr/bin/Xwayland"), r);
    /* The session: dwl (reporting more), then the X program as the user;
       afterwards who Xwayland runs as. */
    static const char *const script[] = {
        "echo '#!/bin/sh' > /tmp/a.sh",
        "echo 'export DWL_DEBUG=1' >> /tmp/a.sh",
        "echo 'dwl /tmp/wayland-0 > /dev/ttyS0 2>&1 &' >> /tmp/a.sh",
        "echo 'sleep 1' >> /tmp/a.sh",
        /* a Wayland program beside the X one: Ditto's own wltest */
        "echo 'WAYLAND_DISPLAY=/tmp/wayland-0 wltest > /dev/ttyS0 2>&1 & echo $! > /tmp/wl.pid; sleep 2' >> /tmp/a.sh",
        "echo 'sh /lib/ditto/linux-run /usr/local/bin/ditto-xclient > /dev/ttyS0 2>&1' >> /tmp/a.sh",
        "echo 'for p in /proc/[0-9]*; do grep -q Xwayland $p/comm 2>/dev/null && grep ^Uid: $p/status | sed \"s/^/xwayland /\"; done > /dev/ttyS0' >> /tmp/a.sh",
        "echo 'kill $(cat /tmp/wl.pid)' >> /tmp/a.sh",
        "echo 'echo a.sh: end > /dev/ttyS0' >> /tmp/a.sh",
        "chmod +x /tmp/a.sh",
    };
    for (size_t i = 0; i < sizeof script / sizeof script[0]; i++) free(ditto_run(&vm, script[i], 60, NULL));
    /* the session script writes to the serial line: root's (dwin's apps are the user's otherwise) */
    vm_type(&vm, "DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 dwin -e /tmp/a.sh > /dev/ttyS0 2>&1");
    /* once the window has the focus, a key: X's keycode for A is 38 */
    if (vm_wait_str(&vm, "xclient: focus in", 240)) {
        sleep_s(1);
        qmp_key(qmp, "a");
    }
    bool ended = vm_wait_str(&vm, "a.sh: end", 300);
    char *s = xstrndup(vm.seen.data ? (const char *)vm.seen.data : "", vm.seen.len);
    vm_check("the session ran to its end", ended, tail_of(s, 3000));
    vm_check("dwl listens on display :0 in the disk", has(s, "dwl: X 디스플레이 :0 준비됨"), NULL);
    vm_check("an X program starts Xwayland", has(s, "dwl: Xwayland를 켭니다"), NULL);
    vm_check("dwl's window manager takes over", has(s, "dwl: X 창 관리자 준비됨"), NULL);
    vm_check("the program connects", has(s, "xclient: connected"), NULL);
    vm_check("and finds the window manager", has(s, "xclient: window manager found"), NULL);
    vm_check("its window is mapped, WM_STATE normal", has(s, "xclient: mapped, WM_STATE 1"), NULL);
    vm_check("a Ditto window with its title and size", has(s, "dwl: X 창 \"X 시험\" 320x200"), NULL);
    vm_check("showing the program's blue", has(s, "\"X 시험\" 가운데 2563eb"), NULL);
    vm_check("the program gets the input focus", has(s, "xclient: focus in"), NULL);
    vm_check("its popup is drawn into its window at its place",
             has(s, "xclient: popup mapped") && re_find("dwl: X 팝업 0x[0-9a-f]+, 0x[0-9a-f]+ 창의 \\(50, 60\\)에", s, NULL, 0), NULL);
    vm_check("its own resize gives a window of the new size",
             has(s, "xclient: resized to 400x240") && has(s, "dwl: X 창 \"X 시험\" 400x240"), NULL);
    vm_check("a Wayland program still gets its window beside", has(s, "dwl: 창 \"wltest\" 320x200") && has(s, "wltest: frame 3"), NULL);
    vm_check("a key typed reaches the window (with the keymap)", has(s, "xclient: key 38"), NULL);
    vm_check("Xwayland runs as the disk's user", has(s, "xwayland Uid:\t1000\t1000\t1000\t1000"), NULL);
    if (checks_failed) {
        /* what dwl, Xwayland and the program said */
        char *from = strstr(s, "dwl: Wayland");
        for (char *line = from ? from : s, *next; line && *line; line = next) {
            next = strchr(line, '\n');
            if (next) *next++ = 0;
            if (!has(line, "echo '") && !has(line, "root@ditto") && *line) printf("    | %.300s\n", line);
        }
    }
    vm_close(&vm);
    remove_tree(tmp);
    printf("xwltest: %d개 중 %d개 통과, %d개 실패\n", checks_passed + checks_failed, checks_passed, checks_failed);
    return checks_failed ? 1 : 0;
}

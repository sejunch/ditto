/*
 * wltest: a Wayland program in a Ditto window, through dwl.
 *
 *   wltest build/ditto.bin build/ditto-initramfs.cpio [firefox.tar.xz]
 *
 * Boots Ditto, starts the window system with dwl (Wayland to dwin) and
 * /bin/wltest (a Wayland program that speaks the protocol itself), and
 * checks, on screen dumps and on what the two print to the serial line:
 * the window opens at its place with the program's colour, frame
 * callbacks keep coming (the program animates), holding the mouse button
 * in it reaches the program (it turns orange) and letting go too, the
 * keyboard comes with an XKB keymap and a key typed reaches the window,
 * the text cursor the program asks for shows over its picture (the arrow
 * elsewhere), Hangul typed after the 한/영 switch arrives as text input
 * (preedit, then commit), resizing the window by its corner gives the
 * program a configure with the new size and the new picture fills the
 * window, and the window's X closes it (xdg_toplevel.close: the program
 * exits).
 *
 * Then the clipboard: one wltest copies a text, a second pastes it.
 *
 * Then dwin under abuse (user/win/dwabuse.c): garbage, clients that leave
 * mid-way or never read, a picture's file cut short; dwin must still
 * answer, and when it ends, say why on the console and in its log.
 * Meanwhile programs started with it show a tile until their window does
 * (dclock), and two that end before any window (a crash after 2 s, a
 * failure after 7 s) are named on the task bar with the signal or the
 * status; a click on the notice opens the log with their stderr's end.
 *
 * Then, on a Debian or Ubuntu host with GTK 3, the same for a real
 * toolkit: tools/mkrootfs.c builds the Ubuntu disk, GTK's example
 * (tools/x11/gtkhello.c) runs in a chroot with GDK_BACKEND=wayland and no
 * X server at all, its window shows its label (no title bar of its own:
 * dwin draws that), typing into its entry shows the letters, and clicking
 * its button reaches it.
 *
 * With Mozilla's Firefox tarball, last: Firefox itself through
 * tools/dist/wl.sh, no X server: it opens a window that fits the screen
 * (the first-run terms page is left alone: agreeing is the user's).
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const int WIN[4] = {60, 60, 320, 200};    /* the first window's picture: x, y, w, h */
static const struct rgb BLUE = {0x25, 0x63, 0xEB}, ORANGE = {0xF9, 0x73, 0x16};

static const char *kernel, *initrd;
static struct glyphs *glyphs;
static struct machine m;
static struct image px_img;

static const struct image *pixels(void)
{
    free_image(&px_img);
    desk_pixels(&m, &px_img);
    return &px_img;
}

static struct rgb px(int x, int y) { return pixel(&px_img, x, y); }

static char *serial(void) { return machine_serial(&m); }

/* the last n lines of the serial log (that hold sub, when given) */
static char *serial_tail(size_t n, const char *sub, const char *sub2)
{
    char *s = serial(), *r = grep_tail_lines(s, sub ? sub : "", sub2, n);
    free(s);
    return r;
}

static bool serial_has(const char *what)
{
    char *s = serial();
    bool r = has(s, what);
    free(s);
    return r;
}

/* wait until the serial log holds what (and what2, when given) */
static bool wait_serial(const char *what, const char *what2, double timeout, double step)
{
    double end = now() + timeout;
    for (;;) {
        char *s = serial();
        bool r = has(s, what) && (!what2 || has(s, what2));
        free(s);
        if (r || now() > end) return r;
        sleep_s(step);
    }
}

static bool wait_color(int x, int y, struct rgb want, double timeout)
{
    double end = now() + timeout;
    for (;;) {
        pixels();
        if (near(px(x, y), want, 10)) return true;
        if (now() > end) return false;
        sleep_s(0.3);
    }
}

/* the sizes "wltest: configured WxH" bigger than the first window; the last */
static bool bigger_size(int *w, int *h)
{
    char *s = serial();
    bool found = false;
    for (char *p = s; (p = strstr(p, "wltest: configured ")); p++) {
        int a, b;
        if (sscanf(p + 19, "%dx%d", &a, &b) == 2 && a > 320 && b > 200) *w = a, *h = b, found = true;
    }
    free(s);
    return found;
}

static void main_phase(void)
{
    char *tmp = make_temp_dir("wltest.");
    machine_start(&m, kernel, initrd, tmp, NULL);
    struct lines l = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 60);
    lines_free(&l);
    machine_type(&m, "DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dwl -e /bin/wltest 2>/dev/ttyS0\n");
    char *d;
    bool ok = wait_serial("dwl: Wayland", NULL, 20, 0.3);
    check("dwl_starts", ok, d = serial_tail(5, NULL, NULL));
    free(d);
    ok = wait_serial("wltest: configured 320x200", NULL, 20, 0.3);
    check("program_is_configured", ok, d = serial_tail(5, NULL, NULL));
    free(d);
    ok = wait_serial("wltest: frame 3", NULL, 20, 0.3);
    check("frame_callbacks_come", ok, d = serial_tail(5, NULL, NULL));
    free(d);
    pixels();
    int mx = WIN[0] + WIN[2] / 2, my = WIN[1] + WIN[3] / 2;
    check("window_shows_the_programs_picture", near(px(mx, my), BLUE, 10), rgb_str(px(mx, my)));
    double t0 = now();
    ok = wait_serial("wltest: frame 60", NULL, 30, 0.3);
    checkf("program_animates_on_frame_callbacks", ok, "%.1f s", now() - t0);

    pointer_to(&m, mx, my);
    sleep_s(1);
    pixels();
    /* 6 rows below the point: the I-beam's white stem, where the arrow has its black edge */
    check("text_cursor_over_the_window", rgb_min(px(mx, my + 6)) > 200, rgb_str(px(mx, my + 6)));
    machine_cmdf(&m, "mouse_button 1");
    ok = wait_serial("wltest: button down", NULL, 5, 0.3);
    check("mouse_button_reaches_the_program", ok, d = serial_tail(3, NULL, NULL));
    free(d);
    int ox = mx + 60, oy = my + 40;             /* away from the pointer itself */
    ok = wait_color(ox, oy, ORANGE, 5);
    check("program_redraws_while_held", ok, rgb_str(pixel(pixels(), ox, oy)));
    machine_cmdf(&m, "mouse_button 0");
    ok = wait_serial("wltest: button up", NULL, 5, 0.3);
    check("button_release_too", ok, d = serial_tail(3, NULL, NULL));
    free(d);

    char *s = serial();
    check("keyboard_comes_with_a_keymap", re_find("wltest: keymap [1-9][0-9]{4,} bytes", s, NULL, 0),
          d = grep_tail_lines(s, "keymap", NULL, 2));
    free(d), free(s);
    machine_type(&m, "a");
    ok = wait_serial("wltest: key 30 down", "wltest: key 30 up", 5, 0.3);
    check("keys_reach_the_focused_window", ok, d = serial_tail(3, "wltest: key", NULL));
    free(d);

    /* Hangul: dwin composes it (right Alt is 한/영 in QEMU), the program gets text */
    machine_press(&m, "alt_r");
    machine_type(&m, "gksrmf");
    sleep_s(0.5);
    machine_press(&m, "alt_r");
    ok = wait_serial("wltest: commit \"한\"", "wltest: commit \"글\"", 10, 0.3);
    check("hangul_comes_as_text_input", ok, d = serial_tail(4, "preedit", "commit"));
    free(d);
    check("syllable_being_typed_is_preedit", serial_has("wltest: preedit \"하\"") || serial_has("wltest: preedit \"한\""),
          d = serial_tail(4, "preedit", NULL));
    free(d);

    int gx = WIN[0] + WIN[2] - 6, gy = WIN[1] + WIN[3] - 6;
    pointer_drag(&m, gx, gy, gx + 80, gy + 40);
    int nw = 320, nh = 200;
    double end = now() + 20;
    bool sized;
    while (!(sized = bigger_size(&nw, &nh)) && now() <= end) sleep_s(0.3);
    {
        char *t = serial();
        struct buf b = {0};
        buf_adds(&b, "[");
        int k = 0;
        for (char *p = t; (p = strstr(p, "wltest: configured ")); p++) {
            char w[64] = "";
            sscanf(p + 19, "%63s", w);
            buf_printf(&b, "%s'wltest: configured %s'", k++ ? ", " : "", w);
        }
        buf_adds(&b, "]");
        check("resize_configures_the_program", sized, (char *)b.data);
        buf_free(&b);
        free(t);
    }
    int fx = WIN[0] + nw - 10, fy = WIN[1] + nh - 20;
    ok = wait_color(fx, fy, BLUE, 5);
    checkf("bigger_picture_fills_the_window", ok, "(%d, %d)\n%s", fx, fy, rgb_str(pixel(pixels(), fx, fy)));

    pointer_to(&m, WIN[0] + nw - 21, WIN[1] - 16);
    sleep_s(0.5);
    pixels();
    struct rgb a = px(WIN[0] + nw - 21, WIN[1] - 16 + 6);
    check("arrow_over_the_title_bar", rgb_max(a) < 60, rgb_str(a));
    pointer_click(&m, WIN[0] + nw - 21, WIN[1] - 16, 1);
    ok = wait_serial("wltest: closed", NULL, 10, 0.3);
    check("close_button_closes_the_program", ok, d = serial_tail(3, NULL, NULL));
    free(d);
    machine_stop(&m);
    remove_tree(tmp);
    free(tmp);
}

/* One wltest copies a text, a second one opened after it pastes it. */
static void clipboard_phase(void)
{
    char *tmp = make_temp_dir("wltest-clip.");
    machine_start(&m, kernel, initrd, tmp, NULL);
    struct lines l = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 60);
    lines_free(&l);
    static const char *const lines[] = {"echo '#!/bin/sh' > /tmp/c.sh", "echo 'exec wltest -copy hello-ditto' >> /tmp/c.sh",
                                        "echo '#!/bin/sh' > /tmp/p.sh",
                                        "echo 'sleep 4; exec wltest -c 0x22aa22 -paste' >> /tmp/p.sh",
                                        "chmod +x /tmp/c.sh /tmp/p.sh", "DWIN_USER=root dwin -e /bin/dwl -e /tmp/c.sh -e /tmp/p.sh 2>/dev/ttyS0"};
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        char *t = xasprintf("%s\n", lines[i]);
        machine_type(&m, t);
        free(t);
        sleep_s(0.5);
    }
    wait_serial("wltest: pasted", NULL, 40, 0.5);
    /* the program's lines but its frames */
    char *s = serial();
    struct lines w = {0};
    char *copy = xstrdup(s);
    for (char *line = copy, *next; line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) *next++ = 0;
        if (has(line, "wltest") && !has(line, "frame")) lines_add(&w, line);
    }
    char *d = lines_tail(&w, 8);
    check("clipboard_between_wayland_programs", has(s, "wltest: pasted \"hello-ditto\""), d);
    /* libwayland-client (GTK, Firefox) drops the connection over a gap. */
    check("clipboard_offer_ids_as_libwayland_wants", has(s, "wltest: server id 0xff000000 in order") && !has(s, "wltest: bad server id"), d);
    free(d), free(copy), free(s);
    lines_free(&w);
    machine_stop(&m);
    remove_tree(tmp);
    free(tmp);
}


/* the notice on the task bar (its red), found on the bar's middle row */
static bool find_notice(int *x, int *y)
{
    pixels();
    static const struct rgb RED = {0xb3, 0x41, 0x2f};
    int row = px_img.h - 44 + 22;
    for (int i = px_img.w - 1; i > px_img.w / 3; i--)
        if (near(px(i, row), RED, 6)) {
            *x = i - 8;
            *y = row;
            return true;
        }
    return false;
}

/* Programs started from dwin (user/win/server.c, "programs starting"): a
 * tile while one has no window yet, gone when its window shows; one that
 * fails before any window, at once or after the old 5 s, is named with
 * its exit status or signal, and the tail of its stderr is kept in a log
 * that a click on the notice opens. */
static void start_checks(void)
{
    char *d;
    bool ok = wait_serial("dwin: starting dclock", "dwin: dclock is up: window", 30, 0.3);
    check("a_started_program_is_up_when_its_window_shows", ok, d = serial_tail(4, "dclock", NULL));
    free(d);
    ok = wait_serial("dwin: failed to start boom.sh (시그널 11", NULL, 30, 0.3);
    check("a_crash_before_any_window_is_named_with_its_signal", ok, d = serial_tail(4, "boom", NULL));
    free(d);
    ok = wait_serial("dwin: failed to start late.sh (끝 상태 3): ended before a window, log /tmp/dwin-start-late.sh.log", NULL, 40, 0.3);
    check("a_failure_after_a_while_is_named_with_its_status", ok, d = serial_tail(4, "late", NULL));
    free(d);
    sleep_s(1);
    int x = 0, y = 0;
    ok = find_notice(&x, &y);
    checkf("the_notice_is_on_the_task_bar", ok, "%d %d", x, y);
    if (ok) {
        pointer_click(&m, x, y, 1);
        ok = wait_serial("dwin: opening /tmp/dwin-start-late.sh.log", NULL, 10, 0.3);
        check("a_click_on_the_notice_opens_the_log", ok, d = serial_tail(4, "opening", NULL));
        free(d);
        ok = wait_serial("텍스트 편집기", NULL, 20, 0.3);
        check("the_log_shows_in_the_text_editor", ok, d = serial_tail(4, "dwin: window", NULL));
        free(d);
    }
}
/* dwin outlives programs that break the rules (user/win/dwabuse.c: garbage,
 * clients gone mid-way, one that never reads, a picture's file cut short
 * under dwin), and when it ends it says why on the console and in its log. */
static void robust_phase(void)
{
    char *tmp = make_temp_dir("wltest-robust.");
    machine_start(&m, kernel, initrd, tmp, NULL);
    struct lines l = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 60);
    lines_free(&l);
    static const char *const lines[] = {
        "echo '#!/bin/sh' > /tmp/late.sh", "echo 'echo late: reading the settings >&2' >> /tmp/late.sh",
        "echo 'sleep 7; echo late: giving up >&2; exit 3' >> /tmp/late.sh", "echo '#!/bin/sh' > /tmp/boom.sh",
        "echo 'sleep 2; kill -SEGV $$' >> /tmp/boom.sh", "chmod +x /tmp/late.sh /tmp/boom.sh",
        "DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dwabuse -e /bin/dclock -e /tmp/boom.sh -e /tmp/late.sh "
        "2>/dev/ttyS0; cat /var/log/dwin.log /tmp/dwin.log /tmp/dwin-start-late.sh.log > /dev/ttyS0 2>/dev/null"};
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        char *t = xasprintf("%s\n", lines[i]);
        machine_type(&m, t);
        free(t);
        sleep_s(0.5);
    }
    bool ok = wait_serial("dwabuse: dwin still answers", NULL, 120, 0.5);
    char *d = serial_tail(10, "dwabuse", NULL);
    check("dwin_outlives_programs_that_misbehave", ok && !serial_has("dwabuse: FAIL"), d);
    free(d);
    start_checks();
    machine_press(&m, "ctrl-alt-backspace");
    ok = wait_serial("dwin: 끝났습니다: Ctrl+Alt+Backspace", NULL, 20, 0.3);
    check("dwin_says_on_the_console_why_it_ended", ok, d = serial_tail(4, "dwin", NULL));
    free(d);
    ok = wait_serial("dwin ended: Ctrl+Alt+Backspace", NULL, 10, 0.3);
    check("dwin_logs_why_it_ended", ok, d = serial_tail(4, "dwin", NULL));
    free(d);
    ok = wait_serial("late: giving up", "--- stderr", 10, 0.3) && serial_has("late: reading the settings");
    check("the_log_keeps_the_end_of_its_stderr", ok, d = serial_tail(6, "late", NULL));
    free(d);
    machine_stop(&m);
    remove_tree(tmp);
    free(tmp);
}

static const char GTK[] = "/usr/lib/x86_64-linux-gnu/libgtk-3.so.0";
static const int GWIN[4] = {60, 60, 400, 200};  /* gtkhello's window: its default size */

static int entry_ink(void)
{
    pixels();
    int n = 0;
    for (int x = GWIN[0] + 8; x < GWIN[0] + 120; x++)
        for (int y = GWIN[1] + 80; y < GWIN[1] + 104; y++) n += rgb_max(px(x, y)) < 110;
    return n;
}

static bool wait_ink_above(int level, double timeout)
{
    double end = now() + timeout;
    for (;;) {
        if (entry_ink() > level) return true;
        if (now() > end) return false;
        sleep_s(0.5);
    }
}

static void run_quiet(char *const argv[], bool must)
{
    struct buf o = {0};
    int r = run_prog(argv, &o, ERR_MERGE);
    if (must && r) die("%s failed: %s", argv[0], (char *)o.data);
    buf_free(&o);
}

static void debugfs_w(const char *img, const char *cmd)
{
    char *argv[] = {"debugfs", "-w", "-R", (char *)cmd, (char *)img, NULL};
    run_quiet(argv, false);
}

static char *mkrootfs(const char *tmp, const char *size, const char *firefox)
{
    char *img = xasprintf("%s/ubuntu.img", tmp), *tool = xasprintf("%s/mkrootfs", env_or("DITTO_TOOLS", "build/host"));
    char *ff = firefox ? xasprintf("--firefox=%s", firefox) : NULL;
    char *argv[] = {tool, img, (char *)size, "--with-x", ff, NULL};
    struct buf o = {0};
    if (run_prog(argv, &o, ERR_NULL)) die("mkrootfs failed");
    buf_free(&o);
    free(tool), free(ff);
    return img;
}

static void type_lines(const char *const *lines, size_t n, double gap)
{
    for (size_t i = 0; i < n; i++) {
        char *t = xasprintf("%s\n", lines[i]);
        machine_type(&m, t);
        free(t);
        sleep_s(gap);
    }
}

static void gtk_phase(void)
{
    if (!have_prog("dpkg-query") || !have_prog("debugfs") || access(GTK, F_OK) || !have_prog("gcc")) {
        printf("    (GTK: skipped, needs a Debian or Ubuntu host with GTK 3)\n");
        return;
    }
    char *tmp = make_temp_dir("wltest-gtk.");
    char *img = mkrootfs(tmp, "1024", NULL);
    char *exe = xasprintf("%s/gtkhello", tmp), *srcf = xasprintf("%s/tools/x11/gtkhello.c", src_dir());
    char *argv[] = {"gcc", "-O2", "-o", exe, srcf, (char *)GTK, "/usr/lib/x86_64-linux-gnu/libgobject-2.0.so.0", NULL};
    run_quiet(argv, true);
    char *w = xasprintf("write %s /usr/local/bin/gtkhello", exe);
    const char *cmds[] = {"mkdir /usr/local", "mkdir /usr/local/bin", w, "sif /usr/local/bin/gtkhello mode 0100755"};
    for (int i = 0; i < 4; i++) debugfs_w(img, cmds[i]);
    free(w);
    const char *disks[] = {img, NULL};
    machine_start(&m, kernel, initrd, tmp, &(struct machine_opts){.mem = "1536M", .disks = disks});
    struct lines l = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 60);
    lines_free(&l);
    static const char env[] = "PATH=/usr/bin:/bin HOME=/root LANG=C.UTF-8 WAYLAND_DISPLAY=/tmp/wayland-0 XDG_RUNTIME_DIR=/tmp "
                              "GDK_BACKEND=wayland";
    char *b2 = xasprintf("echo 'sleep 2; exec chroot /mnt /usr/bin/env -i %s /usr/local/bin/gtkhello' >> /tmp/b.sh", env);
    const char *lines[] = {"mount /dev/vda /mnt", "mount --bind /dev /mnt/dev", "mount -t proc proc /mnt/proc",
                           "mount -t tmpfs tmpfs /mnt/tmp", "echo '#!/bin/sh' > /tmp/a.sh", "echo '#!/bin/sh' > /tmp/b.sh",
                           "echo 'exec /bin/dwl /mnt/tmp/wayland-0' >> /tmp/a.sh", b2, "chmod +x /tmp/a.sh /tmp/b.sh",
                           "DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 dwin -e /tmp/a.sh -e /tmp/b.sh > /dev/ttyS0 2>&1"};
    type_lines(lines, sizeof lines / sizeof lines[0], 1);
    free(b2);
    char *d;
    bool ok = wait_serial("gtk window up", NULL, 120, 0.5);
    check("gtk_starts_on_wayland_without_x", ok, d = serial_tail(5, NULL, NULL));
    free(d);
    sleep_s(3);
    pixels();
    /* the label row is GTK's light background; above it dwin's dark title bar, not GTK's */
    struct rgb body = px(GWIN[0] + 20, GWIN[1] + 10), title = px(GWIN[0] + 200, GWIN[1] - 16);
    check("gtk_window_shows_its_picture", rgb_min(body) > 200, rgb_str(body));
    check("title_bar_is_dwins", rgb_max(title) < 80, rgb_str(title));
    int before = entry_ink();
    pointer_click(&m, GWIN[0] + GWIN[2] / 2, GWIN[1] + 92, 1);
    machine_type(&m, "hello");
    /* "hello" adds 34 to 50 dark pixels, by where GTK's blinking caret is
     * when the entry is looked at; the caret alone adds fewer than 25 */
    ok = wait_ink_above(before + 25, 20);
    checkf("typing_into_a_gtk_entry", ok, "%d\n%d", before, entry_ink());
    int latin = entry_ink();
    machine_press(&m, "alt_r");
    machine_type(&m, "gksrmf");
    machine_press(&m, "alt_r");
    ok = wait_ink_above(latin + 60, 20);
    checkf("hangul_into_a_gtk_entry", ok, "%d\n%d", latin, entry_ink());
    pointer_click(&m, GWIN[0] + GWIN[2] / 2, GWIN[1] + 157, 1);
    ok = wait_serial("clicked 1", NULL, 20, 0.5);
    check("gtk_button_clicked_through_wayland", ok, d = serial_tail(5, NULL, NULL));
    free(d);
    machine_stop(&m);
    remove_tree(tmp);
    free(tmp), free(img), free(exe), free(srcf);
}

/* the sizes dwl gave Firefox's window; the last into *w, *h */
static int firefox_sizes(int *w, int *h, struct buf *all)
{
    char *s = serial();
    int n = 0;
    static const char key[] = "dwl: 창 \"Mozilla Firefox\" ";
    for (char *p = s; (p = strstr(p, key)); p++) {
        int a, b;
        if (sscanf(p + strlen(key), "%dx%d", &a, &b) != 2) continue;
        *w = a, *h = b;
        if (all) buf_printf(all, "%s(%d, %d)", n ? ", " : "[", a, b);
        n++;
    }
    if (all) buf_adds(all, n ? "]" : "[]");
    free(s);
    return n;
}

static void firefox_phase(const char *tar)
{
    if (!have_prog("dpkg-query") || !have_prog("debugfs")) {
        printf("    (Firefox: skipped, needs a Debian or Ubuntu host)\n");
        return;
    }
    char *tmp = make_temp_dir("wltest-ff."), *abs = realpath(tar, NULL);
    char *img = mkrootfs(tmp, "2560", abs ? abs : tar);
    char *wl = xasprintf("write %s/tools/dist/wl.sh /ditto/wl.sh", src_dir());
    debugfs_w(img, "mkdir /ditto");
    debugfs_w(img, wl);
    free(wl);
    /* Every few seconds, how Firefox's processes are confined: seccomp
     * mode (2: a filter) and whether they are in a user namespace of their
     * own, for the serial line. */
    static const char probe[] =
        "while sleep 4; do\n"
        "    for p in /proc/[0-9]*; do\n"
        "        c=$(cat $p/comm 2>/dev/null) || continue\n"
        "        case \"$c\" in\n"
        "        firefox*|\"Web Content\"|\"Isolated Web Co\"|WebExtensions|\"RDD Process\"|\"Socket Process\"|\"Utility Process\")\n"
        "            s=$(sed -n 's/^Seccomp:[[:space:]]*//p' $p/status)\n"
        "            u=$(readlink $p/ns/user)\n"
        "            echo \"sandbox: ${p#/proc/} [$c] seccomp=$s user=$u\" ;;\n"
        "        esac\n"
        "    done\n"
        "done\n";
    char *probef = xasprintf("%s/sbx.sh", tmp);
    write_file(probef, probe, strlen(probe));
    char *pw = xasprintf("write %s /ditto/sbx.sh", probef);
    debugfs_w(img, pw);
    free(pw), free(probef);
    /* What dwin starts, on the disk rather than typed (a dropped key would
     * lose a line): Firefox through wl.sh, dwl's log and the probe for the
     * serial line. */
    static const char start[] =
        "#!/bin/sh\n"
        "sh /mnt/ditto/wl.sh firefox\n"
        "while sleep 3; do cat /mnt/tmp/dwl.log > /dev/ttyS0; done &\n"
        "chroot /mnt /bin/sh /ditto/sbx.sh > /dev/ttyS0\n";
    char *startf = xasprintf("%s/ff.sh", tmp);
    write_file(startf, start, strlen(start));
    char *sw = xasprintf("write %s /ditto/ff.sh", startf);
    debugfs_w(img, sw);
    debugfs_w(img, "sif /ditto/ff.sh mode 0100755");
    free(sw), free(startf);
    const char *disks[] = {img, NULL};
    machine_start(&m, kernel, initrd, tmp, &(struct machine_opts){.mem = "3072M", .disks = disks});
    struct lines l = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 60);
    lines_free(&l);
    static const char *const lines[] = {"mount /dev/vda /mnt", "DWIN_USER=root dwin -e /mnt/ditto/ff.sh"};
    type_lines(lines, sizeof lines / sizeof lines[0], 1);
    double end = now() + 420;
    int w = 0, h = 0, n = 0;
    while (now() < end && !(n = firefox_sizes(&w, &h, NULL))) sleep_s(3);
    char *d;
    check("firefox_opens_a_window_without_x", n, d = serial_tail(5, NULL, NULL));
    free(d);
    sleep_s(20);
    struct buf all = {0};
    n = firefox_sizes(&w, &h, &all);
    check("firefox_window_fits_the_screen", n && w <= WIN_W && h <= WIN_H - 44, (char *)all.data);
    buf_free(&all);
    /* Its sandbox is on: the processes Firefox starts run under a seccomp
     * filter (Ditto no longer starts Firefox with MOZ_DISABLE_*_SANDBOX).
     * Each is judged by its last sighting; one seen only once may have been
     * caught starting, before its filter, and is not judged. */
    char *s = serial();
    enum { MAXP = 64 };
    int pids[MAXP], seen[MAXP], np = 0;
    bool last_ok[MAXP];
    for (char *p = s; (p = strstr(p, "sandbox: ")); p++) {
        int pid;
        char name[32];
        if (sscanf(p + 9, "%d [%31[^]]]", &pid, name) != 2 || !strncmp(name, "firefox", 7)) continue;
        char *e = strchr(p, '\n'), *sc = strstr(p, "seccomp=");
        bool ok = sc && (!e || sc < e) && sc[8] == '2';
        int i = 0;
        while (i < np && pids[i] != pid) i++;
        if (i == np) {
            if (np == MAXP) continue;
            pids[np] = pid, seen[np] = 0, np++;
        }
        seen[i]++;
        last_ok[i] = ok;
    }
    int judged = 0, unfiltered = 0;
    for (int i = 0; i < np; i++) {
        if (seen[i] < 2) continue;
        judged++;
        if (!last_ok[i]) unfiltered++;
    }
    d = serial_tail(12, "sandbox: ", NULL);
    check("firefox_content_processes_are_sandboxed", judged > 0 && unfiltered == 0, d);
    free(d);
    free(s);

    machine_cmdf(&m, "screendump %s/build/wltest-firefox.ppm", src_dir());
    machine_stop(&m);
    remove_tree(tmp);
    free(tmp), free(abs), free(img);
}

int main(int argc, char **argv)
{
    tool_name = "wltest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: wltest KERNEL INITRD [firefox.tar.xz]");
    kernel = argv[1], initrd = argv[2];
    glyphs = load_tree_glyphs();
    main_phase();
    clipboard_phase();
    robust_phase();
    gtk_phase();
    struct stat st;
    if (argc > 3 && stat(argv[3], &st) == 0 && S_ISREG(st.st_mode)) firefox_phase(argv[3]);
    printf("wltest: %d개 중 %d개 통과, %d개 실패\n", checks_total, checks_total - checks_bad, checks_bad);
    return checks_bad ? 1 : 0;
}

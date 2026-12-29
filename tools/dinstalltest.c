/*
 * dinstalltest: the installer app (user/win/dinstall.c) used the way a
 * person would (make check-dinstall).
 *
 *   dinstalltest KERNEL INITRD DIR FONT.hex...
 *
 * DIR holds the NVMe disk and the USB stick that `installtest
 * --make-images DIR` makes (tools/installtest.c: an ESP with Windows' and
 * GRUB's files, Microsoft reserved, NTFS, ext4, swap, free space; the
 * stick as make disk writes it, its root a DittoFS).  The app installs
 * onto a copy, DIR/nvme-app.img, which `installtest --check-app DIR` then
 * checks on the host and boots.
 *
 * Ditto runs from the stick (QEMU's xHCI and usb-storage, root /dev/sda2),
 * the NVMe disk beside it; the window system on the screen:
 *
 *   - init marked it as live (/run/ditto/live-usb); the launcher shows the
 *     "Ditto 설치" tile, and does not when told it is not live
 *     (DWIN_LIVE_USB=0); the tile starts the app
 *   - the disks: the stick greyed out and not selectable; in mode (b) the
 *     ESP, the ext4 and the swap partitions greyed out, clicking them
 *     selects nothing and says why, the NTFS partition selectable
 *   - the plan: one field per confirmation; a wrong name typed keeps the
 *     Install button disabled, the right one enables it
 *   - the Windows Boot Manager screen: its own confirmation, disabled until
 *     typed (nothing run)
 *   - the install, mode (b) in place of nvme0n1p3: the steps show, the
 *     result says it finished and, without UEFI variables (-kernel), how
 *     to add the boot entry by hand
 *
 * The app tells where each control is and its state (DINSTALL_DEBUG), so
 * the clicks do not depend on its layout.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static struct machine m;
static struct glyphs *glyphs;
static int WX = 60, WY = 60;            /* where the app's picture starts on the screen */

/* ---- the app's map of its controls ---- */

static int count_of(const char *what)
{
    char *s = machine_serial(&m);
    int n = 0;
    for (char *p = s; (p = strstr(p, what)); p++) n++;
    free(s);
    return n;
}

static int frames_seen(void) { return count_of("dinstall: drawn"); }

static bool wait_frame(int frames, double timeout)
{
    double end = now() + timeout;
    while (now() < end) {
        if (frames_seen() > frames) return true;
        sleep_s(0.2);
    }
    return false;
}

static bool wait_serial(const char *what, int before, double timeout)
{
    double end = now() + timeout;
    while (now() < end) {
        if (count_of(what) > before) return true;
        sleep_s(0.3);
    }
    return false;
}

/* The last whole frame's text (from "draw" to "drawn"), malloc'd. */
static char *last_frame(void)
{
    char *s = machine_serial(&m);
    char *end = NULL, *start = NULL;
    for (char *p = s; (p = strstr(p, "dinstall: drawn")); p++) end = p;
    if (!end) { free(s); return xstrdup(""); }
    for (char *p = s; (p = strstr(p, "dinstall: draw ")) && p < end; p++) start = p;
    char *nl = strchr(end, '\n');
    char *r = xstrndup(start ? start : s, (size_t)((nl ? nl : end + strlen(end)) - (start ? start : s)));
    free(s);
    return r;
}

static bool frame_has(const char *what)
{
    char *f = last_frame();
    bool ok = strstr(f, what) != NULL;
    free(f);
    return ok;
}

/* A control's box and state (on, off, sel). */
static bool control(const char *name, int *x, int *y, int *w, int *h, char *state)
{
    char *f = last_frame();
    char *want = xasprintf("dinstall: at %s ", name);
    char *p = strstr(f, want);
    char st[8] = "";
    bool ok = p && sscanf(p + strlen(want), "%d %d %d %d %7s", x, y, w, h, st) == 5;
    if (state) strcpy(state, st);
    free(want);
    free(f);
    return ok;
}

static char *state_of(const char *name)
{
    int x, y, w, h;
    char st[8];
    return xstrdup(control(name, &x, &y, &w, &h, st) ? st : "(none)");
}

static char *status_text(void)
{
    char *f = last_frame();
    char *p = strstr(f, "dinstall: drawn ");
    char *r = xstrdup(p ? p + 16 : "");
    char *nl = strchr(r, '\n');
    if (nl) *nl = 0;
    free(f);
    return r;
}

static bool click(const char *name)
{
    int x, y, w, h;
    if (!control(name, &x, &y, &w, &h, NULL)) {
        printf("         | (no control %s on the screen)\n", name);
        return false;
    }
    int n = frames_seen();
    pointer_click(&m, WX + x + w / 2, WY + y + h / 2, 1);
    return wait_frame(n, 20);
}

/* Type into a confirmation field (all it held replaced). */
static bool type_field(const char *name, const char *text)
{
    if (!click(name)) return false;
    machine_press(&m, "ctrl-a");
    int n = frames_seen();
    machine_type(&m, text);
    bool ok = wait_frame(n, 10);
    sleep_s(1);
    return ok;
}

/* ---- the console ---- */

static bool wait_prompt(double timeout)
{
    struct lines l = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, timeout);
    bool ok = lines_any_prefix(&l, PROMPT);
    lines_free(&l);
    return ok;
}

static char *console(const char *cmd)
{
    machine_type(&m, "clear\n");
    sleep_s(0.4);
    char *line = xasprintf("%s; echo done-\n", cmd);
    machine_type(&m, line);
    free(line);
    struct lines l = machine_wait_for(&m, glyphs, pred_line, "done-", 30);
    struct buf b = {0};
    for (size_t i = 0; i < l.n; i++) {
        if (!strcmp(l.v[i], "done-")) break;
        if (strstr(l.v[i], "; echo done-")) continue;
        buf_adds(&b, l.v[i]);
        buf_addc(&b, '\n');
    }
    buf_addc(&b, 0);
    lines_free(&l);
    return (char *)b.data;
}

/* Open the launcher; the tiles it shows ("dwin: tiles a|b|c"), malloc'd. */
static char *launcher_tiles(void)
{
    int before = count_of("dwin: tiles");
    bool open = false;
    for (int i = 0; i < 10 && !open; i++) {     /* until dwin is up */
        pointer_click(&m, START_X, START_Y, 1);
        open = wait_serial("dwin: tiles", before, 3);
    }
    if (!open) return xstrdup("");
    sleep_s(0.5);
    char *s = machine_serial(&m), *last = NULL;
    for (char *p = s; (p = strstr(p, "dwin: tiles")); p++) last = p;
    char *r = xstrdup(last + 11);
    r[strcspn(r, "\r\n")] = 0;
    free(s);
    return r;
}

static int tile_index(const char *tiles, const char *name)
{
    int k = 0;
    for (const char *p = tiles; *p == ' ' || *p == '|';) {
        p++;
        size_t l = strcspn(p, "|");
        if (l == strlen(name) && !strncmp(p, name, l)) return k;
        p += l;
        k++;
    }
    return -1;
}

static bool wait_exit(double timeout)
{
    double end = now() + timeout;
    while (now() < end) {
        int st;
        if (waitpid(m.pid, &st, WNOHANG) == m.pid) { m.pid = 0; return true; }
        sleep_s(0.3);
    }
    return false;
}

int main(int argc, char **argv)
{
    tool_name = "dinstalltest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 5) {
        fprintf(stderr, "dinstalltest KERNEL INITRD DIR FONT.hex...\n");
        return 2;
    }
    const char *kernel = argv[1], *initrd = argv[2], *dir = argv[3];
    glyphs = load_glyphs(argv + 4, argc - 4);
    char *tmp = make_temp_dir("dinstalltest.");
    char *nv = xasprintf("%s/nvme.img", dir), *app = xasprintf("%s/nvme-app.img", dir), *usb = xasprintf("%s/usb.img", dir);
    char *const cp[] = { "cp", "--sparse=always", nv, app, NULL };
    if (run_prog(cp, NULL, ERR_KEEP) != 0) die("cp %s %s failed", nv, app);
    char *u = xasprintf("file=%s,if=none,id=stick,format=raw", usb);
    char *n = xasprintf("file=%s,if=none,id=nv,format=raw", app);
    const char *extra[] = { "-append", "ditto.root=/dev/sda2", "-drive", u, "-drive", n,
                            "-device", "qemu-xhci,id=xhci", "-device", "usb-storage,bus=xhci.0,drive=stick",
                            "-device", "nvme,drive=nv,serial=DITTO0001", "-net", "none", NULL };
    struct machine_opts o = { .mem = "1536M", .extra = extra };
    machine_start(&m, kernel, initrd, tmp, &o);

    check("boots_from_the_stick", wait_prompt(150), "");
    char *c = console("cat /run/ditto/live-usb");
    check("init_marks_live", strstr(c, "/dev/sda2") != NULL, c);
    free(c);

    /* not live: no tile */
    machine_type(&m, "DWIN_LIVE_USB=0 DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 dwin\n");
    sleep_s(5);
    char *t = launcher_tiles();
    check("no_tile_when_not_live", t[0] && tile_index(t, "Ditto 설치") < 0 && tile_index(t, "설정") >= 0, t);
    free(t);
    machine_press(&m, "esc");
    sleep_s(0.5);
    machine_press(&m, "ctrl-alt-backspace");
    check("back_at_the_console", wait_prompt(20), "");

    /* live (init's mark): the tile, and it starts the app */
    machine_type(&m, "DWIN_USER=root DWIN_DEBUG=/dev/ttyS0 DINSTALL_DEBUG=/dev/ttyS0 dwin\n");
    sleep_s(5);
    t = launcher_tiles();
    int k = tile_index(t, "Ditto 설치");
    check("tile_when_live", k >= 0, t);
    free(t);
    int f0 = frames_seen();
    if (k >= 0) pointer_click(&m, tile_x(k), tile_y(k), 1);
    bool opened = wait_frame(f0, 40) && count_of("dwin: launch /bin/dinstall") > 0;
    check("tile_starts_the_app", opened, "");
    if (!opened) {
        char *s = machine_serial(&m);
        printf("%s\n", last_lines(s, 30));
        return 1;
    }
    sleep_s(1);

    /* the disks: the stick refused */
    char *st = state_of("disk:sda");
    check("stick_greyed_out", !strcmp(st, "off"), st);
    free(st);
    st = state_of("disk:nvme0n1");
    check("nvme_selectable", !strcmp(st, "on"), st);
    free(st);
    check("app_says_live", frame_has("state live=1 "), "");
    click("disk:sda");
    char *s = status_text();
    check("stick_click_says_why", frame_has("disk=- ") && strstr(s, "Ditto가 켜진 디스크"), s);
    free(s);

    /* mode (b): the refused partitions */
    click("mode:replace");
    static const char *const refused[] = { "row:nvme0n1p1", "row:nvme0n1p4", "row:nvme0n1p5" };
    bool all_off = true;
    struct buf why = {0};
    for (int i = 0; i < 3; i++) {
        st = state_of(refused[i]);
        all_off &= !strcmp(st, "off");
        buf_adds(&why, refused[i]), buf_adds(&why, "="), buf_adds(&why, st), buf_adds(&why, " ");
        free(st);
    }
    buf_addc(&why, 0);
    check("refused_partitions_greyed_out", all_off, (char *)why.data);
    click("row:nvme0n1p4");
    s = status_text();
    st = state_of("row:nvme0n1p4");
    char *nx = state_of("next");
    check("ext4_not_selectable", !strcmp(st, "off") && !strcmp(nx, "off") && strstr(s, "리눅스 파티션은 지우지 않습니다"), s);
    free(s), free(st), free(nx);
    click("row:nvme0n1p1");
    s = status_text();
    nx = state_of("next");
    check("esp_not_selectable", !strcmp(nx, "off") && strstr(s, "EFI 시스템 파티션은 지우지 않습니다"), s);
    free(s), free(nx);
    click("row:nvme0n1p3");
    st = state_of("row:nvme0n1p3");
    nx = state_of("next");
    check("ntfs_selectable", !strcmp(st, "sel") && strcmp(nx, "off") && frame_has("disk=nvme0n1 "), st);
    free(st), free(nx);

    /* the plan: a wrong name keeps Install disabled */
    click("next");
    check("plan_shown", frame_has("dinstall: draw plan") && frame_has("confirms=1"), status_text());
    st = state_of("install");
    check("install_disabled_at_first", !strcmp(st, "off"), st);
    free(st);
    type_field("confirm:0", "nvme0n1p2");
    st = state_of("install");
    check("wrong_name_keeps_install_disabled", !strcmp(st, "off"), st);
    free(st);
    type_field("confirm:0", "nvme0n1p");
    st = state_of("install");
    check("part_of_the_name_keeps_it_disabled", !strcmp(st, "off"), st);
    free(st);
    click("install");
    check("disabled_install_does_nothing", frame_has("dinstall: draw plan"), "");

    /* the Windows Boot Manager's own screen and confirmation (not run) */
    click("back");
    click("winboot");
    click("disk:nvme0n1");
    click("winboot-next");
    check("winboot_plan_shown", frame_has("dinstall: draw plan") && frame_has("mode=winboot") && frame_has("confirms=1"), status_text());
    type_field("confirm:0", "no");
    st = state_of("install");
    check("winboot_wrong_word_disabled", !strcmp(st, "off"), st);
    free(st);
    click("back");
    click("back");

    /* the install, mode (b) in place of nvme0n1p3 */
    click("mode:replace");
    click("row:nvme0n1p3");
    click("next");
    type_field("confirm:0", "nvme0n1p3");
    st = state_of("install");
    check("right_name_enables_install", !strcmp(st, "on"), st);
    free(st);
    int before = count_of("result=ok");
    click("install");
    bool done = wait_serial("result=ok", before, 900) || wait_serial("result=fail", 0, 1);
    char *f = last_frame();
    check("install_finishes", done && strstr(f, "result=ok") && strstr(f, "step=5"), last_lines(f, 6));
    check("result_says_how_to_add_the_entry", strstr(f, "manual=1") != NULL, "");
    free(f);
    char *ser = machine_serial(&m);
    check("progress_shown", strstr(ser, "draw run") && strstr(ser, "step=3"), "");
    free(ser);
    click("close");
    sleep_s(1);
    machine_press(&m, "ctrl-alt-backspace");
    check("back_at_the_console_after", wait_prompt(30), "");
    machine_type(&m, "sync; poweroff\n");
    check("powers_off", wait_exit(90), "");
    if (m.pid) machine_stop(&m);
    printf("dinstalltest: %d of %d checks passed\n", checks_total - checks_bad, checks_total);
    if (!checks_bad) remove_tree(tmp);
    return checks_bad ? 1 : 0;
}

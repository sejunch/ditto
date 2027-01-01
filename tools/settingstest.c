/*
 * settingstest: the Settings app (user/win/dsettings.c) used the way a
 * person would, then the machine started again to see what stayed.
 *
 *   settingstest build/ditto.bin build/settings-test.cpio FONT.hex...
 *
 * The image is Ditto's with an /etc/rc that keeps /etc and /root on a
 * disk that outlives the machine (tools/settings-rc.sh), as they are when
 * the root is on the disk.  First boot: in the window system, the app
 * changes the theme, the accent colour, the night light, the wallpaper,
 * the clock, the time zone, the computer's name, a fixed IP address with
 * its gateway and DNS, the volume, the mouse, the login shell, a new user
 * with a password (typed in a dialog, its name in Hangul), the language,
 * what the power button does, the start menu's order and the screen's
 * resolution; a search finds a setting by a Korean word.  Each is checked
 * where it shows: the screen's pixels and size, the console (hostname,
 * ifconfig, /proc/ditto, /etc/passwd and /etc/shadow).  Then QEMU's power
 * button (ACPI) restarts the machine, and the second boot checks that all
 * of it is still set and in effect.
 *
 * The app tells where each control is (DSETTINGS_DEBUG), so the clicks
 * do not depend on its layout.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static struct machine m;
static struct glyphs *glyphs;
static const char *kernel_path, *initrd_path;
static char *tmp, *keep;
static const char *prompt = PROMPT;
static int WX = 60, WY = 60;            /* where the app's picture starts on the screen */

/* ---- the app's map of its controls ---- */

static int frames_seen(void)
{
    char *s = machine_serial(&m);
    int n = 0;
    for (char *p = s; (p = strstr(p, "dsettings: drawn")); p++) n++;
    free(s);
    return n;
}

/* Wait for the app to draw again (after frames). */
static bool wait_frame(int frames, double timeout)
{
    double end = now() + timeout;
    while (now() < end) {
        if (frames_seen() > frames) return true;
        sleep_s(0.2);
    }
    return false;
}

/* The last whole frame's text (from "draw" to "drawn"), malloc'd. */
static char *last_frame(void)
{
    char *s = machine_serial(&m);
    char *end = NULL, *start = NULL;
    for (char *p = s; (p = strstr(p, "dsettings: drawn")); p++) end = p;
    if (!end) { free(s); return xstrdup(""); }
    for (char *p = s; (p = strstr(p, "dsettings: draw ")) && p < end; p++) start = p;
    char *nl = strchr(end, '\n');
    char *r = xstrndup(start ? start : s, (size_t)((nl ? nl : end + strlen(end)) - (start ? start : s)));
    free(s);
    return r;
}

static bool control(const char *name, int *x, int *y, int *w, int *h)
{
    char *f = last_frame();
    char *want = xasprintf("dsettings: at %s ", name);
    char *p = strstr(f, want);
    bool ok = p && sscanf(p + strlen(want), "%d %d %d %d", x, y, w, h) == 4;
    free(want);
    free(f);
    return ok;
}

/* The status line the app showed last. */
static char *status_text(void)
{
    char *f = last_frame();
    char *p = strstr(f, "dsettings: drawn ");
    char *r = xstrdup(p ? p + 17 : "");
    char *nl = strchr(r, '\n');
    if (nl) *nl = 0;
    free(f);
    return r;
}

/* Click a control (at fx, fy of its box), then wait for the new picture. */
static bool click_at(const char *name, double fx, double fy)
{
    int x, y, w, h;
    if (!control(name, &x, &y, &w, &h)) {
        printf("         | (no control %s on the screen)\n", name);
        return false;
    }
    int n = frames_seen();
    pointer_click(&m, WX + x + (int)(w * fx), WY + y + (int)(h * fy), 1);
    return wait_frame(n, 10);
}

static bool click(const char *name) { return click_at(name, 0.5, 0.5); }

/* Pick a choice from a setting's list. */
static bool choose(const char *key, const char *value)
{
    if (!click(key)) return false;
    char *item = xasprintf("item:%s", value);
    bool ok = click(item);
    free(item);
    return ok;
}

/* Type into a text setting and press Enter. */
static bool type_into(const char *key, const char *text)
{
    if (!click(key)) return false;
    int n = frames_seen();
    machine_press(&m, "ctrl-a");
    machine_type(&m, text);
    char *before = status_text();
    machine_type(&m, "\n");
    /* kept when the status line says so (a frame for each key comes first) */
    bool ok = wait_frame(n, 10);
    for (double end = now() + 10; ok && now() < end; sleep_s(0.2)) {
        char *s = status_text();
        bool changed = strcmp(s, before) != 0;
        free(s);
        if (changed) break;
    }
    free(before);
    return ok;
}

/* ---- the screen ---- */

static struct image shot;

static const struct image *screen(void)
{
    free_image(&shot);
    if (!machine_pixels(&m, &shot, 0)) memset(&shot, 0, sizeof shot);
    return &shot;
}

/* Text drawn at x, y (cols cells), read against the font. */
static char *text_at(int x, int y, int cols)
{
    screen();
    int cw = cols * CELL_W;
    struct image crop = {cw, CELL_H, xcalloc((size_t)cw * CELL_H, 3), NULL};
    crop.mem = crop.rgb;
    for (int j = 0; j < CELL_H; j++)
        for (int i = 0; i < cw; i++) {
            struct rgb c = pixel(&shot, x + i, y + j);
            uint8_t *p = crop.rgb + ((size_t)j * cw + i) * 3;
            p[0] = c.r, p[1] = c.g, p[2] = c.b;
        }
    struct lines l = screen_text_image(&crop, glyphs);
    char *r = xstrdup(l.n ? l.v[0] : "");
    lines_free(&l);
    free_image(&crop);
    return r;
}


/* SETTINGS_SNAP=dir: pictures of some steps (PNG), for a person to see. */
static void snap(const char *name)
{
    const char *out = getenv("SETTINGS_SNAP");
    if (!out || !*out) return;
    mkdir(out, 0755);
    screen();
    char *p = xasprintf("%s/%s.png", out, name);
    write_png(p, shot.w, shot.h, shot.rgb);
    free(p);
}
static bool wait_size(int w, int h, double timeout)
{
    double end = now() + timeout;
    while (now() < end) {
        screen();
        if (shot.w == w && shot.h == h) return true;
        sleep_s(0.3);
    }
    return false;
}

/* ---- the console ---- */

/* Run a command on the console; its output's lines (the screen's, from
   the command on), until "done-" shows. */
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

static void check_console(const char *name, const char *cmd, const char *want)
{
    char *out = console(cmd);
    check(name, strstr(out, want) != NULL, out);
    free(out);
}

static bool wait_prompt(double timeout)
{
    struct lines l = machine_wait_for(&m, glyphs, pred_prefix, prompt, timeout);
    bool ok = lines_any_prefix(&l, prompt);
    lines_free(&l);
    return ok;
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

static void boot(void)
{
    static const char *extra[32];
    int n = 0;
    char *drive = xasprintf("file=%s,if=none,id=keep,format=raw", keep);
    extra[n++] = "-drive", extra[n++] = drive;
    extra[n++] = "-device", extra[n++] = "ahci,id=ahci";
    extra[n++] = "-device", extra[n++] = "ide-hd,drive=keep,bus=ahci.0";
    extra[n++] = "-netdev", extra[n++] = "user,id=n0";
    extra[n++] = "-device", extra[n++] = "virtio-net-pci,netdev=n0";
    extra[n++] = "-audiodev", extra[n++] = "none,id=snd0";
    extra[n++] = "-device", extra[n++] = "AC97,audiodev=snd0";
    extra[n] = NULL;
    struct machine_opts o = {.extra = extra};
    machine_start(&m, kernel_path, initrd_path, tmp, &o);
}

static bool start_app(const char *args)
{
    int n = frames_seen();
    char *c = xasprintf("DWIN_USER=root DSETTINGS_DEBUG=/dev/ttyS0 DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dsettings%s\n", args);
    machine_type(&m, c);
    free(c);
    return wait_frame(n, 40);
}

static bool is_light(struct rgb c) { return rgb_min(c) > 200; }

int main(int argc, char **argv)
{
    tool_name = "settingstest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) {
        fprintf(stderr, "settingstest build/ditto.bin build/settings-test.cpio FONT.hex...\n");
        return 2;
    }
    kernel_path = argv[1];
    initrd_path = argv[2];
    glyphs = load_glyphs(argv + 3, argc - 3);
    tmp = make_temp_dir("settingstest.");
    keep = xasprintf("%s/keep.img", tmp);
    char *mkfs = xasprintf("%s/mkfs.dittofs", env_or("DITTO_TOOLS", "build/host"));
    char *const mk[] = { mkfs, "-q", keep, "64M", NULL };
    if (run_prog(mk, NULL, ERR_NULL) != 0) die("mkfs.dittofs %s failed", keep);

    /* ================= the first boot ================= */
    boot();
    check("first_boot_prompt", wait_prompt(90), "");
    check_console("etc_is_on_the_disk", "grep -c /etc /proc/mounts", "1");
    char *ser;

    check("settings_app_opens", start_app(""), "");
    int x, y, w, h;
    check("categories_shown", control("cat:display", &x, &y, &w, &h) && control("cat:system", &x, &y, &w, &h), "");
    snap("display");

    /* the theme: the window frames go light */
    bool ok = choose("display.theme", "light");
    sleep_s(1);
    struct rgb title = pixel(screen(), WX + 300, WY - 16);
    check("theme_light_frames", ok && is_light(title), rgb_str(title));

    /* the accent: the start button turns green */
    ok = choose("display.accent", "green");
    sleep_s(1);
    struct rgb start = pixel(screen(), START_X - 12, START_Y - 12);
    check("accent_green_start_button", ok && start.g > start.r + 40 && start.g > start.b, rgb_str(start));

    /* the night light takes blue out of white, and gives it back */
    struct rgb white0 = pixel(screen(), WX + 100, WY + 585);
    ok = choose("display.night_light", "on");
    sleep_s(1);
    struct rgb warm = pixel(screen(), WX + 100, WY + 585);
    ok &= choose("display.night_light", "off");
    sleep_s(1);
    struct rgb white1 = pixel(screen(), WX + 100, WY + 585);
    char *d = xasprintf("%s -> %s -> %s", rgb_str(white0), rgb_str(warm), rgb_str(white1));
    check("night_light_warms_the_screen", ok && warm.b + 30 < white0.b && warm.r >= white0.r - 2 && near(white1, white0, 2), d);
    free(d);

    /* a one-colour wallpaper, its colour typed */
    ok = choose("display.wallpaper", "color") && type_into("display.wallpaper_color", "#204060");
    sleep_s(1.5);
    struct rgb wp = pixel(screen(), 1010, 20);
    check("wallpaper_colour", ok && near(wp, (struct rgb){0x20, 0x40, 0x60}, 3), rgb_str(wp));

    /* the clock: 24 hours */
    ok = click("cat:time") && click("time.24h");
    sleep_s(1.5);
    char *c5 = text_at(1024 - 40 - 16, 768 - BAR_H + 14, 5), *c4 = text_at(1024 - 32 - 16, 768 - BAR_H + 14, 4);
    snap("time");
    bool h24 = (strlen(c5) == 5 && c5[2] == ':') || (strlen(c4) == 4 && c4[1] == ':');
    d = xasprintf("'%s' / '%s'", c5, c4);
    check("clock_24_hours", ok && h24, d);
    free(d), free(c5), free(c4);
    ok = choose("time.zone", "Asia/Tokyo");
    check("time_zone_chosen", ok, status_text());

    /* the network: name, a fixed address, its gateway and DNS */
    ok = click("cat:network") && type_into("net.hostname", "testbox");
    check("hostname_set", ok, status_text());
    prompt = "root@testbox:~#";                 /* at once: the shell asks every time */
    ok = choose("net.method", "static") && type_into("net.address", "10.0.2.77/24") &&
         type_into("net.gateway", "10.0.2.2") && type_into("net.dns", "10.0.2.3");
    check("static_address_set", ok, status_text());
    snap("network");

    /* the volume at 40 */
    ok = click("cat:sound") && control("sound.volume", &x, &y, &w, &h);
    if (ok) {
        int n = frames_seen();
        int track = w - 78;
        pointer_click(&m, WX + x + 8 + track * 40 / 100, WY + y + h / 2, 1);
        ok = wait_frame(n, 10);
    }
    check("volume_slider", ok, status_text());

    /* the login shell and a new user, the name shown in Hangul */
    ok = click("cat:users") && choose("user.shell", "/bin/dsh");
    check("login_shell_chosen", ok, status_text());
    ok = click("user-add");
    if (ok) {
        int n = frames_seen();
        machine_type(&m, "sejun");
        machine_press(&m, "tab");
        machine_press(&m, "alt_r");
        machine_type(&m, "cjstpwns");
        machine_press(&m, "alt_r");
        sleep_s(0.5);
        snap("dialog");
        machine_press(&m, "tab");
        machine_type(&m, "pw1234\n");
        ok = wait_frame(n, 10);
        sleep_s(1);
    }
    char *st = status_text();
    check("user_added_in_a_dialog", ok && strstr(st, "sejun 사용자를 만들었습니다"), st);
    free(st);
    /* and made an administrator (the wheel group) */
    ok = click("user:sejun") && click("user-admin");
    st = status_text();
    check("user_made_an_administrator", ok && strstr(st, "sejun: 관리자입니다"), st);
    free(st);

    /* language, the power button, the start menu */
    ok = click("cat:language") && choose("lang.locale", "en_US.UTF-8");
    check("language_chosen", ok, status_text());
    ok = click("cat:power") && choose("power.button", "reboot");
    check("power_button_chosen", ok, status_text());
    ok = click("cat:apps") && click("app-hide:시계");
    if (ok && click("launcher.pinned")) {
        int n = frames_seen();
        machine_press(&m, "ctrl-a");
        machine_press(&m, "alt_r");
        machine_type(&m, "tjfwjd");
        machine_press(&m, "alt_r");
        machine_type(&m, "\n");
        ok = wait_frame(n, 10);
    }
    check("start_menu_order", ok, status_text());

    /* a search in Hangul: 다크 finds the theme */
    ok = click("search");
    if (ok) {
        int n = frames_seen();
        machine_press(&m, "alt_r");
        machine_type(&m, "ekzm");
        machine_press(&m, "alt_r");
        ok = wait_frame(n, 10);
        sleep_s(0.5);
    }
    snap("search");
    char *f = last_frame();
    check("search_finds_the_theme", ok && strstr(f, "at display.theme ") && !strstr(f, "at net.hostname "), "");
    free(f);
    machine_press(&m, "esc");
    sleep_s(0.5);

    /* the update page: what ditto update's status file says (the rc left
       it half way through a download), a button refused while nothing
       waits, and "새 판 찾기" running the command, which fails here (the
       root is in memory) and says why */
    ok = click("cat:update");
    f = last_frame();
    check("update_page_shows_the_version_and_the_download",
          ok && has(f, "value update.current 커밋") && has(f, "value update.state 받는 중 42% (Ditto test)") &&
              has(f, "value update.source http://10.0.2.2:8790/") && has(f, "at update.install ") &&
              has(f, "at update.reboot "),
          f);
    free(f);
    ok = click("update.later");
    check("update_later_with_nothing_waiting", ok && has(status_text(), "기다리는 새 판이 없습니다"), status_text());
    ok = click("update.find");
    bool failed = false;
    for (int i = 0; ok && i < 40 && !failed; i++) {
        f = last_frame();
        failed = has(f, "value update.state 실패했습니다") && has(f, "value update.error Ditto가 디스크에서 켜지지 않았습니다");
        free(f);
        if (!failed) sleep_s(0.5);
    }
    f = last_frame();
    check("update_find_runs_ditto_update_and_shows_its_error", ok && failed, f);
    free(f);

    /* the resolution, last: the screen becomes 1280 x 800 */
    ok = click("cat:display") && choose("display.resolution", "1280x800");
    check("resolution_1280x800", ok && wait_size(1280, 800, 10), xasprintf("%dx%d", shot.w, shot.h));

    /* the mouse, last of all (the pointer is faster after): the wheel the
       other way, faster */
    ok = click("cat:input") && click("input.natural_scroll") && click_at("input.pointer_speed", 0.62, 0.5);
    check("mouse_settings", ok, status_text());

    machine_press(&m, "ctrl-alt-backspace");
    check("back_at_the_console", wait_prompt(20), "");

    check_console("hostname_now", "hostname", "testbox");
    check_console("address_now", "ifconfig eth0", "10.0.2.77");
    check_console("route_now", "route -n", "10.0.2.2");
    check_console("dns_now", "cat /etc/resolv.conf", "nameserver 10.0.2.3");
    check_console("volume_now", "grep volume /proc/ditto/sound", "volume: 40/40");
    /* the console's shell keeps the zone it logged in with: the file now,
       the zone itself after the restart */
    check_console("time_zone_now", "ls -l /etc/localtime; cat /etc/timezone", "zoneinfo/Asia/Tokyo");
    check_console("power_button_now", "cat /proc/ditto/power_button", "reboot");
    check_console("shell_in_passwd", "grep ^root: /etc/passwd", ":/bin/dsh");
    check_console("password_hashed", "grep -c sejun:.6. /etc/shadow; grep -c pw1234 /etc/shadow", "1\n0");
    check_console("administrator_in_wheel", "grep ^wheel: /etc/group", "sejun");
    check_console("settings_command_agrees", "settings get display.theme; settings get input.natural_scroll", "light\non");

    /* QEMU's power button: ACPI, and init restarts as Settings says */
    machine_cmd(&m, "system_powerdown");
    bool gone = wait_exit(60);
    ser = machine_serial(&m);
    check("power_button_restarts", gone && strstr(ser, "acpi: 전원 단추 (다시 시작)"), last_lines(ser, 8));
    free(ser);
    if (!gone) machine_stop(&m);

    /* ================= the second boot ================= */
    boot();
    check("second_boot_prompt_has_the_name", wait_prompt(90), "");
    check_console("language_kept", "echo $LANG", "en_US.UTF-8");
    check_console("address_kept", "ifconfig eth0", "10.0.2.77");
    check_console("dns_kept", "cat /etc/resolv.conf", "nameserver 10.0.2.3");
    check_console("volume_kept", "grep volume /proc/ditto/sound", "volume: 40/40");
    check_console("time_zone_kept", "date +%Z", "JST");
    check_console("power_button_kept", "cat /proc/ditto/power_button", "reboot");
    check_console("user_kept", "settings user list", "sejun");
    check_console("shell_kept", "echo $SHELL", "/bin/dsh");
    check_console("mouse_kept", "settings get input.pointer_speed", "8");
    /* settings the kernel keeps: key repeat, system call tracing, the clock */
    check_console("key_repeat_applied", "settings set input.repeat_delay 250 && settings set input.repeat_rate 10 && echo applied",
                  "applied");
    check_console("strace_from_settings",
                  "settings set dev.strace_programs nothing-here && settings set dev.strace some && cat /proc/ditto/strace && "
                  "settings set dev.strace off && cat /proc/ditto/strace",
                  "nothing-here\noff");
    check_console("clock_set_by_hand", "settings set time.ntp off && settings set time.set '2030-01-02 03:04' && date +%Y",
                  "2030");
    /* as an ordinary user: settings is setuid root and lets an administrator
       in with their own password; the user's own password is their own */
    machine_type(&m, "login -f sejun\n");
    sleep_s(2);
    check_console("user_session", "echo $USER $HOME", "sejun /home/sejun");
    check_console("user_reads_settings", "settings get power.button", "reboot");
    check_console("wrong_password_refused",
                  "echo wrong | settings --password-stdin set sound.volume 30; echo rc=$?", "rc=3");
    check_console("administrator_with_password",
                  "echo pw1234 | settings --password-stdin set sound.volume 30; echo rc=$?; settings get sound.volume",
                  "rc=0\n30");
    check_console("environment_not_trusted",
                  "echo pw1234 | SETTINGS_ROOT=/tmp settings --password-stdin set sound.volume 35; settings get sound.volume",
                  "35");
    check_console("own_password_changed",
                  "printf 'pw1234\\nnew5678\\n' | settings --password-stdin user passwd sejun --stdin; echo rc=$?; "
                  "echo new5678 | settings --password-stdin auth --self; echo rc=$?",
                  "rc=0\nrc=0");
    machine_type(&m, "exit\n");
    check("back_to_root", wait_prompt(20), "");
    /* the pointer as fast as the test steers it best */
    check_console("set_from_the_command", "settings set input.pointer_speed 5 && settings get input.pointer_speed", "5");

    check("app_opens_again", start_app("") && click("cat:users"), "");
    check("screen_mode_kept", wait_size(1280, 800, 10), xasprintf("%dx%d", shot.w, shot.h));
    title = pixel(screen(), WX + 300, WY - 16);
    check("theme_kept", is_light(title), rgb_str(title));
    wp = pixel(screen(), 1260, 20);
    check("wallpaper_kept", near(wp, (struct rgb){0x20, 0x40, 0x60}, 3), rgb_str(wp));
    f = last_frame();
    snap("users");
    check("users_page_lists_the_new_user", strstr(f, "at user-add ") != NULL, "");
    free(f);
    /* the start menu: 설정 first (its tile's colour), the clock hidden */
    int lx = (1280 - 600) / 2, ly = (800 - BAR_H - 440) / 2;
    pointer_click(&m, START_X, 800 - BAR_H + 22, 1);
    sleep_s(1.5);
    struct rgb t0 = pixel(screen(), lx + 20 + 56, ly + 80 + 10 + 48);
    snap("launcher");
    check("pinned_app_first", near(t0, (struct rgb){0x64, 0x74, 0x8b}, 12), rgb_str(t0));
    machine_press(&m, "esc");
    machine_press(&m, "ctrl-alt-backspace");
    wait_prompt(20);
    machine_type(&m, "poweroff\n");
    check("powers_off", wait_exit(60), "");
    printf("settingstest: %d of %d checks passed\n", checks_total - checks_bad, checks_total);
    if (!checks_bad) remove_tree(tmp);
    return checks_bad ? 1 : 0;
}

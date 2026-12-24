/*
 * appimagetest: AppImages on Ditto as on a Linux desktop.
 *
 *   appimagetest KERNEL INITRD MBR LOADER FONT.hex...
 *
 * A Ditto disk (tools/mkrootfs.c) with Ubuntu's FUSE packages (FUSE_DEBS)
 * and, under /opt/appimagetest, AppImages of two kinds:
 *
 *   - real ones from GitHub releases (APPIMAGE_FILES, fetched by `make
 *     appimage-files`): Neovim 0.10.3, the old AppImageKit runtime (it
 *     loads libfuse.so.2), and Neovim 0.11.5, the static runtime (it calls
 *     fusermount3);
 *   - "hello" AppImages made here around those real runtimes: type 2 with
 *     the static runtime and with the old one (the runtime cut out of the
 *     Neovim file, a SquashFS image of an AppDir after it, tools/mksqfs.c),
 *     and type 1 with AppImageAssistant 6's runtime (its first 32 KiB) over
 *     the system area of an ISO 9660 image of the same AppDir
 *     (tools/mkiso.c --rock).  Their AppRun prints its arguments, $APPIMAGE
 *     and whether it runs from a FUSE mount, and leaves a mark in /tmp.
 *
 * The first boot (serial console) runs every case as the user (uid 1000):
 * ./App.AppImage from the downloads folder for each kind, the mount gone
 * when the app ends and when its runtime is killed, the fallback without
 * FUSE (--appimage-extract-and-run, and APPIMAGE_EXTRACT_AND_RUN as
 * `appimage run` sets it), `appimage info`, both Neovims' --version,
 * `pkg install ./hello.AppImage` (copied to ~/Applications, its .desktop
 * and icon in ~/.local/share, the launcher's list), pkg list, pkg remove,
 * and the launcher reading ~/.local/share/applications and Flatpak's
 * exports.  The second boot (with a screen, tools/screen.c) opens the
 * launcher, finds the integrated AppImage's tile by its name, starts it
 * from there, then opens another AppImage from the file manager and
 * answers its offer to integrate it.  The downloaded AppImages run only
 * inside Ditto, never on the build machine.  Skipped without the packages
 * or the runtimes.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ROOT_PROMPT "root@ditto ~#"

static const char APPRUN[] =
    "#!/bin/sh\n"
    "# the test AppImage's program (tools/appimagetest.c)\n"
    "HERE=$(dirname \"$(readlink -f \"$0\")\")\n"
    "[ \"$1\" = sleep ] && exec sleep 60\n"
    "printf hello; for a; do printf ' [%s]' \"$a\"; done; echo\n"
    "echo \"APPIMAGE=$APPIMAGE\"\n"
    "case \"$HERE\" in /tmp/.mount_*) echo from-fuse ;; *) echo \"from-elsewhere $HERE\" ;; esac\n"
    "cat \"$HERE/usr/share/hello/text\"\n"
    "echo \"ran:$*\" > /tmp/hello-ran-$(id -u)\n";

static const char DESKTOP[] =
    "[Desktop Entry]\n"
    "Type=Application\n"
    "Name=Hello AppImage\n"
    "Name[ko]=안녕 AppImage\n"
    "Comment=check-appimage's own AppImage\n"
    "Exec=hello %F\n"
    "Icon=hello\n"
    "Terminal=false\n"
    "Categories=Utility;\n"
    "Keywords=hello;greeting;\n"
    "X-AppImage-Version=1.0\n";

static const char SCRIPT[] =
    "#!/bin/sh\n"
    "# check-appimage's steps, run as root on the console (tools/appimagetest.c)\n"
    "U=$(getent passwd 1000 | cut -d: -f1)\n"
    "H=$(getent passwd 1000 | cut -d: -f6)\n"
    "D=/opt/appimagetest\n"
    "DL=$H/다운로드\n"
    "ok() { echo \"ok   appimage.$1\"; }\n"
    "no() { echo \"FAIL appimage.$1 $2\"; }\n"
    "check() { n=$1; shift; if eval \"$@\"; then ok $n; else no $n \"($*)\"; fi; }\n"
    "asuser() { timeout -k 5 ${T:-120} /usr/lib/ditto/bin/chroot --user=$U / /usr/bin/env -i HOME=$H USER=$U LANG=ko_KR.UTF-8 \\\n"
    "    PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin:/usr/lib/ditto/bin /bin/sh -c \"cd; $1\"; }\n"
    "nomount() { ! grep -q ' /tmp/.mount_' /proc/mounts; }\n"
    "# what is left when a mount stays: its processes and threads, then it goes (umount -l)\n"
    "diag() { echo \"--- left over:\"; grep ' /tmp/.mount_' /proc/mounts; ps -eo pid,ppid,stat,args | grep -v ' \\[' | tail -n 25;\n"
    "    for p in $(pgrep -f 'AppImage|AppRun'); do echo \"pid $p: $(ls -l /proc/$p/fd 2>/dev/null | grep -c pipe) pipes\"; cat /proc/$p/task/*/stat 2>/dev/null | cut -d' ' -f1-3; done;\n"
    "    for m in $(grep -o ' /tmp/.mount_[^ ]*' /proc/mounts); do umount -l $m; done; }\n"
    "unmounted() { waitfor nomount && return 0; diag; return 1; }\n"
    "waitfor() { i=0; while [ $i -lt 100 ]; do eval \"$1\" && return 0; sleep 0.1; i=$((i + 1)); done; return 1; }\n"
    "has() { grep -qF -- \"$2\" \"$1\"; }\n"
    "mkdir -p \"$DL\"; chown $U \"$DL\"\n"
    "for f in $D/*.AppImage; do asuser \"cp $f 다운로드/\"; done\n"
    "ls -l \"$DL\"\n"
    "\n"
    "# each kind, run the Linux way: chmod +x and start it\n"
    "for k in new old t1; do\n"
    "    [ -f \"$DL/hello-$k.AppImage\" ] || { echo \"appimage: no hello-$k (its runtime was not fetched)\"; continue; }\n"
    "    asuser \"chmod +x 다운로드/hello-$k.AppImage; 다운로드/hello-$k.AppImage a 'b c'\" > /tmp/run-$k.log 2>&1\n"
    "    check run_$k \"has /tmp/run-$k.log 'hello [a] [b c]' && has /tmp/run-$k.log from-fuse && has /tmp/run-$k.log 'hello-text-ok'\"\n"
    "    [ $k = t1 ] || check appimage_env_$k \"has /tmp/run-$k.log 'APPIMAGE=$DL/hello-$k.AppImage'\"\n"
    "    check unmounted_after_$k unmounted\n"
    "done\n"
    "\n"
    "# a killed runtime (the FUSE daemon): its mount goes with it\n"
    "if [ -f \"$DL/hello-new.AppImage\" ]; then\n"
    "    asuser '다운로드/hello-new.AppImage sleep > /dev/null 2>&1 &'\n"
    "    check mounted_while_running 'waitfor \"! nomount\"'\n"
    "    pkill -9 -f 'hello-new.AppImage sleep'\n"
    "    check killed_runtime_unmounts unmounted\n"
    "    pkill -f 'sleep 60'\n"
    "\n"
    "    # without FUSE: the runtime unpacks itself and runs from there\n"
    "    asuser \"다운로드/hello-new.AppImage --appimage-extract-and-run x\" > /tmp/xr-new.log 2>&1\n"
    "    check extract_and_run_new \"has /tmp/xr-new.log 'hello [x]' && has /tmp/xr-new.log from-elsewhere && nomount\"\n"
    "    asuser \"APPIMAGE_EXTRACT_AND_RUN=1 다운로드/hello-new.AppImage y\" > /tmp/xr-env.log 2>&1\n"
    "    check extract_and_run_by_env \"has /tmp/xr-env.log 'hello [y]' && has /tmp/xr-env.log from-elsewhere\"\n"
    "fi\n"
    "if [ -f \"$DL/hello-old.AppImage\" ]; then\n"
    "    asuser \"다운로드/hello-old.AppImage --appimage-extract-and-run z\" > /tmp/xr-old.log 2>&1\n"
    "    check extract_and_run_old \"has /tmp/xr-old.log 'hello [z]' && has /tmp/xr-old.log from-elsewhere\"\n"
    "fi\n"
    "\n"
    "# appimage run: a download without its execute bit\n"
    "if [ -f \"$DL/hello-new.AppImage\" ]; then\n"
    "    asuser 'cp 다운로드/hello-new.AppImage 다운로드/plain.AppImage; chmod -x 다운로드/plain.AppImage'\n"
    "    asuser 'appimage run 다운로드/plain.AppImage q' > /tmp/plain.log 2>&1\n"
    "    check appimage_run_gives_the_execute_bit \"has /tmp/plain.log 'hello [q]' && [ -x $DL/plain.AppImage ]\"\n"
    "    asuser 'appimage info 다운로드/hello-new.AppImage' > /tmp/info.log 2>&1\n"
    "    check appimage_info \"has /tmp/info.log '종류: 2형' && has /tmp/info.log '이름: 안녕 AppImage' && has /tmp/info.log '판: 1.0'\"\n"
    "    asuser 'rm 다운로드/plain.AppImage'\n"
    "fi\n"
    "if [ -f \"$DL/hello-t1.AppImage\" ]; then\n"
    "    asuser 'appimage info 다운로드/hello-t1.AppImage' > /tmp/info1.log 2>&1\n"
    "    check appimage_info_type_1 \"has /tmp/info1.log '종류: 1형' && has /tmp/info1.log '이름: 안녕 AppImage'\"\n"
    "fi\n"
    "\n"
    "# real AppImages\n"
    "for v in 0.10.3 0.11.5; do\n"
    "    [ -f \"$DL/nvim-$v.AppImage\" ] || { echo \"appimage: no nvim-$v (not fetched)\"; continue; }\n"
    "    asuser \"chmod +x 다운로드/nvim-$v.AppImage; 다운로드/nvim-$v.AppImage --version\" > /tmp/nvim-$v.log 2>&1\n"
    "    check nvim_${v}_runs \"head -n 1 /tmp/nvim-$v.log | grep -qx 'NVIM v$v'\"\n"
    "    asuser \"다운로드/nvim-$v.AppImage --headless -c 'lua io.write(vim.fn.has(\\\"nvim\\\"))' -c q\" > /tmp/nvim-$v-h.log 2>&1\n"
    "    check nvim_${v}_headless \"grep -q '^1' /tmp/nvim-$v-h.log\"\n"
    "    check nvim_${v}_unmounted unmounted\n"
    "done\n"
    "\n"
    "# integration: pkg install ./file, as the user and as root\n"
    "if [ -f \"$DL/hello-new.AppImage\" ]; then\n"
    "    asuser 'cd 다운로드 && pkg install -y ./hello-new.AppImage' > /tmp/pkg.log 2>&1\n"
    "    check pkg_install_integrates \"has /tmp/pkg.log '시작 메뉴에 넣었습니다: 안녕 AppImage'\"\n"
    "    check copied_to_applications \"[ -x $H/Applications/hello-new.AppImage ] && [ -f $DL/hello-new.AppImage ]\"\n"
    "    E=$(ls $H/.local/share/applications/appimagekit_*-hello.desktop 2>/dev/null | head -n 1)\n"
    "    check desktop_entry \"[ -n '$E' ] && has '$E' 'Exec=/usr/lib/ditto/bin/appimage run \\\"$H/Applications/hello-new.AppImage\\\" %F' && has '$E' 'X-AppImage-Path=$H/Applications/hello-new.AppImage'\"\n"
    "    check owned_by_the_user \"[ \\\"\\$(stat -c %U '$E')\\\" = $U ]\"\n"
    "    check icon \"ls $H/.local/share/icons/hicolor/32x32/apps/appimagekit_*_hello.png > /dev/null 2>&1\"\n"
    "    dwin --apps > /tmp/apps.log 2>&1\n"
    "    check launcher_lists_it \"has /tmp/apps.log '안녕 AppImage\t창: /usr/lib/ditto/bin/appimage run'\"\n"
    "    E2=$(grep -o '/usr/lib/ditto/bin/appimage run.*' /tmp/apps.log | head -n 1)\n"
    "    asuser \"$E2 from-tile\" > /tmp/tile.log 2>&1\n"
    "    check its_command_runs \"has /tmp/tile.log 'hello [from-tile]' && has /tmp/tile.log from-fuse\"\n"
    "    pkg list > /tmp/list.log 2>&1\n"
    "    check pkg_list_shows_it \"grep -q '^appimage 안녕 AppImage 1.0' /tmp/list.log\"\n"
    "    asuser 'appimage list' > /tmp/alist.log 2>&1\n"
    "    check appimage_list \"has /tmp/alist.log '안녕 AppImage'\"\n"
    "fi\n"
    "if [ -f \"$DL/hello-t1.AppImage\" ]; then\n"
    "    cp \"$DL/hello-t1.AppImage\" /root/t1.AppImage\n"
    "    pkg install -y /root/t1.AppImage > /tmp/pkg1.log 2>&1\n"
    "    check root_integrates_for_the_user \"has /tmp/pkg1.log '시작 메뉴에 넣었습니다' && [ -x $H/Applications/t1.AppImage ] && ls $H/.local/share/applications/appimagekit_*-hello.desktop | wc -l | grep -qx 2\"\n"
    "    pkg remove t1.AppImage > /tmp/rm1.log 2>&1\n"
    "    check pkg_remove \"has /tmp/rm1.log '지웠습니다' && [ ! -e $H/Applications/t1.AppImage ] && ls $H/.local/share/applications/appimagekit_*-hello.desktop | wc -l | grep -qx 1\"\n"
    "fi\n"
    "if [ -f \"$DL/hello-old.AppImage\" ]; then\n"
    "    asuser 'appimage integrate -y 다운로드/hello-old.AppImage' > /tmp/int-old.log 2>&1\n"
    "    check integrate_old_runtime \"has /tmp/int-old.log '시작 메뉴에 넣었습니다: 안녕 AppImage'\"\n"
    "    asuser 'pkg remove hello-old.AppImage' > /tmp/rm-old.log 2>&1\n"
    "    check pkg_remove_as_the_user \"has /tmp/rm-old.log '지웠습니다' && [ ! -e $H/Applications/hello-old.AppImage ]\"\n"
    "    check icons_go_too \"[ \\\"\\$(ls $H/.local/share/icons/hicolor/32x32/apps | wc -l)\\\" = 1 ]\"\n"
    "fi\n"
    "\n"
    "# the launcher: ~/.local/share/applications, Flatpak's exports, a user's entry hiding the system's\n"
    "A=$H/.local/share/applications\n"
    "asuser \"mkdir -p .local/share/applications .local/share/flatpak/exports/share/applications\"\n"
    "printf '[Desktop Entry]\\nType=Application\\nName=내 스크립트\\nExec=/bin/true\\n' > $A/mine.desktop\n"
    "mkdir -p /var/lib/flatpak/exports/share/applications /usr/share/applications\n"
    "printf '[Desktop Entry]\\nType=Application\\nName=Flat System\\nExec=/usr/bin/flatpak run org.example.Sys\\n' > /var/lib/flatpak/exports/share/applications/org.example.Sys.desktop\n"
    "printf '[Desktop Entry]\\nType=Application\\nName=Flat User\\nExec=/usr/bin/flatpak run org.example.User\\n' > $H/.local/share/flatpak/exports/share/applications/org.example.User.desktop\n"
    "printf '[Desktop Entry]\\nType=Application\\nName=Hidden Later\\nExec=/bin/true\\n' > /usr/share/applications/hidden-later.desktop\n"
    "printf '[Desktop Entry]\\nType=Application\\nName=Hidden Later\\nHidden=true\\n' > $A/hidden-later.desktop\n"
    "chown -R $U $H/.local\n"
    "dwin --apps > /tmp/apps2.log 2>&1\n"
    "check launcher_reads_the_users_entries \"has /tmp/apps2.log '내 스크립트'\"\n"
    "check launcher_reads_flatpak_exports \"has /tmp/apps2.log 'Flat System' && has /tmp/apps2.log 'Flat User'\"\n"
    "check a_users_entry_overrides_the_systems \"! has /tmp/apps2.log 'Hidden Later'\"\n"
    "rm -f $A/mine.desktop $A/hidden-later.desktop /usr/share/applications/hidden-later.desktop\n"
    "rm -rf /var/lib/flatpak $H/.local/share/flatpak\n"
    "# for the second boot: an AppImage the file manager opens (a download: no execute bit)\n"
    "[ -f \"$DL/hello-old.AppImage\" ] && asuser 'mkdir -p try && cp 다운로드/hello-old.AppImage try/ && chmod -x try/hello-old.AppImage'\n"
    "echo appimage: done\n";

static void add_appdir(const char *dir, const char *tools)
{
    (void)tools;
    dirs_make(dir);
    char *p = xasprintf("%s/AppRun", dir);
    write_file(p, APPRUN, sizeof APPRUN - 1);
    chmod(p, 0755);
    free(p);
    p = xasprintf("%s/hello.desktop", dir);
    write_file(p, DESKTOP, sizeof DESKTOP - 1);
    free(p);
    /* the icon: 32x32, a blue square with a light frame */
    uint8_t rgb[32 * 32 * 3];
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            bool edge = x < 2 || y < 2 || x > 29 || y > 29;
            uint8_t *q = rgb + (y * 32 + x) * 3;
            q[0] = edge ? 0xe0 : 0x25, q[1] = edge ? 0xe7 : 0x63, q[2] = edge ? 0xff : 0xeb;
        }
    p = xasprintf("%s/hello.png", dir);
    write_png(p, 32, 32, rgb);
    free(p);
    p = xasprintf("%s/.DirIcon", dir);
    if (symlink("hello.png", p)) die_errno("symlink");
    free(p);
    p = xasprintf("%s/usr/share/hello", dir);
    dirs_make(p);
    free(p);
    p = xasprintf("%s/usr/share/hello/text", dir);
    write_file(p, "hello-text-ok\n", 14);
    free(p);
}

/* The ELF's end (its section headers): where an AppImage's runtime ends. */
static size_t elf_end(const uint8_t *d, size_t n)
{
    if (n < 64 || memcmp(d, "\177ELF", 4) || d[4] != 2) return 0;
    size_t e = (size_t)get64(d + 0x28) + (size_t)get16(d + 0x3A) * get16(d + 0x3C);
    return e <= n ? e : 0;
}

/* Cut the runtime (bytes [0, end)) out of an AppImage into out. */
static bool runtime_of(const char *appimage, const char *out, size_t max)
{
    size_t n;
    uint8_t *d = try_read_file(appimage, &n);
    if (!d) return false;
    size_t e = elf_end(d, n);
    bool ok = e && e <= max && n > e;
    if (ok) write_file(out, d, e);
    free(d);
    return ok;
}

static int run_tool(char *const argv[])
{
    struct buf o = {0};
    int r = run_prog(argv, &o, ERR_MERGE);
    if (r) fprintf(stderr, "%s failed:\n%.*s\n", argv[0], (int)o.len, o.data ? (char *)o.data : "");
    buf_free(&o);
    return r;
}

static struct glyphs *glyphs;
static struct machine m;
static const char *shots;          /* APPIMAGETEST_SHOTS: where screen dumps are kept */

static void shot(const char *name)
{
    if (!shots) return;
    char *to = xasprintf("%s/%s.ppm", shots, name);
    size_t n;
    uint8_t *d = try_read_file(m.dump, &n);
    if (d) write_file(to, d, n);
    free(d);
    free(to);
}

/* How many times s shows on the screen.  Windows and the launcher draw
   text at any pixel, not on the console's 8x16 grid, so the screen is read
   at every alignment; the most found at any one of them. */
static int screen_count(const char *s)
{
    struct lines all = machine_screen(&m, glyphs);
    lines_free(&all);
    struct image im;
    if (!read_ppm(m.dump, &im)) return 0;
    int best = 0;
    for (int dy = 0; dy < CELL_H; dy++)
        for (int dx = 0; dx < CELL_W; dx++) {
            int w = (im.w - dx) / CELL_W * CELL_W, h = (im.h - dy) / CELL_H * CELL_H;
            struct image crop = { w, h, xmalloc((size_t)w * h * 3), NULL };
            crop.mem = crop.rgb;
            for (int y = 0; y < h; y++)
                memcpy(crop.rgb + (size_t)y * w * 3, im.rgb + ((size_t)(y + dy) * im.w + dx) * 3, (size_t)w * 3);
            struct lines t = screen_text_image(&crop, glyphs);
            int n = 0;
            for (size_t i = 0; i < t.n; i++)
                for (const char *p = t.v[i]; (p = strstr(p, s)); p += strlen(s)) n++;
            if (n > best) best = n;
            lines_free(&t);
            free_image(&crop);
        }
    free_image(&im);
    return best;
}

/* Until s shows at least n times (or timeout seconds): how many times. */
static int wait_count(const char *s, int n, double timeout)
{
    double end = now() + timeout;
    for (;;) {
        int k = screen_count(s);
        if (k >= n || now() > end) return k;
        sleep_s(0.5);
    }
}

/* The terminal (the first window, tools/fishtest.c's place for it): its
   text, read from a screen dump. */
static const int TERM[4] = { 60, 60, 648, 408 };
static struct lines term_lines(void)
{
    int x0 = TERM[0] + 4, y0 = TERM[1] + 4, cols = 80, rows = 25;
    struct lines all = machine_screen(&m, glyphs);
    lines_free(&all);
    struct image im;
    if (!read_ppm(m.dump, &im)) die("%s: not a picture", m.dump);
    int cw = cols * CELL_W, ch = rows * CELL_H;
    struct image crop = { cw, ch, xcalloc((size_t)cw * ch, 3), NULL };
    crop.mem = crop.rgb;
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            struct rgb c = pixel(&im, x0 + x, y0 + y);
            uint8_t *p = crop.rgb + ((size_t)y * cw + x) * 3;
            p[0] = c.r, p[1] = c.g, p[2] = c.b;
        }
    struct lines text = screen_text_image(&crop, glyphs), nb = lines_nonblank(&text);
    lines_free(&text);
    free_image(&crop);
    free_image(&im);
    return nb;
}

/* Until a line of the terminal holds want: that line (NULL on timeout). */
static char *wait_term(const char *want, double timeout)
{
    double end = now() + timeout;
    for (;;) {
        struct lines l = term_lines();
        for (size_t i = 0; i < l.n; i++)
            if (has(l.v[i], want)) {
                char *r = xstrdup(l.v[i]);
                lines_free(&l);
                return r;
            }
        lines_free(&l);
        if (now() > end) return NULL;
        sleep_s(0.4);
    }
}

static char *term_tail(void)
{
    struct lines l = term_lines();
    char *s = lines_tail(&l, 8);
    lines_free(&l);
    return s;
}

/* The second boot: the launcher's tile and the file manager, on the screen. */
static void screen_cases(const char *kernel, const char *initrd, const char *disk, const char *tmp)
{
    const char *disks[] = { disk, NULL };
    struct machine_opts mo = { .mem = "2048M", .disks = disks };
    char *mt = xasprintf("%s/screen", tmp);
    dirs_make(mt);
    machine_start(&m, kernel, initrd, mt, &mo);
    struct lines con = machine_wait_for(&m, glyphs, pred_prefix, ROOT_PROMPT, 150);
    bool up = lines_any_prefix(&con, ROOT_PROMPT);
    lines_free(&con);
    check("screen.console", up, "no root prompt on the screen");
    if (!up) { machine_stop(&m); return; }
    machine_type(&m, "dwin -e /bin/dterm\n");
    char *l = wait_term("user@ditto", 60);
    check("screen.the_desktop_and_its_terminal", l != NULL, l ? l : "no terminal");
    if (!l) { shot("no-terminal"); machine_stop(&m); return; }
    free(l);
    machine_type(&m, "rm -f /tmp/hello-ran-1000; echo ready-one\n");
    free(wait_term("ready-one", 15));

    /* the launcher: the integrated AppImage's tile, found by a word of its entry */
    machine_press(&m, "meta_l");
    sleep_s(1.0);
    machine_type(&m, "hello");
    sleep_s(1.5);                     /* the whole word: "hel" finds the terminal too */
    /* "안" and the last "e" touch the chosen tile's rounded highlight (the
       name is as wide as the tile) and do not read back */
    int n = wait_count("녕 AppImag", 1, 15);
    shot("launcher");
    checkf("screen.the_launcher_shows_its_tile", n == 1, "its name shows %d times", n);
    /* its picture: the tile's colour, from the name as the launcher picks it */
    static const uint32_t colors[] = { 0x2563eb, 0x16a34a, 0xdc2626, 0x9333ea, 0x0891b2, 0xd97706, 0xdb2777, 0x4f46e5 };
    uint32_t h = 2166136261u;
    for (const char *q = "안녕 AppImage"; *q; q++) h = (h ^ (uint8_t)*q) * 16777619u;
    struct image im;
    bool colour = false;
    struct rgb want = { (uint8_t)(colors[h % 8] >> 16), (uint8_t)(colors[h % 8] >> 8), (uint8_t)colors[h % 8] };
    if (read_ppm(m.dump, &im)) {
        /* tile 0's icon square, a little in from its corner (no sheen there) */
        struct rgb c = pixel(&im, tile_x(0) - 22, tile_y(0) + 14);
        colour = near(c, want, 12);
        checkf("screen.with_its_colour", colour, "%s, not %s", rgb_str(c), rgb_str(want));
        free_image(&im);
    }
    machine_press(&m, "ret");
    sleep_s(1.0);
    machine_type(&m, "cat /tmp/hello-ran-1000; echo ready-two\n");
    l = NULL;
    for (int i = 0; i < 30 && !l; i++) {
        l = wait_term("ran:", 1);
        if (!l) {
            machine_type(&m, "cat /tmp/hello-ran-1000 2>/dev/null; echo again\n");
            sleep_s(1.0);
        }
    }
    char *d = term_tail();
    check("screen.the_tile_starts_it", l != NULL, d);
    free(d), free(l);

    /* the file manager: an AppImage not in the launcher yet asks first */
    machine_type(&m, "clear; dfiles try &\n");
    sleep_s(4.0);
    machine_type(&m, "hello");
    sleep_s(0.5);
    machine_press(&m, "ret");
    n = wait_count("시작 메뉴에 넣을까요?", 1, 10);
    shot("dfiles-asks");
    checkf("screen.the_file_manager_offers_to_integrate_it", n >= 1, "the question shows %d times", n);
    machine_press(&m, "ret");          /* 넣고 실행 */
    sleep_s(6.0);
    shot("dfiles-after");
    machine_press(&m, "meta_l");
    sleep_s(1.0);
    machine_type(&m, "hello");
    sleep_s(1.5);
    /* two tiles of that colour now (the chosen one's name is drawn over
       its highlight and does not read back as text) */
    struct lines fresh = machine_screen(&m, glyphs);
    lines_free(&fresh);
    shot("launcher-two");
    int same = 0;
    char why[200] = "";
    if (read_ppm(m.dump, &im)) {
        for (int i = 0; i < 3; i++) {
            struct rgb c = pixel(&im, tile_x(i) - 22, tile_y(i) + 14);
            same += near(c, want, 12);
            size_t k = strlen(why);
            snprintf(why + k, sizeof why - k, "%s%s", i ? ", " : "", rgb_str(c));
        }
        free_image(&im);
    }
    checkf("screen.and_then_it_has_a_tile_too", same == 2, "the first three tiles: %s (%s twice wanted)", why,
           rgb_str(want));
    machine_press(&m, "esc");
    machine_stop(&m);
}

int main(int argc, char **argv)
{
    tool_name = "appimagetest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 6) die("usage: appimagetest KERNEL INITRD MBR LOADER FONT.hex...");
    const char *kernel = argv[1], *initrd = argv[2], *mbr = argv[3], *loader = argv[4];
    const char *fuse = getenv("FUSE_DEBS"), *files = env_or("APPIMAGE_FILES", "build/appimages");
    if (!have_prog("dpkg-query") || !have_prog("mke2fs") || !fuse || !*fuse) {
        printf("appimagetest: skipped (needs a Debian or Ubuntu host and FUSE_DEBS)\n");
        return 0;
    }
    for (char *c = xstrdup(fuse), *save = NULL, *t = strtok_r(c, " ", &save); t; t = strtok_r(NULL, " ", &save))
        if (access(t, R_OK)) { printf("appimagetest: skipped (%s is missing)\n", t); return 0; }
    char *nv_old = xasprintf("%s/nvim-0.10.3.AppImage", files), *nv_new = xasprintf("%s/nvim-0.11.5.AppImage", files);
    char *assistant = xasprintf("%s/AppImageAssistant_6.AppImage", files);
    if (access(nv_old, R_OK) && access(nv_new, R_OK)) {
        printf("appimagetest: skipped (no AppImage runtime was fetched: make appimage-files)\n");
        return 0;
    }
    glyphs = load_glyphs(argv + 5, argc - 5);
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("appimagetest.");
    char *tree = xasprintf("%s/tree", tmp), *img = xasprintf("%s/linux.img", tmp), *disk = xasprintf("%s/ditto.img", tmp);

    /* the disk: the usual packages, FUSE's, and glib (the type 1 runtime loads it) */
    struct argv mk = {0};
    argv_addf(&mk, "%s/mkrootfs", tools);
    argv_add(&mk, tree);
    argv_add(&mk, "--tree");
    argv_add(&mk, "--with=libglib2.0-0t64");
    if (run_tool(argv_get(&mk))) die("mkrootfs failed");

    /* the AppImages */
    char *opt = xasprintf("%s/opt/appimagetest", tree);
    dirs_make(opt);
    char *appdir = xasprintf("%s/AppDir", tmp);
    add_appdir(appdir, tools);
    char *mksq = xasprintf("%s/mksqfs", tools), *mkiso = xasprintf("%s/mkiso", tools);
    struct { const char *from, *kind; } rt[] = { { nv_new, "new" }, { nv_old, "old" } };
    for (int i = 0; i < 2; i++) {
        char *r = xasprintf("%s/runtime-%s", tmp, rt[i].kind);
        if (!runtime_of(rt[i].from, r, 4u << 20)) { printf("appimagetest: no %s runtime\n", rt[i].kind); free(r); continue; }
        char *out = xasprintf("%s/hello-%s.AppImage", opt, rt[i].kind), *pre = xasprintf("--prefix=%s", r);
        char *a[] = { mksq, appdir, out, pre, NULL };
        if (run_tool(a)) die("mksqfs failed");
        free(out), free(pre), free(r);
    }
    {
        /* type 1: an ISO 9660 image (Rock Ridge keeps AppRun's mode) with
           the runtime in its 32 KiB system area */
        char *r = xasprintf("%s/runtime-t1", tmp);
        if (!access(assistant, R_OK) && runtime_of(assistant, r, 32768)) {
            char *out = xasprintf("%s/hello-t1.AppImage", opt);
            char *a[] = { mkiso, "--rock", "--label", "HELLO", appdir, out, NULL };
            if (run_tool(a)) die("mkiso failed");
            size_t rn, in;
            uint8_t *rd = read_file(r, &rn), *iso = read_file(out, &in);
            if (in < 32768 + 2048) die("%s: too short", out);
            memcpy(iso, rd, rn);
            write_file(out, iso, in);
            free(rd), free(iso), free(out);
        } else {
            printf("appimagetest: no type 1 runtime (AppImageAssistant 6 was not fetched)\n");
        }
        free(r);
    }
    for (int i = 0; i < 2; i++) {
        const char *src = i ? nv_new : nv_old;
        if (access(src, R_OK)) continue;
        char *dst = xasprintf("%s/%s", opt, strrchr(src, '/') + 1);
        copy_file(src, dst);
        free(dst);
    }
    char *script = xasprintf("%s/run.sh", opt);
    /* APPIMAGETEST_SCRIPT: another script in place of the cases (to look into one) */
    const char *own = getenv("APPIMAGETEST_SCRIPT");
    if (own) copy_file(own, script);
    else write_file(script, SCRIPT, sizeof SCRIPT - 1);
    ext4_from_dir(img, "ditto-linux", tree, 3072);
    remove_tree(tree);
    char *md[] = { xasprintf("%s/mkdisk", tools), "--mbr", (char *)mbr, "--loader", (char *)loader, "--kernel",
                   (char *)kernel, "--initrd", (char *)initrd, "--data", img, "-o", disk, NULL };
    if (run_tool(md)) die("mkdisk failed");
    unlink(img);

    /* ---- the first boot: the cases, on the serial console ---- */
    struct vm vm;
    const char *disks[] = { disk, NULL };
    struct ditto_opts opts = { .kernel = kernel, .initrd = initrd, .disks = disks, .mem = "2048M" };
    opts.append = getenv("APPIMAGETEST_APPEND");     /* to look into one: strace=PROGRAM */
    if (!ditto_boot(&vm, &opts)) die("Ditto did not boot");
    const char *logto = getenv("APPIMAGETEST_LOGS");
    if (logto && *logto == '/') vm.log = fopen(logto, "w");
    if (vm.log) setvbuf(vm.log, NULL, _IOLBF, 0);
    int st;
    char *out = ditto_try_run(&vm, "sh /opt/appimagetest/run.sh", 1200, &st);
    bool timed_out = !out;
    if (!out) out = xstrndup(vm.seen.data ? (char *)vm.seen.data : "", vm.seen.len);
    int pass = 0, fail = 0;
    bool done = has(out, "appimage: done");
    for (char *line = out, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        rstrip(line);
        if (starts_with(line, "ok   ")) pass++;
        else if (starts_with(line, "FAIL ")) fail++;
        else if (!starts_with(line, "appimage: ")) continue;
        printf("    %s\n", line);
    }
    if (!done) { printf("    FAIL appimage.script did not finish%s\n", timed_out ? " (no answer in 20 minutes)" : ""); fail++; }
    if (timed_out) { ditto_poweroff(&vm, 10); remove_tree(tmp); return 1; }
    if (fail || getenv("APPIMAGETEST_LOGS")) {
        char *log = ditto_try_run(&vm, "for f in /tmp/*.log; do echo \"== $f\"; tail -n 8 $f; done 2>&1 | tail -n 150", 60, &st);
        if (log) print_last_lines("    | ", log, 150);
    }
    ditto_poweroff(&vm, 60);
    vm_close(&vm);
    /* ---- the second boot: the screen ---- */
    shots = getenv("APPIMAGETEST_SHOTS");
    if (!getenv("APPIMAGETEST_NOSCREEN")) screen_cases(kernel, initrd, disk, tmp);

    remove_tree(tmp);
    int total = pass + fail + checks_total, bad = fail + checks_bad;
    printf("appimagetest: %d개 중 %d개 통과, %d개 실패\n", total, total - bad, bad);
    return bad ? 1 : 0;
}

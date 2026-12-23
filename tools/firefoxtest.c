/*
 * firefoxtest: Mozilla's own Firefox, unmodified, draws a page on Ditto.
 *
 *   firefoxtest KERNEL INITRD FIREFOX.tar.xz
 *
 * tools/mkrootfs.c builds the Ubuntu disk with X, GTK and Firefox
 * (--firefox), the test page tools/firefox/page.html goes in /root, and
 * Ditto boots with the disk, mounts it, and runs
 *
 *   firefox --headless --screenshot /tmp/shot.png file:///root/page.html
 *
 * in a chroot (Firefox's own sandbox off: Ditto has no seccomp yet).  The
 * picture comes back over the disk and must show the page: its
 * background, the heading in Hangul and Latin, the result of the page's
 * JavaScript and the CSS gradient, colour for colour where the page sets
 * one.  (The PNG is read with tools/screen.c.)
 *
 * Skipped without the tarball or on a host that is not Debian or Ubuntu.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char ENV[] = "HOME=/root PATH=/usr/bin:/bin LANG=C.UTF-8 MOZ_CRASHREPORTER_DISABLE=1 "
                          "MOZ_DISABLE_CONTENT_SANDBOX=1 MOZ_DISABLE_GMP_SANDBOX=1 MOZ_DISABLE_RDD_SANDBOX=1 "
                          "MOZ_DISABLE_SOCKET_PROCESS_SANDBOX=1";

static int total, bad;

/* "    ok   name" or "    FAIL name  | detail" */
static void fcheck(const char *name, bool ok, const char *detail)
{
    total++;
    bad += !ok;
    printf("    %s %s%s%s\n", ok ? "ok  " : "FAIL", name, ok ? "" : "  | ", ok ? "" : detail ? detail : "");
}

static char *tail(const char *s, size_t n)
{
    size_t l = strlen(s);
    return xstrdup(l > n ? s + l - n : s);
}

int main(int argc, char **argv)
{
    tool_name = "firefoxtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) die("usage: firefoxtest KERNEL INITRD FIREFOX.tar.xz");
    const char *kernel = argv[1], *initrd = argv[2], *tar = argc > 3 ? argv[3] : "";
    struct stat sb;
    if (stat(tar, &sb) || !S_ISREG(sb.st_mode) || !have_prog("dpkg-query") || !have_prog("debugfs")) {
        printf("firefoxtest: skipped (needs the Firefox tarball and a Debian or Ubuntu host)\n");
        return 0;
    }
    char *tmp = make_temp_dir("firefoxtest."), *img = xasprintf("%s/ubuntu.img", tmp);
    char *tool = xasprintf("%s/mkrootfs", env_or("DITTO_TOOLS", "build/host")), *abs = realpath(tar, NULL);
    char *ff = xasprintf("--firefox=%s", abs ? abs : tar);
    {
        char *a[] = {tool, img, "2560", "--with-x", ff, NULL};
        struct buf o = {0};
        if (run_prog(a, &o, ERR_KEEP)) die("mkrootfs failed");
        buf_free(&o);
    }
    {
        char *w = xasprintf("write %s/tools/firefox/page.html /root/page.html", src_dir());
        char *a[] = {"debugfs", "-w", "-R", w, img, NULL};
        struct buf o = {0};
        if (run_prog(a, &o, ERR_MERGE)) die("debugfs failed: %s", (char *)o.data);
        buf_free(&o);
        free(w);
    }
    struct vm vm;
    const char *disks[] = {img, NULL};
    struct ditto_opts o = {.kernel = kernel, .initrd = initrd, .disks = disks, .mem = "3072M",
                           .cpus = atoi(env_or("DITTO_CPUS", "4"))};
    if (!ditto_boot(&vm, &o)) die("Ditto did not boot to a shell");
    static const char *const setup[] = {"mount /dev/vda /mnt", "mount --bind /dev /mnt/dev", "mount -t proc proc /mnt/proc",
                                        "mount -t tmpfs tmpfs /mnt/tmp"};
    int st;
    for (int i = 0; i < 4; i++) {
        char *out = ditto_run(&vm, setup[i], 300, &st), *name = xasprintf("setup: %s", setup[i]);
        fcheck(name, st == 0, out);
        free(out), free(name);
    }
    char *c = xasprintf("chroot /mnt /usr/bin/env -i %s /usr/bin/firefox --version", ENV);
    char *out = ditto_run(&vm, c, 120, &st), *t = tail(out, 300);
    fcheck("firefox_version", st == 0 && has(out, "Mozilla Firefox"), t);
    free(c), free(out), free(t);
    double t0 = now();
    c = xasprintf("chroot /mnt /usr/bin/env -i %s /usr/bin/firefox --headless --screenshot "
                  "/root/shot.png --window-size 800,400 file:///root/page.html > /mnt/tmp/ff.log 2>&1; "
                  "echo status=$?; tail -5 /mnt/tmp/ff.log",
                  ENV);
    out = ditto_run(&vm, c, 900, &st);
    double took = now() - t0;
    t = tail(out, 600);
    fcheck("firefox_draws_the_page", has(out, "status=0"), t);
    printf("      Firefox가 페이지를 그리는 데 %.0f초\n", took);
    free(c), free(out), free(t);
    static const char *const down[] = {"sync", "umount /mnt/tmp", "umount /mnt/proc", "umount /mnt/dev", "umount /mnt"};
    for (int i = 0; i < 5; i++) free(ditto_run(&vm, down[i], 300, &st));
    vm_close(&vm);

    char *shot = xasprintf("%s/shot.png", tmp), *dump = xasprintf("dump /root/shot.png %s", shot);
    {
        char *a[] = {"debugfs", "-R", dump, img, NULL};
        struct buf ob = {0};
        run_prog(a, &ob, ERR_MERGE);
        buf_free(&ob);
    }
    struct image im;
    if (stat(shot, &sb) || sb.st_size == 0) {
        fcheck("picture_came_back", false, "no /root/shot.png on the disk");
    } else if (!read_png(shot, &im)) {
        fcheck("picture_came_back", false, "/root/shot.png is no PNG this test reads");
    } else {
        char *d = xasprintf("(%d, %d)", im.w, im.h);
        fcheck("picture_is_800x400", im.w == 800 && im.h == 400, d);
        free(d);
        struct rgb bg = pixel(&im, 600, 300), g1 = pixel(&im, 14, 160), g2 = pixel(&im, 202, 160);
        fcheck("page_background", near(bg, (struct rgb){0xee, 0xf2, 0xff}, 12), rgb_str(bg));
        /* The gradient box (200x80 at about 8,119): blue on the left, pink on the right. */
        fcheck("css_gradient_starts_blue", near(g1, (struct rgb){0x25, 0x63, 0xeb}, 30), rgb_str(g1));
        fcheck("css_gradient_ends_pink", near(g2, (struct rgb){0xdb, 0x27, 0x77}, 30), rgb_str(g2));
        int dark = 0, js = 0;
        for (int x = 8; x < 500; x++)
            for (int y = 25; y < 60; y++) {
                struct rgb p = pixel(&im, x, y);
                dark += p.r + p.g + p.b < 150;
            }
        d = xasprintf("%d", dark);
        fcheck("heading_is_drawn", dark > 1500, d);
        free(d);
        for (int x = 8; x < 130; x++)
            for (int y = 85; y < 102; y++) {
                struct rgb p = pixel(&im, x, y);
                js += p.r + p.g + p.b < 300;
            }
        d = xasprintf("%d", js);
        fcheck("javascript_line_is_drawn", js > 150, d);
        free(d);
        char *ka = realpath(kernel, NULL), *kd = dir_of(ka ? ka : kernel), *keep = xasprintf("%s/firefoxtest.png", kd);
        copy_file(shot, keep);
        printf("      그림: %s\n", keep);
        free(ka), free(kd), free(keep);
        free_image(&im);
    }
    remove_tree(tmp);
    printf("firefoxtest: %d개 중 %d개 통과, %d개 실패\n", total, total - bad, bad);
    return bad ? 1 : 0;
}

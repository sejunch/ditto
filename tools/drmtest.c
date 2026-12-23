/*
 * drmtest: /dev/dri/card0, Ditto's DRM device (kernel/drivers/drm.c).
 *
 *   drmtest build/ditto.bin build/ditto-initramfs.cpio FONT.hex...
 *
 * Boots Ditto twice: on QEMU's standard VGA (the boot framebuffer) and on
 * a virtio GPU with no VGA.  Each time it runs kmstest (user/win/kmstest.c),
 * which works the device as Linux programs do (resources, connector, mode,
 * dumb buffers, SETCRTC, page flips with events, DIRTYFB), and checks on
 * screen dumps that the screen showed the first buffer, then the second,
 * then the corner told with DIRTYFB, and that the console came back
 * afterwards with kmstest's report on it.  On the virtio GPU the buffers
 * are shown straight from their pages (no copy), on VGA copied.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>

static const struct rgb RED = {255, 0, 0}, GREEN = {0, 255, 0}, BLUE = {0, 0, 255}, WHITE = {255, 255, 255},
                        MAGENTA = {255, 0, 255};

static bool near24(struct rgb a, struct rgb b) { return near(a, b, 23); }

enum shown { NONE, FIRST, SECOND, CORNER };
static const char *const shown_names[] = {"None", "'first'", "'second'", "'corner'"};

/* which picture the screen dump shows; -1 when it cannot be read */
static int classify(struct machine *m)
{
    struct image im;
    if (!read_ppm(m->dump, &im)) return -1;
    int w = im.w, h = im.h;
    struct rgb tl = pixel(&im, w / 4, h / 4), tr = pixel(&im, 3 * w / 4, h / 4), bl = pixel(&im, w / 4, 3 * h / 4),
               br = pixel(&im, 3 * w / 4, 3 * h / 4), corner = pixel(&im, 8, 8);
    free_image(&im);
    if (near24(tl, RED) && near24(tr, GREEN) && near24(bl, BLUE) && near24(br, WHITE)) return FIRST;
    if (near24(tl, WHITE) && near24(tr, BLUE) && near24(bl, GREEN) && near24(br, RED))
        return near24(corner, MAGENTA) ? CORNER : SECOND;
    return NONE;
}

static bool digits_only(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    if (*s < '0' || *s > '9') return false;
    while (*s >= '0' && *s <= '9') s++;
    while (*s == ' ' || *s == '\t') s++;
    return !*s;
}

static bool any_number(const struct lines *l, const void *ctx)
{
    (void)ctx;
    for (size_t i = 0; i < l->n; i++)
        if (digits_only(l->v[i])) return true;
    return false;
}

static void run(const char *kernel, const char *initrd, const struct glyphs *glyphs, const char *const *vga,
                const char *label, bool direct)
{
    char *tmp = make_temp_dir("drmtest.");
    struct machine m;
    machine_start(&m, kernel, initrd, tmp, &(struct machine_opts){.vga = vga});
    struct lines lines = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 90);
    lines_free(&lines);
    char *boot = machine_serial(&m), *d = grep_tail_lines(boot, "drm", "fbcon", 3);
    char *name = xasprintf("%s: /dev/dri/card0 made", label);
    check(name, has(boot, "drm: /dev/dri/card0"), d);
    free(name), free(d), free(boot);

    machine_type(&m, "kmstest -n 30 -s 4 > /tmp/k.log 2>&1; echo kmstest-end $?\n");
    int seen[64], n = 0;
    double end = now() + 120;
    while (now() < end) {
        sleep_s(0.7);
        machine_cmdf(&m, "screendump %s", m.dump);
        sleep_s(0.3);
        int s = classify(&m);
        if (s < 0) continue;
        if (s && (!n || seen[n - 1] != s) && n < 64) seen[n++] = s;
        bool corner = false;
        for (int i = 0; i < n; i++) corner |= seen[i] == CORNER;
        if (s == NONE && corner) break;
    }
    int i_second = -1, i_corner = -1;
    for (int i = n - 1; i >= 0; i--) {
        if (seen[i] == SECOND) i_second = i;
        if (seen[i] == CORNER) i_corner = i;
    }
    struct buf sd = {0};
    buf_adds(&sd, "[");
    for (int i = 0; i < n; i++) buf_printf(&sd, "%s%s", i ? ", " : "", shown_names[seen[i]]);
    buf_adds(&sd, "]");
    name = xasprintf("%s: the screen showed both buffers, then the corner", label);
    check(name, n && seen[0] == FIRST && i_second >= 0 && i_corner >= 0 && i_second < i_corner, (char *)sd.data);
    free(name);
    buf_free(&sd);

    lines = machine_wait_for(&m, glyphs, pred_prefix, "kmstest-end", 60);
    char *log = machine_serial(&m);
    bool said = has(log, "복사 없이");
    free(log);
    name = xasprintf("%s%s", label, direct ? ": buffers shown by the GPU with no copy" : ": buffers copied");
    check(name, said == direct, said ? "True" : "False");
    free(name);
    d = lines_tail(&lines, 4);
    name = xasprintf("%s: the console came back, kmstest ended with 0", label);
    check(name, lines_has(&lines, "kmstest-end 0"), d);
    free(name), free(d);
    lines_free(&lines);

    machine_type(&m, "clear; grep -c ok /tmp/k.log; grep -c FAIL /tmp/k.log\n");
    lines = machine_wait_for(&m, glyphs, any_number, NULL, 20);
    struct buf nums = {0};
    int k = 0;
    const char *got[2] = {"", ""};
    buf_adds(&nums, "[");
    for (size_t i = 0; i < lines.n; i++)
        if (digits_only(lines.v[i])) {
            char *s = lines.v[i];
            while (*s == ' ' || *s == '\t') s++;
            if (k < 2) got[k] = s;
            buf_printf(&nums, "%s'%s'", k++ ? ", " : "", s);
        }
    buf_adds(&nums, "]");
    char *tail = lines_tail(&lines, 4);
    d = xasprintf("%s\n%s", (char *)nums.data, tail);
    name = xasprintf("%s: every step of kmstest ok (15 ok, 0 FAIL)", label);
    check(name, k >= 2 && !strcmp(got[0], "15") && !strcmp(got[1], "0"), d);
    free(name), free(d), free(tail);
    buf_free(&nums);
    lines_free(&lines);

    machine_type(&m, "clear; grep flips /tmp/k.log | tail -1\n");
    lines = machine_wait_for(&m, glyphs, pred_holds, "flips a second", 20);
    printf("    %s:", label);
    bool first = true;
    for (size_t i = 0; i < lines.n; i++)
        if (has(lines.v[i], "flips a second")) {
            char *s = lines.v[i];
            while (*s == ' ' || *s == '\t') s++;
            printf("%s%s", first ? " " : " ", s);
            first = false;
        }
    if (first) printf(" ");
    printf("\n");
    lines_free(&lines);
    machine_stop(&m);
    remove_tree(tmp);
    free(tmp);
}

int main(int argc, char **argv)
{
    tool_name = "drmtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: drmtest KERNEL INITRD FONT.hex...");
    struct glyphs *glyphs = load_glyphs(argv + 3, argc - 3);
    static const char *const std[] = {"-vga", "std", NULL};
    static const char *const virtio[] = {"-vga", "none", "-device", "virtio-gpu-pci", NULL};
    run(argv[1], argv[2], glyphs, std, "std VGA", false);
    run(argv[1], argv[2], glyphs, virtio, "virtio-gpu", true);
    printf("drmtest: %d개 중 %d개 통과, %d개 실패\n", checks_total, checks_total - checks_bad, checks_bad);
    return checks_bad ? 1 : 0;
}

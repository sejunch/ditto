/*
 * vgputest: Ditto's screen on a virtio GPU with no VGA behind it.
 *
 *   vgputest build/ditto.bin build/ditto-initramfs.cpio FONT.hex...
 *
 * QEMU with -vga none -device virtio-gpu-pci: the only display is the
 * virtio GPU, which has no framebuffer of its own.  Checks, on screen
 * dumps of that display: the console comes up at the display's size with
 * the shell prompt (so the driver's memory reaches the host), typed text
 * and Hangul show, and the window system (dwin on /dev/fb0, mapped from
 * that memory) draws its task bar and a terminal window.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    tool_name = "vgputest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) die("usage: vgputest KERNEL INITRD FONT.hex...");
    struct glyphs *glyphs = load_glyphs(argv + 3, argc - 3);
    char *tmp = make_temp_dir("vgputest.");
    struct machine m;
    static const char *const vga[] = {"-vga", "none", "-device", "virtio-gpu-pci", NULL};
    machine_start(&m, argv[1], argv[2], tmp, &(struct machine_opts){.vga = vga});

    struct lines lines = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 60);
    char *boot = machine_serial(&m), *d = grep_tail_lines(boot, "virtio", "fbcon", 3);
    check("driver_finds_the_gpu", re_find("virtio-gpu: 1af4:1050, 화면 [0-9]+x[0-9]+", boot, NULL, 0), d);
    free(d);
    d = lines_tail(&lines, 3);
    check("console_on_the_virtio_screen", lines_any_prefix(&lines, PROMPT), d);
    free(d);
    lines_free(&lines);
    struct image im;
    if (!read_ppm(m.dump, &im)) die("%s: not a picture", m.dump);
    regmatch_t g[3];
    bool size = re_find("화면 ([0-9]+)x([0-9]+)", boot, g, 3);
    char *said = size ? xstrndup(boot + g[0].rm_so, g[0].rm_eo - g[0].rm_so) : xstrdup("None");
    d = xasprintf("(%d, %d)\n%s", im.w, im.h, said);
    check("screen_is_the_displays_size", size && im.w == atoi(boot + g[1].rm_so) && im.h == atoi(boot + g[2].rm_so), d);
    free(d), free(said), free(boot);
    free_image(&im);

    machine_type(&m, "echo hello\n");
    lines = machine_wait_for(&m, glyphs, pred_line, "hello", 10);
    d = lines_tail(&lines, 3);
    check("typed_text_shows", lines_has(&lines, "hello"), d);
    free(d);
    lines_free(&lines);

    machine_type(&m, "dwin -e /bin/dterm\n");
    sleep_s(8);
    machine_cmdf(&m, "screendump %s", m.dump);
    sleep_s(1);
    if (!read_ppm(m.dump, &im)) die("%s: not a picture", m.dump);
    struct rgb bar = pixel(&im, im.w / 2, im.h - 10), start = pixel(&im, 14, im.h - 34);
    d = xasprintf("%s\n%s", rgb_str(bar), rgb_str(start));
    check("window_system_draws_on_it", rgb_max(bar) < 60 && start.b > 200, d);
    free(d);
    free_image(&im);

    machine_stop(&m);
    remove_tree(tmp);
    printf("vgputest: %d개 중 %d개 통과, %d개 실패\n", checks_total, checks_total - checks_bad, checks_bad);
    return checks_bad ? 1 : 0;
}

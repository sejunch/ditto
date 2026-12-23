/*
 * winshot: pictures of Ditto's desktop, for the README (docs/img).
 *
 *   winshot build/ditto.bin build/ditto-initramfs.cpio OUT_DIR fonts/unifont-ditto.hex ...
 *
 * Boots the image in QEMU, starts the window system with a terminal and a
 * clock, and saves the screen as PNG: once as it is, and once with the app
 * launcher open, with all its apps and with a search typed into it.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void save(struct machine *m, const char *dir, const char *name)
{
    struct image im;
    char *path = xasprintf("%s/%s", dir, name);
    machine_cmdf(m, "screendump %s", m->dump);
    sleep_s(1.0);
    if (!read_ppm(m->dump, &im)) die("%s: no screen dump", m->dump);
    write_png(path, im.w, im.h, im.rgb);
    printf("winshot: %s\n", path);
    free_image(&im);
    free(path);
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: winshot KERNEL INITRD OUT_DIR FONT.hex...\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *out = argv[3];
    struct glyphs *g = load_glyphs(argv + 4, argc - 4);
    dirs_make(out);
    char *tmp = make_temp_dir("winshot.");
    struct machine m;
    machine_start(&m, argv[1], argv[2], tmp, NULL);
    struct lines l = machine_wait_for(&m, g, pred_prefix, PROMPT, 60);
    lines_free(&l);
    machine_type(&m, "DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dterm\n");
    sleep_s(8);
    machine_type(&m, "uname -a; cat /proc/ditto/version\n");
    pointer_click(&m, START_X, START_Y, 1);
    pointer_click(&m, tile_x(1), tile_y(1), 1);         /* the clock */
    sleep_s(4);
    pointer_to(&m, 700, 200);
    save(&m, out, "desktop.png");
    pointer_click(&m, START_X, START_Y, 1);
    pointer_to(&m, tile_x(3), tile_y(3));
    sleep_s(1);
    save(&m, out, "launcher-all.png");
    machine_press(&m, "alt_r");
    machine_type(&m, "rm");                             /* 그, as it is typed */
    sleep_s(1);
    save(&m, out, "launcher.png");
    machine_press(&m, "alt_r");
    machine_press(&m, "esc");
    machine_stop(&m);
    remove_tree(tmp);
    return 0;
}

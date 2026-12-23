/*
 * dwinbench: what the window system costs per frame.
 *
 *   dwinbench KERNEL INITRD [SECONDS] [--verify] [--keys]
 *
 * Boots Ditto, starts dwin with DWIN_STATS on the serial line and dwbench
 * (a 640x480 window redrawn completely at 60 frames a second, like a
 * game), and prints dwin's numbers: screen updates, pixels per update,
 * microseconds to put an update together (compose) and to copy it to the
 * screen, and dwbench's own frame count and worst gap.
 *
 * With --verify, dwin also puts every fast update together the slow way
 * and counts the pixels that differ; any difference fails the run.
 *
 * With --keys, dwin runs the terminal instead and the program types 40
 * letters, one every 0.2 s; dwin reports how long each took from the key
 * going to the terminal until the terminal's answer was on the screen.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>

/* print each line of text that starts with prefix, after two blanks */
static int print_lines(const char *text, const char *prefix)
{
    int n = 0;
    for (const char *p = text; (p = strstr(p, prefix));) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        while (len && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        printf("  %.*s\n", (int)len, p);
        n++;
        p += strlen(prefix);
    }
    return n;
}

int main(int argc, char **argv)
{
    bool verify = false, keys = false;
    const char *args[3] = {NULL, NULL, NULL};
    int nargs = 0;
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "--", 2)) {
            verify |= !strcmp(argv[i], "--verify");
            keys |= !strcmp(argv[i], "--keys");
        } else if (nargs < 3) {
            args[nargs++] = argv[i];
        }
    }
    if (nargs < 2) {
        fprintf(stderr, "usage: dwinbench KERNEL INITRD [SECONDS] [--verify] [--keys]\n");
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    int secs = nargs > 2 ? atoi(args[2]) : 5;
    struct glyphs *g = load_tree_glyphs();
    char *tmp = make_temp_dir("dwinbench.");
    struct machine m;
    machine_start(&m, args[0], args[1], tmp, NULL);
    struct lines l = machine_wait_for(&m, g, pred_prefix, PROMPT, 90);
    lines_free(&l);
    if (keys) {
        machine_type(&m, "DWIN_STATS=/dev/ttyS0 dwin -e /bin/dterm\n");
        sleep_s(20);
        for (int r = 0; r < 4; r++)
            for (const char *c = "abcdefghij"; *c; c++) {
                char k[2] = {*c, 0};
                machine_press(&m, k);
                sleep_s(0.2);
            }
        sleep_s(4);
        char *text = machine_serial(&m);
        machine_stop(&m);
        remove_tree(tmp);
        int n = print_lines(text, "dwin-keys: ");
        free(text);
        return n ? 0 : 1;
    }
    machine_type(&m, verify ? "DWIN_VERIFY=1 DWIN_STATS=/dev/ttyS0 dwin -e /bin/dwbench\n"
                            : "DWIN_STATS=/dev/ttyS0 dwin -e /bin/dwbench\n");
    double end = now() + secs + 60;
    char *text = xstrdup("");
    while (now() < end) {
        sleep_s(1);
        free(text);
        text = machine_serial(&m);
        if (strstr(text, "dwbench:")) break;
    }
    machine_stop(&m);
    remove_tree(tmp);
    print_lines(text, "dwin-stats: ");
    int bench = print_lines(text, "dwbench: ");
    long wrong = -1;
    for (const char *p = text; (p = strstr(p, "wrong "));) {
        p += 6;
        if (*p < '0' || *p > '9') continue;
        long v = strtol(p, NULL, 10);
        if (v > wrong) wrong = v;
    }
    free(text);
    if (verify) {
        if (wrong < 0) {
            printf("dwinbench: 확인할 숫자가 없어요\n");
            return 1;
        }
        printf("dwinbench: 빠른 합성과 느린 합성이 다른 점 %ld개\n", wrong);
        return bench && wrong == 0 ? 0 : 1;
    }
    return bench ? 0 : 1;
}

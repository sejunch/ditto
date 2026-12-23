/*
 * fishtest: fish, the login shell, in Ditto's terminal.
 *
 *   fishtest KERNEL INITRD MBR LOADER FONT.hex...
 *
 * A Ditto disk whose root has fish (tools/mkrootfs.c with FISH_DEBS, the
 * Makefile's fish-debs) boots in QEMU with a screen; the console's shell is
 * root's login shell, fish.  The window system starts with a terminal,
 * which runs as the desktop's user with the user's login shell, and the
 * test types at it the way a person would, reading the screen against
 * the font (tools/screen.c): Hangul through Ditto's input method; a wide
 * character edited in the middle (the cursor must land where fish thinks
 * it is, or the line is redrawn wrong); an autosuggestion taken with the
 * right arrow; Tab completing pkg's commands from /etc/fish/completions
 * and a path.  Skipped without fish's packages.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const int TERM[4] = {60, 60, 648, 408};  /* the first window's picture: x, y, w, h */
#define ROOT_PROMPT "root@ditto ~#"
#define USER_PROMPT "user@ditto ~>"

static struct machine m;
static struct glyphs *glyphs;

/* The terminal's text: its cells, cut out of a screen dump and read
   against the font; the lines that are not blank. */
static struct lines term_lines(void)
{
    int x0 = TERM[0] + 4, y0 = TERM[1] + 4, cols = 80, rows = 25;
    struct lines all = machine_screen(&m, glyphs);
    lines_free(&all);
    struct image im;
    if (!read_ppm(m.dump, &im)) die("%s: not a picture", m.dump);
    int cw = cols * CELL_W, ch = rows * CELL_H;
    struct image crop = {cw, ch, xcalloc((size_t)cw * ch, 3), NULL};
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

static int count_lines(const struct lines *l, const char *want)
{
    int n = 0;
    for (size_t i = 0; i < l->n; i++) n += !strcmp(l->v[i], want);
    return n;
}

/* the terminal's lines until want shows up n times (a whole line), or a
   line starts with it when prefix */
static struct lines *wait_term(const char *want, int n, bool prefix, double timeout)
{
    static struct lines l;
    double end = now() + timeout;
    for (;;) {
        lines_free(&l);
        l = term_lines();
        bool ok = prefix ? lines_any_prefix(&l, want) : count_lines(&l, want) >= n;
        if (ok) return &l;
        if (now() > end) return NULL;
        sleep_s(0.3);
    }
}

static char *detail(void)
{
    struct lines l = term_lines();
    char *s = lines_tail(&l, 6);
    lines_free(&l);
    return s;
}

/* Does a line of the terminal hold s?  (The cell under the cursor is drawn
   inverted and reads as "?", so what follows the cursor is not compared.) */
static bool line_ends(const char *s)
{
    struct lines l = term_lines();
    bool ok = false;
    for (size_t i = 0; i < l.n; i++) ok |= has(l.v[i], s);
    lines_free(&l);
    return ok;
}

static bool wait_line_ends(const char *s, double timeout)
{
    double end = now() + timeout;
    while (!line_ends(s)) {
        if (now() > end) return false;
        sleep_s(0.3);
    }
    return true;
}

static void hangul(const char *keys)
{
    machine_press(&m, "alt_r");
    machine_type(&m, keys);
    machine_press(&m, "alt_r");
}

int main(int argc, char **argv)
{
    tool_name = "fishtest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 6) {
        fprintf(stderr, "fishtest KERNEL INITRD MBR LOADER FONT.hex...\n");
        return 2;
    }
    const char *kernel = argv[1], *initrd = argv[2], *mbr = argv[3], *loader = argv[4];
    const char *debs = getenv("FISH_DEBS");
    if (!have_prog("dpkg-query") || !have_prog("mkfs.ext4") || !debs || !*debs) {
        printf("fishtest: skipped (needs a Debian or Ubuntu host and fish's packages, FISH_DEBS)\n");
        return 0;
    }
    for (char *c = xstrdup(debs), *save = NULL, *t = strtok_r(c, " ", &save); t; t = strtok_r(NULL, " ", &save))
        if (access(t, R_OK)) {
            printf("fishtest: skipped (%s is missing)\n", t);
            return 0;
        }
    glyphs = load_glyphs(argv + 5, argc - 5);
    const char *tools = env_or("DITTO_TOOLS", "build/host");
    char *tmp = make_temp_dir("fishtest.");
    char *img = xasprintf("%s/linux.img", tmp), *disk = xasprintf("%s/ditto.img", tmp);
    char *mkrootfs = xasprintf("%s/mkrootfs", tools), *mkdisk = xasprintf("%s/mkdisk", tools);
    char *mk[] = {mkrootfs, img, "1024", NULL};
    struct buf o = {0};
    if (run_prog(mk, &o, false)) die("mkrootfs failed");
    char *md[] = {mkdisk, "--mbr", (char *)mbr, "--loader", (char *)loader, "--kernel", (char *)kernel,
                  "--initrd", (char *)initrd, "--data", img, "-o", disk, NULL};
    if (run_prog(md, &o, true)) die("mkdisk failed");
    unlink(img);

    const char *disks[] = {disk, NULL};
    struct machine_opts mo = {.mem = "1024M", .disks = disks};
    machine_start(&m, kernel, initrd, tmp, &mo);
    struct lines con = machine_wait_for(&m, glyphs, pred_prefix, ROOT_PROMPT, 120);
    char *d = lines_tail(&con, 4);
    check("the_console_shell_is_root_s_fish", lines_any_prefix(&con, ROOT_PROMPT), d);
    free(d);
    lines_free(&con);
    machine_type(&m, "dwin -e /bin/dterm\n");
    bool ok = wait_term(USER_PROMPT, 1, true, 40) != NULL;
    d = detail();
    check("the_terminal_runs_the_user_s_fish", ok, d);
    free(d);

    machine_type(&m, "echo $SHELL (id -un) $PWD\n");
    ok = wait_term("/usr/bin/fish user /home/user", 1, false, 10) != NULL;
    d = detail();
    check("as_the_user_in_the_home", ok, d);
    free(d);

    /* Hangul through the input method */
    machine_type(&m, "echo ");
    hangul("gksrmf");
    machine_type(&m, "\n");
    ok = wait_term("한글", 1, false, 10) != NULL;
    d = detail();
    check("hangul_input", ok, d);
    free(d);

    /* a wide character edited in the middle: left over 글, X between */
    machine_type(&m, "echo ");
    hangul("gksrmf");
    sleep_s(0.5);
    machine_press(&m, "left");
    machine_type(&m, "X");
    ok = wait_line_ends(USER_PROMPT " echo 한X", 10);   /* X right after 한; 글 is under the cursor */
    d = detail();
    check("the_cursor_lands_between_wide_characters", ok, d);
    free(d);
    machine_type(&m, "\n");
    ok = wait_term("한X글", 1, false, 10) != NULL;
    d = detail();
    check("and_the_line_is_what_was_typed", ok, d);
    free(d);

    /* an autosuggestion from the history, taken with the right arrow */
    machine_type(&m, "ech");
    sleep_s(0.5);
    machine_press(&m, "right");
    machine_type(&m, "\n");
    ok = wait_term("한X글", 2, false, 10) != NULL;
    d = detail();
    check("autosuggestion_accepted_with_the_right_arrow", ok, d);
    free(d);

    /* Tab: pkg's commands (/etc/fish/completions/pkg.fish), a path */
    machine_type(&m, "pkg ins");
    machine_press(&m, "tab");
    ok = wait_line_ends("pkg install", 10);
    d = detail();
    check("tab_completes_pkg_s_commands", ok, d);
    free(d);
    machine_press(&m, "ctrl-u");
    machine_type(&m, "echo /usr/lib/dit");
    machine_press(&m, "tab");
    ok = wait_line_ends("echo /usr/lib/ditto/", 10);
    d = detail();
    check("tab_completes_a_path", ok, d);
    free(d);
    machine_press(&m, "ctrl-u");
    machine_type(&m, "echo done\n");
    ok = wait_term("done", 1, false, 10) != NULL;
    d = detail();
    check("the_terminal_still_answers", ok, d);
    free(d);

    machine_stop(&m);
    remove_tree(tmp);
    printf("fishtest: %d개 중 %d개 통과, %d개 실패\n", checks_total, checks_total - checks_bad, checks_bad);
    return checks_bad ? 1 : 0;
}

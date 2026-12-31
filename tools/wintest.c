/*
 * wintest: drives Ditto's window system with the keyboard and the mouse.
 *
 *   wintest build/ditto.bin build/ditto-initramfs.cpio FONT.hex...
 *
 * Boots the Ditto image in QEMU (standard VGA, PS/2 keyboard and mouse),
 * starts the window system from the console with a terminal, and then uses
 * it the way a person would: typing in the terminal (Hangul too), opening
 * the app launcher, starting the clock from it, finding the paint program
 * by typing its name in Hangul, dragging a window by its title bar,
 * switching with Alt+Tab, resizing the terminal by its corner (bigger,
 * then smaller), closing a window with its X, writing a file in the text
 * editor and putting it in the trash with the file manager, opening new
 * terminals where ended ones were (the pty number comes back), and leaving
 * with Ctrl+Alt+Backspace.  Then a second desktop whose terminal cannot get
 * a pty at first (it says so, and Enter starts the shell once it can) and
 * one of whose programs cannot run (a notice on the task bar).  Each step
 * is checked on screen dumps: text by matching cells against the font
 * (tools/screen.c), the rest by the colours of the pixels.
 *
 * With WINTEST_SNAP=dir, pictures of some steps are kept there.
 *
 * SPDX-License-Identifier: MIT
 */
#include "screen.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define W WIN_W
#define H WIN_H
/* Where things are on a 1024x768 screen (see user/win/server.c). */
#define SEARCH_X (LAUNCHER_X + 300)             /* inside the search box */
#define SEARCH_Y (LAUNCHER_Y + 40)
static const struct rgb SEARCH_BG = {0x26, 0x2a, 0x33};
static const struct rgb TITLE_ON = {0x2b, 0x2f, 0x37};    /* title bar of the window with the keyboard */
#define PAINT_X 124                             /* the third window: where its picture starts */
#define PAINT_Y 116
static const int TERM[4] = {60, 60, 648, 408};  /* the first window's picture: x, y, w, h */
static const int CLOCK[4] = {92, 88, 240, 300}; /* the second window (cascaded) */

/* the terminal runs as the desktop's user (user/win/server.c), the console as root */
#define TERM_PROMPT "user@ditto:~$"

static struct machine m;
static struct glyphs *glyphs;
static const char *kernel_path;

static bool is_focused_title(struct rgb c) { return near(c, TITLE_ON, 3); }
static bool is_white(struct rgb c) { return rgb_min(c) > 235; }

static double white_share(const struct image *px, int cx, int cy, int half)
{
    int n = 0, tot = 0;
    for (int y = cy - half; y < cy + half; y += 3)
        for (int x = cx - half; x < cx + half; x += 3) {
            tot++;
            n += is_white(pixel(px, x, y));
        }
    return (double)n / tot;
}

/* a fresh screen dump as pixels (the last one stays in im until the next) */
static struct image px_img;
static const struct image *pixels(void)
{
    free_image(&px_img);
    desk_pixels(&m, &px_img);
    return &px_img;
}

static struct rgb px(int x, int y) { return pixel(&px_img, x, y); }

/* The terminal's text: its cells, cut out of a screen dump and read
   against the font; the lines that are not blank. */
/* where the terminal being read is: the first window, or a later one */
static int term_org[2] = {TERM[0], TERM[1]};

static struct lines term_lines(int cols, int rows)
{
    int x0 = term_org[0] + 4, y0 = term_org[1] + 4;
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
    char *path = xasprintf("%s/term.ppm", m.tmp);
    write_ppm(path, cw, ch, crop.rgb);
    free(path);
    struct lines text = screen_text_image(&crop, glyphs), nb = lines_nonblank(&text);
    lines_free(&text);
    free_image(&crop);
    free_image(&im);
    return nb;
}

static void snap(const char *name)
{
    const char *out = getenv("WINTEST_SNAP");
    if (!out || !*out) return;
    mkdir(out, 0755);
    char *abs = realpath(out, NULL);
    machine_cmdf(&m, "screendump %s/%s.ppm", abs ? abs : out, name);
    free(abs);
}

/* a check; a failed one keeps the screen as it was, for a person to look at */
static void wcheck(const char *name, bool ok, const char *detail)
{
    check(name, ok, detail);
    if (ok || access(m.dump, F_OK)) return;
    char *abs = realpath(kernel_path, NULL), *dir = dir_of(abs ? abs : kernel_path);
    char *keep = xasprintf("%s/wintest-%s.ppm", dir, name);
    copy_file(m.dump, keep);
    printf("         | 화면: %s\n", keep);
    free(abs), free(dir), free(keep);
}

/* the terminal's lines until one is want (or the first starts with the
   prompt, when want is NULL); NULL when that does not come */
static struct lines *wait_term(const char *want, int cols, int rows, double timeout)
{
    static struct lines l;
    double end = now() + timeout;
    for (;;) {
        lines_free(&l);
        l = term_lines(cols, rows);
        bool ok = want ? lines_has(&l, want) : l.n && starts_with(l.v[0], TERM_PROMPT);
        if (ok) return &l;
        if (now() > end) return NULL;
        sleep_s(0.3);
    }
}

static char *term_detail(int cols, int rows, size_t head, size_t tail)
{
    struct lines l = term_lines(cols, rows);
    char *s = head ? lines_head(&l, head) : lines_tail(&l, tail ? tail : l.n);
    lines_free(&l);
    return s;
}

struct share_wait {
    int x, y, half;
    double above, below;            /* > above, or < below */
};

static bool wait_share(const struct share_wait *w, double timeout)
{
    double end = now() + timeout;
    for (;;) {
        double s = white_share(pixels(), w->x, w->y, w->half);
        if (w->below > 0 ? s < w->below : s > w->above) return true;
        if (now() > end) return false;
        sleep_s(0.3);
    }
}

static bool wait_white(int x, int y, double timeout)
{
    double end = now() + timeout;
    for (;;) {
        pixels();
        if (is_white(px(x, y))) return true;
        if (now() > end) return false;
        sleep_s(0.3);
    }
}

/* the console's text, until pred holds */
static bool two_prompts(const struct lines *l, const void *ctx)
{
    (void)ctx;
    return l->n && !starts_with(l->v[0], "ttyS0") && lines_count_prefix(l, PROMPT) >= 2;
}

static void launch(const char *hangul_keys)
{
    pointer_click(&m, START_X, START_Y, 1);
    machine_press(&m, "alt_r");
    machine_type(&m, hangul_keys);
    machine_press(&m, "alt_r");
    machine_type(&m, "\n");
}

static size_t serial_len(void)
{
    char *s = machine_serial(&m);
    size_t n = strlen(s);
    free(s);
    return n;
}

/* Where dwin (DWIN_DEBUG) last put a window with this title, after the
   serial line's first `from` bytes; false when it put none. */
static bool window_at(const char *title, size_t from, int *x, int *y)
{
    char *s = machine_serial(&m);
    bool found = false;
    for (char *p = strlen(s) > from ? s + from : s + strlen(s); (p = strstr(p, "dwin: window ")); p++) {
        int wx, wy, k = 0;
        if (sscanf(p, "dwin: window %*u at %d %d %*dx%*d %n", &wx, &wy, &k) != 2 || !k) continue;
        size_t tl = strlen(title);
        if (strncmp(p + k, title, tl) || (p[k + tl] != '\n' && p[k + tl] != '\r')) continue;
        *x = wx, *y = wy;
        found = true;
    }
    free(s);
    return found;
}

static bool wait_window(const char *title, size_t from, int *x, int *y, double timeout)
{
    double end = now() + timeout;
    while (!window_at(title, from, x, y)) {
        if (now() > end) return false;
        sleep_s(0.3);
    }
    return true;
}

int main(int argc, char **argv)
{
    tool_name = "wintest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 4) {
        fprintf(stderr, "wintest build/ditto.bin build/ditto-initramfs.cpio FONT.hex...\n");
        return 2;
    }
    kernel_path = argv[1];
    glyphs = load_glyphs(argv + 3, argc - 3);
    char *tmp = make_temp_dir("wintest.");
    machine_start(&m, argv[1], argv[2], tmp, NULL);
    char *d;

    struct lines st_lines = machine_wait_for(&m, glyphs, pred_prefix, PROMPT, 60);
    d = lines_tail(&st_lines, 3);
    wcheck("console_prompt", lines_any_prefix(&st_lines, PROMPT), d);
    free(d);
    lines_free(&st_lines);
    machine_type(&m, "DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dterm\n");

    struct lines *lines = wait_term(NULL, 80, 25, 20);
    bool opened = lines != NULL;
    pixels();
    d = term_detail(80, 25, 3, 0);
    wcheck("terminal_window_opens_with_a_shell", opened, d);
    free(d);
    wcheck("focused_title_bar_stands_out", is_focused_title(px(200, TERM[1] - 29)), rgb_str(px(200, TERM[1] - 29)));
    d = xasprintf("%s\n%s", rgb_str(px(500, H - 10)), rgb_str(px(START_X - 12, START_Y - 12)));
    wcheck("task_bar_at_the_bottom", rgb_max(px(500, H - 10)) < 60 && px(START_X - 12, START_Y - 12).b > 200, d);
    free(d);

    machine_type(&m, "echo hello\n");
    lines = wait_term("hello", 80, 25, 10);
    bool ok = lines != NULL;
    d = term_detail(80, 25, 0, 0);
    wcheck("typing_reaches_the_terminal", ok, d);
    free(d);

    machine_type(&m, "echo ");
    machine_press(&m, "alt_r");
    machine_type(&m, "gksrmf dlqfur");
    sleep_s(0.5);
    struct lines shown = term_lines(80, 25);
    machine_press(&m, "alt_r");
    machine_type(&m, "\n");
    ok = wait_term("한글 입력", 80, 25, 10) != NULL;
    d = term_detail(80, 25, 0, 0);
    wcheck("hangul_typed_in_a_window", ok, d);
    free(d);
    bool typed = false;
    for (size_t i = 0; i < shown.n; i++) typed |= ends_with(shown.v[i], "echo 한글 입력");
    d = lines_tail(&shown, 2);
    wcheck("syllable_being_typed_is_shown", typed, d);
    free(d);
    lines_free(&shown);

    pointer_click(&m, START_X, START_Y, 1);
    pixels();
    wcheck("launcher_opens", near(px(SEARCH_X, SEARCH_Y), SEARCH_BG, 6), rgb_str(px(SEARCH_X, SEARCH_Y)));
    pointer_click(&m, tile_x(1), tile_y(1), 1);
    int cx = CLOCK[0] + CLOCK[2] / 2, cy = CLOCK[1] + 120;
    ok = wait_share(&(struct share_wait){cx - 40, cy + 40, 15, 0.6, 0}, 10);
    pixels();
    d = xasprintf("%g", white_share(&px_img, cx - 40, cy + 40, 15));
    wcheck("launcher_starts_the_clock", ok, d);
    free(d);
    wcheck("launcher_closes_after_a_pick", !near(px(SEARCH_X, SEARCH_Y), SEARCH_BG, 6), rgb_str(px(SEARCH_X, SEARCH_Y)));
    d = xasprintf("%s\n%s", rgb_str(px(CLOCK[0] + 40, CLOCK[1] - 29)), rgb_str(px(400, TERM[1] - 29)));
    wcheck("new_window_gets_focus",
           is_focused_title(px(CLOCK[0] + 40, CLOCK[1] - 29)) && !is_focused_title(px(400, TERM[1] - 29)), d);
    free(d);

    pointer_drag(&m, CLOCK[0] + 60, CLOCK[1] - 12, CLOCK[0] + 260, CLOCK[1] + 88);
    int nx = CLOCK[0] + 200, ny = CLOCK[1] + 100;
    pixels();
    double moved = white_share(&px_img, nx + 120 - 40, ny + 120 + 40, 15);
    d = xasprintf("%g", moved);
    wcheck("dragging_the_title_moves_the_window", moved > 0.6, d);
    free(d);

    machine_press(&m, "alt-tab");
    sleep_s(0.5);
    pixels();
    d = xasprintf("%s\n%s", rgb_str(px(200, TERM[1] - 29)), rgb_str(px(nx + 40, ny - 29)));
    wcheck("alt_tab_brings_up_the_next_window",
           is_focused_title(px(200, TERM[1] - 29)) && !is_focused_title(px(nx + 40, ny - 29)), d);
    free(d);

    /* Resize the terminal by its corner: 80x25 becomes 88x27. */
    int gx = TERM[0] + TERM[2] - 6, gy = TERM[1] + TERM[3] - 6;
    pointer_drag(&m, gx, gy, gx + 72, gy + 40);
    sleep_s(1);
    char xs[87];
    memset(xs, 'x', 86);
    xs[86] = 0;
    char *cmd = xasprintf("echo %s\n", xs);
    machine_type(&m, cmd);
    free(cmd);
    ok = wait_term(xs, 88, 27, 10) != NULL;
    d = term_detail(88, 27, 0, 3);
    wcheck("resizing_the_terminal_widens_its_lines", ok, d);
    free(d);

    /* Shrink it again: the part it no longer covers shows the desktop, not
       what the larger picture left there. */
    pointer_drag(&m, gx + 72, gy + 40, gx - 200, gy - 150);
    sleep_s(1.5);
    pixels();
    struct rgb inside = px(TERM[0] + 300, TERM[1] + 150);
    struct rgb vacated[3] = {px(gx - 100, gy + 20), px(gx - 20, gy - 60), px(gx + 40, gy + 30)};
    d = xasprintf("%s\n%s\n%s\n%s", rgb_str(inside), rgb_str(vacated[0]), rgb_str(vacated[1]), rgb_str(vacated[2]));
    wcheck("shrinking_a_window_repaints_what_it_left",
           !rgb_eq(vacated[0], inside) && !rgb_eq(vacated[1], inside) && !rgb_eq(vacated[2], inside), d);
    free(d);

    /* The clock's X closes it; the terminal stays. */
    pointer_click(&m, nx + CLOCK[2] - 15, ny - 16, 1);
    ok = wait_share(&(struct share_wait){nx + 120 - 40, ny + 120 + 40, 15, 0, 0.2}, 10);
    d = xasprintf("%g", white_share(pixels(), nx + 80, ny + 160, 15));
    wcheck("close_button_closes_the_window", ok, d);
    free(d);

    /* Searching: 그림 typed in Hangul finds 그림판, and Enter starts it. */
    launch("rmfla");
    int canvas_y = PAINT_Y + 34;
    ok = wait_white(PAINT_X + 300, canvas_y + 200, 10);
    pixels();
    wcheck("launcher_search_starts_the_paint_program", ok, rgb_str(px(PAINT_X + 300, canvas_y + 200)));
    pointer_drag(&m, PAINT_X + 100, canvas_y + 150, PAINT_X + 400, canvas_y + 150);
    sleep_s(0.5);
    pixels();
    int dark = 0;
    for (int x = PAINT_X + 120; x < PAINT_X + 380; x += 10) dark += rgb_max(px(x, canvas_y + 150)) < 60;
    d = xasprintf("%d\n%s", dark, rgb_str(px(PAINT_X + 200, canvas_y + 150)));
    wcheck("dragging_in_a_window_draws", dark >= 24, d);
    free(d);

    /* The text editor, found by 편집 (typed in Hangul): a line of Latin, a
       line of Hangul, Ctrl+S, and Enter for the name it offers
       (~/새 문서.txt); Alt+F4 closes it. */
    launch("vuswlq");
    sleep_s(3);
    snap("editor-open");
    machine_type(&m, "abc 123\n");
    machine_press(&m, "alt_r");
    machine_type(&m, "dkssud");
    machine_press(&m, "ctrl-s");            /* finishes 녕 on its way */
    sleep_s(1);
    snap("editor-saveas");
    machine_press(&m, "alt_r");
    machine_type(&m, "\n");
    sleep_s(1.5);
    snap("editor-saved");
    machine_press(&m, "alt-f4");
    sleep_s(1);
    /* The file manager, found by 파일: it opens the home folder; typing 새
       jumps to the new file, Delete puts it in the trash. */
    launch("vkdlf");
    sleep_s(3);
    machine_press(&m, "alt_r");
    machine_type(&m, "to");                /* ㅅ ㅐ: 새 */
    machine_press(&m, "alt_r");             /* finishes 새: the jump */
    sleep_s(0.5);
    snap("files-jump");
    machine_press(&m, "delete");
    sleep_s(1.5);
    snap("files-deleted");

    /* Terminals that end and new ones from the launcher: each new one opens
       with a shell.  The terminal runs as the desktop's user, and the
       number of the pty it leaves is the next one's again, so its
       /dev/pts/N has to go even though that user cannot remove it. */
    int reopened = 0;
    char *why = xstrdup("");
    for (int round = 0; round < 3; round++) {
        size_t mark = serial_len();
        launch("xjalsjf");                     /* 터미널 */
        int tx, ty;
        if (!wait_window("터미널", mark, &tx, &ty, 15)) {
            free(why);
            why = xasprintf("round %d: no terminal window", round);
            break;
        }
        term_org[0] = tx, term_org[1] = ty;
        if (!wait_term(NULL, 80, 25, 20)) {
            char *t = term_detail(80, 25, 3, 0);
            free(why);
            why = xasprintf("round %d: no shell in the window at %d %d\n%s", round, tx, ty, t);
            free(t);
            break;
        }
        machine_type(&m, "exit\n");            /* the window goes with its shell */
        sleep_s(1.5);
        reopened++;
    }
    term_org[0] = TERM[0], term_org[1] = TERM[1];
    wcheck("a_terminal_opens_again_after_one_ended", reopened == 3, why);
    free(why);

    machine_press(&m, "ctrl-alt-backspace");
    struct lines con = machine_wait_for(&m, glyphs, two_prompts, NULL, 15);
    struct lines nb = lines_nonblank(&con);
    d = lines_tail(&nb, 2);
    wcheck("ctrl_alt_backspace_returns_to_the_console", nb.n && starts_with(nb.v[nb.n - 1], PROMPT), d);
    free(d);
    lines_free(&nb), lines_free(&con);
    machine_type(&m, "echo back\n");
    con = machine_wait_for(&m, glyphs, pred_line, "back", 10);
    d = lines_tail_nonblank(&con, 3);
    wcheck("console_works_again", lines_has(&con, "back"), d);
    free(d);
    lines_free(&con);
    /* the apps ran as the user: their files are in the user's home */
    machine_type(&m, "cat /home/user/.local/share/Trash/files/*.txt; ls /home/user/*.txt; echo done\n");
    con = machine_wait_for(&m, glyphs, pred_line, "done", 10);
    nb = lines_nonblank(&con);
    d = lines_tail(&nb, 6);
    wcheck("the_editor_saves_what_was_typed", lines_has(&con, "abc 123") && lines_has(&con, "안녕"), d);
    bool gone = false;
    for (size_t i = nb.n > 4 ? nb.n - 4 : 0; i < nb.n; i++) gone |= has(nb.v[i], "/home/user/*.txt") || has(nb.v[i], "없");
    wcheck("the_file_manager_puts_files_in_the_trash", lines_has(&con, "abc 123") && gone, d);
    free(d);
    lines_free(&nb), lines_free(&con);

    /* A terminal that cannot get a pty (DTERM_PTMX names one that is not
       there yet) keeps its window and says so; once there is one, Enter
       starts the shell.  A program that cannot run at all gets a notice on
       the task bar.  dwin goes on through both. */
    machine_type(&m, "echo '#!/bin/sh' > /tmp/later; echo 'sleep 6; ln -s /dev/ptmx /tmp/ptmx' >> /tmp/later; "
                     "chmod 755 /tmp/later\n");
    sleep_s(1);
    size_t mark = serial_len();
    machine_type(&m, "DTERM_PTMX=/tmp/ptmx DWIN_DEBUG=/dev/ttyS0 dwin -e /bin/dterm -e /tmp/later "
                     "-e /bin/no-such-program\n");
    lines = wait_term("터미널을 시작하지 못했습니다", 80, 25, 20);
    d = term_detail(80, 25, 3, 0);
    wcheck("a_terminal_without_a_pty_says_so", lines && lines_has(lines, "pty: No such file or directory"), d);
    free(d);
    char *ser = machine_serial(&m);
    bool told = strstr(ser + (strlen(ser) > mark ? mark : strlen(ser)), "dwin: failed to start no-such-program") != NULL;
    free(ser);
    wcheck("a_program_that_cannot_run_gets_a_notice", told, "no \"dwin: failed to start\" on the serial line");
    sleep_s(7);                                 /* /tmp/later made the pty there */
    machine_type(&m, "\n");
    lines = wait_term(NULL, 80, 25, 20);
    d = term_detail(80, 25, 3, 0);
    wcheck("enter_tries_the_terminal_again", lines != NULL, d);
    free(d);
    machine_press(&m, "ctrl-alt-backspace");
    sleep_s(2);
    machine_type(&m, "echo back again\n");
    con = machine_wait_for(&m, glyphs, pred_line, "back again", 15);
    d = lines_tail_nonblank(&con, 3);
    wcheck("the_desktop_ends_only_when_asked", lines_has(&con, "back again"), d);
    free(d);
    lines_free(&con);

    machine_stop(&m);
    remove_tree(tmp);
    printf("wintest: %d개 중 %d개 통과, %d개 실패\n", checks_total, checks_total - checks_bad, checks_bad);
    return checks_bad ? 1 : 0;
}

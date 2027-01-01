/*
 * dterm: a terminal in a window.
 *
 * It runs the shell (or the program given) on a pty and shows it with the
 * same terminal emulator as the text console, kernel/core/term.c, built
 * here a second time for user space.  So escape sequences, colours, wide
 * Hangul cells and the Hangul being typed at the cursor behave exactly as
 * on the console.  Resizing the window changes the terminal's size and
 * tells the program (TIOCSWINSZ, which sends SIGWINCH).
 *
 * When no pty can be had (or no process made), the window stays and says
 * why; Enter tries again.  DTERM_PTMX=path opens that instead of
 * /dev/ptmx (the tests use it).
 *
 * usage: dterm [PROGRAM [ARG]...]   default: the login shell of /etc/passwd
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include "../settings/settings.h"

/* The console's terminal emulator, compiled for user space. */
#include <kernel/term.h>

#define CW 8                    /* a cell, in pixels */
#define CH FONT_H
#define PAD 4                   /* margin around the text */

static const uint32_t palette[16] = {
    0x101418, 0xd2504b, 0x5fae5f, 0xd7a84a, 0x4a86c8, 0xa86cc4, 0x44a8b0, 0xc8ccd0,
    0x5c6670, 0xff7a70, 0x8fd88a, 0xffd36e, 0x7cb4ff, 0xd29af0, 0x7ad8de, 0xffffff,
};

static dw_window *win;
static struct screen scr;
static struct term term;
static struct cell *grid;
static int master = -1;
static pid_t child;
static bool login_shell;         /* the shell from /etc/passwd: started as "-fish" */
#define DSH "/usr/lib/ditto/bin/dsh"
static bool focused = true;
static rect dirty;              /* in the picture; flushed after each batch */
static int cur_x = -1, cur_y, cur_w;    /* where the cursor is drawn */

static void touch(rect r)
{
    dirty = rect_empty(dirty) ? r : rect_or(dirty, r);
}

static rect cell_rect(int x, int y, int w)
{
    return mkrect(PAD + x * CW, PAD + y * CH, w * CW, CH);
}

static void s_put(struct screen *s, int x, int y, uint32_t ch, struct cell_attr a, int width)
{
    rect r = cell_rect(x, y, width);
    uint32_t fg = palette[a.fg & 15], bg = palette[a.bg & 15];
    fill(&win->pic, r, bg);
    if (ch && ch != ' ') draw_char(&win->pic, r.x, r.y, ch, fg, 0xFF000000, r);
    touch(r);
}

static void s_move_rows(struct screen *s, int dst, int src, int n)
{
    surface *p = &win->pic;
    int y0 = PAD + dst * CH, y1 = PAD + src * CH, h = n * CH;
    if (dst < src)
        for (int i = 0; i < h; i++)
            memmove(p->px + (long)(y0 + i) * p->stride, p->px + (long)(y1 + i) * p->stride, p->w * 4);
    else
        for (int i = h - 1; i >= 0; i--)
            memmove(p->px + (long)(y0 + i) * p->stride, p->px + (long)(y1 + i) * p->stride, p->w * 4);
    touch(mkrect(0, y0, p->w, h));
    /* The drawn cursor moved with its row: the emulator moves it again. */
    if (cur_x >= 0 && cur_y >= dst && cur_y < dst + n) cur_x = -1;
}

/* Draw the cell at (x, y) again from the grid, without the cursor. */
static void redraw_cell(int x, int y)
{
    if (x < 0 || y < 0 || x >= scr.cols || y >= scr.rows) return;
    struct cell c = grid[y * scr.cols + x];
    if (c.flags & CELL_CONT && x > 0) {
        x--;
        c = grid[y * scr.cols + x];
    }
    struct cell_attr a = { c.fg, c.bg };
    s_put(&scr, x, y, c.ch, a, c.flags & CELL_WIDE ? 2 : 1);
}

static void s_cursor(struct screen *s, int x, int y, bool visible, int width)
{
    if (cur_x >= 0) {
        redraw_cell(cur_x, cur_y);
        if (cur_w == 2) redraw_cell(cur_x + 1, cur_y);
    }
    cur_x = -1;
    if (!visible) return;
    cur_x = x;
    cur_y = y;
    cur_w = width;
    rect r = cell_rect(x, y, width);
    uint32_t c = focused ? 0xe8edf2 : 0x7c8794;
    if (!focused) frame(&win->pic, r, c);
    else if (s->cursor_tall) fill(&win->pic, mkrect(r.x, r.y + CH / 2, r.w, CH / 2), c);
    else fill(&win->pic, mkrect(r.x, r.y + CH - 3, r.w, 2), c);
    touch(r);
}

static void reply(struct term *t, const char *s, size_t n)
{
    if (write(master, s, n) < 0) { /* the program is gone; noticed on read */ }
}

static void flush(void)
{
    if (rect_empty(dirty)) return;
    dw_damage(win, dirty);
    dirty = mkrect(0, 0, 0, 0);
}

/* (Re)build the terminal for the window's current picture, keeping as
 * much of the text as fits, anchored at the cursor's line. */
static void layout(void)
{
    int cols = (win->pic.w - 2 * PAD) / CW, rows = (win->pic.h - 2 * PAD) / CH;
    if (cols < 10) cols = 10;
    if (rows < 3) rows = 3;
    struct cell *old = grid;
    int ocols = scr.cols, orows = scr.rows, ox = term.x, oy = term.y;
    grid = calloc((size_t)cols * rows, sizeof *grid);
    if (!grid) { perror("dterm"); exit(1); }
    scr.cols = cols;
    scr.rows = rows;
    uint32_t overlay = term.overlay;
    term_init(&term, &scr, grid);
    term.reply = reply;
    fill(&win->pic, surface_rect(&win->pic), palette[0]);
    cur_x = -1;
    if (old) {
        int shift = oy >= rows ? oy - rows + 1 : 0;      /* keep the cursor's line */
        for (int y = 0; y < rows && y + shift < orows; y++)
            for (int x = 0; x < cols && x < ocols; x++) {
                struct cell c = old[(y + shift) * ocols + x];
                if ((c.flags & CELL_WIDE) && x == cols - 1) c = (struct cell){ ' ', 7, 0, 0, 0 };
                grid[y * cols + x] = c;
            }
        free(old);
        term.x = ox < cols ? ox : cols - 1;
        term.y = oy - shift;
    }
    term_redraw(&term);
    if (overlay) term_set_overlay(&term, overlay);
    touch(surface_rect(&win->pic));
    struct winsize ws = { (unsigned short)rows, (unsigned short)cols, (unsigned short)win->pic.w,
                          (unsigned short)win->pic.h };
    if (master >= 0) ioctl(master, TIOCSWINSZ, &ws);
}

/* Why the program is not running, shown in the window; the program to run. */
static char spawn_why[200];
static char **prog_argv;
static bool ever_started;

static bool spawn_failed(const char *what, int e)
{
    fprintf(stderr, "dterm: %s: %s\n", what, strerror(e));
    snprintf(spawn_why, sizeof spawn_why, "%s: %s", what, strerror(e));
    return false;
}

/* Start argv on a new pty; false (with spawn_why) when it cannot be. */
static bool spawn(char **argv)
{
    /* DTERM_PTMX: another multiplexer instead of /dev/ptmx (the tests) */
    const char *ptmx = getenv("DTERM_PTMX");
    master = ptmx && *ptmx ? open(ptmx, O_RDWR | O_NOCTTY | O_CLOEXEC) : posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master < 0 || grantpt(master) < 0 || unlockpt(master) < 0) {
        int e = errno;
        if (master >= 0) close(master);
        master = -1;
        return spawn_failed("pty", e);
    }
    char *name = ptsname(master);
    struct winsize ws = { (unsigned short)scr.rows, (unsigned short)scr.cols, 0, 0 };
    ioctl(master, TIOCSWINSZ, &ws);
    child = fork();
    if (child < 0) {
        int e = errno;
        child = 0;
        close(master);
        master = -1;
        return spawn_failed("fork", e);
    }
    if (child == 0) {
        setsid();
        int s = open(name, O_RDWR);
        if (s < 0) _exit(127);
        ioctl(s, TIOCSCTTY, 0);
        dup2(s, 0);
        dup2(s, 1);
        dup2(s, 2);
        if (s > 2) close(s);
        setenv("TERM", "linux", 1);
        unsetenv("DWIN_SOCKET_FD");
        signal(SIGPIPE, SIG_DFL);
        if (login_shell) {
            /* "-fish": a login shell, as a console or ssh starts it */
            static char dash[256];
            const char *b = strrchr(argv[0], '/');
            snprintf(dash, sizeof dash, "-%s", b ? b + 1 : argv[0]);
            const char *path = argv[0];
            argv[0] = dash;
            execv(path, argv);
            argv[0] = (char *)path;
        }
        execv(argv[0], argv);
        fprintf(stderr, "dterm: %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    fcntl(master, F_SETFL, O_NONBLOCK);
    ever_started = true;
    return true;
}

/* The window says what went wrong and how to go on: the terminal stays,
 * so a terminal that cannot start is not one that never appears. */
static void show_failure(void)
{
    char msg[512];
    int n = snprintf(msg, sizeof msg,
                     "\x1b[H\x1b[2J\x1b[1;31m터미널을 시작하지 못했습니다\x1b[0m\r\n%s\r\n\r\n"
                     "Enter: 다시 해 보기 · 창을 닫으면 끝납니다\r\n", spawn_why);
    if (n > (int)sizeof msg - 1) n = (int)sizeof msg - 1;
    term_write(&term, msg, (size_t)n);
}

static void retry(void)
{
    term_write(&term, "\x1b[H\x1b[2J", 7);
    if (!spawn(prog_argv)) show_failure();
}

static void send_bytes(const char *s, size_t n)
{
    while (n) {
        ssize_t k = write(master, s, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN) {
                struct pollfd p = { master, POLLOUT, 0 };
                poll(&p, 1, 200);
                continue;
            }
            return;
        }
        s += k;
        n -= (size_t)k;
    }
}

static void key(const struct dw_ev_key *k)
{
    if (!k->down) return;
    if (master < 0) {
        if (k->text[0] == '\r' && !k->text[1]) retry();
        return;
    }
    const char *seq = NULL;
    switch (k->code) {
    case KEY_UP: seq = "\x1b[A"; break;
    case KEY_DOWN: seq = "\x1b[B"; break;
    case KEY_RIGHT: seq = "\x1b[C"; break;
    case KEY_LEFT: seq = "\x1b[D"; break;
    case KEY_HOME: seq = "\x1b[H"; break;
    case KEY_END: seq = "\x1b[F"; break;
    case KEY_INSERT: seq = "\x1b[2~"; break;
    case KEY_DELETE: seq = "\x1b[3~"; break;
    case KEY_PAGEUP: seq = "\x1b[5~"; break;
    case KEY_PAGEDOWN: seq = "\x1b[6~"; break;
    case KEY_F1: seq = "\x1bOP"; break;
    case KEY_F2: seq = "\x1bOQ"; break;
    case KEY_F3: seq = "\x1bOR"; break;
    case KEY_F4: seq = "\x1bOS"; break;
    }
    if (seq) { send_bytes(seq, strlen(seq)); return; }
    if (!k->text[0]) return;
    char c = k->text[0];
    if ((k->mods & DW_MOD_CTRL) && !k->text[1]) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 1);
        else if (c >= '@' && c <= '_') c = (char)(c - '@');
        else if (c == ' ') c = 0;
        else if (c == '?') c = 0x7f;
        send_bytes(&c, 1);
        return;
    }
    if ((k->mods & DW_MOD_ALT) && !k->text[1]) {        /* Meta sends ESC first */
        char b[2] = { 0x1b, c };
        send_bytes(b, 2);
        return;
    }
    send_bytes(k->text, strlen(k->text));
}

static int child_status = -1;

static void reap(void)
{
    int st;
    if (child > 0 && waitpid(child, &st, WNOHANG) == child) {
        child_status = st;
        child = 0;
    }
}

int main(int argc, char **argv)
{
    /* The shell Settings chose for the terminal, else the login shell from
     * /etc/passwd (fish), started as a login shell; Ditto's dsh when missing. */
    static char shell[256];
    st_terminal_shell(shell, sizeof shell);
    char *dflt[] = { shell, NULL };
    char **prog = argc > 1 ? argv + 1 : dflt;
    login_shell = argc <= 1;
    if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        printf("사용법: dterm [프로그램 [인자]...]\n창 안의 터미널입니다. 프로그램을 주지 않으면 "
               "사용자의 로그인 셸(/etc/passwd에 적힌 것, 보통 fish)을 띄웁니다.\n");
        return 0;
    }
    if (dw_connect() < 0) {
        fprintf(stderr, "dterm: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    int cols = 80, rows = 25;
    win = dw_create(cols * CW + 2 * PAD, rows * CH + 2 * PAD, "터미널", 0);
    if (!win) { perror("dterm"); return 1; }
    scr.put = s_put;
    scr.move_rows = s_move_rows;
    scr.cursor = s_cursor;
    layout();
    prog_argv = prog;
    /* fish is the login shell Ditto means to give; where it is missing
     * (a disk made before it, whose one-time `pkg install fish` at boot
     * has not worked yet) the terminal says so, rather than opening a
     * bare sh without a word.  Only on a disk with the Linux programs,
     * where pkg can bring it. */
    if (login_shell && access("/usr/bin/fish", X_OK) != 0 && access("/usr/bin/apt-get", X_OK) == 0) {
        const char *b = strrchr(shell, '/');
        b = b ? b + 1 : shell;
        if (!strcmp(b, "sh") || !strcmp(b, "dsh") || !strcmp(b, "dash")) {
            static const char note[] =
                "\x1b[33mfish가 아직 깔리지 않아 sh로 엽니다. 깔기: pkg install fish "
                "(켤 때 자동으로 한 기록: /var/log/ditto-get-fish.log)\x1b[0m\r\n";
            term_write(&term, note, sizeof note - 1);
        }
    }
    if (!spawn(prog)) show_failure();
    flush();

    char title[DW_TITLE_MAX];
    snprintf(title, sizeof title, "터미널 — %s", strrchr(prog[0], '/') ? strrchr(prog[0], '/') + 1 : prog[0]);
    dw_set_title(win, title);

    for (;;) {
        struct pollfd p[2] = { { dw_fd(), POLLIN, 0 }, { master, POLLIN, 0 } };
        if (poll(p, 2, 500) < 0 && errno != EINTR) break;
        if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            char buf[4096];
            ssize_t n;
            int rounds = 0;
            while ((n = read(master, buf, sizeof buf)) > 0) {
                term_write(&term, buf, (size_t)n);
                if (++rounds == 16) break;              /* let the screen catch up */
            }
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                reap();
                if (!child) break;                      /* the program ended */
            }
        }
        dw_event ev;
        int r;
        while ((r = dw_poll(&ev)) > 0) {
            switch (ev.type) {
            case DW_EV_KEY: key(&ev.u.key); break;
            case DW_EV_PREEDIT: term_set_overlay(&term, ev.u.preedit.cp); break;
            case DW_EV_FOCUS:
                focused = ev.u.focus.focused;
                term_set_overlay(&term, 0);
                term_redraw(&term);
                break;
            case DW_EV_RESIZE: layout(); break;
            case DW_EV_CLOSE:
                if (child > 0) kill(-child, SIGHUP);
                goto out;
            }
        }
        if (r < 0) break;                               /* the server went away */
        reap();
        flush();
    }
out:
    if (child > 0) {
        kill(-child, SIGHUP);
        for (int i = 0; i < 20 && child; i++) { usleep(10000); reap(); }
    }
    dw_destroy(win);
    if (!ever_started) return 1;
    return child_status >= 0 && WIFEXITED(child_status) ? WEXITSTATUS(child_status) : 0;
}

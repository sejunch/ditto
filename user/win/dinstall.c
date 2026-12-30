/*
 * dinstall: the installer app ("Ditto 설치"), for a Ditto started from its
 * USB stick.
 *
 * It decides nothing about the disk itself.  Everything it shows comes
 * from `ditto install` (user/sbin/install.h): the disks and partitions
 * from `--list --porcelain`, the plan from `--dry-run --porcelain`, and
 * the typed confirmations from that plan's "confirm WHAT EXPECT" records,
 * which come from the same table the command asks from (plan_confirms).
 * The install itself is
 *
 *     settings --password-stdin install --disk D MODE... --porcelain
 *
 * with the password on the first input line and then exactly what the
 * person typed into each confirmation field; the command checks all of it
 * again (and the partition table once more before writing), so a mistake
 * here can only make it refuse.  What the app adds is only what it greys
 * out: a disk whose state is not ok (the stick, a mounted or read-only
 * disk), a partition the command gave a reason to refuse for mode (b),
 * and the Install button until every field reads its EXPECT exactly.
 *
 * Screens: the disks (three modes, and a separate step that only removes
 * the Windows Boot Manager, --windows-boot-only), the plan with the
 * confirmation fields, the progress (the command's "N. " step lines), and
 * the result, with the manual boot-entry steps when the firmware's entry
 * could not be written.
 *
 * DINSTALL_DEBUG=file: after every redraw, where each control is ("at NAME
 * x y w h on|off|sel") and the app's state, as DSETTINGS_DEBUG does for
 * Settings, so tools/dinstalltest.c can drive it without its layout.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"
#include "ui.h"
#include "../settings/settings.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define W0 900
#define H0 620
#define PAD 24
#define ROW 22
#define STATUS 30

static dw_window *win;
static char status[400];
static bool status_bad;

static void say(bool bad, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(bool bad, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status, sizeof status, fmt, ap);
    va_end(ap);
    status_bad = bad;
}

/* ---- the records ---- */

/* Split a record at its tabs (empty fields kept); the number of fields. */
static int split(char *line, char **f, int max)
{
    int n = 0;
    line[strcspn(line, "\n")] = 0;
    f[n++] = line;
    for (char *p = line; *p && n < max; p++)
        if (*p == '\t') {
            *p = 0;
            f[n++] = p + 1;
        }
    for (int i = n; i < max; i++) f[i] = "";
    return n;
}

struct prow {
    char dev[32], size[24], type[64], fs[32], name[96], flags[64], why[200];
    bool free;
    int free_no;                /* 1.. among the disk's free ranges, in order */
};

struct pdisk {
    char name[32], size[24], transport[16], model[64], state[16], why[200];
    int first, n;               /* its rows in rows[] */
};

#define MAX_DISKS 16
#define MAX_ROWS 256
static struct pdisk disks[MAX_DISKS];
static int ndisks;
static struct prow rows[MAX_ROWS];
static int nrows;
static int live = -1;           /* the "live" record: started from the stick */

static void row_from(struct prow *r, char **f)
{
    memset(r, 0, sizeof *r);
    st_copy(r->dev, sizeof r->dev, f[2]);
    st_copy(r->size, sizeof r->size, f[4]);
    st_copy(r->type, sizeof r->type, f[5]);
    st_copy(r->fs, sizeof r->fs, f[6]);
    st_copy(r->name, sizeof r->name, f[7]);
    st_copy(r->flags, sizeof r->flags, f[8]);
    st_copy(r->why, sizeof r->why, f[9]);
    r->free = !strcmp(r->type, "free");
}

static bool has_flag(const struct prow *r, const char *flag)
{
    char b[80];
    st_copy(b, sizeof b, r->flags);
    for (char *t = strtok(b, ","); t; t = strtok(NULL, ","))
        if (!strcmp(t, flag)) return true;
    return false;
}

/* ---- running the command ---- */

static char admin_pw[256];
static bool pw_needed;          /* settings asked for a password */

/* settings --password-stdin install ARGS: its input the password line and
 * then the lines of `more`; all it printed (stdout and stderr) in out.
 * Its exit status (-1: could not run). */
static int run_install(const char *const args[], const char *more, char *out, size_t len)
{
    const char *argv[24];
    int n = 0;
    argv[n++] = "settings";
    argv[n++] = "--password-stdin";
    argv[n++] = "install";
    for (int i = 0; args[i] && n < 23; i++) argv[n++] = args[i];
    argv[n] = NULL;
    out[0] = 0;
    int in[2], o[2];
    if (pipe2(in, O_CLOEXEC) < 0) return -1;
    if (pipe2(o, O_CLOEXEC) < 0) { close(in[0]); close(in[1]); return -1; }
    pid_t p = fork();
    if (p < 0) { close(in[0]); close(in[1]); close(o[0]); close(o[1]); return -1; }
    if (p == 0) {
        dup2(in[0], 0);
        dup2(o[1], 1);
        dup2(o[1], 2);
        signal(SIGPIPE, SIG_DFL);
        execv("/bin/settings", (char *const *)argv);
        _exit(127);
    }
    close(in[0]);
    close(o[1]);
    char buf[1024];
    int k = snprintf(buf, sizeof buf, "%s\n%s", admin_pw, more ? more : "");
    if (k > (int)sizeof buf - 1) k = (int)sizeof buf - 1;
    for (int w = 0; w < k;) {
        ssize_t r = write(in[1], buf + w, (size_t)(k - w));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        w += (int)r;
    }
    explicit_bzero(buf, sizeof buf);
    close(in[1]);
    size_t got = 0;
    for (;;) {
        char b[4096];
        ssize_t r = read(o[0], b, sizeof b);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        for (ssize_t i = 0; i < r && got + 1 < len; i++) out[got++] = b[i];
    }
    out[got] = 0;
    close(o[0]);
    int st;
    while (waitpid(p, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

/* The command's own complaint: its "ditto install: ..." or "settings: ..."
 * line, else its last line. */
static void complaint(const char *out, char *msg, size_t len)
{
    const char *p = strstr(out, "ditto install: ");
    if (!p) p = strstr(out, "settings: ");
    if (!p) {
        p = out + strlen(out);
        while (p > out && (p[-1] == '\n' || p[-1] == ' ')) p--;
        while (p > out && p[-1] != '\n') p--;
    }
    st_copy(msg, len, p);
    msg[strcspn(msg, "\n")] = 0;
    if (!msg[0]) st_copy(msg, len, "ditto install을 실행하지 못했습니다");
}

static bool wrong_password(int st, const char *out) { return st == 3 && strstr(out, "비밀번호"); }

/* ---- screens and their state ---- */

enum screen { SC_DISKS, SC_PLAN, SC_RUN, SC_DONE, SC_WINBOOT };
static enum screen scr = SC_DISKS;
enum mode { M_FREE, M_REPLACE, M_WHOLE };
static enum mode mode = M_FREE;
static int sel_disk = -1;
static int list_scroll, list_max; /* the disk list: pixels scrolled off the top, and the most */
static int sel_free;            /* M_FREE: the free range's number, 0 the largest */
static bool sel_part[MAX_ROWS]; /* M_REPLACE */
static bool winboot;            /* the plan and run are --windows-boot-only */

/* the plan */
static struct prow before[MAX_ROWS / 2], after[MAX_ROWS / 2];
static int nbefore, nafter;
static char dolines[16][240];
static int ndo;
#define MAX_CONFIRM 18
static struct { char what[240], expect[48]; ui_field f; } confirms[MAX_CONFIRM];
static int nconfirm, focus_cf;
static char plan_head[200];

/* the run */
static pid_t run_pid;
static int run_fd = -1;
static char run_out[65536];
static size_t run_len;
static int run_step;            /* the last "N. " step seen */
static char step_text[6][200];
static int run_status = -1;

/* the password question */
static struct { bool open; ui_field f; char err[200]; enum { PW_START, PW_INSTALL } then; } pwdlg;

/* what was drawn where */
enum hit_kind {
    H_MODE, H_DISK, H_ROW, H_NEXT, H_BACK, H_CONFIRM, H_INSTALL, H_PW_FIELD, H_PW_OK, H_PW_CANCEL,
    H_WINBOOT, H_WB_DISK, H_WB_NEXT, H_AGAIN, H_CLOSE, H_RELOAD,
};
struct hit { rect r; enum hit_kind kind; int a; bool on, sel; };
#define MAX_HITS 400
static struct hit hits[MAX_HITS];
static int nhits;

static void hit(rect r, enum hit_kind k, int a, bool on, bool sel)
{
    if (nhits < MAX_HITS) hits[nhits++] = (struct hit){ r, k, a, on, sel };
}

/* ---- loading ---- */

static void load_list(void)
{
    static char out[65536];
    const char *args[] = { "--list", "--porcelain", NULL };
    int st = run_install(args, NULL, out, sizeof out);
    ndisks = nrows = 0;
    sel_disk = -1;
    memset(sel_part, 0, sizeof sel_part);
    sel_free = 0;
    if (wrong_password(st, out)) {
        pw_needed = true;
        pwdlg.open = true;
        pwdlg.then = PW_START;
        ui_field_set(&pwdlg.f, "");
        st_copy(pwdlg.err, sizeof pwdlg.err, admin_pw[0] ? "비밀번호가 맞지 않습니다" : "");
        explicit_bzero(admin_pw, sizeof admin_pw);
        say(false, "관리자 비밀번호가 필요합니다");
        return;
    }
    if (st != 0) {
        char m[300];
        complaint(out, m, sizeof m);
        say(true, "%s", m);
        return;
    }
    int free_no = 0;
    for (char *line = strtok(out, "\n"); line; line = strtok(NULL, "\n")) {
        char *f[12];
        split(line, f, 12);
        if (!strcmp(f[0], "live")) live = atoi(f[1]);
        else if (!strcmp(f[0], "disk") && ndisks < MAX_DISKS) {
            struct pdisk *d = &disks[ndisks++];
            memset(d, 0, sizeof *d);
            st_copy(d->name, sizeof d->name, f[1]);
            st_copy(d->size, sizeof d->size, f[3]);
            st_copy(d->transport, sizeof d->transport, f[4]);
            st_copy(d->model, sizeof d->model, f[5]);
            st_copy(d->state, sizeof d->state, f[6]);
            st_copy(d->why, sizeof d->why, f[7]);
            d->first = nrows;
            free_no = 0;
        } else if (!strcmp(f[0], "row") && !strcmp(f[1], "list") && ndisks && nrows < MAX_ROWS) {
            struct prow *r = &rows[nrows++];
            row_from(r, f);
            if (r->free) r->free_no = ++free_no;
            disks[ndisks - 1].n++;
        }
    }
    say(false, live == 1 ? "설치할 디스크와 방법을 고르세요" : "USB로 켠 Ditto가 아닙니다. 설치는 USB로 켠 Ditto에서 하세요");
}

/* May the disk be chosen at all, and for which modes. */
static bool disk_usable(const struct pdisk *d) { return !strcmp(d->state, "ok") || !strcmp(d->state, "nogpt"); }
static bool disk_mode_ok(const struct pdisk *d, enum mode m)
{
    if (!strcmp(d->state, "ok")) return true;
    return !strcmp(d->state, "nogpt") && m == M_WHOLE;
}
/* May this row be picked in this mode (on a usable disk)? */
static bool row_pickable(const struct prow *r, enum mode m)
{
    if (m == M_FREE) return r->free;
    if (m == M_REPLACE) return !r->free && !r->why[0];
    return false;
}

/* The arguments of the plan the screen describes (for the dry run and
 * then the install, the same). */
static int plan_args(const char **a, char *buf, size_t blen)
{
    int n = 0;
    const struct pdisk *d = &disks[sel_disk];
    a[n++] = "--disk";
    a[n++] = d->name;
    if (winboot) {
        a[n++] = "--windows-boot-only";
    } else if (mode == M_FREE) {
        a[n++] = "--free";
        if (sel_free) {
            snprintf(buf, blen, "%d", sel_free);
            a[n++] = buf;
        }
    } else if (mode == M_REPLACE) {
        a[n++] = "--replace";
        buf[0] = 0;
        for (int i = 0; i < d->n; i++)
            if (sel_part[d->first + i]) {
                size_t l = strlen(buf);
                snprintf(buf + l, blen - l, "%s%s", l ? "," : "", rows[d->first + i].dev);
            }
        a[n++] = buf;
    } else {
        a[n++] = "--whole";
    }
    a[n++] = "--porcelain";
    a[n] = NULL;
    return n;
}

static bool plan_ready(void)
{
    if (sel_disk < 0 || !disk_usable(&disks[sel_disk])) return false;
    const struct pdisk *d = &disks[sel_disk];
    if (winboot) {
        for (int i = 0; i < d->n; i++)
            if (has_flag(&rows[d->first + i], "esp")) return !strcmp(d->state, "ok");
        return false;
    }
    if (!disk_mode_ok(d, mode)) return false;
    if (mode == M_REPLACE) {
        for (int i = 0; i < d->n; i++)
            if (sel_part[d->first + i]) return true;
        return false;
    }
    return true;
}

/* The dry run: the plan's records, or what the command refused. */
static void load_plan(void)
{
    static char out[65536];
    const char *a[12];
    char buf[400];
    int n = plan_args(a, buf, sizeof buf);
    a[n++] = "--dry-run";
    a[n] = NULL;
    int st = run_install(a, NULL, out, sizeof out);
    if (st != 0) {
        char m[300];
        complaint(out, m, sizeof m);
        say(true, "%s", m);
        return;
    }
    nbefore = nafter = ndo = nconfirm = 0;
    plan_head[0] = 0;
    for (char *line = strtok(out, "\n"); line; line = strtok(NULL, "\n")) {
        char *f[12];
        split(line, f, 12);
        if (!strcmp(f[0], "plan")) snprintf(plan_head, sizeof plan_head, "%s  %s  %s  %s", f[1], f[2], f[3], f[4]);
        else if (!strcmp(f[0], "row") && !strcmp(f[1], "before") && nbefore < MAX_ROWS / 2) row_from(&before[nbefore++], f);
        else if (!strcmp(f[0], "row") && !strcmp(f[1], "after") && nafter < MAX_ROWS / 2) row_from(&after[nafter++], f);
        else if (!strcmp(f[0], "do") && ndo < 16) st_copy(dolines[ndo++], sizeof dolines[0], f[1]);
        else if (!strcmp(f[0], "confirm") && nconfirm < MAX_CONFIRM) {
            st_copy(confirms[nconfirm].what, sizeof confirms[0].what, f[1]);
            st_copy(confirms[nconfirm].expect, sizeof confirms[0].expect, f[2]);
            ui_field_set(&confirms[nconfirm].f, "");
            nconfirm++;
        }
    }
    if (!nconfirm) {
        say(true, "명령이 확인할 것을 주지 않았습니다. 설치하지 않습니다");
        return;
    }
    focus_cf = 0;
    scr = SC_PLAN;
    say(false, "계획을 읽고, 확인 칸마다 적힌 그대로 적으세요");
}

static bool all_typed(void)
{
    if (!nconfirm) return false;
    for (int i = 0; i < nconfirm; i++)
        if (strcmp(confirms[i].f.s, confirms[i].expect) || confirms[i].f.pre) return false;
    return true;
}

/* ---- the install ---- */

static void start_run(void)
{
    if (!all_typed()) return;
    const char *a[12];
    char buf[400];
    plan_args(a, buf, sizeof buf);
    const char *argv[24];
    int n = 0;
    argv[n++] = "settings";
    argv[n++] = "--password-stdin";
    argv[n++] = "install";
    for (int i = 0; a[i]; i++) argv[n++] = a[i];
    argv[n] = NULL;
    int in[2], o[2];
    if (pipe2(in, O_CLOEXEC) < 0) return;
    if (pipe2(o, O_CLOEXEC) < 0) { close(in[0]); close(in[1]); return; }
    pid_t p = fork();
    if (p < 0) { close(in[0]); close(in[1]); close(o[0]); close(o[1]); say(true, "실행하지 못했습니다"); return; }
    if (p == 0) {
        dup2(in[0], 0);
        dup2(o[1], 1);
        dup2(o[1], 2);
        signal(SIGPIPE, SIG_DFL);
        execv("/bin/settings", (char *const *)argv);
        _exit(127);
    }
    close(in[0]);
    close(o[1]);
    /* the password, then exactly what was typed, a line each */
    char b[2048];
    int k = snprintf(b, sizeof b, "%s\n", admin_pw);
    for (int i = 0; i < nconfirm && k < (int)sizeof b - 64; i++) k += snprintf(b + k, sizeof b - (size_t)k, "%s\n", confirms[i].f.s);
    for (int w = 0; w < k;) {
        ssize_t r = write(in[1], b + w, (size_t)(k - w));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        w += (int)r;
    }
    explicit_bzero(b, sizeof b);
    close(in[1]);
    fcntl(o[0], F_SETFL, O_NONBLOCK);
    run_pid = p;
    run_fd = o[0];
    run_len = 0;
    run_out[0] = 0;
    run_step = 0;
    run_status = -1;
    memset(step_text, 0, sizeof step_text);
    scr = SC_RUN;
    say(false, winboot ? "윈도우 부팅을 지우는 중입니다" : "설치하는 중입니다. 끝날 때까지 끄지 마세요");
}

/* The "N. what" lines seen so far. */
static void scan_steps(void)
{
    char *p = run_out;
    while ((p = strchr(p, '\n'))) {
        p++;
        if (p[0] >= '1' && p[0] <= '5' && p[1] == '.' && p[2] == ' ') {
            int k = p[0] - '0';
            size_t l = strcspn(p, "\n");
            if (k > run_step && p[l] == '\n') {
                run_step = k;
                snprintf(step_text[k], sizeof step_text[0], "%.*s", (int)(l < 190 ? l : 190), p);
            }
        }
    }
}

/* Read what the command wrote; true if anything changed. */
static bool poll_run(void)
{
    if (run_fd < 0) return false;
    bool any = false;
    for (;;) {
        char b[4096];
        ssize_t r = read(run_fd, b, sizeof b);
        if (r > 0) {
            size_t take = (size_t)r;
            if (run_len + take >= sizeof run_out) take = sizeof run_out - 1 - run_len;
            memcpy(run_out + run_len, b, take);
            run_len += take;
            run_out[run_len] = 0;
            any = true;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) break;
        /* the end */
        close(run_fd);
        run_fd = -1;
        int st;
        while (waitpid(run_pid, &st, 0) < 0 && errno == EINTR) {}
        run_status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
        scan_steps();
        if (wrong_password(run_status, run_out)) {
            explicit_bzero(admin_pw, sizeof admin_pw);
            pwdlg.open = true;
            pwdlg.then = PW_INSTALL;
            ui_field_set(&pwdlg.f, "");
            st_copy(pwdlg.err, sizeof pwdlg.err, "비밀번호가 맞지 않습니다");
            scr = SC_PLAN;
            say(true, "비밀번호가 맞지 않습니다. 아무것도 쓰지 않았습니다");
            return true;
        }
        scr = SC_DONE;
        bool ok = run_status == 0 && strstr(run_out, "끝났습니다");
        if (ok) say(false, winboot ? "윈도우 부팅을 지웠습니다" : "설치가 끝났습니다");
        else {
            char m[300];
            complaint(run_out, m, sizeof m);
            say(true, "%s", m);
        }
        return true;
    }
    if (any) scan_steps();
    return any;
}

static bool run_ok(void) { return run_status == 0 && strstr(run_out, "끝났습니다"); }

/* ---- drawing ---- */

static uint32_t mix_c(uint32_t a, uint32_t b, int k)
{
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) {
        int x = (int)(a >> s & 255), y = (int)(b >> s & 255);
        o |= (uint32_t)(x + (y - x) * k / 256) << s;
    }
    return o;
}

static void text_in(surface *s, int x, int y, int w, const char *t, uint32_t c, rect clip)
{
    char b[512];
    text_fit(t, w, b, sizeof b);
    draw_text(s, x, y, b, c, clip);
}

static void button(surface *s, rect r, const char *label, bool on, bool enabled, enum hit_kind k, int a)
{
    ui_button(s, r, label, on, enabled);
    hit(r, k, a, enabled, on);
}

/* A partition row: device, size, type, file system, name, marks, why. */
static void draw_prow(surface *s, int x, int y, int w, const struct prow *r, bool pickable, bool picked, bool show_why,
                      bool compact, rect clip)
{
    uint32_t c = pickable || !show_why ? UI_TEXT : ui_pal.disabled;
    if (picked) fill_round(s, mkrect(x - 6, y - 3, w + 12, ROW - 2), 4, 0xFF000000 | UI_SELECT, CORNERS_ALL);
    if (has_flag(r, "new")) fill_round(s, mkrect(x - 6, y - 3, w + 12, ROW - 2), 4, 0xFF000000 | mix_c(UI_BG, 0x10b981, 50), CORNERS_ALL);
    if (r->free) {
        text_in(s, x, y, w, compact ? "(빈 공간)" : "(빈 공간)", c, clip);
        draw_text(s, x + (compact ? 96 : 130), y, r->size, c, clip);
        return;
    }
    const char *dev = r->dev;
    text_in(s, x, y, compact ? 92 : 126, dev, c, clip);
    draw_text(s, x + (compact ? 96 : 130), y, r->size, c, clip);
    char t[300];
    const char *mark = has_flag(r, "esp") ? "EFI" : has_flag(r, "windows") ? "윈도우" : has_flag(r, "linux") ? "리눅스"
                       : has_flag(r, "ditto") ? "Ditto" : "";
    if (compact) {
        snprintf(t, sizeof t, "%s%s%s", r->type, r->fs[0] && strcmp(r->fs, "-") ? " · " : "", strcmp(r->fs, "-") ? r->fs : "");
        text_in(s, x + 180, y, w - 180, t, c, clip);
        return;
    }
    snprintf(t, sizeof t, "%s%s%s", r->type, r->fs[0] && strcmp(r->fs, "-") ? " · " : "", strcmp(r->fs, "-") ? r->fs : "");
    text_in(s, x + 220, y, 250, t, c, clip);
    if (mark[0]) draw_text(s, x + 480, y, mark, has_flag(r, "windows") ? 0x2563eb : UI_MUTED, clip);
    if (show_why && r->why[0]) text_in(s, x + 550, y, w - 550, r->why, mix_c(UI_DANGER, UI_BG, 60), clip);
    else if (r->name[0]) text_in(s, x + 550, y, w - 550, r->name, UI_MUTED, clip);
}

static void draw_title(surface *s, const char *t, const char *sub, rect clip)
{
    draw_text_scaled(s, PAD, 16, t, UI_TEXT, 2, clip);
    if (sub) text_in(s, PAD, 56, s->w - 2 * PAD, sub, UI_MUTED, clip);
}

static void draw_disks(surface *s, rect clip)
{
    draw_title(s, winboot ? "윈도우 부팅 지우기" : "Ditto 설치",
               winboot ? "설치를 마친 디스크의 EFI 시스템 파티션에서 \\EFI\\Microsoft 와 \"Windows Boot Manager\" 항목을 지웁니다"
                       : "USB로 켠 Ditto를 이 컴퓨터의 디스크에 설치합니다. 디스크를 쓰는 일은 모두 ditto install이 다시 확인합니다",
               clip);
    int y = 86;
    if (!winboot) {
        static const char *const names[] = { "빈 공간에", "고른 파티션 자리에", "디스크 전체" };
        for (int m = 0; m < 3; m++)
            button(s, mkrect(PAD + m * 178, y, 170, 32), names[m], mode == (enum mode)m, true, H_MODE, m);
        button(s, mkrect(s->w - PAD - 190, y, 190, 32), "윈도우 부팅 지우기…", false, true, H_WINBOOT, 0);
        y += 42;
        static const char *const help[] = {
            "다른 파티션은 그대로 두고 빈 공간에 넣습니다. 빈 공간을 고르지 않으면 가장 큰 곳입니다",
            "고른 파티션(예: 윈도우)을 지우고 그 자리에 넣습니다. EFI 시스템 파티션과 리눅스 파티션은 고를 수 없습니다",
            "디스크의 모든 것을 지우고 Ditto만 넣습니다",
        };
        text_in(s, PAD, y, s->w - 2 * PAD, help[mode], UI_MUTED, clip);
        y += 28;
    } else {
        button(s, mkrect(PAD, y, 160, 32), "설치로 돌아가기", false, true, H_BACK, 0);
        y += 46;
    }
    /* the disks and their rows scroll between here and the Next button (a
       disk with many partitions); only whole rows are drawn and hit */
    int top = y, bottom = s->h - STATUS - 56, total = 0;
    for (int i = 0; i < ndisks; i++) total += 32 + disks[i].n * ROW + 10;
    list_max = total > bottom - top ? total - (bottom - top) : 0;
    if (list_scroll > list_max) list_scroll = list_max;
    if (list_scroll < 0) list_scroll = 0;
    y = top - list_scroll;
    for (int i = 0; i < ndisks; i++) {
        const struct pdisk *d = &disks[i];
        bool usable = winboot ? !strcmp(d->state, "ok") : disk_usable(d) && disk_mode_ok(d, mode);
        bool chosen = i == sel_disk;
        rect hr = mkrect(PAD - 6, y - 4, s->w - 2 * PAD + 12, 28);
        if (hr.y < top - 4 || hr.y + hr.h > bottom) {
            y += 32;
            goto rows;
        }
        fill_round(s, hr, 6, 0xFF000000 | (chosen ? UI_SELECT : UI_PANEL), CORNERS_ALL);
        char t[300];
        snprintf(t, sizeof t, "%s   %s   %s   %s", d->name, d->size, d->transport, d->model);
        uint32_t c = usable ? UI_TEXT : ui_pal.disabled;
        text_in(s, PAD + 4, y + 2, 420, t, c, clip);
        if (!usable && d->why[0]) text_in(s, PAD + 440, y + 2, s->w - 2 * PAD - 450, d->why, mix_c(UI_DANGER, UI_BG, 60), clip);
        else if (!usable && !strcmp(d->state, "nogpt")) text_in(s, PAD + 440, y + 2, s->w - 2 * PAD - 450, "GPT가 없어 디스크 전체만 됩니다", UI_MUTED, clip);
        hit(hr, H_DISK, i, usable, chosen);
        y += 32;
    rows:
        for (int k = 0; k < d->n; k++, y += ROW) {
            if (y - 3 < top - 4 || y - 3 + ROW > bottom) continue;
            int ri = d->first + k;
            const struct prow *r = &rows[ri];
            bool pick = usable && !winboot && row_pickable(r, mode);
            bool picked = chosen && ((mode == M_FREE && r->free && r->free_no == sel_free) || (mode == M_REPLACE && sel_part[ri]));
            if (winboot) picked = false;
            draw_prow(s, PAD + 20, y, s->w - 2 * PAD - 26, r, pick, picked && !winboot, !winboot && mode == M_REPLACE, false, clip);
            hit(mkrect(PAD + 14, y - 3, s->w - 2 * PAD - 14, ROW - 2), H_ROW, ri, pick, picked);
        }
        y += 10;
    }
    ui_scrollbar(s, mkrect(PAD, top, s->w - PAD + 6, bottom - top), total, bottom - top, list_scroll);
    if (!ndisks) {
        draw_text(s, PAD, y, "디스크 목록이 없습니다", UI_MUTED, clip);
        button(s, mkrect(PAD, y + 30, 140, 32), "다시 읽기", false, true, H_RELOAD, 0);
    }
    bool ready = plan_ready();
    rect nx = mkrect(s->w - PAD - 170, s->h - STATUS - 48, 170, 36);
    button(s, nx, winboot ? "다음: 확인" : "다음: 계획 보기", ready, ready, winboot ? H_WB_NEXT : H_NEXT, 0);
}

/* At most max rows: past that the last line says how many more (a disk
   with many partitions; the confirmation fields below stay in the window). */
static void draw_table(surface *s, int x, int y, int w, const char *title, const struct prow *r, int n, int max, rect clip)
{
    draw_text(s, x, y, title, UI_MUTED, clip);
    y += 24;
    int shown = n > max ? max - 1 : n;
    for (int i = 0; i < shown; i++, y += ROW - 2) draw_prow(s, x + 6, y, w - 6, &r[i], true, false, false, true, clip);
    if (shown < n) {
        char t[80];
        snprintf(t, sizeof t, "… 그 밖에 %d개", n - shown);
        draw_text(s, x + 6, y, t, UI_MUTED, clip);
    }
}

static void draw_plan(surface *s, rect clip)
{
    draw_title(s, winboot ? "윈도우 부팅 지우기: 확인" : "설치 계획", plan_head, clip);
    int y = 84;
    int half = (s->w - 2 * PAD - 20) / 2;
    if (!winboot) {
        int room = s->h - STATUS - 60 - y - 24 - 10 - 22 - ndo * 20 - 10 - 10 - nconfirm * 56;
        int max = room / (ROW - 2);
        if (max < 3) max = 3;
        draw_table(s, PAD, y, half, "지금", before, nbefore, max, clip);
        draw_table(s, PAD + half + 20, y, half, "설치한 뒤", after, nafter, max, clip);
        int nr = nbefore > nafter ? nbefore : nafter;
        if (nr > max) nr = max;
        y += 24 + nr * (ROW - 2) + 10;
        draw_text(s, PAD, y, "하는 일", UI_MUTED, clip);
        y += 22;
        for (int i = 0; i < ndo; i++, y += 20) text_in(s, PAD + 6, y, s->w - 2 * PAD - 6, dolines[i], UI_TEXT, clip);
        y += 10;
    }
    hline(s, PAD, y, s->w - 2 * PAD, UI_LINE);
    y += 10;
    for (int i = 0; i < nconfirm; i++) {
        text_in(s, PAD, y, s->w - 2 * PAD, confirms[i].what, UI_TEXT, clip);
        char t[200];
        snprintf(t, sizeof t, "계속하려면 %s 를 그대로 적으세요", confirms[i].expect);
        draw_text(s, PAD, y + 24, t, UI_MUTED, clip);
        rect fr = mkrect(PAD + 360, y + 18, 240, 28);
        ui_field_draw(s, fr, &confirms[i].f, !pwdlg.open && focus_cf == i);
        bool match = !strcmp(confirms[i].f.s, confirms[i].expect) && !confirms[i].f.pre;
        draw_text(s, fr.x + fr.w + 12, fr.y + 6, match ? "맞습니다" : confirms[i].f.len ? "다릅니다" : "", match ? 0x059669 : UI_DANGER, clip);
        hit(fr, H_CONFIRM, i, true, match);
        y += 56;
    }
    bool ok = all_typed();
    button(s, mkrect(PAD, s->h - STATUS - 48, 120, 36), "뒤로", false, true, H_BACK, 0);
    rect in = mkrect(s->w - PAD - 170, s->h - STATUS - 48, 170, 36);
    if (ok) fill_round(s, in, 6, 0xFF000000 | UI_DANGER, CORNERS_ALL);
    ui_button(s, in, winboot ? "지우기" : "설치", ok, ok);
    hit(in, H_INSTALL, 0, ok, false);
}

/* The lines of the output from the one starting with `from` (or all). */
static void draw_output(surface *s, int x, int y, int w, int h, const char *from, rect clip)
{
    const char *p = from ? strstr(run_out, from) : NULL;
    if (!p) p = run_out;
    /* only what fits: the last lines */
    int maxl = h / 20, nl = 0;
    const char *lines[200];
    for (const char *q = p; *q && nl < 200;) {
        lines[nl++] = q;
        const char *e = strchr(q, '\n');
        if (!e) break;
        q = e + 1;
    }
    int start = nl > maxl ? nl - maxl : 0;
    fill_round(s, mkrect(x - 8, y - 6, w + 16, h + 12), 6, 0xFF000000 | UI_PANEL, CORNERS_ALL);
    for (int i = start; i < nl; i++, y += 20) {
        char b[400];
        size_t l = strcspn(lines[i], "\n");
        snprintf(b, sizeof b, "%.*s", (int)(l < 390 ? l : 390), lines[i]);
        if (!strncmp(b, "row\t", 4) || !strncmp(b, "plan\t", 5) || !strncmp(b, "do\t", 3)) { y -= 20; continue; }
        text_in(s, x, y, w, b, strstr(b, "ditto install:") ? UI_DANGER : UI_TEXT, clip);
    }
}

static void draw_run(surface *s, rect clip)
{
    draw_title(s, winboot ? "윈도우 부팅을 지우는 중" : "설치하는 중", "끝날 때까지 PC를 끄거나 USB를 뽑지 마세요", clip);
    int y = 90;
    if (!winboot) {
        int bw = s->w - 2 * PAD;
        fill_round(s, mkrect(PAD, y, bw, 14), 7, 0xFF000000 | UI_LINE, CORNERS_ALL);
        if (run_step) fill_round(s, mkrect(PAD, y, bw * run_step / 5, 14), 7, 0xFF000000 | UI_ACCENT, CORNERS_ALL);
        y += 28;
        for (int k = 1; k <= 5; k++, y += 22) {
            if (!step_text[k][0]) continue;
            draw_text(s, PAD, y, k < run_step || run_status >= 0 ? "완료" : "진행", k < run_step ? 0x059669 : UI_ACCENT, clip);
            text_in(s, PAD + 44, y, s->w - 2 * PAD - 44, step_text[k], UI_TEXT, clip);
        }
        y += 10;
    }
    draw_output(s, PAD + 8, y, s->w - 2 * PAD - 16, s->h - STATUS - y - 20, NULL, clip);
}

static void draw_done(surface *s, rect clip)
{
    bool ok = run_ok();
    draw_title(s, ok ? (winboot ? "윈도우 부팅을 지웠습니다" : "설치가 끝났습니다") : "설치하지 못했습니다",
               ok ? (winboot ? NULL : "USB를 뽑고 다시 켜면 Ditto가 설치한 디스크에서 켜집니다") : "명령이 말한 까닭은 아래와 같습니다", clip);
    int y = 90;
    if (ok && !winboot && strstr(run_out, "직접 넣어 주세요")) {
        draw_text(s, PAD, y, "펌웨어 부팅 항목을 넣지 못했습니다. 아래대로 직접 넣으세요", UI_DANGER, clip);
        y += 26;
    }
    draw_output(s, PAD + 8, y, s->w - 2 * PAD - 16, s->h - STATUS - y - 70, ok && !winboot ? "5. " : NULL, clip);
    button(s, mkrect(PAD, s->h - STATUS - 48, 160, 36), "처음으로", false, true, H_AGAIN, 0);
    button(s, mkrect(s->w - PAD - 120, s->h - STATUS - 48, 120, 36), "닫기", ok, true, H_CLOSE, 0);
}

static rect pw_rect(const surface *s) { return mkrect((s->w - 440) / 2, (s->h - 220) / 2, 440, 220); }

static void draw_pw(surface *s)
{
    if (!pwdlg.open) return;
    nhits = 0;
    fill_blend(s, surface_rect(s), 0x60000000);
    rect r = pw_rect(s);
    shadow_round(s, r, 12, 16, 0x50);
    fill_round(s, r, 12, 0xFF000000 | UI_BG, CORNERS_ALL);
    draw_text(s, r.x + 22, r.y + 20, "관리자 권한이 필요합니다", UI_TEXT, r);
    char me[64], t[200];
    st_user_name(me, sizeof me);
    snprintf(t, sizeof t, "디스크를 읽고 쓰려면 %.60s의 비밀번호를 적으세요", me);
    text_in(s, r.x + 22, r.y + 52, r.w - 44, t, UI_MUTED, r);
    rect fr = mkrect(r.x + 22, r.y + 82, r.w - 44, 32);
    ui_field m = pwdlg.f;
    int o = 0;
    for (int i = 0; i < pwdlg.f.len; i = ui_next_char(pwdlg.f.s, pwdlg.f.len, i))
        if (o + 4 < UI_FIELD_MAX) o += ui_put_utf8(m.s + o, 0x2022);
    m.s[o] = 0;
    m.len = m.cur = o;
    m.sel = -1;
    ui_field_draw(s, fr, &m, true);
    hit(fr, H_PW_FIELD, 0, true, false);
    if (pwdlg.err[0]) text_in(s, r.x + 22, r.y + 124, r.w - 44, pwdlg.err, UI_DANGER, r);
    button(s, mkrect(r.x + r.w - 22 - 100 - 8 - 90, r.y + r.h - 46, 100, 32), "확인", true, true, H_PW_OK, 0);
    button(s, mkrect(r.x + r.w - 22 - 90, r.y + r.h - 46, 90, 32), "취소", false, true, H_PW_CANCEL, 0);
}

static int debug_fd = -1;

static void debug_hits(void)
{
    if (debug_fd < 0) return;
    static char buf[32768];
    static const char *const scr_names[] = { "disks", "plan", "run", "done", "winboot" };
    int n = snprintf(buf, sizeof buf, "dinstall: draw %s\n", pwdlg.open ? "password" : scr == SC_DISKS && winboot ? "winboot" : scr_names[scr]);
    for (int i = 0; i < nhits && n < (int)sizeof buf - 300; i++) {
        const struct hit *h = &hits[i];
        char name[96];
        static const char *const modes[] = { "free", "replace", "whole" };
        switch (h->kind) {
        case H_MODE: snprintf(name, sizeof name, "mode:%s", modes[h->a]); break;
        case H_DISK: snprintf(name, sizeof name, "disk:%.31s", disks[h->a].name); break;
        case H_ROW:
            if (rows[h->a].free) {
                const char *dn = "";
                for (int k = 0; k < ndisks; k++)
                    if (h->a >= disks[k].first && h->a < disks[k].first + disks[k].n) dn = disks[k].name;
                snprintf(name, sizeof name, "row:free:%.31s:%d", dn, rows[h->a].free_no);
            }
            else snprintf(name, sizeof name, "row:%.31s", rows[h->a].dev);
            break;
        case H_NEXT: snprintf(name, sizeof name, "next"); break;
        case H_BACK: snprintf(name, sizeof name, "back"); break;
        case H_CONFIRM: snprintf(name, sizeof name, "confirm:%d", h->a); break;
        case H_INSTALL: snprintf(name, sizeof name, "install"); break;
        case H_PW_FIELD: snprintf(name, sizeof name, "pw-field"); break;
        case H_PW_OK: snprintf(name, sizeof name, "pw-ok"); break;
        case H_PW_CANCEL: snprintf(name, sizeof name, "pw-cancel"); break;
        case H_WINBOOT: snprintf(name, sizeof name, "winboot"); break;
        case H_WB_NEXT: snprintf(name, sizeof name, "winboot-next"); break;
        case H_AGAIN: snprintf(name, sizeof name, "again"); break;
        case H_CLOSE: snprintf(name, sizeof name, "close"); break;
        case H_RELOAD: snprintf(name, sizeof name, "reload"); break;
        default: continue;
        }
        n += snprintf(buf + n, sizeof buf - (size_t)n, "dinstall: at %s %d %d %d %d %s\n", name, h->r.x, h->r.y, h->r.w, h->r.h,
                      h->sel ? "sel" : h->on ? "on" : "off");
    }
    static const char *const mnames[] = { "free", "replace", "whole" };
    n += snprintf(buf + n, sizeof buf - (size_t)n, "dinstall: state live=%d mode=%s disk=%s step=%d result=%s manual=%d confirms=%d scroll=%d/%d pwerr=%d\n", live,
                  winboot ? "winboot" : mnames[mode], sel_disk >= 0 ? disks[sel_disk].name : "-", run_step,
                  scr == SC_DONE ? (run_ok() ? "ok" : "fail") : "-", strstr(run_out, "직접 넣어 주세요") != NULL, nconfirm, list_scroll, list_max, pwdlg.err[0] != 0);
    n += snprintf(buf + n, sizeof buf - (size_t)n, "dinstall: drawn %s\n", status);
    if (write(debug_fd, buf, (size_t)n) < 0) debug_fd = -1;
}

static void redraw(void)
{
    surface *s = &win->pic;
    nhits = 0;
    fill(s, surface_rect(s), UI_BG);
    rect clip = mkrect(0, 0, s->w, s->h - STATUS);
    switch (scr) {
    case SC_DISKS: case SC_WINBOOT: draw_disks(s, clip); break;
    case SC_PLAN: draw_plan(s, clip); break;
    case SC_RUN: draw_run(s, clip); break;
    case SC_DONE: draw_done(s, clip); break;
    }
    rect st = mkrect(0, s->h - STATUS, s->w, STATUS);
    fill(s, st, UI_PANEL);
    hline(s, 0, st.y, st.w, UI_LINE);
    text_in(s, 12, st.y + 7, st.w - 24, status, status_bad ? UI_DANGER : UI_MUTED, st);
    draw_pw(s);
    dw_damage(win, surface_rect(s));
    debug_hits();
}

/* ---- input ---- */

static void back_to_disks(void)
{
    scr = SC_DISKS;
    nconfirm = 0;
    say(false, "설치할 디스크와 방법을 고르세요");
}

static void pw_ok(void)
{
    st_copy(admin_pw, sizeof admin_pw, pwdlg.f.s);
    explicit_bzero(pwdlg.f.s, sizeof pwdlg.f.s);
    ui_field_set(&pwdlg.f, "");
    pwdlg.open = false;
    pwdlg.err[0] = 0;
    if (pwdlg.then == PW_START) load_list();
    else start_run();
}

static void install_pressed(void)
{
    if (!all_typed() || scr != SC_PLAN) return;
    if (pw_needed && !admin_pw[0]) {
        pwdlg.open = true;
        pwdlg.then = PW_INSTALL;
        ui_field_set(&pwdlg.f, "");
        pwdlg.err[0] = 0;
        return;
    }
    start_run();
}

static void click(int x, int y)
{
    for (int i = nhits - 1; i >= 0; i--) {
        const struct hit *h = &hits[i];
        if (!rect_has(h->r, x, y)) continue;
        if (!h->on && h->kind != H_ROW && h->kind != H_DISK) return;
        switch (h->kind) {
        case H_MODE:
            mode = (enum mode)h->a;
            sel_free = 0;
            memset(sel_part, 0, sizeof sel_part);
            if (sel_disk >= 0 && !disk_mode_ok(&disks[sel_disk], mode)) sel_disk = -1;
            break;
        case H_DISK:
            if (!h->on) {
                say(true, "%s: %s", disks[h->a].name, disks[h->a].why[0] ? disks[h->a].why : "이 방법으로는 고를 수 없습니다");
                return;
            }
            if (sel_disk != h->a) { sel_free = 0; memset(sel_part, 0, sizeof sel_part); }
            sel_disk = h->a;
            say(false, "%s를 골랐습니다", disks[h->a].name);
            break;
        case H_ROW: {
            const struct prow *r = &rows[h->a];
            int di = -1;
            for (int k = 0; k < ndisks; k++)
                if (h->a >= disks[k].first && h->a < disks[k].first + disks[k].n) di = k;
            if (!h->on) {
                if (winboot || di < 0) return;
                say(true, "%s: %s", r->free ? "빈 공간" : r->dev,
                    r->why[0] && mode == M_REPLACE ? r->why : !disk_usable(&disks[di]) ? disks[di].why : "이 방법으로는 고를 수 없습니다");
                return;
            }
            if (sel_disk != di) { sel_free = 0; memset(sel_part, 0, sizeof sel_part); }
            sel_disk = di;
            if (mode == M_FREE) sel_free = sel_free == r->free_no ? 0 : r->free_no;
            else sel_part[h->a] = !sel_part[h->a];
            say(false, "%s", mode == M_FREE ? (sel_free ? "이 빈 공간에 넣습니다" : "가장 큰 빈 공간에 넣습니다")
                                            : sel_part[h->a] ? "이 파티션 자리에 넣습니다" : "고른 것을 풀었습니다");
            break;
        }
        case H_NEXT: case H_WB_NEXT:
            if (plan_ready()) load_plan();
            break;
        case H_BACK:
            if (scr == SC_PLAN) { scr = SC_DISKS; nconfirm = 0; say(false, "다시 고르세요"); }
            else { winboot = false; sel_disk = -1; back_to_disks(); }
            break;
        case H_CONFIRM: focus_cf = h->a; ui_field_click(&confirms[h->a].f, h->r, x); break;
        case H_INSTALL: install_pressed(); break;
        case H_PW_OK: pw_ok(); break;
        case H_PW_CANCEL:
            pwdlg.open = false;
            explicit_bzero(pwdlg.f.s, sizeof pwdlg.f.s);
            ui_field_set(&pwdlg.f, "");
            say(true, "비밀번호 없이는 디스크를 읽거나 쓸 수 없습니다");
            break;
        case H_WINBOOT:
            winboot = true;
            sel_disk = -1;
            say(false, "윈도우 부팅을 지울 디스크를 고르세요");
            break;
        case H_AGAIN:
            winboot = false;
            run_status = -1;
            run_step = 0;
            load_list();
            back_to_disks();
            break;
        case H_CLOSE: explicit_bzero(admin_pw, sizeof admin_pw); exit(0);
        case H_RELOAD: load_list(); break;
        default: break;
        }
        return;
    }
}

static ui_field *focused_field(void)
{
    if (pwdlg.open) return &pwdlg.f;
    if (scr == SC_PLAN && nconfirm) return &confirms[focus_cf].f;
    return NULL;
}

static void key(const struct dw_ev_key *k)
{
    if (pwdlg.open) {
        if (k->code == KEY_ESC) {
            pwdlg.open = false;
            ui_field_set(&pwdlg.f, "");
            say(true, "비밀번호 없이는 디스크를 읽거나 쓸 수 없습니다");
        } else if (k->code == KEY_ENTER || k->code == KEY_KPENTER) pw_ok();
        else ui_field_key(&pwdlg.f, k);
        return;
    }
    if (scr == SC_DISKS) {
        int step = k->code == KEY_PAGEDOWN ? 8 * ROW : k->code == KEY_PAGEUP ? -8 * ROW : k->code == KEY_DOWN ? ROW : k->code == KEY_UP ? -ROW : 0;
        list_scroll += step;    /* kept in range when drawn */
        return;
    }
    if (scr == SC_PLAN && nconfirm) {
        if (k->code == KEY_TAB) { focus_cf = (focus_cf + 1) % nconfirm; return; }
        if (k->code == KEY_ENTER || k->code == KEY_KPENTER) {
            if (all_typed()) install_pressed();
            else if (focus_cf + 1 < nconfirm) focus_cf++;
            return;
        }
        if (k->code == KEY_ESC) { scr = SC_DISKS; nconfirm = 0; return; }
        ui_field_key(&confirms[focus_cf].f, k);
    }
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        printf("사용법: dinstall\nUSB로 켠 Ditto를 PC의 디스크에 설치하는 앱입니다. 명령으로는 ditto install\n");
        return !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h") ? 0 : 2;
    }
    if (!font_load(FONT_PATH)) {
        fprintf(stderr, "dinstall: 글꼴을 읽을 수 없습니다: %s\n", FONT_PATH);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    if (getenv("DINSTALL_DEBUG")) debug_fd = open(getenv("DINSTALL_DEBUG"), O_WRONLY | O_CLOEXEC | O_NOCTTY);
    if (dw_connect() < 0) {
        fprintf(stderr, "dinstall: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    int sw, sh;
    dw_screen_size(&sw, &sh);
    int ww = sw >= W0 + 40 ? W0 : sw - 40, wh = sh >= H0 + 90 ? H0 : sh - 90;
    win = dw_create(ww, wh, "Ditto 설치", 0);
    if (!win) { perror("dinstall"); return 1; }
    say(false, "디스크를 읽는 중입니다");
    redraw();
    load_list();
    redraw();
    dw_event ev;
    int r;
    while ((r = dw_next(&ev, run_fd >= 0 ? 150 : 1000)) >= 0) {
        if (r == 0) {
            if (poll_run()) redraw();
            continue;
        }
        bool draw = true;
        switch (ev.type) {
        case DW_EV_KEY:
            if (ev.u.key.down && scr != SC_RUN) key(&ev.u.key);
            else draw = false;
            break;
        case DW_EV_PREEDIT: {
            ui_field *f = focused_field();
            if (f) ui_field_preedit(f, ev.u.preedit.cp);
            break;
        }
        case DW_EV_MOUSE:
            if (ev.u.mouse.kind == DW_MOUSE_DOWN && ev.u.mouse.button == DW_BUTTON_LEFT && scr != SC_RUN) click(ev.u.mouse.x, ev.u.mouse.y);
            else if (ev.u.mouse.kind == DW_MOUSE_WHEEL && scr == SC_DISKS && !pwdlg.open) list_scroll -= ev.u.mouse.wheel * 3 * ROW;
            else draw = false;
            break;
        case DW_EV_CLOSE:
            if (run_fd >= 0) { say(true, "설치하는 중에는 닫을 수 없습니다"); break; }
            explicit_bzero(admin_pw, sizeof admin_pw);
            dw_destroy(win);
            return 0;
        default: break;
        }
        poll_run();
        if (draw) redraw();
    }
    explicit_bzero(admin_pw, sizeof admin_pw);
    return 0;
}

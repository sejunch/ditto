/*
 * dsettings: the Settings app ("설정").
 *
 * Categories on the left, with a search over every setting at the top;
 * the chosen category's settings on the right, each with the control its
 * type calls for: a switch, a list to pick from, a slider, a text field
 * (Hangul too) or a button.  What is shown and changed is the table in
 * user/settings (registry.c), the same the `settings` command uses, so a
 * change here is checked, kept and applied the same way.  Some pages have
 * more: the accounts (사용자), the disks (저장 장치), the start menu's order
 * (기본 앱과 런처) and the logs (개발자).
 *
 *   Ctrl+F  search      Esc  close a list or a question, clear the search
 *   ↑ ↓     category    Enter  in a text field: keep it
 *
 * usage: dsettings [category]
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"
#include "ui.h"
#include "../settings/settings.h"
#include "../settings/users.h"

#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SIDE     228            /* the categories */
#define ROW_H    58
#define ROW_H1   46             /* a row without help */
#define CTRL_W   290
#define STATUS   30
#define PAD      28

static dw_window *win;
static int cat;                         /* the category shown */
static int scroll;                      /* pixels of the page scrolled away */
static int page_h;                      /* how tall the page's content is */
static char status[400];
static bool status_bad;

/* text fields: the search, one per setting, and a dialog's */
static ui_field *fields;                /* st_count of them */
static enum { F_SEARCH, F_ROW, F_DIALOG } focus_kind = F_SEARCH;
static int focus_row = -1, focus_dlg = 0;

/* what was drawn where, for clicks */
enum hit_kind {
    H_CAT, H_TOGGLE, H_CHOICE, H_SLIDER, H_FIELD, H_APPLY, H_ACTION, H_POPUP_ITEM, H_SEARCH,
    H_USER, H_USER_ADD, H_USER_PASS, H_USER_RENAME, H_USER_DEL, H_USER_SHELL, H_USER_NOPASS,
    H_DISK_MOUNT, H_DISK_UMOUNT, H_DISK_BOOT, H_APP_UP, H_APP_DOWN, H_APP_HIDE, H_LOG_TAB, H_LOG_RELOAD,
    H_DLG_FIELD, H_DLG_OK, H_DLG_CANCEL, H_DLG_CHECK, H_POPUP_BG, H_USER_ADMIN, H_PW_FIELD, H_PW_OK, H_PW_CANCEL,
};
struct hit {
    rect r;
    enum hit_kind kind;
    int a, b;
};
#define MAX_HITS 512
static struct hit hits[MAX_HITS];
static int nhits;

static void hit(rect r, enum hit_kind k, int a, int b)
{
    if (nhits < MAX_HITS) hits[nhits++] = (struct hit){ r, k, a, b };
}

static void say(bool bad, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(bool bad, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status, sizeof status, fmt, ap);
    va_end(ap);
    status_bad = bad;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- values: read once a page, again after changes ---- */

static char (*vals)[512];               /* st_count of them */
static char (*labels)[512];

static bool row_shown(int i, const char *q);
static ui_field search;

static void refresh_values(void)
{
    for (int i = 0; i < st_count; i++) {
        const struct setting *s = &st_table[i];
        if (s->type == ST_ACTION) { vals[i][0] = labels[i][0] = 0; continue; }
        /* what is worked out each time (the network, the clock) only when shown */
        if (s->type == ST_INFO && !row_shown(i, search.s)) continue;
        st_get(s->key, vals[i], sizeof vals[i]);
        st_get_label(s, labels[i], sizeof labels[i]);
        if (s->type == ST_TEXT && !(focus_kind == F_ROW && focus_row == i)) {
            ui_field_set(&fields[i], vals[i]);
            fields[i].sel = -1;
        }
    }
}

/* ---- the popup list of a choice ---- */

static int popup = -1;                  /* the setting whose list is open */
static struct st_choice popup_items[96];
static int popup_n, popup_top;
static rect popup_rect;

/* ---- slider drag ---- */

static int dragging = -1;
static int drag_value;
static rect drag_track;

/* ---- the extra pages ---- */

static struct account accounts[32];
static int naccounts, user_sel;

struct disk {
    char dev[32], dir[256], type[24];
    unsigned long long kb, used_kb, total_kb;
    bool mounted, at_boot;
};
static struct disk disks[24];
static int ndisks;

static char app_names[96][64];
static int napps;

static int log_tab;
static char *log_text;
static int log_scroll;

/* ---- dialogs ---- */

enum dlg_kind { D_NONE, D_ADD_USER, D_PASSWORD, D_RENAME, D_DELETE_USER, D_MOUNT, D_UMOUNT };
static struct {
    enum dlg_kind kind;
    char title[128], note[256], err[256];
    int nfields;
    const char *flabel[3];
    bool secret[3];
    ui_field f[3];
    bool check;                         /* "홈 폴더도 지우기" */
    const char *check_label;
    int target;
} dlg;

static void open_dialog(enum dlg_kind k, const char *title, int target)
{
    memset(&dlg, 0, sizeof dlg);
    dlg.kind = k;
    st_copy(dlg.title, sizeof dlg.title, title);
    dlg.target = target;
    focus_kind = F_DIALOG;
    focus_dlg = 0;
}

/* ---- what needs root ----
 *
 * Settings may run as an ordinary user.  What changes the machine (the
 * accounts, the disks, the machine's settings) then goes through the
 * `settings` command, which is setuid root and lets an administrator
 * (root, or one in the wheel group) in with their own password: asked
 * once here, kept while the app is open.  Root's app uses the command for
 * the accounts and the disks too, so both take the same way. */

static bool as_root;
static char admin_pw[256];

/* settings --password-stdin ARGS..., its input the password and then
 * `extra` (a new password); what it said (its first line, without
 * "settings: ") in out.  Its exit status. */
static int run_settings(const char *const args[], const char *extra, char *out, size_t len)
{
    const char *argv[16];
    int n = 0;
    argv[n++] = "settings";
    argv[n++] = "--password-stdin";
    for (int i = 0; args[i] && n < 15; i++) argv[n++] = args[i];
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
        execvp("settings", (char *const *)argv);
        _exit(127);
    }
    close(in[0]);
    close(o[1]);
    /* both lines fit the pipe, so writing first cannot wait on reading */
    char buf[600];
    int k = snprintf(buf, sizeof buf, "%s\n%s%s", admin_pw, extra ? extra : "", extra ? "\n" : "");
    if (k > (int)sizeof buf - 1) k = (int)sizeof buf - 1;
    for (int w = 0; w < k;) {
        ssize_t r = write(in[1], buf + w, (size_t)(k - w));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;                      /* it stopped reading: said no */
        w += (int)r;
    }
    explicit_bzero(buf, sizeof buf);
    close(in[1]);
    size_t got = 0;
    for (;;) {
        char b[256];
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
    out[strcspn(out, "\n")] = 0;
    if (!strncmp(out, "settings: ", 10)) memmove(out, out + 10, strlen(out + 10) + 1);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 127) st_copy(out, len, "/bin/settings를 실행하지 못했습니다");
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

/* Run it; false with what it said in err. */
static bool admin_do(const char *const args[], const char *extra, char *err, size_t len)
{
    char out[400];
    if (run_settings(args, extra, out, sizeof out) == 0) return true;
    st_copy(err, len, out[0] ? out : "바꾸지 못했습니다");
    return false;
}

static bool is_me(const char *name)
{
    char me[64];
    st_user_name(me, sizeof me);
    return !strcmp(me, name);
}

/* What waits for the password: done again once it is given. */
enum pend_kind { P_NONE, P_SET, P_DIALOG, P_HIT };
static struct {
    enum pend_kind kind;
    int a;
    enum hit_kind hk;
    bool self;
    char v[512];
} pend;

/* the password question, over everything else */
static struct {
    bool open;
    ui_field f;
    char err[256];
} pwdlg;

static void ask_password(const char *err)
{
    pwdlg.open = true;
    ui_field_set(&pwdlg.f, "");
    st_copy(pwdlg.err, sizeof pwdlg.err, err ? err : "");
}

/* May what needs root go on now?  Not yet: the password is asked for and
 * the step kept in pend; not at all: said why.  self: it is the user's
 * own (their password, their shell), which needs no administrator. */
static bool may(enum pend_kind k, int a, enum hit_kind hk, const char *v, bool self)
{
    if (as_root) return true;
    pend.kind = k;
    pend.a = a;
    pend.hk = hk;
    pend.self = self;
    if (v != pend.v) st_copy(pend.v, sizeof pend.v, v ? v : "");
    char out[400];
    const char *args[] = { "auth", self ? "--self" : NULL, NULL };
    int st = run_settings(args, NULL, out, sizeof out);
    if (st == 0) { pend.kind = P_NONE; return true; }
    if (st == 3 && strstr(out, "비밀번호")) {
        ask_password(admin_pw[0] ? out : NULL);
        explicit_bzero(admin_pw, sizeof admin_pw);
        return false;
    }
    pend.kind = P_NONE;
    say(true, "%s", out[0] ? out : "관리자만 바꿀 수 있습니다");
    return false;
}

/* ---- loading the extra pages ---- */

static void load_users(void)
{
    if (as_root) {
        naccounts = users_list(accounts, 32);
        for (int i = 0; i < naccounts; i++) accounts[i].admin = accounts[i].uid == 0 || users_is_admin(accounts[i].name);
    } else {
        /* /etc/shadow is root's: the command says who has a password */
        static char out[16384];
        const char *argv[] = { "settings", "user", "list", "--tsv", NULL };
        naccounts = 0;
        if (st_run(argv, out, sizeof out) == 0) {
            char *sv = NULL;
            for (char *l = strtok_r(out, "\n", &sv); l && naccounts < 32; l = strtok_r(NULL, "\n", &sv)) {
                char *f[8], *fs = NULL;
                int nf = 0;
                for (char *p = l; nf < 8; p = NULL) {
                    char *t = strtok_r(p, "\t", &fs);
                    if (!t) break;
                    f[nf++] = t;
                }
                if (nf < 7) continue;
                struct account *a = &accounts[naccounts++];
                memset(a, 0, sizeof *a);
                st_copy(a->name, sizeof a->name, f[0]);
                a->uid = atoi(f[1]);
                st_copy(a->home, sizeof a->home, f[2]);
                st_copy(a->shell, sizeof a->shell, f[3]);
                a->has_password = f[4][0] == '1';
                a->locked = f[5][0] == '1';
                a->admin = f[6][0] == '1';
                if (nf >= 8) st_copy(a->full, sizeof a->full, f[7]);
            }
        }
        if (!naccounts) naccounts = users_list(accounts, 32);  /* what /etc/passwd says */
    }
    if (user_sel >= naccounts) user_sel = naccounts - 1;
    if (user_sel < 0) user_sel = 0;
}

static bool pseudo_fs(const char *t)
{
    static const char *const p[] = { "proc", "devfs", "devtmpfs", "sysfs", "tmpfs", "ramfs", "rootfs", "devpts",
                                     "pipefs", "anon", NULL };
    for (int i = 0; p[i]; i++)
        if (!strcmp(t, p[i])) return true;
    return false;
}

static void load_disks(void)
{
    ndisks = 0;
    FILE *f = fopen("/proc/partitions", "re");
    char line[256];
    if (f) {
        while (fgets(line, sizeof line, f) && ndisks < 24) {
            unsigned ma, mi;
            unsigned long long kb;
            char name[32];
            if (sscanf(line, "%u %u %llu %31s", &ma, &mi, &kb, name) != 4) continue;
            struct disk *d = &disks[ndisks++];
            memset(d, 0, sizeof *d);
            snprintf(d->dev, sizeof d->dev, "/dev/%.24s", name);
            d->kb = kb;
        }
        fclose(f);
    }
    f = fopen("/proc/mounts", "re");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            char dev[64], dir[256], type[32];
            if (sscanf(line, "%63s %255s %31s", dev, dir, type) != 3 || pseudo_fs(type)) continue;
            for (int i = 0; i < ndisks; i++) {
                if (strcmp(disks[i].dev, dev) || disks[i].mounted) continue;
                disks[i].mounted = true;
                st_copy(disks[i].dir, sizeof disks[i].dir, dir);
                st_copy(disks[i].type, sizeof disks[i].type, type);
                struct statvfs v;
                if (statvfs(dir, &v) == 0) {
                    disks[i].total_kb = (unsigned long long)v.f_blocks * v.f_frsize / 1024;
                    disks[i].used_kb = (unsigned long long)(v.f_blocks - v.f_bfree) * v.f_frsize / 1024;
                }
            }
        }
        fclose(f);
    }
    f = fopen("/etc/fstab", "re");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            char dev[64], dir[256];
            if (line[0] == '#' || sscanf(line, "%63s %255s", dev, dir) != 2) continue;
            for (int i = 0; i < ndisks; i++)
                if (!strcmp(disks[i].dev, dev)) {
                    disks[i].at_boot = true;
                    if (!disks[i].mounted) st_copy(disks[i].dir, sizeof disks[i].dir, dir);
                }
        }
        fclose(f);
    }
}

/* The start menu's apps, in the order it shows them (pinned first). */
static void load_apps(void)
{
    char out[16384] = "";
    const char *argv[] = { "dwin", "--apps", NULL };
    napps = 0;
    st_run(argv, out, sizeof out);
    char pinned[512], all[96][64];
    int nall = 0;
    for (char *l = strtok(out, "\n"); l && nall < 96; l = strtok(NULL, "\n")) {
        char *tab = strchr(l, '\t');
        if (tab) *tab = 0;
        bool dup = false;
        for (int i = 0; i < nall; i++) dup |= !strcmp(all[i], l);
        if (!dup && l[0]) st_copy(all[nall++], 64, l);
    }
    st_get("launcher.pinned", pinned, sizeof pinned);
    /* the pinned ones in their order, then the rest */
    char buf[512];
    st_copy(buf, sizeof buf, pinned);
    for (char *p = strtok(buf, ","); p && napps < 96; p = strtok(NULL, ",")) {
        while (*p == ' ') p++;
        for (int i = 0; i < nall; i++)
            if (!strcmp(all[i], p)) { st_copy(app_names[napps++], 64, p); all[i][0] = 0; }
    }
    for (int i = 0; i < nall && napps < 96; i++)
        if (all[i][0]) st_copy(app_names[napps++], 64, all[i]);
}

static bool in_list(const char *list, const char *name)
{
    char buf[512];
    st_copy(buf, sizeof buf, list);
    char *sv = NULL;
    for (char *p = strtok_r(buf, ",", &sv); p; p = strtok_r(NULL, ",", &sv)) {
        while (*p == ' ') p++;
        if (!strcmp(p, name)) return true;
    }
    return false;
}

static void load_log(void)
{
    free(log_text);
    log_text = NULL;
    log_scroll = 0;
    if (log_tab == 0) {
        log_text = malloc(1 << 18);
        if (!log_text) return;
        const char *argv[] = { "dmesg", NULL };
        st_run(argv, log_text, 1 << 18);
    } else {
        /* the logs programs leave: /var/log and /tmp *.log, newest first */
        size_t cap = 1 << 18, n = 0;
        log_text = malloc(cap);
        if (!log_text) return;
        log_text[0] = 0;
        static const char *const dirs[] = { "/var/log", "/tmp" };
        for (int d = 0; d < 2; d++) {
            DIR *dp = opendir(dirs[d]);
            if (!dp) continue;
            struct dirent *e;
            while ((e = readdir(dp)) && n + 512 < cap) {
                size_t l = strlen(e->d_name);
                if (e->d_name[0] == '.' || (d == 1 && (l < 5 || strcmp(e->d_name + l - 4, ".log")))) continue;
                char path[512];
                snprintf(path, sizeof path, "%s/%s", dirs[d], e->d_name);
                struct stat st;
                if (stat(path, &st) < 0 || !S_ISREG(st.st_mode)) continue;
                n += (size_t)snprintf(log_text + n, cap - n, "==== %s (%lld 바이트) ====\n", path, (long long)st.st_size);
                FILE *f = fopen(path, "re");
                if (!f) continue;
                /* the last 16 KiB of each */
                if (st.st_size > 16384) fseek(f, st.st_size - 16384, SEEK_SET);
                size_t r = fread(log_text + n, 1, cap - n - 2 < 16384 ? cap - n - 2 : 16384, f);
                fclose(f);
                n += r;
                if (n && log_text[n - 1] != '\n') log_text[n++] = '\n';
                log_text[n] = 0;
            }
            closedir(dp);
        }
        if (!n) snprintf(log_text, cap, "/var/log와 /tmp에 기록 파일이 없습니다.\n");
    }
}

static void enter_category(int c)
{
    cat = c;
    scroll = 0;
    popup = -1;
    status[0] = 0;
    const char *id = st_cats[c].id;
    if (!strcmp(id, "users")) load_users();
    if (!strcmp(id, "storage")) load_disks();
    if (!strcmp(id, "apps")) load_apps();
    if (!strcmp(id, "developer")) load_log();
    refresh_values();
}

/* ---- drawing pieces ---- */

static void draw_toggle(surface *s, rect r, bool on)
{
    fill_round(s, r, r.h / 2, 0xFF000000 | (on ? UI_ACCENT : ui_pal.border), CORNERS_ALL);
    int k = r.h - 6;
    fill_circle(s, on ? r.x + r.w - 3 - k / 2 : r.x + 3 + k / 2, r.y + r.h / 2, k / 2, 0xffffff);
}

static void draw_chevron(surface *s, int x, int y, uint32_t c)
{
    line(s, x, y, x + 4, y + 4, c, 1);
    line(s, x + 4, y + 4, x + 8, y, c, 1);
}

static void draw_dropdown(surface *s, rect r, const char *text, bool open)
{
    fill_round(s, r, 6, 0xFF000000 | UI_BG, CORNERS_ALL);
    frame_round(s, r, 6, 0xFF000000 | (open ? UI_ACCENT : ui_pal.border), CORNERS_ALL);
    char t[512];
    text_fit(text, r.w - 40, t, sizeof t);
    draw_text(s, r.x + 10, r.y + (r.h - FONT_H) / 2, t, UI_TEXT, r);
    draw_chevron(s, r.x + r.w - 20, r.y + r.h / 2 - 2, UI_MUTED);
}

static void draw_slider(surface *s, rect r, const struct setting *st, int v)
{
    int x0 = r.x + 8, x1 = r.x + r.w - 70, cy = r.y + r.h / 2;
    int range = st->max - st->min ? st->max - st->min : 1;
    int kx = x0 + (int)((long)(x1 - x0) * (v - st->min) / range);
    fill_round(s, mkrect(x0, cy - 2, x1 - x0, 4), 2, 0xFF000000 | ui_pal.border, CORNERS_ALL);
    fill_round(s, mkrect(x0, cy - 2, kx - x0, 4), 2, 0xFF000000 | UI_ACCENT, CORNERS_ALL);
    fill_circle(s, kx, cy, 8, UI_ACCENT);
    fill_circle(s, kx, cy, 5, 0xffffff);
    char t[48];
    snprintf(t, sizeof t, "%d%s%s", v, st->unit && st->unit[0] && st->unit[0] != '%' ? " " : "", st->unit ? st->unit : "");
    draw_text(s, x1 + 16, cy - FONT_H / 2, t, UI_TEXT, r);
}

/* A text field, the characters shown as • when it is a password. */
static void draw_field(surface *s, rect r, ui_field *f, bool focused, bool secret)
{
    if (!secret) { ui_field_draw(s, r, f, focused); return; }
    ui_field m = *f;
    int o = 0, chars = 0, cur_c = 0, sel_c = -1;
    for (int i = 0; i < f->len; i = ui_next_char(f->s, f->len, i)) {
        if (i == f->cur) cur_c = chars;
        if (i == f->sel) sel_c = chars;
        chars++;
    }
    if (f->cur >= f->len) cur_c = chars;
    if (f->sel >= f->len) sel_c = chars;
    for (int i = 0; i < chars && o + 4 < UI_FIELD_MAX; i++) o += ui_put_utf8(m.s + o, 0x2022);
    m.s[o] = 0;
    m.len = o;
    m.cur = cur_c * 3;
    m.sel = sel_c >= 0 ? sel_c * 3 : -1;
    ui_field_draw(s, r, &m, focused);
    f->scroll = m.scroll;
}

/* ---- the page ---- */

static bool row_shown(int i, const char *q)
{
    const struct setting *s = &st_table[i];
    if (q[0]) return st_matches(s, q) && st_relevant(s);
    return !strcmp(s->cat, st_cats[cat].id) && st_relevant(s);
}

static int row_height(const struct setting *s) { return s->help ? ROW_H : ROW_H1; }

static void draw_row(surface *s, int i, int y, rect clip)
{
    const struct setting *st = &st_table[i];
    int W = s->w;
    rect row = mkrect(SIDE + PAD - 10, y, W - SIDE - 2 * PAD + 20, row_height(st));
    hline(s, row.x + 10, y + row.h - 1, row.w - 20, UI_LINE);
    int ty = y + (st->help ? 10 : (row.h - FONT_H) / 2);
    int cx = W - PAD - CTRL_W;
    rect lab = rect_and(mkrect(row.x + 10, y, cx - row.x - 20, row.h), clip);
    if (st->type == ST_INFO) {
        /* the value takes the room a control would */
        draw_text(s, row.x + 10, y + (row.h - FONT_H) / 2, st->label, UI_TEXT, lab);
        char t[512];
        int vx = row.x + 10 + 170;
        text_fit(vals[i], W - PAD - vx, t, sizeof t);
        draw_text(s, vx, y + (row.h - FONT_H) / 2, t, UI_MUTED, rect_and(mkrect(vx, y, W - PAD - vx, row.h), clip));
        return;
    }
    char lt[256];
    text_fit(st->label, lab.w > 0 ? cx - row.x - 20 : 0, lt, sizeof lt);
    draw_text(s, row.x + 10, ty, lt, UI_TEXT, lab);
    if (st->help) {
        char h[512];
        text_fit(st->help, cx - row.x - 24, h, sizeof h);
        draw_text(s, row.x + 10, ty + 20, h, UI_MUTED, lab);
    }
    int cy = y + row.h / 2;
    switch (st->type) {
    case ST_BOOL: {
        rect r = mkrect(W - PAD - 48, cy - 13, 48, 26);
        draw_toggle(s, r, !strcmp(vals[i], "on"));
        hit(rect_and(r, clip), H_TOGGLE, i, 0);
        break;
    }
    case ST_CHOICE: {
        rect r = mkrect(cx, cy - 16, CTRL_W, 32);
        draw_dropdown(s, r, labels[i][0] ? labels[i] : vals[i], popup == i);
        hit(rect_and(r, clip), H_CHOICE, i, 0);
        if (popup == i) popup_rect = r;
        break;
    }
    case ST_INT: {
        rect r = mkrect(cx, cy - 14, CTRL_W, 28);
        draw_slider(s, r, st, dragging == i ? drag_value : atoi(vals[i]));
        hit(rect_and(r, clip), H_SLIDER, i, 0);
        break;
    }
    case ST_TEXT: {
        rect r = mkrect(cx, cy - 16, CTRL_W - 62, 32);
        draw_field(s, r, &fields[i], focus_kind == F_ROW && focus_row == i, false);
        hit(rect_and(r, clip), H_FIELD, i, 0);
        rect b = mkrect(cx + CTRL_W - 56, cy - 16, 56, 32);
        ui_button(s, b, "저장", false, true);
        hit(rect_and(b, clip), H_APPLY, i, 0);
        break;
    }
    case ST_ACTION: {
        if (!strcmp(st->key, "time.set")) {             /* takes what is typed */
            rect r = mkrect(cx, cy - 16, CTRL_W - 62, 32);
            draw_field(s, r, &fields[i], focus_kind == F_ROW && focus_row == i, false);
            hit(rect_and(r, clip), H_FIELD, i, 0);
            rect b = mkrect(cx + CTRL_W - 56, cy - 16, 56, 32);
            ui_button(s, b, "맞추기", false, true);
            hit(rect_and(b, clip), H_ACTION, i, 0);
        } else {
            rect b = mkrect(W - PAD - 120, cy - 16, 120, 32);
            ui_button(s, b, st->label, false, true);
            hit(rect_and(b, clip), H_ACTION, i, 0);
        }
        break;
    }
    case ST_INFO: break;
    }
}

static int draw_heading(surface *s, int y, const char *text, rect clip)
{
    draw_text(s, SIDE + PAD, y + 14, text, UI_ACCENT, clip);
    return y + 40;
}

/* ---- the extra pages ---- */

static int draw_users(surface *s, int y, rect clip)
{
    int W = s->w;
    y = draw_heading(s, y + 10, "계정", clip);
    for (int i = 0; i < naccounts; i++) {
        const struct account *a = &accounts[i];
        rect r = mkrect(SIDE + PAD - 6, y, W - SIDE - 2 * PAD + 12, 48);
        if (i == user_sel) fill_round(s, rect_and(r, clip), 8, 0xFF000000 | UI_SELECT, CORNERS_ALL);
        fill_circle(s, r.x + 26, r.y + 24, 15, a->uid == 0 ? 0x64748b : UI_ACCENT);
        char g[8] = "";
        uint32_t cp;
        utf8_next(a->full[0] ? a->full : a->name, &cp);
        if (cp >= 'a' && cp <= 'z') cp -= 32;
        ui_put_utf8(g, cp);
        draw_text(s, r.x + 26 - text_width(g) / 2, r.y + 16, g, 0xffffff, clip);
        char t[256];
        snprintf(t, sizeof t, "%s%s%.80s%s", a->name, a->full[0] ? " (" : "", a->full, a->full[0] ? ")" : "");
        draw_text(s, r.x + 54, r.y + 6, t, UI_TEXT, clip);
        snprintf(t, sizeof t, "uid %d · %s · %s · %s%s", a->uid, a->home, a->shell,
                 a->has_password ? "비밀번호 있음" : a->locked ? "비밀번호 없음 (잠김)" : "비밀번호 없이 들어감",
                 a->admin ? " · 관리자" : "");
        draw_text(s, r.x + 54, r.y + 26, t, UI_MUTED, clip);
        hit(rect_and(r, clip), H_USER, i, 0);
        y += 52;
    }
    y += 6;
    bool adm = user_sel < naccounts && accounts[user_sel].admin;
    const char *const names[] = { "새 사용자", "비밀번호 바꾸기", "비밀번호 없애기", "이름 바꾸기", "셸 바꾸기",
                                  adm ? "관리자에서 빼기" : "관리자로", "지우기" };
    static const enum hit_kind kinds[] = { H_USER_ADD, H_USER_PASS, H_USER_NOPASS, H_USER_RENAME, H_USER_SHELL, H_USER_ADMIN,
                                           H_USER_DEL };
    int x = SIDE + PAD;
    for (int b = 0; b < 7; b++) {
        int w = text_width(names[b]) + 28;
        if (x + w > W - PAD) { x = SIDE + PAD; y += 40; }
        rect r = mkrect(x, y, w, 32);
        ui_button(s, r, names[b], false, true);
        hit(rect_and(r, clip), kinds[b], user_sel, 0);
        x += w + 8;
    }
    return y + 48;
}

static void size_text(unsigned long long kb, char *out, size_t len)
{
    if (kb >= 1024ull * 1024) snprintf(out, len, "%.1f GiB", kb / 1048576.0);
    else if (kb >= 1024) snprintf(out, len, "%.1f MiB", kb / 1024.0);
    else snprintf(out, len, "%llu KiB", kb);
}

static int draw_storage(surface *s, int y, rect clip)
{
    int W = s->w;
    y = draw_heading(s, y + 10, "디스크와 파티션", clip);
    if (!ndisks) {
        draw_text(s, SIDE + PAD, y, "디스크가 없습니다", UI_MUTED, clip);
        return y + 30;
    }
    for (int i = 0; i < ndisks; i++) {
        const struct disk *d = &disks[i];
        rect r = mkrect(SIDE + PAD - 6, y, W - SIDE - 2 * PAD + 12, 62);
        hline(s, r.x, r.y + r.h - 1, r.w, UI_LINE);
        char sz[32], t[512];
        size_text(d->kb, sz, sizeof sz);
        snprintf(t, sizeof t, "%s  %s", d->dev, sz);
        draw_text(s, r.x + 6, r.y + 8, t, UI_TEXT, clip);
        if (d->mounted) {
            char u[32], tot[32];
            size_text(d->used_kb, u, sizeof u);
            size_text(d->total_kb, tot, sizeof tot);
            snprintf(t, sizeof t, "%.120s (%.20s) · %s / %s 사용%s", d->dir, d->type, u, tot, d->at_boot ? " · 켤 때마다" : "");
            /* the bar of how full */
            int bw = 160, bx = r.x + r.w - 300 - bw - 16;
            fill_round(s, mkrect(bx, r.y + 12, bw, 8), 4, 0xFF000000 | ui_pal.border, CORNERS_ALL);
            if (d->total_kb)
                fill_round(s, mkrect(bx, r.y + 12, (int)(bw * d->used_kb / d->total_kb), 8), 4, 0xFF000000 | UI_ACCENT,
                           CORNERS_ALL);
        } else {
            snprintf(t, sizeof t, "붙이지 않음%s%s", d->at_boot ? " · 켤 때마다: " : "", d->at_boot ? d->dir : "");
        }
        draw_text(s, r.x + 6, r.y + 32, t, UI_MUTED, clip);
        int bx = r.x + r.w - 290;
        rect b1 = mkrect(bx, r.y + 14, 120, 32);
        ui_button(s, b1, d->mounted ? "떼기" : "붙이기", false, strcmp(d->dir, "/") != 0);
        hit(rect_and(b1, clip), d->mounted ? H_DISK_UMOUNT : H_DISK_MOUNT, i, 0);
        rect b2 = mkrect(bx + 128, r.y + 14, 160, 32);
        ui_button(s, b2, d->at_boot ? "켤 때 붙이지 않기" : "켤 때마다 붙이기", d->at_boot, d->dir[0] && strcmp(d->dir, "/"));
        hit(rect_and(b2, clip), H_DISK_BOOT, i, 0);
        y += 66;
    }
    draw_text(s, SIDE + PAD, y + 4, "포맷은 여기서 하지 않습니다 (디스크의 내용을 지키려고).", UI_MUTED, clip);
    return y + 36;
}

static int draw_launcher_order(surface *s, int y, rect clip)
{
    int W = s->w;
    y = draw_heading(s, y + 10, "시작 메뉴의 차례", clip);
    char hidden[512];
    st_get("launcher.hidden", hidden, sizeof hidden);
    for (int i = 0; i < napps; i++) {
        rect r = mkrect(SIDE + PAD - 6, y, W - SIDE - 2 * PAD + 12, 38);
        hline(s, r.x, r.y + r.h - 1, r.w, UI_LINE);
        bool hid = in_list(hidden, app_names[i]);
        draw_text(s, r.x + 8, r.y + 11, app_names[i], hid ? UI_MUTED : UI_TEXT, clip);
        int bx = r.x + r.w - 236;
        rect up = mkrect(bx, r.y + 4, 40, 30), dn = mkrect(bx + 46, r.y + 4, 40, 30), hb = mkrect(bx + 92, r.y + 4, 140, 30);
        ui_button(s, up, "▲", false, i > 0);
        ui_button(s, dn, "▼", false, i + 1 < napps);
        ui_button(s, hb, hid ? "보이기" : "숨기기", hid, true);
        hit(rect_and(up, clip), H_APP_UP, i, 0);
        hit(rect_and(dn, clip), H_APP_DOWN, i, 0);
        hit(rect_and(hb, clip), H_APP_HIDE, i, 0);
        y += 40;
    }
    if (!napps) {
        draw_text(s, SIDE + PAD, y, "창 시스템의 앱 목록을 읽지 못했습니다", UI_MUTED, clip);
        y += 30;
    }
    return y + 16;
}

static int draw_logs(surface *s, int y, rect clip)
{
    int W = s->w;
    y = draw_heading(s, y + 10, "기록 보기", clip);
    static const char *const tabs[] = { "커널 기록 (dmesg)", "프로그램 기록 (/var/log, /tmp)" };
    int x = SIDE + PAD;
    for (int t = 0; t < 2; t++) {
        int w = text_width(tabs[t]) + 28;
        rect r = mkrect(x, y, w, 32);
        ui_button(s, r, tabs[t], log_tab == t, true);
        hit(rect_and(r, clip), H_LOG_TAB, t, 0);
        x += w + 8;
    }
    rect rl = mkrect(x, y, 100, 32);
    ui_button(s, rl, "새로 보기", false, true);
    hit(rect_and(rl, clip), H_LOG_RELOAD, 0, 0);
    y += 44;
    /* the text, the last lines first in view, in a box the wheel scrolls */
    rect box = mkrect(SIDE + PAD - 6, y, W - SIDE - 2 * PAD + 12, 360);
    fill_round(s, rect_and(box, clip), 8, 0xFF000000 | (ui_pal.dark ? 0x15171b : 0xf8fafc), CORNERS_ALL);
    frame_round(s, rect_and(box, clip), 8, 0xFF000000 | UI_LINE, CORNERS_ALL);
    if (log_text) {
        int lines = 0;
        for (const char *p = log_text; *p; p++) lines += *p == '\n';
        int shown = (box.h - 16) / 18;
        int first = lines - shown - log_scroll;
        if (first < 0) first = 0;
        int ln = 0, yy = box.y + 8;
        rect in = rect_and(mkrect(box.x + 8, box.y + 6, box.w - 16, box.h - 12), clip);
        for (const char *p = log_text; *p && yy < box.y + box.h - 18;) {
            const char *e = strchr(p, '\n');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            if (ln >= first) {
                char l[512];
                snprintf(l, sizeof l, "%.*s", (int)(n < 500 ? n : 500), p);
                char cut[512];
                text_fit(l, in.w, cut, sizeof cut);
                draw_text(s, box.x + 10, yy, cut, UI_TEXT, in);
                yy += 18;
            }
            ln++;
            p += n + (e ? 1 : 0);
        }
    }
    return box.y + box.h + 20;
}

/* ---- the whole window ---- */

static void draw_side(surface *s)
{
    rect r = mkrect(0, 0, SIDE, s->h);
    fill(s, r, UI_PANEL);
    vline(s, SIDE - 1, 0, s->h, UI_LINE);
    rect sr = mkrect(12, 12, SIDE - 24, 32);
    draw_field(s, sr, &search, focus_kind == F_SEARCH, false);
    if (!search.len && !search.pre)
        draw_text(s, sr.x + 10, sr.y + 8, "설정 찾기", ui_pal.disabled, sr);
    hit(sr, H_SEARCH, 0, 0);
    bool searching = search.len || search.pre;
    for (int i = 0; i < st_ncats; i++) {
        rect row = mkrect(8, 56 + i * 36, SIDE - 16, 32);
        if (row.y + row.h > s->h) break;
        bool here = !searching && i == cat;
        if (here) fill_round(s, row, 7, 0xFF000000 | UI_SELECT, CORNERS_ALL);
        fill_round(s, mkrect(row.x + 8, row.y + 5, 22, 22), 6, 0xFF000000 | st_cats[i].colour, CORNERS_ALL);
        int gw = text_width(st_cats[i].glyph);
        draw_text(s, row.x + 19 - gw / 2, row.y + 8, st_cats[i].glyph, 0xffffff, row);
        draw_text(s, row.x + 40, row.y + 8, st_cats[i].label, here ? UI_ACCENT : UI_TEXT, row);
        hit(row, H_CAT, i, 0);
    }
}

static void draw_popup(surface *s)
{
    if (popup < 0) return;
    int rows = popup_n < 9 ? popup_n : 9;
    int h = rows * 30 + 8;
    rect r = mkrect(popup_rect.x, popup_rect.y + popup_rect.h + 4, popup_rect.w, h);
    if (r.y + r.h > s->h - STATUS) r.y = popup_rect.y - h - 4;
    if (r.y < 4) r.y = 4;
    hit(mkrect(0, 0, s->w, s->h), H_POPUP_BG, 0, 0);
    shadow_round(s, r, 8, 10, 0x40);
    fill_round(s, r, 8, 0xFF000000 | UI_BG, CORNERS_ALL);
    frame_round(s, r, 8, 0xFF000000 | ui_pal.border, CORNERS_ALL);
    for (int k = 0; k < rows; k++) {
        int i = popup_top + k;
        if (i >= popup_n) break;
        rect it = mkrect(r.x + 4, r.y + 4 + k * 30, r.w - 8, 30);
        bool cur = !strcmp(popup_items[i].value, vals[popup]);
        if (cur) fill_round(s, it, 6, 0xFF000000 | UI_SELECT, CORNERS_ALL);
        char t[256];
        text_fit(popup_items[i].label, it.w - 20, t, sizeof t);
        draw_text(s, it.x + 10, it.y + 7, t, cur ? UI_ACCENT : UI_TEXT, it);
        hit(it, H_POPUP_ITEM, i, 0);
    }
    ui_scrollbar(s, r, popup_n, rows, popup_top);
}

static rect dlg_rect(const surface *s)
{
    int h = 130 + dlg.nfields * 58 + (dlg.check_label ? 34 : 0) + (dlg.note[0] ? 24 : 0);
    return mkrect((s->w - 460) / 2, (s->h - h) / 2, 460, h);
}

static void draw_dialog(surface *s)
{
    if (dlg.kind == D_NONE) return;
    nhits = 0;                                  /* only the question answers clicks */
    fill_blend(s, surface_rect(s), 0x60000000);
    rect r = dlg_rect(s);
    shadow_round(s, r, 12, 16, 0x50);
    fill_round(s, r, 12, 0xFF000000 | UI_BG, CORNERS_ALL);
    draw_text(s, r.x + 22, r.y + 20, dlg.title, UI_TEXT, r);
    int y = r.y + 52;
    if (dlg.note[0]) {
        char t[300];
        text_fit(dlg.note, r.w - 44, t, sizeof t);
        draw_text(s, r.x + 22, y, t, UI_MUTED, r);
        y += 24;
    }
    for (int i = 0; i < dlg.nfields; i++) {
        draw_text(s, r.x + 22, y, dlg.flabel[i], UI_MUTED, r);
        rect fr = mkrect(r.x + 22, y + 20, r.w - 44, 32);
        draw_field(s, fr, &dlg.f[i], focus_kind == F_DIALOG && focus_dlg == i, dlg.secret[i]);
        hit(fr, H_DLG_FIELD, i, 0);
        y += 58;
    }
    if (dlg.check_label) {
        rect cb = mkrect(r.x + 22, y + 4, 20, 20);
        fill_round(s, cb, 4, 0xFF000000 | (dlg.check ? UI_ACCENT : UI_BG), CORNERS_ALL);
        frame_round(s, cb, 4, 0xFF000000 | ui_pal.border, CORNERS_ALL);
        if (dlg.check) {
            line(s, cb.x + 4, cb.y + 10, cb.x + 8, cb.y + 14, 0xffffff, 2);
            line(s, cb.x + 8, cb.y + 14, cb.x + 15, cb.y + 5, 0xffffff, 2);
        }
        draw_text(s, cb.x + 30, cb.y + 2, dlg.check_label, UI_TEXT, r);
        hit(mkrect(cb.x, cb.y, 300, 24), H_DLG_CHECK, 0, 0);
        y += 34;
    }
    if (dlg.err[0]) {
        char t[300];
        text_fit(dlg.err, r.w - 44, t, sizeof t);
        draw_text(s, r.x + 22, r.y + r.h - 70, t, UI_DANGER, r);
    }
    bool danger = dlg.kind == D_DELETE_USER || dlg.kind == D_UMOUNT;
    rect ok = mkrect(r.x + r.w - 22 - 100 - 8 - 90, r.y + r.h - 46, 100, 32);
    rect no = mkrect(r.x + r.w - 22 - 90, r.y + r.h - 46, 90, 32);
    if (danger) {
        fill_round(s, ok, 6, 0xFF000000 | UI_DANGER, CORNERS_ALL);
        const char *t = dlg.kind == D_DELETE_USER ? "지우기" : "떼기";
        draw_text(s, ok.x + (ok.w - text_width(t)) / 2, ok.y + 8, t, 0xffffff, ok);
    } else {
        ui_button(s, ok, "확인", true, true);
    }
    ui_button(s, no, "취소", false, true);
    hit(ok, H_DLG_OK, 0, 0);
    hit(no, H_DLG_CANCEL, 0, 0);
}

/* The password question: over a dialog too. */
static rect pw_rect(const surface *s) { return mkrect((s->w - 420) / 2, (s->h - 210) / 2, 420, 210); }

static void draw_pwdlg(surface *s)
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
    snprintf(t, sizeof t, "%.60s의 비밀번호를 적으세요", me);
    draw_text(s, r.x + 22, r.y + 52, t, UI_MUTED, r);
    rect fr = mkrect(r.x + 22, r.y + 80, r.w - 44, 32);
    draw_field(s, fr, &pwdlg.f, true, true);
    hit(fr, H_PW_FIELD, 0, 0);
    if (pwdlg.err[0]) {
        text_fit(pwdlg.err, r.w - 44, t, sizeof t);
        draw_text(s, r.x + 22, r.y + 122, t, UI_DANGER, r);
    }
    rect ok = mkrect(r.x + r.w - 22 - 100 - 8 - 90, r.y + r.h - 46, 100, 32);
    rect no = mkrect(r.x + r.w - 22 - 90, r.y + r.h - 46, 90, 32);
    ui_button(s, ok, "확인", true, true);
    ui_button(s, no, "취소", false, true);
    hit(ok, H_PW_OK, 0, 0);
    hit(no, H_PW_CANCEL, 0, 0);
}

/* DSETTINGS_DEBUG=file: where each control is after every redraw ("at KEY
 * x y w h", in the window) and what the information rows say ("value KEY
 * text"), so a test driving the mouse (tools/settingstest.c) can aim at a
 * setting without knowing the layout. */
static int debug_fd = -1;

static void debug_hits(void)
{
    if (debug_fd < 0) return;
    char buf[16384];
    int n = snprintf(buf, sizeof buf, "dsettings: draw %s\n", pwdlg.open ? "password" : popup >= 0 ? "popup" : dlg.kind != D_NONE ? "dialog" : "page");
    for (int i = 0; i < nhits && n < (int)sizeof buf - 200; i++) {
        const struct hit *h = &hits[i];
        char name[96];
        switch (h->kind) {
        case H_CAT: snprintf(name, sizeof name, "cat:%s", st_cats[h->a].id); break;
        case H_TOGGLE: case H_CHOICE: case H_SLIDER: case H_FIELD: case H_ACTION:
            snprintf(name, sizeof name, "%s", st_table[h->a].key); break;
        case H_APPLY: snprintf(name, sizeof name, "save:%s", st_table[h->a].key); break;
        case H_POPUP_ITEM: snprintf(name, sizeof name, "item:%.80s", popup_items[h->a].value); break;
        case H_USER_ADD: snprintf(name, sizeof name, "user-add"); break;
        case H_DLG_FIELD: snprintf(name, sizeof name, "dialog-field:%d", h->a); break;
        case H_DLG_OK: snprintf(name, sizeof name, "dialog-ok"); break;
        case H_PW_FIELD: snprintf(name, sizeof name, "pw-field"); break;
        case H_PW_OK: snprintf(name, sizeof name, "pw-ok"); break;
        case H_USER: snprintf(name, sizeof name, "user:%s", accounts[h->a].name); break;
        case H_USER_PASS: snprintf(name, sizeof name, "user-passwd"); break;
        case H_USER_ADMIN: snprintf(name, sizeof name, "user-admin"); break;
        case H_USER_SHELL: snprintf(name, sizeof name, "user-shell"); break;
        case H_DISK_BOOT: snprintf(name, sizeof name, "disk-boot:%s", disks[h->a].dev); break;
        case H_SEARCH: snprintf(name, sizeof name, "search"); break;
        case H_APP_UP: snprintf(name, sizeof name, "app-up:%.60s", app_names[h->a]); break;
        case H_APP_HIDE: snprintf(name, sizeof name, "app-hide:%.60s", app_names[h->a]); break;
        default: continue;
        }
        n += snprintf(buf + n, sizeof buf - (size_t)n, "dsettings: at %s %d %d %d %d\n", name, h->r.x, h->r.y, h->r.w, h->r.h);
    }
    /* and what the page's information rows say (the update page's state) */
    for (int i = 0; i < st_count && n < (int)sizeof buf - 800; i++)
        if (st_table[i].type == ST_INFO && row_shown(i, search.s))
            n += snprintf(buf + n, sizeof buf - (size_t)n, "dsettings: value %s %.600s\n", st_table[i].key, vals[i]);
    n += snprintf(buf + n, sizeof buf - (size_t)n, "dsettings: drawn %s\n", status);
    if (write(debug_fd, buf, (size_t)n) < 0) debug_fd = -1;
}

static void redraw(void)
{
    surface *s = &win->pic;
    nhits = 0;
    fill(s, surface_rect(s), UI_BG);
    char q[UI_FIELD_MAX + 8];
    st_copy(q, sizeof q, search.s);
    if (search.pre) {
        size_t n = strlen(q);
        if (n + 5 < sizeof q) q[n + ui_put_utf8(q + n, search.pre)] = 0;
    }
    rect clip = mkrect(SIDE, 0, s->w - SIDE, s->h - STATUS);
    int y = 16 - scroll;
    if (q[0]) {
        char h[300];
        snprintf(h, sizeof h, "\"%.200s\" 찾기", q);
        draw_text_scaled(s, SIDE + PAD, y, h, UI_TEXT, 2, clip);
        y += 52;
        int found = 0;
        for (int c = 0; c < st_ncats; c++) {
            bool any = false;
            for (int i = 0; i < st_count; i++) {
                if (strcmp(st_table[i].cat, st_cats[c].id) || !row_shown(i, q)) continue;
                if (!any) { y = draw_heading(s, y, st_cats[c].label, clip); any = true; }
                draw_row(s, i, y, clip);
                y += row_height(&st_table[i]);
                found++;
            }
            if (any) y += 8;
        }
        if (!found) draw_text(s, SIDE + PAD, y + 20, "맞는 설정이 없습니다", UI_MUTED, clip);
    } else {
        draw_text_scaled(s, SIDE + PAD, y, st_cats[cat].label, UI_TEXT, 2, clip);
        y += 56;
        for (int i = 0; i < st_count; i++) {
            if (!row_shown(i, "")) continue;
            draw_row(s, i, y, clip);
            y += row_height(&st_table[i]);
        }
        const char *id = st_cats[cat].id;
        if (!strcmp(id, "users")) y = draw_users(s, y, clip);
        else if (!strcmp(id, "storage")) y = draw_storage(s, y, clip);
        else if (!strcmp(id, "apps")) y = draw_launcher_order(s, y, clip);
        else if (!strcmp(id, "developer")) y = draw_logs(s, y, clip);
    }
    page_h = y + scroll + 20;
    ui_scrollbar(s, clip, page_h, clip.h, scroll);
    /* the status line */
    rect st = mkrect(SIDE, s->h - STATUS, s->w - SIDE, STATUS);
    fill(s, st, UI_PANEL);
    hline(s, SIDE, st.y, st.w, UI_LINE);
    char t[400];
    text_fit(status[0] ? status : "바꾼 것은 바로 저장됩니다. 키: /etc/ditto/settings.conf, ~/.config/ditto/settings.conf", st.w - 24,
             t, sizeof t);
    draw_text(s, st.x + 12, st.y + 7, t, status_bad ? UI_DANGER : UI_MUTED, st);
    draw_side(s);
    draw_popup(s);
    draw_dialog(s);
    draw_pwdlg(s);
    dw_damage(win, surface_rect(s));
    debug_hits();
}

/* ---- changing ---- */

static void changed(int i)
{
    const struct setting *s = &st_table[i];
    st_reload();
    refresh_values();
    if (s->type == ST_ACTION) say(false, "%s: 했습니다", s->label);
    else if (s->when == ST_NOW) say(false, "%s: %s", s->label, labels[i][0] ? labels[i] : vals[i]);
    else say(false, "%s: %s — %s", s->label, labels[i][0] ? labels[i] : vals[i], st_when_text(s->when));
}

static void set_value(int i, const char *v)
{
    char err[512];
    const struct setting *s = &st_table[i];
    if (!as_root && st_needs_root(s)) {
        /* the machine's: through the command, as an administrator */
        if (!may(P_SET, i, 0, v, !strcmp(s->key, "user.shell"))) return;
        const char *args[] = { "set", s->key, v, NULL };
        if (admin_do(args, NULL, err, sizeof err)) changed(i);
        else say(true, "%s", err);
        refresh_values();
        return;
    }
    if (st_set(s->key, v, err, sizeof err)) changed(i);
    else say(true, "%s", err);
    refresh_values();
}

static void open_popup(int i)
{
    popup = i;
    popup_n = st_choices(&st_table[i], popup_items, 96);
    popup_top = 0;
    for (int k = 0; k < popup_n; k++)
        if (!strcmp(popup_items[k].value, vals[i]) && k >= 9) popup_top = k - 4;
    if (popup_top > popup_n - 9) popup_top = popup_n > 9 ? popup_n - 9 : 0;
}

static void slider_value(int i, int x)
{
    const struct setting *s = &st_table[i];
    int x0 = drag_track.x + 8, x1 = drag_track.x + drag_track.w - 70;
    long v = s->min + (long)(x - x0) * (s->max - s->min) / (x1 - x0 > 0 ? x1 - x0 : 1);
    int step = s->step > 0 ? s->step : 1;
    v = s->min + (v - s->min + step / 2) / step * step;
    if (v < s->min) v = s->min;
    if (v > s->max) v = s->max;
    drag_value = (int)v;
}

static void save_pinned(void)
{
    char list[2048] = "";
    for (int i = 0; i < napps; i++) {
        if (i) strncat(list, ",", sizeof list - strlen(list) - 1);
        strncat(list, app_names[i], sizeof list - strlen(list) - 1);
    }
    char err[256];
    if (!st_set("launcher.pinned", list, err, sizeof err)) say(true, "%s", err);
    else say(false, "시작 메뉴의 차례를 바꿨습니다");
}

static void dialog_field(int k, const char *label, const char *text, bool secret)
{
    dlg.flabel[k] = label;
    dlg.secret[k] = secret;
    ui_field_set(&dlg.f[k], text);
    dlg.nfields = k + 1;
}

static void dialog_ok(void)
{
    char err[256] = "";
    bool ok = true;
    const struct account *a = dlg.target >= 0 && dlg.target < naccounts ? &accounts[dlg.target] : NULL;
    const struct disk *d = dlg.target >= 0 && dlg.target < ndisks ? &disks[dlg.target] : NULL;
    /* what can be told before asking for the password */
    if (dlg.kind == D_PASSWORD) {
        if (strcmp(dlg.f[0].s, dlg.f[1].s)) { st_copy(dlg.err, sizeof dlg.err, "두 비밀번호가 다릅니다"); return; }
        if (!dlg.f[0].len) { st_copy(dlg.err, sizeof dlg.err, "비밀번호를 적으세요 (없애려면 '비밀번호 없애기')"); return; }
    }
    if (dlg.kind == D_ADD_USER && !users_valid_name(dlg.f[0].s)) {
        st_copy(dlg.err, sizeof dlg.err, "이름은 영어 소문자로 시작하고 소문자, 숫자, _, -만 쓸 수 있습니다 (32자까지)");
        return;
    }
    if (dlg.kind == D_MOUNT && dlg.f[0].s[0] != '/') { st_copy(dlg.err, sizeof dlg.err, "폴더는 / 로 시작합니다"); return; }
    if (dlg.kind != D_NONE && !may(P_DIALOG, 0, 0, NULL, dlg.kind == D_PASSWORD && a && is_me(a->name))) return;
    switch (dlg.kind) {
    case D_ADD_USER: {
        const char *add[] = { "user", "add", dlg.f[0].s, dlg.f[1].s, NULL };
        ok = admin_do(add, NULL, err, sizeof err);
        const char *pw[] = { "user", "passwd", dlg.f[0].s, "--stdin", NULL };
        if (ok && dlg.f[2].len) ok = admin_do(pw, dlg.f[2].s, err, sizeof err);
        if (ok) say(false, "%s 사용자를 만들었습니다 (홈: /home/%s)", dlg.f[0].s, dlg.f[0].s);
        break;
    }
    case D_PASSWORD: {
        if (!a) { ok = false; break; }
        const char *pw[] = { "user", "passwd", a->name, "--stdin", NULL };
        ok = admin_do(pw, dlg.f[0].s, err, sizeof err);
        if (ok) say(false, "%s의 비밀번호를 바꿨습니다", a->name);
        break;
    }
    case D_RENAME: {
        if (!a) { ok = false; break; }
        char old[40], full[96];
        st_copy(old, sizeof old, a->name);
        st_copy(full, sizeof full, a->full);
        const char *mv[] = { "user", "rename", old, dlg.f[0].s, NULL };
        if (strcmp(old, dlg.f[0].s)) ok = admin_do(mv, NULL, err, sizeof err);
        const char *fu[] = { "user", "full", dlg.f[0].s, dlg.f[1].s, NULL };
        if (ok && strcmp(full, dlg.f[1].s)) ok = admin_do(fu, NULL, err, sizeof err);
        if (ok) {
            char who[64], e2[200];
            st_get("users.autologin", who, sizeof who);
            const char *al[] = { "set", "users.autologin", dlg.f[0].s, NULL };
            if (!strcmp(who, old) && strcmp(old, dlg.f[0].s)) admin_do(al, NULL, e2, sizeof e2);
            say(false, "%s → %s", old, dlg.f[0].s);
        }
        break;
    }
    case D_DELETE_USER: {
        if (!a) { ok = false; break; }
        const char *rm[] = { "user", "delete", a->name, dlg.check ? "--home" : NULL, NULL };
        ok = admin_do(rm, NULL, err, sizeof err);
        if (ok) say(false, "%s 사용자를 지웠습니다%s", a->name, dlg.check ? " (홈 폴더도)" : "");
        break;
    }
    case D_MOUNT: {
        if (!d) { ok = false; break; }
        const char *m[] = { "mount", d->dev, dlg.f[0].s, NULL };
        ok = admin_do(m, NULL, err, sizeof err);
        if (ok) say(false, "%s를 %s에 붙였습니다", d->dev, dlg.f[0].s);
        else if (!err[0]) st_copy(err, sizeof err, "붙이지 못했습니다");
        break;
    }
    case D_UMOUNT: {
        if (!d) { ok = false; break; }
        const char *u[] = { "umount", d->dir, NULL };
        ok = admin_do(u, NULL, err, sizeof err);
        if (ok) say(false, "%s를 뗐습니다", d->dev);
        break;
    }
    case D_NONE: break;
    }
    if (!ok) { st_copy(dlg.err, sizeof dlg.err, err); return; }
    for (int i = 0; i < 3; i++) explicit_bzero(dlg.f[i].s, sizeof dlg.f[i].s);
    dlg.kind = D_NONE;
    focus_kind = F_SEARCH;
    st_reload();
    load_users();
    load_disks();
    refresh_values();
}

/* A button on the accounts or disks page that changes them at once. */
static void admin_hit(enum hit_kind k, int i)
{
    char err[256];
    if (k == H_DISK_BOOT) {
        if (i < 0 || i >= ndisks) return;
        struct disk *d = &disks[i];
        if (!d->dir[0] || !strcmp(d->dir, "/")) return;
        if (!may(P_HIT, i, k, NULL, false)) return;
        /* keep or drop its line in /etc/fstab */
        const char *f[] = { "fstab", d->dev, d->dir, d->type[0] ? d->type : "auto", d->at_boot ? "off" : "on", NULL };
        if (admin_do(f, NULL, err, sizeof err)) say(false, "%s: %s", d->dev, d->at_boot ? "켤 때 붙이지 않습니다" : "켤 때마다 붙입니다");
        else say(true, "%s", err);
        load_disks();
        return;
    }
    if (i < 0 || i >= naccounts) return;
    const struct account *a = &accounts[i];
    char name[40];
    st_copy(name, sizeof name, a->name);
    switch (k) {
    case H_USER_NOPASS: {
        if (!may(P_HIT, i, k, NULL, is_me(name))) return;
        const char *c[] = { "user", "passwd", name, "--none", NULL };
        if (admin_do(c, NULL, err, sizeof err)) say(false, "%s: 이제 비밀번호 없이 들어갑니다", name);
        else say(true, "%s", err);
        break;
    }
    case H_USER_SHELL: {
        /* the next of the installed shells (/etc/shells) */
        char sh[24][128];
        int n = users_shells(sh, 24, true);
        if (!n) { say(true, "/etc/shells에 설치된 셸이 없습니다"); return; }
        int cur = 0;
        for (int j = 0; j < n; j++)
            if (!strcmp(sh[j], a->shell)) cur = j;
        char next[128];
        st_copy(next, sizeof next, sh[(cur + 1) % n]);
        if (!may(P_HIT, i, k, NULL, is_me(name))) return;
        const char *c[] = { "user", "shell", name, next, NULL };
        if (admin_do(c, NULL, err, sizeof err)) say(false, "%s의 셸: %s (다시 로그인하면 바뀝니다)", name, next);
        else say(true, "%s", err);
        break;
    }
    case H_USER_ADMIN: {
        if (a->uid == 0) { say(true, "root는 늘 관리자입니다"); return; }
        bool to = !a->admin;
        if (!may(P_HIT, i, k, NULL, false)) return;
        const char *c[] = { "user", "admin", name, to ? "on" : "off", NULL };
        if (admin_do(c, NULL, err, sizeof err))
            say(false, "%s: %s", name, to ? "관리자입니다 (wheel 그룹)" : "관리자가 아닙니다");
        else say(true, "%s", err);
        break;
    }
    default: return;
    }
    st_reload();
    load_users();
    refresh_values();
}

/* The password was given: check it, then do what waited for it. */
static void password_ok(void)
{
    st_copy(admin_pw, sizeof admin_pw, pwdlg.f.s);
    explicit_bzero(pwdlg.f.s, sizeof pwdlg.f.s);
    ui_field_set(&pwdlg.f, "");
    char out[400];
    const char *args[] = { "auth", pend.self ? "--self" : NULL, NULL };
    int st = run_settings(args, NULL, out, sizeof out);
    if (st != 0) {
        explicit_bzero(admin_pw, sizeof admin_pw);
        st_copy(pwdlg.err, sizeof pwdlg.err, out[0] ? out : "비밀번호가 맞지 않습니다");
        return;
    }
    pwdlg.open = false;
    enum pend_kind k = pend.kind;
    pend.kind = P_NONE;
    if (k == P_SET) set_value(pend.a, pend.v);
    else if (k == P_DIALOG) dialog_ok();
    else if (k == P_HIT) admin_hit(pend.hk, pend.a);
}

static void password_cancel(void)
{
    explicit_bzero(pwdlg.f.s, sizeof pwdlg.f.s);
    ui_field_set(&pwdlg.f, "");
    pwdlg.open = false;
    pend.kind = P_NONE;
    say(true, "바꾸지 않았습니다 (관리자 권한이 필요합니다)");
}

static void click(int x, int y, bool dbl)
{
    (void)dbl;
    struct hit *h = NULL;
    for (int i = nhits - 1; i >= 0; i--)
        if (rect_has(hits[i].r, x, y)) { h = &hits[i]; break; }
    if (pwdlg.open) {
        if (!h) return;
        if (h->kind == H_PW_FIELD) ui_field_click(&pwdlg.f, h->r, x);
        else if (h->kind == H_PW_OK) password_ok();
        else if (h->kind == H_PW_CANCEL) password_cancel();
        return;
    }
    if (dlg.kind != D_NONE) {
        if (!h) return;
        if (h->kind == H_DLG_FIELD) { focus_dlg = h->a; ui_field_click(&dlg.f[h->a], h->r, x); }
        else if (h->kind == H_DLG_OK) dialog_ok();
        else if (h->kind == H_DLG_CANCEL) { dlg.kind = D_NONE; focus_kind = F_SEARCH; }
        else if (h->kind == H_DLG_CHECK) dlg.check = !dlg.check;
        return;
    }
    if (popup >= 0) {
        if (h && h->kind == H_POPUP_ITEM) {
            int i = popup;
            popup = -1;
            set_value(i, popup_items[h->a].value);
        } else {
            popup = -1;
        }
        return;
    }
    if (!h) return;
    if (h->kind != H_FIELD && focus_kind == F_ROW) focus_kind = F_SEARCH;
    const struct setting *s = h->a >= 0 && h->a < st_count ? &st_table[h->a] : NULL;
    switch (h->kind) {
    case H_CAT:
        ui_field_set(&search, "");
        enter_category(h->a);
        break;
    case H_SEARCH:
        focus_kind = F_SEARCH;
        ui_field_click(&search, h->r, x);
        break;
    case H_TOGGLE:
        set_value(h->a, strcmp(vals[h->a], "on") ? "on" : "off");
        break;
    case H_CHOICE:
        open_popup(h->a);
        break;
    case H_SLIDER:
        dragging = h->a;
        drag_track = h->r;
        slider_value(h->a, x);
        break;
    case H_FIELD:
        focus_kind = F_ROW;
        focus_row = h->a;
        ui_field_click(&fields[h->a], h->r, x);
        break;
    case H_APPLY:
        set_value(h->a, fields[h->a].s);
        break;
    case H_ACTION: {
        say(false, "%s…", s->label);
        redraw();
        set_value(h->a, fields[h->a].s);
        break;
    }
    case H_USER: user_sel = h->a; break;
    case H_USER_ADD:
        open_dialog(D_ADD_USER, "새 사용자", -1);
        dialog_field(0, "로그인 이름 (영어 소문자)", "", false);
        dialog_field(1, "표시할 이름", "", false);
        dialog_field(2, "비밀번호 (비우면 자동 로그인으로만)", "", true);
        snprintf(dlg.note, sizeof dlg.note, "홈 폴더는 /home/이름에 만듭니다");
        break;
    case H_USER_PASS:
        if (h->a >= naccounts) break;
        open_dialog(D_PASSWORD, "비밀번호 바꾸기", h->a);
        snprintf(dlg.note, sizeof dlg.note, "%s의 새 비밀번호 (/etc/shadow에 SHA-512로)", accounts[h->a].name);
        dialog_field(0, "새 비밀번호", "", true);
        dialog_field(1, "한 번 더", "", true);
        break;
    case H_USER_RENAME:
        if (h->a >= naccounts) break;
        if (accounts[h->a].uid == 0) { say(true, "root의 이름은 바꿀 수 없습니다"); break; }
        open_dialog(D_RENAME, "이름 바꾸기", h->a);
        dialog_field(0, "로그인 이름", accounts[h->a].name, false);
        dialog_field(1, "표시할 이름", accounts[h->a].full, false);
        snprintf(dlg.note, sizeof dlg.note, "홈 폴더가 /home/%s이면 함께 옮깁니다", accounts[h->a].name);
        break;
    case H_USER_DEL:
        if (h->a >= naccounts) break;
        open_dialog(D_DELETE_USER, "사용자 지우기", h->a);
        snprintf(dlg.note, sizeof dlg.note, "%s 계정을 지웁니다. 되돌릴 수 없습니다.", accounts[h->a].name);
        dlg.check_label = "홈 폴더와 그 안의 파일도 지우기";
        break;
    case H_DISK_MOUNT: {
        open_dialog(D_MOUNT, "디스크 붙이기", h->a);
        char dir[300];
        const char *b = strrchr(disks[h->a].dev, '/');
        snprintf(dir, sizeof dir, "/mnt/%s", b ? b + 1 : "disk");
        dialog_field(0, "붙일 폴더", disks[h->a].dir[0] ? disks[h->a].dir : dir, false);
        snprintf(dlg.note, sizeof dlg.note, "%s의 파일 시스템은 알아서 찾습니다", disks[h->a].dev);
        break;
    }
    case H_DISK_UMOUNT:
        if (!strcmp(disks[h->a].dir, "/")) { say(true, "/는 뗄 수 없습니다"); break; }
        open_dialog(D_UMOUNT, "디스크 떼기", h->a);
        snprintf(dlg.note, sizeof dlg.note, "%s를 %s에서 뗍니다. 쓰던 파일은 먼저 닫으세요.", disks[h->a].dev, disks[h->a].dir);
        break;
    case H_DISK_BOOT: case H_USER_NOPASS: case H_USER_SHELL: case H_USER_ADMIN: admin_hit(h->kind, h->a); break;
    case H_APP_UP: case H_APP_DOWN: {
        int i = h->a, j = h->kind == H_APP_UP ? i - 1 : i + 1;
        if (j < 0 || j >= napps) break;
        char t[64];
        memcpy(t, app_names[i], 64);
        memcpy(app_names[i], app_names[j], 64);
        memcpy(app_names[j], t, 64);
        save_pinned();
        break;
    }
    case H_APP_HIDE: {
        char hidden[512], out[600] = "", err[256];
        st_get("launcher.hidden", hidden, sizeof hidden);
        bool was = in_list(hidden, app_names[h->a]);
        char *sv = NULL;
        for (char *p = strtok_r(hidden, ",", &sv); p; p = strtok_r(NULL, ",", &sv)) {
            while (*p == ' ') p++;
            if (!*p || !strcmp(p, app_names[h->a])) continue;
            if (out[0]) strncat(out, ",", sizeof out - strlen(out) - 1);
            strncat(out, p, sizeof out - strlen(out) - 1);
        }
        if (!was) {
            if (out[0]) strncat(out, ",", sizeof out - strlen(out) - 1);
            strncat(out, app_names[h->a], sizeof out - strlen(out) - 1);
        }
        if (st_set("launcher.hidden", out, err, sizeof err))
            say(false, "%s: %s", app_names[h->a], was ? "시작 메뉴에 보입니다" : "숨겼습니다 (찾으면 나옵니다)");
        else say(true, "%s", err);
        break;
    }
    case H_LOG_TAB: log_tab = h->a; load_log(); break;
    case H_LOG_RELOAD: load_log(); break;
    default: break;
    }
}

static ui_field *focused_field(void)
{
    if (pwdlg.open) return &pwdlg.f;
    if (focus_kind == F_DIALOG && dlg.kind != D_NONE) return &dlg.f[focus_dlg];
    if (focus_kind == F_ROW && focus_row >= 0) return &fields[focus_row];
    return &search;
}

static void key(const struct dw_ev_key *k)
{
    bool ctrl = k->mods & DW_MOD_CTRL;
    if (pwdlg.open) {
        if (k->code == KEY_ESC) password_cancel();
        else if (k->code == KEY_ENTER || k->code == KEY_KPENTER) password_ok();
        else ui_field_key(&pwdlg.f, k);
        return;
    }
    if (dlg.kind != D_NONE) {
        if (k->code == KEY_ESC) { dlg.kind = D_NONE; focus_kind = F_SEARCH; return; }
        if (k->code == KEY_ENTER || k->code == KEY_KPENTER) { dialog_ok(); return; }
        if (k->code == KEY_TAB && dlg.nfields) { focus_dlg = (focus_dlg + 1) % dlg.nfields; return; }
        if (dlg.nfields) ui_field_key(&dlg.f[focus_dlg], k);
        return;
    }
    if (popup >= 0) {
        if (k->code == KEY_ESC) popup = -1;
        return;
    }
    if (ctrl && (k->text[0] | 0x20) == 'f') { focus_kind = F_SEARCH; search.sel = 0; search.cur = search.len; return; }
    if (focus_kind == F_ROW && focus_row >= 0) {
        if (k->code == KEY_ENTER || k->code == KEY_KPENTER) {
            set_value(focus_row, fields[focus_row].s);
            return;
        }
        if (k->code == KEY_ESC) {
            ui_field_set(&fields[focus_row], vals[focus_row]);
            focus_kind = F_SEARCH;
            return;
        }
        ui_field_key(&fields[focus_row], k);
        return;
    }
    /* the search */
    if (k->code == KEY_ESC) { ui_field_set(&search, ""); scroll = 0; return; }
    if (k->code == KEY_UP || k->code == KEY_DOWN) {
        if (search.len) return;
        int c = cat + (k->code == KEY_UP ? -1 : 1);
        if (c >= 0 && c < st_ncats) enter_category(c);
        return;
    }
    if (k->code == KEY_PAGEDOWN) { scroll += win->pic.h / 2; return; }
    if (k->code == KEY_PAGEUP) { scroll -= win->pic.h / 2; if (scroll < 0) scroll = 0; return; }
    int before = search.len;
    ui_field_key(&search, k);
    if (search.len != before) { scroll = 0; refresh_values(); }
}

static void clamp_scroll(void)
{
    int room = win->pic.h - STATUS;
    if (scroll > page_h - room) scroll = page_h - room;
    if (scroll < 0) scroll = 0;
}

static void mouse(const struct dw_ev_mouse *m)
{
    static long long last_click;
    if (m->kind == DW_MOUSE_DOWN && m->button == DW_BUTTON_LEFT) {
        long long t = now_ms();
        click(m->x, m->y, t - last_click < 400);
        last_click = t;
    } else if (m->kind == DW_MOUSE_MOVE && dragging >= 0) {
        slider_value(dragging, m->x);
    } else if (m->kind == DW_MOUSE_UP && dragging >= 0) {
        int i = dragging;
        dragging = -1;
        char v[32];
        snprintf(v, sizeof v, "%d", drag_value);
        set_value(i, v);
    } else if (m->kind == DW_MOUSE_WHEEL) {
        if (popup >= 0) {
            popup_top -= m->wheel;
            if (popup_top > popup_n - 9) popup_top = popup_n - 9;
            if (popup_top < 0) popup_top = 0;
        } else if (!strcmp(st_cats[cat].id, "developer") && !search.len && m->y > 200) {
            log_scroll += m->wheel * 3;
            if (log_scroll < 0) log_scroll = 0;
        } else {
            scroll -= m->wheel * 40;
            clamp_scroll();
        }
    }
}

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")))) {
        printf("사용법: dsettings [분류]\nDitto의 설정 앱입니다. 분류: ");
        for (int i = 0; i < st_ncats; i++) printf("%s%s", i ? ", " : "", st_cats[i].id);
        printf("\n명령으로는 settings get/set 키 값\n");
        return argc > 2 ? 2 : 0;
    }
    if (!font_load(FONT_PATH)) {
        fprintf(stderr, "dsettings: 글꼴을 읽을 수 없습니다: %s\n", FONT_PATH);
        return 1;
    }
    fields = calloc((size_t)st_count, sizeof *fields);
    vals = calloc((size_t)st_count, sizeof *vals);
    labels = calloc((size_t)st_count, sizeof *labels);
    if (!fields || !vals || !labels) return 1;
    int start = 0;
    if (argc == 2)
        for (int i = 0; i < st_ncats; i++)
            if (!strcmp(argv[1], st_cats[i].id) || !strcmp(argv[1], st_cats[i].label)) start = i;
    as_root = geteuid() == 0;
    signal(SIGPIPE, SIG_IGN);           /* settings may stop reading the password */
    if (getenv("DSETTINGS_DEBUG")) debug_fd = open(getenv("DSETTINGS_DEBUG"), O_WRONLY | O_CLOEXEC | O_NOCTTY);
    if (dw_connect() < 0) {
        fprintf(stderr, "dsettings: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    int sw, sh;
    dw_screen_size(&sw, &sh);
    int ww = sw >= 1000 ? 900 : sw - 40, wh = sh >= 768 ? 600 : sh - 110;
    win = dw_create(ww, wh, "설정", 0);
    if (!win) { perror("dsettings"); return 1; }
    enter_category(start);
    redraw();
    uint64_t stamp = st_stamp();
    dw_event ev;
    int r;
    while ((r = dw_next(&ev, 1000)) >= 0) {
        if (r == 0) {
            /* every second: the clock and the network's state, and what
             * another program (settings set ...) may have changed */
            bool info = false;
            for (int i = 0; i < st_count; i++)
                if (st_table[i].type == ST_INFO && row_shown(i, search.s)) info = true;
            if (st_stamp() != stamp) { stamp = st_stamp(); refresh_values(); info = true; }
            if (info && dragging < 0) { refresh_values(); redraw(); }
            continue;
        }
        bool draw = true;
        switch (ev.type) {
        case DW_EV_KEY:
            if (ev.u.key.down) key(&ev.u.key);
            else draw = false;
            break;
        case DW_EV_PREEDIT:
            ui_field_preedit(focused_field(), ev.u.preedit.cp);
            break;
        case DW_EV_MOUSE:
            if (ev.u.mouse.kind == DW_MOUSE_MOVE && dragging < 0) draw = false;
            else mouse(&ev.u.mouse);
            break;
        case DW_EV_RESIZE:
            clamp_scroll();
            break;
        case DW_EV_CLOSE:
            dw_destroy(win);
            return 0;
        default:
            draw = false;
        }
        if (draw) {
            stamp = st_stamp();
            redraw();
        }
    }
    return 0;
}

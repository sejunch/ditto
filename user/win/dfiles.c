/*
 * dfiles: the file manager.
 *
 * Folders on the left (home, the whole disk, /tmp, the trash), the
 * folder's files on the right with their size and date.  Double-click
 * (or Enter) opens: folders here, text in the text editor, .ppm pictures
 * in the paint program, programs run.
 * Copy, cut and paste whole folders (the clipboard is shared, so two
 * windows can pass files), rename in place, new folders, and the trash,
 * which keeps where each thing came from so it can go back.  What the
 * files themselves go through is fileops.c, which the tests check.
 *
 *   Enter open        Backspace / Alt+Up  up a folder   Alt+Left / Right back / forward
 *   F2 rename         Delete  to the trash             Shift+Delete  delete for good
 *   Ctrl+C / X / V    Ctrl+A  everything               Ctrl+Shift+N  new folder
 *   Ctrl+L  type a path   Ctrl+H  hidden files          F5  look again
 *   letters jump to the name that starts with them
 *
 * usage: dfiles [FOLDER]
 *
 * SPDX-License-Identifier: MIT
 */
#include "dwin.h"
#include "fileops.h"
#include "ui.h"
#include "../settings/settings.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BAR     46              /* the tool bar */
#define SIDE    176             /* the places on the left */
#define HEAD    28              /* the column names */
#define ROW     28
#define STATUS  26
#define MENU_W  210
#define MENU_ROW 28

static dw_window *win;
static char cwd[FO_PATH_MAX];
static char home[FO_PATH_MAX];
static char trash[FO_PATH_MAX];
static struct fentry *ent;
static bool *sel;
static int n;
static int curi = -1, anchori = -1;     /* the row with the focus, the shift anchor */
static int top;
static bool hidden;
static time_t dir_mtime;
static char message[300];
static bool message_bad;
static bool ctrl_held, shift_held;

/* back and forward */
#define HIST 64
static char back[HIST][FO_PATH_MAX], fwd[HIST][FO_PATH_MAX];
static int nback, nfwd;

/* editing a name (rename or new folder), or the path */
static int renaming = -1;
static ui_field f_name, f_path;
static bool editing_path;

/* the right-click menu */
static bool menu_open;
static int menu_x, menu_y, menu_hover = -1;
static int menu_items[16], menu_n;

/* a question before something that can't be undone */
static bool asking;
/* opening an AppImage that is not in the launcher yet: put it there, or
 * run it just this once (user/cmd/appimage.c does either) */
#define APPIMAGE_CMD "/usr/lib/ditto/bin/appimage"
static bool ai_asking;
static char ai_path[FO_PATH_MAX], ai_name[FO_NAME_MAX];

/* type-ahead */
static char ahead[64];
static long long ahead_ms;

static long long last_click_ms;
static int last_click_row = -1;

static void say(bool bad, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(bool bad, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof message, fmt, ap);
    va_end(ap);
    message_bad = bad;
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool in_trash(void) { return !strcmp(cwd, trash); }

/* ---- places ---- */

struct place { const char *name; char path[FO_PATH_MAX]; uint32_t colour; const char *glyph; };
static struct place places[12];
static int nplaces;

/* The desktop's folders (다운로드, 문서...): where ~/.config/user-dirs.dirs
 * puts them (xdg-user-dirs, which Firefox and GTK read too), else the
 * Korean names; only those that are there. */
static void add_user_dirs(void)
{
    static const struct { const char *key, *dflt, *glyph; uint32_t colour; } xdg[] = {
        { "DOWNLOAD", "다운로드", "다", 0x16a34a }, { "DOCUMENTS", "문서", "문", 0x7c3aed },
        { "PICTURES", "사진", "사", 0xdb2777 }, { "MUSIC", "음악", "음", 0xea580c },
        { "VIDEOS", "동영상", "동", 0xdc2626 }, { "DESKTOP", "바탕화면", "바", 0x0d9488 },
    };
    char conf[FO_PATH_MAX + 32], line[FO_PATH_MAX];
    snprintf(conf, sizeof conf, "%s/.config/user-dirs.dirs", home);
    for (size_t i = 0; i < sizeof xdg / sizeof xdg[0]; i++) {
        char path[2 * FO_PATH_MAX + 2];
        snprintf(path, sizeof path, "%s/%s", home, xdg[i].dflt);
        FILE *f = fopen(conf, "r");
        char want[64];
        snprintf(want, sizeof want, "XDG_%s_DIR=\"", xdg[i].key);
        while (f && fgets(line, sizeof line, f)) {
            if (strncmp(line, want, strlen(want))) continue;
            char *v = line + strlen(want), *end = strchr(v, '"');
            if (end) *end = 0;
            if (!strncmp(v, "$HOME/", 6)) snprintf(path, sizeof path, "%s/%s", home, v + 6);
            else if (v[0] == '/') snprintf(path, sizeof path, "%s", v);
        }
        if (f) fclose(f);
        struct stat st;
        size_t hl = strlen(home);
        if (strlen(path) >= FO_PATH_MAX || stat(path, &st) || !S_ISDIR(st.st_mode) || !strcmp(path, home) ||
            (!strncmp(path, home, hl) && !strcmp(path + hl, "/"))) continue;
        struct place *p = &places[nplaces++];
        *p = (struct place){ NULL, "", xdg[i].colour, xdg[i].glyph };
        memcpy(p->path, path, strlen(path) + 1);
        p->name = strrchr(p->path, '/') + 1;      /* the folder's own name */
    }
}

static void set_places(void)
{
    nplaces = 0;
    places[nplaces++] = (struct place){ "홈", "", 0x2563eb, "집" };
    snprintf(places[0].path, FO_PATH_MAX, "%s", home);
    add_user_dirs();
    places[nplaces++] = (struct place){ "컴퓨터 전체", "/", 0x4b5563, "/" };
    places[nplaces++] = (struct place){ "임시 파일", "/tmp", 0x0891b2, "임" };
    places[nplaces] = (struct place){ "휴지통", "", 0x6b7280, "휴" };
    snprintf(places[nplaces++].path, FO_PATH_MAX, "%s", trash);
}

/* ---- the folder ---- */

static int selected_count(void)
{
    int k = 0;
    for (int i = 0; i < n; i++) k += sel[i];
    return k;
}

static void path_of(int i, char *out, size_t len) { fo_join(cwd, ent[i].name, out, len); }

static int list_rows(void) { return (win->pic.h - BAR - HEAD - STATUS) / ROW; }

static void reveal(int i)
{
    if (i < 0) return;
    int r = list_rows();
    if (i < top) top = i;
    if (i >= top + r) top = i - r + 1;
}

static void select_only(int i)
{
    for (int k = 0; k < n; k++) sel[k] = false;
    if (i >= 0 && i < n) sel[i] = true;
    curi = anchori = i;
    reveal(i);
}

/* Read the folder again, keeping what was selected (by name). */
static bool reload(const char *focus_name)
{
    struct fentry *v;
    int k = fo_list(cwd, hidden || in_trash(), &v);
    if (k < 0) {
        say(true, "열 수 없습니다: %s (%s)", cwd, strerror(-k));
        return false;
    }
    char keep_focus[FO_NAME_MAX] = "";
    if (focus_name) snprintf(keep_focus, sizeof keep_focus, "%s", focus_name);
    else if (curi >= 0 && curi < n) snprintf(keep_focus, sizeof keep_focus, "%s", ent[curi].name);
    bool *ns = calloc((size_t)k + 1, sizeof *ns);
    for (int i = 0; i < n; i++) {
        if (!sel[i] || focus_name) continue;
        for (int j = 0; j < k; j++)
            if (!strcmp(v[j].name, ent[i].name)) ns[j] = true;
    }
    free(ent);
    free(sel);
    ent = v;
    sel = ns;
    n = k;
    curi = anchori = -1;
    for (int j = 0; j < n; j++)
        if (!strcmp(ent[j].name, keep_focus)) curi = anchori = j;
    if (focus_name && curi >= 0) sel[curi] = true;
    struct stat st;
    dir_mtime = stat(cwd, &st) == 0 ? st.st_mtime : 0;
    if (top > n - 1) top = n > 0 ? n - 1 : 0;
    reveal(curi);
    return true;
}

static void go(const char *path, bool remember)
{
    char old[FO_PATH_MAX];
    snprintf(old, sizeof old, "%s", cwd);
    char p[FO_PATH_MAX];
    snprintf(p, sizeof p, "%s", path);
    size_t l = strlen(p);
    while (l > 1 && p[l - 1] == '/') p[--l] = 0;
    struct stat st;
    if (stat(p, &st) < 0 || !S_ISDIR(st.st_mode)) {
        say(true, "폴더가 아닙니다: %s", p);
        return;
    }
    if (access(p, R_OK | X_OK) < 0) {
        say(true, "열어 볼 권한이 없습니다: %s", p);
        return;
    }
    snprintf(cwd, sizeof cwd, "%s", p);
    top = 0;
    renaming = -1;
    /* coming back up: the folder we came from gets the focus */
    char from[FO_NAME_MAX] = "";
    size_t ol = strlen(p);
    if (!strncmp(old, p, ol) && (old[ol] == '/' || (ol == 1 && old[1]))) {
        const char *rest = old + ol + (ol > 1);
        snprintf(from, sizeof from, "%.*s", (int)strcspn(rest, "/"), rest);
    }
    n = 0;
    if (!reload(from[0] ? from : "")) return;
    if (!from[0] && n) select_only(0);
    if (remember && strcmp(old, cwd) && old[0]) {
        if (nback == HIST) { memmove(back, back + 1, sizeof back[0] * (HIST - 1)); nback--; }
        snprintf(back[nback++], FO_PATH_MAX, "%s", old);
        nfwd = 0;
    }
    message[0] = 0;
    char t[DW_TITLE_MAX];
    const char *b = strcmp(cwd, "/") ? strrchr(cwd, '/') + 1 : "/";
    snprintf(t, sizeof t, "%.70s — 파일", in_trash() ? "휴지통" : !strcmp(cwd, home) ? "홈" : b);
    dw_set_title(win, t);
}

static void go_back(void)
{
    if (!nback) return;
    if (nfwd < HIST) snprintf(fwd[nfwd++], FO_PATH_MAX, "%s", cwd);
    char p[FO_PATH_MAX];
    snprintf(p, sizeof p, "%s", back[--nback]);
    go(p, false);
}

static void go_forward(void)
{
    if (!nfwd) return;
    if (nback < HIST) snprintf(back[nback++], FO_PATH_MAX, "%s", cwd);
    char p[FO_PATH_MAX];
    snprintf(p, sizeof p, "%s", fwd[--nfwd]);
    go(p, false);
}

static void go_up(void)
{
    char p[FO_PATH_MAX];
    fo_parent(cwd, p, sizeof p);
    if (strcmp(p, cwd)) go(p, true);
}

/* ---- running things ---- */

static void open_place(int i)
{
    if (!strcmp(places[i].path, trash)) {          /* make it, the first time */
        char p[FO_PATH_MAX];
        snprintf(p, sizeof p, "%s", trash);
        for (char *q = p + 1; *q; q++)
            if (*q == '/') { *q = 0; mkdir(p, 0700); *q = '/'; }
        mkdir(p, 0700);
    }
    go(places[i].path, true);
    if (!strcmp(places[i].path, trash)) say(false, "지운 것을 되돌리려면 고르고 오른쪽 단추를 누르세요");
}

static void launch(const char *dir, const char *const argv[], const char *what)
{
    if (!ui_spawn(dir, argv)) say(true, "%s 열지 못했습니다 (%s)", what, strerror(errno));
}


/* Open path with the app Settings chose for its kind (~/.config/mimeapps.list),
 * or with the built-in one.  A field code (%f, %u...) takes the path; with
 * none, the path goes last.  false when no app was chosen. */
static bool open_with(const char *mime, const char *path, const char *what)
{
    char cmd[512];
    if (!st_default_app(mime, cmd, sizeof cmd)) return false;
    const char *argv[24];
    int n = 0;
    bool used = false;
    for (char *w = strtok(cmd, " "); w && n < 22; w = strtok(NULL, " ")) {
        if (w[0] == '%' && w[1] && !w[2]) {
            if (strchr("fFuU", w[1]) && path && !used) { argv[n++] = path; used = true; }
            continue;
        }
        argv[n++] = w;
    }
    if (!n) return false;
    if (path && !used) argv[n++] = path;
    argv[n] = NULL;
    launch(cwd, argv, what);
    return true;
}
/* Is this AppImage in the launcher already (appimage find)? */
static bool appimage_known(const char *path)
{
    pid_t c = fork();
    if (c < 0) return false;
    if (c == 0) {
        int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nul >= 0) { dup2(nul, 1); dup2(nul, 2); }
        execl(APPIMAGE_CMD, "appimage", "find", path, (char *)NULL);
        _exit(127);
    }
    int st;
    return waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static void open_entry(int i)
{
    if (i < 0 || i >= n) return;
    char p[FO_PATH_MAX];
    path_of(i, p, sizeof p);
    if (in_trash()) {
        say(false, "휴지통의 것은 되돌린 뒤에 열 수 있습니다");
        if (!ent[i].dir) return;
    }
    switch (fo_kind(p, &ent[i])) {
    case FK_DIR: go(p, true); return;
    case FK_TEXT: case FK_HAN: {
        const char *argv[] = { "dedit", p, NULL };
        if (!open_with("text/plain", p, "편집기를")) launch(cwd, argv, "편집기를");
        say(false, "텍스트 편집기에서 엽니다: %s", ent[i].name);
        return;
    }
    case FK_IMAGE: {
        const char *argv[] = { "dpaint", p, NULL };
        if (!open_with("image/x-portable-pixmap", p, "그림판을")) launch(cwd, argv, "그림판을");
        return;
    }
    case FK_EXEC: {
        const char *argv[] = { p, NULL };
        launch(cwd, argv, "프로그램을");
        say(false, "실행했습니다: %s", ent[i].name);
        return;
    }
    case FK_APPIMAGE:
        if (appimage_known(p)) {
            const char *argv[] = { APPIMAGE_CMD, "run", p, NULL };
            launch(cwd, argv, "AppImage를");
            say(false, "실행했습니다: %s", ent[i].name);
        } else {
            snprintf(ai_path, sizeof ai_path, "%s", p);
            snprintf(ai_name, sizeof ai_name, "%s", ent[i].name);
            ai_asking = true;
        }
        return;
    case FK_OTHER:
        say(true, "열 프로그램이 없습니다: %s (글자 파일이 아닙니다)", ent[i].name);
        return;
    }
}

/* The answer to the AppImage question: 1 put it in the launcher (and run
 * it), 2 run it this once, 0 neither. */
static void ai_answer(int how)
{
    ai_asking = false;
    if (how == 1) {
        const char *argv[] = { APPIMAGE_CMD, "integrate", "-y", "--run", ai_path, NULL };
        launch(cwd, argv, "AppImage를");
        say(false, "시작 메뉴에 넣고 실행합니다: %s (~/Applications에 복사)", ai_name);
    } else if (how == 2) {
        const char *argv[] = { APPIMAGE_CMD, "run", ai_path, NULL };
        launch(cwd, argv, "AppImage를");
        say(false, "실행했습니다: %s", ai_name);
    }
}

/* ---- changing files ---- */

static void clip_files(bool cut)
{
    size_t cap = 16, len = 0;
    char *buf = malloc(cap);
    int k = 0;
    if (!buf) return;
    len = (size_t)sprintf(buf, "%s\n", cut ? "cut" : "copy");
    for (int i = 0; i < n; i++) {
        if (!sel[i]) continue;
        char p[FO_PATH_MAX];
        path_of(i, p, sizeof p);
        size_t pl = strlen(p);
        if (len + pl + 2 > cap) {
            while (len + pl + 2 > cap) cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); return; }
            buf = nb;
        }
        memcpy(buf + len, p, pl);
        len += pl;
        buf[len++] = '\n';
        k++;
    }
    if (!k) { free(buf); say(false, "고른 것이 없습니다"); return; }
    if (ui_clip_set("files", buf, len)) say(false, "%d개를 %s했습니다. 넣을 폴더에서 Ctrl+V", k, cut ? "잘라" : "복사");
    else say(true, "클립보드에 넣지 못했습니다");
    free(buf);
}

static void paste(void)
{
    size_t len;
    char *b = ui_clip_get("files", &len);
    if (!b) { say(false, "붙여 넣을 파일이 없습니다"); return; }
    if (in_trash()) { free(b); say(true, "휴지통에는 붙여 넣을 수 없습니다"); return; }
    char *save = NULL, *line = strtok_r(b, "\n", &save);
    bool cut = line && !strcmp(line, "cut");
    int ok = 0, bad = 0, err = 0;
    char last[FO_PATH_MAX] = "";
    while ((line = strtok_r(NULL, "\n", &save))) {
        char made[FO_PATH_MAX];
        int e = cut ? fo_move(line, cwd, made, sizeof made) : fo_copy(line, cwd, made, sizeof made);
        if (e) { bad++; err = -e; }
        else {
            ok++;
            snprintf(last, sizeof last, "%s", strrchr(made, '/') + 1);
        }
    }
    free(b);
    if (cut && ok) ui_clip_set("none", "", 0);  /* moved: nothing left to paste */
    reload(last[0] ? last : NULL);
    if (bad) say(true, "%d개는 %s 못 했습니다: %s", bad, cut ? "옮기지" : "복사하지", strerror(err));
    else say(false, "%d개를 %s했습니다", ok, cut ? "옮겼" : "복사");
}

static void to_trash(void)
{
    if (in_trash()) { asking = true; return; }     /* already there: for good, after asking */
    int ok = 0, bad = 0, err = 0;
    int next = -1;
    for (int i = 0; i < n; i++) {
        if (!sel[i]) continue;
        char p[FO_PATH_MAX];
        path_of(i, p, sizeof p);
        int e = fo_trash(home, p);
        if (e) { bad++; err = -e; }
        else ok++;
        next = i;
    }
    if (!ok && !bad) { say(false, "고른 것이 없습니다"); return; }
    /* the focus goes to what is now in that place */
    char after[FO_NAME_MAX] = "";
    for (int i = next + 1; i < n; i++)
        if (!sel[i]) { snprintf(after, sizeof after, "%s", ent[i].name); break; }
    reload(after[0] ? after : NULL);
    if (!after[0] && n) select_only(n - 1);
    if (bad) say(true, "%d개는 휴지통에 넣지 못했습니다: %s", bad, strerror(err));
    else say(false, "%d개를 휴지통에 넣었습니다 (되돌리려면 휴지통에서)", ok);
}

static void delete_for_good(void)
{
    asking = false;
    int ok = 0, bad = 0, err = 0;
    for (int i = 0; i < n; i++) {
        if (!sel[i]) continue;
        char p[FO_PATH_MAX];
        path_of(i, p, sizeof p);
        int e = fo_remove_all(p);
        if (!e && in_trash()) {
            char info[FO_PATH_MAX * 2];
            snprintf(info, sizeof info, "%s/../info/%s.trashinfo", trash, ent[i].name);
            unlink(info);
        }
        if (e) { bad++; err = -e; }
        else ok++;
    }
    reload(NULL);
    if (bad) say(true, "%d개는 지우지 못했습니다: %s", bad, strerror(err));
    else say(false, "%d개를 영구히 지웠습니다", ok);
}

static void restore(void)
{
    int ok = 0, bad = 0, err = 0;
    char where[FO_PATH_MAX] = "";
    for (int i = 0; i < n; i++) {
        if (!sel[i]) continue;
        char made[FO_PATH_MAX];
        int e = fo_restore(home, ent[i].name, made, sizeof made);
        if (e) { bad++; err = -e; }
        else { ok++; snprintf(where, sizeof where, "%s", made); }
    }
    reload(NULL);
    if (bad) say(true, "%d개는 되돌리지 못했습니다: %s", bad, err == ENOENT ? "원래 위치를 모름" : strerror(err));
    else if (ok == 1) say(false, "되돌렸습니다: %s", where);
    else say(false, "%d개를 되돌렸습니다", ok);
}

static void empty_trash(void)
{
    int e = fo_empty_trash(home);
    if (in_trash()) reload(NULL);
    if (e) say(true, "휴지통을 다 비우지 못했습니다: %s", strerror(-e));
    else say(false, "휴지통을 비웠습니다");
}

static void start_rename(int i)
{
    if (i < 0 || i >= n || in_trash()) return;
    renaming = i;
    ui_field_set(&f_name, ent[i].name);
    /* the name without its extension is selected, as people expect */
    const char *dot = strrchr(ent[i].name, '.');
    if (!ent[i].dir && dot && dot != ent[i].name) {
        f_name.sel = 0;
        f_name.cur = (int)(dot - ent[i].name);
    }
    reveal(i);
}

static void finish_rename(void)
{
    int i = renaming;
    renaming = -1;
    if (i < 0 || i >= n) return;
    if (!strcmp(f_name.s, ent[i].name)) return;
    char p[FO_PATH_MAX], name[FO_NAME_MAX];
    path_of(i, p, sizeof p);
    if (snprintf(name, sizeof name, "%s", f_name.s) >= (int)sizeof name) {
        say(true, "이름이 너무 깁니다");
        return;
    }
    int e = fo_rename(p, name);
    if (e == -EEXIST) say(true, "같은 이름이 이미 있습니다: %s", name);
    else if (e == -EINVAL) say(true, "그 이름은 쓸 수 없습니다 (빈 이름이나 /는 안 됩니다)");
    else if (e) say(true, "이름을 바꾸지 못했습니다: %s", strerror(-e));
    else {
        reload(name);
        say(false, "이름을 바꿨습니다");
    }
}

static void new_folder(void)
{
    if (in_trash()) return;
    char made[FO_PATH_MAX];
    int e = fo_mkdir(cwd, "새 폴더", made, sizeof made);
    if (e) { say(true, "폴더를 만들지 못했습니다: %s", strerror(-e)); return; }
    reload(strrchr(made, '/') + 1);
    start_rename(curi);
    f_name.sel = 0;
    f_name.cur = f_name.len;
}

static void terminal_here(void)
{
    const char *argv[] = { "dterm", NULL };
    if (!open_with("x-scheme-handler/terminal", NULL, "터미널을")) launch(cwd, argv, "터미널을");
}

static void run_in_terminal(int i)
{
    char p[FO_PATH_MAX];
    path_of(i, p, sizeof p);
    if (fo_kind(p, &ent[i]) == FK_HAN) {
        const char *argv[] = { "dterm", "/bin/han", p, NULL };
        launch(cwd, argv, "터미널을");
    } else if (fo_kind(p, &ent[i]) == FK_APPIMAGE) {
        const char *argv[] = { "dterm", APPIMAGE_CMD, "run", p, NULL };
        launch(cwd, argv, "터미널을");
    } else {
        const char *argv[] = { "dterm", p, NULL };
        launch(cwd, argv, "터미널을");
    }
}

/* ---- the menu ---- */

enum { M_OPEN, M_RUN, M_CUT, M_COPY, M_PASTE, M_RENAME, M_TRASH, M_NEWDIR, M_TERM,
       M_RESTORE, M_DELETE, M_EMPTY, M_HIDDEN };
static const char *const menu_label[] = {
    "열기", "터미널에서 실행", "잘라내기", "복사", "붙여넣기", "이름 바꾸기", "휴지통에 버리기",
    "새 폴더", "여기서 터미널 열기", "되돌리기", "영구히 지우기", "휴지통 비우기", "숨긴 파일 보기",
};
static const char *const menu_key[] = {
    "Enter", "", "Ctrl+X", "Ctrl+C", "Ctrl+V", "F2", "Delete", "Ctrl+Shift+N", "", "", "Shift+Del", "", "Ctrl+H",
};

static void open_menu(int x, int y)
{
    menu_n = 0;
    int k = selected_count();
    if (in_trash()) {
        if (k) {
            menu_items[menu_n++] = M_RESTORE;
            menu_items[menu_n++] = M_DELETE;
        }
        menu_items[menu_n++] = M_EMPTY;
    } else {
        if (k == 1) {
            menu_items[menu_n++] = M_OPEN;
            char p[FO_PATH_MAX];
            path_of(curi >= 0 && sel[curi] ? curi : 0, p, sizeof p);
            for (int i = 0; i < n; i++)
                if (sel[i]) {
                    path_of(i, p, sizeof p);
                    enum fo_kind fk = fo_kind(p, &ent[i]);
                    if (fk == FK_EXEC || fk == FK_HAN || fk == FK_APPIMAGE) menu_items[menu_n++] = M_RUN;
                }
        }
        if (k) {
            menu_items[menu_n++] = M_CUT;
            menu_items[menu_n++] = M_COPY;
        }
        menu_items[menu_n++] = M_PASTE;
        if (k == 1) menu_items[menu_n++] = M_RENAME;
        if (k) menu_items[menu_n++] = M_TRASH;
        if (k) menu_items[menu_n++] = M_DELETE;
        menu_items[menu_n++] = M_NEWDIR;
        menu_items[menu_n++] = M_TERM;
        menu_items[menu_n++] = M_HIDDEN;
    }
    int h = menu_n * MENU_ROW + 8;
    menu_x = x + MENU_W > win->pic.w ? win->pic.w - MENU_W - 4 : x;
    menu_y = y + h > win->pic.h ? win->pic.h - h - 4 : y;
    if (menu_y < 0) menu_y = 0;
    menu_hover = -1;
    menu_open = true;
}

static void do_menu(int item)
{
    menu_open = false;
    int one = -1;
    for (int i = 0; i < n; i++)
        if (sel[i]) { one = i; break; }
    switch (item) {
    case M_OPEN: open_entry(one); break;
    case M_RUN: if (one >= 0) run_in_terminal(one); break;
    case M_CUT: clip_files(true); break;
    case M_COPY: clip_files(false); break;
    case M_PASTE: paste(); break;
    case M_RENAME: start_rename(one); break;
    case M_TRASH: to_trash(); break;
    case M_NEWDIR: new_folder(); break;
    case M_TERM: terminal_here(); break;
    case M_RESTORE: restore(); break;
    case M_DELETE: asking = true; break;
    case M_EMPTY: empty_trash(); break;
    case M_HIDDEN: hidden = !hidden; reload(NULL); break;
    }
}

/* ---- drawing ---- */

static rect tool_button(int i)
{
    static const int x[] = { 8, 44, 80 };
    return mkrect(x[i], 9, 32, 28);
}
static rect path_rect(void) { return mkrect(122, 9, win->pic.w - 122 - 120, 28); }
static rect action_button(void) { return mkrect(win->pic.w - 110, 9, 100, 28); }

static void draw_arrow(surface *s, rect r, int dir, uint32_t c)
{
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (dir == 0) { line(s, cx + 4, cy - 6, cx - 3, cy, c, 2); line(s, cx - 3, cy, cx + 4, cy + 6, c, 2); }
    if (dir == 1) { line(s, cx - 4, cy - 6, cx + 3, cy, c, 2); line(s, cx + 3, cy, cx - 4, cy + 6, c, 2); }
    if (dir == 2) { line(s, cx - 6, cy + 3, cx, cy - 4, c, 2); line(s, cx, cy - 4, cx + 6, cy + 3, c, 2); }
}

/* A small picture of what a thing is. */
static void draw_icon(surface *s, int x, int y, const struct fentry *e, enum fo_kind k, rect clip)
{
    if (e->dir) {
        fill_round(s, mkrect(x, y + 2, 9, 5), 2, 0xFFd97706, CORNERS_ALL);
        fill_round(s, mkrect(x, y + 4, 20, 14), 3, 0xFFf59e0b, CORNERS_ALL);
        return;
    }
    (void)clip;
    uint32_t band = k == FK_TEXT ? 0x64748b : k == FK_HAN ? 0x0d9488 : k == FK_IMAGE ? 0xdb2777
                  : k == FK_EXEC ? 0x16a34a : k == FK_APPIMAGE ? 0x7c3aed : 0x9ca3af;
    fill_round(s, mkrect(x + 2, y, 16, 20), 3, 0xFFffffff, CORNERS_ALL);
    frame_round(s, mkrect(x + 2, y, 16, 20), 3, 0xFF94a3b8, CORNERS_ALL);
    fill(s, mkrect(x + 3, y + 12, 14, 7), band);
    if (k == FK_TEXT || k == FK_HAN)
        for (int i = 0; i < 3; i++) hline(s, x + 5, y + 3 + i * 3, 10, 0xcbd5e1);
}

static void draw_toolbar(surface *s)
{
    fill(s, mkrect(0, 0, s->w, BAR), UI_PANEL);
    hline(s, 0, BAR - 1, s->w, UI_LINE);
    bool en[3] = { nback > 0, nfwd > 0, strcmp(cwd, "/") != 0 };
    for (int i = 0; i < 3; i++) {
        rect r = tool_button(i);
        fill_round(s, r, 6, 0xFF000000 | UI_BG, CORNERS_ALL);
        frame_round(s, r, 6, 0xFFd1d5db, CORNERS_ALL);
        draw_arrow(s, r, i, en[i] ? UI_TEXT : 0xc0c4cc);
    }
    rect pr = path_rect();
    if (editing_path) ui_field_draw(s, pr, &f_path, true);
    else {
        fill_round(s, pr, 6, 0xFF000000 | UI_BG, CORNERS_ALL);
        frame_round(s, pr, 6, 0xFFd1d5db, CORNERS_ALL);
        /* the path as folders with > between */
        char shown[FO_PATH_MAX * 2];
        if (in_trash()) snprintf(shown, sizeof shown, "휴지통");
        else if (!strncmp(cwd, home, strlen(home)) && strcmp(home, "/") &&
                 (cwd[strlen(home)] == '/' || !cwd[strlen(home)])) {
            snprintf(shown, sizeof shown, "홈%s", cwd + strlen(home));
        } else snprintf(shown, sizeof shown, "%s", cwd);
        char nice[FO_PATH_MAX * 3];
        size_t o = 0;
        for (const char *p = shown; *p && o + 8 < sizeof nice; p++) {
            if (*p == '/') {
                if (p == shown) { nice[o++] = '/'; if (p[1]) nice[o++] = ' '; continue; }
                memcpy(nice + o, " › ", 5);     /* U+203A in UTF-8 is 3 bytes */
                o += 5;
            } else nice[o++] = *p;
        }
        nice[o] = 0;
        char cut[FO_PATH_MAX * 3];
        text_fit(nice, pr.w - 16, cut, sizeof cut);
        draw_text(s, pr.x + 8, pr.y + 6, cut, UI_TEXT, pr);
    }
    ui_button(s, action_button(), in_trash() ? "휴지통 비우기" : "새 폴더", false, true);
}

static void draw_side(surface *s)
{
    rect r = mkrect(0, BAR, SIDE, s->h - BAR - STATUS);
    fill(s, r, UI_PANEL);
    vline(s, SIDE - 1, BAR, r.h, UI_LINE);
    draw_text(s, 14, BAR + 12, "위치", UI_MUTED, r);
    for (int i = 0; i < nplaces; i++) {
        rect row = mkrect(6, BAR + 36 + i * 34, SIDE - 12, 30);
        bool here = !strcmp(cwd, places[i].path) ||
                    (strcmp(places[i].path, "/") && places[i].path[0] && !strncmp(cwd, places[i].path, strlen(places[i].path)) &&
                     cwd[strlen(places[i].path)] == '/');
        if (here) fill_round(s, row, 6, 0xFF000000 | UI_SELECT, CORNERS_ALL);
        fill_round(s, mkrect(row.x + 8, row.y + 5, 20, 20), 5, 0xFF000000 | places[i].colour, CORNERS_ALL);
        int gw = text_width(places[i].glyph);
        draw_text(s, row.x + 18 - gw / 2, row.y + 7, places[i].glyph, 0xffffff, row);
        draw_text(s, row.x + 36, row.y + 7, places[i].name, here ? UI_ACCENT : UI_TEXT, row);
    }
}

static void draw_list(surface *s)
{
    rect area = mkrect(SIDE, BAR, s->w - SIDE, s->h - BAR - STATUS);
    fill(s, area, UI_BG);
    int w = area.w;
    int c_size = area.x + w - 300, c_date = area.x + w - 170;
    bool tr = in_trash();
    if (tr) c_size = area.x + w - 320, c_date = c_size;
    rect head = mkrect(area.x, area.y, w, HEAD);
    draw_text(s, area.x + 44, area.y + 6, "이름", UI_MUTED, head);
    if (tr) draw_text(s, c_size, area.y + 6, "원래 있던 곳", UI_MUTED, head);
    else {
        draw_text(s, c_size, area.y + 6, "크기", UI_MUTED, head);
        draw_text(s, c_date, area.y + 6, "바꾼 날짜", UI_MUTED, head);
    }
    hline(s, area.x, area.y + HEAD - 1, w, UI_LINE);
    rect body = mkrect(area.x, area.y + HEAD, w, area.h - HEAD);
    if (!n) {
        const char *e = tr ? "휴지통이 비었습니다" : "빈 폴더입니다";
        draw_text(s, body.x + (body.w - text_width(e)) / 2, body.y + 60, e, UI_MUTED, body);
    }
    int rows = list_rows() + 1;
    for (int k = 0; k < rows && top + k < n; k++) {
        int i = top + k;
        rect row = mkrect(body.x + 4, body.y + k * ROW, w - 16, ROW);
        if (sel[i]) fill_round(s, rect_and(row, body), 6, 0xFF000000 | UI_SELECT, CORNERS_ALL);
        else if (i == curi) frame_round(s, rect_and(row, body), 6, 0xFFbfdbfe, CORNERS_ALL);
        char p[FO_PATH_MAX];
        path_of(i, p, sizeof p);
        enum fo_kind kind = ent[i].dir ? FK_DIR : FK_OTHER;
        if (!ent[i].dir) {
            /* only the name decides here: reading every file is slow */
            const char *nm = ent[i].name;
            size_t l = strlen(nm);
            if (l > 4 && !strcasecmp(nm + l - 4, ".han")) kind = FK_HAN;
            else if (l > 4 && !strcasecmp(nm + l - 4, ".ppm")) kind = FK_IMAGE;
            else if (l > 9 && !strcasecmp(nm + l - 9, ".AppImage")) kind = FK_APPIMAGE;
            else if (ent[i].exec || (l > 4 && !strcasecmp(nm + l - 4, ".exe"))) kind = FK_EXEC;
            else kind = FK_TEXT;
        }
        draw_icon(s, row.x + 10, row.y + 4, &ent[i], kind, body);
        int ty = row.y + (ROW - FONT_H) / 2;
        int name_w = c_size - (row.x + 40) - 12;
        if (i == renaming) {
            ui_field_draw(s, mkrect(row.x + 36, row.y + 1, name_w + 8, ROW - 2), &f_name, true);
        } else {
            char cut[FO_NAME_MAX * 2];
            text_fit(ent[i].name, name_w, cut, sizeof cut);
            draw_text(s, row.x + 40, ty, cut, ent[i].link ? 0x1d4ed8 : UI_TEXT, body);
        }
        if (tr) {
            char o[FO_PATH_MAX], cut[FO_PATH_MAX];
            fo_trash_origin(home, ent[i].name, o, sizeof o);
            text_fit(o[0] ? o : "(모름)", area.x + w - c_size - 16, cut, sizeof cut);
            draw_text(s, c_size, ty, cut, UI_MUTED, body);
            continue;
        }
        char sz[32] = "—";
        if (!ent[i].dir) fo_size_text(ent[i].size, sz, sizeof sz);
        else {
            /* how many things a folder holds would mean reading it: skip */
            snprintf(sz, sizeof sz, "폴더");
        }
        draw_text(s, c_size, ty, sz, UI_MUTED, body);
        struct tm tm;
        localtime_r(&ent[i].mtime, &tm);
        char d[40];
        snprintf(d, sizeof d, "%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                 tm.tm_hour, tm.tm_min);
        draw_text(s, c_date, ty, d, UI_MUTED, body);
    }
    ui_scrollbar(s, body, n, list_rows(), top);
}

static void draw_status(surface *s)
{
    int y = s->h - STATUS;
    fill(s, mkrect(0, y, s->w, STATUS), UI_PANEL);
    hline(s, 0, y, s->w, UI_LINE);
    char right[128];
    int k = selected_count();
    off_t bytes = 0;
    bool files = false;
    for (int i = 0; i < n; i++)
        if (sel[i] && !ent[i].dir) { bytes += ent[i].size; files = true; }
    if (k && files) {
        char b[32];
        fo_size_text(bytes, b, sizeof b);
        snprintf(right, sizeof right, "%d개 중 %d개 고름 (%s)", n, k, b);
    } else if (k) snprintf(right, sizeof right, "%d개 중 %d개 고름", n, k);
    else snprintf(right, sizeof right, "%d개", n);
    rect all = surface_rect(s);
    int rw = text_width(right);
    draw_text(s, s->w - rw - 10, y + 5, right, UI_MUTED, all);
    char m[600];
    text_fit(message, s->w - rw - 30, m, sizeof m);
    draw_text(s, 10, y + 5, m, message_bad ? UI_DANGER : UI_TEXT, all);
}

static void draw_menu(surface *s)
{
    if (!menu_open) return;
    rect r = mkrect(menu_x, menu_y, MENU_W, menu_n * MENU_ROW + 8);
    shadow_round(s, r, 8, 10, 60);
    fill_round(s, r, 8, 0xFFffffff, CORNERS_ALL);
    frame_round(s, r, 8, 0xFFd1d5db, CORNERS_ALL);
    for (int i = 0; i < menu_n; i++) {
        rect row = mkrect(r.x + 4, r.y + 4 + i * MENU_ROW, r.w - 8, MENU_ROW);
        int it = menu_items[i];
        if (i == menu_hover) fill_round(s, row, 5, 0xFF000000 | UI_SELECT, CORNERS_ALL);
        bool danger = it == M_DELETE || it == M_EMPTY;
        const char *label = it == M_HIDDEN && hidden ? "숨긴 파일 감추기" : menu_label[it];
        draw_text(s, row.x + 10, row.y + 6, label, danger ? UI_DANGER : UI_TEXT, row);
        int kw = text_width(menu_key[it]);
        draw_text(s, row.x + row.w - kw - 10, row.y + 6, menu_key[it], UI_MUTED, row);
    }
}

static rect ask_rect(void) { return mkrect((win->pic.w - 380) / 2, (win->pic.h - 140) / 2, 380, 140); }
static rect ask_yes(void) { rect r = ask_rect(); return mkrect(r.x + r.w - 196, r.y + r.h - 44, 100, 30); }
static rect ask_no(void) { rect r = ask_rect(); return mkrect(r.x + r.w - 88, r.y + r.h - 44, 76, 30); }

static void draw_ask(surface *s)
{
    if (!asking) return;
    fill_blend(s, surface_rect(s), 0x50000000);
    rect r = ask_rect();
    shadow_round(s, r, 12, 16, 80);
    fill_round(s, r, 12, 0xFFffffff, CORNERS_ALL);
    char t[200];
    snprintf(t, sizeof t, "%d개를 영구히 지울까요?", selected_count());
    draw_text(s, r.x + 20, r.y + 22, t, UI_TEXT, r);
    draw_text(s, r.x + 20, r.y + 48, "휴지통을 거치지 않아 되돌릴 수 없습니다.", UI_MUTED, r);
    rect y = ask_yes();
    fill_round(s, y, 6, 0xFF000000 | UI_DANGER, CORNERS_ALL);
    draw_text(s, y.x + (y.w - text_width("지우기")) / 2, y.y + 7, "지우기", 0xffffff, y);
    ui_button(s, ask_no(), "취소", false, true);
}

static rect ai_rect(void) { return mkrect((win->pic.w - 460) / 2, (win->pic.h - 160) / 2, 460, 160); }
static rect ai_button(int i)    /* 0 넣고 실행, 1 한 번만 실행, 2 취소 */
{
    rect r = ai_rect();
    static const int x[] = { 404, 280, 84 }, w[] = { 120, 116, 76 };
    return mkrect(r.x + r.w - x[i], r.y + r.h - 44, w[i], 30);
}

static void draw_ai_ask(surface *s)
{
    if (!ai_asking) return;
    fill_blend(s, surface_rect(s), 0x50000000);
    rect r = ai_rect();
    shadow_round(s, r, 12, 16, 80);
    fill_round(s, r, 12, 0xFFffffff, CORNERS_ALL);
    char cut[FO_NAME_MAX * 2], t[FO_NAME_MAX * 2 + 64];
    text_fit(ai_name, r.w - 40 - text_width("을(를) 시작 메뉴에 넣을까요?"), cut, sizeof cut);
    snprintf(t, sizeof t, "%s을(를) 시작 메뉴에 넣을까요?", cut);
    draw_text(s, r.x + 20, r.y + 22, t, UI_TEXT, r);
    draw_text(s, r.x + 20, r.y + 48, "AppImage 앱입니다. 넣으면 ~/Applications에 복사되고", UI_MUTED, r);
    draw_text(s, r.x + 20, r.y + 68, "시작 메뉴에 타일이 생깁니다 (pkg remove로 뺍니다).", UI_MUTED, r);
    rect y = ai_button(0);
    fill_round(s, y, 6, 0xFF000000 | UI_ACCENT, CORNERS_ALL);
    draw_text(s, y.x + (y.w - text_width("넣고 실행")) / 2, y.y + 7, "넣고 실행", 0xffffff, y);
    ui_button(s, ai_button(1), "한 번만 실행", false, true);
    ui_button(s, ai_button(2), "취소", false, true);
}

static void redraw(void)
{
    surface *s = &win->pic;
    draw_toolbar(s);
    draw_side(s);
    draw_list(s);
    draw_status(s);
    draw_menu(s);
    draw_ask(s);
    draw_ai_ask(s);
    dw_damage(win, surface_rect(s));
}

/* ---- keys ---- */

static void move_focus(int to, bool shift, bool ctrl)
{
    if (!n) return;
    if (to < 0) to = 0;
    if (to >= n) to = n - 1;
    if (shift) {
        if (anchori < 0) anchori = curi >= 0 ? curi : to;
        for (int k = 0; k < n; k++) sel[k] = (k >= anchori && k <= to) || (k <= anchori && k >= to);
        curi = to;
        reveal(to);
    } else if (ctrl) {
        curi = to;
        reveal(to);
    } else select_only(to);
}

static void type_ahead(const char *text)
{
    long long t = now_ms();
    if (t - ahead_ms > 1000) ahead[0] = 0;
    ahead_ms = t;
    if (strlen(ahead) + strlen(text) < sizeof ahead) strcat(ahead, text);
    size_t l = strlen(ahead);
    for (int k = 0; k < n; k++) {
        int i = (curi + (l == strlen(text) ? 1 : 0) + k) % n;
        if (i < 0) i = 0;
        if (!strncasecmp(ent[i].name, ahead, l)) { select_only(i); return; }
    }
}

static void key(const struct dw_ev_key *k)
{
    bool ctrl = k->mods & DW_MOD_CTRL, shift = k->mods & DW_MOD_SHIFT, alt = k->mods & DW_MOD_ALT;
    char c = (char)(k->text[0] | 0x20);
    if (asking) {
        if (k->code == KEY_ENTER || k->code == KEY_KPENTER) delete_for_good();
        else if (k->code == KEY_ESC) asking = false;
        return;
    }
    if (ai_asking) {
        if (k->code == KEY_ENTER || k->code == KEY_KPENTER) ai_answer(1);
        else if (k->code == KEY_ESC) ai_answer(0);
        else if (c == 'o' || c == 'r') ai_answer(2);      /* 한 번만: Once, Run */
        return;
    }
    if (menu_open) {
        if (k->code == KEY_ESC) menu_open = false;
        else if (k->code == KEY_DOWN) menu_hover = (menu_hover + 1) % menu_n;
        else if (k->code == KEY_UP) menu_hover = menu_hover <= 0 ? menu_n - 1 : menu_hover - 1;
        else if ((k->code == KEY_ENTER || k->code == KEY_KPENTER) && menu_hover >= 0) do_menu(menu_items[menu_hover]);
        return;
    }
    if (renaming >= 0) {
        if (k->code == KEY_ENTER || k->code == KEY_KPENTER) finish_rename();
        else if (k->code == KEY_ESC) renaming = -1;
        else ui_field_key(&f_name, k);
        return;
    }
    if (editing_path) {
        if (k->code == KEY_ENTER || k->code == KEY_KPENTER) {
            editing_path = false;
            char p[FO_PATH_MAX];
            int l = f_path.s[0] == '~' ? snprintf(p, sizeof p, "%s%s", home, f_path.s + 1)
                                       : snprintf(p, sizeof p, "%s", f_path.s);
            if (l >= (int)sizeof p) say(true, "경로가 너무 깁니다");
            else go(p, true);
        } else if (k->code == KEY_ESC) editing_path = false;
        else ui_field_key(&f_path, k);
        return;
    }
    message[0] = 0;
    int rows = list_rows();
    switch (k->code) {
    case KEY_UP:
        if (alt) { go_up(); return; }
        move_focus(curi < 0 ? 0 : curi - 1, shift, ctrl);
        return;
    case KEY_DOWN: move_focus(curi < 0 ? 0 : curi + 1, shift, ctrl); return;
    case KEY_PAGEUP: move_focus(curi - rows + 1, shift, ctrl); return;
    case KEY_PAGEDOWN: move_focus(curi + rows - 1, shift, ctrl); return;
    case KEY_HOME: move_focus(0, shift, ctrl); return;
    case KEY_END: move_focus(n - 1, shift, ctrl); return;
    case KEY_LEFT: if (alt) go_back(); return;
    case KEY_RIGHT: if (alt) go_forward(); return;
    case KEY_ENTER: case KEY_KPENTER:
        if (selected_count() == 1) {
            for (int i = 0; i < n; i++)
                if (sel[i]) { open_entry(i); break; }
        } else if (curi >= 0) open_entry(curi);
        return;
    case KEY_BACKSPACE: go_up(); return;
    case KEY_DELETE:
        if (!selected_count()) return;
        if (shift) asking = true;
        else to_trash();
        return;
    case KEY_F2: start_rename(curi >= 0 && sel[curi] ? curi : -1); return;
    case KEY_F5: reload(NULL); say(false, "다시 읽었습니다"); return;
    case KEY_ESC: select_only(-1); curi = -1; return;
    case KEY_SPACE:
        if (ctrl && curi >= 0) { sel[curi] = !sel[curi]; return; }
        break;
    }
    if (ctrl && !alt) {
        if (c == 'a') { for (int i = 0; i < n; i++) sel[i] = true; return; }
        if (c == 'c') { clip_files(false); return; }
        if (c == 'x') { clip_files(true); return; }
        if (c == 'v') { paste(); return; }
        if (c == 'n' && shift) { new_folder(); return; }
        if (c == 'n') {
            const char *argv[] = { "dfiles", cwd, NULL };
            launch(NULL, argv, "새 창을");
            return;
        }
        if (c == 'h') { hidden = !hidden; reload(NULL); say(false, hidden ? "숨긴 파일도 보입니다" : "숨긴 파일을 감췄습니다"); return; }
        if (c == 'l') { editing_path = true; ui_field_set(&f_path, cwd); return; }
        return;
    }
    if (alt) return;
    unsigned char c0 = (unsigned char)k->text[0];
    if (c0 > 0x20 && c0 != 0x7f) type_ahead(k->text);
}

/* ---- the mouse ---- */

static int row_at(int y)
{
    int body = BAR + HEAD;
    if (y < body || y >= win->pic.h - STATUS) return -2;
    int i = top + (y - body) / ROW;
    return i < n ? i : -1;
}

static void mouse(const struct dw_ev_mouse *m)
{
    if (m->kind == DW_MOUSE_WHEEL) {
        if (menu_open || asking || ai_asking) return;
        top -= m->wheel * 3;
        if (top > n - list_rows()) top = n - list_rows();
        if (top < 0) top = 0;
        return;
    }
    if (asking) {
        if (m->kind != DW_MOUSE_DOWN) return;
        if (rect_has(ask_yes(), m->x, m->y)) delete_for_good();
        else if (rect_has(ask_no(), m->x, m->y)) asking = false;
        return;
    }
    if (ai_asking) {
        if (m->kind != DW_MOUSE_DOWN) return;
        for (int b = 0; b < 3; b++)
            if (rect_has(ai_button(b), m->x, m->y)) ai_answer(b == 0 ? 1 : b == 1 ? 2 : 0);
        return;
    }
    if (menu_open) {
        rect r = mkrect(menu_x, menu_y, MENU_W, menu_n * MENU_ROW + 8);
        int h = rect_has(r, m->x, m->y) ? (m->y - menu_y - 4) / MENU_ROW : -1;
        if (h >= menu_n) h = -1;
        if (m->kind == DW_MOUSE_MOVE) { menu_hover = h; return; }
        if (m->kind == DW_MOUSE_DOWN) {
            if (h >= 0) do_menu(menu_items[h]);
            else menu_open = false;
        }
        return;
    }
    if (m->kind != DW_MOUSE_DOWN) return;
    if (renaming >= 0) finish_rename();
    if (editing_path && !rect_has(path_rect(), m->x, m->y)) editing_path = false;
    message[0] = 0;
    if (m->y < BAR) {
        for (int i = 0; i < 3; i++)
            if (rect_has(tool_button(i), m->x, m->y)) {
                if (i == 0) go_back();
                else if (i == 1) go_forward();
                else go_up();
            }
        if (rect_has(path_rect(), m->x, m->y)) {
            if (!editing_path) { editing_path = true; ui_field_set(&f_path, cwd); }
            else ui_field_click(&f_path, path_rect(), m->x);
        }
        if (rect_has(action_button(), m->x, m->y)) {
            if (in_trash()) empty_trash();
            else new_folder();
        }
        return;
    }
    if (m->x < SIDE) {
        for (int i = 0; i < nplaces; i++)
            if (rect_has(mkrect(6, BAR + 36 + i * 34, SIDE - 12, 30), m->x, m->y)) open_place(i);
        return;
    }
    int i = row_at(m->y);
    if (i == -2) return;
    if (m->button == DW_BUTTON_RIGHT) {
        if (i >= 0 && !sel[i]) select_only(i);
        if (i < 0) select_only(-1);
        open_menu(m->x, m->y);
        return;
    }
    if (m->button != DW_BUTTON_LEFT) return;
    if (i < 0) { select_only(-1); curi = -1; return; }
    long long t = now_ms();
    if (t - last_click_ms < 400 && last_click_row == i && !ctrl_held && !shift_held) {
        last_click_ms = 0;
        open_entry(i);
        return;
    }
    last_click_ms = t;
    last_click_row = i;
    if (shift_held) move_focus(i, true, false);
    else if (ctrl_held) { sel[i] = !sel[i]; curi = anchori = i; }
    else select_only(i);
}

/* ---- main ---- */

static void check_changes(void)
{
    struct stat st;
    if (stat(cwd, &st) < 0) {
        /* the folder went away: go to the nearest one still there */
        char p[FO_PATH_MAX];
        snprintf(p, sizeof p, "%s", cwd);
        while (strcmp(p, "/") && stat(p, &st) < 0) {
            char q[FO_PATH_MAX];
            fo_parent(p, q, sizeof q);
            snprintf(p, sizeof p, "%s", q);
        }
        go(p, false);
        return;
    }
    if (st.st_mtime != dir_mtime && renaming < 0) reload(NULL);
}

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")))) {
        printf("사용법: dfiles [폴더]\n파일을 보고 열고, 복사·이동·이름 바꾸기·휴지통에 버리기를 합니다.\n");
        return argc > 2 ? 2 : 0;
    }
    if (!font_load(FONT_PATH)) {
        fprintf(stderr, "dfiles: 글꼴을 읽을 수 없습니다: %s\n", FONT_PATH);
        return 1;
    }
    const char *h = getenv("HOME");
    snprintf(home, sizeof home, "%s", h && h[0] ? h : "/root");
    struct stat st;
    if (stat(home, &st) < 0) mkdir(home, 0700);
    fo_trash_dir(home, trash, sizeof trash);
    set_places();
    if (dw_connect() < 0) {
        fprintf(stderr, "dfiles: 창 시스템이 없습니다 (dwin을 먼저 켜세요)\n");
        return 1;
    }
    win = dw_create(860, 540, "파일", 0);
    if (!win) { perror("dfiles"); return 1; }
    char start[FO_PATH_MAX];
    if (argc == 2) {
        if (argv[1][0] == '/') snprintf(start, sizeof start, "%s", argv[1]);
        else {
            char here[FO_PATH_MAX];
            if (!getcwd(here, sizeof here)) snprintf(here, sizeof here, "/");
            fo_join(here, argv[1], start, sizeof start);
        }
    } else snprintf(start, sizeof start, "%s", home);
    go(start, false);
    if (!cwd[0]) go("/", false);
    redraw();

    dw_event ev;
    int r;
    while ((r = dw_next(&ev, 2000)) >= 0) {
        if (r == 0) {                           /* nothing for a while: look at the folder */
            time_t before = dir_mtime;
            check_changes();
            set_places();
            if (dir_mtime != before) redraw();
            continue;
        }
        bool draw = true;
        switch (ev.type) {
        case DW_EV_KEY:
            if (ev.u.key.code == KEY_LEFTSHIFT || ev.u.key.code == KEY_RIGHTSHIFT) {
                shift_held = ev.u.key.down;
                draw = false;
            } else if (ev.u.key.code == KEY_LEFTCTRL || ev.u.key.code == KEY_RIGHTCTRL) {
                ctrl_held = ev.u.key.down;
                draw = false;
            } else if (ev.u.key.down) key(&ev.u.key);
            else draw = false;
            break;
        case DW_EV_PREEDIT:
            if (renaming >= 0) ui_field_preedit(&f_name, ev.u.preedit.cp);
            else if (editing_path) ui_field_preedit(&f_path, ev.u.preedit.cp);
            break;
        case DW_EV_MOUSE:
            if (ev.u.mouse.kind == DW_MOUSE_MOVE && !menu_open) draw = false;
            mouse(&ev.u.mouse);
            break;
        case DW_EV_FOCUS:
            if (!ev.u.focus.focused) ctrl_held = shift_held = false;
            break;
        case DW_EV_RESIZE:
            reveal(curi);
            break;
        case DW_EV_CLOSE:
            dw_destroy(win);
            return 0;
        default:
            draw = false;
        }
        if (draw) redraw();
    }
    return 0;
}

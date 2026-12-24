/*
 * users.c: accounts (users.h).
 *
 * SPDX-License-Identifier: MIT
 */
#include "users.h"
#include "conf.h"
#include "settings.h"

#include <dirent.h>
#include <limits.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PASSWD "/etc/passwd"
#define SHADOW "/etc/shadow"
#define GROUP  "/etc/group"
#define SHELLS "/etc/shells"

/* ---- the files, as lines of fields ---- */

#define MAX_LINES 256
#define MAX_FIELDS 10

struct table {
    int n;
    char *line[MAX_LINES];      /* each malloc'd, without the newline */
};

static void table_load(struct table *t, const char *file)
{
    char p[512];
    memset(t, 0, sizeof *t);
    char *text = file_get(st_path(file, p, sizeof p), NULL);
    if (!text) return;
    for (char *s = text; *s && t->n < MAX_LINES;) {
        char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n) {
            t->line[t->n] = malloc(n + 1);
            memcpy(t->line[t->n], s, n);
            t->line[t->n][n] = 0;
            t->n++;
        }
        s += n + (e ? 1 : 0);
    }
    free(text);
}

static void table_free(struct table *t)
{
    for (int i = 0; i < t->n; i++) free(t->line[i]);
    t->n = 0;
}

static bool table_save(const struct table *t, const char *file, int mode)
{
    size_t len = 1;
    for (int i = 0; i < t->n; i++) len += strlen(t->line[i]) + 1;
    char *out = malloc(len), *o = out;
    if (!out) return false;
    for (int i = 0; i < t->n; i++) o += sprintf(o, "%s\n", t->line[i]);
    *o = 0;
    char p[512];
    st_path(file, p, sizeof p);
    bool existed = access(p, F_OK) == 0;
    bool ok = file_put(p, out, mode);
    if (ok && !existed) {
        /* a new /etc/shadow as Linux keeps it: root:shadow 0640, so that
           pam_unix's set-group-id unix_chkpwd can read it */
        struct group *sg = strcmp(file, SHADOW) == 0 ? getgrnam("shadow") : NULL;
        if (sg && chown(p, 0, sg->gr_gid) == 0) mode = 0640;
        chmod(p, (mode_t)mode);
    }
    free(out);
    return ok;
}

/* Split a copy of line at ':' into f (at most MAX_FIELDS); how many. */
static int split(const char *line, char *buf, size_t len, char *f[MAX_FIELDS])
{
    st_copy(buf, len, line);
    int n = 0;
    char *s = buf;
    f[n++] = s;
    while ((s = strchr(s, ':')) && n < MAX_FIELDS) {
        *s++ = 0;
        f[n++] = s;
    }
    return n;
}

static int find(const struct table *t, const char *name)
{
    size_t l = strlen(name);
    for (int i = 0; i < t->n; i++)
        if (!strncmp(t->line[i], name, l) && t->line[i][l] == ':') return i;
    return -1;
}

static void table_set(struct table *t, int i, const char *text)
{
    char *d = strdup(text);
    if (!d) abort();
    if (i < 0) {
        if (t->n == MAX_LINES) { free(d); return; }
        t->line[t->n++] = d;
        return;
    }
    free(t->line[i]);
    t->line[i] = d;
}

static void table_del(struct table *t, int i)
{
    free(t->line[i]);
    memmove(t->line + i, t->line + i + 1, (size_t)(t->n - i - 1) * sizeof t->line[0]);
    t->n--;
}

static void fail(char *err, size_t len, const char *fmt, const char *arg)
{
    if (err) snprintf(err, len, fmt, arg ? arg : "");
}

/* ---- reading ---- */

static bool parse_account(const char *line, struct account *a)
{
    char buf[1024], *f[MAX_FIELDS];
    if (split(line, buf, sizeof buf, f) < 7) return false;
    memset(a, 0, sizeof *a);
    st_copy(a->name, sizeof a->name, f[0]);
    a->uid = atoi(f[2]);
    a->gid = atoi(f[3]);
    st_copy(a->full, sizeof a->full, f[4]);
    char *comma = strchr(a->full, ',');
    if (comma) *comma = 0;
    st_copy(a->home, sizeof a->home, f[5]);
    st_copy(a->shell, sizeof a->shell, f[6]);
    a->locked = false;
    a->has_password = !strcmp(f[1], "x") ? false : f[1][0] && f[1][0] != '!' && f[1][0] != '*';
    if (f[1][0] == '!' || f[1][0] == '*') a->locked = true;
    return true;
}

static void add_shadow(struct account *a, const struct table *sh)
{
    int i = find(sh, a->name);
    if (i < 0) return;
    char buf[1024], *f[MAX_FIELDS];
    if (split(sh->line[i], buf, sizeof buf, f) < 2) return;
    a->has_password = f[1][0] && f[1][0] != '!' && f[1][0] != '*';
    a->locked = f[1][0] == '!' || f[1][0] == '*';
}

bool users_get(const char *name, struct account *out)
{
    struct table pw, sh;
    table_load(&pw, PASSWD);
    int i = find(&pw, name);
    bool ok = i >= 0 && parse_account(pw.line[i], out);
    if (ok) {
        table_load(&sh, SHADOW);
        add_shadow(out, &sh);
        table_free(&sh);
    }
    table_free(&pw);
    return ok;
}

int users_list(struct account *out, int max)
{
    struct table pw, sh;
    table_load(&pw, PASSWD);
    table_load(&sh, SHADOW);
    int n = 0;
    for (int i = 0; i < pw.n && n < max; i++) {
        struct account a;
        if (!parse_account(pw.line[i], &a)) continue;
        if (a.uid != 0 && (a.uid < 1000 || a.uid >= 60000)) continue;
        add_shadow(&a, &sh);
        int k = n++;
        while (k > 0 && out[k - 1].uid > a.uid) { out[k] = out[k - 1]; k--; }
        out[k] = a;
    }
    table_free(&pw);
    table_free(&sh);
    return n;
}

bool users_valid_name(const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n > 32) return false;
    if (!(name[0] >= 'a' && name[0] <= 'z') && name[0] != '_') return false;
    for (size_t i = 0; i < n; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return true;
}

static bool clean_field(const char *s)
{
    return !strchr(s, ':') && !strchr(s, '\n') && !strchr(s, ',');
}

/* ---- groups ---- */

/* Take name out of every member list, or rename it there. */
static void groups_rename_member(struct table *g, const char *old, const char *name)
{
    for (int i = 0; i < g->n; i++) {
        char buf[1024], *f[MAX_FIELDS];
        if (split(g->line[i], buf, sizeof buf, f) < 4) continue;
        char members[768] = "";
        bool changed = false;
        char *save = NULL;
        for (char *m = strtok_r(f[3], ",", &save); m; m = strtok_r(NULL, ",", &save)) {
            const char *keep = m;
            if (!strcmp(m, old)) {
                changed = true;
                if (!name) continue;
                keep = name;
            }
            if (members[0]) strncat(members, ",", sizeof members - strlen(members) - 1);
            strncat(members, keep, sizeof members - strlen(members) - 1);
        }
        if (!changed) continue;
        char line[1100];
        snprintf(line, sizeof line, "%s:%s:%s:%s", f[0], f[1], f[2], members);
        table_set(g, i, line);
    }
}

static void groups_add_member(struct table *g, const char *group, const char *name)
{
    int i = find(g, group);
    if (i < 0) return;
    char line[1100];
    const char *l = g->line[i];
    size_t len = strlen(l);
    snprintf(line, sizeof line, "%s%s%s", l, l[len - 1] == ':' ? "" : ",", name);
    table_set(g, i, line);
}

/* ---- changing ---- */

static long days_now(void) { return (long)(time(NULL) / 86400); }

bool users_add(const char *name, const char *full, const char *shell, char *err, size_t errlen)
{
    if (!users_valid_name(name)) {
        fail(err, errlen, "이름은 영어 소문자로 시작하고 소문자, 숫자, _, -만 쓸 수 있습니다 (32자까지)", NULL);
        return false;
    }
    if (full && !clean_field(full)) {
        fail(err, errlen, "이름(표시)에는 : , 를 쓸 수 없습니다", NULL);
        return false;
    }
    struct table pw, sh, g;
    table_load(&pw, PASSWD);
    if (find(&pw, name) >= 0) {
        table_free(&pw);
        fail(err, errlen, "%s: 이미 있는 사용자입니다", name);
        return false;
    }
    table_load(&sh, SHADOW);
    table_load(&g, GROUP);
    int uid = 1000;
    for (int i = 0; i < pw.n; i++) {
        struct account a;
        if (parse_account(pw.line[i], &a) && a.uid >= uid && a.uid < 60000) uid = a.uid + 1;
    }
    int gid = uid;
    for (bool clash = true; clash;) {               /* a group id nobody has */
        clash = false;
        for (int i = 0; i < g.n; i++) {
            char buf[1024], *f[MAX_FIELDS];
            if (split(g.line[i], buf, sizeof buf, f) >= 3 && atoi(f[2]) == gid) { clash = true; gid++; }
        }
    }
    char home[300], line[700];
    snprintf(home, sizeof home, "/home/%s", name);
    /* fish when it is there: what a new user is meant to get */
    char fish[300];
    if (!shell || !*shell) shell = access(st_path("/usr/bin/fish", fish, sizeof fish), X_OK) == 0 ? "/usr/bin/fish" : "/bin/sh";
    snprintf(line, sizeof line, "%s:x:%d:%d:%s:%s:%s", name, uid, gid, full ? full : "", home, shell);
    table_set(&pw, -1, line);
    snprintf(line, sizeof line, "%s:!:%ld:0:99999:7:::", name, days_now());
    table_set(&sh, find(&sh, name), line);
    if (find(&g, name) < 0) {
        snprintf(line, sizeof line, "%s:x:%d:", name, gid);
        table_set(&g, -1, line);
    }
    static const char *const extra[] = { "audio", "video", "input", "render" };
    for (size_t i = 0; i < sizeof extra / sizeof *extra; i++) groups_add_member(&g, extra[i], name);
    bool ok = table_save(&g, GROUP, 0644) && table_save(&sh, SHADOW, 0600) && table_save(&pw, PASSWD, 0644);
    table_free(&pw);
    table_free(&sh);
    table_free(&g);
    if (!ok) {
        fail(err, errlen, "계정 파일을 쓰지 못했습니다: %s", strerror(errno));
        return false;
    }
    char hp[512];
    st_path(home, hp, sizeof hp);
    make_parent(hp);
    if (mkdir(hp, 0700) == 0 || errno == EEXIST) {
        if (chown(hp, (uid_t)uid, (gid_t)gid) < 0) { }
    }
    return true;
}

static bool rm_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0) return errno == ENOENT;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) return false;
        struct dirent *e;
        bool ok = true;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char sub[1024];
            snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
            ok &= rm_tree(sub);
        }
        closedir(d);
        return ok && rmdir(path) == 0;
    }
    return unlink(path) == 0;
}

bool users_delete(const char *name, bool remove_home, char *err, size_t errlen)
{
    struct account a;
    if (!users_get(name, &a)) {
        fail(err, errlen, "%s: 그런 사용자가 없습니다", name);
        return false;
    }
    if (a.uid == 0) {
        fail(err, errlen, "root는 지울 수 없습니다", NULL);
        return false;
    }
    if ((uid_t)a.uid == getuid()) {
        fail(err, errlen, "지금 쓰고 있는 계정은 지울 수 없습니다", NULL);
        return false;
    }
    struct table pw, sh, g;
    table_load(&pw, PASSWD);
    table_load(&sh, SHADOW);
    table_load(&g, GROUP);
    int i = find(&pw, name);
    if (i >= 0) table_del(&pw, i);
    if ((i = find(&sh, name)) >= 0) table_del(&sh, i);
    groups_rename_member(&g, name, NULL);
    if ((i = find(&g, name)) >= 0) {
        char buf[1024], *f[MAX_FIELDS];
        if (split(g.line[i], buf, sizeof buf, f) >= 4 && atoi(f[2]) == a.gid && !f[3][0]) table_del(&g, i);
    }
    bool ok = table_save(&g, GROUP, 0644) && table_save(&sh, SHADOW, 0600) && table_save(&pw, PASSWD, 0644);
    table_free(&pw);
    table_free(&sh);
    table_free(&g);
    if (!ok) {
        fail(err, errlen, "계정 파일을 쓰지 못했습니다: %s", strerror(errno));
        return false;
    }
    if (remove_home && a.home[0] == '/' && strcmp(a.home, "/") && strncmp(a.home, "/home/", 6) == 0) {
        char hp[512];
        rm_tree(st_path(a.home, hp, sizeof hp));
    }
    return true;
}

bool users_rename(const char *old, const char *name, char *err, size_t errlen)
{
    struct account a;
    if (!users_get(old, &a)) {
        fail(err, errlen, "%s: 그런 사용자가 없습니다", old);
        return false;
    }
    if (a.uid == 0) {
        fail(err, errlen, "root의 이름은 바꿀 수 없습니다", NULL);
        return false;
    }
    if (!users_valid_name(name)) {
        fail(err, errlen, "이름은 영어 소문자로 시작하고 소문자, 숫자, _, -만 쓸 수 있습니다 (32자까지)", NULL);
        return false;
    }
    if (!strcmp(old, name)) return true;
    struct account other;
    if (users_get(name, &other)) {
        fail(err, errlen, "%s: 이미 있는 사용자입니다", name);
        return false;
    }
    /* The home moves along when it is /home/<old>. */
    char home[300];
    st_copy(home, sizeof home, a.home);
    char want[300];
    snprintf(want, sizeof want, "/home/%s", old);
    bool move_home = !strcmp(a.home, want);
    if (move_home) snprintf(home, sizeof home, "/home/%s", name);

    struct table pw, sh, g;
    table_load(&pw, PASSWD);
    table_load(&sh, SHADOW);
    table_load(&g, GROUP);
    char buf[1024], *f[MAX_FIELDS], line[1100];
    int i = find(&pw, old);
    if (i >= 0 && split(pw.line[i], buf, sizeof buf, f) >= 7) {
        snprintf(line, sizeof line, "%s:%s:%s:%s:%s:%s:%s", name, f[1], f[2], f[3], f[4], home, f[6]);
        table_set(&pw, i, line);
    }
    if ((i = find(&sh, old)) >= 0) {
        snprintf(line, sizeof line, "%s%s", name, sh.line[i] + strlen(old));
        table_set(&sh, i, line);
    }
    if ((i = find(&g, old)) >= 0) {
        snprintf(line, sizeof line, "%s%s", name, g.line[i] + strlen(old));
        table_set(&g, i, line);
    }
    groups_rename_member(&g, old, name);
    bool ok = table_save(&g, GROUP, 0644) && table_save(&sh, SHADOW, 0600) && table_save(&pw, PASSWD, 0644);
    table_free(&pw);
    table_free(&sh);
    table_free(&g);
    if (!ok) {
        fail(err, errlen, "계정 파일을 쓰지 못했습니다: %s", strerror(errno));
        return false;
    }
    if (move_home) {
        char from[512], to[512];
        st_path(a.home, from, sizeof from);
        st_path(home, to, sizeof to);
        if (access(from, F_OK) == 0 && rename(from, to) < 0) {
            fail(err, errlen, "이름은 바꿨지만 홈 폴더를 옮기지 못했습니다: %s", strerror(errno));
            return false;
        }
    }
    return true;
}

/* 16 characters of salt from the kernel's random numbers. */
static bool salt(char out[17])
{
    static const char set[] = "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    unsigned char r[16];
    if (getrandom(r, sizeof r, 0) != (ssize_t)sizeof r) {
        int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd < 0 || read(fd, r, sizeof r) != (ssize_t)sizeof r) {
            if (fd >= 0) close(fd);
            return false;
        }
        close(fd);
    }
    for (int i = 0; i < 16; i++) out[i] = set[r[i] % 64];
    out[16] = 0;
    return true;
}

static void set_hash(struct table *sh, const char *name, const char *hash)
{
    char line[600];
    int i = find(sh, name);
    if (i >= 0) {
        char buf[1024], *f[MAX_FIELDS];
        int n = split(sh->line[i], buf, sizeof buf, f);
        int o = snprintf(line, sizeof line, "%s:%s:%ld", name, hash, days_now());
        for (int k = 3; k < n && o < (int)sizeof line; k++) o += snprintf(line + o, sizeof line - (size_t)o, ":%s", f[k]);
        if (n < 9) st_copy(line + o, sizeof line - (size_t)o, n <= 3 ? ":0:99999:7:::" : "");
    } else {
        snprintf(line, sizeof line, "%s:%s:%ld:0:99999:7:::", name, hash, days_now());
    }
    table_set(sh, i, line);
}

bool users_set_password(const char *name, const char *pw, char *err, size_t errlen)
{
    struct account a;
    if (!users_get(name, &a)) {
        fail(err, errlen, "%s: 그런 사용자가 없습니다", name);
        return false;
    }
    char hash[200] = "";
    if (pw && *pw) {
        if (strchr(pw, '\n') || strlen(pw) > 256) {
            fail(err, errlen, "쓸 수 없는 비밀번호입니다", NULL);
            return false;
        }
        char setting[24] = "$6$";
        if (!salt(setting + 3)) {
            fail(err, errlen, "난수를 얻지 못했습니다", NULL);
            return false;
        }
        const char *h = crypt(pw, setting);
        if (!h || strncmp(h, "$6$", 3)) {
            fail(err, errlen, "비밀번호를 암호화하지 못했습니다", NULL);
            return false;
        }
        st_copy(hash, sizeof hash, h);
    }
    struct table sh, pwt;
    table_load(&sh, SHADOW);
    set_hash(&sh, name, hash);
    bool ok = table_save(&sh, SHADOW, 0600);
    table_free(&sh);
    /* The password lives in /etc/shadow: the old field in passwd says "x". */
    table_load(&pwt, PASSWD);
    int i = find(&pwt, name);
    char buf[1024], *f[MAX_FIELDS], line[1100];
    if (ok && i >= 0 && split(pwt.line[i], buf, sizeof buf, f) >= 7 && strcmp(f[1], "x")) {
        snprintf(line, sizeof line, "%s:x:%s:%s:%s:%s:%s", f[0], f[2], f[3], f[4], f[5], f[6]);
        table_set(&pwt, i, line);
        ok = table_save(&pwt, PASSWD, 0644);
    }
    table_free(&pwt);
    explicit_bzero(hash, sizeof hash);
    if (!ok) fail(err, errlen, "/etc/shadow를 쓰지 못했습니다: %s", strerror(errno));
    return ok;
}

bool users_check_password(const char *name, const char *pw)
{
    struct table sh;
    table_load(&sh, SHADOW);
    int i = find(&sh, name);
    bool ok = false;
    if (i >= 0) {
        char buf[1024], *f[MAX_FIELDS];
        if (split(sh.line[i], buf, sizeof buf, f) >= 2) {
            if (!f[1][0]) ok = true;                    /* no password needed */
            else if (f[1][0] != '!' && f[1][0] != '*') {
                const char *h = crypt(pw ? pw : "", f[1]);
                ok = h && !strcmp(h, f[1]);
            }
        }
        explicit_bzero(buf, sizeof buf);
    } else {
        /* No shadow entry: as before passwords existed, none is needed
         * unless passwd itself holds one. */
        struct account a;
        ok = users_get(name, &a) && !a.locked && !a.has_password;
    }
    table_free(&sh);
    return ok;
}

bool users_set_shell(const char *name, const char *shell, char *err, size_t errlen)
{
    char p[512];
    if (!shell || shell[0] != '/' || !clean_field(shell)) {
        fail(err, errlen, "셸은 / 로 시작하는 경로여야 합니다", NULL);
        return false;
    }
    if (access(st_path(shell, p, sizeof p), X_OK) < 0) {
        fail(err, errlen, "%s: 설치되어 있지 않습니다", shell);
        return false;
    }
    struct table pw;
    table_load(&pw, PASSWD);
    int i = find(&pw, name);
    char buf[1024], *f[MAX_FIELDS], line[1100];
    bool ok = false;
    if (i >= 0 && split(pw.line[i], buf, sizeof buf, f) >= 7) {
        snprintf(line, sizeof line, "%s:%s:%s:%s:%s:%s:%s", f[0], f[1], f[2], f[3], f[4], f[5], shell);
        table_set(&pw, i, line);
        ok = table_save(&pw, PASSWD, 0644);
        if (!ok) fail(err, errlen, "/etc/passwd를 쓰지 못했습니다: %s", strerror(errno));
    } else {
        fail(err, errlen, "%s: 그런 사용자가 없습니다", name);
    }
    table_free(&pw);
    return ok;
}

bool users_set_full(const char *name, const char *full, char *err, size_t errlen)
{
    if (!clean_field(full)) {
        fail(err, errlen, "이름(표시)에는 : , 를 쓸 수 없습니다", NULL);
        return false;
    }
    struct table pw;
    table_load(&pw, PASSWD);
    int i = find(&pw, name);
    char buf[1024], *f[MAX_FIELDS], line[1100];
    bool ok = false;
    if (i >= 0 && split(pw.line[i], buf, sizeof buf, f) >= 7) {
        snprintf(line, sizeof line, "%s:%s:%s:%s:%s:%s:%s", f[0], f[1], f[2], f[3], full, f[5], f[6]);
        table_set(&pw, i, line);
        ok = table_save(&pw, PASSWD, 0644);
        if (!ok) fail(err, errlen, "/etc/passwd를 쓰지 못했습니다: %s", strerror(errno));
    } else {
        fail(err, errlen, "%s: 그런 사용자가 없습니다", name);
    }
    table_free(&pw);
    return ok;
}

int users_shells(char (*out)[128], int max, bool only_installed)
{
    char p[512];
    char *text = file_get(st_path(SHELLS, p, sizeof p), NULL);
    int n = 0;
    if (!text) text = strdup("/bin/sh\n/bin/dsh\n");
    char *sv_s = NULL;
    for (char *s = strtok_r(text, "\n", &sv_s); s && n < max; s = strtok_r(NULL, "\n", &sv_s)) {
        while (*s == ' ' || *s == '\t') s++;
        if (*s != '/') continue;
        size_t l = strlen(s);
        while (l && (s[l - 1] == ' ' || s[l - 1] == '\r')) s[--l] = 0;
        if (only_installed && access(st_path(s, p, sizeof p), X_OK) < 0) continue;
        /* the same shell under another folder (/usr/bin/bash for /bin/bash,
         * one tree's links) is listed once, by its first name */
        bool dup = false;
        char rs[512], ro[512];
        bool have_rs = only_installed && realpath(st_path(s, p, sizeof p), rs);
        const char *bs = strrchr(s, '/') + 1;
        for (int i = 0; i < n && !dup; i++) {
            const char *bo = strrchr(out[i], '/') + 1;
            dup = !strcmp(out[i], s) ||
                  (have_rs && !strcmp(bo, bs) && realpath(st_path(out[i], p, sizeof p), ro) && !strcmp(ro, rs));
        }
        if (dup) continue;
        st_copy(out[n++], 128, s);
    }
    free(text);
    return n;
}

/* ---- administrators: the wheel group ---- */

bool users_is_admin(const char *name)
{
    struct account a;
    if (!users_get(name, &a)) return false;
    if (a.uid == 0) return true;
    struct table g;
    table_load(&g, GROUP);
    bool in = false;
    int i = find(&g, "wheel");
    if (i >= 0) {
        char buf[1024], *f[MAX_FIELDS];
        if (split(g.line[i], buf, sizeof buf, f) >= 4) {
            char *sv = NULL;
            for (char *m = strtok_r(f[3], ",", &sv); m && !in; m = strtok_r(NULL, ",", &sv)) in = !strcmp(m, name);
        }
    }
    table_free(&g);
    return in;
}

bool users_set_admin(const char *name, bool admin, char *err, size_t errlen)
{
    struct account a;
    if (!users_get(name, &a)) {
        fail(err, errlen, "%s: 그런 사용자가 없습니다", name);
        return false;
    }
    if (a.uid == 0) return admin;
    if (users_is_admin(name) == admin) return true;
    struct table g;
    table_load(&g, GROUP);
    if (find(&g, "wheel") < 0) table_set(&g, -1, "wheel:x:10:");
    if (admin) groups_add_member(&g, "wheel", name);
    else {
        /* out of wheel only */
        int i = find(&g, "wheel");
        char buf[1024], *f[MAX_FIELDS], members[768] = "", line[1100];
        if (i >= 0 && split(g.line[i], buf, sizeof buf, f) >= 4) {
            char *sv = NULL;
            for (char *m = strtok_r(f[3], ",", &sv); m; m = strtok_r(NULL, ",", &sv)) {
                if (!strcmp(m, name)) continue;
                if (members[0]) strncat(members, ",", sizeof members - strlen(members) - 1);
                strncat(members, m, sizeof members - strlen(members) - 1);
            }
            snprintf(line, sizeof line, "%s:%s:%s:%s", f[0], f[1], f[2], members);
            table_set(&g, i, line);
        }
    }
    bool ok = table_save(&g, GROUP, 0644);
    table_free(&g);
    if (!ok) fail(err, errlen, "/etc/group을 쓰지 못했습니다: %s", strerror(errno));
    return ok;
}

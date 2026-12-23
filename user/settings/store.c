/*
 * store.c: where settings live and the calls that read and change them
 * (settings.h); the table itself is registry.c.
 *
 * SPDX-License-Identifier: MIT
 */
#include "settings.h"
#include "conf.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define SYSTEM_FILE "/etc/ditto/settings.conf"

/* ---- paths ---- */

const char *st_path(const char *abs, char *buf, size_t len)
{
    const char *root = getenv("SETTINGS_ROOT");
    if (!root || !*root || abs[0] != '/') st_copy(buf, len, abs);
    else snprintf(buf, len, "%s%s", root, abs);
    return buf;
}

void st_user_name(char *out, size_t len)
{
    struct passwd *pw = getpwuid(getuid());
    const char *u = pw ? pw->pw_name : getenv("USER");
    st_copy(out, len, u && *u ? u : "root");
}

void st_home(char *out, size_t len)
{
    const char *h = getenv("HOME");
    if (h && *h) { st_copy(out, len, h); return; }
    struct passwd *pw = getpwuid(getuid());
    st_copy(out, len, pw && pw->pw_dir ? pw->pw_dir : "/root");
}

void st_user_file(char *out, size_t len)
{
    char h[256];
    st_home(h, sizeof h);
    const char *x = getenv("XDG_CONFIG_HOME");
    if (x && *x) snprintf(out, len, "%s/ditto/settings.conf", x);
    else snprintf(out, len, "%s/.config/ditto/settings.conf", h);
}

/* ---- the two files, read once until they change ---- */

static struct conf sys_conf, user_conf;
static bool loaded;
static uint64_t loaded_stamp;

static uint64_t file_stamp(const char *path)
{
    struct stat st;
    if (stat(path, &st) < 0) return 0;
    return (uint64_t)st.st_mtim.tv_sec * 1000000007ull + (uint64_t)st.st_mtim.tv_nsec + (uint64_t)st.st_size * 31 +
           (uint64_t)st.st_ino * 131;
}

uint64_t st_stamp(void)
{
    char p[512], u[512];
    st_user_file(u, sizeof u);
    uint64_t a = file_stamp(st_path(SYSTEM_FILE, p, sizeof p));
    uint64_t b = file_stamp(u);
    /* The files of settings kept elsewhere that programs follow live. */
    uint64_t c = file_stamp(st_path("/etc/timezone", p, sizeof p));
    char m[512], h[256];
    st_home(h, sizeof h);
    snprintf(m, sizeof m, "%s/.config/mimeapps.list", h);
    uint64_t d = file_stamp(m);
    return a * 3 + b * 7 + c * 11 + d * 13;
}

void st_reload(void) { loaded = false; }

static void load(void)
{
    uint64_t s = st_stamp();
    if (loaded && s == loaded_stamp) return;
    conf_free(&sys_conf);
    conf_free(&user_conf);
    char p[512], u[512];
    conf_load(&sys_conf, st_path(SYSTEM_FILE, p, sizeof p));
    st_user_file(u, sizeof u);
    conf_load(&user_conf, u);
    loaded = true;
    loaded_stamp = s;
}

/* ---- the table ---- */

const struct setting *st_find(const char *key)
{
    for (int i = 0; i < st_count; i++)
        if (!strcmp(st_table[i].key, key)) return &st_table[i];
    return NULL;
}

const struct st_cat *st_cat(const char *id)
{
    for (int i = 0; i < st_ncats; i++)
        if (!strcmp(st_cats[i].id, id)) return &st_cats[i];
    return NULL;
}

void st_get(const char *key, char *out, size_t len)
{
    const struct setting *s = st_find(key);
    out[0] = 0;
    if (!s) return;
    if (s->get) {
        if (!s->get(out, len)) st_copy(out, len, s->def ? s->def : "");
        return;
    }
    load();
    const char *v = NULL;
    if (s->flags & ST_USER) v = conf_get(&user_conf, key);
    if (!v) v = conf_get(&sys_conf, key);       /* a user setting's machine-wide default */
    st_copy(out, len, v ? v : s->def ? s->def : "");
}

static bool word_true(const char *v)
{
    return !strcasecmp(v, "on") || !strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcmp(v, "1") ||
           !strcmp(v, "켬") || !strcmp(v, "예");
}

static bool word_false(const char *v)
{
    return !strcasecmp(v, "off") || !strcasecmp(v, "false") || !strcasecmp(v, "no") || !strcmp(v, "0") ||
           !strcmp(v, "끔") || !strcmp(v, "아니요");
}

bool st_get_bool(const char *key)
{
    char v[32];
    st_get(key, v, sizeof v);
    return word_true(v);
}

int st_get_int(const char *key)
{
    char v[32];
    st_get(key, v, sizeof v);
    return atoi(v);
}

int st_choices(const struct setting *s, struct st_choice *out, int max)
{
    if (s->list) return s->list(out, max);
    int n = 0;
    for (const char *const *c = s->choices; c && c[0] && n < max; c += 2, n++) {
        st_copy(out[n].value, sizeof out[n].value, c[0]);
        st_copy(out[n].label, sizeof out[n].label, c[1]);
    }
    return n;
}

void st_get_label(const struct setting *s, char *out, size_t len)
{
    char v[512];
    st_get(s->key, v, sizeof v);
    st_copy(out, len, v);
    if (s->type == ST_BOOL) { st_copy(out, len, word_true(v) ? "켬" : "끔"); return; }
    if (s->type != ST_CHOICE) return;
    struct st_choice c[96];
    int n = st_choices(s, c, 96);
    for (int i = 0; i < n; i++)
        if (!strcmp(c[i].value, v)) { st_copy(out, len, c[i].label); return; }
}

bool st_relevant(const struct setting *s)
{
    if (!s->needs) return true;
    char key[64];
    const char *eq = strchr(s->needs, '=');
    if (!eq) return true;
    snprintf(key, sizeof key, "%.*s", (int)(eq - s->needs), s->needs);
    char v[256];
    st_get(key, v, sizeof v);
    /* "a=x|y": any of them */
    char want[256];
    st_copy(want, sizeof want, eq + 1);
    char *sv_w = NULL;
    for (char *w = strtok_r(want, "|", &sv_w); w; w = strtok_r(NULL, "|", &sv_w))
        if (!strcmp(v, w)) return true;
    return false;
}

const char *st_when_text(enum st_when w)
{
    switch (w) {
    case ST_NOW: return "바로 바뀝니다";
    case ST_NEW_APPS: return "새로 켜는 프로그램부터 바뀝니다";
    case ST_LOGIN: return "다시 로그인하면 바뀝니다";
    case ST_BOOT: return "다시 켜면 바뀝니다";
    }
    return "";
}

static bool has_ci(const char *hay, const char *needle)
{
    if (!hay) return false;
    size_t n = strlen(needle);
    for (const char *h = hay; *h; h++)
        if (!strncasecmp(h, needle, n)) return true;
    return false;
}

bool st_matches(const struct setting *s, const char *q)
{
    if (!q || !*q) return true;
    const struct st_cat *c = st_cat(s->cat);
    /* every word of the query somewhere */
    char buf[256];
    st_copy(buf, sizeof buf, q);
    char *save = NULL;
    for (char *w = strtok_r(buf, " ", &save); w; w = strtok_r(NULL, " ", &save)) {
        if (!has_ci(s->label, w) && !has_ci(s->help, w) && !has_ci(s->words, w) && !has_ci(s->key, w) &&
            !(c && (has_ci(c->label, w) || has_ci(c->words, w))))
            return false;
    }
    return true;
}

/* ---- changing ---- */

static void say(char *err, size_t len, const char *fmt, const char *a)
{
    if (err && len) snprintf(err, len, fmt, a ? a : "");
}

static bool store_value(const struct setting *s, const char *v, char *err, size_t errlen)
{
    if (s->put) return s->put(v, err, errlen);
    char p[512];
    const char *path;
    if (s->flags & ST_USER) {
        st_user_file(p, sizeof p);
        path = p;
    } else {
        path = st_path(SYSTEM_FILE, p, sizeof p);
    }
    struct conf c;
    if (!conf_load(&c, path)) {
        say(err, errlen, "%s을(를) 읽지 못했습니다", path);
        return false;
    }
    conf_set(&c, s->key, v);
    bool ok = conf_save(&c, path, 0644);
    conf_free(&c);
    if (!ok) {
        char e[300];
        snprintf(e, sizeof e, "%.200s: %.90s", path, errno == EACCES || errno == EPERM ? "관리자(root)만 바꿀 수 있습니다" : strerror(errno));
        say(err, errlen, "%s", e);
        return false;
    }
    st_reload();
    return true;
}

bool st_set(const char *key, const char *value, char *err, size_t errlen)
{
    const struct setting *s = st_find(key);
    if (err && errlen) err[0] = 0;
    if (!s) {
        say(err, errlen, "%s: 그런 설정이 없습니다", key);
        return false;
    }
    char v[1024];
    st_copy(v, sizeof v, value ? value : "");
    switch (s->type) {
    case ST_INFO:
        say(err, errlen, "%s: 보기만 하는 항목입니다", key);
        return false;
    case ST_ACTION:
        return s->apply ? s->apply(v, err, errlen) : true;
    case ST_BOOL:
        if (word_true(v)) snprintf(v, sizeof v, "on");
        else if (word_false(v)) snprintf(v, sizeof v, "off");
        else { say(err, errlen, "%s: 켬(on) 또는 끔(off)이어야 합니다", key); return false; }
        break;
    case ST_INT: {
        char *end;
        long n = strtol(v, &end, 10);
        if (!v[0] || *end) { say(err, errlen, "%s: 숫자여야 합니다", key); return false; }
        if (n < s->min || n > s->max) {
            char e[128];
            snprintf(e, sizeof e, "%s: %d에서 %d까지입니다", key, s->min, s->max);
            say(err, errlen, "%s", e);
            return false;
        }
        snprintf(v, sizeof v, "%ld", n);
        break;
    }
    case ST_CHOICE: {
        struct st_choice c[96];
        int n = st_choices(s, c, 96);
        int hit = -1;
        for (int i = 0; i < n && hit < 0; i++)
            if (!strcmp(c[i].value, v)) hit = i;
        for (int i = 0; i < n && hit < 0; i++)          /* the label works too */
            if (!strcmp(c[i].label, v)) hit = i;
        if (hit < 0) {
            char e[1024];
            int o = snprintf(e, sizeof e, "%s: 고를 수 있는 값:", key);
            for (int i = 0; i < n && o < (int)sizeof e - 40; i++)
                o += snprintf(e + o, sizeof e - (size_t)o, " %s", c[i].value[0] ? c[i].value : "\"\"");
            say(err, errlen, "%s", e);
            return false;
        }
        st_copy(v, sizeof v, c[hit].value);
        break;
    }
    case ST_TEXT:
        if (strchr(v, '\n')) { say(err, errlen, "%s: 한 줄이어야 합니다", key); return false; }
        break;
    }
    if (s->check && !s->check(v, err, errlen)) return false;
    if ((s->flags & ST_ADMIN) && geteuid() != 0 && !getenv("SETTINGS_ROOT")) {
        say(err, errlen, "%s", "관리자(root)만 바꿀 수 있습니다");
        return false;
    }
    if (!store_value(s, v, err, errlen)) return false;
    if (s->apply && !s->apply(v, err, errlen)) return false;
    return true;
}

bool st_reset(const char *key, char *err, size_t errlen)
{
    const struct setting *s = st_find(key);
    if (!s) {
        say(err, errlen, "%s: 그런 설정이 없습니다", key);
        return false;
    }
    if (s->type == ST_INFO || s->type == ST_ACTION) return true;
    if (s->get || s->put) return st_set(key, s->def ? s->def : "", err, errlen);
    char p[512];
    const char *path;
    if (s->flags & ST_USER) { st_user_file(p, sizeof p); path = p; }
    else path = st_path(SYSTEM_FILE, p, sizeof p);
    struct conf c;
    conf_load(&c, path);
    conf_set(&c, key, NULL);
    bool ok = conf_save(&c, path, 0644);
    conf_free(&c);
    st_reload();
    if (!ok) { say(err, errlen, "%s", strerror(errno)); return false; }
    if (s->apply) return s->apply(s->def ? s->def : "", err, errlen);
    return true;
}

/* ---- running things ---- */

int st_run(const char *const argv[], char *out, size_t len)
{
    int pfd[2] = { -1, -1 };
    if (out && pipe2(pfd, O_CLOEXEC) < 0) return -1;
    pid_t p = fork();
    if (p < 0) return -1;
    if (p == 0) {
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) dup2(nul, 0);
        if (out) { dup2(pfd[1], 1); dup2(pfd[1], 2); }
        else if (nul >= 0) { dup2(nul, 1); dup2(nul, 2); }
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (out) {
        close(pfd[1]);
        size_t n = 0;
        for (;;) {
            char b[512];
            ssize_t r = read(pfd[0], b, sizeof b);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            for (ssize_t i = 0; i < r && n + 1 < len; i++) out[n++] = b[i];
        }
        out[n] = 0;
        close(pfd[0]);
    }
    int st;
    while (waitpid(p, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

bool st_spawn(const char *const argv[])
{
    pid_t p = fork();
    if (p < 0) return false;
    if (p == 0) {
        if (fork() != 0) _exit(0);
        setsid();
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
        for (int fd = 3; fd < 64; fd++) close(fd);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    waitpid(p, NULL, 0);
    return true;
}

bool st_read_line(const char *path, char *out, size_t len)
{
    char p[512];
    FILE *f = fopen(st_path(path, p, sizeof p), "re");
    out[0] = 0;
    if (!f) return false;
    bool ok = fgets(out, (int)len, f) != NULL;
    fclose(f);
    size_t n = strlen(out);
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) out[--n] = 0;
    return ok;
}

bool st_needs_root(const struct setting *s)
{
    if (s->flags & ST_ADMIN) return true;
    if (s->flags & ST_USER) return false;
    if (!strcmp(s->key, "user.shell")) return true;        /* /etc/passwd */
    return s->type != ST_ACTION && s->type != ST_INFO;      /* /etc/ditto/settings.conf */
}

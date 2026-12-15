/*
 * builtin.c: commands the shell runs itself, signals and traps.
 *
 * Every builtin has a usage line and help in Korean and English, shown
 * by `help NAME` (or `도움말 NAME`) and by NAME --help.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "sh.h"

pid_t fork_child(bool job);

/* ---- signals and traps ---- */

volatile sig_atomic_t pending_sigs[NSIG];
volatile sig_atomic_t any_pending;
volatile sig_atomic_t got_sigint;

static char *trap_cmd[NSIG];        /* NULL: default; "": ignore */
static char *exit_trap;
static bool in_trap;

static void on_signal(int sig)
{
    if (sig == SIGINT) got_sigint = 1;
    if (sig > 0 && sig < NSIG && trap_cmd[sig] && trap_cmd[sig][0]) {
        pending_sigs[sig] = 1;
        any_pending = 1;
    }
}

static void set_handler(int sig, void (*fn)(int))
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = fn;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;            /* no SA_RESTART: a trapped signal interrupts wait */
    sigaction(sig, &sa, NULL);
}

/* What the shell itself does with a signal, when no trap is set. */
static void default_disposition(int sig)
{
    if (sh.interactive && (sig == SIGINT)) { set_handler(sig, on_signal); return; }
    if (sh.interactive && (sig == SIGQUIT || sig == SIGTERM)) { set_handler(sig, SIG_IGN); return; }
    if (sh.opt_monitor && (sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU)) {
        set_handler(sig, SIG_IGN);
        return;
    }
    set_handler(sig, SIG_DFL);
}

void signals_init(void)
{
    int sigs[] = { SIGINT, SIGQUIT, SIGTERM, SIGTSTP, SIGTTIN, SIGTTOU };
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        if (!trap_cmd[sigs[i]]) default_disposition(sigs[i]);
}

void signals_child(void)
{
    for (int s = 1; s < NSIG; s++) {
        if (trap_cmd[s] && trap_cmd[s][0]) {
            free(trap_cmd[s]);
            trap_cmd[s] = NULL;
            set_handler(s, SIG_DFL);
        }
        pending_sigs[s] = 0;
    }
    any_pending = 0;
    free(exit_trap);
    exit_trap = NULL;
    int sigs[] = { SIGINT, SIGQUIT, SIGTERM, SIGTSTP, SIGTTIN, SIGTTOU };
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        if (!trap_cmd[sigs[i]]) set_handler(sigs[i], SIG_DFL);
}

bool trap_ignored(int sig)
{
    return sig > 0 && sig < NSIG && trap_cmd[sig] && !trap_cmd[sig][0];
}

void traps_run(void)
{
    if (in_trap) return;
    in_trap = true;
    while (any_pending) {
        any_pending = 0;
        for (int s = 1; s < NSIG; s++) {
            if (!pending_sigs[s]) continue;
            pending_sigs[s] = 0;
            if (!trap_cmd[s] || !trap_cmd[s][0]) continue;
            int saved = sh.status;
            char *cmd = xstrdup(trap_cmd[s]);
            exec_string(cmd, "trap");
            free(cmd);
            if (skip_kind != SKIP_RETURN) sh.status = saved;
        }
    }
    in_trap = false;
}

void trap_exit(void)
{
    if (!exit_trap) return;
    char *cmd = exit_trap;
    exit_trap = NULL;
    exec_string(cmd, "trap");
    free(cmd);
}

/* ---- helpers ---- */

static int usage_error(const char *name)
{
    const struct builtin *b = builtin_find(name);
    if (b) fprintf(stderr, TR("사용법: %s\n", "usage: %s\n"), b->usage);
    return 2;
}

static bool want_help(int argc, char **argv)
{
    return argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "--도움말") == 0);
}

static bool parse_int(const char *s, long *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    while (*end == ' ' || *end == '\t') end++;
    if (errno || end == s || *end) return false;
    *out = v;
    return true;
}

/* ---- : true false ---- */

static int b_colon(int argc, char **argv) { (void)argc; (void)argv; return 0; }
static int b_false(int argc, char **argv) { (void)argc; (void)argv; return 1; }

/* ---- echo ---- */

/* Print a string with backslash escapes.  Returns false at \c. */
static bool put_escaped(const char *s, bool octal_needs_zero)
{
    for (; *s; s++) {
        if (*s != '\\' || !s[1]) { putchar(*s); continue; }
        s++;
        switch (*s) {
        case 'a': putchar('\a'); break;
        case 'b': putchar('\b'); break;
        case 'c': return false;
        case 'e': putchar(27); break;
        case 'f': putchar('\f'); break;
        case 'n': putchar('\n'); break;
        case 'r': putchar('\r'); break;
        case 't': putchar('\t'); break;
        case 'v': putchar('\v'); break;
        case '\\': putchar('\\'); break;
        case 'x': {
            int v = 0, n = 0;
            while (n < 2 && isxdigit((unsigned char)s[1])) {
                s++;
                v = v * 16 + (isdigit((unsigned char)*s) ? *s - '0' : (tolower((unsigned char)*s) - 'a' + 10));
                n++;
            }
            if (n) putchar(v);
            else { putchar('\\'); putchar('x'); }
            break;
        }
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            if (octal_needs_zero && *s != '0') { putchar('\\'); putchar(*s); break; }
            int v = 0, n = 0;
            if (octal_needs_zero) s++;    /* \0NNN */
            else { v = *s - '0'; n = 1; s++; }
            while (n < 3 && *s >= '0' && *s <= '7') { v = v * 8 + (*s - '0'); s++; n++; }
            s--;
            putchar(v);
            break;
        }
        default:
            putchar('\\');
            putchar(*s);
        }
    }
    return true;
}

static int b_echo(int argc, char **argv)
{
    bool newline = true, escapes = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        const char *o = argv[i] + 1;
        if (strspn(o, "neE") != strlen(o)) break;
        for (; *o; o++) {
            if (*o == 'n') newline = false;
            else if (*o == 'e') escapes = true;
            else escapes = false;
        }
    }
    for (int k = i; k < argc; k++) {
        if (k > i) putchar(' ');
        if (escapes) {
            if (!put_escaped(argv[k], true)) return 0;
        } else {
            fputs(argv[k], stdout);
        }
    }
    if (newline) putchar('\n');
    return ferror(stdout) ? 1 : 0;
}

/* ---- printf ---- */

static int printf_status;

static long arg_number(const char *s)
{
    if (!s) return 0;
    if (*s == '\'' || *s == '"') return (unsigned char)s[1];
    char *end;
    errno = 0;
    long v = strtol(s, &end, 0);
    if (*s == 0) return 0;
    if (errno || *end) {
        sh_error(TR("printf: %s: 숫자가 아닙니다", "printf: %s: invalid number"), s);
        printf_status = 1;
    }
    return v;
}

static double arg_double(const char *s)
{
    if (!s) return 0;
    if (*s == '\'' || *s == '"') return (unsigned char)s[1];
    char *end;
    double v = strtod(s, &end);
    if (*end) {
        sh_error(TR("printf: %s: 숫자가 아닙니다", "printf: %s: invalid number"), s);
        printf_status = 1;
    }
    return v;
}

static int b_printf(int argc, char **argv)
{
    if (argc < 2) return usage_error("printf");
    int ai = 1;
    if (strcmp(argv[1], "--") == 0) ai++;
    if (ai >= argc) return usage_error("printf");
    const char *fmt = argv[ai++];
    printf_status = 0;
    int first_arg = ai;
    do {
        int used_before = ai;
        for (const char *p = fmt; *p; p++) {
            if (*p == '\\') {
                char one[5] = { 0 };
                size_t n = 1;
                one[0] = '\\';
                /* copy the escape and let put_escaped handle it */
                if (p[1]) {
                    if (p[1] >= '0' && p[1] <= '7') {
                        while (n < 4 && p[n] >= '0' && p[n] <= '7') { one[n] = p[n]; n++; }
                    } else if (p[1] == 'x') {
                        one[n] = p[n]; n++;
                        while (n < 4 && isxdigit((unsigned char)p[n])) { one[n] = p[n]; n++; }
                    } else {
                        one[n] = p[n]; n++;
                    }
                }
                if (!put_escaped(one, false)) goto out;
                p += n - 1;
                continue;
            }
            if (*p != '%') { putchar(*p); continue; }
            if (p[1] == '%') { putchar('%'); p++; continue; }
            char spec[64];
            size_t sl = 0;
            spec[sl++] = '%';
            p++;
            while (*p && strchr("-+ #0", *p) && sl < 40) spec[sl++] = *p++;
            if (*p == '*') {
                sl += (size_t)snprintf(spec + sl, sizeof spec - sl, "%ld", arg_number(ai < argc ? argv[ai++] : NULL));
                p++;
            } else {
                while (isdigit((unsigned char)*p) && sl < 50) spec[sl++] = *p++;
            }
            if (*p == '.') {
                spec[sl++] = *p++;
                if (*p == '*') {
                    sl += (size_t)snprintf(spec + sl, sizeof spec - sl, "%ld", arg_number(ai < argc ? argv[ai++] : NULL));
                    p++;
                } else {
                    while (isdigit((unsigned char)*p) && sl < 58) spec[sl++] = *p++;
                }
            }
            while (*p == 'l' || *p == 'h' || *p == 'j' || *p == 'z') p++;
            char conv = *p;
            const char *arg = ai < argc ? argv[ai++] : NULL;
            switch (conv) {
            case 's':
                spec[sl++] = 's';
                spec[sl] = 0;
                printf(spec, arg ? arg : "");
                break;
            case 'b':
                if (arg && !put_escaped(arg, true)) goto out;
                break;
            case 'c':
                spec[sl++] = 'c';
                spec[sl] = 0;
                if (arg && *arg) printf(spec, arg[0]);
                break;
            case 'd': case 'i':
                spec[sl++] = 'l';
                spec[sl++] = 'd';
                spec[sl] = 0;
                printf(spec, arg_number(arg));
                break;
            case 'u': case 'o': case 'x': case 'X':
                spec[sl++] = 'l';
                spec[sl++] = conv;
                spec[sl] = 0;
                printf(spec, (unsigned long)arg_number(arg));
                break;
            case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
                spec[sl++] = conv;
                spec[sl] = 0;
                printf(spec, arg_double(arg));
                break;
            default:
                sh_error(TR("printf: %%%c: 알 수 없는 형식입니다", "printf: %%%c: invalid conversion"), conv ? conv : '?');
                return 1;
            }
            if (!conv) break;
        }
        if (ai == used_before) break;   /* the format took no arguments */
    } while (ai < argc && ai > first_arg);
out:
    return printf_status;
}

/* ---- test / [ ---- */

struct tst {
    char **argv;
    int pos, end;
    bool err;
};

static bool t_expr(struct tst *t);

static const char *t_peek(struct tst *t, int k) { return t->pos + k < t->end ? t->argv[t->pos + k] : NULL; }

static bool file_test(char op, const char *path)
{
    struct stat st;
    if (op == 'L' || op == 'h') return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
    if (op == 't') {
        long fd;
        return parse_int(path, &fd) && isatty((int)fd);
    }
    if (stat(path, &st) < 0) return false;
    switch (op) {
    case 'e': return true;
    case 'f': return S_ISREG(st.st_mode);
    case 'd': return S_ISDIR(st.st_mode);
    case 'b': return S_ISBLK(st.st_mode);
    case 'c': return S_ISCHR(st.st_mode);
    case 'p': return S_ISFIFO(st.st_mode);
    case 'S': return S_ISSOCK(st.st_mode);
    case 's': return st.st_size > 0;
    case 'r': return access(path, R_OK) == 0;
    case 'w': return access(path, W_OK) == 0;
    case 'x': return access(path, X_OK) == 0;
    case 'u': return st.st_mode & S_ISUID;
    case 'g': return st.st_mode & S_ISGID;
    case 'k': return st.st_mode & S_ISVTX;
    case 'O': return st.st_uid == geteuid();
    case 'G': return st.st_gid == getegid();
    }
    return false;
}

static bool is_unary(const char *s)
{
    return s && s[0] == '-' && s[1] && !s[2] && strchr("efdbcpSsrwxuLhgktnzOG", s[1]);
}

static bool is_binary(const char *s)
{
    static const char *const ops[] = { "=", "==", "!=", "<", ">", "-eq", "-ne", "-lt", "-le", "-gt",
                                       "-ge", "-nt", "-ot", "-ef", NULL };
    for (int i = 0; s && ops[i]; i++)
        if (strcmp(s, ops[i]) == 0) return true;
    return false;
}

static bool t_number(struct tst *t, const char *s, long *v)
{
    if (!parse_int(s, v)) {
        sh_error(TR("test: %s: 정수가 필요합니다", "test: %s: integer expression expected"), s);
        t->err = true;
        return false;
    }
    return true;
}

static bool t_binary(struct tst *t, const char *a, const char *op, const char *b)
{
    if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0) return strcmp(a, b) == 0;
    if (strcmp(op, "!=") == 0) return strcmp(a, b) != 0;
    if (strcmp(op, "<") == 0) return strcmp(a, b) < 0;
    if (strcmp(op, ">") == 0) return strcmp(a, b) > 0;
    if (op[1] == 'n' && op[2] == 't') {
        struct stat sa, sb;
        if (stat(a, &sa) < 0) return false;
        if (stat(b, &sb) < 0) return true;
        return sa.st_mtim.tv_sec > sb.st_mtim.tv_sec ||
               (sa.st_mtim.tv_sec == sb.st_mtim.tv_sec && sa.st_mtim.tv_nsec > sb.st_mtim.tv_nsec);
    }
    if (op[1] == 'o' && op[2] == 't') {
        struct stat sa, sb;
        if (stat(b, &sb) < 0) return false;
        if (stat(a, &sa) < 0) return true;
        return sa.st_mtim.tv_sec < sb.st_mtim.tv_sec ||
               (sa.st_mtim.tv_sec == sb.st_mtim.tv_sec && sa.st_mtim.tv_nsec < sb.st_mtim.tv_nsec);
    }
    if (strcmp(op, "-ef") == 0) {
        struct stat sa, sb;
        return stat(a, &sa) == 0 && stat(b, &sb) == 0 && sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
    }
    long x, y;
    if (!t_number(t, a, &x) || !t_number(t, b, &y)) return false;
    if (strcmp(op, "-eq") == 0) return x == y;
    if (strcmp(op, "-ne") == 0) return x != y;
    if (strcmp(op, "-lt") == 0) return x < y;
    if (strcmp(op, "-le") == 0) return x <= y;
    if (strcmp(op, "-gt") == 0) return x > y;
    return x >= y;
}

static bool t_primary(struct tst *t)
{
    const char *a = t_peek(t, 0);
    if (!a) {
        sh_error(TR("test: 인자가 모자랍니다", "test: argument expected"));
        t->err = true;
        return false;
    }
    if (strcmp(a, "!") == 0 && t_peek(t, 1)) {
        t->pos++;
        return !t_primary(t);
    }
    if (strcmp(a, "(") == 0 && t_peek(t, 1)) {
        /* "( x )" with x a single word is that word's test */
        t->pos++;
        bool v = t_expr(t);
        const char *c = t_peek(t, 0);
        if (!c || strcmp(c, ")") != 0) {
            sh_error(TR("test: ')'가 없습니다", "test: missing ')'"));
            t->err = true;
            return false;
        }
        t->pos++;
        return v;
    }
    if (t_peek(t, 1) && is_binary(t_peek(t, 1)) && t_peek(t, 2)) {
        const char *op = t_peek(t, 1), *b = t_peek(t, 2);
        t->pos += 3;
        return t_binary(t, a, op, b);
    }
    if (is_unary(a) && t_peek(t, 1)) {
        const char *b = t_peek(t, 1);
        t->pos += 2;
        if (a[1] == 'n') return *b != 0;
        if (a[1] == 'z') return *b == 0;
        return file_test(a[1], b);
    }
    t->pos++;
    return *a != 0;
}

static bool t_and(struct tst *t)
{
    bool v = t_primary(t);
    while (t_peek(t, 0) && strcmp(t_peek(t, 0), "-a") == 0 && t_peek(t, 1)) {
        t->pos++;
        bool r = t_primary(t);
        v = v && r;
    }
    return v;
}

static bool t_expr(struct tst *t)
{
    bool v = t_and(t);
    while (t_peek(t, 0) && strcmp(t_peek(t, 0), "-o") == 0 && t_peek(t, 1)) {
        t->pos++;
        bool r = t_and(t);
        v = v || r;
    }
    return v;
}

static int b_test(int argc, char **argv)
{
    if (strcmp(argv[0], "[") == 0) {
        if (strcmp(argv[argc - 1], "]") != 0) {
            sh_error(TR("[: ']'가 없습니다", "[: missing ']'"));
            return 2;
        }
        argc--;
    }
    struct tst t = { argv, 1, argc, false };
    int n = argc - 1;
    bool v;
    /* POSIX: the number of arguments decides the meaning */
    if (n == 0) return 1;
    if (n == 1) return argv[1][0] ? 0 : 1;
    if (n == 2 && strcmp(argv[1], "!") == 0) return argv[2][0] ? 1 : 0;
    if (n == 3 && is_binary(argv[2])) {
        v = t_binary(&t, argv[1], argv[2], argv[3]);
        return t.err ? 2 : !v;
    }
    if (n == 3 && strcmp(argv[1], "!") == 0) {
        t.pos = 2;
        v = !t_primary(&t);
        return t.err ? 2 : !v;
    }
    if (n == 3 && strcmp(argv[1], "(") == 0 && strcmp(argv[3], ")") == 0) return argv[2][0] ? 0 : 1;
    v = t_expr(&t);
    if (!t.err && t.pos < t.end) {
        sh_error(TR("test: %s: 예상하지 못한 인자입니다", "test: %s: unexpected argument"), argv[t.pos]);
        t.err = true;
    }
    return t.err ? 2 : !v;
}

/* ---- cd, pwd ---- */

/* Clean up a path lexically: // . and .. */
static char *clean_path(const char *path)
{
    struct strv parts = { 0 };
    char *copy = xstrdup(path);
    for (char *tok = strtok(copy, "/"); tok; tok = strtok(NULL, "/")) {
        if (strcmp(tok, ".") == 0) continue;
        if (strcmp(tok, "..") == 0) {
            if (parts.n) free(parts.v[--parts.n]);
            continue;
        }
        strv_push(&parts, xstrdup(tok));
    }
    free(copy);
    struct str b = { 0 };
    for (int i = 0; i < parts.n; i++) str_printf(&b, "/%s", parts.v[i]);
    if (!b.len) str_putc(&b, '/');
    strv_free(&parts);
    return str_take(&b);
}

static char *physical_cwd(void)
{
    char buf[PATH_MAX];
    return getcwd(buf, sizeof buf) ? xstrdup(buf) : NULL;
}

static int b_cd(int argc, char **argv)
{
    bool physical = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        if (strcmp(argv[i], "-P") == 0) physical = true;
        else if (strcmp(argv[i], "-L") == 0) physical = false;
        else break;
    }
    const char *dir = i < argc ? argv[i] : NULL;
    bool print = false;
    if (!dir) {
        dir = var_get("HOME");
        if (!dir || !*dir) {
            sh_error(TR("cd: HOME이 설정되지 않았습니다", "cd: HOME not set"));
            return 1;
        }
    } else if (strcmp(dir, "-") == 0) {
        dir = var_get("OLDPWD");
        if (!dir) {
            sh_error(TR("cd: OLDPWD가 설정되지 않았습니다", "cd: OLDPWD not set"));
            return 1;
        }
        print = true;
    }
    char *target = NULL;
    /* CDPATH for relative names that don't start with . or .. */
    const char *cdpath = var_get("CDPATH");
    if (cdpath && dir[0] != '/' && strncmp(dir, "./", 2) != 0 && strncmp(dir, "../", 3) != 0 &&
        strcmp(dir, ".") != 0 && strcmp(dir, "..") != 0) {
        const char *p = cdpath;
        for (;;) {
            const char *colon = strchr(p, ':');
            size_t len = colon ? (size_t)(colon - p) : strlen(p);
            struct str b = { 0 };
            if (len) { str_putn(&b, p, len); str_putc(&b, '/'); }
            str_puts(&b, dir);
            struct stat st;
            if (stat(str_cstr(&b), &st) == 0 && S_ISDIR(st.st_mode)) {
                target = str_take(&b);
                if (len) print = true;
                break;
            }
            str_free(&b);
            if (!colon) break;
            p = colon + 1;
        }
    }
    if (!target) target = xstrdup(dir);

    char *logical = NULL;
    const char *pwd = var_get("PWD");
    if (!physical) {
        if (target[0] == '/') logical = clean_path(target);
        else if (pwd && pwd[0] == '/') {
            struct str b = { 0 };
            str_printf(&b, "%s/%s", pwd, target);
            logical = clean_path(str_cstr(&b));
            str_free(&b);
        }
    }
    if (!(logical && chdir(logical) == 0)) {
        free(logical);
        logical = NULL;
        if (chdir(target) < 0) {
            sh_error("cd: %s: %s", dir, errno_text(errno));
            free(target);
            return 1;
        }
    }
    char *newpwd = logical ? logical : physical_cwd();
    if (pwd) var_set("OLDPWD", pwd, 0);
    if (newpwd) var_set("PWD", newpwd, 0);
    if (print) printf("%s\n", newpwd ? newpwd : target);
    free(newpwd);
    free(target);
    return 0;
}

static int b_pwd(int argc, char **argv)
{
    bool physical = argc > 1 && strcmp(argv[1], "-P") == 0;
    const char *pwd = var_get("PWD");
    struct stat a, b;
    if (!physical && pwd && pwd[0] == '/' && stat(pwd, &a) == 0 && stat(".", &b) == 0 &&
        a.st_dev == b.st_dev && a.st_ino == b.st_ino) {
        printf("%s\n", pwd);
        return 0;
    }
    char *cwd = physical_cwd();
    if (!cwd) {
        sh_error("pwd: %s", errno_text(errno));
        return 1;
    }
    printf("%s\n", cwd);
    free(cwd);
    return 0;
}

/* ---- variables ---- */

static int b_export(int argc, char **argv)
{
    bool ro = strcmp(argv[0], "readonly") == 0;
    int flag = ro ? V_READONLY : V_EXPORT;
    int i = 1;
    bool unexport = false;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-p") == 0) continue;
        if (strcmp(argv[i], "-n") == 0 && !ro) { unexport = true; continue; }
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        return usage_error(argv[0]);
    }
    if (i >= argc) {
        var_list(flag, true);
        return 0;
    }
    int st = 0;
    for (; i < argc; i++) {
        const char *eq = strchr(argv[i], '=');
        char *name = eq ? xstrndup(argv[i], (size_t)(eq - argv[i])) : xstrdup(argv[i]);
        if (!valid_name(name)) {
            sh_error(TR("%s: '%s'는 올바른 이름이 아닙니다", "%s: '%s': not a valid identifier"), argv[0], name);
            st = 1;
        } else if (eq) {
            if (!var_set(name, eq + 1, flag)) st = 1;
        } else if (unexport) {
            const char *v = var_get(name);
            char *copy = v ? xstrdup(v) : NULL;
            int fl = var_flags(name) & ~V_EXPORT;
            var_unset(name);
            if (copy) var_set(name, copy, fl);
            free(copy);
        } else {
            var_flag(name, flag);
        }
        free(name);
    }
    return st;
}

static int b_local(int argc, char **argv)
{
    int st = 0;
    for (int i = 1; i < argc; i++) {
        const char *eq = strchr(argv[i], '=');
        char *name = eq ? xstrndup(argv[i], (size_t)(eq - argv[i])) : xstrdup(argv[i]);
        if (!valid_name(name)) {
            sh_error(TR("local: '%s'는 올바른 이름이 아닙니다", "local: '%s': not a valid identifier"), name);
            st = 1;
        } else if (!var_local(name)) {
            free(name);
            return 1;
        } else if (eq) {
            if (!var_set(name, eq + 1, 0)) st = 1;
        }
        free(name);
    }
    return st;
}

static int b_unset(int argc, char **argv)
{
    bool funcs = false, vars = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-f") == 0) funcs = true;
        else if (strcmp(argv[i], "-v") == 0) vars = true;
        else if (strcmp(argv[i], "--") == 0) { i++; break; }
        else return usage_error("unset");
    }
    int st = 0;
    for (; i < argc; i++) {
        if (funcs) func_unset(argv[i]);
        else {
            if (!var_unset(argv[i])) st = 1;
            if (!vars && !var_get(argv[i])) { /* POSIX: unset NAME may also remove a function */ }
        }
    }
    return st;
}

static int b_shift(int argc, char **argv)
{
    long n = 1;
    if (argc > 1 && !parse_int(argv[1], &n)) return usage_error("shift");
    if (n < 0 || n > params.n) {
        sh_error(TR("shift: %ld만큼 옮길 수 없습니다 (인자 %d개)", "shift: can't shift that many (%ld of %d)"),
                 n, params.n);
        return 1;
    }
    for (int i = 0; i < n; i++) free(params.v[i]);
    memmove(params.v, params.v + n, (size_t)(params.n - n + 1) * sizeof *params.v);
    params.n -= (int)n;
    return 0;
}

/* ---- set ---- */

static const struct {
    const char *name;
    char letter;
    bool *flag;
} options[] = {
    { "allexport", 'a', &sh.opt_allexport },
    { "notify", 'b', &sh.opt_notify },
    { "noclobber", 'C', &sh.opt_noclobber },
    { "errexit", 'e', &sh.opt_errexit },
    { "noglob", 'f', &sh.opt_noglob },
    { "monitor", 'm', &sh.opt_monitor },
    { "noexec", 'n', &sh.opt_noexec },
    { "nounset", 'u', &sh.opt_nounset },
    { "verbose", 'v', &sh.opt_verbose },
    { "xtrace", 'x', &sh.opt_xtrace },
    { "pipefail", 0, &sh.opt_pipefail },
    { "ignoreeof", 0, &sh.opt_ignoreeof },
};

bool set_option_letter(char c, bool on)
{
    for (size_t i = 0; i < sizeof options / sizeof options[0]; i++) {
        if (options[i].letter == c) {
            *options[i].flag = on;
            if (c == 'm') signals_init();
            return true;
        }
    }
    return false;
}

static bool set_option_name(const char *name, bool on)
{
    for (size_t i = 0; i < sizeof options / sizeof options[0]; i++) {
        if (strcmp(options[i].name, name) == 0) {
            *options[i].flag = on;
            if (options[i].letter == 'm') signals_init();
            return true;
        }
    }
    sh_error(TR("set: %s: 알 수 없는 옵션입니다", "set: %s: unknown option"), name);
    return false;
}

static int b_set(int argc, char **argv)
{
    if (argc == 1) {
        var_list(0, false);
        return 0;
    }
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--") == 0) { i++; goto set_params; }
        if (strcmp(a, "-") == 0) { sh.opt_xtrace = sh.opt_verbose = false; i++; goto set_params; }
        if (a[0] != '-' && a[0] != '+') break;
        bool on = a[0] == '-';
        if (strcmp(a + 1, "o") == 0) {
            if (i + 1 >= argc) {
                for (size_t k = 0; k < sizeof options / sizeof options[0]; k++) {
                    if (on) printf("%-12s %s\n", options[k].name, *options[k].flag ? "on" : "off");
                    else printf("set %co %s\n", *options[k].flag ? '-' : '+', options[k].name);
                }
                continue;
            }
            if (!set_option_name(argv[++i], on)) return 2;
            continue;
        }
        for (const char *p = a + 1; *p; p++) {
            if (!set_option_letter(*p, on)) {
                sh_error(TR("set: -%c: 알 수 없는 옵션입니다", "set: -%c: unknown option"), *p);
                return 2;
            }
        }
    }
    if (i >= argc) return 0;
set_params:
    params_set(argv + i, argc - i);
    return 0;
}

/* ---- control ---- */

static int b_exit(int argc, char **argv)
{
    static bool warned;
    long n = sh.status;
    if (argc > 1 && !parse_int(argv[1], &n)) {
        sh_error(TR("exit: %s: 숫자가 필요합니다", "exit: %s: numeric argument required"), argv[1]);
        n = 2;
    }
    if (sh.interactive && !warned && jobs_count_running() > 0) {
        warned = true;
        fprintf(stderr, TR("멈춘 작업이나 돌고 있는 작업이 있습니다. 한 번 더 exit 하면 나갑니다.\n",
                           "There are running or stopped jobs.  Type exit again to leave.\n"));
        return 1;
    }
    sh.status = (int)n;
    sh_exit((int)n);
}

static int b_return(int argc, char **argv)
{
    long n = sh.status;
    if (argc > 1 && !parse_int(argv[1], &n)) {
        sh_error(TR("return: %s: 숫자가 필요합니다", "return: %s: numeric argument required"), argv[1]);
        n = 2;
    }
    if (func_depth == 0 && !input_current()) {
        sh_error(TR("return: 함수나 . 스크립트 밖에서는 쓸 수 없습니다",
                    "return: can only be used in a function or sourced script"));
        return 1;
    }
    skip_kind = SKIP_RETURN;
    skip_count = 1;
    sh.status = (int)(n & 0xff);
    return (int)(n & 0xff);
}

static int b_break(int argc, char **argv)
{
    long n = 1;
    if (argc > 1 && (!parse_int(argv[1], &n) || n < 1)) {
        sh_error(TR("%s: %s: 1 이상의 숫자가 필요합니다", "%s: %s: loop count must be positive"), argv[0], argv[1]);
        return 1;
    }
    if (loop_depth == 0) {
        sh_error(TR("%s: 반복문 안이 아닙니다", "%s: only meaningful in a loop"), argv[0]);
        return 0;
    }
    if (n > loop_depth) n = loop_depth;
    skip_kind = strcmp(argv[0], "break") == 0 ? SKIP_BREAK : SKIP_CONTINUE;
    skip_count = (int)n;
    return 0;
}

static int b_eval(int argc, char **argv)
{
    if (argc < 2) return 0;
    struct str b = { 0 };
    for (int i = 1; i < argc; i++) str_printf(&b, "%s%s", i > 1 ? " " : "", argv[i]);
    int st = exec_string(str_cstr(&b), "eval");
    str_free(&b);
    return st;
}

static int b_dot(int argc, char **argv)
{
    if (argc < 2) {
        sh_error(TR(".: 파일 이름이 필요합니다", ".: filename argument required"));
        return 2;
    }
    char *path = strchr(argv[1], '/') ? xstrdup(argv[1]) : find_in_path(argv[1]);
    if (!path && access(argv[1], R_OK) == 0) path = xstrdup(argv[1]);
    int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (fd < 0) {
        sh_error("%s: %s", argv[1], errno_text(path ? errno : ENOENT));
        free(path);
        if (!sh.interactive) sh_exit(1);
        return 1;
    }
    int moved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    close(fd);
    fd = moved;
    struct params saved = params;
    bool new_params = argc > 2;
    if (new_params) {
        params.v = NULL;
        params.n = 0;
        params_set(argv + 2, argc - 2);
    }
    struct str saved_text = cmd_text;
    memset(&cmd_text, 0, sizeof cmd_text);
    input_push_fd(fd, path, false);
    func_depth++;           /* `return` is allowed in a sourced file */
    int st = exec_input();
    func_depth--;
    input_pop();
    str_free(&cmd_text);
    cmd_text = saved_text;
    close(fd);
    if (skip_kind == SKIP_RETURN) {
        skip_kind = SKIP_NONE;
        st = sh.status;
    }
    if (new_params) {
        params_free(&params);
        params = saved;
    }
    free(path);
    return st;
}

static int b_exec(int argc, char **argv)
{
    if (argc < 2) return 0;
    char *path = find_in_path(argv[1]);
    if (!path) {
        sh_error(TR("exec: %s: 찾을 수 없습니다", "exec: %s: not found"), argv[1]);
        if (!sh.interactive) sh_exit(127);
        return 127;
    }
    fflush(stdout);
    signals_child();
    char **env = var_environ();
    execve(path, argv + 1, env);
    int e = errno;
    sh_error("exec: %s: %s", argv[1], errno_text(e));
    free(path);
    if (!sh.interactive) sh_exit(126);
    signals_init();
    return 126;
}

static int b_trap(int argc, char **argv)
{
    if (argc == 1 || (argc == 2 && strcmp(argv[1], "-p") == 0)) {
        if (exit_trap) printf("trap -- '%s' EXIT\n", exit_trap);
        for (int s = 1; s < NSIG; s++)
            if (trap_cmd[s]) printf("trap -- '%s' %s\n", trap_cmd[s], sig_name(s));
        return 0;
    }
    if (strcmp(argv[1], "-l") == 0) {
        for (int s = 1; s < 32; s++) printf("%2d) SIG%s\n", s, sig_name(s));
        return 0;
    }
    int i = 1;
    if (strcmp(argv[i], "--") == 0) i++;
    const char *action = argv[i];
    bool reset = false;
    long num;
    /* "trap N ..." where the first word is a signal number resets */
    if (parse_int(action, &num)) reset = true;
    else i++;
    if (strcmp(action, "-") == 0) reset = true;
    int st = 0;
    for (; i < argc; i++) {
        int s = sig_number(argv[i]);
        if (s < 0) {
            sh_error(TR("trap: %s: 알 수 없는 신호입니다", "trap: %s: invalid signal"), argv[i]);
            st = 1;
            continue;
        }
        if (s == 0) {
            free(exit_trap);
            exit_trap = reset ? NULL : xstrdup(action);
            continue;
        }
        if (s == SIGKILL || s == SIGSTOP) {
            sh_error(TR("trap: %s: 이 신호는 가로챌 수 없습니다", "trap: %s: cannot be trapped"), argv[i]);
            st = 1;
            continue;
        }
        free(trap_cmd[s]);
        trap_cmd[s] = reset ? NULL : xstrdup(action);
        if (reset) default_disposition(s);
        else if (!*action) set_handler(s, SIG_IGN);
        else set_handler(s, on_signal);
    }
    return st;
}

/* ---- jobs ---- */

static int b_wait(int argc, char **argv)
{
    if (argc == 1) return jobs_wait_all();
    int st = 0;
    for (int i = 1; i < argc; i++) {
        bool found;
        st = jobs_wait_spec(argv[i], &found);
        if (!found) {
            /* a process that is not a job (already reaped, or not ours) */
            pid_t pid = (pid_t)atoi(argv[i]);
            int w;
            if (argv[i][0] != '%' && pid > 0 && waitpid(pid, &w, 0) == pid) st = status_of(w);
            else st = 127;
        }
    }
    return st;
}

static int b_jobs(int argc, char **argv)
{
    bool l = false, p = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-l") == 0) l = true;
        else if (strcmp(argv[i], "-p") == 0) p = true;
        else return usage_error("jobs");
    }
    if (i < argc) {
        for (; i < argc; i++) jobs_print(l, p, argv[i]);
    } else {
        jobs_print(l, p, NULL);
    }
    return 0;
}

static int b_fg(int argc, char **argv)
{
    struct job *j = job_find(argc > 1 ? argv[1] : NULL, false);
    if (!j) return 1;
    return strcmp(argv[0], "fg") == 0 ? job_fg(j) : job_bg(j);
}

static int b_kill(int argc, char **argv)
{
    int sig = SIGTERM;
    int i = 1;
    if (argc < 2) return usage_error("kill");
    if (strcmp(argv[1], "-l") == 0 || strcmp(argv[1], "-L") == 0) {
        if (argc > 2) {
            long n;
            if (parse_int(argv[2], &n)) {
                printf("%s\n", sig_name(n > 128 ? (int)n - 128 : (int)n));
                return 0;
            }
            int s = sig_number(argv[2]);
            if (s < 0) return 1;
            printf("%d\n", s);
            return 0;
        }
        for (int s = 1; s < 32; s++) printf("%s%c", sig_name(s), s % 8 == 0 || s == 31 ? '\n' : ' ');
        return 0;
    }
    if (strcmp(argv[1], "-s") == 0 || strcmp(argv[1], "-n") == 0) {
        if (argc < 3) return usage_error("kill");
        sig = sig_number(argv[2]);
        i = 3;
    } else if (argv[1][0] == '-' && argv[1][1] && strcmp(argv[1], "--") != 0) {
        sig = sig_number(argv[1] + 1);
        i = 2;
    } else if (strcmp(argv[1], "--") == 0) {
        i = 2;
    }
    if (sig < 0) {
        sh_error(TR("kill: 알 수 없는 신호입니다", "kill: invalid signal"));
        return 1;
    }
    if (i >= argc) return usage_error("kill");
    int st = 0;
    for (; i < argc; i++) {
        if (argv[i][0] == '%') {
            struct job *j = job_find(argv[i], false);
            if (!j) { st = 1; continue; }
            if (job_kill(j, sig) < 0) {
                sh_error("kill: %s: %s", argv[i], errno_text(errno));
                st = 1;
            }
            continue;
        }
        long pid;
        if (!parse_int(argv[i], &pid)) {
            sh_error(TR("kill: %s: 프로세스 번호나 %%작업이 필요합니다", "kill: %s: arguments must be process or job IDs"),
                     argv[i]);
            st = 1;
            continue;
        }
        if (kill((pid_t)pid, sig) < 0) {
            sh_error("kill: (%ld): %s", pid, errno_text(errno));
            st = 1;
        }
    }
    return st;
}

/* ---- read ---- */

static int b_read(int argc, char **argv)
{
    bool raw = false;
    const char *prompt = NULL;
    double timeout = -1;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (strcmp(argv[i], "--") == 0) { i++; break; }
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'r') raw = true;
            else if (*o == 'p' || *o == 't') {
                const char *v = o[1] ? o + 1 : (i + 1 < argc ? argv[++i] : NULL);
                if (!v) return usage_error("read");
                if (*o == 'p') prompt = v;
                else timeout = strtod(v, NULL);
                break;
            } else {
                return usage_error("read");
            }
        }
    }
    if (prompt && isatty(0)) {
        fputs(prompt, stderr);
        fflush(stderr);
    }
    struct str line = { 0 };
    struct str flags = { 0 };     /* 'q' for a backslash-quoted byte */
    bool eof = false;
    long deadline_ms = -1;
    if (timeout >= 0) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        deadline_ms = now.tv_sec * 1000 + now.tv_nsec / 1000000 + (long)(timeout * 1000);
    }
    for (;;) {
        if (deadline_ms >= 0) {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            long left = deadline_ms - (now.tv_sec * 1000 + now.tv_nsec / 1000000);
            struct pollfd p = { 0, POLLIN, 0 };
            if (left < 0 || poll(&p, 1, (int)left) == 0) {
                str_free(&line);
                str_free(&flags);
                return 142;     /* like a SIGALRM */
            }
        }
        char c;
        ssize_t r = read(0, &c, 1);
        if (r < 0 && errno == EINTR) {
            if (any_pending) {
                str_free(&line);
                str_free(&flags);
                for (int s = 1; s < NSIG; s++)
                    if (pending_sigs[s]) return 128 + s;
                return 130;
            }
            continue;
        }
        if (r <= 0) { eof = true; break; }
        if (c == '\n') break;
        if (c == '\\' && !raw) {
            char d;
            r = read(0, &d, 1);
            if (r <= 0) { eof = true; break; }
            if (d == '\n') continue;
            str_putc(&line, d);
            str_putc(&flags, 'q');
            continue;
        }
        str_putc(&line, c);
        str_putc(&flags, 'l');
    }
    const char *ifs = var_get("IFS");
    if (!ifs) ifs = " \t\n";
    int nvars = argc - i;
    char *reply_name[] = { (char *)"REPLY" };
    char **names = nvars ? argv + i : reply_name;
    if (!nvars) nvars = 1;
    for (int k = 0; k < nvars; k++) {
        if (!valid_name(names[k])) {
            sh_error(TR("read: '%s'는 올바른 이름이 아닙니다", "read: '%s': not a valid identifier"), names[k]);
            str_free(&line);
            str_free(&flags);
            return 2;
        }
    }
    str_cstr(&line);
    str_cstr(&flags);
    size_t pos = 0, len = line.len;
    #define IS_IFS(k) (flags.s[k] != 'q' && strchr(ifs, line.s[k]) && *ifs)
    #define IS_WS(k) (IS_IFS(k) && (line.s[k] == ' ' || line.s[k] == '\t' || line.s[k] == '\n'))
    if (argc - i == 0) {
        /* REPLY gets the line as is (IFS whitespace not stripped) */
        var_set("REPLY", line.s, 0);
    } else {
        while (pos < len && IS_WS(pos)) pos++;
        for (int k = 0; k < nvars; k++) {
            struct str v = { 0 };
            if (k == nvars - 1) {
                /* the rest of the line, minus trailing IFS whitespace */
                size_t end = len;
                while (end > pos && IS_WS(end - 1)) end--;
                str_putn(&v, line.s + pos, end - pos);
                pos = len;
            } else {
                while (pos < len && !IS_IFS(pos)) str_putc(&v, line.s[pos++]);
                while (pos < len && IS_WS(pos)) pos++;
                if (pos < len && IS_IFS(pos)) {
                    pos++;
                    while (pos < len && IS_WS(pos)) pos++;
                }
            }
            var_set(names[k], str_cstr(&v), 0);
            str_free(&v);
        }
    }
    #undef IS_IFS
    #undef IS_WS
    str_free(&line);
    str_free(&flags);
    return eof ? 1 : 0;
}

/* ---- getopts ---- */

static int getopts_offset;      /* position inside a group like -abc */

static int b_getopts(int argc, char **argv)
{
    if (argc < 3) return usage_error("getopts");
    const char *optstring = argv[1];
    const char *name = argv[2];
    char **args = argc > 3 ? argv + 3 : params.v;
    int nargs = argc > 3 ? argc - 3 : params.n;
    long optind = 1;
    const char *oi = var_get("OPTIND");
    if (!oi || !parse_int(oi, &optind) || optind < 1) optind = 1;
    static long last_optind = -1;
    if (optind != last_optind) getopts_offset = 0;
    bool silent = optstring[0] == ':';
    if (silent) optstring++;
    char buf[32];

    if (optind > nargs || getopts_offset == 0) {
        if (optind > nargs) goto end;
        const char *a = args[optind - 1];
        if (a[0] != '-' || !a[1]) goto end;
        if (strcmp(a, "--") == 0) { optind++; goto end; }
        getopts_offset = 1;
    }
    const char *a = args[optind - 1];
    char c = a[getopts_offset++];
    bool last_in_group = a[getopts_offset] == 0;
    const char *spec = strchr(optstring, c);
    var_unset("OPTARG");
    if (!spec || c == ':') {
        if (silent) {
            char s[2] = { c, 0 };
            var_set("OPTARG", s, 0);
        } else {
            sh_error(TR("%s: -%c: 알 수 없는 옵션입니다", "%s: illegal option -- %c"), sh.arg0 ? sh.arg0 : "getopts", c);
        }
        c = '?';
    } else if (spec[1] == ':') {
        if (!last_in_group) {
            var_set("OPTARG", a + getopts_offset, 0);
            last_in_group = true;
        } else if (optind < nargs) {
            var_set("OPTARG", args[optind], 0);
            optind++;
        } else {
            if (silent) {
                char s[2] = { c, 0 };
                var_set("OPTARG", s, 0);
                c = ':';
            } else {
                sh_error(TR("%s: -%c: 값이 필요합니다", "%s: option requires an argument -- %c"),
                         sh.arg0 ? sh.arg0 : "getopts", c);
                c = '?';
            }
        }
    }
    if (last_in_group) {
        optind++;
        getopts_offset = 0;
    }
    char s[2] = { c, 0 };
    var_set(name, s, 0);
    snprintf(buf, sizeof buf, "%ld", optind);
    var_set("OPTIND", buf, 0);
    last_optind = optind;
    return 0;
end:
    getopts_offset = 0;
    var_set(name, "?", 0);
    snprintf(buf, sizeof buf, "%ld", optind);
    var_set("OPTIND", buf, 0);
    last_optind = optind;
    return 1;
}

/* ---- type, command ---- */

static int describe(const char *name, bool verbose, bool path_only)
{
    if (!path_only && func_get(name)) {
        if (verbose) printf(TR("%s: 함수입니다\n", "%s is a function\n"), name);
        else printf("%s\n", name);
        return 0;
    }
    static const char *const kws[] = { "if", "then", "else", "elif", "fi", "do", "done", "case", "esac",
                                        "while", "until", "for", "in", "{", "}", "!", NULL };
    for (int i = 0; kws[i] && !path_only; i++) {
        if (strcmp(kws[i], name) == 0) {
            if (verbose) printf(TR("%s: 예약어입니다\n", "%s is a shell keyword\n"), name);
            else printf("%s\n", name);
            return 0;
        }
    }
    const struct builtin *b = builtin_find(name);
    if (b && !path_only) {
        if (verbose)
            printf(b->special ? TR("%s: 셸 특수 내장 명령입니다\n", "%s is a special shell builtin\n")
                              : TR("%s: 셸 내장 명령입니다\n", "%s is a shell builtin\n"), name);
        else printf("%s\n", name);
        return 0;
    }
    char *p = find_in_path(name);
    if (p && (strchr(name, '/') == NULL || access(p, X_OK) == 0)) {
        if (verbose) printf(TR("%s: %s\n", "%s is %s\n"), name, p);
        else printf("%s\n", p);
        free(p);
        return 0;
    }
    free(p);
    if (verbose) sh_error(TR("%s: 찾을 수 없습니다", "%s: not found"), name);
    return 1;
}

static int b_type(int argc, char **argv)
{
    int st = 0;
    for (int i = 1; i < argc; i++)
        if (describe(argv[i], true, false)) st = 1;
    return st;
}

static int b_command(int argc, char **argv)
{
    int i = 1;
    bool v = false, V = false;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-v") == 0) v = true;
        else if (strcmp(argv[i], "-V") == 0) V = true;
        else if (strcmp(argv[i], "-p") == 0) ;
        else if (strcmp(argv[i], "--") == 0) { i++; break; }
        else break;
    }
    if (i >= argc) return 0;
    if (v || V) {
        int st = 0;
        for (; i < argc; i++)
            if (describe(argv[i], V, false)) st = 1;
        return st;
    }
    /* run, skipping functions */
    const struct builtin *b = builtin_find(argv[i]);
    if (b) return builtin_run(b, argc - i, argv + i);
    char *path = find_in_path(argv[i]);
    if (!path) {
        sh_error(TR("%s: 명령을 찾을 수 없습니다", "%s: command not found"), argv[i]);
        return 127;
    }
    pid_t pid = fork_child(false);
    if (pid == 0) {
        execve(path, argv + i, var_environ());
        sh_error("%s: %s", argv[i], errno_text(errno));
        _exit(126);
    }
    free(path);
    int w;
    while (waitpid(pid, &w, 0) < 0 && errno == EINTR) { }
    return status_of(w);
}

/* ---- misc ---- */

static int b_umask(int argc, char **argv)
{
    bool symbolic = argc > 1 && strcmp(argv[1], "-S") == 0;
    int i = symbolic ? 2 : 1;
    mode_t old = umask(0);
    umask(old);
    if (i >= argc) {
        if (symbolic) {
            mode_t m = ~old & 0777;
            printf("u=%s%s%s,g=%s%s%s,o=%s%s%s\n", m & 0400 ? "r" : "", m & 0200 ? "w" : "", m & 0100 ? "x" : "",
                   m & 040 ? "r" : "", m & 020 ? "w" : "", m & 010 ? "x" : "", m & 04 ? "r" : "",
                   m & 02 ? "w" : "", m & 01 ? "x" : "");
        } else {
            printf("%04o\n", (unsigned)old);
        }
        return 0;
    }
    char *end;
    long m = strtol(argv[i], &end, 8);
    if (*end || m < 0 || m > 0777) {
        sh_error(TR("umask: %s: 8진수 숫자가 필요합니다", "umask: %s: octal number expected"), argv[i]);
        return 1;
    }
    umask((mode_t)m);
    return 0;
}

static int b_times(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct tms t;
    times(&t);
    long hz = sysconf(_SC_CLK_TCK);
    printf("%ldm%.3fs %ldm%.3fs\n%ldm%.3fs %ldm%.3fs\n",
           (long)(t.tms_utime / hz / 60), (double)(t.tms_utime % (hz * 60)) / hz,
           (long)(t.tms_stime / hz / 60), (double)(t.tms_stime % (hz * 60)) / hz,
           (long)(t.tms_cutime / hz / 60), (double)(t.tms_cutime % (hz * 60)) / hz,
           (long)(t.tms_cstime / hz / 60), (double)(t.tms_cstime % (hz * 60)) / hz);
    return 0;
}

static int b_ulimit(int argc, char **argv)
{
    int res = RLIMIT_FSIZE;
    const char *val = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-') {
            switch (a[1]) {
            case 'a': {
                struct { char c; int r; const char *ko, *en; } all[] = {
                    { 'c', RLIMIT_CORE, "코어 파일 크기 (블록)", "core file size (blocks)" },
                    { 'd', RLIMIT_DATA, "데이터 크기 (KB)", "data seg size (kb)" },
                    { 'f', RLIMIT_FSIZE, "파일 크기 (블록)", "file size (blocks)" },
                    { 'n', RLIMIT_NOFILE, "열린 파일 수", "open files" },
                    { 's', RLIMIT_STACK, "스택 크기 (KB)", "stack size (kb)" },
                    { 'u', RLIMIT_NPROC, "프로세스 수", "max user processes" },
                    { 'v', RLIMIT_AS, "가상 메모리 (KB)", "virtual memory (kb)" },
                };
                for (size_t k = 0; k < sizeof all / sizeof all[0]; k++) {
                    struct rlimit rl;
                    getrlimit(all[k].r, &rl);
                    printf("-%c: %-26s ", all[k].c, TR(all[k].ko, all[k].en));
                    if (rl.rlim_cur == RLIM_INFINITY) printf("unlimited\n");
                    else printf("%llu\n", (unsigned long long)rl.rlim_cur);
                }
                return 0;
            }
            case 'c': res = RLIMIT_CORE; break;
            case 'd': res = RLIMIT_DATA; break;
            case 'f': res = RLIMIT_FSIZE; break;
            case 'n': res = RLIMIT_NOFILE; break;
            case 's': res = RLIMIT_STACK; break;
            case 'u': res = RLIMIT_NPROC; break;
            case 'v': res = RLIMIT_AS; break;
            case 'H': case 'S': break;
            default: return usage_error("ulimit");
            }
        } else {
            val = a;
        }
    }
    struct rlimit rl;
    getrlimit(res, &rl);
    if (!val) {
        if (rl.rlim_cur == RLIM_INFINITY) printf("unlimited\n");
        else printf("%llu\n", (unsigned long long)rl.rlim_cur);
        return 0;
    }
    rl.rlim_cur = strcmp(val, "unlimited") == 0 ? RLIM_INFINITY : strtoull(val, NULL, 10);
    if (rl.rlim_cur > rl.rlim_max && rl.rlim_max != RLIM_INFINITY) rl.rlim_max = rl.rlim_cur;
    if (setrlimit(res, &rl) < 0) {
        sh_error("ulimit: %s", errno_text(errno));
        return 1;
    }
    return 0;
}

static int b_history(int argc, char **argv)
{
    long n = -1;
    if (argc > 1 && !parse_int(argv[1], &n)) return usage_error("history");
    history_print((int)n);
    return 0;
}

static int b_hash(int argc, char **argv) { (void)argc; (void)argv; return 0; }

static int b_help(int argc, char **argv);

/* The table, sorted by name for help. */
static const struct builtin table[] = {
    { ".", b_dot, true, ". 파일 [인자...]",
      "파일을 읽어 지금 셸에서 실행합니다. 인자를 주면 그동안 $1...이 됩니다.",
      "Read and run commands from a file in the current shell." },
    { ":", b_colon, true, ":", "아무것도 하지 않고 성공합니다.", "Do nothing, successfully." },
    { "[", b_test, false, "[ 식 ]", "test와 같습니다. 마지막 인자는 ]여야 합니다.",
      "Same as test; the last argument must be ]." },
    { "bg", b_fg, false, "bg [%작업]", "멈춘 작업을 배경에서 계속 실행합니다.", "Resume a stopped job in the background." },
    { "break", b_break, true, "break [n]", "반복문을 빠져나갑니다. n을 주면 n겹을 빠져나갑니다.",
      "Leave the innermost (or nth) loop." },
    { "cd", b_cd, false, "cd [-L|-P] [디렉터리|-]",
      "현재 디렉터리를 바꿉니다. 인자가 없으면 HOME으로, -는 바로 전 디렉터리로 갑니다.",
      "Change the current directory; - goes back to the previous one." },
    { "command", b_command, false, "command [-v|-V] 이름 [인자...]",
      "함수를 건너뛰고 명령을 실행합니다. -v는 무엇이 실행될지 보여 줍니다.",
      "Run a command, skipping functions; -v shows what would run." },
    { "continue", b_break, true, "continue [n]", "반복문의 다음 차례로 넘어갑니다.",
      "Go on to the next iteration of a loop." },
    { "echo", b_echo, false, "echo [-n] [-e] [글...]",
      "글을 출력합니다. -n은 줄바꿈을 빼고, -e는 \\n 같은 기호를 풀어 씁니다.",
      "Print arguments; -n omits the newline, -e interprets escapes." },
    { "eval", b_eval, true, "eval [글...]", "인자를 이어 붙여 명령으로 실행합니다.",
      "Join the arguments and run them as a command." },
    { "exec", b_exec, true, "exec [명령 [인자...]]",
      "셸을 명령으로 바꿉니다. 명령 없이 쓰면 방향 바꾸기를 셸에 계속 적용합니다.",
      "Replace the shell with a command, or make redirections permanent." },
    { "exit", b_exit, true, "exit [n]", "셸을 끝냅니다. 종료 상태는 n이나 마지막 명령의 상태입니다.",
      "Leave the shell with status n." },
    { "export", b_export, true, "export [-n] [이름[=값]...]",
      "변수를 환경 변수로 내보내 자식 프로세스가 볼 수 있게 합니다. -p나 인자 없이 쓰면 목록을 보여 줍니다.",
      "Export variables to the environment of commands." },
    { "false", b_false, false, "false", "실패(상태 1)를 돌려줍니다.", "Return failure." },
    { "fg", b_fg, false, "fg [%작업]", "작업을 앞으로 가져와 터미널을 넘겨줍니다.",
      "Bring a job to the foreground." },
    { "getopts", b_getopts, false, "getopts 옵션문자열 변수 [인자...]",
      "스크립트의 옵션을 하나씩 읽습니다. OPTIND와 OPTARG를 씁니다.",
      "Parse options, one per call, using OPTIND and OPTARG." },
    { "hash", b_hash, false, "hash", "dsh는 명령 위치를 매번 찾으므로 아무것도 하지 않습니다.",
      "Does nothing: dsh looks commands up each time." },
    { "help", b_help, false, "help [이름]", "내장 명령의 목록이나 도움말을 보여 줍니다.",
      "List builtins, or show help for one." },
    { "history", b_history, false, "history [n]", "입력한 명령 기록을 보여 줍니다.",
      "Show the command history." },
    { "jobs", b_jobs, false, "jobs [-l|-p] [%작업...]", "작업 목록을 보여 줍니다.", "List jobs." },
    { "kill", b_kill, false, "kill [-s 신호 | -신호] 프로세스|%작업... 또는 kill -l",
      "프로세스나 작업에 신호를 보냅니다. 기본은 TERM입니다.", "Send a signal (TERM by default)." },
    { "local", b_local, false, "local 이름[=값]...", "함수 안에서만 쓰는 변수를 만듭니다.",
      "Make variables local to the current function." },
    { "printf", b_printf, false, "printf 형식 [인자...]", "형식에 맞춰 출력합니다 (%s %d %x %b ...).",
      "Print formatted output." },
    { "pwd", b_pwd, false, "pwd [-P]", "현재 디렉터리를 보여 줍니다.", "Print the current directory." },
    { "read", b_read, false, "read [-r] [-p 안내] [-t 초] [이름...]",
      "한 줄을 읽어 IFS로 나눠 변수에 넣습니다. 이름이 없으면 REPLY에 넣습니다.",
      "Read a line and split it into variables (REPLY by default)." },
    { "readonly", b_export, true, "readonly [이름[=값]...]", "변수를 읽기 전용으로 만듭니다.",
      "Make variables read-only." },
    { "return", b_return, true, "return [n]", "함수나 . 스크립트에서 돌아갑니다.",
      "Return from a function or a sourced file." },
    { "set", b_set, true, "set [-eufxCmnav] [-o 이름] [--] [인자...]",
      "셸 옵션을 바꾸거나 $1...을 새로 정합니다. 인자 없이 쓰면 변수를 모두 보여 줍니다.",
      "Set shell options or the positional parameters." },
    { "shift", b_shift, true, "shift [n]", "$1...을 n칸 앞으로 당깁니다.",
      "Shift the positional parameters." },
    { "test", b_test, false, "test 식",
      "조건을 검사합니다: -f 파일, -d 디렉터리, -z 글, 글 = 글, 수 -lt 수, ! 식, 식 -a 식 ...",
      "Evaluate a conditional expression." },
    { "times", b_times, true, "times", "셸과 자식들이 쓴 CPU 시간을 보여 줍니다.",
      "Show CPU times used." },
    { "trap", b_trap, true, "trap [명령] 신호... | trap -l | trap",
      "신호를 받으면 실행할 명령을 정합니다. 명령이 -면 원래대로, ''면 무시합니다. EXIT는 셸이 끝날 때입니다.",
      "Run a command when a signal arrives (EXIT: on exit)." },
    { "true", b_colon, false, "true", "성공(상태 0)을 돌려줍니다.", "Return success." },
    { "type", b_type, false, "type 이름...", "이름이 함수인지, 내장 명령인지, 어느 파일인지 알려 줍니다.",
      "Tell what a name would run." },
    { "ulimit", b_ulimit, false, "ulimit [-a|-cdfnsuv] [값]", "자원 한도를 보거나 바꿉니다.",
      "Show or set resource limits." },
    { "umask", b_umask, false, "umask [-S] [8진수]", "새 파일의 기본 권한에서 뺄 비트를 정합니다.",
      "Show or set the file creation mask." },
    { "unset", b_unset, true, "unset [-f|-v] 이름...", "변수나 함수를 지웁니다.", "Remove variables or functions." },
    { "wait", b_wait, false, "wait [%작업|pid...]", "배경 작업이 끝나기를 기다립니다.",
      "Wait for background jobs." },
    { "도움말", b_help, false, "도움말 [이름]", "help와 같습니다.", "Same as help." },
};

static int b_help(int argc, char **argv)
{
    int n = (int)(sizeof table / sizeof table[0]);
    if (argc > 1) {
        int st = 0;
        for (int i = 1; i < argc; i++) {
            const struct builtin *b = builtin_find(argv[i]);
            if (!b) {
                sh_error(TR("help: %s: 그런 내장 명령이 없습니다. 바깥 명령은 '%s --help'를 써 보세요.",
                            "help: %s: no such builtin; try '%s --help' for other commands."),
                         argv[i], argv[i]);
                st = 1;
                continue;
            }
            printf(TR("사용법: %s\n  %s\n", "usage: %s\n  %s\n"), b->usage, TR(b->help_ko, b->help_en));
        }
        return st;
    }
    printf(TR("dsh, 디토 셸. 천세준이 설계한 Ditto OS의 기본 셸입니다.\n"
              "내장 명령 (자세한 설명: help 이름 또는 도움말 이름):\n\n",
              "dsh, the Ditto shell (Ditto OS, designed by 천세준).\n"
              "Builtins (details: help NAME):\n\n"));
    for (int i = 0; i < n; i++) {
        const struct builtin *b = &table[i];
        const char *h = TR(b->help_ko, b->help_en);
        /* first sentence only */
        const char *dot = strstr(h, ". ");
        int len = dot ? (int)(dot - h + 1) : (int)strlen(h);
        printf("  %-10s %.*s\n", b->name, len, h);
    }
    printf(TR("\n줄 편집: ←→ 이동, ↑↓ 기록, Tab 완성, Ctrl-A/E 처음/끝, Ctrl-U/K 지우기, Ctrl-R 기록 찾기.\n",
              "\nEditing: arrows move and recall history, Tab completes, Ctrl-A/E, Ctrl-U/K, Ctrl-R searches.\n"));
    return 0;
}

const struct builtin *builtin_table(int *n)
{
    *n = (int)(sizeof table / sizeof table[0]);
    return table;
}

/* Run a builtin; NAME --help shows its help, except where --help is an
 * ordinary argument (echo --help prints it). */
int builtin_run(const struct builtin *b, int argc, char **argv)
{
    static const char *const literal[] = { "echo", "printf", "test", "[", ":", "true", "false", "eval", NULL };
    if (want_help(argc, argv)) {
        bool lit = false;
        for (int i = 0; literal[i]; i++)
            if (strcmp(b->name, literal[i]) == 0) lit = true;
        if (!lit) {
            char *hv[] = { (char *)"help", argv[0], NULL };
            return b_help(2, hv);
        }
    }
    return b->fn(argc, argv);
}

const struct builtin *builtin_find(const char *name)
{
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (strcmp(table[i].name, name) == 0) return &table[i];
    return NULL;
}

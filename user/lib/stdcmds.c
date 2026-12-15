/*
 * stdcmds.c: echo, printf and test, shared by dsh (as builtins) and
 * ditto-cmd (as /bin/echo, /bin/printf, /bin/test and /bin/[).
 *
 * One implementation means the shell's builtin and the program that
 * find -exec or env runs behave the same, down to the messages.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "stdcmds.h"

#define TR(ko, en) (stdcmd_korean() ? (ko) : (en))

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

int stdcmd_echo(int argc, char **argv)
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
        stdcmd_error(TR("printf: %s: 숫자가 아닙니다", "printf: %s: invalid number"), s);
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
        stdcmd_error(TR("printf: %s: 숫자가 아닙니다", "printf: %s: invalid number"), s);
        printf_status = 1;
    }
    return v;
}

int stdcmd_printf(int argc, char **argv)
{
    int ai = 1;
    if (strcmp(argv[1], "--") == 0) ai++;
    if (ai >= argc) {
        stdcmd_error(TR("printf: 형식이 없습니다", "printf: missing format"));
        return 2;
    }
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
                stdcmd_error(TR("printf: %%%c: 알 수 없는 형식입니다", "printf: %%%c: invalid conversion"), conv ? conv : '?');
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
        stdcmd_error(TR("test: %s: 정수가 필요합니다", "test: %s: integer expression expected"), s);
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
        stdcmd_error(TR("test: 인자가 모자랍니다", "test: argument expected"));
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
            stdcmd_error(TR("test: ')'가 없습니다", "test: missing ')'"));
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

int stdcmd_test(int argc, char **argv)
{
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    if (strcmp(name, "[") == 0) {
        if (strcmp(argv[argc - 1], "]") != 0) {
            stdcmd_error(TR("[: ']'가 없습니다", "[: missing ']'"));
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
        stdcmd_error(TR("test: %s: 예상하지 못한 인자입니다", "test: %s: unexpected argument"), argv[t.pos]);
        t.err = true;
    }
    return t.err ? 2 : !v;
}

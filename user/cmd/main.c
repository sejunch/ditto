/*
 * main.c: pick the command by name, and the helpers every command uses.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdarg.h>
#include <unistd.h>
#include <wchar.h>

#include "cmd.h"
#include "../lib/stdcmds.h"

const char *prog = "ditto-cmd";
static const struct command *current;

static const struct command *const tables[] = { files_commands, text_commands, sys_commands, util_commands, net_commands, sound_commands, hw_commands, diag_commands,
                                                appimage_commands };

static const struct command *find(const char *name)
{
    for (size_t t = 0; t < sizeof tables / sizeof tables[0]; t++)
        for (const struct command *c = tables[t]; c->name; c++)
            if (strcmp(c->name, name) == 0) return c;
    return NULL;
}

/* ---- messages ---- */

const char *err_text(int e) { return lang_is_korean() ? ko_strerror(e) : strerror(e); }

static void vwarn(const char *fmt, va_list ap, int e)
{
    fflush(stdout);
    fprintf(stderr, "%s: ", prog);
    vfprintf(stderr, fmt, ap);
    if (e >= 0) fprintf(stderr, ": %s", err_text(e));
    fputc('\n', stderr);
}

void warnx(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vwarn(fmt, ap, -1);
    va_end(ap);
}

void warne(const char *fmt, ...)
{
    int e = errno;
    va_list ap;
    va_start(ap, fmt);
    vwarn(fmt, ap, e);
    va_end(ap);
}

void diex(int status, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vwarn(fmt, ap, -1);
    va_end(ap);
    exit(status);
}

void diee(int status, const char *fmt, ...)
{
    int e = errno;
    va_list ap;
    va_start(ap, fmt);
    vwarn(fmt, ap, e);
    va_end(ap);
    exit(status);
}

/* ---- help ---- */

static void show_help(const struct command *c, FILE *f)
{
    fprintf(f, TR("사용법: %s %s\n", "usage: %s %s\n"), c->name, c->usage);
    const char *h = TR(c->help_ko, c->help_en);
    if (h && *h) fprintf(f, "%s\n", h);
}

void usage(void)
{
    fflush(stdout);
    if (current) fprintf(stderr, TR("사용법: %s %s\n", "usage: %s %s\n"), current->name, current->usage);
    fprintf(stderr, TR("자세한 설명: %s --help\n", "more: %s --help\n"), prog);
    exit(2);
}

/* ---- options ---- */

void opts_init(struct opts *o, int argc, char **argv, const char *spec)
{
    memset(o, 0, sizeof *o);
    o->argc = argc;
    o->argv = argv;
    o->spec = spec;
    o->ind = 1;
}

int next_opt(struct opts *o)
{
    o->val = NULL;
    if (o->pos == 0) {
        if (o->ind >= o->argc) return -1;
        const char *a = o->argv[o->ind];
        if (a[0] != '-' || a[1] == 0) return -1;
        if (strcmp(a, "--") == 0) {
            o->ind++;
            return -1;
        }
        if (o->numeric_ok && a[1] >= '0' && a[1] <= '9') {
            o->val = a + 1;
            o->ind++;
            return '#';
        }
        o->pos = 1;
    }
    const char *a = o->argv[o->ind];
    char c = a[o->pos++];
    const char *s = strchr(o->spec, c);
    if (!s || c == ':') {
        if (c == '-') {
            warnx(TR("알 수 없는 옵션입니다: %s", "unknown option: %s"), a);
        } else {
            warnx(TR("알 수 없는 옵션입니다: -%c", "unknown option: -%c"), c);
        }
        o->pos = 0;
        o->ind++;
        return '?';
    }
    if (s[1] == ':' && s[2] == ':') {
        /* optional value, only when attached: -i or -iREPL */
        o->val = a[o->pos] ? a + o->pos : NULL;
        o->pos = 0;
        o->ind++;
        return c;
    }
    if (s[1] == ':') {
        if (a[o->pos]) {
            o->val = a + o->pos;
        } else if (o->ind + 1 < o->argc) {
            o->val = o->argv[++o->ind];
        } else {
            warnx(TR("-%c 뒤에 값이 필요합니다", "option -%c needs a value"), c);
            o->pos = 0;
            o->ind++;
            return '?';
        }
        o->pos = 0;
        o->ind++;
        return c;
    }
    if (!a[o->pos]) {
        o->pos = 0;
        o->ind++;
    }
    return c;
}

/* ---- numbers, files, text ---- */

long parse_long(const char *s, const char *what)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end) diex(2, TR("%s: 올바른 숫자가 아닙니다: %s", "%s: not a valid number: %s"), what, s);
    return v;
}

void human_size(char *buf, size_t n, unsigned long long bytes)
{
    static const char units[] = "BKMGTPE";
    double v = (double)bytes;
    int u = 0;
    while (v >= 1024 && u < 6) {
        v /= 1024;
        u++;
    }
    if (u == 0) snprintf(buf, n, "%llu", bytes);
    else if (v < 10) snprintf(buf, n, "%.1f%c", v, units[u]);
    else snprintf(buf, n, "%.0f%c", v, units[u]);
}

FILE *open_input(const char *path)
{
    if (strcmp(path, "-") == 0) return stdin;
    FILE *f = fopen(path, "re");
    if (!f) warne("%s", path);
    return f;
}

void close_input(FILE *f)
{
    if (f && f != stdin) fclose(f);
}

int text_width(const char *s)
{
    int w = 0;
    mbstate_t st;
    memset(&st, 0, sizeof st);
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        /* decode UTF-8 by hand: the C locale may be byte-based */
        unsigned cp = *p;
        int len = 1;
        if (cp >= 0xf0 && p[1] && p[2] && p[3]) { cp = (cp & 7) << 18 | (p[1] & 63) << 12 | (p[2] & 63) << 6 | (p[3] & 63); len = 4; }
        else if (cp >= 0xe0 && p[1] && p[2]) { cp = (cp & 15) << 12 | (p[1] & 63) << 6 | (p[2] & 63); len = 3; }
        else if (cp >= 0xc0 && p[1]) { cp = (cp & 31) << 6 | (p[1] & 63); len = 2; }
        p += len;
        if (cp >= 0xac00 && cp <= 0xd7a3) { w += 2; continue; }
        if (cp >= 0x1100 && cp <= 0x115f) { w += 2; continue; }
        if (cp >= 0x3130 && cp <= 0x318f) { w += 2; continue; }
        int cw = wcwidth((wchar_t)cp);
        w += cw < 0 ? 1 : cw;
    }
    return w;
}

char *read_line(FILE *f, size_t *len)
{
    static char *buf;
    static size_t cap;
    ssize_t n = getline(&buf, &cap, f);
    if (n < 0) return NULL;
    if (len) *len = (size_t)n;
    return buf;
}

/* ---- dispatch ---- */

static void list_commands(void)
{
    printf(TR("Ditto 명령어. 각 명령의 설명: 명령 --help\n\n",
              "Ditto commands.  For each: COMMAND --help\n\n"));
    for (size_t t = 0; t < sizeof tables / sizeof tables[0]; t++) {
        for (const struct command *c = tables[t]; c->name; c++) {
            const char *h = TR(c->help_ko, c->help_en);
            const char *nl = strchr(h, '\n');
            printf("  %-10s %.*s\n", c->name, nl ? (int)(nl - h) : (int)strlen(h), h);
        }
    }
}

/* Hooks for user/lib/stdcmds.c (echo, printf, test). */
bool stdcmd_korean(void) { return lang_is_korean(); }

void stdcmd_error(const char *fmt, ...)
{
    fflush(stdout);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

int main(int argc, char **argv)
{
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    if (strcmp(name, "ditto-cmd") == 0) {
        if (argc < 2 || strcmp(argv[1], "--list") == 0 || strcmp(argv[1], "--help") == 0) {
            list_commands();
            return 0;
        }
        argv++;
        argc--;
        name = argv[0];
    }
    current = find(name);
    if (!current) {
        fprintf(stderr, TR("ditto-cmd: %s: 그런 명령이 없습니다\n", "ditto-cmd: %s: no such command\n"), name);
        return 127;
    }
    prog = current->name;
    /* "test --help" is a string test and "echo --help" prints it, as in the shell */
    bool plain = strcmp(prog, "test") == 0 || strcmp(prog, "echo") == 0;
    if (!plain && argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "--도움말") == 0)) {
        show_help(current, stdout);
        return 0;
    }
    int st = current->main(argc, argv);
    if (fflush(stdout) == EOF && errno != EPIPE) {
        warne(TR("쓰기 오류", "write error"));
        return 1;
    }
    return st;
}

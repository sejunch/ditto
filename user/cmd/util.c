/*
 * util.c: the small commands scripts expect as programs as well as
 * shell builtins: echo, printf, test and [, pwd, and xargs.
 *
 * echo, printf and test share their code with dsh (user/lib/stdcmds.c),
 * so "find -exec test -d {} \;" behaves like "test -d" typed at the
 * prompt.
 *
 * SPDX-License-Identifier: MIT
 */
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cmd.h"
#include "../lib/stdcmds.h"

static int echo_main(int argc, char **argv) { return stdcmd_echo(argc, argv); }

static int printf_main(int argc, char **argv)
{
    if (argc < 2) usage();
    return stdcmd_printf(argc, argv);
}

static int test_main(int argc, char **argv) { return stdcmd_test(argc, argv); }

/* ---- pwd ---- */

/* $PWD names the current directory if it is absolute, has no . or ..
 * parts, and is the same file as ".". */
static bool pwd_env_ok(const char *pwd)
{
    if (!pwd || pwd[0] != '/') return false;
    for (const char *s = pwd; *s; s++) {
        if (*s != '/') continue;
        if (s[1] == '.' && (s[2] == '/' || !s[2])) return false;
        if (s[1] == '.' && s[2] == '.' && (s[3] == '/' || !s[3])) return false;
    }
    struct stat a, b;
    return stat(pwd, &a) == 0 && stat(".", &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

static int pwd_main(int argc, char **argv)
{
    bool logical = false;
    struct opts o;
    opts_init(&o, argc, argv, "LP");
    for (int c; (c = next_opt(&o)) != -1;) {
        if (c == 'L') logical = true;
        else if (c == 'P') logical = false;
        else usage();
    }
    const char *pwd = getenv("PWD");
    if (logical && pwd_env_ok(pwd)) {
        puts(pwd);
        return 0;
    }
    char buf[PATH_MAX];
    if (!getcwd(buf, sizeof buf)) diee(1, TR("현재 디렉터리를 알 수 없습니다", "can't get the current directory"));
    puts(buf);
    return 0;
}

/* ---- xargs ---- */

struct xa {
    char **cmd;         /* the command and its fixed arguments */
    int ncmd;
    char **args;        /* arguments read so far for the next run */
    int nargs, cap;
    size_t bytes;       /* their total size, with the command's */
    size_t cmd_bytes;
    long max_args, max_lines, max_bytes;
    long lines;         /* input lines in this batch (for -L) */
    const char *repl;   /* -I */
    bool trace, no_empty, ran, prompt;
    int status;
    bool stop;
};

static int run_command(struct xa *x, char **av)
{
    if (x->trace || x->prompt) {
        for (int i = 0; av[i]; i++) fprintf(stderr, i ? " %s" : "%s", av[i]);
        if (x->prompt) {
            fputs(TR("?...", "?..."), stderr);
            FILE *tty = fopen("/dev/tty", "re");
            char ans[16] = "";
            if (!tty || !fgets(ans, sizeof ans, tty)) ans[0] = 0;
            if (tty) fclose(tty);
            /* 예, 네, ㅇ, y */
            if (!(ans[0] == 'y' || ans[0] == 'Y' || strncmp(ans, "예", 3) == 0 || strncmp(ans, "네", 3) == 0 ||
                  strncmp(ans, "ㅇ", 3) == 0))
                return 0;
        } else {
            fputc('\n', stderr);
        }
    }
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) diee(1, "fork");
    if (pid == 0) {
        /* the command must not eat the rest of our input */
        int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) dup2(fd, 0);
        execvp(av[0], av);
        int e = errno;
        warne("%s", av[0]);
        _exit(e == ENOENT ? 127 : 126);
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) diee(1, "waitpid");
    if (WIFSIGNALED(st)) {
        warnx(TR("%s: 시그널 %d(으)로 끝났습니다", "%s: terminated by signal %d"), av[0], WTERMSIG(st));
        x->stop = true;
        return 125;
    }
    int code = WEXITSTATUS(st);
    if (code == 255) {
        warnx(TR("%s: 255로 끝나서 멈춥니다", "%s: exited with status 255; aborting"), av[0]);
        x->stop = true;
        return 124;
    }
    if (code == 126 || code == 127) {
        x->stop = true;
        return code;
    }
    return code ? 123 : 0;
}

static void flush_batch(struct xa *x, bool final)
{
    if (x->nargs == 0 && (x->no_empty || x->ran || !final)) return;
    char **av = malloc((size_t)(x->ncmd + x->nargs + 1) * sizeof *av);
    int n = 0;
    for (int i = 0; i < x->ncmd; i++) av[n++] = x->cmd[i];
    for (int i = 0; i < x->nargs; i++) av[n++] = x->args[i];
    av[n] = NULL;
    int r = run_command(x, av);
    if (r > x->status || (r && !x->status)) x->status = r;
    x->ran = true;
    for (int i = 0; i < x->nargs; i++) free(x->args[i]);
    free(av);
    x->nargs = 0;
    x->bytes = x->cmd_bytes;
    x->lines = 0;
}

/* -I: run once per input line, with REPL replaced in each argument. */
static void run_replace(struct xa *x, const char *item)
{
    char **av = malloc((size_t)(x->ncmd + 1) * sizeof *av);
    size_t rl = strlen(x->repl);
    for (int i = 0; i < x->ncmd; i++) {
        const char *a = x->cmd[i];
        size_t cap = strlen(a) + 1, n = 0;
        char *out = malloc(cap);
        while (*a) {
            if (rl && strncmp(a, x->repl, rl) == 0) {
                size_t il = strlen(item);
                out = realloc(out, cap += il);
                memcpy(out + n, item, il);
                n += il;
                a += rl;
            } else {
                out[n++] = *a++;
            }
        }
        out[n] = 0;
        av[i] = out;
    }
    av[x->ncmd] = NULL;
    int r = run_command(x, av);
    if (r > x->status || (r && !x->status)) x->status = r;
    x->ran = true;
    for (int i = 0; i < x->ncmd; i++) free(av[i]);
    free(av);
}

static void add_arg(struct xa *x, const char *s, size_t len, bool line_end)
{
    if (x->repl) {
        run_replace(x, s);
        return;
    }
    if (x->nargs && x->bytes + len + 1 > (size_t)x->max_bytes) flush_batch(x, false);
    if (x->nargs == x->cap) {
        x->cap = x->cap ? x->cap * 2 : 64;
        x->args = realloc(x->args, (size_t)x->cap * sizeof *x->args);
    }
    x->args[x->nargs++] = strndup(s, len);
    x->bytes += len + 1;
    if (x->max_args && x->nargs >= x->max_args) flush_batch(x, false);
    (void)line_end;
}

static int xargs_main(int argc, char **argv)
{
    struct xa x = { 0 };
    x.max_bytes = 128 * 1024;
    int delim = -1;     /* -1: blanks and quotes; else that byte */
    const char *arg_file = NULL;
    struct opts o;
    opts_init(&o, argc, argv, "0d:n:L:I:i::rts:pa:x");
    for (int c; (c = next_opt(&o)) != -1;) {
        switch (c) {
        case '0': delim = 0; break;
        case 'd': {
            const char *v = o.val;
            if (v[0] == '\\' && v[1] == 'n') delim = '\n';
            else if (v[0] == '\\' && v[1] == 't') delim = '\t';
            else if (v[0] == '\\' && v[1] == '0') delim = 0;
            else delim = (unsigned char)v[0];
            break;
        }
        case 'n': x.max_args = parse_long(o.val, "-n"); if (x.max_args < 1) usage(); break;
        case 'L': x.max_lines = parse_long(o.val, "-L"); if (x.max_lines < 1) usage(); break;
        case 'I': x.repl = o.val; break;
        case 'i': x.repl = o.val && *o.val ? o.val : "{}"; break;
        case 'r': x.no_empty = true; break;
        case 't': x.trace = true; break;
        case 'p': x.prompt = true; break;
        case 's': x.max_bytes = parse_long(o.val, "-s"); if (x.max_bytes < 1) usage(); break;
        case 'a': arg_file = o.val; break;
        case 'x': break;
        default: usage();
        }
    }
    static char *echo_cmd[] = { (char *)"echo", NULL };
    if (o.ind < argc) {
        x.cmd = argv + o.ind;
        x.ncmd = argc - o.ind;
    } else {
        x.cmd = echo_cmd;
        x.ncmd = 1;
    }
    for (int i = 0; i < x.ncmd; i++) x.cmd_bytes += strlen(x.cmd[i]) + 1;
    x.bytes = x.cmd_bytes;
    if (x.repl) delim = delim < 0 ? '\n' : delim;   /* -I takes whole lines */

    FILE *in = stdin;
    if (arg_file && !(in = open_input(arg_file))) return 1;

    /* read items */
    size_t cap = 256, n = 0;
    char *item = malloc(cap);
    int quote = 0;
    bool have = false;      /* an item is under way (even an empty quoted one) */
    int ch;
    while (!x.stop && (ch = getc(in)) != EOF) {
        if (n + 2 >= cap) item = realloc(item, cap *= 2);
        if (delim >= 0) {
            if (ch == delim) {
                item[n] = 0;
                if (!(x.repl && n == 0 && delim == '\n')) add_arg(&x, item, n, true);
                n = 0;
                if (x.max_lines && ++x.lines >= x.max_lines) flush_batch(&x, false);
            } else {
                item[n++] = (char)ch;
            }
            continue;
        }
        /* blanks separate; '' "" and \ quote */
        if (quote) {
            if (ch == quote) quote = 0;
            else if (ch == '\n') diex(1, TR("따옴표가 닫히지 않았습니다", "unmatched %s quote"), quote == '"' ? "double" : "single");
            else item[n++] = (char)ch;
            continue;
        }
        if (ch == '\'' || ch == '"') {
            quote = ch;
            have = true;
        } else if (ch == '\\') {
            int nx = getc(in);
            if (nx == EOF) break;
            item[n++] = (char)nx;
            have = true;
        } else if (ch == ' ' || ch == '\t' || ch == '\n') {
            if (n || have) {
                item[n] = 0;
                add_arg(&x, item, n, ch == '\n');
                n = 0;
                have = false;
            }
            if (ch == '\n' && x.max_lines) {
                /* a line ending in a blank continues (POSIX -L) */
                if (++x.lines >= x.max_lines) flush_batch(&x, false);
            }
        } else {
            item[n++] = (char)ch;
            have = true;
        }
    }
    if (quote) diex(1, TR("따옴표가 닫히지 않았습니다", "unmatched %s quote"), quote == '"' ? "double" : "single");
    if (!x.stop && (n || have || (delim >= 0 && n))) {
        item[n] = 0;
        if (!(x.repl && n == 0)) add_arg(&x, item, n, true);
    }
    if (!x.stop && !x.repl) flush_batch(&x, true);
    free(item);
    if (in != stdin) close_input(in);
    return x.status;
}

const struct command util_commands[] = {
    { "echo", echo_main, "[-neE] [글...]",
      "글을 출력합니다.\n  -n  끝에 줄바꿈 안 함    -e  \\n \\t 같은 이스케이프 해석    -E  해석 안 함(기본)",
      "Print the arguments.\n  -n no newline  -e interpret escapes  -E don't (default)" },
    { "printf", printf_main, "형식 [인자...]",
      "형식에 맞춰 출력합니다.\n  printf '%s님 %d살\\n' 철수 20    %s %d %x %o %f %c %b %%",
      "Print arguments according to a format.\n  %s %d %i %u %x %o %e %f %g %c %b %%" },
    { "test", test_main, "식",
      "조건을 검사해서 참이면 0, 거짓이면 1로 끝납니다.\n  -e 있음  -f 파일  -d 디렉터리  -s 비어 있지 않음  -r -w -x 권한\n"
      "  -z 빈 글  -n 비지 않은 글  = !=  -eq -ne -lt -le -gt -ge  !  -a  -o  ( )",
      "Check a condition; exit 0 if true, 1 if false.\n  -e -f -d -s -r -w -x  -z -n  = !=  -eq -ne -lt -le -gt -ge  ! -a -o ( )" },
    { "[", test_main, "식 ]", "test와 같습니다. 마지막 인자는 ]여야 합니다.", "Same as test; the last argument must be ]." },
    { "pwd", pwd_main, "[-LP]",
      "현재 디렉터리를 출력합니다.\n  -L  $PWD가 맞으면 그대로(심볼릭 링크 유지)    -P  실제 경로(기본)",
      "Print the current directory.\n  -L use $PWD if it is right  -P physical path (default)" },
    { "xargs", xargs_main, "[-0rtp] [-d 구분자] [-n 개수] [-L 줄] [-I 자리] [-s 크기] [명령 [인자...]]",
      "입력에서 읽은 낱말을 인자로 붙여 명령을 실행합니다 (명령이 없으면 echo).\n"
      "  find . -name '*.c' | xargs wc -l    ls | xargs -I{} cp {} 백업/\n"
      "  -0  널 문자로 구분    -d  구분자    -n  한 번에 넘길 인자 수    -L  한 번에 넘길 줄 수\n"
      "  -I  자리 표시를 줄로 바꿔 줄마다 실행    -r  입력이 없으면 실행 안 함    -t  실행할 명령 보여 주기\n"
      "  -p  실행 전에 묻기    -a  표준 입력 대신 파일에서 읽기",
      "Build and run commands from standard input (echo by default).\n"
      "  -0 NUL separated  -d delimiter  -n args per run  -L lines per run\n"
      "  -I REPL run once per line replacing REPL  -r no run on empty input  -t trace  -p prompt  -a file" },
    { NULL, NULL, NULL, NULL, NULL },
};

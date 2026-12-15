/*
 * main.c: dsh, the Ditto shell.  Option parsing, start-up files, the
 * prompt and job control set-up.
 *
 *   dsh [-abCefimnuvx] [-o 옵션] [-l] [-c 명령 [이름 [인자...]] | -s [인자...] | 파일 [인자...]]
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "sh.h"

#define DSH_VERSION "0.1"

struct shell sh = { .tty_fd = -1 };

static void usage(FILE *f)
{
    fprintf(f, TR("사용법: dsh [-abCefimnuvx] [-o 옵션] [-l] [-c 명령 [이름 [인자...]] | -s [인자...] | 파일 [인자...]]\n"
                  "  -c 명령   명령을 실행하고 끝냅니다\n"
                  "  -i        대화형으로 실행합니다\n"
                  "  -l        로그인 셸처럼 /etc/profile과 ~/.profile을 읽습니다\n"
                  "  -s        표준 입력에서 명령을 읽습니다\n"
                  "  -e -u -x ... set의 옵션과 같습니다 (help set)\n"
                  "  --version 판 정보\n",
                  "usage: dsh [-abCefimnuvx] [-o option] [-l] [-c command [name [args...]] | -s [args...] | file [args...]]\n"
                  "  -c command  run the command and exit\n"
                  "  -i          interactive\n"
                  "  -l          login shell: read /etc/profile and ~/.profile\n"
                  "  -s          read commands from standard input\n"
                  "  -e -u -x ... same as set (help set)\n"
                  "  --version   version information\n"));
}

/* ---- the prompt ---- */

static char *hostname_short(void)
{
    char buf[256];
    if (gethostname(buf, sizeof buf) < 0) strcpy(buf, "ditto");
    buf[sizeof buf - 1] = 0;
    char *dot = strchr(buf, '.');
    if (dot) *dot = 0;
    return xstrdup(buf);
}

static const char *user_name(void)
{
    const char *u = var_get("USER");
    if (u && *u) return u;
    struct passwd *pw = getpwuid(geteuid());
    return pw ? pw->pw_name : "?";
}

/* bash-style escapes: \u \h \w \W \$ \n \t \j \? \e \[ \] \\ */
static void prompt_escapes(struct str *b, const char *ps)
{
    for (const char *p = ps; *p; p++) {
        if (*p != '\\' || !p[1]) {
            str_putc(b, *p);
            continue;
        }
        p++;
        switch (*p) {
        case 'u': str_puts(b, user_name()); break;
        case 'h': {
            char *h = hostname_short();
            str_puts(b, h);
            free(h);
            break;
        }
        case 'w':
        case 'W': {
            const char *pwd = var_get("PWD");
            char buf[PATH_MAX];
            if (!pwd || !*pwd) pwd = getcwd(buf, sizeof buf) ? buf : "?";
            const char *home = var_get("HOME");
            size_t hl = home ? strlen(home) : 0;
            if (*p == 'W') {
                if (hl > 1 && strcmp(pwd, home) == 0) str_putc(b, '~');
                else {
                    const char *slash = strrchr(pwd, '/');
                    str_puts(b, slash && slash[1] ? slash + 1 : pwd);
                }
            } else if (hl > 1 && strncmp(pwd, home, hl) == 0 && (pwd[hl] == 0 || pwd[hl] == '/')) {
                str_putc(b, '~');
                str_puts(b, pwd + hl);
            } else {
                str_puts(b, pwd);
            }
            break;
        }
        case '$': str_putc(b, geteuid() == 0 ? '#' : '$'); break;
        case 'n': str_putc(b, '\n'); break;
        case 'e': str_putc(b, '\033'); break;
        case '[': str_putc(b, '\001'); break;
        case ']': str_putc(b, '\002'); break;
        case '?': str_printf(b, "%d", sh.status); break;
        case 'j': str_printf(b, "%d", jobs_count_running()); break;
        case 't': {
            time_t now = time(NULL);
            struct tm tm;
            localtime_r(&now, &tm);
            str_printf(b, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
            break;
        }
        case '\\': str_putc(b, '\\'); break;
        default: str_putc(b, '\\'); str_putc(b, *p);
        }
    }
}

const char *prompt_string(int level)
{
    static char *last;
    const char *ps = var_get(level == 1 ? "PS1" : "PS2");
    if (!ps) ps = level == 1 ? "$ " : "> ";
    struct str b = { 0 };
    prompt_escapes(&b, ps);
    /* then parameter expansion, as POSIX asks of PS1; errors keep the raw text */
    int saved = sh.status;
    char *x = expand_one(str_cstr(&b), X_NOQUOTE);
    sh.status = saved;
    free(last);
    if (x) {
        str_free(&b);
        last = x;
    } else {
        last = str_take(&b);
    }
    /* \001 and \002 only told the editor what takes no room */
    char *w = last;
    for (char *r = last; *r; r++)
        if (*r != '\001' && *r != '\002') *w++ = *r;
    *w = 0;
    return last;
}

/* ---- start-up ---- */

static void source_file(const char *path, bool must_exist)
{
    if (!must_exist && access(path, R_OK) < 0) return;
    char *argv[] = { (char *)".", (char *)path, NULL };
    builtin_find(".")->fn(2, argv);
    skip_kind = SKIP_NONE;
}

static void job_control_init(void)
{
    int fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
    if (fd < 0) fd = isatty(2) ? fcntl(2, F_DUPFD_CLOEXEC, 10) : -1;
    else {
        int moved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
        close(fd);
        fd = moved;
    }
    if (fd < 0) {
        sh.opt_monitor = false;
        return;
    }
    /* Wait until we are in the foreground (a shell started in the
     * background stops here, as it should). */
    for (;;) {
        pid_t fg = tcgetpgrp(fd);
        if (fg < 0) {
            close(fd);
            sh.opt_monitor = false;
            return;
        }
        if (fg == getpgrp()) break;
        kill(-getpgrp(), SIGTTIN);
    }
    sh.tty_fd = fd;
    signals_init();     /* ignore SIGTTOU, SIGTSTP and SIGTTIN */
    if (getpgrp() != getpid() && setpgid(0, 0) < 0) {
        sh_warn(TR("작업 제어를 켤 수 없습니다: %s", "can't turn on job control: %s"), errno_text(errno));
        sh.opt_monitor = false;
        return;
    }
    sh.pgid = getpid();
    tcsetpgrp(fd, sh.pgid);
}

static void set_defaults(void)
{
    if (!var_get("PS1")) {
        const char *term = var_get("TERM");
        bool color = term && *term && strcmp(term, "dumb") != 0;
        var_set("PS1", color ? "\\[\\e[1;32m\\]\\u@\\h\\[\\e[0m\\]:\\[\\e[1;34m\\]\\w\\[\\e[0m\\]\\$ "
                             : "\\u@\\h:\\w\\$ ", 0);
    }
    if (!var_get("PWD")) {
        char buf[PATH_MAX];
        if (getcwd(buf, sizeof buf)) var_set("PWD", buf, V_EXPORT);
    }
}

extern char **environ;

int main(int argc, char **argv)
{
    sh.pid = getpid();
    sh.arg0 = argv[0];
    jobs_init();
    var_init(environ);

    const char *command = NULL;
    bool read_stdin = false, force_interactive = false;
    bool monitor_set = false;
    int i = 1;
    if (argv[0][0] == '-') sh.login = true;

    for (; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--help") == 0 || strcmp(a, "--도움말") == 0) {
            usage(stdout);
            return 0;
        }
        if (strcmp(a, "--version") == 0) {
            printf(TR("dsh %s, 디토 셸 (천세준이 설계한 Ditto OS)\n", "dsh %s, the Ditto shell (Ditto OS, designed by 천세준)\n"),
                   DSH_VERSION);
            return 0;
        }
        if (strcmp(a, "--login") == 0) { sh.login = true; continue; }
        if (strcmp(a, "--") == 0 || strcmp(a, "-") == 0) { i++; break; }
        if ((a[0] != '-' && a[0] != '+') || !a[1]) break;
        bool on = a[0] == '-';
        for (const char *p = a + 1; *p; p++) {
            switch (*p) {
            case 'c': command = ""; break;
            case 's': read_stdin = true; break;
            case 'i': force_interactive = on; break;
            case 'l': sh.login = true; break;
            case 'o':
                if (i + 1 >= argc) { usage(stderr); return 2; }
                {
                    char *sv[] = { (char *)"set", on ? (char *)"-o" : (char *)"+o", argv[++i], NULL };
                    if (builtin_find("set")->fn(3, sv)) return 2;
                }
                break;
            default:
                if (*p == 'm') monitor_set = true;
                if (!set_option_letter(*p, on)) {
                    sh_error(TR("-%c: 알 수 없는 옵션입니다", "-%c: invalid option"), *p);
                    usage(stderr);
                    return 2;
                }
            }
        }
    }

    if (command) {
        if (i >= argc) {
            sh_error(TR("-c: 명령이 필요합니다", "-c: option requires an argument"));
            return 2;
        }
        command = argv[i++];
        if (i < argc) sh.arg0 = argv[i++];
        params_set(argv + i, argc - i);
        set_defaults();
        int st = exec_string(command, sh.arg0);
        sh_exit(skip_kind == SKIP_RETURN ? sh.status : st);
    }

    int fd = 0;
    const char *script = NULL;
    if (!read_stdin && i < argc) {
        script = argv[i++];
        sh.arg0 = (char *)script;
        fd = open(script, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            int e = errno;
            sh_error("%s: %s", script, errno_text(e));
            return e == ENOENT ? 127 : 126;
        }
        int moved = fcntl(fd, F_DUPFD_CLOEXEC, 10);
        close(fd);
        fd = moved;
    }
    params_set(argv + i, argc - i);

    sh.interactive = force_interactive || (!script && isatty(0) && isatty(2));
    if (sh.interactive && !monitor_set) sh.opt_monitor = true;
    set_defaults();
    signals_init();
    if (sh.interactive && sh.opt_monitor) job_control_init();

    if (sh.login) {
        source_file("/etc/profile", false);
        const char *home = var_get("HOME");
        if (home) {
            struct str b = { 0 };
            str_printf(&b, "%s/.profile", home);
            source_file(str_cstr(&b), false);
            str_free(&b);
        }
    }
    if (sh.interactive) {
        const char *env = var_get("ENV");
        char *rc = NULL;
        if (env && *env) rc = expand_one(env, X_NOQUOTE);
        else {
            const char *home = var_get("HOME");
            if (home) {
                struct str b = { 0 };
                str_printf(&b, "%s/.dshrc", home);
                rc = str_take(&b);
            }
        }
        if (rc) source_file(rc, false);
        free(rc);
        history_load();
    }

    input_push_fd(fd, script, sh.interactive);
    for (;;) {
        exec_input();
        skip_kind = SKIP_NONE;
        if (!sh.interactive) break;
        struct input *in = input_current();
        if (in && !in->eof) continue;
        /* end of input on a terminal */
        if (jobs_count_running() > 0 && !sh.exiting) {
            sh.exiting = true;
            fprintf(stderr, TR("멈춘 작업이나 돌고 있는 작업이 있습니다. 한 번 더 Ctrl-D를 누르면 나갑니다.\n",
                               "There are running or stopped jobs.  Press Ctrl-D again to leave.\n"));
            in->eof = false;
            continue;
        }
        if (isatty(2)) fputs("exit\n", stderr);
        break;
    }
    sh_exit(sh.status);
}

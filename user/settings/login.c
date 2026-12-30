/*
 * login: start a user's session on the console.
 *
 *   login            as Settings says: the auto-login user (users.autologin)
 *                    without asking, else ask for a name and a password
 *   login 이름       ask for that user's password
 *   login -f 이름    root only: that user, no password
 *
 * The session: the user's groups and ids, HOME, USER, LOGNAME, SHELL and
 * the folder from /etc/passwd, then their shell as a login shell
 * ("-fish"), which reads /etc/profile.  init runs this on the console.
 *
 * SPDX-License-Identifier: MIT
 */
#include "settings.h"
#include "users.h"
#include "../lib/ulimits.h"

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static bool ask(const char *prompt, char *out, size_t len, bool echo)
{
    struct termios t, old;
    bool tty = tcgetattr(0, &old) == 0;
    if (tty && !echo) {
        t = old;
        t.c_lflag &= (tcflag_t)~ECHO;
        tcsetattr(0, TCSAFLUSH, &t);
    }
    fputs(prompt, stdout);
    fflush(stdout);
    bool ok = fgets(out, (int)len, stdin) != NULL;
    if (tty && !echo) {
        tcsetattr(0, TCSAFLUSH, &old);
        putchar('\n');
    }
    if (ok) out[strcspn(out, "\r\n")] = 0;
    return ok;
}

static void session(const struct account *a)
{
    if (getuid() == 0) apply_user_limits_for(a->name, (gid_t)a->gid);  /* as pam_limits would */
    if (initgroups(a->name, (gid_t)a->gid) < 0 && errno != EPERM) { }
    if (setgid((gid_t)a->gid) < 0 || setuid((uid_t)a->uid) < 0) {
        if (getuid() != (uid_t)a->uid) {
            fprintf(stderr, "login: %s(으)로 바꾸지 못했습니다: %s\n", a->name, strerror(errno));
            exit(1);
        }
    }
    const char *shell = a->shell[0] && access(a->shell, X_OK) == 0 ? a->shell : "/bin/sh";
    if (strcmp(shell, a->shell))
        fprintf(stderr, "login: %s 셸을 찾지 못해 /bin/sh로 들어갑니다\n", a->shell[0] ? a->shell : "(없음)");
    setenv("HOME", a->home, 1);
    setenv("USER", a->name, 1);
    setenv("LOGNAME", a->name, 1);
    setenv("SHELL", shell, 1);
    if (chdir(a->home) < 0 && chdir("/") < 0) { }
    char cwd[512];
    setenv("PWD", getcwd(cwd, sizeof cwd) ? cwd : "/", 1);
    const char *base = strrchr(shell, '/');
    base = base ? base + 1 : shell;
    char argv0[128];
    snprintf(argv0, sizeof argv0, "-%.120s", base);
    execl(shell, argv0, (char *)NULL);
    fprintf(stderr, "login: %s: %s\n", shell, strerror(errno));
    exit(127);
}

int main(int argc, char **argv)
{
    struct account a;
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        printf("사용법: login [이름 | -f 이름]\n사용자로 콘솔에 들어갑니다. 자동 로그인은 설정 > 사용자에서 정합니다.\n");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "-f")) {
        if (getuid() != 0) { fprintf(stderr, "login: -f는 root만 씁니다\n"); return 1; }
        if (!users_get(argv[2], &a)) { fprintf(stderr, "login: %s: 그런 사용자가 없습니다\n", argv[2]); return 1; }
        session(&a);
    }
    if (argc == 1) {
        char who[64];
        st_get("users.autologin", who, sizeof who);
        if (who[0] && users_get(who, &a)) session(&a);
    }
    char host[64] = "ditto";
    gethostname(host, sizeof host);
    for (int tries = 0; tries < 3; tries++) {
        char name[64], pw[256];
        if (argc == 2) snprintf(name, sizeof name, "%s", argv[1]);
        else {
            printf("\n%s 로그인: ", host);
            if (!ask("", name, sizeof name, true)) return 1;
        }
        if (!name[0]) { tries--; continue; }
        bool known = users_get(name, &a);
        bool ok;
        if (known && !a.has_password && !a.locked && users_check_password(name, "")) {
            ok = true;                              /* no password needed */
        } else {
            if (!ask("비밀번호: ", pw, sizeof pw, false)) return 1;
            ok = known && users_check_password(name, pw);
            explicit_bzero(pw, sizeof pw);
        }
        if (ok) session(&a);
        sleep(2);
        printf("로그인하지 못했습니다\n");
    }
    return 1;
}

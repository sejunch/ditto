/*
 * sudo: run a command as root, for the desktop's user.
 *
 *   sudo [-n] [-E] [-u root] 명령 [인자...]
 *   sudo -i | -s                    root's login shell / a shell
 *
 * The desktop's apps and terminal run as the user (uid 1000, see
 * rootfs/lib/ditto/linux-user), and system work (pkg install, user rename,
 * chsh for another account) needs root.  On a Linux desktop that is sudo
 * without a password for the one user; this is the same rule, for a
 * Ditto with no sudo of its own installed (`pkg install sudo` brings
 * Ubuntu's, which /etc/sudoers.d/ditto-user lets in the same way, and
 * which then comes first in PATH).
 *
 * Who may: root, uid 1000, and members of the groups sudo and wheel.
 * Nobody is asked for a password.  Once Ubuntu's sudo is installed (it then
 * owns /usr/bin/sudo), this one hands every caller but root over to it,
 * so that its rules and passwords hold even for whoever runs
 * /usr/lib/ditto/bin/sudo by name.  The
 * command gets root's HOME, USER and LOGNAME, SUDO_USER and SUDO_UID, a
 * fixed PATH, and the caller's other variables (as sudo's env_keep,
 * loosely), without the ones that change how programs load (LD_*).
 *
 * The image installs it set-user-id root (Makefile).
 *
 * SPDX-License-Identifier: MIT
 */
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../lib/ko.h"

extern char **environ;

#define TR(ko, en) (lang_is_korean() ? (ko) : (en))
#define SAFE_PATH "/usr/local/sbin:/usr/local/bin:/usr/lib/ditto/first:/usr/sbin:/usr/bin:/sbin:/bin:/usr/lib/ditto/bin"

static bool in_group(const char *name)
{
    struct group *g = getgrnam(name);
    if (!g) return false;
    if (getgid() == g->gr_gid) return true;
    gid_t list[64];
    int n = getgroups(64, list);
    for (int i = 0; i < n; i++)
        if (list[i] == g->gr_gid) return true;
    return false;
}

static void usage(void)
{
    fprintf(stderr, "%s", TR("쓰는 법: sudo [-n] [-E] [-u root] 명령 [인자...] | sudo -i | sudo -s\n",
                             "usage: sudo [-n] [-E] [-u root] COMMAND [ARG...] | sudo -i | sudo -s\n"));
    exit(1);
}

int main(int argc, char **argv)
{
    uid_t me = getuid();
    bool login = false, shell = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        else if (!strcmp(argv[i], "-n") || !strcmp(argv[i], "-E") || !strcmp(argv[i], "-H")) {}
        else if (!strcmp(argv[i], "-i")) login = true;
        else if (!strcmp(argv[i], "-s")) shell = true;
        else if (!strcmp(argv[i], "-u") && i + 1 < argc) {
            i++;
            if (strcmp(argv[i], "root") && strcmp(argv[i], "0")) {
                fprintf(stderr, "%s", TR("sudo: root로만 됩니다\n", "sudo: only root is supported\n"));
                return 1;
            }
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            printf("%s", TR("sudo: 명령을 관리자(root)로 실행합니다. 데스크톱 사용자(uid 1000)와 sudo·wheel 그룹은 "
                            "암호 없이 됩니다.\n  sudo 명령 [인자...]   sudo -i (관리자의 로그인 셸)   sudo -s (셸)\n",
                            "sudo: run a command as root (the desktop user, uid 1000, and the sudo and wheel "
                            "groups, without a password)\n  sudo COMMAND [ARG...]   sudo -i (root's login shell)   sudo -s\n"));
            return 0;
        } else {
            usage();
        }
    }
    /* Ubuntu's sudo, when a package installed it, decides for everyone but root */
    if (me != 0) {
        char real[4096], self[4096];
        if (realpath("/usr/bin/sudo", real) && realpath("/proc/self/exe", self) && strcmp(real, self) &&
            access(real, X_OK) == 0) {
            argv[0] = "sudo";
            execv("/usr/bin/sudo", argv);
        }
    }
    if (i >= argc && !login && !shell) usage();
    if (me != 0 && me != 1000 && !in_group("sudo") && !in_group("wheel")) {
        struct passwd *pw = getpwuid(me);
        fprintf(stderr, TR("sudo: %s는 관리자 권한을 쓸 수 없습니다\n", "sudo: %s may not run commands as root\n"),
                pw ? pw->pw_name : "?");
        return 1;
    }
    struct passwd *caller = getpwuid(me);
    char who[64], num[16];
    snprintf(who, sizeof who, "%s", caller ? caller->pw_name : "?");
    snprintf(num, sizeof num, "%u", (unsigned)me);
    if (setgid(0) < 0 || setgroups(0, NULL) < 0 || setuid(0) < 0) {
        fprintf(stderr, TR("sudo: 관리자가 될 수 없습니다 (%s). sudo가 set-user-id root로 깔려 있어야 합니다\n",
                           "sudo: cannot become root (%s); sudo must be installed set-user-id root\n"),
                ko_strerror(errno));
        return 1;
    }
    struct passwd *root = getpwuid(0);
    /* what changes how programs load stays out */
    for (char **e = environ; e && *e;) {
        if (!strncmp(*e, "LD_", 3)) {
            char name[128];
            snprintf(name, sizeof name, "%.*s", (int)strcspn(*e, "="), *e);
            unsetenv(name);
        } else {
            e++;
        }
    }
    const char *home = root && root->pw_dir[0] ? root->pw_dir : "/root";
    setenv("HOME", home, 1);
    setenv("USER", "root", 1);
    setenv("LOGNAME", "root", 1);
    setenv("SUDO_USER", who, 1);
    setenv("SUDO_UID", num, 1);
    setenv("PATH", SAFE_PATH, 1);
    if (login || shell) {
        const char *sh = root && root->pw_shell[0] && access(root->pw_shell, X_OK) == 0 ? root->pw_shell : "/bin/sh";
        setenv("SHELL", sh, 1);
        if (login && chdir(home) < 0) {}
        char argv0[64];
        const char *b = strrchr(sh, '/');
        snprintf(argv0, sizeof argv0, "%s%s", login ? "-" : "", b ? b + 1 : sh);
        if (i < argc) {
            /* sudo -s cmd...: the shell runs it */
            size_t len = 1;
            for (int k = i; k < argc; k++) len += strlen(argv[k]) + 1;
            char *cmd = calloc(1, len);
            for (int k = i; k < argc; k++) {
                strcat(cmd, argv[k]);
                if (k + 1 < argc) strcat(cmd, " ");
            }
            execl(sh, argv0, "-c", cmd, (char *)NULL);
        } else {
            execl(sh, argv0, (char *)NULL);
        }
        fprintf(stderr, "sudo: %s: %s\n", sh, ko_strerror(errno));
        return 127;
    }
    execvp(argv[i], argv + i);
    fprintf(stderr, "sudo: %s: %s\n", argv[i], ko_strerror(errno));
    return errno == ENOENT ? 127 : 126;
}

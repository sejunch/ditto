/*
 * landlock: Linux's unprivileged file system sandbox, ABI 1, as pacman's
 * download sandbox and others use it.
 *
 * The ABI probe and the argument checks Linux makes; reading, writing,
 * listing, making and removing allowed only beneath the rules' directories
 * of every layer that handles them; O_PATH, stat and the like untouched;
 * no file linked or renamed into another directory (EXDEV); execve
 * needing EXECUTE and READ_FILE; layers stacking up to 16; children and
 * execve keeping the domain; pipes reopened through /proc/self/fd
 * untouched; no mounts from inside; no looking into a process outside
 * the domain; pacman 7's download sandbox as libalpm sets it up.  Every
 * restriction happens in a child, for good.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "sbx.h"
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define TOP "/tmp/landlock"
#define ALL_FS ((1ull << 13) - 1)

static int status_of(pid_t p)
{
    int st = -1;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 200 + WTERMSIG(st);
}

static int in_child(int (*fn)(void))
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) _exit(fn());
    return status_of(p);
}

static void put(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        if (write(fd, s, strlen(s)) < 0) { /* the test that reads it fails */ }
        close(fd);
    }
}

static void rm_tree(const char *path)
{
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            char sub[600];
            snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
            struct stat st;
            if (!lstat(sub, &st) && S_ISDIR(st.st_mode)) rm_tree(sub);
            else unlink(sub);
        }
        closedir(d);
    }
    rmdir(path);
}

static void copy(const char *from, const char *to)
{
    int in = open(from, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    char buf[4096];
    ssize_t n;
    while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, (size_t)n) != n) break;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
}

/* Run as LANDLOCK_PROBE=path: exit with the errno opening it gives. */
__attribute__((constructor)) static void probe(void)
{
    const char *p = getenv("LANDLOCK_PROBE");
    if (!p) return;
    int fd = open(p, O_RDONLY);
    _exit(fd < 0 ? errno : 0);
}

/* run this program again (it is static) as the probe of path */
static int probe_exec(const char *exe, const char *path)
{
    pid_t p = fork();
    if (p == 0) {
        char env[128];
        snprintf(env, sizeof env, "LANDLOCK_PROBE=%s", path);
        char *argv[] = { "landlock", NULL }, *envp[] = { env, NULL };
        execve(exe, argv, envp);
        _exit(errno == EACCES ? 151 : 150);
    }
    return status_of(p);
}

/* /tmp/landlock/{a,b}, each with a file, made fresh for each test */
static void tree(void)
{
    rm_tree(TOP);
    mkdir(TOP, 0755);
    mkdir(TOP "/a", 0755);
    mkdir(TOP "/b", 0755);
    put(TOP "/a/f", "a");
    put(TOP "/b/g", "b");
}

static int ruleset(uint64_t handled)
{
    struct landlock_ruleset_attr a = { handled };
    return (int)sbx_ll_create(&a, sizeof a, 0);
}

static int rule(int rs, const char *path, uint64_t access)
{
    int fd = open(path, O_PATH | O_CLOEXEC);
    if (fd < 0) return -1;
    struct landlock_path_beneath_attr r = { access, fd };
    int e = (int)sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &r, 0);
    close(fd);
    return e;
}

static int enforce(int rs)
{
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return -1;
    int e = (int)sbx_ll_restrict(rs, 0);
    close(rs);
    return e;
}

/* open(2)'s errno, or 0 */
static int open_err(const char *path, int flags)
{
    int fd = open(path, flags, 0644);
    if (fd < 0) return errno;
    close(fd);
    return 0;
}

/* ---- the system calls ---- */

T(abi_version_and_ruleset_checks)
{
    CHECK_EQ(sbx_ll_create(NULL, 0, LANDLOCK_CREATE_RULESET_VERSION), 1);
    struct landlock_ruleset_attr a = { LANDLOCK_ACCESS_FS_READ_FILE };
    CHECK_ERR(sbx_ll_create(&a, sizeof a, LANDLOCK_CREATE_RULESET_VERSION), EINVAL);
    CHECK_ERR(sbx_ll_create(NULL, 0, 2), EINVAL);
    CHECK_ERR(sbx_ll_create(NULL, sizeof a, 0), EFAULT);
    CHECK_ERR(sbx_ll_create(&a, 4, 0), EINVAL);
    struct landlock_ruleset_attr none = { 0 };
    CHECK_ERR(sbx_ll_create(&none, sizeof none, 0), ENOMSG);
    struct landlock_ruleset_attr refer = { LANDLOCK_ACCESS_FS_REFER };
    CHECK_ERR(sbx_ll_create(&refer, sizeof refer, 0), EINVAL);
    /* a newer program's larger struct: fine while the rest is zero */
    uint64_t big[3] = { LANDLOCK_ACCESS_FS_READ_FILE, 0, 0 };
    int fd = (int)sbx_ll_create(big, sizeof big, 0);
    CHECK(fd >= 0);
    CHECK_EQ(fcntl(fd, F_GETFD) & FD_CLOEXEC, FD_CLOEXEC);
    char link[64], buf[64];
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link, buf, sizeof buf - 1);
    CHECK(n > 0);
    if (n > 0) {
        buf[n] = 0;
        CHECK(strcmp(buf, "anon_inode:[landlock-ruleset]") == 0);
    }
    close(fd);
    big[2] = 1;
    CHECK_ERR(sbx_ll_create(big, sizeof big, 0), E2BIG);
}

T(rule_checks)
{
    tree();
    int rs = ruleset(LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR);
    CHECK(rs >= 0);
    int dir = open(TOP "/a", O_PATH);
    int file = open(TOP "/a/f", O_RDONLY);
    struct landlock_path_beneath_attr r = { LANDLOCK_ACCESS_FS_READ_FILE, dir };
    CHECK_EQ(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &r, 0), 0);
    CHECK_ERR(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &r, 1), EINVAL);
    CHECK_ERR(sbx_ll_add(rs, 2, &r, 0), EINVAL);
    CHECK_ERR(sbx_ll_add(-1, LANDLOCK_RULE_PATH_BENEATH, &r, 0), EBADF);
    CHECK_ERR(sbx_ll_add(file, LANDLOCK_RULE_PATH_BENEATH, &r, 0), EBADFD);
    CHECK_ERR(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, NULL, 0), EFAULT);
    struct landlock_path_beneath_attr empty = { 0, dir };
    CHECK_ERR(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &empty, 0), ENOMSG);
    struct landlock_path_beneath_attr unhandled = { LANDLOCK_ACCESS_FS_WRITE_FILE, dir };
    CHECK_ERR(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &unhandled, 0), EINVAL);
    struct landlock_path_beneath_attr nofd = { LANDLOCK_ACCESS_FS_READ_FILE, -1 };
    CHECK_ERR(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &nofd, 0), EBADF);
    int p[2];
    CHECK_EQ(pipe(p), 0);
    struct landlock_path_beneath_attr pipe_rule = { LANDLOCK_ACCESS_FS_READ_FILE, p[0] };
    CHECK_ERR(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &pipe_rule, 0), EBADFD);
    struct landlock_path_beneath_attr self = { LANDLOCK_ACCESS_FS_READ_FILE, rs };
    CHECK_ERR(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &self, 0), EBADFD);
    /* a file takes only the rights that make sense for one */
    struct landlock_path_beneath_attr on_file = { LANDLOCK_ACCESS_FS_READ_DIR, file };
    CHECK_ERR(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &on_file, 0), EINVAL);
    on_file.allowed_access = LANDLOCK_ACCESS_FS_READ_FILE;
    CHECK_EQ(sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &on_file, 0), 0);
    close(p[0]), close(p[1]), close(dir), close(file), close(rs);
}

static int restrict_needs_nnp(void)
{
    int rs = ruleset(LANDLOCK_ACCESS_FS_READ_FILE);
    if (rs < 0) return 1;
    if (sbx_ll_restrict(rs, 1) != -1 || errno != EINVAL) return 2;
    if (setgid(1000) || setuid(1000)) return 3;
    errno = 0;
    if (sbx_ll_restrict(rs, 0) != -1 || errno != EPERM) return 4;
    if (sbx_ll_restrict(-1, 0) != -1 || errno != EPERM) return 5;     /* EPERM comes first */
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return 6;
    if (sbx_ll_restrict(0, 0) != -1 || errno != EBADFD) return 7;    /* not a ruleset */
    if (sbx_ll_restrict(rs, 0)) return 8;
    return 0;
}

T(restrict_self_needs_no_new_privs)
{
    CHECK_EQ(in_child(restrict_needs_nnp), 0);
}

/* ---- what a domain allows ---- */

static int read_beneath(void)
{
    int rs = ruleset(LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR | LANDLOCK_ACCESS_FS_WRITE_FILE);
    if (rs < 0 || rule(rs, TOP "/a", LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR)) return 1;
    if (enforce(rs)) return 2;
    if (open_err(TOP "/a/f", O_RDONLY)) return 3;
    if (open_err(TOP "/b/g", O_RDONLY) != EACCES) return 4;
    if (open_err(TOP "/a/f", O_WRONLY) != EACCES) return 5;
    if (open_err(TOP "/a/f", O_RDWR) != EACCES) return 6;
    if (open_err(TOP "/a", O_RDONLY | O_DIRECTORY)) return 7;
    if (open_err(TOP "/b", O_RDONLY | O_DIRECTORY) != EACCES) return 8;
    if (open_err("/etc/passwd", O_RDONLY) != EACCES) return 9;
    /* not restricted in ABI 1 */
    if (open_err(TOP "/b/g", O_PATH)) return 10;
    struct stat st;
    if (stat(TOP "/b/g", &st) || chmod(TOP "/b/g", 0600) || access(TOP "/b/g", R_OK)) return 11;
    if (chdir(TOP "/b") || chdir("/")) return 12;
    /* rights no layer handles stay allowed */
    if (mkdir(TOP "/b/new", 0755)) return 13;
    return 0;
}

T(access_only_beneath_the_rules)
{
    tree();
    CHECK_EQ(in_child(read_beneath), 0);
}

static int make_and_remove(void)
{
    uint64_t h = LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_SYM |
                 LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_REMOVE_FILE |
                 LANDLOCK_ACCESS_FS_REMOVE_DIR;
    int rs = ruleset(h);
    if (rs < 0 || rule(rs, TOP "/a", LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_REMOVE_FILE)) return 1;
    if (enforce(rs)) return 2;
    if (open_err(TOP "/a/new", O_WRONLY | O_CREAT)) return 3;
    if (open_err(TOP "/b/new", O_WRONLY | O_CREAT) != EACCES) return 4;
    if (access(TOP "/b/new", F_OK) == 0) return 5;
    /* an existing file opens: no name is made */
    if (open_err(TOP "/b/g", O_WRONLY | O_CREAT)) return 6;
    errno = 0;
    if (mkdir(TOP "/a/d", 0755) != -1 || errno != EACCES) return 7;
    if (symlink("f", TOP "/a/l") != -1 || errno != EACCES) return 8;
    if (mkfifo(TOP "/a/p", 0644) != -1 || errno != EACCES) return 9;
    if (mknod(TOP "/a/r", S_IFREG | 0644, 0)) return 10;
    if (unlink(TOP "/a/new")) return 11;
    if (unlink(TOP "/b/g") != -1 || errno != EACCES) return 12;
    if (rmdir(TOP "/b") != -1 || errno != EACCES) return 13;
    return 0;
}

T(making_and_removing_names)
{
    tree();
    CHECK_EQ(in_child(make_and_remove), 0);
}

static int no_reparenting(void)
{
    uint64_t h = LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_REMOVE_FILE;
    int rs = ruleset(h);
    if (rs < 0 || rule(rs, TOP, h)) return 1;
    if (enforce(rs)) return 2;
    if (rename(TOP "/a/f", TOP "/a/f2")) return 3;                  /* the same directory */
    if (link(TOP "/a/f2", TOP "/a/f3")) return 4;
    errno = 0;
    if (rename(TOP "/a/f2", TOP "/b/f") != -1 || errno != EXDEV) return 5;
    if (link(TOP "/a/f2", TOP "/b/h") != -1 || errno != EXDEV) return 6;
    if (access(TOP "/b/f", F_OK) == 0 || access(TOP "/b/h", F_OK) == 0) return 7;
    return 0;
}

static int reparent_denied(void)
{
    /* where making the name is denied anyway, the answer is EACCES */
    uint64_t h = LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_REMOVE_FILE;
    int rs = ruleset(h);
    if (rs < 0 || rule(rs, TOP "/a", h)) return 1;
    if (enforce(rs)) return 2;
    errno = 0;
    if (rename(TOP "/a/f", TOP "/b/f") != -1 || errno != EACCES) return 3;
    if (rename(TOP "/b/g", TOP "/b/g2") != -1 || errno != EACCES) return 4;
    return 0;
}

T(nothing_moves_to_another_directory)
{
    tree();
    CHECK_EQ(in_child(no_reparenting), 0);
    tree();
    CHECK_EQ(in_child(reparent_denied), 0);
}

static int layers(void)
{
    uint64_t r = LANDLOCK_ACCESS_FS_READ_FILE;
    int a = ruleset(r), b = ruleset(r);
    if (a < 0 || b < 0 || rule(a, TOP, r) || rule(b, TOP "/a", r)) return 1;
    if (enforce(a)) return 2;
    if (open_err(TOP "/b/g", O_RDONLY)) return 3;
    if (enforce(b)) return 4;
    if (open_err(TOP "/a/f", O_RDONLY)) return 5;
    if (open_err(TOP "/b/g", O_RDONLY) != EACCES) return 6;
    /* a later layer can only take away: this one allows everything it handles */
    int c = ruleset(r);
    if (c < 0 || rule(c, "/", r) || enforce(c)) return 7;
    if (open_err(TOP "/b/g", O_RDONLY) != EACCES) return 8;
    /* 16 layers at most */
    for (int i = 3; i < 16; i++) {
        int d = ruleset(LANDLOCK_ACCESS_FS_MAKE_FIFO);
        if (d < 0 || enforce(d)) return 9;
    }
    int e = ruleset(LANDLOCK_ACCESS_FS_MAKE_FIFO);
    errno = 0;
    if (e < 0 || enforce(e) != -1 || errno != E2BIG) return 10;
    return 0;
}

T(layers_stack)
{
    tree();
    CHECK_EQ(in_child(layers), 0);
}

/* the test program itself: static, in one directory */
static char exe[256], exe_dir[256];

static void find_exe(void)
{
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[n > 0 ? n : 0] = 0;
    strcpy(exe_dir, exe);
    char *s = strrchr(exe_dir, '/');
    if (s && s != exe_dir) *s = 0;
}

static int kept(void)
{
    int rs = ruleset(LANDLOCK_ACCESS_FS_READ_FILE);
    if (rs < 0 || rule(rs, TOP "/a", LANDLOCK_ACCESS_FS_READ_FILE) || rule(rs, exe_dir, LANDLOCK_ACCESS_FS_READ_FILE))
        return 1;
    if (enforce(rs)) return 2;
    pid_t p = fork();
    if (p == 0) _exit(open_err(TOP "/b/g", O_RDONLY) == EACCES ? 0 : 1);
    if (status_of(p)) return 3;
    /* execve keeps it (the program runs: EXECUTE is not handled) */
    if (probe_exec(exe, TOP "/a/f") != 0) return 4;
    if (probe_exec(exe, TOP "/b/g") != EACCES) return 5;
    return 0;
}

T(children_and_execve_keep_the_domain)
{
    tree();
    find_exe();
    CHECK_EQ(in_child(kept), 0);
}

static int execute(void)
{
    /* the program and its directory: READ_FILE and EXECUTE */
    uint64_t h = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_FILE;
    int rs = ruleset(h);
    if (rs < 0 || rule(rs, "/", LANDLOCK_ACCESS_FS_READ_FILE) || rule(rs, exe_dir, h)) return 1;
    if (enforce(rs)) return 2;
    if (probe_exec(exe, "/") != 0) return 3;
    /* the same program elsewhere: not executable */
    if (probe_exec(TOP "/prog", "/") != 151) return 4;
    /* nor through /proc/self/fd */
    int fd = open(TOP "/prog", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 5;
    char path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    if (probe_exec(path, "/") != 151) return 6;
    return 0;
}

static int read_needed_to_execute(void)
{
    uint64_t h = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_FILE;
    int rs = ruleset(h);
    if (rs < 0 || rule(rs, "/", LANDLOCK_ACCESS_FS_EXECUTE)) return 1;
    if (enforce(rs)) return 2;
    if (probe_exec(exe, "/") != 151) return 3;
    return 0;
}

T(execve_needs_execute_and_read)
{
    tree();
    find_exe();
    copy(exe, TOP "/prog");
    CHECK_EQ(in_child(execute), 0);
    CHECK_EQ(in_child(read_needed_to_execute), 0);
}

static int pipes_untouched(void)
{
    int p[2];
    if (pipe(p)) return 1;
    int rs = ruleset(LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE);
    if (rs < 0 || enforce(rs)) return 2;
    char path[64];
    snprintf(path, sizeof path, "/proc/self/fd/%d", p[1]);
    int w = open(path, O_WRONLY);
    if (w < 0) return 3;
    if (write(w, "x", 1) != 1) return 4;
    char c;
    if (read(p[0], &c, 1) != 1 || c != 'x') return 5;
    /* the files themselves are not */
    if (open_err("/etc/passwd", O_RDONLY) != EACCES) return 6;
    return 0;
}

T(pipes_are_outside_the_hierarchy)
{
    CHECK_EQ(in_child(pipes_untouched), 0);
}

static int no_mounts(void)
{
    mkdir(TOP "/m", 0755);
    if (mount("none", TOP "/m", "tmpfs", 0, NULL)) return 1;
    int rs = ruleset(LANDLOCK_ACCESS_FS_MAKE_FIFO);
    if (rs < 0 || enforce(rs)) return 2;
    errno = 0;
    if (mount("none", TOP "/a", "tmpfs", 0, NULL) != -1 || errno != EPERM) return 3;
    if (umount2(TOP "/m", MNT_DETACH) != -1 || errno != EPERM) return 4;
    if (mount(NULL, TOP "/m", NULL, MS_REMOUNT | MS_RDONLY, NULL) != -1 || errno != EPERM) return 5;
    if (mount(TOP "/a", TOP "/b", NULL, MS_BIND, NULL) != -1 || errno != EPERM) return 6;
    /* chroot is not refused */
    if (chroot(TOP "/a")) return 7;
    return 0;
}

T(no_mounts_from_inside)
{
    tree();
    if (unshare(CLONE_NEWNS) == 0) {
        CHECK_EQ(in_child(no_mounts), 0);
    } else {
        CHECK(!"unshare(CLONE_NEWNS)");
    }
    umount2(TOP "/m", MNT_DETACH);
}

static int no_peeking_out(void)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/environ", (int)getppid());
    int rs = ruleset(LANDLOCK_ACCESS_FS_MAKE_FIFO);
    if (rs < 0) return 1;
    if (open_err(path, O_RDONLY)) return 2;
    if (enforce(rs)) return 3;
    /* a process outside its domain: not looked into */
    if (open_err(path, O_RDONLY) != EACCES) return 4;
    /* its own, and its children's, still */
    if (open_err("/proc/self/environ", O_RDONLY)) return 5;
    int up[2];
    if (pipe(up)) return 6;
    pid_t c = fork();
    if (c == 0) { char x; close(up[1]); if (read(up[0], &x, 1) < 0) { } _exit(0); }
    snprintf(path, sizeof path, "/proc/%d/environ", (int)c);
    int r = open_err(path, O_RDONLY) ? 7 : 0;
    close(up[1]);
    status_of(c);
    return r;
}

T(no_looking_into_processes_outside)
{
    CHECK_EQ(in_child(no_peeking_out), 0);
}


/* pacman 7's download sandbox (libalpm's sandbox_fs.c), step by step: all
 * of ABI 1 handled, / readable, the download directory readable and
 * writable; then the download user.  Files come as name.part and are
 * renamed in the same directory. */
static int pacman_like(void)
{
    uint64_t rd = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR;
    uint64_t wr = ALL_FS & ~rd;
    int abi = (int)sbx_ll_create(NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 1) return 1;
    int rs = ruleset(rd | wr);
    if (rs < 0 || rule(rs, "/", rd) || rule(rs, TOP "/a", rd | wr)) return 2;
    if (enforce(rs)) return 3;
    if (setgid(1000) || setuid(1000)) return 4;
    int fd = open(TOP "/a/core.db.part", O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0 || write(fd, "db", 2) != 2 || close(fd)) return 5;
    if (rename(TOP "/a/core.db.part", TOP "/a/core.db")) return 6;
    if (open_err(TOP "/a/core.db", O_RDONLY)) return 7;
    if (unlink(TOP "/a/f")) return 8;
    /* nowhere else */
    if (open_err(TOP "/b/x.part", O_WRONLY | O_CREAT) != EACCES) return 9;
    if (open_err("/tmp/x.part", O_WRONLY | O_CREAT) != EACCES) return 10;
    if (open_err("/etc/passwd", O_RDONLY)) return 11;
    return 0;
}

T(pacman_download_sandbox)
{
    tree();
    chown(TOP "/a", 1000, 1000);
    chown(TOP "/a/f", 1000, 1000);
    CHECK_EQ(in_child(pacman_like), 0);
    rm_tree(TOP);
}
T_MAIN("landlock",
       TCASE(abi_version_and_ruleset_checks),
       TCASE(rule_checks),
       TCASE(restrict_self_needs_no_new_privs),
       TCASE(access_only_beneath_the_rules),
       TCASE(making_and_removing_names),
       TCASE(nothing_moves_to_another_directory),
       TCASE(layers_stack),
       TCASE(children_and_execve_keep_the_domain),
       TCASE(execve_needs_execute_and_read),
       TCASE(pipes_are_outside_the_hierarchy),
       TCASE(no_mounts_from_inside),
       TCASE(no_looking_into_processes_outside),
       TCASE(pacman_download_sandbox))

/*
 * seccomp: system-call filters, as Firefox's and Chromium's content
 * processes, bubblewrap and pacman's downloader set them.
 *
 * Strict mode; filters needing no_new_privs (or CAP_SYS_ADMIN); each action
 * (errno, SIGSYS with its siginfo and the registers a handler may change,
 * kill the process, kill one thread, trace without a tracer, log); the
 * order filters decide in; the chain going to children and through
 * execve; TSYNC putting it on every thread or naming the thread that
 * stands in the way; the program checker refusing what Linux refuses; the
 * feature probes libseccomp makes; i386 calls seen with their own
 * architecture; /proc/self/status.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "sbx.h"
#include <pthread.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <ucontext.h>

/* A filter: one syscall nr gets `action`, everything else is allowed. */
static int install(int nr, uint32_t action, unsigned flags)
{
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, SD_ARCH),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, SD_NR),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (uint32_t)nr, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, action),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog p = { sizeof f / sizeof f[0], f };
    return (int)sbx_seccomp(SECCOMP_SET_MODE_FILTER, flags, &p);
}

static int nnp(void) { return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0); }

/* Run fn in a child; its wait status. */
static int in_child(int (*fn)(void))
{
    pid_t p = fork();
    if (p == 0) _exit(fn());
    int st = -1;
    waitpid(p, &st, 0);
    return st;
}

static int strict_child(void)
{
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_STRICT, 0, 0, 0)) return 1;
    if (write(1, "", 0) != 0) syscall(SYS_exit, 2);
    syscall(SYS_getppid);                   /* not allowed: SIGKILL */
    syscall(SYS_exit, 3);
    return 4;
}

T(strict_mode_kills_other_calls)
{
    int st = in_child(strict_child);
    CHECK(WIFSIGNALED(st));
    CHECK_EQ(WTERMSIG(st), SIGKILL);
}

static int nnp_child(void)
{
    if (setgid(1000) || setuid(1000)) return 10;
    errno = 0;
    if (install(SYS_getppid, SECCOMP_RET_ERRNO | 1, 0) != -1 || errno != EACCES) return 11;
    if (nnp()) return 12;
    if (prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1) return 13;
    if (install(SYS_getppid, SECCOMP_RET_ERRNO | 1, 0)) return 14;
    return 0;
}

T(filter_needs_no_new_privs)
{
    int st = in_child(nnp_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static int errno_child(void)
{
    if (nnp() || install(SYS_getppid, SECCOMP_RET_ERRNO | 1234, 0)) return 1;
    errno = 0;
    if (syscall(SYS_getppid) != -1 || errno != 1234) return 2;
    if (install(SYS_getppid, SECCOMP_RET_ERRNO | 0xffff, 0)) return 3;
    /* the same action: the newest filter decides, its data capped at 4095 */
    errno = 0;
    if (syscall(SYS_getppid) != -1 || errno != 4095) return 4;
    if (getpid() <= 0) return 5;            /* others still run */
    if (prctl(PR_GET_SECCOMP, 0, 0, 0, 0) != SECCOMP_MODE_FILTER) return 6;
    return 0;
}

T(errno_action)
{
    int st = in_child(errno_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static volatile int trap_ok;

static void on_sigsys(int sig, siginfo_t *si, void *uctx)
{
    ucontext_t *uc = uctx;
    struct { int signo, err, code, pad; uint64_t call_addr; int syscall; uint32_t arch; } *k = (void *)si;
    if (sig == SIGSYS && k->code == SYS_SECCOMP && k->syscall == SYS_getppid &&
        k->arch == AUDIT_ARCH_X86_64 && k->err == 7 && k->call_addr != 0 &&
        uc->uc_mcontext.gregs[REG_RAX] == SYS_getppid &&
        (uint64_t)uc->uc_mcontext.gregs[REG_RIP] == k->call_addr)
        trap_ok = 1;
    uc->uc_mcontext.gregs[REG_RAX] = 4242;  /* the emulated call's result */
}

static int trap_child(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_sigsys;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSYS, &sa, NULL);
    if (nnp() || install(SYS_getppid, SECCOMP_RET_TRAP | 7, 0)) return 1;
    long r = syscall(SYS_getppid);
    if (r != 4242) return 2;
    if (!trap_ok) return 3;
    return 0;
}

T(trap_gives_sigsys_and_registers)
{
    int st = in_child(trap_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static int trap_blocked_child(void)
{
    /* a trap with SIGSYS blocked still kills (Linux forces it) */
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGSYS);
    sigprocmask(SIG_BLOCK, &s, NULL);
    if (nnp() || install(SYS_getppid, SECCOMP_RET_TRAP, 0)) return 1;
    syscall(SYS_getppid);
    return 2;
}

T(trap_with_sigsys_blocked_kills)
{
    int st = in_child(trap_blocked_child);
    CHECK(WIFSIGNALED(st));
    CHECK_EQ(WTERMSIG(st), SIGSYS);
}

static int kill_child(void)
{
    if (nnp() || install(SYS_getppid, SECCOMP_RET_KILL_PROCESS, 0)) return 1;
    syscall(SYS_getppid);
    return 2;
}

T(kill_process)
{
    int st = in_child(kill_child);
    CHECK(WIFSIGNALED(st));
    CHECK_EQ(WTERMSIG(st), SIGSYS);
}

static void *forbidden(void *a)
{
    (void)a;
    syscall(SYS_getppid);                   /* this thread dies here */
    return (void *)1;
}

static int kill_thread_child(void)
{
    if (nnp() || install(SYS_getppid, SECCOMP_RET_KILL_THREAD, 0)) return 1;
    pthread_t th;
    if (pthread_create(&th, NULL, forbidden, NULL)) return 2;
    usleep(200 * 1000);
    return 0;                               /* the process lives on */
}

T(kill_thread_only)
{
    int st = in_child(kill_thread_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static int trace_child(void)
{
    if (nnp() || install(SYS_getppid, SECCOMP_RET_TRACE, 0)) return 1;
    errno = 0;
    if (syscall(SYS_getppid) != -1 || errno != ENOSYS) return 2;        /* no tracer */
    if (install(SYS_getppid, SECCOMP_RET_LOG, 0)) return 3;
    errno = 0;
    if (syscall(SYS_getppid) != -1 || errno != ENOSYS) return 4;        /* TRACE still decides */
    return 0;
}

T(trace_without_tracer_and_log)
{
    int st = in_child(trace_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static int inherit_child(void)
{
    if (nnp() || install(SYS_getppid, SECCOMP_RET_ERRNO | 33, 0)) return 1;
    pid_t p = fork();
    if (p == 0) {
        errno = 0;
        _exit(syscall(SYS_getppid) == -1 && errno == 33 ? 0 : 5);
    }
    int st;
    waitpid(p, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st)) return 2;
    /* execve keeps it: the probe (below) reports what it sees */
    char *argv[] = { "/test/seccomp", NULL };
    char *envp[] = { "SECCOMP_PROBE=1", NULL };
    p = fork();
    if (p == 0) { execve("/proc/self/exe", argv, envp); _exit(6); }
    waitpid(p, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 33) return 3;
    return 0;
}

/* Run as SECCOMP_PROBE=1: exit with the errno getppid gives. */
__attribute__((constructor)) static void probe(void)
{
    if (!getenv("SECCOMP_PROBE")) return;
    errno = 0;
    long r = syscall(SYS_getppid);
    _exit(r == -1 ? errno : 0);
}

T(children_and_exec_keep_filters)
{
    int st = in_child(inherit_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static volatile int go, thread_errno;

static void *waiter(void *a)
{
    (void)a;
    while (!go) usleep(1000);
    errno = 0;
    syscall(SYS_getppid);
    thread_errno = errno;
    return NULL;
}

static int tsync_child(void)
{
    if (nnp()) return 1;
    pthread_t th;
    if (pthread_create(&th, NULL, waiter, NULL)) return 2;
    if (install(SYS_getppid, SECCOMP_RET_ERRNO | 44, SECCOMP_FILTER_FLAG_TSYNC)) return 3;
    go = 1;
    pthread_join(th, NULL);
    if (thread_errno != 44) return 4;
    return 0;
}

T(tsync_reaches_every_thread)
{
    int st = in_child(tsync_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static volatile int own_ready, own_done;
static volatile long own_tid;

static void *own_filter(void *a)
{
    (void)a;
    own_tid = syscall(SYS_gettid);
    install(SYS_getpriority, SECCOMP_RET_ERRNO | 1, 0);     /* a chain of its own */
    own_ready = 1;
    while (!own_done) usleep(1000);
    return NULL;
}

static int tsync_fail_child(void)
{
    if (nnp()) return 1;
    pthread_t th;
    if (pthread_create(&th, NULL, own_filter, NULL)) return 2;
    while (!own_ready) usleep(1000);
    long r = install(SYS_getppid, SECCOMP_RET_ERRNO | 44, SECCOMP_FILTER_FLAG_TSYNC);
    if (r != own_tid) return 3;              /* names the thread in the way */
    errno = 0;
    r = install(SYS_getppid, SECCOMP_RET_ERRNO | 44, SECCOMP_FILTER_FLAG_TSYNC | SECCOMP_FILTER_FLAG_TSYNC_ESRCH);
    if (r != -1 || errno != ESRCH) return 4;
    errno = 0;
    if (syscall(SYS_getppid) == -1) return 5;     /* nothing was installed */
    own_done = 1;
    pthread_join(th, NULL);
    return 0;
}

T(tsync_refuses_foreign_chains)
{
    int st = in_child(tsync_fail_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static long load(struct sock_filter *f, unsigned short n)
{
    struct sock_fprog p = { n, f };
    return sbx_seccomp(SECCOMP_SET_MODE_FILTER, 0, &p);
}

static int checker_child(void)
{
    if (nnp()) return 1;
    struct sock_filter no_ret[] = { BPF_STMT(BPF_LD | BPF_W | BPF_ABS, SD_NR) };
    struct sock_filter far_jump[] = { BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 5, 0),
                                      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
    struct sock_filter unaligned[] = { BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 2),
                                       BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
    struct sock_filter outside[] = { BPF_STMT(BPF_LD | BPF_W | BPF_ABS, 64),
                                     BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
    struct sock_filter half[] = { BPF_STMT(BPF_LD | BPF_H | BPF_ABS, 0),
                                  BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
    struct sock_filter unset_mem[] = { BPF_STMT(BPF_LD | BPF_MEM, 3),
                                       BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
    struct sock_filter div0[] = { BPF_STMT(BPF_ALU | BPF_DIV | BPF_K, 0),
                                  BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW) };
    /* memory stored on one path only */
    struct sock_filter one_path[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, SD_NR),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 1),
        BPF_STMT(BPF_ST, 0),
        BPF_STMT(BPF_LD | BPF_MEM, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_filter ok_mem[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, SD_NR),
        BPF_STMT(BPF_ST, 0),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, 0),
        BPF_STMT(BPF_LD | BPF_MEM, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct { struct sock_filter *f; unsigned short n; } bad[] = {
        { no_ret, 1 }, { far_jump, 2 }, { unaligned, 2 }, { outside, 2 }, { half, 2 },
        { unset_mem, 2 }, { div0, 2 }, { one_path, 5 }, { ok_mem, 0 },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        errno = 0;
        if (load(bad[i].f, bad[i].n) != -1 || errno != EINVAL) return 10 + (int)i;
    }
    static struct sock_filter big[4097];
    for (int i = 0; i < 4097; i++) big[i] = (struct sock_filter)BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    errno = 0;
    if (load(big, 4097) != -1 || errno != EINVAL) return 30;
    if (load(ok_mem, 5)) return 31;
    if (load(big, 4096)) return 32;
    return 0;
}

T(checker_refuses_bad_programs)
{
    int st = in_child(checker_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

T(feature_probes)
{
    /* what libseccomp and Chromium ask before they rely on a feature */
    errno = 0;
    CHECK_EQ(sbx_seccomp(SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, NULL), -1);
    CHECK_EQ(errno, EFAULT);
    errno = 0;
    CHECK_EQ(sbx_seccomp(SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_LOG, NULL), -1);
    CHECK_EQ(errno, EFAULT);
    CHECK_ERR(sbx_seccomp(SECCOMP_SET_MODE_FILTER, 1u << 20, NULL), EINVAL);
    CHECK_ERR(sbx_seccomp(SECCOMP_SET_MODE_STRICT, 1, NULL), EINVAL);
    CHECK_ERR(sbx_seccomp(99, 0, NULL), EINVAL);
    uint32_t a = SECCOMP_RET_TRAP;
    CHECK_EQ(sbx_seccomp(SECCOMP_GET_ACTION_AVAIL, 0, &a), 0);
    a = SECCOMP_RET_KILL_PROCESS;
    CHECK_EQ(sbx_seccomp(SECCOMP_GET_ACTION_AVAIL, 0, &a), 0);
    a = 0x12340000;
    CHECK_ERR(sbx_seccomp(SECCOMP_GET_ACTION_AVAIL, 0, &a), EOPNOTSUPP);
    uint16_t sizes[3] = { 0 };
    CHECK_EQ(sbx_seccomp(SECCOMP_GET_NOTIF_SIZES, 0, sizes), 0);
    CHECK_EQ(sizes[2], 64);
    CHECK_EQ(prctl(PR_GET_SECCOMP, 0, 0, 0, 0), 0);
}

static int mode_child(void)
{
    if (nnp() || install(SYS_getppid, SECCOMP_RET_ERRNO | 1, 0)) return 1;
    errno = 0;
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_STRICT, 0, 0, 0) != -1 || errno != EINVAL) return 2;
    char buf[4096];
    if (sbx_read_file("/proc/self/status", buf, sizeof buf) <= 0) return 3;
    if (!strstr(buf, "Seccomp:\t2\n") || !strstr(buf, "NoNewPrivs:\t1\n") || !strstr(buf, "Seccomp_filters:\t1\n"))
        return 4;
    return 0;
}

T(no_way_back_and_status)
{
    int st = in_child(mode_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

static int i386_child(void)
{
    /* i386 calls (int $0x80, even from 64-bit code) carry AUDIT_ARCH_I386
     * and their own numbers: block getpid (20) there only */
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, SD_ARCH),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_I386, 0, 3),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, SD_NR),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 20, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | 77),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    if (nnp() || load(f, 6)) return 1;
    long r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(20L) : "memory");
    if (r != -77) return 2;
    if (getpid() <= 0) return 3;            /* the 64-bit call still runs */
    return 0;
}

T(i386_calls_have_their_architecture)
{
    int st = in_child(i386_child);
    CHECK(WIFEXITED(st));
    CHECK_EQ(WEXITSTATUS(st), 0);
}

T_MAIN("seccomp",
       TCASE(strict_mode_kills_other_calls),
       TCASE(filter_needs_no_new_privs),
       TCASE(errno_action),
       TCASE(trap_gives_sigsys_and_registers),
       TCASE(trap_with_sigsys_blocked_kills),
       TCASE(kill_process),
       TCASE(kill_thread_only),
       TCASE(trace_without_tracer_and_log),
       TCASE(children_and_exec_keep_filters),
       TCASE(tsync_reaches_every_thread),
       TCASE(tsync_refuses_foreign_chains),
       TCASE(checker_refuses_bad_programs),
       TCASE(feature_probes),
       TCASE(no_way_back_and_status),
       TCASE(i386_calls_have_their_architecture))

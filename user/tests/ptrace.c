/*
 * ptrace: a parent debugging its child, as Linux debuggers do it.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "../../kernel/include/uapi/ditto/rr.h"

#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/ptrace.h>
#include <sys/user.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>

#define SYS_ditto_rr 1000

static volatile long watched;
static volatile int sink;

__attribute__((noinline)) static int target(int x)
{
    sink = x;
    return x * 3 + 1;
}

/* Fork a child that asks to be traced and stops itself; returns its pid
 * once the parent has seen the stop. */
static pid_t traced_child(void (*body)(void))
{
    pid_t c = fork();
    if (c == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        kill(getpid(), SIGSTOP);
        body();
        _exit(0);
    }
    int st;
    waitpid(c, &st, 0);
    CHECK(WIFSTOPPED(st));
    CHECK_EQ(WSTOPSIG(st), SIGSTOP);
    return c;
}

static int exit_code(pid_t c)
{
    int st;
    if (waitpid(c, &st, 0) != c) return -1;
    if (WIFSTOPPED(st)) return 1000 + WSTOPSIG(st);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 2000 + WTERMSIG(st);
}

static void exits_with_target(void) { _exit(target(4)); }

T(stop_and_continue)
{
    pid_t c = traced_child(exits_with_target);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 13);
}

T(registers_and_siginfo)
{
    pid_t c = traced_child(exits_with_target);
    struct user_regs_struct r;
    CHECK_EQ(ptrace(PTRACE_GETREGS, c, 0, &r), 0);
    CHECK(r.rip > 0x1000);
    CHECK(r.rsp > r.rip);
    CHECK_EQ(r.orig_rax, 62);                /* stopped on the way out of kill() */
    siginfo_t si;
    CHECK_EQ(ptrace(PTRACE_GETSIGINFO, c, 0, &si), 0);
    CHECK_EQ(si.si_signo, SIGSTOP);
    CHECK_EQ(si.si_pid, c);
    /* PEEKUSER sees the same rip. */
    errno = 0;
    long rip = ptrace(PTRACE_PEEKUSER, c, offsetof(struct user_regs_struct, rip), 0);
    CHECK_EQ(errno, 0);
    CHECK_EQ(rip, (long)r.rip);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 13);
}

T(breakpoint)
{
    pid_t c = traced_child(exits_with_target);
    uintptr_t at = (uintptr_t)target;
    errno = 0;
    long orig = ptrace(PTRACE_PEEKTEXT, c, at, 0);
    CHECK_EQ(errno, 0);
    CHECK_EQ(orig, *(long *)at);             /* same program, same bytes */
    CHECK_EQ(ptrace(PTRACE_POKETEXT, c, at, (orig & ~0xffL) | 0xcc), 0);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP);
    struct user_regs_struct r;
    ptrace(PTRACE_GETREGS, c, 0, &r);
    CHECK_EQ(r.rip, at + 1);
    CHECK_EQ(r.rdi, 4);                       /* target's argument */
    /* Put the byte back, step back over the int3 and go on. */
    ptrace(PTRACE_POKETEXT, c, at, orig);
    r.rip = at;
    CHECK_EQ(ptrace(PTRACE_SETREGS, c, 0, &r), 0);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 13);
    /* Our own copy of the text never changed. */
    CHECK_EQ(*(unsigned char *)at != 0xcc, 1);
}

T(single_step)
{
    pid_t c = traced_child(exits_with_target);
    struct user_regs_struct a, b;
    ptrace(PTRACE_GETREGS, c, 0, &a);
    int steps = 0;
    for (; steps < 5; steps++) {
        CHECK_EQ(ptrace(PTRACE_SINGLESTEP, c, 0, 0), 0);
        int st;
        CHECK_EQ(waitpid(c, &st, 0), c);
        if (!WIFSTOPPED(st) || WSTOPSIG(st) != SIGTRAP) break;
        siginfo_t si;
        ptrace(PTRACE_GETSIGINFO, c, 0, &si);
        CHECK_EQ(si.si_code, TRAP_TRACE);
    }
    CHECK_EQ(steps, 5);
    ptrace(PTRACE_GETREGS, c, 0, &b);
    CHECK(b.rip != a.rip);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 13);
}

static void writes_watched(void)
{
    watched = 1;
    watched = 2;
    _exit((int)watched);
}

T(watchpoint)
{
    pid_t c = traced_child(writes_watched);
    size_t dr = offsetof(struct user, u_debugreg);
    CHECK_EQ(ptrace(PTRACE_POKEUSER, c, dr, &watched), 0);
    /* DR7: L0, break on writes (01), 8 bytes (10). */
    CHECK_EQ(ptrace(PTRACE_POKEUSER, c, dr + 7 * 8, 1 | (1 << 16) | (2 << 18)), 0);
    errno = 0;
    CHECK_EQ(ptrace(PTRACE_PEEKUSER, c, dr, 0), (long)&watched);
    for (long want = 1; want <= 2; want++) {
        CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
        int st;
        CHECK_EQ(waitpid(c, &st, 0), c);
        CHECK(WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP);
        siginfo_t si;
        ptrace(PTRACE_GETSIGINFO, c, 0, &si);
        CHECK_EQ(si.si_code, TRAP_HWBKPT);
        CHECK(si.si_addr == (void *)&watched);
        CHECK_EQ(ptrace(PTRACE_PEEKDATA, c, &watched, 0), want);
        CHECK(ptrace(PTRACE_PEEKUSER, c, dr + 6 * 8, 0) & 1);   /* DR6.B0 */
    }
    /* Bad DR7 values are refused: global enables, I/O breakpoints. */
    CHECK_ERR(ptrace(PTRACE_POKEUSER, c, dr + 7 * 8, 2), EIO);
    CHECK_ERR(ptrace(PTRACE_POKEUSER, c, dr + 7 * 8, 1 | (2 << 16)), EIO);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 2);
}

static void spins(void) { for (;;) sink++; }

T(kill_and_refuse)
{
    pid_t c = traced_child(spins);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    /* Running: only PTRACE_KILL works on it. */
    CHECK_ERR(ptrace(PTRACE_GETREGS, c, 0, &(struct user_regs_struct){ 0 }), ESRCH);
    CHECK_EQ(ptrace(PTRACE_KILL, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 2000 + SIGKILL);
    /* Not our traced child. */
    CHECK_ERR(ptrace(PTRACE_CONT, 1, 0, 0), ESRCH);
    CHECK_ERR(ptrace(PTRACE_PEEKDATA, getpid(), 0, 0), ESRCH);
}

T(signal_passed_on)
{
    /* A signal the debugger passes on reaches the program's handler; one it
     * swallows does not. */
    pid_t c = fork();
    if (c == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        signal(SIGUSR1, SIG_DFL);
        kill(getpid(), SIGUSR1);     /* swallowed below */
        kill(getpid(), SIGUSR1);     /* passed on: kills */
        _exit(0);
    }
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFSTOPPED(st) && WSTOPSIG(st) == SIGUSR1);
    ptrace(PTRACE_CONT, c, 0, 0);
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFSTOPPED(st) && WSTOPSIG(st) == SIGUSR1);
    ptrace(PTRACE_CONT, c, 0, SIGUSR1);
    CHECK_EQ(exit_code(c), 2000 + SIGUSR1);
}

T(exec_stops)
{
    pid_t c = fork();
    if (c == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        execl("/test/hello", "hello", (char *)NULL);
        _exit(127);
    }
    int st;
    CHECK_EQ(waitpid(c, &st, 0), c);
    CHECK(WIFSTOPPED(st) && WSTOPSIG(st) == SIGTRAP);
    struct user_regs_struct r;
    ptrace(PTRACE_GETREGS, c, 0, &r);
    CHECK(r.rip != 0);
    ptrace(PTRACE_CONT, c, 0, 0);
    CHECK_EQ(exit_code(c), 0);
}

/* ---- debugging a replay ---- */

static char got[64];            /* filled by read(): a replayed write */

/* The recorded program: time, randomness and a file read, then a loop
 * that a replay must repeat exactly. */
static int demo(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    unsigned long r;
    getrandom(&r, sizeof r, 0);
    int fd = open("/tmp/pt-input", O_RDONLY);
    if (fd < 0) return 3;
    if (read(fd, got, sizeof got - 1) <= 0) return 4;
    close(fd);
    unsigned long h = (unsigned long)ts.tv_nsec ^ r;
    for (int i = 0; i < 20; i++) {
        h = h * 31 + (unsigned long)getppid();
        sink = (int)h;
    }
    printf("%lu %s\n", h, got);
    return 0;
}

static int run_wait(char *const argv[])
{
    pid_t c = fork();
    if (c == 0) {
        int nul = open("/dev/null", O_WRONLY);
        dup2(nul, 1);
        dup2(nul, 2);
        execv(argv[0], argv);
        _exit(127);
    }
    int st;
    waitpid(c, &st, 0);
    return st;
}

static bool recorded;

static bool record_demo(void)
{
    if (recorded) return true;
    int fd = open("/tmp/pt-input", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, "recorded input", 14) != 14) return false;
    close(fd);
    char *rec[] = { "/bin/ditto-rr", "record", "-o", "/tmp/pt.drr", "/test/ptrace", "demo", NULL };
    int st = run_wait(rec);
    if (st != 0) { printf("    record: status %#x\n", st); return false; }
    /* The file changes: a replay still sees what the recording read. */
    fd = open("/tmp/pt-input", O_WRONLY | O_TRUNC);
    if (fd < 0 || write(fd, "changed!", 8) != 8) return false;
    close(fd);
    recorded = true;
    return true;
}

/* Start a traced replay of the demo; returns its pid, stopped at the
 * SIGTRAP of its exec. */
static pid_t traced_replay(void)
{
    int fd = open("/tmp/pt.drr", O_RDONLY);
    struct drr_header h;
    if (fd < 0 || read(fd, &h, sizeof h) != sizeof h) return -1;
    lseek(fd, h.hdr_size, SEEK_SET);
    pid_t c = fork();
    if (c == 0) {
        ptrace(PTRACE_TRACEME, 0, 0, 0);
        if (syscall(SYS_ditto_rr, DRR_OP_REPLAY, fd, 0, 0) < 0) _exit(126);
        execl("/test/ptrace", "/test/ptrace", "demo", (char *)NULL);
        _exit(127);
    }
    close(fd);
    int st;
    if (waitpid(c, &st, 0) != c || !WIFSTOPPED(st) || WSTOPSIG(st) != SIGTRAP) {
        printf("    replay start: status %#x\n", st);
        return -1;
    }
    return c;
}

static int trap_code(pid_t c, siginfo_t *si)
{
    int st;
    if (waitpid(c, &st, 0) != c) return -1;
    if (!WIFSTOPPED(st)) return -1000 - st;
    if (WSTOPSIG(st) != SIGTRAP) return -2000 - WSTOPSIG(st);
    ptrace(PTRACE_GETSIGINFO, c, 0, si);
    return si->si_code;
}

/* Replay to `event` and return the state there. */
static struct drr_state state_at(uint64_t event, uint64_t *rip)
{
    struct drr_state s;
    memset(&s, 0, sizeof s);
    pid_t c = traced_replay();
    CHECK(c > 0);
    if (c <= 0) return s;
    CHECK_EQ(ptrace(PTRACE_DITTO_STOPAT, c, 0, event), 0);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    siginfo_t si;
    CHECK_EQ(trap_code(c, &si), DRR_TRAP_EVENT);
    CHECK_EQ(ptrace(PTRACE_DITTO_STATE, c, 0, &s), 0);
    CHECK_EQ(s.event, event);
    /* Already past it. */
    CHECK_ERR(ptrace(PTRACE_DITTO_STOPAT, c, 0, event), EINVAL);
    struct user_regs_struct r;
    ptrace(PTRACE_GETREGS, c, 0, &r);
    *rip = r.rip;
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 0);
    return s;
}

T(replay_stop_at_event)
{
    if (!record_demo()) { CHECK(!"recording failed"); return; }
    /* The same event of two replays is the same moment, exactly; a later
     * event is another. */
    uint64_t rip1, rip2, rip3;
    struct drr_state a = state_at(6, &rip1);
    struct drr_state b = state_at(6, &rip2);
    struct drr_state c = state_at(12, &rip3);
    CHECK(a.hash != 0);
    CHECK_EQ(a.hash, b.hash);
    CHECK_EQ(rip1, rip2);
    CHECK(c.hash != a.hash);
}

T(replay_watch_write)
{
    if (!record_demo()) { CHECK(!"recording failed"); return; }
    pid_t c = traced_replay();
    CHECK(c > 0);
    if (c <= 0) return;
    CHECK_EQ(ptrace(PTRACE_DITTO_WATCH, c, &got[4], 4), 0);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    siginfo_t si;
    CHECK_EQ(trap_code(c, &si), DRR_TRAP_WRITE);
    CHECK(si.si_addr == (void *)&got[4]);
    /* The replayed read wrote what the recording read, not today's file. */
    errno = 0;
    long w = ptrace(PTRACE_PEEKDATA, c, got, 0);
    CHECK_EQ(errno, 0);
    CHECK(!memcmp(&w, "recorded", 8));
    struct drr_state s;
    CHECK_EQ(ptrace(PTRACE_DITTO_STATE, c, 0, &s), 0);
    CHECK(s.event > 0);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 0);
}

T(ditto_requests_need_a_replay)
{
    pid_t c = traced_child(exits_with_target);
    struct drr_state s;
    CHECK_ERR(ptrace(PTRACE_DITTO_STOPAT, c, 0, 5), EINVAL);
    CHECK_ERR(ptrace(PTRACE_DITTO_WATCH, c, &got, 8), EINVAL);
    /* The state hash works on any stopped process. */
    CHECK_EQ(ptrace(PTRACE_DITTO_STATE, c, 0, &s), 0);
    CHECK(s.hash != 0);
    CHECK_EQ(ptrace(PTRACE_CONT, c, 0, 0), 0);
    CHECK_EQ(exit_code(c), 13);
}

static const struct t_case cases[] = {
    TCASE(stop_and_continue), TCASE(registers_and_siginfo), TCASE(breakpoint),
    TCASE(single_step), TCASE(watchpoint), TCASE(kill_and_refuse),
    TCASE(signal_passed_on), TCASE(exec_stops), TCASE(replay_stop_at_event),
    TCASE(replay_watch_write), TCASE(ditto_requests_need_a_replay),
};

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "demo")) return demo();
    return t_run("ptrace", cases, (int)(sizeof cases / sizeof cases[0]));
}

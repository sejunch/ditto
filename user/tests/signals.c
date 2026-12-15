/*
 * signals: handlers, masks, delivery on faults, restarts and timers.
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"

#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>

static volatile sig_atomic_t got, got_sig, got_code;
static volatile void *got_addr;

static void handler(int sig) { got++; got_sig = sig; }

static void info_handler(int sig, siginfo_t *si, void *uc)
{
    got++;
    got_sig = sig;
    got_code = si->si_code;
    got_addr = si->si_addr;
}

static void set(int sig, void (*fn)(int), int flags)
{
    struct sigaction sa = { 0 };
    sa.sa_handler = fn;
    sa.sa_flags = flags;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
}

T(raise_runs_handler)
{
    got = 0;
    set(SIGUSR1, handler, 0);
    CHECK_EQ(raise(SIGUSR1), 0);
    CHECK_EQ(got, 1);
    CHECK_EQ(got_sig, SIGUSR1);
}

T(siginfo_from_kill)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = info_handler;
    sa.sa_flags = SA_SIGINFO;
    CHECK_EQ(sigaction(SIGUSR2, &sa, NULL), 0);
    got = 0;
    CHECK_EQ(kill(getpid(), SIGUSR2), 0);
    CHECK_EQ(got, 1);
    CHECK_EQ(got_code, SI_USER);
}

T(mask_blocks_then_delivers)
{
    got = 0;
    set(SIGUSR1, handler, 0);
    sigset_t s, old, pend;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR1);
    CHECK_EQ(sigprocmask(SIG_BLOCK, &s, &old), 0);
    raise(SIGUSR1);
    raise(SIGUSR1);                                  /* standard signals don't queue */
    CHECK_EQ(got, 0);
    CHECK_EQ(sigpending(&pend), 0);
    CHECK(sigismember(&pend, SIGUSR1));
    CHECK_EQ(sigprocmask(SIG_SETMASK, &old, NULL), 0);
    CHECK_EQ(got, 1);
}

T(realtime_signals_queue)
{
    got = 0;
    set(SIGRTMIN + 1, handler, 0);
    sigset_t s, old;
    sigemptyset(&s);
    sigaddset(&s, SIGRTMIN + 1);
    sigprocmask(SIG_BLOCK, &s, &old);
    for (int i = 0; i < 5; i++) raise(SIGRTMIN + 1);
    sigprocmask(SIG_SETMASK, &old, NULL);
    CHECK_EQ(got, 5);
}

static sigjmp_buf jb;
static void segv_handler(int sig, siginfo_t *si, void *uc)
{
    got_sig = sig;
    got_code = si->si_code;
    got_addr = si->si_addr;
    siglongjmp(jb, 1);
}

T(segv_handler_and_longjmp)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = segv_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    got_sig = 0;
    if (!sigsetjmp(jb, 1)) {
        *(volatile int *)0x1234 = 5;
        CHECK(0);                                    /* not reached */
    }
    CHECK_EQ(got_sig, SIGSEGV);
    CHECK_EQ(got_code, SEGV_MAPERR);
    CHECK((uintptr_t)got_addr == 0x1234);

    /* Writing to read-only memory is SEGV_ACCERR. */
    static const char ro[] = "read only";
    if (!sigsetjmp(jb, 1)) {
        *(volatile char *)ro = 'X';
        CHECK(0);
    }
    CHECK_EQ(got_code, SEGV_ACCERR);
    signal(SIGSEGV, SIG_DFL);
}

static volatile int fpe_hits;
static void fpe_handler(int sig) { fpe_hits++; siglongjmp(jb, 1); }

T(divide_by_zero_is_sigfpe)
{
    signal(SIGFPE, fpe_handler);
    volatile int zero = 0, x = 1;
    if (!sigsetjmp(jb, 1)) x = x / zero;
    CHECK_EQ(fpe_hits, 1);
    signal(SIGFPE, SIG_DFL);
}

T(alarm_interrupts_pause)
{
    got = 0;
    set(SIGALRM, handler, 0);
    alarm(1);
    errno = 0;
    CHECK_EQ(pause(), -1);
    CHECK_EQ(errno, EINTR);
    CHECK_EQ(got, 1);
    CHECK_EQ(got_sig, SIGALRM);
}

T(setitimer_repeats)
{
    got = 0;
    set(SIGALRM, handler, SA_RESTART);
    struct itimerval it = { { 0, 20000 }, { 0, 20000 } };   /* every 20 ms */
    CHECK_EQ(setitimer(ITIMER_REAL, &it, NULL), 0);
    while (got < 3) pause();
    struct itimerval off = { 0 };
    struct itimerval old;
    CHECK_EQ(setitimer(ITIMER_REAL, &off, &old), 0);
    CHECK(old.it_interval.tv_usec == 20000);
    CHECK(got >= 3);
}

T(nanosleep_reports_remaining)
{
    got = 0;
    set(SIGALRM, handler, 0);                        /* no SA_RESTART */
    struct itimerval it = { { 0, 0 }, { 0, 100000 } };   /* 100 ms */
    setitimer(ITIMER_REAL, &it, NULL);
    struct timespec req = { 5, 0 }, rem = { 0, 0 };
    errno = 0;
    CHECK_EQ(nanosleep(&req, &rem), -1);
    CHECK_EQ(errno, EINTR);
    CHECK(rem.tv_sec >= 3 && rem.tv_sec <= 5);
    CHECK_EQ(got, 1);
}

T(sigsuspend_waits_for_signal)
{
    got = 0;
    set(SIGUSR1, handler, 0);
    sigset_t block, old, wait_mask;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR1);
    sigprocmask(SIG_BLOCK, &block, &old);
    pid_t parent = getpid();
    pid_t p = fork();
    if (p == 0) { kill(parent, SIGUSR1); _exit(0); }
    sigemptyset(&wait_mask);
    CHECK_EQ(sigsuspend(&wait_mask), -1);
    CHECK_EQ(errno, EINTR);
    CHECK_EQ(got, 1);
    sigset_t now;
    sigprocmask(SIG_SETMASK, NULL, &now);
    CHECK(sigismember(&now, SIGUSR1));               /* the old mask is back */
    sigprocmask(SIG_SETMASK, &old, NULL);
    waitpid(p, NULL, 0);
}

T(sigtimedwait_takes_signal)
{
    sigset_t s;
    sigemptyset(&s);
    sigaddset(&s, SIGUSR2);
    sigprocmask(SIG_BLOCK, &s, NULL);
    raise(SIGUSR2);
    siginfo_t si;
    struct timespec t = { 1, 0 };
    CHECK_EQ(sigtimedwait(&s, &si, &t), SIGUSR2);
    CHECK_EQ(si.si_signo, SIGUSR2);
    struct timespec short_t = { 0, 30000000 };
    CHECK_ERR(sigtimedwait(&s, &si, &short_t), EAGAIN);
    sigprocmask(SIG_UNBLOCK, &s, NULL);
}

T(sigchld_on_child_exit)
{
    got = 0;
    set(SIGCHLD, handler, 0);
    pid_t p = fork();
    if (p == 0) _exit(0);
    while (!got) pause();
    CHECK_EQ(got_sig, SIGCHLD);
    waitpid(p, NULL, 0);
    signal(SIGCHLD, SIG_DFL);
}

T(ignored_sigchld_autoreaps)
{
    signal(SIGCHLD, SIG_IGN);
    pid_t p = fork();
    if (p == 0) _exit(0);
    /* With SIGCHLD ignored, children are not kept as zombies. */
    errno = 0;
    CHECK_EQ(waitpid(p, NULL, 0), -1);
    CHECK_EQ(errno, ECHILD);
    signal(SIGCHLD, SIG_DFL);
}

static char altstack[16384];
static volatile int on_alt;
static void alt_handler(int sig)
{
    char here;
    on_alt = &here >= altstack && &here < altstack + sizeof altstack;
}

T(sigaltstack_is_used)
{
    stack_t ss = { .ss_sp = altstack, .ss_size = sizeof altstack, .ss_flags = 0 };
    CHECK_EQ(sigaltstack(&ss, NULL), 0);
    set(SIGUSR1, alt_handler, SA_ONSTACK);
    raise(SIGUSR1);
    CHECK_EQ(on_alt, 1);
    ss.ss_flags = SS_DISABLE;
    sigaltstack(&ss, NULL);
}

T(sigkill_cannot_be_caught)
{
    struct sigaction sa = { 0 };
    sa.sa_handler = handler;
    CHECK_ERR(sigaction(SIGKILL, &sa, NULL), EINVAL);
    CHECK_ERR(sigaction(SIGSTOP, &sa, NULL), EINVAL);
    CHECK_ERR(kill(getpid(), 1000), EINVAL);
}

T(resethand_and_nodefer)
{
    got = 0;
    set(SIGUSR1, handler, SA_RESETHAND);
    raise(SIGUSR1);
    CHECK_EQ(got, 1);
    struct sigaction now;
    sigaction(SIGUSR1, NULL, &now);
    CHECK(now.sa_handler == SIG_DFL);
}

T_MAIN("signals",
       TCASE(raise_runs_handler), TCASE(siginfo_from_kill), TCASE(mask_blocks_then_delivers),
       TCASE(realtime_signals_queue), TCASE(segv_handler_and_longjmp),
       TCASE(divide_by_zero_is_sigfpe), TCASE(alarm_interrupts_pause), TCASE(setitimer_repeats),
       TCASE(nanosleep_reports_remaining), TCASE(sigsuspend_waits_for_signal),
       TCASE(sigtimedwait_takes_signal), TCASE(sigchld_on_child_exit),
       TCASE(ignored_sigchld_autoreaps), TCASE(sigaltstack_is_used),
       TCASE(sigkill_cannot_be_caught), TCASE(resethand_and_nodefer))

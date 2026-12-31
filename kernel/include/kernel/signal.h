/*
 * signal.h: POSIX signals with Linux's numbers, flags and frame layout.
 *
 * Per thread: the blocked mask, a private pending set and an alternate
 * stack.  Per process (thread group): the handlers (struct sighand) and
 * a shared pending set for signals sent to the whole process.
 *
 * Delivery happens on the way back to user mode (signal_deliver, called
 * from trap_exit_to_user): default actions run in the kernel, handlers
 * get a Linux-compatible rt_sigframe on the user stack, so code that
 * inspects ucontext (musl's cancellation, debuggers) works unchanged.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_SIGNAL_H
#define KERNEL_SIGNAL_H

#include <kernel/deck.h>
#include <kernel/spinlock.h>
#include <kernel/types.h>

#define SIGHUP 1
#define SIGINT 2
#define SIGQUIT 3
#define SIGILL 4
#define SIGTRAP 5
#define SIGABRT 6
#define SIGBUS 7
#define SIGFPE 8
#define SIGKILL 9
#define SIGUSR1 10
#define SIGSEGV 11
#define SIGUSR2 12
#define SIGPIPE 13
#define SIGALRM 14
#define SIGTERM 15
#define SIGSTKFLT 16
#define SIGCHLD 17
#define SIGCONT 18
#define SIGSTOP 19
#define SIGTSTP 20
#define SIGTTIN 21
#define SIGTTOU 22
#define SIGURG 23
#define SIGXCPU 24
#define SIGXFSZ 25
#define SIGVTALRM 26
#define SIGPROF 27
#define SIGWINCH 28
#define SIGIO 29
#define SIGPWR 30
#define SIGSYS 31
#define SIGRTMIN 32
#define NSIG 64             /* signals 1..64 */

typedef uint64_t sigset_t;  /* bit (sig - 1) */
#define SIGBIT(s) (1ULL << ((s) - 1))
#define SIG_UNBLOCKABLE (SIGBIT(SIGKILL) | SIGBIT(SIGSTOP))

#define SIG_DFL 0
#define SIG_IGN 1

#define SA_NOCLDSTOP 0x00000001
#define SA_NOCLDWAIT 0x00000002
#define SA_SIGINFO   0x00000004
#define SA_ONSTACK   0x08000000
#define SA_RESTART   0x10000000
#define SA_NODEFER   0x40000000
#define SA_RESETHAND 0x80000000
#define SA_RESTORER  0x04000000

#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

#define SS_ONSTACK 1
#define SS_DISABLE 2
#define MINSIGSTKSZ 2048

/* siginfo si_code values */
#define SI_USER 0
#define SI_KERNEL 0x80
#define SI_QUEUE (-1)
#define SI_TIMER (-2)
#define SI_TKILL (-6)

/* si_code values of synchronous (fault) signals. */
#define ILL_ILLOPC 1
#define ILL_ILLOPN 2
#define ILL_PRVOPC 5
#define FPE_INTDIV 1
#define FPE_INTOVF 2
#define FPE_FLTDIV 3
#define FPE_FLTOVF 4
#define FPE_FLTUND 5
#define FPE_FLTRES 6
#define FPE_FLTINV 7
#define SEGV_MAPERR 1
#define SEGV_ACCERR 2
#define BUS_ADRALN 1
#define BUS_ADRERR 2
#define TRAP_BRKPT 1
#define TRAP_TRACE 2
#define TRAP_HWBKPT 4
#define CLD_EXITED 1
#define CLD_KILLED 2
#define CLD_DUMPED 3
#define CLD_TRAPPED 4
#define CLD_STOPPED 5
#define CLD_CONTINUED 6

/* The kernel's view of struct sigaction (what rt_sigaction passes). */
struct k_sigaction {
    uint64_t handler;
    uint64_t flags;
    uint64_t restorer;
    sigset_t mask;
};

/* Linux siginfo_t, 128 bytes; only the fields we fill are named. */
struct ksiginfo {
    int32_t si_signo;
    int32_t si_errno;
    int32_t si_code;
    int32_t pad0;
    union {
        struct { int32_t pid; uint32_t uid; int32_t status; int32_t pad;
                 int64_t utime, stime; } chld;               /* SIGCHLD */
        struct { int32_t pid; uint32_t uid; uint64_t value; } kill;  /* kill, sigqueue */
        struct { uint64_t addr; } fault;                     /* SEGV, BUS, ILL, FPE */
        struct { uint64_t call_addr; int32_t syscall; uint32_t arch; } sys;  /* SIGSYS (seccomp) */
        struct { int64_t band; int32_t fd; } poll;
        uint8_t raw[112];
    };
};
_Static_assert(sizeof(struct ksiginfo) == 128, "siginfo is 128 bytes");

struct sigqueue {
    struct deck_node node;
    struct ksiginfo info;
};

struct sigpending {
    sigset_t set;
    struct deck queue;      /* struct sigqueue, oldest first */
};

/* Handlers, shared by CLONE_SIGHAND. */
struct sighand {
    int refs;
    spinlock_t lock;        /* also guards every pending set in the group */
    struct k_sigaction action[NSIG];
};

struct task;
struct trap_frame;

void sigpending_init(struct sigpending *p);
void sigpending_flush(struct sigpending *p);

struct sighand *sighand_new(void);
struct sighand *sighand_dup(struct sighand *h);
void sighand_put(struct sighand *h);
/* execve: handlers that were set go back to SIG_DFL; ignored stay ignored. */
void sighand_reset_for_exec(struct sighand *h);

/* Send a signal.  `info` may be NULL (SI_KERNEL).  Returns 0 or -errno. */
int send_signal_task(struct task *t, int sig, const struct ksiginfo *info);  /* one thread */
int send_signal_group(struct task *t, int sig, const struct ksiginfo *info); /* its process */
int kill_pgrp(int pgid, int sig, const struct ksiginfo *info);
bool may_signal(struct task *t, int sig);  /* the caller may send t sig (Linux's rule) */
/* A fault in user mode: deliver now, even if blocked or ignored. */
void force_sig_fault(int sig, int code, uint64_t addr);
/* The same with a whole siginfo (seccomp's SIGSYS). */
void force_sig_info(const struct ksiginfo *info);

bool signal_pending(struct task *t);
/* A thread leaves: the process signals it was to take go to another (sighand lock held). */
void signal_thread_exit(struct task *t);
/* Run default actions and set up handlers before returning to user mode. */
void signal_deliver(struct trap_frame *f);
int64_t sys_rt_sigreturn(struct trap_frame *f);
/* i386 programs (signal.c): their sigreturns, and siginfo in their layout. */
int64_t sys_ia32_sigreturn(struct trap_frame *f);
int64_t sys_ia32_rt_sigreturn(struct trap_frame *f);
void siginfo_to32(const struct ksiginfo *k, uint8_t out[128]);

/* Change the blocked mask (SIGKILL/SIGSTOP can never be blocked). */
void set_blocked(sigset_t mask);
int signal_dequeue(sigset_t mask, struct ksiginfo *info);
int signal_set_action(int sig, const struct k_sigaction *act, struct k_sigaction *old);
sigset_t signal_pending_set(void);   /* pending and blocked (sigpending) */
sigset_t signal_pending_all(void);   /* pending, blocked or not */
/* Woken whenever a signal is queued to any task (signalfd waits here). */
struct wait_queue;
extern struct wait_queue signalfd_wait;

/* Job control: stop/continue the group of `t`. */
void do_signal_stop(int sig);

#endif

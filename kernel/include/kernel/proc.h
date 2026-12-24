/*
 * proc.h: processes.
 *
 * A process is a thread group: one or more tasks sharing an address
 * space, open files and signal handlers.  Its PID is the leader's tid.
 * The leader stays around as a zombie until every thread has exited and
 * the parent has collected the status with wait4().
 *
 * Locking: `tasklist_lock` guards parent/child links, process groups and
 * sessions, and each group's thread list.  Signal state is under the
 * group's sighand->lock.  Take tasklist_lock first when both are needed.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_PROC_H
#define KERNEL_PROC_H

#include <kernel/signal.h>
#include <kernel/spinlock.h>
#include <kernel/task.h>
#include <kernel/timer.h>
#include <kernel/wait.h>

struct trap_frame;
struct tty;

/* Linux resource limits */
#define RLIMIT_CPU 0
#define RLIMIT_FSIZE 1
#define RLIMIT_DATA 2
#define RLIMIT_STACK 3
#define RLIMIT_CORE 4
#define RLIMIT_RSS 5
#define RLIMIT_NPROC 6
#define RLIMIT_NOFILE 7
#define RLIMIT_MEMLOCK 8
#define RLIMIT_AS 9
#define RLIMIT_LOCKS 10
#define RLIMIT_SIGPENDING 11
#define RLIMIT_MSGQUEUE 12
#define RLIMIT_NICE 13
#define RLIMIT_RTPRIO 14
#define RLIMIT_RTTIME 15
#define RLIM_NLIMITS 16
#define RLIM_INFINITY (~0ULL)

struct rlimit64 { uint64_t cur, max; };

struct user_ns;
/* Ids are the kernel's (the first user namespace's); a program sees them
 * through its user namespace's maps (kernel/proc/userns.c). */
struct cred {
    uint32_t uid, euid, suid, fsuid;
    uint32_t gid, egid, sgid, fsgid;
    int ngroups;
    uint32_t groups[16];
    /* capabilities (bit n: capability n), as Linux keeps them */
    uint64_t cap_inheritable, cap_permitted, cap_effective, cap_bset, cap_ambient;
    uint32_t securebits;            /* SECBIT_* */
    struct user_ns *user_ns;        /* NULL: the first namespace; counted reference otherwise */
};

/* What one thread group (process) shares. */
struct ptimer;
struct tgroup {
    int refs;
    int nr_threads;                 /* threads not yet exited */
    struct deck threads;            /* task->thread_node */
    struct task *leader;
    struct sigpending shared_pending;
    /* A shared signal is the thread's that complete_signal woke for it
     * (kernel/proc/signal.c), as on Linux: shared_owner[sig - 1] its tid,
     * shared_owned the signals that have one. */
    sigset_t shared_owned;
    int shared_owner[64];

    /* exit */
    bool exiting;                   /* exit_group or a fatal signal */
    int exit_status;                /* wait status for the whole group */
    struct task *execing;           /* thread running execve, survives de_thread */

    /* job control */
    int pgid, sid;
    struct tty *tty;                /* controlling terminal */
    int stop_signal;                /* group is stopped by this signal (0: running) */
    bool stop_unreported, cont_unreported;
    bool cld_continued;         /* parent not yet told about a SIGCONT */
    int stop_count;                 /* threads still to stop */

    struct cred cred;
    struct rlimit64 rlim[RLIM_NLIMITS];
    bool undumpable;                /* prctl(PR_SET_DUMPABLE, 0), or a set-user-id exec */
    bool subreaper;                 /* prctl(PR_SET_CHILD_SUBREAPER): adopts orphaned descendants */


    /* ITIMER_REAL / alarm() */
    struct ktimer real_timer;
    uint64_t real_interval_ns;

    /* POSIX timers (timer_create): kernel/sys/sys_time.c */
    struct ptimer *ptimers[32];

    /* accounting */
    uint64_t dead_utime, dead_stime;    /* threads that already exited */
    uint64_t child_utime, child_stime;  /* reaped children */

    struct wait_queue child_wait;   /* wait4() sleeps here */
    struct wait_queue thread_exit_wait;

    /* ptrace (kernel/proc/ptrace.c): the parent debugs this process */
    bool ptraced;
    struct task *pt_stopped;        /* the thread in a debugger stop */
    bool pt_unreported;             /* the parent has not seen that stop */
    int pt_sig;                     /* the signal that stopped it */
    int pt_resume;                  /* signal to go on with; -1: not yet */
    struct ksiginfo pt_info;
    struct wait_queue pt_wait;      /* threads waiting for their turn to stop */
    uint64_t dr[4], dr7;            /* hardware watchpoints, for every thread */

    /* the audit login: /proc/PID/loginuid and sessionid (pam_loginuid sets them at a
       login; ~0u: not set), inherited by children */
    uint32_t loginuid, sessionid;
};

extern spinlock_t tasklist_lock;
extern struct task *init_task;      /* PID 1: adopts orphans */

/* wait status encodings */
#define W_EXITCODE(ret, sig) ((ret) << 8 | (sig))
#define W_STOPCODE(sig) ((sig) << 8 | 0x7f)
#define W_CONTINUED 0xffff
#define WCOREFLAG 0x80

/* wait4 options */
#define WNOHANG 1
#define WUNTRACED 2
#define WSTOPPED 2
#define WEXITED 4
#define WCONTINUED 8
#define WNOWAIT 0x01000000
#define __WNOTHREAD 0x20000000
#define __WALL 0x40000000
#define __WCLONE 0x80000000

/* clone flags */
#define CSIGNAL 0x000000ff
#define CLONE_VM 0x00000100
#define CLONE_FS 0x00000200
#define CLONE_FILES 0x00000400
#define CLONE_SIGHAND 0x00000800
#define CLONE_PIDFD 0x00001000
#define CLONE_PTRACE 0x00002000
#define CLONE_VFORK 0x00004000
#define CLONE_PARENT 0x00008000
#define CLONE_THREAD 0x00010000
#define CLONE_NEWNS 0x00020000
#define CLONE_SYSVSEM 0x00040000
#define CLONE_SETTLS 0x00080000
#define CLONE_PARENT_SETTID 0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define CLONE_DETACHED 0x00400000
#define CLONE_UNTRACED 0x00800000
#define CLONE_CHILD_SETTID 0x01000000
#define CLONE_IO 0x80000000

static inline struct tgroup *tg(void) { return current->group; }
static inline int task_pid(struct task *t) { return t->tgid; }
static inline bool task_is_leader(struct task *t) { return t->tid == t->tgid; }

/* Start PID 1 from a program in the root file system. */
void proc_start_init(const char *path, char *const argv[], char *const envp[]);

/* clone/fork: returns the child's tid or -errno. */
int64_t do_clone(uint64_t flags, uint64_t newsp, uint64_t ptid, uint64_t ctid,
                 uint64_t tls, struct trap_frame *f);
/* execve from kernel strings or user pointers. */
/* i386 programs (sys_ia32.c): a clone's TLS from a user_desc, and the
 * thread's scratch area going with it. */
int ia32_clone_tls(struct task *child, uint64_t udesc);
void ia32_scratch_free(struct task *t, struct mm *mm);
int do_execve(const char *path, char *const *argv, char *const *envp, bool user,
              struct trap_frame *f);
/* exit of this thread; `status` is a wait status. */
__noreturn void do_exit(int status);
__noreturn void do_group_exit(int status);
int64_t do_wait4(int pid, int *ustatus, int options, void *urusage);
struct ksiginfo;
int64_t do_waitid(int idtype, int id, struct ksiginfo *uinfo, int options, void *urusage);

/* What do_wait found. */
enum { WAIT_EXITED, WAIT_STOPPED, WAIT_CONTINUED };
struct wait_result {
    int pid, status, why;
    uint32_t uid;
    uint64_t cu, cs;                /* the child's user and system ticks */
};

/* Called with tasklist_lock held when a group stops or continues. */
void notify_parent_stop(struct task *leader, int why, int sig);

struct tgroup *tgroup_new(void);
void tgroup_put(struct tgroup *g);
void ptimers_delete_all(struct tgroup *g);    /* timer_delete for each (exit, exec) */
uint64_t rlimit_cur(int which);

/* futex.c */
void futex_init(void);
void futex_wake(uint64_t uaddr, int nr);         /* CLONE_CHILD_CLEARTID at exit */
void futex_exit_robust_list(struct task *t);
/* SEM_UNDO adjustments of a process whose last thread is exiting (sys_ipc.c). */
void sem_exit(int tgid);

/* The pgid/sid of a process (by pid); -ESRCH if none. */
int proc_pgid(int pid);
bool pgrp_exists_in_session(int pgid, int sid);
int pgrp_is_orphaned(int pgid);

/* Enter user mode for the first time with frame f (never returns). */
__noreturn void enter_user(struct trap_frame *f);

#endif

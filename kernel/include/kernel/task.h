/*
 * task.h: the schedulable unit.
 *
 * A task is a kernel thread, or one thread of a user process.  Tasks of a
 * process share its address space (mm) and open files; `tgid` names the
 * process (what user space calls the PID), `tid` the thread.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_TASK_H
#define KERNEL_TASK_H

#include <kernel/deck.h>
#include <kernel/timer.h>
#include <kernel/types.h>
#include <kernel/signal.h>
#include <kernel/spinlock.h>

enum task_state {
    TASK_RUNNING,       /* running, or ready on a run queue */
    TASK_SLEEPING,      /* blocked; woken by wake_up_task() or a signal */
    TASK_UNINTERRUPTIBLE, /* blocked; signals do not wake it */
    TASK_STOPPED,       /* stopped by a signal or the debugger */
    TASK_ZOMBIE,        /* exited, waiting for the parent to reap it */
    TASK_DEAD,          /* finished, resources freed after the switch */
};

#define TASK_NAME_LEN 16

struct mm;
struct files;
struct fs_ctx;
struct tgroup;
struct sighand;
struct rr_task;
struct completion;

/* One task's place in a wait queue.  Every task has one built in; poll()
 * allocates more so a task can wait on several queues at once. */
struct wait_entry {
    struct deck_node node;
    struct task *task;
    void (*wake)(struct wait_entry *e);     /* NULL: wake_up_task(task) */
    void *data;
    bool keep;      /* stays queued when woken (poll); never counts toward wake_up_one */
};

struct task {
    /* -- scheduling -- */
    uint64_t kernel_rsp;            /* saved stack pointer while switched out */
    struct deck_node rq_node;       /* run queue position */
    volatile int state;
    volatile bool on_cpu;           /* still executing on some CPU */
    int cpu;                        /* run queue it belongs to */
    uint64_t affinity;              /* CPUs it may run on (sched_setaffinity); 0: any */
    int slice;                      /* ticks left in the current slice */
    /* The policy and its priorities (sched.c): SCHED_NORMAL, _BATCH and
     * _IDLE share the CPU by weight (from the nice value); SCHED_FIFO and
     * _RR run before them, by rt_priority. */
    int policy;
    int rt_priority;                /* 1..99 for FIFO and RR, 0 for the others */
    int nice;                       /* -20..19, kept while it is real-time too */
    bool reset_on_fork;             /* SCHED_RESET_ON_FORK: children start normal */
    uint32_t weight;                /* CPU share of the normal policies; nice 0 is 1024 */
    uint32_t slice_carry;           /* part of a tick owed from earlier slices, 1/1024ths */
    int turn_ticks;                 /* ticks run since its slice was last given */
    uint64_t slice_start;           /* jiffies when it was given */
    uint32_t flags;
    uint64_t runtime_ticks;
    uint64_t switches;

    /* -- lifetime -- */
    int usage;                      /* references (get_task/put_task); memory freed at 0 */
    spinlock_t alloc_lock;          /* task_lock(): mm, files, fs, group, sighand, name change under it */

    /* -- identity -- */
    int tid, tgid;
    char name[TASK_NAME_LEN];
    struct deck_node pid_node;      /* pid hash bucket */

    /* -- stacks and CPU state -- */
    void *kstack;                   /* base of the kernel stack (vmalloc) */
    void *lkpi;                     /* the linuxkpi's struct task_struct (kernel/linux/bridge.c), or NULL */
    uint64_t kstack_top;
    void *fpu;                      /* XSAVE/FXSAVE area, user tasks only */
    uint64_t fs_base;
    struct trap_frame *uregs;       /* user registers at kernel entry */
    int32_t sysno;                  /* the system call it is in, -1 when none (/proc/<pid>/syscall) */

    /* -- process -- */
    struct mm *mm;
    struct files *files;
    struct fs_ctx *fs;
    struct tgroup *group;           /* the process this thread belongs to */
    struct deck_node thread_node;   /* group->threads */
    struct task *parent;            /* process leader that gets SIGCHLD */
    struct deck children;           /* process leaders forked by this process */
    struct deck_node sibling;
    int exit_signal;                /* sent to the parent on exit (SIGCHLD; 0 for threads) */
    int exit_code;                  /* wait status encoding */
    uint64_t set_child_tid;         /* CLONE_CHILD_SETTID address */
    uint64_t clear_child_tid;       /* CLONE_CHILD_CLEARTID address */
    uint64_t robust_list;           /* set_robust_list head (futex owner death) */
    int pdeath_signal;              /* prctl(PR_SET_PDEATHSIG) */
    uint64_t user_gs_base;
    /* The user's data selectors (0 for 64-bit programs; 32-bit code needs
     * DS, ES and FS valid), switched with the task (sched.c). */
    uint16_t user_ds, user_es, user_fs;
    /* i386 programs: GS selects one of the thread's TLS descriptors, which go
     * into the CPU's GDT when it runs (set_thread_area, gdt.c). */
    uint16_t user_gs;
    uint64_t tls[3];
    uint64_t ia32_scratch;          /* where its i386 calls convert (sys_ia32.c), 0 for none yet */
    uint64_t utime_ticks, stime_ticks;
    uint64_t start_ns;              /* monotonic time at creation */

    /* -- signals -- */
    struct sighand *sighand;
    sigset_t blocked;
    sigset_t sigwait_set;           /* in rt_sigtimedwait: these are being waited for, not fatal */
    sigset_t saved_mask;            /* restored after sigsuspend/ppoll */
    bool restore_mask;
    struct sigpending pending;      /* sent to this thread only */
    uint64_t altstack_sp, altstack_size;
    int altstack_flags;
    bool stop_pending;              /* group stop asked; guarded by sighand->lock */

    struct completion *vfork_done;  /* parent waits on this after vfork */

    /* -- sandboxing (kernel/proc/seccomp.c) -- */
    int seccomp_mode;               /* SECCOMP_MODE_* */
    struct seccomp_filter *seccomp_filter;  /* newest filter of the chain (counted) */
    bool no_new_privs;              /* prctl(PR_SET_NO_NEW_PRIVS): execve never gains privileges */
    struct landlock_domain *landlock;   /* Landlock layers (kernel/proc/landlock.c, counted); NULL: none */

    /* -- namespaces (kernel/proc/nsproxy.c, pidns.c) -- */
    struct nsproxy *nsproxy;        /* NULL: the first of each */
    struct pid_ns *pid_ns;          /* where its pid lives; NULL: the first */
    int pid_nrs[32];                /* its number in the namespace at level i + 1 */


    /* -- system calls -- */
    struct restart_block {
        int64_t (*fn)(struct restart_block *r);
        uint64_t arg[4];
    } restart;

    /* -- waiting -- */
    struct wait_entry wait;         /* entry for wait_event() and friends */
    struct ktimer sleep_timer;
    struct hrtimer hr_sleep;        /* schedule_until_ns() */
    bool timed_out;

    /* -- record/replay -- */
    struct rr_task *rr;
    bool rr_reap;                   /* replayed child process: reap at exit */
    uint64_t dr6;                   /* debug status at the last #DB */

    /* kernel thread entry */
    void (*kfn)(void *);
    void *karg;
};

#define TF_KTHREAD      (1u << 0)   /* never enters user mode */
#define TF_IDLE         (1u << 1)
#define TF_NEED_FPU_INIT (1u << 2)

static inline struct task *current_task(void)
{
    struct task *t;
    __asm__ volatile("movq %%gs:24, %0" : "=r"(t));
    return t;
}
#define current current_task()

/* task_lock guards the pointers other tasks read through /proc: mm, files,
 * fs, group, sighand and name.  It is a leaf lock (nothing is taken inside it). */
static inline void task_lock(struct task *t) { spin_lock(&t->alloc_lock); }
static inline void task_unlock(struct task *t) { spin_unlock(&t->alloc_lock); }

#endif

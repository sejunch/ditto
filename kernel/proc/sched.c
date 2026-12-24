/*
 * sched.c: the deck scheduler.
 *
 * Each CPU has one run queue, and the run queue is a deck (a double-ended
 * queue), the structure at the centre of 천세준's deque CPU and DeckOS.
 * Both ends mean something:
 *
 *   front  tasks that should run next: a task woken from sleep that still
 *          has time left in its slice (typically interactive: a shell that
 *          was waiting for a key), and a task whose sleep was cancelled.
 *   back   tasks that used their whole slice (CPU-bound work), tasks that
 *          yield, and new tasks.
 *
 * The CPU always takes the front.  A task can only jump the queue with
 * time it has not used yet, so a task that sleeps and wakes over and over
 * gets at most one slice ahead of the others before it goes to the back
 * with a fresh slice: interactive tasks answer at once, and nothing
 * starves.  An idle CPU will take work from the back of a busy CPU's deck
 * (the work that is least urgent and coldest in that CPU's cache).
 *
 * The kernel is not preemptible: a task switches only when it blocks or
 * when it returns to user mode with need_resched set.  Long kernel loops
 * call cond_resched().
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/rr.h>
#include <kernel/ptrace.h>
#include <kernel/sched.h>
#include <kernel/seccomp.h>
#include <kernel/landlock.h>
#include <kernel/nsproxy.h>
#include <kernel/pidns.h>

#include <kernel/wait.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/slab.h>
#include <kernel/time.h>
#include <kernel/vmm.h>
#include <arch/cpu.h>
#include <arch/fpu.h>
#include <arch/percpu.h>
#include <arch/smp.h>
#include <arch/trap.h>
#include <lib/format.h>
#include <lib/string.h>

static void load_user_state(struct task *t);

#define TF_YIELD (1u << 8)

extern void context_switch(uint64_t *save_rsp, uint64_t load_rsp);
extern char task_trampoline[];

struct runq {
    spinlock_t lock;
    struct deck queue;
    int nr;                         /* tasks on the deck */
    struct task *idle;
    struct task *switch_from;       /* the task being switched away from */
    uint64_t switches;
};

static struct runq runqs[MAX_CPUS];

#define BALANCE_TICKS 8          /* how often a busy CPU looks at the others */
static void balance(int me);

/* ---- pids and the task table ---- */

#define PID_HASH 64

static uint64_t pid_bitmap[PID_MAX / 64];
static int last_pid;
static struct deck pid_hash[PID_HASH];
static spinlock_t tasks_lock = SPINLOCK_INIT("tasks");
static int ntasks;

int alloc_pid(void)
{
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    for (int i = 1; i <= PID_MAX; i++) {
        int pid = (last_pid + i) % PID_MAX;
        if (pid == 0) continue;
        if (!(pid_bitmap[pid / 64] & (1ULL << (pid % 64)))) {
            pid_bitmap[pid / 64] |= 1ULL << (pid % 64);
            last_pid = pid;
            spin_unlock_irqrestore(&tasks_lock, f);
            return pid;
        }
    }
    spin_unlock_irqrestore(&tasks_lock, f);
    return -EAGAIN;
}

void free_pid(int pid)
{
    if (pid <= 0 || pid >= PID_MAX) return;
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    pid_bitmap[pid / 64] &= ~(1ULL << (pid % 64));
    spin_unlock_irqrestore(&tasks_lock, f);
}

static void hash_add(struct task *t)
{
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    deck_push_back(&pid_hash[t->tid % PID_HASH], &t->pid_node);
    ntasks++;
    spin_unlock_irqrestore(&tasks_lock, f);
}

int task_count(void) { return ntasks; }

static void hash_del(struct task *t)
{
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    if (deck_node_linked(&t->pid_node)) {
        deck_remove(&pid_hash[t->tid % PID_HASH], &t->pid_node);
        ntasks--;
    }
    spin_unlock_irqrestore(&tasks_lock, f);
}

struct task *get_task(struct task *t)
{
    if (t) __atomic_add_fetch(&t->usage, 1, __ATOMIC_RELAXED);
    return t;
}

void put_task(struct task *t)
{
    if (!t || __atomic_sub_fetch(&t->usage, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (t->kstack) vfree(t->kstack);
    if (t->fpu) kfree(t->fpu);
    seccomp_release(t);
    if (t->landlock) landlock_exit(t);     /* a clone that failed: exit let go of it otherwise */
    kfree(t);
}

struct task *get_task_by_tid(int tid)
{
    struct task *found = NULL;
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &pid_hash[tid % PID_HASH]) {
        struct task *t = deck_entry(pos, struct task, pid_node);
        if (t->tid == tid) { found = get_task(t); break; }
    }
    spin_unlock_irqrestore(&tasks_lock, f);
    return found;
}

static struct task *find_locked(int tid)
{
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &pid_hash[tid % PID_HASH]) {
        struct task *t = deck_entry(pos, struct task, pid_node);
        if (t->tid == tid) return t;
    }
    return NULL;
}

int next_process_pid(int from)
{
    if (from < 1) from = 1;
    int found = -1;
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    for (int pid = from; pid < PID_MAX && found < 0; pid++) {
        if (!(pid_bitmap[pid / 64] >> (pid % 64))) { pid |= 63; continue; }
        if (!(pid_bitmap[pid / 64] & (1ULL << (pid % 64)))) continue;
        struct task *t = find_locked(pid);
        if (t && t->tid == t->tgid) found = pid;
    }
    spin_unlock_irqrestore(&tasks_lock, f);
    return found;
}

int last_pid_allocated(void) { return last_pid; }

struct task *task_by_tid(int tid)
{
    struct task *found = NULL;
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    struct deck_node *pos, *tmp;
    deck_for_each(pos, tmp, &pid_hash[tid % PID_HASH]) {
        struct task *t = deck_entry(pos, struct task, pid_node);
        if (t->tid == tid) { found = t; break; }
    }
    spin_unlock_irqrestore(&tasks_lock, f);
    return found;
}

void for_each_task(void (*fn)(struct task *, void *), void *arg)
{
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    for (int b = 0; b < PID_HASH; b++) {
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &pid_hash[b])
            fn(deck_entry(pos, struct task, pid_node), arg);
    }
    spin_unlock_irqrestore(&tasks_lock, f);
}

int nr_tasks(void) { return ntasks; }

/* ---- allocation ---- */

struct task *task_alloc(const char *name)
{
    struct task *t = kzalloc(sizeof *t);
    if (!t) return NULL;
    t->kstack = vmalloc(KSTACK_SIZE);
    if (!t->kstack) { kfree(t); return NULL; }
    t->kstack_top = (uint64_t)t->kstack + KSTACK_SIZE;
    strlcpy(t->name, name, sizeof t->name);
    t->sysno = -1;
    t->state = TASK_SLEEPING;       /* not runnable until woken */
    t->usage = 1;
    t->alloc_lock = (spinlock_t)SPINLOCK_INIT("task");
    t->slice = SLICE_TICKS;
    t->cpu = (int)this_cpu()->id;   /* start near the parent */
    if (this_cpu()->curr) t->affinity = this_cpu()->curr->affinity;     /* and where it may run */
    deck_node_init(&t->rq_node);
    deck_node_init(&t->pid_node);
    deck_node_init(&t->sibling);
    deck_init(&t->children);
    deck_node_init(&t->wait.node);
    t->wait.task = t;
    return t;
}

/* Processes drop their group and signal-handler references here. */
__attribute__((weak)) void process_free(struct task *t) { (void)t; }

/* The task is gone: it can no longer be found or scheduled.  Its memory
 * stays until the last get_task() reference is dropped (/proc readers). */
void task_free(struct task *t)
{
    hash_del(t);
    process_free(t);
    ns_exit(t);
    if (t->tid > 0) free_pid(t->tid);
    put_task(t);
}

/* The first switch into a task pops these and returns into the trampoline.
 * A user task keeps its trap frame at the very top of the stack, so the
 * kernel part starts below it. */
void task_prepare_stack(struct task *t, void (*entry)(void *), void *arg)
{
    uint64_t *sp = (uint64_t *)(t->uregs ? (uint64_t)t->uregs : t->kstack_top - 16);
    *--sp = (uint64_t)task_trampoline;
    *--sp = 0;                      /* rbp */
    *--sp = (uint64_t)entry;        /* rbx */
    *--sp = (uint64_t)arg;          /* r12 */
    *--sp = 0;                      /* r13 */
    *--sp = 0;                      /* r14 */
    *--sp = 0;                      /* r15 */
    t->kernel_rsp = (uint64_t)sp;
}

/* ---- run queue policy ---- */

/* Put a runnable task on its deck.  `woken`: it is coming back from sleep. */
static void enqueue(struct runq *rq, struct task *t, bool woken)
{
    if (t->flags & TF_IDLE) return;
    if (t->flags & TF_YIELD) {
        t->flags &= ~TF_YIELD;
        t->slice = SLICE_TICKS;
        deck_push_back(&rq->queue, &t->rq_node);
        rq->nr++;
    } else if (t->slice > 0 && woken) {
        deck_push_front(&rq->queue, &t->rq_node);   /* unused time: run soon */
        rq->nr++;
    } else if (t->slice > 0) {
        deck_push_front(&rq->queue, &t->rq_node);   /* cancelled sleep */
        rq->nr++;
    } else {
        t->slice = SLICE_TICKS;
        deck_push_back(&rq->queue, &t->rq_node);    /* used it all: wait a turn */
        rq->nr++;
    }
}

static void kick_cpu(int cpu)
{
    struct cpu *c = &cpus[cpu];
    struct runq *rq = &runqs[cpu];
    if (c->curr == rq->idle || !c->curr) {
        c->need_resched = true;
        /* A remote idle CPU is halted; the reschedule IPI wakes it. */
        if (cpu != (int)this_cpu()->id && c->online && c->curr) smp_send_resched(cpu);
    }
}

/* Recorded programs stay on CPU 0: replaying them needs their threads to
 * take turns exactly as they did, which one CPU guarantees.  Kernel threads
 * stay there too: they never go back to user mode, so on another CPU a long
 * kernel loop would keep the kernel lock, and with it the timer wheel that
 * only CPU 0 turns. */
static bool pinned_to_0(const struct task *t) { return t->rr != NULL || (t->flags & (TF_KTHREAD | TF_IDLE)) == TF_KTHREAD; }

/* Whether a task may run on a CPU: CPU 0 alone for the pinned ones, else
 * the CPUs sched_setaffinity left it (all when it never asked). */
static bool allowed(const struct task *t, int cpu)
{
    if (pinned_to_0(t)) return cpu == 0;
    return !t->affinity || (cpu < 64 && (t->affinity >> cpu & 1));
}

static bool cpu_is_idle(int cpu)
{
    return cpus[cpu].curr == runqs[cpu].idle && deck_empty(&runqs[cpu].queue);
}

/* How many tasks a CPU has: the one it runs and the ones that wait.  Read
 * without locks: a hint for placing tasks, never more. */
static int cpu_load(int cpu)
{
    int nr = __atomic_load_n(&runqs[cpu].nr, __ATOMIC_RELAXED);
    return nr + (cpus[cpu].curr != runqs[cpu].idle);
}

/* Where a task that becomes runnable should wait: its own CPU if that is
 * idle (its cache is warm), else any idle CPU, else the least busy one,
 * its own when that is as good. */
static int select_cpu(struct task *t)
{
    if (pinned_to_0(t)) return 0;
    int home = t->cpu < cpu_count ? t->cpu : 0;
    if (!allowed(t, home))
        for (int i = 0; i < cpu_count; i++)
            if (allowed(t, i)) { home = i; break; }
    if (cpu_count == 1 || cpu_is_idle(home)) return home;
    for (int k = 1; k < cpu_count; k++) {
        int i = (home + k) % cpu_count;
        if (allowed(t, i) && cpu_is_idle(i)) return i;
    }
    int best = home, least = cpu_load(home);
    for (int k = 1; k < cpu_count; k++) {
        int i = (home + k) % cpu_count;
        if (!allowed(t, i)) continue;
        int l = cpu_load(i);
        if (l < least) { best = i; least = l; }
    }
    return best;
}

/* sched_setaffinity: mask holds online CPUs only and is not empty.  A
 * running task that may no longer stay where it is moves at its next
 * switch, which is asked for now. */
void sched_set_affinity(struct task *t, uint64_t mask)
{
    uint64_t all = cpu_count >= 64 ? ~0ULL : (1ULL << cpu_count) - 1;
    t->affinity = (mask & all) == all ? 0 : mask & all;
    if (t == current && !allowed(t, (int)this_cpu()->id)) this_cpu()->need_resched = true;
}

uint64_t sched_get_affinity(const struct task *t)
{
    uint64_t all = cpu_count >= 64 ? ~0ULL : (1ULL << cpu_count) - 1;
    return t->affinity ? t->affinity & all : all;
}

bool wake_up_task(struct task *t)
{
    return wake_up_state(t, WAKE_SLEEPING | WAKE_UNINTERRUPTIBLE);
}

/* All of this runs under the kernel lock (smp.h), so a task's CPU and
 * state cannot change under us; the run queue locks order the rest. */
bool wake_up_state(struct task *t, unsigned states)
{
    uint64_t f = irq_save();
    bool woke = false;
    if ((unsigned)t->state < 32 && (states & (1u << t->state))) {
        t->state = TASK_RUNNING;
        /* Still on its CPU (it has not finished switching out, or not even
         * started): it will see TASK_RUNNING in schedule() and stay. */
        if (!t->on_cpu) {
            int cpu = select_cpu(t);
            struct runq *rq = &runqs[cpu];
            spin_lock(&rq->lock);
            t->cpu = cpu;
            enqueue(rq, t, true);
            kick_cpu(cpu);
            spin_unlock(&rq->lock);
        }
        woke = true;
    }
    irq_restore(f);
    return woke;
}

void wake_up_new(struct task *t)
{
    t->cpu = select_cpu(t);
    struct runq *rq = &runqs[t->cpu];
    uint64_t f = spin_lock_irqsave(&rq->lock);
    t->state = TASK_RUNNING;
    t->slice = SLICE_TICKS;
    deck_push_back(&rq->queue, &t->rq_node);
    rq->nr++;
    kick_cpu(t->cpu);
    spin_unlock_irqrestore(&rq->lock, f);
}

/* ---- switching ---- */

__attribute__((weak)) void arch_switch_mm(struct task *prev, struct task *next)
{
    (void)prev; (void)next;
}

/* Runs on the next task's stack right after the switch, lock still held. */
static void finish_switch(struct runq *rq)
{
    struct task *last = rq->switch_from;
    rq->switch_from = NULL;
    last->on_cpu = false;
    if (last->state == TASK_DEAD) {
        /* Its stack is no longer in use; free it now. */
        spin_unlock(&rq->lock);
        task_free(last);
        spin_lock(&rq->lock);
    }
}

/* Called from task_trampoline: the first code a new task runs. */
void sched_finish_switch_from_new(void);
void sched_finish_switch_from_new(void)
{
    struct runq *rq = &runqs[this_cpu()->id];
    finish_switch(rq);
    spin_unlock(&rq->lock);
    sti();
}

void schedule(void)
{
    struct cpu *c = this_cpu();
    struct runq *rq = &runqs[c->id];
    uint64_t flags = irq_save();
    spin_lock(&rq->lock);

    if (!bkl_held())
        panic("schedule() on CPU %u without the kernel lock", c->id);

    struct task *prev = c->curr;
    c->need_resched = false;
    if (prev->state == TASK_RUNNING) {
        if (!allowed(prev, (int)c->id)) {
            /* Recording started while it ran here, or its affinity changed:
             * send it where it may run.  It stays on_cpu until the switch
             * below is over, and that CPU cannot look before this one lets
             * the kernel lock go. */
            int to = select_cpu(prev);
            spin_lock(&runqs[to].lock);
            prev->cpu = to;
            enqueue(&runqs[to], prev, false);
            kick_cpu(to);
            spin_unlock(&runqs[to].lock);
        } else {
            enqueue(rq, prev, false);
        }
    }

    struct deck_node *n = deck_pop_front(&rq->queue);
    if (n) rq->nr--;
    struct task *next = n ? deck_entry(n, struct task, rq_node) : rq->idle;

    if (next == prev) {
        spin_unlock(&rq->lock);
        irq_restore(flags);
        return;
    }

    next->on_cpu = true;
    next->cpu = (int)c->id;
    rq->switches++;
    next->switches++;
    rq->switch_from = prev;

    arch_switch_mm(prev, next);
    if (prev->fpu) fpu_save(prev->fpu);
    if (next->fpu) fpu_restore(next->fpu);
    ptrace_load_debugregs(next);
    if (prev->mm) task_sync_user_state(prev);
    if (next->mm) load_user_state(next);
    c->tss.rsp[0] = next->kstack_top;
    c->kernel_rsp = next->kstack_top;
    c->curr = next;

    context_switch(&prev->kernel_rsp, next->kernel_rsp);

    /* Back on prev's stack, possibly much later and on another CPU. */
    c = this_cpu();
    rq = &runqs[c->id];
    finish_switch(rq);
    spin_unlock(&rq->lock);
    irq_restore(flags);
}

/* A user task's data selectors and, where user code can change them
 * itself (FSGSBASE), its FS and GS bases: the CPU holds them while it runs. */
void task_sync_user_state(struct task *t)
{
    uint16_t ds, es, fs, gs;
    __asm__ volatile("movw %%ds, %0\n\tmovw %%es, %1\n\tmovw %%fs, %2\n\tmovw %%gs, %3"
                     : "=r"(ds), "=r"(es), "=r"(fs), "=r"(gs));
    t->user_ds = ds;
    t->user_es = es;
    t->user_fs = fs;
    t->user_gs = gs;                /* i386 TLS; the kernel never loads GS itself */
    if (fsgsbase_enabled) {
        t->fs_base = rdmsr(MSR_FS_BASE);
        /* In the kernel the user's GS base sits in KERNEL_GS_BASE (swapgs). */
        t->user_gs_base = rdmsr(MSR_KERNEL_GS_BASE);
    }
}

static void load_user_state(struct task *t)
{
    uint16_t ds, es, fs;
    __asm__ volatile("movw %%ds, %0\n\tmovw %%es, %1\n\tmovw %%fs, %2" : "=r"(ds), "=r"(es), "=r"(fs));
    if (ds != t->user_ds) __asm__ volatile("movw %0, %%ds" :: "r"(t->user_ds));
    if (es != t->user_es) __asm__ volatile("movw %0, %%es" :: "r"(t->user_es));
    /* loading FS sets its base from the descriptor: the base comes after */
    if (fs != t->user_fs) __asm__ volatile("movw %0, %%fs" :: "r"(t->user_fs));
    wrmsr(MSR_FS_BASE, t->fs_base);
    /* i386 TLS: the thread's descriptors, then GS (its base comes with it) */
    tls_load(t);
    uint16_t gs;
    __asm__ volatile("movw %%gs, %0" : "=r"(gs));
    if (gs != t->user_gs) set_user_gs(t, t->user_gs);
    wrmsr(MSR_KERNEL_GS_BASE, t->user_gs ? tls_base(t, t->user_gs) : t->user_gs_base);
}

void yield(void)
{
    current->flags |= TF_YIELD;
    schedule();
}

bool need_resched(void) { return this_cpu()->need_resched; }

void cond_resched(void)
{
    if (this_cpu()->need_resched) schedule();
    bkl_yield();
}

/* Timer tick, interrupts off. */
/* ---- load average ----
 *
 * The classic exponentially decaying averages of the number of tasks
 * running, waiting to run or in uninterruptible sleep, sampled every five
 * seconds, in fixed point (Linux's constants, so `uptime` reads the same).
 */

uint64_t total_forks;
static uint64_t loadavg[3];
#define LOAD_FREQ (5 * HZ + 1)
#define EXP_1  1884     /* FIXED_1 / exp(5s / 1 min) */
#define EXP_5  2014
#define EXP_15 2037

int nr_running(void)
{
    int n = 0;
    for (int c = 0; c < cpu_count; c++) {
        n += (int)deck_count(&runqs[c].queue);
        struct task *cur = cpus[c].curr;
        if (cur && !(cur->flags & TF_IDLE)) n++;
    }
    return n;
}

int nr_uninterruptible(void)
{
    int n = 0;
    uint64_t f = spin_lock_irqsave(&tasks_lock);
    for (int b = 0; b < PID_HASH; b++) {
        struct deck_node *pos, *tmp;
        deck_for_each(pos, tmp, &pid_hash[b]) {
            struct task *t = deck_entry(pos, struct task, pid_node);
            if (t->state == TASK_UNINTERRUPTIBLE && !(t->flags & TF_KTHREAD)) n++;
        }
    }
    spin_unlock_irqrestore(&tasks_lock, f);
    return n;
}

static uint64_t calc_load(uint64_t load, uint64_t exp, uint64_t active)
{
    uint64_t newload = load * exp + active * (FIXED_1 - exp);
    if (active >= load) newload += FIXED_1 - 1;
    return newload / FIXED_1;
}

static void sample_load(void)
{
    uint64_t active = (uint64_t)(nr_running() + nr_uninterruptible()) * FIXED_1;
    loadavg[0] = calc_load(loadavg[0], EXP_1, active);
    loadavg[1] = calc_load(loadavg[1], EXP_5, active);
    loadavg[2] = calc_load(loadavg[2], EXP_15, active);
}

void get_loadavg(uint64_t avg[3])
{
    for (int i = 0; i < 3; i++) avg[i] = __atomic_load_n(&loadavg[i], __ATOMIC_RELAXED);
}

void scheduler_tick(bool user)
{
    struct cpu *c = this_cpu();
    static uint64_t next_sample = LOAD_FREQ;
    if (c->id == 0 && jiffies >= next_sample) {
        next_sample = jiffies + LOAD_FREQ;
        sample_load();
    }
    struct task *t = c->curr;
    if (!t) return;
    t->runtime_ticks++;
    if (user) { t->utime_ticks++; c->user_ticks++; }
    else if (!(t->flags & TF_IDLE)) { t->stime_ticks++; c->system_ticks++; }
    if (t->flags & TF_IDLE) {
        c->idle_ticks++;
        if (!deck_empty(&runqs[c->id].queue)) c->need_resched = true;
    } else if (--t->slice <= 0) {
        c->need_resched = true;
    }
    if (cpu_count > 1 && (jiffies + c->id) % BALANCE_TICKS == 0 && !(t->flags & TF_IDLE))
        balance((int)c->id);
}

/* ---- sleeping ---- */

static void sleep_timeout_fn(struct ktimer *tm)
{
    struct task *t = tm->data;
    t->timed_out = true;
    wake_up_task(t);
}

uint64_t schedule_timeout(uint64_t ticks)
{
    struct task *t = current;
    ktimer_init(&t->sleep_timer, sleep_timeout_fn, t);
    t->timed_out = false;
    uint64_t deadline = jiffies + ticks;
    ktimer_arm(&t->sleep_timer, ticks);
    schedule();
    ktimer_cancel(&t->sleep_timer);
    return jiffies >= deadline ? 0 : deadline - jiffies;
}

static void hr_sleep_fn(struct hrtimer *tm)
{
    struct task *t = tm->data;
    t->timed_out = true;
    wake_up_task(t);
}

/* Like schedule_timeout(), but to a CLOCK_MONOTONIC time in nanoseconds,
 * kept to within the timer's precision instead of rounded up to a tick.
 * The caller has set its state.  Returns true once the time has come. */
bool schedule_until_ns(uint64_t deadline_ns)
{
    struct task *t = current;
    hrtimer_init(&t->hr_sleep, hr_sleep_fn, t);
    t->timed_out = false;
    hrtimer_arm(&t->hr_sleep, deadline_ns);
    schedule();
    hrtimer_cancel(&t->hr_sleep);
    return clock_monotonic_ns() >= deadline_ns;
}

void msleep(uint64_t ms)
{
    uint64_t left = ms_to_ticks(ms);
    while (left) {
        current->state = TASK_UNINTERRUPTIBLE;
        left = schedule_timeout(left);
    }
}

/* ---- kernel threads ---- */

int task_register(struct task *t)
{
    int pid = alloc_pid();
    if (pid < 0) return pid;
    t->tid = pid;
    hash_add(t);
    return pid;
}

struct task *kthread_create(void (*fn)(void *), void *arg, const char *name)
{
    struct task *t = task_alloc(name);
    if (!t) return NULL;
    int pid = alloc_pid();
    if (pid < 0) { task_free(t); return NULL; }
    t->tid = t->tgid = pid;
    t->flags |= TF_KTHREAD;
    t->kfn = fn;
    t->karg = arg;
    task_prepare_stack(t, fn, arg);
    hash_add(t);
    return t;
}

struct task *kthread_run(void (*fn)(void *), void *arg, const char *name)
{
    struct task *t = kthread_create(fn, arg, name);
    if (t) wake_up_new(t);
    return t;
}

/* Processes override this to become zombies and notify the parent. */
__attribute__((weak)) void process_exit(struct task *t, int code)
{
    (void)code;
    t->state = TASK_DEAD;
}

__noreturn void task_exit(int code)
{
    struct task *t = current;
    cli();
    process_exit(t, code);
    schedule();
    panic("task_exit: dead task %d rescheduled", t->tid);
}

/* ---- idle and init ---- */

/* Is a task waiting on another CPU's deck?  A quick look without locks;
 * steal() looks properly. */
static bool others_waiting(int me)
{
    for (int i = 0; i < cpu_count; i++)
        if (i != me && !deck_empty(&runqs[i].queue)) return true;
    return false;
}

/* Take the least urgent task (the back of the deck) from another CPU.
 * Kernel lock held, interrupts off. */
static bool steal_from(int me, int from)
{
    struct runq *rq = &runqs[from];
    if (deck_empty(&rq->queue)) return false;
    struct task *got = NULL;
    spin_lock(&rq->lock);
    for (struct deck_node *n = deck_back(&rq->queue); n && n != &rq->queue.head; n = n->prev) {
        struct task *t = deck_entry(n, struct task, rq_node);
        if (allowed(t, me) && !t->on_cpu) {
            deck_remove(&rq->queue, n);
            rq->nr--;
            got = t;
            break;
        }
    }
    spin_unlock(&rq->lock);
    if (!got) return false;
    struct runq *mine = &runqs[me];
    spin_lock(&mine->lock);
    got->cpu = me;
    deck_push_front(&mine->queue, &got->rq_node);
    mine->nr++;
    spin_unlock(&mine->lock);
    __atomic_add_fetch(&smp_stats.steals, 1, __ATOMIC_RELAXED);
    return true;
}

static bool steal(int me)
{
    for (int k = 1; k < cpu_count; k++)
        if (steal_from(me, (me + k) % cpu_count)) return true;
    return false;
}

/* Every few ticks a busy CPU looks for one with two tasks more than it has
 * and takes one: tasks placed when every CPU was busy spread out once one
 * has room.  The margin of two keeps a task from going back and forth. */
static void balance(int me)
{
    int mine = cpu_load(me), busiest = -1, most = mine + 1;
    for (int k = 1; k < cpu_count; k++) {
        int i = (me + k) % cpu_count;
        int l = cpu_load(i);
        if (l > most) { busiest = i; most = l; }
    }
    if (busiest >= 0) steal_from(me, busiest);
}

/* The idle task never holds the kernel lock while it waits: it takes the
 * lock only to run the scheduler and lets it go when nothing else runs. */
__noreturn void cpu_idle(void)
{
    struct cpu *c = this_cpu();
    cli();
    bkl_leave_user();               /* the boot context held it */
    for (;;) {
        cli();
        bool work = !deck_empty(&runqs[c->id].queue) || c->need_resched;
        if (work) {
            bkl_enter();
        } else if (cpu_count > 1 && others_waiting((int)c->id)) {
            bkl_enter();
            work = steal((int)c->id);
            if (!work) bkl_exit();
        }
        if (!work) {
            __asm__ volatile("sti; hlt" ::: "memory");   /* atomic: no lost wakeup */
            continue;
        }
        sti();
        schedule();
        cli();
        bkl_exit();
    }
}

extern char boot_stack[], boot_stack_top[];

/* The task a CPU runs when nothing else can: for CPU 0 the boot context,
 * for the others the context smp.c starts them in. */
struct task *sched_make_idle(int cpu, void *stack, uint64_t stack_top)
{
    struct task *idle = kzalloc(sizeof *idle);
    if (!idle) return NULL;
    snprintf(idle->name, sizeof idle->name, "idle/%d", cpu);
    idle->flags = TF_KTHREAD | TF_IDLE;
    idle->state = TASK_RUNNING;
    idle->on_cpu = true;
    idle->cpu = cpu;
    idle->usage = 1;
    idle->kstack = stack;
    idle->kstack_top = stack_top;
    deck_node_init(&idle->rq_node);
    deck_node_init(&idle->pid_node);
    deck_node_init(&idle->sibling);
    deck_init(&idle->children);
    deck_node_init(&idle->wait.node);
    idle->wait.task = idle;
    runqs[cpu].idle = idle;
    cpus[cpu].curr = idle;
    cpus[cpu].idle_task = idle;
    cpus[cpu].tss.rsp[0] = stack_top;
    cpus[cpu].kernel_rsp = stack_top;
    return idle;
}

void sched_init(void)
{
    for (int i = 0; i < PID_HASH; i++) deck_init(&pid_hash[i]);
    for (int i = 0; i < MAX_CPUS; i++) {
        runqs[i].lock = (spinlock_t)SPINLOCK_INIT("run queue");
        deck_init(&runqs[i].queue);
        cpus[i].runq = &runqs[i];
    }

    /* The boot context becomes CPU 0's idle task. */
    if (!sched_make_idle(0, boot_stack, (uint64_t)boot_stack_top))
        panic("sched: no memory for the idle task");
    printk("sched: deck scheduler, %d ms slices\n", SLICE_TICKS * 1000 / HZ);
}

void sched_stats(uint64_t *switches, uint64_t *idle_ticks)
{
    uint64_t s = 0, i = 0;
    for (int c = 0; c < cpu_count; c++) {
        s += runqs[c].switches;
        i += cpus[c].idle_ticks;
    }
    *switches = s;
    *idle_ticks = i;
}

/* True if a system call left a restart code that must be resolved before
 * user mode sees it (even when the signal that caused it is gone). */
static bool restart_pending(const struct trap_frame *f)
{
    int64_t r = (int64_t)f->rax;
    return (int64_t)f->error == -1 && r <= -ERESTARTSYS && r >= -ERESTART_RESTARTBLOCK;
}

/* Last stop before user mode: reschedule and deliver signals until there
 * is nothing left to do.  Runs with interrupts off; sleeping is allowed. */
void trap_exit_to_user(struct trap_frame *f)
{
    struct task *t = current;
    for (;;) {
        if (this_cpu()->need_resched) {
            schedule();
            continue;
        }
        if (t->group && (signal_pending(t) || restart_pending(f) || t->restore_mask ||
                         (t->rr && rr_signal_due(t)))) {
            sti();
            signal_deliver(f);
            cli();
            /* A recorded program may hold back a pending signal until its
             * next system call; looking again would spin forever. */
            if (this_cpu()->need_resched || (t->rr ? rr_signal_due(t) : signal_pending(t))) continue;
        }
        break;
    }
}

/* execve by a non-leader thread: it takes over the leader's pid. */
void task_swap_tids(struct task *a, struct task *b)
{
    hash_del(a);
    hash_del(b);
    int tid = a->tid;
    a->tid = b->tid;
    b->tid = tid;
    pidns_swap(a, b);
    hash_add(a);
    hash_add(b);
}


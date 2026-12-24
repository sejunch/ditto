/*
 * syscall.c: the system-call table and dispatcher.
 *
 * syscall_entry (arch/x86_64/syscall.S) saves the user registers as a
 * trap frame and calls syscall_dispatch with interrupts off.  We run the
 * call with interrupts on, store the result in the frame's RAX, then do
 * the usual return-to-user work (rescheduling, signals, restarts).
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/printk.h>
#include <kernel/rr.h>
#include <kernel/seccomp.h>

#include <kernel/task.h>
#include <kernel/vm.h>
#include <kernel/wait.h>
#include "../fs/proc/procfs.h"
#include <arch/smp.h>
#include <arch/cpu.h>
#include <lib/string.h>

/* Every sys_* in kernel/sys and kernel/proc. */
#define X(name) int64_t sys_##name(void);
#include "syscall_list.inc"
#undef X

static const char *const names[NR_SYSCALLS] = {
#include "syscall_names.inc"
};

const char *syscall_name(uint64_t nr)
{
    return nr < NR_SYSCALLS && names[nr] ? names[nr] : "?";
}

/* Calls that need the trap frame itself. */
static int64_t sys_rt_sigreturn_wrap(void)
{
    struct trap_frame *f = current->uregs;
    int64_t r = sys_rt_sigreturn(f);
    f->error = (uint64_t)-2;            /* the restored RAX is not a syscall result */
    return r;
}

#define S(fn) ((syscall_fn)(void *)(fn))

static const syscall_fn table[NR_SYSCALLS] = {
#define X(name) [SYS_##name] = S(sys_##name),
#include "syscall_list.inc"
#undef X
    [SYS_rt_sigreturn] = S(sys_rt_sigreturn_wrap),
};

bool syscall_trace_all;
bool syscall_trace_quiet;           /* strace_quiet: leave out the clock and getpid, which programs call most */
static char trace_only[128];        /* ",a,b," or empty for everything */

void syscall_trace_only(const char *names)
{
    size_t n = strlen(names);
    if (n + 3 > sizeof trace_only) n = sizeof trace_only - 3;
    trace_only[0] = ',';
    memcpy(trace_only + 1, names, n);
    trace_only[n + 1] = ',';
    trace_only[n + 2] = 0;
}

/* /proc/ditto/strace: "off", "on" or the programs traced ("a,b"). */
void syscall_trace_set(const char *spec)
{
    if (!strcmp(spec, "off") || !strcmp(spec, "0") || !spec[0]) {
        syscall_trace_all = false;
        trace_only[0] = 0;
    } else if (!strcmp(spec, "on") || !strcmp(spec, "1")) {
        trace_only[0] = 0;
        syscall_trace_all = true;
    } else {
        syscall_trace_only(spec);
        syscall_trace_all = true;
    }
}

size_t syscall_trace_get(char *out, size_t len)
{
    const char *s = !syscall_trace_all ? "off" : !trace_only[0] ? "on" : trace_only + 1;
    size_t n = strlen(s);
    if (syscall_trace_all && trace_only[0]) n--;           /* the closing comma */
    if (n + 1 > len) n = len - 1;
    memcpy(out, s, n);
    out[n] = 0;
    return n;
}

static bool traced(const struct task *t)
{
    if (!syscall_trace_all) return false;
    if (!trace_only[0]) return true;
    char key[sizeof t->name + 3];
    size_t n = strlen(t->name);
    key[0] = ',';
    memcpy(key + 1, t->name, n);
    key[n + 1] = ',';
    key[n + 2] = 0;
    return strstr(trace_only, key) != NULL;
}

/* A traced program got a fault signal: say where, and in which file the
 * instruction was (as Linux logs "segfault at ... ip ... in libxul.so"). */
void syscall_trace_fault(int sig, int code, uint64_t addr)
{
    struct task *t = current;
    if (!traced(t)) return;
    uint64_t rip = t->uregs ? t->uregs->rip : 0;
    char where[160] = "?";
    uint64_t base = 0;
    struct mm *mm = t->mm;
    if (mm && mutex_trylock(&mm->lock)) {
        struct vma *v = vma_find(mm, rip);
        if (v && v->file) {
            proc_describe_file(v->file, where, sizeof where);
            base = v->start - v->pgoff;
        } else if (v) {
            memcpy(where, "anonymous", 10);
        }
        mutex_unlock(&mm->lock);
    }
    printk("[%d %s] signal %d (code %d) at %#lx, rip %#lx in %s+%#lx\n", t->tid, t->name, sig, code,
           addr, rip, where, rip - base);
}

static void trace(struct task *t, uint64_t nr, const struct trap_frame *f, int64_t r)
{
    printk("[%d %s] %s(%#lx, %#lx, %#lx, %#lx) = %ld\n", t->tid, t->name, syscall_name(nr),
           f->rdi, f->rsi, f->rdx, f->r10, r);
}

/* Linux's habit for calls we do not have: ENOSYS, once noted per number. */
static uint64_t warned[(NR_SYSCALLS + 63) / 64];

void syscall_dispatch(struct trap_frame *f)
{
    struct task *t = current;
    uint64_t nr = f->vector;
    t->uregs = f;
    bkl_enter();                    /* trap_return lets it go */
    sti();
    int64_t r;
    bool tr = traced(t) && !(syscall_trace_quiet && (nr == SYS_clock_gettime || nr == SYS_getpid || nr == SYS_gettid));
    if (tr && trace_only[0])
        printk("[%d %s] %s(%#lx, %#lx, %#lx, %#lx) ...\n", t->tid, t->name, syscall_name(nr),
               f->rdi, f->rsi, f->rdx, f->r10);
    /* A sandboxed thread's filters see the call first (seccomp.c). */
    if (t->seccomp_mode) {
        uint64_t a[6] = { f->rdi, f->rsi, f->rdx, f->r10, f->r8, f->r9 };
        if (seccomp_syscall_enter(f, nr, a, false, &r)) goto done;
    }
    if (t->rr && rr_syscall_enter(f, &r)) goto done;
    syscall_fn fn = nr < NR_SYSCALLS ? table[nr] : NULL;
    if (fn) {
        t->sysno = (int32_t)nr;
        r = fn(f->rdi, f->rsi, f->rdx, f->r10, f->r8, f->r9);
        t->sysno = -1;
    } else {
        r = -ENOSYS;
        if (nr < NR_SYSCALLS && !(__atomic_fetch_or(&warned[nr / 64], 1ULL << (nr % 64), __ATOMIC_RELAXED) & (1ULL << (nr % 64))))
            printk("syscall: %s (%lu) is not implemented (pid %d, %s)\n",
                   syscall_name(nr), nr, t->tgid, t->name);
    }
    if (nr == SYS_rt_sigreturn) r = (int64_t)f->rax;
    if (t->rr) r = rr_syscall_exit(f, r);
done:
    f->rax = (uint64_t)r;
    if (tr || (nr == SYS_execve && traced(t))) trace(t, nr, f, r);     /* execve renames the task */
    /* A debugger single-stepping over SYSCALL: the step ends here, not one
     * instruction later (the trap flag only acts after the return). */
    if ((f->rflags & RFLAGS_TF) && t->group && t->group->ptraced && nr != SYS_rt_sigreturn)
        force_sig_fault(SIGTRAP, TRAP_TRACE, f->rip);
    cli();
    if (t->rr) rr_exit_point(t, true);
    trap_exit_to_user(f);
    if (t->rr) rr_exit_point(t, false);
}

/* A 64-bit system call by number, for the i386 layer (sys_ia32.c): the
 * same handlers, with the arguments it has made ready.  t->sysno is set
 * as for a call of the program's own. */
int64_t syscall_native(uint64_t nr, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    syscall_fn fn = nr < NR_SYSCALLS ? table[nr] : NULL;
    if (!fn) return -ENOSYS;
    struct task *t = current;
    int32_t was = t->sysno;
    t->sysno = (int32_t)nr;
    int64_t r = fn(a, b, c, d, e, f);
    t->sysno = was;
    return r;
}

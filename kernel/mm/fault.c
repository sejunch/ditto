/*
 * fault.c: the page-fault handler.
 *
 *   user fault in a mapping     demand-zero, file fill or copy-on-write
 *   user fault elsewhere        SIGSEGV (SEGV_MAPERR or SEGV_ACCERR)
 *   kernel fault on user memory only from a copy_*_user instruction:
 *                               resolve like a user fault, or jump to the
 *                               instruction's fixup so the copy returns
 *                               -EFAULT
 *   anything else               a kernel bug: return false and panic
 *
 * Error code bits: 0 present, 1 write, 2 user, 3 reserved bit, 4 fetch.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/vm.h>
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/task.h>
#include <kernel/uaccess.h>
#include <arch/cpu.h>
#include <arch/layout.h>
#include <arch/trap.h>

#define PF_PRESENT 1
#define PF_WRITE   2
#define PF_USER    4
#define PF_RSVD    8
#define PF_FETCH   16


uint64_t page_faults_total;

/* Delivered by the signal code once it exists; until then the process dies. */
__attribute__((weak)) void force_sig_fault(int sig, int code, uint64_t addr)
{
    printk("%s[%d]: fatal signal %d (code %d) at %#lx\n", current->name, current->tgid, sig,
           code, addr);
    task_exit(128 + sig);
}

bool page_fault_handle(struct trap_frame *f, uint64_t addr)
{
    uint64_t err = f->error;
    bool user_mode = err & PF_USER;
    __atomic_add_fetch(&page_faults_total, 1, __ATOMIC_RELAXED);

    if (err & PF_RSVD) return false;    /* corrupt page tables: always a bug */

    bool user_addr = addr >= USER_BASE && addr < USER_TOP;
    if (!user_mode) {
        /* The kernel touches user memory only through the uaccess
         * instructions; any other access (SMAP would have caught it too)
         * is a bug, and so is any fault on a kernel address. */
        if (!user_addr || !uaccess_insn(f->rip)) return false;
    }

    struct mm *mm = current->mm;
    int r = -EFAULT;
    if (user_addr && mm) {
        /* Faults may sleep (allocation, file reads): let interrupts in
         * again if the faulting context had them. */
        if (f->rflags & RFLAGS_IF) sti();
        mutex_lock(&mm->lock);
        r = mm_fault(mm, addr, err & PF_WRITE, err & PF_FETCH);
        mutex_unlock(&mm->lock);
        cli();
        if (r == 0) return true;
    }

    if (!user_mode) return uaccess_fixup(f);

    if (r == -ENOMEM) {
        printk("%s[%d]: out of memory on page fault at %#lx\n", current->name, current->tgid, addr);
        force_sig_fault(9 /* SIGKILL */, 0, addr);
        return true;
    }
    if (r == -EIO) {                    /* a device mapping's driver said no */
        force_sig_fault(7 /* SIGBUS */, BUS_ADRERR, addr);
        return true;
    }
    force_sig_fault(11 /* SIGSEGV */, err & PF_PRESENT ? SEGV_ACCERR : SEGV_MAPERR, addr);
    return true;
}

/*
 * uexc.c: CPU exceptions raised by user code become signals.
 *
 * The mapping follows Linux, so programs that catch SIGFPE or SIGILL and
 * look at si_code behave the same as they do there:
 *
 *   #DE divide error              SIGFPE  FPE_INTDIV   (si_addr = rip)
 *   #DB debug (single step)       SIGTRAP TRAP_TRACE, or TRAP_HWBKPT (watchpoint)
 *   #BP int3                      SIGTRAP SI_KERNEL
 *   #OF, #BR                      SIGSEGV SI_KERNEL
 *   #UD invalid opcode            SIGILL  ILL_ILLOPN
 *   #TS, #GP                      SIGSEGV SI_KERNEL    (si_addr = 0)
 *   #NP, #SS                      SIGBUS  SI_KERNEL
 *   #MF x87, #XM SIMD             SIGFPE  from the status bits
 *   #AC alignment check           SIGBUS  BUS_ADRALN
 *
 * Page faults are handled in mm/fault.c.  The record/replay layer will hook
 * #GP here to emulate RDTSC once time-stamp reads trap (CR4.TSD).
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/printk.h>
#include <kernel/ptrace.h>
#include <kernel/sched.h>
#include <kernel/signal.h>
#include <kernel/task.h>
#include <arch/trap.h>

/* Status bits shared by the x87 status word and MXCSR: IE DE ZE OE UE PE. */
static int fp_code(uint32_t flags)
{
    if (flags & 0x01) return FPE_FLTINV;
    if (flags & 0x04) return FPE_FLTDIV;
    if (flags & 0x08) return FPE_FLTOVF;
    if (flags & 0x12) return FPE_FLTUND;   /* underflow or denormal */
    if (flags & 0x20) return FPE_FLTRES;
    return 0;
}

static int x87_code(void)
{
    uint16_t sw, cw;
    __asm__ volatile("fnstsw %0; fnstcw %1" : "=m"(sw), "=m"(cw));
    return fp_code(sw & ~cw & 0x3F);
}

static int simd_code(void)
{
    uint32_t mxcsr;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    return fp_code(mxcsr & ~(mxcsr >> 7) & 0x3F);
}

/* Hook for the record/replay layer: return true if the exception was an
 * instruction it emulated (the frame is already advanced). */
__attribute__((weak)) bool rr_emulate_gp(struct trap_frame *f) { (void)f; return false; }

void user_exception(struct trap_frame *f)
{
    int sig, code = SI_KERNEL;
    uint64_t addr = f->rip;

    switch (f->vector) {
    case VEC_DE: sig = SIGFPE; code = FPE_INTDIV; break;
    case VEC_DB: sig = SIGTRAP; code = ptrace_debug_trap(f, &addr); break;
    case VEC_BP: sig = SIGTRAP; addr = 0; break;
    case VEC_OF:
    case VEC_BR: sig = SIGSEGV; addr = 0; break;
    case VEC_UD: sig = SIGILL; code = ILL_ILLOPN; break;
    case VEC_GP:
        if (rr_emulate_gp(f)) return;
        /* fall through */
    case VEC_TS: sig = SIGSEGV; addr = 0; break;
    case VEC_NP:
    case VEC_SS: sig = SIGBUS; addr = 0; break;
    case VEC_MF: sig = SIGFPE; code = x87_code(); break;
    case VEC_XM: sig = SIGFPE; code = simd_code(); break;
    case VEC_AC: sig = SIGBUS; code = BUS_ADRALN; break;
    default:
        printk("%s[%d]: unexpected exception %s at %#lx (error %#lx, cr2 %#lx)\n", current->name, current->tgid,
               exception_name((int)f->vector), f->rip, f->error, f->vector == 14 ? read_cr2() : 0);
        sig = SIGSEGV; addr = 0;
        break;
    }
    if (!current->group) {
        printk("kernel thread %s took %s in user mode\n", current->name,
               exception_name((int)f->vector));
        task_exit(-1);
    }
    force_sig_fault(sig, code, addr);
}

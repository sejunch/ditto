/* linux/hardirq.h: see linux/preempt.h.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_HARDIRQ_H
#define _LKPI_LINUX_HARDIRQ_H
#include <linux/preempt.h>
/* Around callbacks the linuxkpi runs from Ditto's interrupts. */
#define __irq_enter() __preempt_count_add(HARDIRQ_OFFSET)
#define __irq_exit()  __preempt_count_sub(HARDIRQ_OFFSET)
#endif

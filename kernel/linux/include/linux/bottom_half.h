/* linux/bottom_half.h: "softirqs" off, which here means interrupts off
 * (timers run from the interrupt); nests per CPU.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_BOTTOM_HALF_H
#define _LKPI_LINUX_BOTTOM_HALF_H
void lkpi_local_bh_disable(void);
void lkpi_local_bh_enable(void);
#define local_bh_disable() lkpi_local_bh_disable()
#define local_bh_enable()  lkpi_local_bh_enable()
#endif

/*
 * linux/delay.h: busy waits (udelay, ndelay, mdelay) and sleeps (msleep,
 * usleep_range).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_DELAY_H
#define _LKPI_LINUX_DELAY_H
#include <linux/types.h>
#include <lkpi/os.h>

static inline void udelay(unsigned long us) { lkpi_os_udelay(us); }
static inline void ndelay(unsigned long ns) { lkpi_os_ndelay(ns); }
static inline void mdelay(unsigned long ms) { while (ms--) lkpi_os_udelay(1000); }
void lkpi_msleep(unsigned int ms);
unsigned long lkpi_msleep_interruptible(unsigned int ms);
void lkpi_usleep_range_state(unsigned long min, unsigned long max, unsigned int state);
static inline void msleep(unsigned int ms) { lkpi_msleep(ms); }
static inline unsigned long msleep_interruptible(unsigned int ms) { return lkpi_msleep_interruptible(ms); }
static inline void ssleep(unsigned int s) { lkpi_msleep(s * 1000); }
static inline void usleep_range(unsigned long min, unsigned long max) { lkpi_usleep_range_state(min, max, 0x0002); }
static inline void usleep_range_state(unsigned long min, unsigned long max, unsigned int state) { lkpi_usleep_range_state(min, max, state); }
static inline void usleep_idle_range(unsigned long min, unsigned long max) { lkpi_usleep_range_state(min, max, 0x0002); }
static inline void fsleep(unsigned long us)
{
    if (us <= 10) udelay(us);
    else if (us <= 20000) usleep_range(us, 2 * us);
    else msleep((unsigned int)((us + 999) / 1000));
}
#endif

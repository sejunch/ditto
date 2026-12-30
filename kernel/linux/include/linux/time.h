/* linux/time.h.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_TIME_H
#define _LKPI_LINUX_TIME_H
#include <linux/time64.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
struct timezone { int tz_minuteswest; int tz_dsttime; };
#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#define CLOCK_MONOTONIC_RAW 4
#define CLOCK_BOOTTIME  7
#define CLOCK_TAI       11
#endif

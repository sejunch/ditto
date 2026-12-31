/* linux/pid_namespace.h: the one pid namespace the linuxkpi shows.
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_PID_NAMESPACE_H
#define _LKPI_LINUX_PID_NAMESPACE_H
#include <linux/pid.h>
struct pid_namespace { unsigned int level; };
extern struct pid_namespace lkpi_init_pid_ns;
#define init_pid_ns lkpi_init_pid_ns
static inline struct pid_namespace *task_active_pid_ns(struct task_struct *t) { (void)t; return &init_pid_ns; }
#endif

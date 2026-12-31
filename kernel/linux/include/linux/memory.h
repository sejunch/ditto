/* linux/memory.h: memory hotplug notifiers: Ditto never adds or removes memory, so a notifier is accepted and never called
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_MEMORY_H
#define _LKPI_LINUX_MEMORY_H
#include <linux/notifier.h>
#define MEM_ONLINE 0x1
#define MEM_GOING_OFFLINE 0x2
#define MEM_OFFLINE 0x4
#define MEM_GOING_ONLINE 0x8
#define MEM_CANCEL_ONLINE 0x10
#define MEM_CANCEL_OFFLINE 0x20
struct memory_notify { unsigned long start_pfn; unsigned long nr_pages; int status_change_nid_normal; int status_change_nid; };
static inline int register_memory_notifier(struct notifier_block *nb) { (void)nb; return 0; }
static inline void unregister_memory_notifier(struct notifier_block *nb) { (void)nb; }
#endif

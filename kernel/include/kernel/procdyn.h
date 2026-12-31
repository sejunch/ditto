/*
 * procdyn.h: /proc entries added at run time (kernel/fs/proc/procfs.c),
 * for drivers that make their own (the linuxkpi's proc_create_data,
 * /proc/driver/nvidia/...).  A file's text comes from show when it is
 * opened, as for the fixed files; directories list their children.
 * Entries are read-only.  At most PROC_DYN_MAX exist at once.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef KERNEL_PROCDYN_H
#define KERNEL_PROCDYN_H

#include <kernel/types.h>

#define PROC_DYN_MAX  128
#define PROC_DYN_ROOT (-1)              /* parent: /proc itself */

typedef int (*proc_dyn_show_fn)(void *ctx, void (*put)(void *out, const void *data, size_t n), void *out);

/* The new entry's id, or -EEXIST, -ENOENT (no such parent), -ENOSPC. */
int proc_dyn_add(int parent, const char *name, bool dir, uint32_t perm, proc_dyn_show_fn show, void *ctx);
/* Removes the entry and everything under it; open files read on. */
void proc_dyn_remove(int id);

#endif

/*
 * linux/proc_fs.h: entries in /proc made by a driver
 * (kernel/linux/procfs.c over the kernel's dynamic /proc entries).
 * Files are read-only: a read opens the entry with the driver's
 * file_operations (open, read, release) on a kernel buffer, so the text
 * is the driver's own; writes are refused (-EACCES) for now.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_PROC_FS_H
#define _LKPI_LINUX_PROC_FS_H
#include <linux/types.h>
#include <linux/fs.h>

struct proc_dir_entry;
struct proc_ops {
    unsigned int proc_flags;
    int (*proc_open)(struct inode *, struct file *);
    ssize_t (*proc_read)(struct file *, char __user *, size_t, loff_t *);
    ssize_t (*proc_write)(struct file *, const char __user *, size_t, loff_t *);
    loff_t (*proc_lseek)(struct file *, loff_t, int);
    int (*proc_release)(struct inode *, struct file *);
};

struct proc_dir_entry *lkpi_proc_mkdir_mode(const char *name, umode_t mode, struct proc_dir_entry *parent);
struct proc_dir_entry *lkpi_proc_create_data(const char *name, umode_t mode, struct proc_dir_entry *parent,
                                             const struct file_operations *fops, void *data);
void lkpi_proc_remove(struct proc_dir_entry *de);
void lkpi_remove_proc_entry(const char *name, struct proc_dir_entry *parent);
void *lkpi_pde_data(const struct inode *inode);

#define proc_mkdir_mode lkpi_proc_mkdir_mode
#define proc_create_data lkpi_proc_create_data
#define proc_remove lkpi_proc_remove
#define remove_proc_entry lkpi_remove_proc_entry
#define proc_remove_subtree(name, parent) (lkpi_remove_proc_entry((name), (parent)), 0)
static inline struct proc_dir_entry *proc_mkdir(const char *name, struct proc_dir_entry *parent)
{ return lkpi_proc_mkdir_mode(name, 0555, parent); }
static inline struct proc_dir_entry *proc_create(const char *name, umode_t mode, struct proc_dir_entry *parent,
                                                 const struct file_operations *fops)
{ return lkpi_proc_create_data(name, mode, parent, fops, NULL); }
#define PDE_DATA(inode) lkpi_pde_data(inode)
#define pde_data(inode) lkpi_pde_data(inode)
#endif

/*
 * linux/cdev.h: character devices.  cdev_add() makes the cdev's minors
 * of a major the linuxkpi holds (register_chrdev_region or
 * alloc_chrdev_region) open with its file_operations; cdev_del() stops
 * new opens (open files keep working).  See kernel/linux/fs.c.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_CDEV_H
#define _LKPI_LINUX_CDEV_H
#include <linux/types.h>
#include <linux/list.h>
#include <linux/kdev_t.h>
#include <linux/fs.h>

struct device;
struct kobject;

struct cdev {
    struct module *owner;
    const struct file_operations *ops;
    struct list_head list;              /* on its major's list once added */
    dev_t dev;
    unsigned int count;
    bool lkpi_allocated;                /* cdev_alloc(): freed by cdev_del */
};

void lkpi_cdev_init(struct cdev *cdev, const struct file_operations *fops);
struct cdev *lkpi_cdev_alloc(void);
int lkpi_cdev_add(struct cdev *cdev, dev_t dev, unsigned count);
void lkpi_cdev_del(struct cdev *cdev);
static inline void cdev_init(struct cdev *cdev, const struct file_operations *fops) { lkpi_cdev_init(cdev, fops); }
static inline struct cdev *cdev_alloc(void) { return lkpi_cdev_alloc(); }
static inline int cdev_add(struct cdev *cdev, dev_t dev, unsigned count) { return lkpi_cdev_add(cdev, dev, count); }
static inline void cdev_del(struct cdev *cdev) { lkpi_cdev_del(cdev); }
static inline void cdev_set_parent(struct cdev *cdev, struct kobject *kobj) { (void)cdev; (void)kobj; }
#endif

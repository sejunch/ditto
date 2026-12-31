/*
 * linux/fs.h: files, inodes and character devices, as drivers see them.
 *
 * A Linux driver's character device is a Ditto character device whose
 * file operations go to the linuxkpi (kernel/linux/fs.c): each open of a
 * device node makes a struct file (f_op, private_data, f_flags, f_mode,
 * f_pos) and, once per Ditto inode, a struct inode (i_rdev, i_private,
 * i_mapping).  The Ditto file and its descriptors own it; it is released
 * with the last of them, mappings included.
 *
 * Device numbers are Linux's (linux/kdev_t.h); the minors of a device are
 * 0-255.  An address_space here is only the list of the mappings of a
 * file (i_mmap), for unmap_mapping_range(); there is no page cache.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_FS_H
#define _LKPI_LINUX_FS_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/rwsem.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include <linux/atomic.h>
#include <linux/err.h>
#include <linux/kdev_t.h>
#include <linux/fcntl.h>
#include <linux/stat.h>
#include <linux/ioctl.h>
#include <linux/capability.h>
#include <linux/compiler.h>
#include <linux/string.h>
#include <asm/page.h>
#include <lkpi/os.h>

struct file;
struct inode;
struct module;
struct page;
struct vm_area_struct;
struct poll_table_struct;
struct cdev;
struct address_space;

#define FMODE_READ            ((fmode_t)0x1)
#define FMODE_WRITE           ((fmode_t)0x2)
#define FMODE_LSEEK           ((fmode_t)0x4)
#define FMODE_PREAD           ((fmode_t)0x8)
#define FMODE_PWRITE          ((fmode_t)0x10)
#define FMODE_EXEC            ((fmode_t)0x20)
#define FMODE_NDELAY          ((fmode_t)0x40)
#define FMODE_EXCL            ((fmode_t)0x80)
#define FMODE_NOCMTIME        ((fmode_t)0x800)
#define FMODE_UNSIGNED_OFFSET ((fmode_t)0x2000)
#define FMODE_ATOMIC_POS      ((fmode_t)0x8000)
#define FMODE_STREAM          ((fmode_t)0x200000)
#define FMODE_CAN_READ        ((fmode_t)0x20000)
#define FMODE_CAN_WRITE       ((fmode_t)0x40000)

#define CHRDEV_MAJOR_MAX 512
#define CHRDEV_MAJOR_DYN_END 234

struct address_space_operations {
    int (*dirty_folio)(struct address_space *, void *folio);
};

struct address_space {
    struct inode *host;
    struct list_head i_mmap;            /* vm_area_structs mapping it (lkpi_mapping_link) */
    struct rw_semaphore i_mmap_rwsem;
    unsigned long nrpages;
    const struct address_space_operations *a_ops;
    void *private_data;
};

static inline void address_space_init_once(struct address_space *m)
{
    memset(m, 0, sizeof *m);
    INIT_LIST_HEAD(&m->i_mmap);
    init_rwsem(&m->i_mmap_rwsem);
}
static inline void i_mmap_lock_read(struct address_space *m) { down_read(&m->i_mmap_rwsem); }
static inline void i_mmap_unlock_read(struct address_space *m) { up_read(&m->i_mmap_rwsem); }
static inline void i_mmap_lock_write(struct address_space *m) { down_write(&m->i_mmap_rwsem); }
static inline void i_mmap_unlock_write(struct address_space *m) { up_write(&m->i_mmap_rwsem); }
static inline int mapping_mapped(struct address_space *m) { return !list_empty(&m->i_mmap); }

struct inode {
    umode_t i_mode;
    unsigned int i_flags;
    dev_t i_rdev;
    loff_t i_size;
    unsigned long i_ino;
    struct address_space *i_mapping;
    struct address_space i_data;
    struct cdev *i_cdev;
    void *i_private;
    atomic_t i_count;
    void *lkpi_os;                      /* the Ditto inode */
    struct list_head lkpi_link;
};

struct file_operations {
    struct module *owner;
    loff_t (*llseek)(struct file *, loff_t, int);
    ssize_t (*read)(struct file *, char __user *, size_t, loff_t *);
    ssize_t (*write)(struct file *, const char __user *, size_t, loff_t *);
    __poll_t (*poll)(struct file *, struct poll_table_struct *);
    long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
    long (*compat_ioctl)(struct file *, unsigned int, unsigned long);
    int (*mmap)(struct file *, struct vm_area_struct *);
    unsigned long mmap_supported_flags;
    int (*open)(struct inode *, struct file *);
    int (*flush)(struct file *, void *id);
    int (*release)(struct inode *, struct file *);
    int (*fsync)(struct file *, loff_t, loff_t, int datasync);
    int (*fasync)(int, struct file *, int);
    unsigned long (*get_unmapped_area)(struct file *, unsigned long, unsigned long, unsigned long, unsigned long);
    unsigned int fop_flags;
};

struct file {
    const struct file_operations *f_op;
    struct inode *f_inode;
    struct address_space *f_mapping;
    void *private_data;
    unsigned int f_flags;
    fmode_t f_mode;
    loff_t f_pos;
    struct mutex f_pos_lock;
    void *lkpi_os;                      /* the Ditto file */
    void *lkpi_pollwq;                  /* its Ditto pollers' wait queue */
    struct list_head lkpi_polls;        /* the wait queues it is on (fs.c) */
    struct mutex lkpi_poll_lock;
};

static inline struct inode *file_inode(const struct file *f) { return f->f_inode; }
static inline unsigned iminor(const struct inode *inode) { return MINOR(inode->i_rdev); }
static inline unsigned imajor(const struct inode *inode) { return MAJOR(inode->i_rdev); }
static inline loff_t i_size_read(const struct inode *inode) { return inode->i_size; }

/* llseek helpers and open helpers */
static inline loff_t noop_llseek(struct file *file, loff_t offset, int whence)
{ (void)offset; (void)whence; return file->f_pos; }
loff_t lkpi_default_llseek(struct file *file, loff_t offset, int whence);
#define default_llseek lkpi_default_llseek
#define generic_file_llseek lkpi_default_llseek
static inline loff_t no_seek_end_llseek(struct file *file, loff_t offset, int whence)
{ return whence == 2 ? -EINVAL : lkpi_default_llseek(file, offset, whence); }
static inline int simple_open(struct inode *inode, struct file *file)
{ if (inode->i_private) file->private_data = inode->i_private; return 0; }
static inline int nonseekable_open(struct inode *inode, struct file *file)
{ (void)inode; file->f_mode &= ~(FMODE_LSEEK | FMODE_PREAD | FMODE_PWRITE); return 0; }
static inline int stream_open(struct inode *inode, struct file *file)
{ (void)inode; file->f_mode &= ~(FMODE_LSEEK | FMODE_PREAD | FMODE_PWRITE | FMODE_ATOMIC_POS); file->f_mode |= FMODE_STREAM; return 0; }

/* Character device numbers (fs.c).  register_chrdev() takes every minor
 * of a major (0: a free one, which it returns) for one file_operations. */
int lkpi_register_chrdev_region(dev_t from, unsigned count, const char *name);
int lkpi_alloc_chrdev_region(dev_t *dev, unsigned baseminor, unsigned count, const char *name);
void lkpi_unregister_chrdev_region(dev_t from, unsigned count);
int lkpi_register_chrdev(unsigned int major, unsigned int baseminor, unsigned int count, const char *name,
                         const struct file_operations *fops);
void lkpi_unregister_chrdev(unsigned int major, unsigned int baseminor, unsigned int count, const char *name);
static inline int register_chrdev_region(dev_t from, unsigned count, const char *name)
{ return lkpi_register_chrdev_region(from, count, name); }
static inline int alloc_chrdev_region(dev_t *dev, unsigned baseminor, unsigned count, const char *name)
{ return lkpi_alloc_chrdev_region(dev, baseminor, count, name); }
static inline void unregister_chrdev_region(dev_t from, unsigned count) { lkpi_unregister_chrdev_region(from, count); }
static inline int __register_chrdev(unsigned int major, unsigned int baseminor, unsigned int count,
                                    const char *name, const struct file_operations *fops)
{ return lkpi_register_chrdev(major, baseminor, count, name, fops); }
static inline void __unregister_chrdev(unsigned int major, unsigned int baseminor, unsigned int count, const char *name)
{ lkpi_unregister_chrdev(major, baseminor, count, name); }
static inline int register_chrdev(unsigned int major, const char *name, const struct file_operations *fops)
{ return lkpi_register_chrdev(major, 0, 256, name, fops); }
static inline void unregister_chrdev(unsigned int major, const char *name) { lkpi_unregister_chrdev(major, 0, 256, name); }

/* References to open files: they are Ditto files underneath. */
static inline struct file *get_file(struct file *f) { lkpi_os_file_get(f->lkpi_os); return f; }
static inline void lkpi_fput(struct file *f) { lkpi_os_file_put(f->lkpi_os); }
#define fput(f) lkpi_fput(f)

/* Mappings of a file: take their frames away (mm.h, kernel/linux/vma.c). */
void lkpi_unmap_mapping_pages(struct address_space *mapping, unsigned long start, unsigned long nr, bool even_cows);
static inline void unmap_mapping_pages(struct address_space *mapping, unsigned long start, unsigned long nr, bool even_cows)
{ lkpi_unmap_mapping_pages(mapping, start, nr, even_cows); }
static inline void unmap_mapping_range(struct address_space *mapping, loff_t const holebegin,
                                       loff_t const holelen, int even_cows)
{
    /* Linux's arithmetic: a length that wraps (-1) means to the end. */
    unsigned long hba = (unsigned long)holebegin >> PAGE_SHIFT;
    unsigned long hlen = ((unsigned long)holelen + PAGE_SIZE - 1) >> PAGE_SHIFT;
    lkpi_unmap_mapping_pages(mapping, hba, hlen, even_cows);
}

/* ---- files the kernel opens itself (kernel/linux/fs.c) ----
 * filp_open opens a path through Ditto's VFS; such a file has no f_op
 * and is read and written with kernel_read/kernel_write only.  A file
 * whose f_mode has FMODE_LKPI_KERNEL takes kernel buffers in its read
 * method (the procfs texts, kernel/linux/procfs.c): seq_read honours it. */
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif
#define FMODE_LKPI_KERNEL ((fmode_t)0x40000000)
#ifndef O_TMPFILE
#define O_TMPFILE (020000000 | O_DIRECTORY)
#endif
struct file *lkpi_filp_open(const char *name, int flags, umode_t mode);
int lkpi_filp_close(struct file *file, void *id);
ssize_t lkpi_kernel_read(struct file *file, void *buf, size_t count, loff_t *pos);
ssize_t lkpi_kernel_write(struct file *file, const void *buf, size_t count, loff_t *pos);
#define filp_open lkpi_filp_open
#define filp_close lkpi_filp_close
#define kernel_read lkpi_kernel_read
#define kernel_write lkpi_kernel_write
/* No preallocation: the file grows as it is written. */
static inline int vfs_fallocate(struct file *file, int mode, loff_t offset, loff_t len)
{ (void)file; (void)mode; (void)offset; (void)len; return -EOPNOTSUPP; }
#define FALLOC_FL_KEEP_SIZE 0x01
#include <linux/cdev.h>
#endif

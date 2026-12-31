/*
 * linux/seq_file.h: seq_file, Linux's.  The text of a file is made in
 * one go, on the first read, into a buffer that doubles until the
 * show functions fit (as Linux retries an overflowing record); later
 * reads and seeks go through that text (kernel/linux/procfs.c).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_SEQ_FILE_H
#define _LKPI_LINUX_SEQ_FILE_H
#include <linux/types.h>
#include <linux/mutex.h>
#include <linux/fs.h>

struct seq_operations;
struct seq_file {
    char *buf;
    size_t size;
    size_t count;
    loff_t index;
    bool lkpi_done;                     /* the text is made */
    const struct seq_operations *op;
    void *private;
    struct file *file;
    struct mutex lock;
};
struct seq_operations {
    void *(*start)(struct seq_file *m, loff_t *pos);
    void (*stop)(struct seq_file *m, void *v);
    void *(*next)(struct seq_file *m, void *v, loff_t *pos);
    int (*show)(struct seq_file *m, void *v);
};
#define SEQ_SKIP 1
#define SEQ_START_TOKEN ((void *)1)

__printf(2, 3) void lkpi_seq_printf(struct seq_file *m, const char *fmt, ...);
void lkpi_seq_vprintf(struct seq_file *m, const char *fmt, va_list ap);
void lkpi_seq_write(struct seq_file *m, const void *data, size_t len);
int lkpi_seq_open(struct file *file, const struct seq_operations *op);
int lkpi_seq_release(struct inode *inode, struct file *file);
ssize_t lkpi_seq_read(struct file *file, char __user *buf, size_t size, loff_t *ppos);
loff_t lkpi_seq_lseek(struct file *file, loff_t offset, int whence);
int lkpi_single_open(struct file *file, int (*show)(struct seq_file *, void *), void *data);
int lkpi_single_release(struct inode *inode, struct file *file);

#define seq_printf lkpi_seq_printf
#define seq_vprintf lkpi_seq_vprintf
#define seq_open lkpi_seq_open
#define seq_release lkpi_seq_release
#define seq_read lkpi_seq_read
#define seq_lseek lkpi_seq_lseek
#define single_open lkpi_single_open
#define single_release lkpi_single_release
static inline void seq_puts(struct seq_file *m, const char *s) { lkpi_seq_write(m, s, __builtin_strlen(s)); }
static inline void seq_putc(struct seq_file *m, char c) { lkpi_seq_write(m, &c, 1); }
static inline int seq_write(struct seq_file *m, const void *data, size_t len) { lkpi_seq_write(m, data, len); return 0; }
static inline bool seq_has_overflowed(struct seq_file *m) { return m->count == m->size; }
#endif

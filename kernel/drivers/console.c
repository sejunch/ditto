/*
 * console.c: /dev/console before the TTY layer exists: output goes to
 * every kernel console; input reads as end of file.
 *
 * The TTY driver (kernel/drivers/tty.c) replaces this with a real
 * terminal on the same device number.
 *
 * SPDX-License-Identifier: MIT
 */
#include <kernel/errno.h>
#include <kernel/printk.h>
#include <kernel/vfs.h>

#define TTYAUX_MAJOR 5

static int64_t con_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    return 0;
}

static int64_t con_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    char chunk[256];
    uint64_t done = 0;
    while (done < len) {
        uint64_t n = len - done < sizeof chunk ? len - done : sizeof chunk;
        if (vfs_copy_in(chunk, (const char *)buf + done, n, user)) return done ? (int64_t)done : -EFAULT;
        console_write(chunk, n);
        done += n;
    }
    return (int64_t)done;
}

static const struct file_ops console_fops = {
    .read = con_read,
    .write = con_write,
};

__attribute__((weak)) void console_dev_init(void)
{
    chrdev_register(TTYAUX_MAJOR, "console", &console_fops);
    devfs_add("console", S_IFCHR | 0600, MKDEV(TTYAUX_MAJOR, 1));
}

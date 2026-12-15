/* pipe.h: pipes and FIFOs.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_PIPE_H
#define KERNEL_PIPE_H

#include <kernel/types.h>

#define PIPE_BUF       4096         /* writes up to this size are atomic */
#define PIPE_DEF_SIZE  65536
#define PIPE_MAX_SIZE  (1u << 20)   /* /proc/sys/fs/pipe-max-size */

#define F_SETPIPE_SZ 1031
#define F_GETPIPE_SZ 1032

struct file;
struct inode;
struct file_ops;

/* Two new files, the read end and the write end (flags: O_NONBLOCK). */
int pipe_create(struct file **rd, struct file **wr, uint32_t flags);
/* The file operations of a pipe or FIFO inode. */
const struct file_ops *pipe_file_ops(struct inode *ino);
/* F_GETPIPE_SZ and F_SETPIPE_SZ. */
int64_t pipe_fcntl(struct file *f, int cmd, uint64_t arg);

#endif

/* anon.h: nameless files (eventfd, epoll, timerfd, signalfd).  SPDX-License-Identifier: MIT */
#ifndef KERNEL_ANON_H
#define KERNEL_ANON_H

#include <kernel/vfs.h>

/* A new file of `kind` ("eventfd", ...) with f->priv = priv; ERR_PTR on
 * failure.  O_CLOEXEC in flags is ignored here (it belongs to the fd). */
struct file *anon_file_new(const char *kind, const struct file_ops *fops, void *priv,
                           uint32_t flags);
/* As above, installed in the lowest free descriptor (O_CLOEXEC honoured).
 * Returns the fd, or -errno with priv still the caller's to free.  On
 * success *out (if given) is the file, borrowed. */
int anon_fd_new(const char *kind, const struct file_ops *fops, void *priv, uint32_t flags,
                struct file **out);
bool anon_file_is(struct file *f, const struct file_ops *fops);

#endif

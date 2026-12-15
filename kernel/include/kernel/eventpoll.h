/* eventpoll.h: the parts of epoll the rest of the kernel sees.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_EVENTPOLL_H
#define KERNEL_EVENTPOLL_H

#include <kernel/vfs.h>

/* Called by file_put when the last reference to a watched file goes. */
void eventpoll_release(struct file *f);
/* /proc/<pid>/fdinfo lines for an epoll file ("tfd: ..."); snprintf-style
 * length; 0 for any other file. */
size_t eventpoll_fdinfo(struct file *f, char *buf, size_t len);
/* eventfd's counter, for fdinfo; false for any other file. */
bool eventfd_count(struct file *f, uint64_t *count);

#endif

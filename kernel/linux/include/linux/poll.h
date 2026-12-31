/*
 * linux/poll.h: poll tables.  A driver's poll method calls poll_wait()
 * on each of its wait queues; the linuxkpi's table (kernel/linux/fs.c)
 * puts an entry on each queue once per open file, which wakes Ditto's
 * pollers of that file, and takes them off when the file is released.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_POLL_H
#define _LKPI_LINUX_POLL_H
#include <linux/types.h>
#include <linux/wait.h>
#include <linux/fs.h>
#include <linux/uaccess.h>

#define EPOLLIN     ((__poll_t)0x00000001)
#define EPOLLPRI    ((__poll_t)0x00000002)
#define EPOLLOUT    ((__poll_t)0x00000004)
#define EPOLLERR    ((__poll_t)0x00000008)
#define EPOLLHUP    ((__poll_t)0x00000010)
#define EPOLLNVAL   ((__poll_t)0x00000020)
#define EPOLLRDNORM ((__poll_t)0x00000040)
#define EPOLLRDBAND ((__poll_t)0x00000080)
#define EPOLLWRNORM ((__poll_t)0x00000100)
#define EPOLLWRBAND ((__poll_t)0x00000200)
#define EPOLLMSG    ((__poll_t)0x00000400)
#define EPOLLRDHUP  ((__poll_t)0x00002000)
#define POLLIN     0x0001
#define POLLPRI    0x0002
#define POLLOUT    0x0004
#define POLLERR    0x0008
#define POLLHUP    0x0010
#define POLLNVAL   0x0020
#define POLLRDNORM 0x0040
#define POLLRDBAND 0x0080
#define POLLWRNORM 0x0100
#define POLLWRBAND 0x0200
#define POLLMSG    0x0400
#define POLLRDHUP  0x2000
#define DEFAULT_POLLMASK (EPOLLIN | EPOLLOUT | EPOLLRDNORM | EPOLLWRNORM)

struct poll_table_struct;
typedef void (*poll_queue_proc)(struct file *, wait_queue_head_t *, struct poll_table_struct *);
typedef struct poll_table_struct {
    poll_queue_proc _qproc;
    __poll_t _key;
} poll_table;

static inline void poll_wait(struct file *filp, wait_queue_head_t *wq, poll_table *p)
{
    if (p && p->_qproc && wq) p->_qproc(filp, wq, p);
}
static inline bool poll_does_not_wait(const poll_table *p) { return !p || !p->_qproc; }
static inline __poll_t poll_requested_events(const poll_table *p) { return p ? p->_key : ~(__poll_t)0; }
static inline void init_poll_funcptr(poll_table *pt, poll_queue_proc qproc) { pt->_qproc = qproc; pt->_key = ~(__poll_t)0; }
static inline __poll_t mangle_poll(__poll_t v) { return v; }
static inline __poll_t demangle_poll(u16 v) { return v; }
#endif

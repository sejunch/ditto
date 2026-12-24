/*
 * sys_socket.c: the BSD socket calls, and sockets as files.
 *
 * A socket is a file whose priv is a struct socket; its family's
 * proto_ops do the work.  This file only moves arguments between user
 * memory and the protocols, with Linux's rules:
 *
 *   - socket(2) and accept4(2) take SOCK_NONBLOCK and SOCK_CLOEXEC
 *   - address lengths are checked against sockaddr_storage (128 bytes);
 *     getsockname and friends truncate and report the full length
 *   - sendmsg and recvmsg take up to 1024 iovecs; control data on send is
 *     limited to 20 KiB (optmem_max), as on Linux
 *   - read(2) and write(2) on a socket are recv and send with no flags
 *   - SO_RCVTIMEO and SO_SNDTIMEO bound every blocking call; a call that
 *     times out after moving no data fails with EAGAIN
 *   - the interface ioctls (SIOCGIFCONF, SIOCSIFADDR, SIOCADDRT ...) work
 *     on any socket, as ifconfig and route expect; changing anything
 *     needs root
 *
 * Record/replay: every socket call is an input like read(2), recorded with
 * the bytes it returned, so a recorded network program replays offline.
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"
#include <kernel/nsproxy.h>
#include <kernel/anon.h>
#include <kernel/net.h>
#include <kernel/timer.h>
#include <kernel/wait.h>
#include <lib/string.h>

#define UIO_MAXIOV  1024
#define OPTMEM_MAX  20480
#define OPT_MAX     256             /* the largest option value we take or give */

/* ---- sockets as files ---- */

static const struct file_ops socket_fops;

struct socket *socket_of(struct file *f)
{
    return anon_file_is(f, &socket_fops) ? f->priv : NULL;
}

uint64_t sock_timeout_ticks(uint64_t ms)
{
    uint64_t t = ms_to_ticks(ms);
    return t ? t : 1;
}

void sock_sigpipe(void)
{
    struct ksiginfo info;
    memset(&info, 0, sizeof info);
    info.si_signo = SIGPIPE;
    info.si_code = SI_USER;
    info.kill.pid = current->tgid;
    send_signal_task(current, SIGPIPE, &info);
}

static bool nonblocking(struct socket *s) { return s->file && (s->file->flags & O_NONBLOCK); }

static void kmsg_one(struct kmsg *m, struct iovec_k *iov, void *buf, uint64_t len, bool user)
{
    memset(m, 0, sizeof *m);
    iov->base = buf;
    iov->len = len;
    m->iov = iov;
    m->iovcnt = 1;
    m->user = user;
    m->total = len;
}

static int64_t sock_read(struct file *f, void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct socket *s = f->priv;
    struct kmsg m;
    struct iovec_k iov;
    kmsg_one(&m, &iov, buf, len, user);
    return s->ops->recvmsg(s, &m, 0, f->flags & O_NONBLOCK);
}

static int64_t sock_write(struct file *f, const void *buf, uint64_t len, uint64_t *pos, bool user)
{
    (void)pos;
    struct socket *s = f->priv;
    struct kmsg m;
    struct iovec_k iov;
    kmsg_one(&m, &iov, (void *)buf, len, user);
    return s->ops->sendmsg(s, &m, 0, f->flags & O_NONBLOCK);
}

static uint32_t sock_poll(struct file *f, struct poll_table *pt)
{
    struct socket *s = f->priv;
    return s->ops->poll(s, pt);
}

#define FIONBIO  0x5421
#define FIOASYNC 0x5452

static int64_t sock_ioctl(struct file *f, uint32_t cmd, uint64_t arg)
{
    struct socket *s = f->priv;
    if (cmd == FIONBIO) {
        int on;
        if (vfs_copy_in(&on, (void *)arg, sizeof on, true)) return -EFAULT;
        if (on) f->flags |= O_NONBLOCK;
        else f->flags &= ~(uint32_t)O_NONBLOCK;
        return 0;
    }
    if (cmd == FIOASYNC) return 0;
    if ((cmd & 0xFF00) == 0x8900) return net_ioctl(cmd, arg);
    return s->ops->ioctl ? s->ops->ioctl(s, cmd, arg) : -ENOTTY;
}

static int sock_release(struct inode *ino, struct file *f)
{
    (void)ino;
    struct socket *s = f->priv;
    if (!s) return 0;
    if (s->ops && s->ops->release) s->ops->release(s);
    kfree(s);
    return 0;
}

static const struct file_ops socket_fops = {
    .read = sock_read,
    .write = sock_write,
    .poll = sock_poll,
    .ioctl = sock_ioctl,
    .release = sock_release,
};

static struct socket *socket_alloc(int family, int type, int protocol)
{
    struct socket *s = kzalloc(sizeof *s);
    if (!s) return NULL;
    s->family = family;
    s->type = type;
    s->protocol = protocol;
    s->rcvbuf = 212992;
    s->sndbuf = 212992;
    return s;
}

static void socket_free(struct socket *s)
{
    if (s->ops && s->ops->release) s->ops->release(s);
    kfree(s);
}

int socket_install(struct socket *s, uint32_t flags)
{
    struct file *f = anon_file_new("socket", &socket_fops, s, O_RDWR | (flags & O_NONBLOCK));
    if (IS_ERR(f)) {
        socket_free(s);
        return (int)PTR_ERR(f);
    }
    f->inode->mode = S_IFSOCK | 0777;
    s->file = f;
    int fd = fd_install(current->files, f, 0, flags & O_CLOEXEC);
    if (fd < 0) file_put(f);        /* releases the socket */
    return fd;
}

/* The socket behind a descriptor, with a reference to its file. */
static struct socket *sock_get(int fd, struct file **fp, int *err)
{
    struct file *f = fd_get(fd);
    if (!f) {
        *err = -EBADF;
        return NULL;
    }
    struct socket *s = socket_of(f);
    if (!s) {
        file_put(f);
        *err = -ENOTSOCK;
        return NULL;
    }
    *fp = f;
    return s;
}

#define SOCK_GET(s, f, fd) \
    struct file *f; int __e; struct socket *s = sock_get(fd, &f, &__e); if (!s) return __e

static int socket_new(int family, int type, int protocol, struct socket **out)
{
    int t = type & SOCK_TYPE_MASK;
    struct socket *s = socket_alloc(family, t, protocol);
    if (!s) return -ENOMEM;
    int r;
    switch (family) {
    case AF_INET: r = inet_create(s, t, protocol); break;
    case AF_UNIX: r = unix_create(s, t, protocol); break;
    case AF_NETLINK: r = netlink_create(s, t, protocol); break;
    default: r = -EAFNOSUPPORT; break;
    }
    if (r) {
        kfree(s);
        return r;
    }
    *out = s;
    return 0;
}

static uint32_t type_flags(int type)
{
    uint32_t f = 0;
    if (type & SOCK_NONBLOCK) f |= O_NONBLOCK;
    if (type & SOCK_CLOEXEC) f |= O_CLOEXEC;
    return f;
}

int64_t sys_socket(int family, int type, int protocol)
{
    if (type & ~(SOCK_TYPE_MASK | SOCK_NONBLOCK | SOCK_CLOEXEC)) return -EINVAL;
    struct socket *s;
    int r = socket_new(family, type, protocol, &s);
    if (r) return r;
    return socket_install(s, type_flags(type));
}

int64_t sys_socketpair(int family, int type, int protocol, int *usv)
{
    if (type & ~(SOCK_TYPE_MASK | SOCK_NONBLOCK | SOCK_CLOEXEC)) return -EINVAL;
    if (family != AF_UNIX) return family == AF_INET ? -EOPNOTSUPP : -EAFNOSUPPORT;
    struct socket *a, *b;
    int r = socket_new(family, type, protocol, &a);
    if (r) return r;
    if ((r = socket_new(family, type, protocol, &b))) {
        socket_free(a);
        return r;
    }
    if ((r = unix_socketpair(a, b))) {
        socket_free(a);
        socket_free(b);
        return r;
    }
    uint32_t fl = type_flags(type);
    int fa = socket_install(a, fl);
    if (fa < 0) {
        socket_free(b);
        return fa;
    }
    int fb = socket_install(b, fl);
    if (fb < 0) {
        fd_close(current->files, fa);
        return fb;
    }
    int sv[2] = { fa, fb };
    if (vfs_copy_out(usv, sv, sizeof sv, true)) {
        fd_close(current->files, fa);
        fd_close(current->files, fb);
        return -EFAULT;
    }
    return 0;
}

/* ---- addresses ---- */

static int addr_in(const void *uaddr, uint32_t len, uint8_t *kaddr)
{
    if ((int32_t)len < 0 || len > SOCKADDR_MAX) return -EINVAL;
    if (len && vfs_copy_in(kaddr, uaddr, len, true)) return -EFAULT;
    return 0;
}

/* Give an address back: copy what fits and report the whole length. */
static int addr_out(const uint8_t *kaddr, int klen, void *uaddr, uint32_t *ulen)
{
    if (!uaddr) return 0;
    int32_t room;
    if (vfs_copy_in(&room, ulen, sizeof room, true)) return -EFAULT;
    if (room < 0) return -EINVAL;
    uint32_t n = (uint32_t)(klen < room ? klen : room);
    if (n && vfs_copy_out(uaddr, kaddr, n, true)) return -EFAULT;
    uint32_t l = (uint32_t)klen;
    if (vfs_copy_out(ulen, &l, sizeof l, true)) return -EFAULT;
    return 0;
}

int64_t sys_bind(int fd, const void *uaddr, uint32_t len)
{
    uint8_t a[SOCKADDR_MAX];
    int r = addr_in(uaddr, len, a);
    if (r) return r;
    SOCK_GET(s, f, fd);
    r = s->ops->bind ? s->ops->bind(s, a, (int)len) : -EOPNOTSUPP;
    file_put(f);
    return r;
}

int64_t sys_connect(int fd, const void *uaddr, uint32_t len)
{
    uint8_t a[SOCKADDR_MAX];
    int r = addr_in(uaddr, len, a);
    if (r) return r;
    SOCK_GET(s, f, fd);
    r = s->ops->connect ? s->ops->connect(s, a, (int)len, nonblocking(s)) : -EOPNOTSUPP;
    file_put(f);
    return r;
}

int64_t sys_listen(int fd, int backlog)
{
    SOCK_GET(s, f, fd);
    int r = s->ops->listen ? s->ops->listen(s, backlog) : -EOPNOTSUPP;
    file_put(f);
    return r;
}

int64_t sys_accept4(int fd, void *uaddr, uint32_t *ulen, int flags)
{
    if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) return -EINVAL;
    SOCK_GET(s, f, fd);
    int64_t r;
    if (!s->ops->accept) {
        r = -EOPNOTSUPP;
        goto out;
    }
    struct socket *ns = socket_alloc(s->family, s->type, s->protocol);
    if (!ns) {
        r = -ENOMEM;
        goto out;
    }
    ns->rcvtimeo_ms = s->rcvtimeo_ms;
    ns->sndtimeo_ms = s->sndtimeo_ms;
    r = s->ops->accept(s, ns, nonblocking(s));
    if (r) {
        kfree(ns);
        goto out;
    }
    uint8_t a[SOCKADDR_MAX];
    int alen = SOCKADDR_MAX;
    if (uaddr && ns->ops->getname(ns, a, &alen, true)) alen = 0;
    int nfd = socket_install(ns, type_flags(flags));
    if (nfd < 0) {
        r = nfd;
        goto out;
    }
    if (uaddr && (r = addr_out(a, alen, uaddr, ulen))) {
        fd_close(current->files, nfd);
        goto out;
    }
    r = nfd;
out:
    file_put(f);
    return r;
}

int64_t sys_accept(int fd, void *uaddr, uint32_t *ulen) { return sys_accept4(fd, uaddr, ulen, 0); }

static int64_t getname(int fd, void *uaddr, uint32_t *ulen, bool peer)
{
    SOCK_GET(s, f, fd);
    uint8_t a[SOCKADDR_MAX];
    int alen = SOCKADDR_MAX;
    int r = s->ops->getname ? s->ops->getname(s, a, &alen, peer) : -EOPNOTSUPP;
    if (!r) r = ulen ? addr_out(a, alen, uaddr, ulen) : -EFAULT;
    file_put(f);
    return r;
}

int64_t sys_getsockname(int fd, void *uaddr, uint32_t *ulen) { return getname(fd, uaddr, ulen, false); }
int64_t sys_getpeername(int fd, void *uaddr, uint32_t *ulen) { return getname(fd, uaddr, ulen, true); }

/* ---- sending and receiving ---- */

int64_t sys_sendto(int fd, const void *buf, uint64_t len, int flags, const void *uaddr, uint32_t alen)
{
    SOCK_GET(s, f, fd);
    struct kmsg m;
    struct iovec_k iov;
    kmsg_one(&m, &iov, (void *)buf, len, true);
    int64_t r = 0;
    if (uaddr) {
        if ((r = addr_in(uaddr, alen, m.name))) goto out;
        m.namelen = (int)alen;
    }
    r = s->ops->sendmsg(s, &m, flags, nonblocking(s));
out:
    file_put(f);
    return r;
}

int64_t sys_recvfrom(int fd, void *buf, uint64_t len, int flags, void *uaddr, uint32_t *ulen)
{
    SOCK_GET(s, f, fd);
    struct kmsg m;
    struct iovec_k iov;
    kmsg_one(&m, &iov, buf, len, true);
    int64_t r = s->ops->recvmsg(s, &m, flags, nonblocking(s));
    if (r >= 0 && uaddr && ulen) {
        int e = addr_out(m.name, m.namelen, uaddr, ulen);
        if (e) r = e;
    }
    file_put(f);
    return r;
}

/* struct msghdr as x86-64 Linux lays it out. */
struct msghdr_u {
    void *name;
    uint32_t namelen;
    uint32_t pad1;
    struct iovec_k *iov;
    uint64_t iovlen;
    void *control;
    uint64_t controllen;
    int32_t flags;
    uint32_t pad2;
};

/* Copy a msghdr's iovec array in; *iovp is kmalloc'd (kfree it). */
static int msg_import(const struct msghdr_u *h, struct kmsg *m, struct iovec_k **iovp)
{
    memset(m, 0, sizeof *m);
    *iovp = NULL;
    if (h->iovlen > UIO_MAXIOV) return -EMSGSIZE;
    struct iovec_k *iov = NULL;
    if (h->iovlen) {
        iov = kmalloc(h->iovlen * sizeof *iov);
        if (!iov) return -ENOMEM;
        if (vfs_copy_in(iov, h->iov, h->iovlen * sizeof *iov, true)) {
            kfree(iov);
            return -EFAULT;
        }
    }
    uint64_t total = 0;
    for (uint64_t i = 0; i < h->iovlen; i++) {
        if ((int64_t)iov[i].len < 0 || total + iov[i].len > INT64_MAX) {
            kfree(iov);
            return -EINVAL;
        }
        total += iov[i].len;
    }
    m->iov = iov;
    m->iovcnt = (int)h->iovlen;
    m->user = true;
    m->total = total;
    *iovp = iov;
    return 0;
}

static int64_t do_sendmsg(struct socket *s, struct msghdr_u *h, int flags)
{
    struct kmsg m;
    struct iovec_k *iov;
    int64_t r = msg_import(h, &m, &iov);
    if (r) return r;
    uint8_t *ctl = NULL;
    if (h->name) {
        if ((r = addr_in(h->name, h->namelen, m.name))) goto out;
        m.namelen = (int)h->namelen;
    }
    if (h->controllen) {
        if (h->controllen > OPTMEM_MAX) {
            r = -ENOBUFS;
            goto out;
        }
        ctl = kmalloc(h->controllen);
        if (!ctl) {
            r = -ENOMEM;
            goto out;
        }
        if (vfs_copy_in(ctl, h->control, h->controllen, true)) {
            r = -EFAULT;
            goto out;
        }
        m.control = ctl;
        m.controllen = h->controllen;
    }
    r = s->ops->sendmsg(s, &m, flags, nonblocking(s));
out:
    kfree(ctl);
    kfree(iov);
    return r;
}

int64_t sys_sendmsg(int fd, const struct msghdr_u *umsg, int flags)
{
    struct msghdr_u h;
    if (vfs_copy_in(&h, umsg, sizeof h, true)) return -EFAULT;
    SOCK_GET(s, f, fd);
    int64_t r = do_sendmsg(s, &h, flags);
    file_put(f);
    return r;
}

static int64_t do_recvmsg(struct socket *s, struct msghdr_u *h, struct msghdr_u *umsg, int flags)
{
    struct kmsg m;
    struct iovec_k *iov;
    int64_t r = msg_import(h, &m, &iov);
    if (r) return r;
    uint8_t *ctl = NULL;
    if (h->control && h->controllen) {
        uint64_t room = h->controllen > 65536 ? 65536 : h->controllen;
        ctl = kzalloc(room);
        if (!ctl) {
            r = -ENOMEM;
            goto out;
        }
        m.control = ctl;
        m.controllen = room;
    }
    m.cloexec = flags & MSG_CMSG_CLOEXEC;
    r = s->ops->recvmsg(s, &m, flags & ~MSG_CMSG_CLOEXEC, nonblocking(s));
    if (r < 0) goto out;
    if (!ctl) m.controllen = 0;
    if (m.controllen && vfs_copy_out(h->control, ctl, m.controllen, true)) {
        r = -EFAULT;
        goto out;
    }
    uint32_t nl = 0;
    if (h->name && m.namelen) {
        nl = (uint32_t)m.namelen;
        uint32_t n = nl < h->namelen ? nl : h->namelen;
        if (vfs_copy_out(h->name, m.name, n, true)) {
            r = -EFAULT;
            goto out;
        }
    }
    int32_t fl = m.flags_out;
    uint64_t cl = m.controllen;
    if (vfs_copy_out(&umsg->namelen, &nl, sizeof nl, true) ||
        vfs_copy_out(&umsg->controllen, &cl, sizeof cl, true) ||
        vfs_copy_out(&umsg->flags, &fl, sizeof fl, true))
        r = -EFAULT;
out:
    kfree(ctl);
    kfree(iov);
    return r;
}

int64_t sys_recvmsg(int fd, struct msghdr_u *umsg, int flags)
{
    struct msghdr_u h;
    if (vfs_copy_in(&h, umsg, sizeof h, true)) return -EFAULT;
    SOCK_GET(s, f, fd);
    int64_t r = do_recvmsg(s, &h, umsg, flags);
    file_put(f);
    return r;
}

/* sendmmsg/recvmmsg: several messages in one call (the glibc resolver
 * sends its A and AAAA queries this way).  struct mmsghdr is a msghdr
 * followed by the byte count of that message. */
struct mmsghdr_u { struct msghdr_u hdr; uint32_t len; uint32_t pad; };
#define MSG_WAITFORONE 0x10000
#define UIO_MAXIOV_MSGS 1024

int64_t sys_sendmmsg(int fd, struct mmsghdr_u *uvec, uint32_t vlen, int flags)
{
    if (vlen > UIO_MAXIOV_MSGS) vlen = UIO_MAXIOV_MSGS;
    SOCK_GET(s, f, fd);
    int64_t r = 0;
    uint32_t done = 0;
    for (; done < vlen; done++) {
        struct msghdr_u h;
        if (vfs_copy_in(&h, &uvec[done].hdr, sizeof h, true)) { r = -EFAULT; break; }
        r = do_sendmsg(s, &h, flags);
        if (r < 0) break;
        uint32_t n = (uint32_t)r;
        if (vfs_copy_out(&uvec[done].len, &n, sizeof n, true)) { r = -EFAULT; break; }
    }
    file_put(f);
    return done ? (int64_t)done : r;
}

int64_t sys_recvmmsg(int fd, struct mmsghdr_u *uvec, uint32_t vlen, int flags, void *utimeout)
{
    (void)utimeout;     /* checked only between messages on Linux too; not kept here */
    if (vlen > UIO_MAXIOV_MSGS) vlen = UIO_MAXIOV_MSGS;
    SOCK_GET(s, f, fd);
    int64_t r = 0;
    uint32_t done = 0;
    int fl = flags & ~MSG_WAITFORONE;
    for (; done < vlen; done++) {
        struct msghdr_u h;
        if (vfs_copy_in(&h, &uvec[done].hdr, sizeof h, true)) { r = -EFAULT; break; }
        r = do_recvmsg(s, &h, &uvec[done].hdr, fl);
        if (r < 0) break;
        uint32_t n = (uint32_t)r;
        if (vfs_copy_out(&uvec[done].len, &n, sizeof n, true)) { r = -EFAULT; break; }
        if (flags & MSG_WAITFORONE) fl |= MSG_DONTWAIT;
    }
    file_put(f);
    return done ? (int64_t)done : r;
}

int64_t sys_shutdown(int fd, int how)
{
    if (how < SHUT_RD || how > SHUT_RDWR) return -EINVAL;
    SOCK_GET(s, f, fd);
    int r = s->ops->shutdown ? s->ops->shutdown(s, how) : -EOPNOTSUPP;
    file_put(f);
    return r;
}

/* ---- options ---- */

struct timeval_k {
    int64_t sec, usec;
};

static int timeo_set(uint64_t *ms, const uint8_t *val, int len)
{
    struct timeval_k tv;
    if (len < (int)sizeof tv) return -EINVAL;
    memcpy(&tv, val, sizeof tv);
    if (tv.usec < 0 || tv.usec >= 1000000) return -EDOM;
    if (tv.sec < 0) {
        *ms = 1;                    /* Linux: a negative timeout means "at once" */
        return 0;
    }
    uint64_t v = (uint64_t)tv.sec * 1000 + (uint64_t)(tv.usec + 999) / 1000;
    *ms = v;
    return 0;
}

int64_t sys_setsockopt(int fd, int level, int name, const void *uval, uint32_t len)
{
    if ((int32_t)len < 0) return -EINVAL;
    uint8_t val[OPT_MAX];
    uint32_t n = len > OPT_MAX ? OPT_MAX : len;
    if (n && vfs_copy_in(val, uval, n, true)) return -EFAULT;
    SOCK_GET(s, f, fd);
    int r = -ENOPROTOOPT;
    int iv = 0;
    bool have_int = n >= sizeof(int);
    if (have_int) memcpy(&iv, val, sizeof iv);
    if (level == SOL_SOCKET) {
        r = 0;
        switch (name) {
        case SO_REUSEADDR:
            if (!have_int) { r = -EINVAL; break; }
            s->reuseaddr = iv != 0;
            break;
        case SO_KEEPALIVE:
            if (!have_int) { r = -EINVAL; break; }
            s->keepalive = iv != 0;
            break;
        case SO_PASSCRED:
            if (!have_int) { r = -EINVAL; break; }
            s->passcred = iv != 0;
            break;
        case SO_RCVBUF: case SO_RCVBUFFORCE:
            if (!have_int) { r = -EINVAL; break; }
            s->rcvbuf = iv < 1152 ? 2304 : (iv > 0x3FFFFFFF ? 0x7FFFFFFE : iv * 2);
            break;
        case SO_SNDBUF: case SO_SNDBUFFORCE:
            if (!have_int) { r = -EINVAL; break; }
            s->sndbuf = iv < 2304 ? 4608 : (iv > 0x3FFFFFFF ? 0x7FFFFFFE : iv * 2);
            break;
        case SO_RCVTIMEO: r = timeo_set(&s->rcvtimeo_ms, val, (int)n); break;
        case SO_SNDTIMEO: r = timeo_set(&s->sndtimeo_ms, val, (int)n); break;
        case SO_REUSEPORT: case SO_LINGER: case SO_OOBINLINE: case SO_RCVLOWAT: case SO_SNDLOWAT:
        case SO_DEBUG: case SO_DONTROUTE: case SO_TIMESTAMP:
            if (!have_int && name != SO_LINGER) { r = -EINVAL; break; }
            break;                  /* accepted; no effect here */
        default:
            r = -ENOPROTOOPT;
            break;
        }
        if (r != -ENOPROTOOPT) goto out;
    }
    r = s->ops->setsockopt ? s->ops->setsockopt(s, level, name, val, (int)n) : -ENOPROTOOPT;
out:
    file_put(f);
    return r;
}

int64_t sys_getsockopt(int fd, int level, int name, void *uval, uint32_t *ulen)
{
    int32_t room;
    if (vfs_copy_in(&room, ulen, sizeof room, true)) return -EFAULT;
    if (room < 0) return -EINVAL;
    SOCK_GET(s, f, fd);
    uint8_t val[OPT_MAX];
    int len = room > OPT_MAX ? OPT_MAX : room;
    int r = -ENOPROTOOPT;
    int iv = 0;
    bool is_int = false;
    if (level == SOL_SOCKET) {
        is_int = true;
        switch (name) {
        case SO_TYPE: iv = s->type; break;
        case SO_DOMAIN: iv = s->family; break;
        case SO_PROTOCOL: iv = s->protocol ? s->protocol : (s->family == AF_INET ?
                                  (s->type == SOCK_STREAM ? IPPROTO_TCP : s->type == SOCK_DGRAM ? IPPROTO_UDP : 0) : 0); break;
        case SO_REUSEADDR: iv = s->reuseaddr; break;
        case SO_KEEPALIVE: iv = s->keepalive; break;
        case SO_PASSCRED: iv = s->passcred; break;
        case SO_RCVBUF: iv = s->rcvbuf; break;
        case SO_SNDBUF: iv = s->sndbuf; break;
        case SO_REUSEPORT: case SO_OOBINLINE: case SO_DEBUG: case SO_DONTROUTE: case SO_TIMESTAMP:
            iv = 0; break;
        case SO_RCVLOWAT: case SO_SNDLOWAT: iv = 1; break;
        case SO_RCVTIMEO: case SO_SNDTIMEO: {
            uint64_t ms = name == SO_RCVTIMEO ? s->rcvtimeo_ms : s->sndtimeo_ms;
            struct timeval_k tv = { (int64_t)(ms / 1000), (int64_t)(ms % 1000) * 1000 };
            is_int = false;
            if (len < (int)sizeof tv) { r = -EINVAL; goto out; }
            memcpy(val, &tv, sizeof tv);
            len = sizeof tv;
            r = 0;
            goto give;
        }
        case SO_LINGER: {
            is_int = false;
            int lg[2] = { 0, 0 };
            if (len < (int)sizeof lg) { r = -EINVAL; goto out; }
            memcpy(val, lg, sizeof lg);
            len = sizeof lg;
            r = 0;
            goto give;
        }
        default: is_int = false; break;
        }
    }
    if (is_int) {
        if (len < (int)sizeof iv) { r = -EINVAL; goto out; }
        memcpy(val, &iv, sizeof iv);
        len = sizeof iv;
        r = 0;
    } else {
        r = s->ops->getsockopt ? s->ops->getsockopt(s, level, name, val, &len) : -ENOPROTOOPT;
        if (r) goto out;
    }
give:
    if (vfs_copy_out(uval, val, (uint64_t)len, true)) { r = -EFAULT; goto out; }
    uint32_t l = (uint32_t)len;
    if (vfs_copy_out(ulen, &l, sizeof l, true)) r = -EFAULT;
out:
    file_put(f);
    return r;
}

/* ---- interface ioctls ---- */

#define SIOCADDRT       0x890B
#define SIOCDELRT       0x890C
#define SIOCGIFNAME     0x8910
#define SIOCGIFCONF     0x8912
#define SIOCGIFFLAGS    0x8913
#define SIOCSIFFLAGS    0x8914
#define SIOCGIFADDR     0x8915
#define SIOCSIFADDR     0x8916
#define SIOCGIFBRDADDR  0x8919
#define SIOCSIFBRDADDR  0x891A
#define SIOCGIFNETMASK  0x891B
#define SIOCSIFNETMASK  0x891C
#define SIOCGIFMETRIC   0x891D
#define SIOCGIFMTU      0x8921
#define SIOCSIFMTU      0x8922
#define SIOCGIFHWADDR   0x8927
#define SIOCGIFINDEX    0x8933
#define SIOCGIFTXQLEN   0x8942

#define ARPHRD_ETHER    1
#define ARPHRD_LOOPBACK 772

#define RTF_UP      0x1
#define RTF_GATEWAY 0x2
#define RTF_HOST    0x4

struct ifreq_k {
    char name[16];
    union {
        struct sockaddr_in_k addr;
        struct { uint16_t family; uint8_t data[14]; } hw;
        int16_t flags;
        int32_t ivalue;
        uint8_t pad[24];
    };
};

struct ifconf_k {
    int32_t len;
    uint32_t pad;
    void *buf;
};

struct rtentry_k {
    uint64_t pad1;
    struct sockaddr_in_k dst, gateway, genmask;
    uint16_t flags;
    uint16_t pad2;
    uint32_t pad2b;
    uint64_t pad3;
    void *pad4;
    int16_t metric;
    uint16_t pad5[3];
    char *dev;
    uint64_t mtu, window;
    uint16_t irtt;
    uint16_t pad6[3];
};

static bool net_admin(void) { return ns_capable(current_net_user_ns(), CAP_NET_ADMIN); }

static void sin_put(struct sockaddr_in_k *sa, uint32_t ip)
{
    memset(sa, 0, sizeof *sa);
    sa->sin_family = AF_INET;
    sa->sin_addr = htonl(ip);
}

static int sin_get(const struct sockaddr_in_k *sa, uint32_t *ip)
{
    if (sa->sin_family != AF_INET) return -EINVAL;
    *ip = ntohl(sa->sin_addr);
    return 0;
}

static bool valid_mask(uint32_t m) { return (m & (~m >> 1)) == 0; }   /* ones, then zeros */

struct conf_walk {
    struct ifreq_k *out;
    int room, used;
    bool fault;
};

static void conf_one(struct netif *dev, void *arg)
{
    struct conf_walk *w = arg;
    if (!dev->addr) return;
    if (w->out) {
        if (w->used + (int)sizeof(struct ifreq_k) > w->room) return;
        struct ifreq_k r;
        memset(&r, 0, sizeof r);
        strlcpy(r.name, dev->name, sizeof r.name);
        sin_put(&r.addr, dev->addr);
        if (vfs_copy_out((uint8_t *)w->out + w->used, &r, sizeof r, true)) w->fault = true;
    }
    w->used += (int)sizeof(struct ifreq_k);
}

static int64_t route_ioctl(uint32_t cmd, uint64_t arg)
{
    if (!net_admin()) return -EPERM;
    struct rtentry_k rt;
    if (vfs_copy_in(&rt, (void *)arg, sizeof rt, true)) return -EFAULT;
    uint32_t dst, gw = 0, mask;
    if (sin_get(&rt.dst, &dst)) return -EINVAL;
    if (rt.flags & RTF_HOST) mask = 0xFFFFFFFF;
    else if (rt.genmask.sin_family == AF_INET) mask = ntohl(rt.genmask.sin_addr);
    else mask = dst ? 0xFFFFFFFF : 0;
    if (!valid_mask(mask) || (dst & ~mask)) return -EINVAL;
    if (cmd == SIOCDELRT) return route_del(dst, mask);
    if (rt.flags & RTF_GATEWAY && sin_get(&rt.gateway, &gw)) return -EINVAL;
    struct netif *dev = NULL;
    if (rt.dev) {
        char name[16];
        if (vfs_copy_in(name, rt.dev, sizeof name, true)) return -EFAULT;
        name[15] = 0;
        if (!(dev = netif_by_name(name))) return -ENODEV;
    } else {
        uint32_t hop;
        dev = route_lookup(gw ? gw : dst, &hop);
        if (!dev || (gw && hop != gw)) return -ENETUNREACH;
    }
    return route_add(dst, mask, gw, dev);
}

/* The interfaces are those of the caller's network namespace: in one of
 * its own, only that namespace's loopback (see net.h). */
int64_t net_ioctl(uint32_t cmd, uint64_t arg)
{
    struct net_ns *ns = net_current();
    if (cmd == SIOCADDRT || cmd == SIOCDELRT) {
        /* a namespace of its own has its loopback's route and no other */
        if (ns) return net_admin() ? -ENETUNREACH : -EPERM;
        mutex_lock(&net_lock);
        int64_t r = route_ioctl(cmd, arg);
        mutex_unlock(&net_lock);
        return r;
    }
    if (cmd == SIOCGIFCONF) {
        struct ifconf_k ic;
        if (vfs_copy_in(&ic, (void *)arg, sizeof ic, true)) return -EFAULT;
        struct conf_walk w = { ic.buf, ic.len, 0, false };
        mutex_lock(&net_lock);
        if (ns) conf_one(netns_lo(ns), &w);
        else netif_foreach(conf_one, &w);
        mutex_unlock(&net_lock);
        if (w.fault) return -EFAULT;
        ic.len = w.used;
        return vfs_copy_out((void *)arg, &ic, sizeof ic.len, true) ? -EFAULT : 0;
    }

    struct ifreq_k ifr;
    if (vfs_copy_in(&ifr, (void *)arg, sizeof ifr, true)) return -EFAULT;
    ifr.name[15] = 0;
    mutex_lock(&net_lock);
    int64_t r = 0;
    struct netif *dev = cmd == SIOCGIFNAME ? netif_by_index_ns(ns, ifr.ivalue) : netif_by_name_ns(ns, ifr.name);
    if (!dev) {
        r = -ENODEV;
        goto out;
    }
    bool set = false;
    uint32_t ip;
    switch (cmd) {
    case SIOCGIFNAME: strlcpy(ifr.name, dev->name, sizeof ifr.name); break;
    case SIOCGIFINDEX: ifr.ivalue = dev->index; break;
    case SIOCGIFFLAGS: ifr.flags = (int16_t)dev->flags; break;
    case SIOCGIFMTU: ifr.ivalue = (int32_t)dev->mtu; break;
    case SIOCGIFMETRIC: ifr.ivalue = 0; break;
    case SIOCGIFTXQLEN: ifr.ivalue = 1000; break;
    case SIOCGIFADDR: sin_put(&ifr.addr, dev->addr); if (!dev->addr) r = -EADDRNOTAVAIL; break;
    case SIOCGIFNETMASK: sin_put(&ifr.addr, dev->netmask); if (!dev->addr) r = -EADDRNOTAVAIL; break;
    case SIOCGIFBRDADDR: sin_put(&ifr.addr, dev->broadcast); if (!dev->addr) r = -EADDRNOTAVAIL; break;
    case SIOCGIFHWADDR:
        memset(&ifr.hw, 0, sizeof ifr.hw);
        ifr.hw.family = (dev->flags & IFF_LOOPBACK) ? ARPHRD_LOOPBACK : ARPHRD_ETHER;
        memcpy(ifr.hw.data, dev->mac, 6);
        break;
    case SIOCSIFFLAGS: case SIOCSIFADDR: case SIOCSIFNETMASK: case SIOCSIFBRDADDR: case SIOCSIFMTU:
        set = true;
        if (!net_admin()) {
            r = -EPERM;
            break;
        }
        switch (cmd) {
        case SIOCSIFFLAGS: {
            uint32_t want = (uint16_t)ifr.flags;
            uint32_t keep = dev->flags & ~(uint32_t)(IFF_UP | IFF_RUNNING);
            dev->flags = keep | (want & IFF_UP) | ((want & IFF_UP) ? IFF_RUNNING : 0);
            break;
        }
        case SIOCSIFADDR:
            if ((r = sin_get(&ifr.addr, &ip))) break;
            if (dev->netns) {
                /* a namespace's loopback: 127.0.0.0/8 or nothing, no routes */
                if (ip && (ip >> 24) != 127) { r = -EINVAL; break; }
                dev->addr = ip;
                dev->netmask = ip ? 0xFF000000 : 0;
                dev->broadcast = 0;
                break;
            }
            if (!dev->netmask || !ip) {
                /* the classful default, as Linux picks one */
                uint32_t m = !ip ? 0 : (ip >> 31) == 0 ? 0xFF000000 : (ip >> 30) == 2 ? 0xFFFF0000 : 0xFFFFFF00;
                netif_set_addr(dev, ip, m);
            } else {
                netif_set_addr(dev, ip, dev->netmask);
            }
            break;
        case SIOCSIFNETMASK:
            if ((r = sin_get(&ifr.addr, &ip))) break;
            if (!valid_mask(ip)) { r = -EINVAL; break; }
            if (dev->netns) { dev->netmask = ip; break; }
            netif_set_addr(dev, dev->addr, ip);
            break;
        case SIOCSIFBRDADDR:
            if ((r = sin_get(&ifr.addr, &ip))) break;
            if (dev->netns) { r = -EINVAL; break; }
            dev->broadcast = ip;
            break;
        case SIOCSIFMTU:
            if (ifr.ivalue < 68 || ifr.ivalue > ((dev->flags & IFF_LOOPBACK) ? 65536 : 1500)) {
                r = -EINVAL;
                break;
            }
            dev->mtu = (uint32_t)ifr.ivalue;
            break;
        }
        break;
    default:
        r = -ENOTTY;
        break;
    }
out:
    mutex_unlock(&net_lock);
    if (!r && !set && vfs_copy_out((void *)arg, &ifr, sizeof ifr, true)) r = -EFAULT;
    return r;
}

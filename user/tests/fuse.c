/*
 * fuse: file systems in user space (kernel/fs/fuse).
 *
 * The test carries its own FUSE daemon, written against the protocol
 * itself (no libfuse): an in-memory tree with a few files that behave
 * badly on purpose ("slow" answers only when interrupted, "hang" never
 * answers, looking up "slowname" takes 1.5 s).  It is mounted the way
 * fusermount does it (open /dev/fuse, mount(2) "fuse.ditto-test" with
 * fd=,rootmode=,user_id=,group_id=) and the cases check what a program
 * sees: stat, read through the page cache and mmap, readdir(plus),
 * readlink, creating, writing, renaming and removing, chmod and times,
 * statfs, /proc/mounts; FORGET for inodes that went; signals turning into
 * FUSE_INTERRUPT; SIGKILL ending a wait the daemon never answers; the rest
 * of the tree staying usable while a daemon is slow; nosuid and nodev;
 * who may use a mount (allow_other); mount(2) refused to users; aborting
 * through fusectl; the daemon dying; umount and lazy umount telling the
 * daemon (its read() fails with ENODEV); a second descriptor by
 * FUSE_DEV_IOC_CLONE; mounts in a mount namespace of their own and seen
 * from one; a Landlock sandbox reading beneath its rule.
 *
 *   fuse                         run the cases (as root)
 *   fuse --serve-fusermount DIR [OPTIONS]  mount DIR through fusermount3 (as
 *                                a user, tools/fusetest.c) and serve until unmounted
 *
 * SPDX-License-Identifier: MIT
 */
#include "t.h"
#include "sbx.h"

#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/fuse.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>

/* ---- the daemon ---- */

#define NN 64
struct node {
    bool used;
    uint64_t parent;
    char name[64];
    uint32_t mode, uid, gid, rdev, nlink;
    char *data;
    size_t size;
    char target[256];
    int64_t nlookup;
    int64_t mtime;
};
static struct node nodes[NN];
static int dfd = -1;
static bool no_create_op;          /* answer CREATE with ENOSYS (an older daemon) */
static struct {
    long inits, lookups, forgets, batch_forgets, interrupts, reads, releases, readdirplus, writes, destroys, creates, opens,
        early_releases, slow_releases;
} st;
static unsigned char *self_exe;
static size_t self_exe_len;

struct deferred { uint64_t unique, nodeid; int kind; double due; };
static struct deferred defer[16];
enum { D_NONE, D_SLOW_READ, D_HANG, D_SLOW_LOOKUP, D_SLOW_ENTRY, D_SLOW_FLUSH };
static bool flushing[NN];          /* a FLUSH of the node not answered yet */

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void msleep(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static uint64_t add_node(uint64_t parent, const char *name, uint32_t mode, const char *data)
{
    for (uint64_t i = 2; i < NN; i++)
        if (!nodes[i].used) {
            struct node *n = &nodes[i];
            memset(n, 0, sizeof *n);
            n->used = true;
            n->parent = parent;
            snprintf(n->name, sizeof n->name, "%s", name);
            n->mode = mode;
            n->nlink = S_ISDIR(mode) ? 2 : 1;
            n->mtime = 1700000000;
            if (data && S_ISLNK(mode)) snprintf(n->target, sizeof n->target, "%s", data);
            else if (data) { n->size = strlen(data); n->data = strdup(data); }
            return i;
        }
    return 0;
}

static void setup_tree(void)
{
    memset(nodes, 0, sizeof nodes);
    nodes[1] = (struct node){ .used = true, .parent = 1, .mode = S_IFDIR | 0755, .nlink = 2, .mtime = 1700000000 };
    add_node(1, "hello", S_IFREG | 0644, "Hello, FUSE!\n");            /* 2 */
    uint64_t d = add_node(1, "dir", S_IFDIR | 0755, NULL);             /* 3 */
    add_node(d, "inner", S_IFREG | 0644, "inner\n");                   /* 4 */
    add_node(1, "link", S_IFLNK | 0777, "hello");                      /* 5 */
    add_node(1, "slow", S_IFREG | 0644, "slow\n");                     /* 6 */
    add_node(1, "hang", S_IFREG | 0644, "hang\n");                     /* 7 */
    uint64_t b = add_node(1, "big", S_IFREG | 0644, NULL);             /* 8 */
    nodes[b].size = 300000;
    nodes[b].data = malloc(nodes[b].size);
    for (size_t i = 0; i < nodes[b].size; i++) nodes[b].data[i] = (char)('a' + (i * 7 + i / 4096) % 26);
    uint64_t s = add_node(1, "suid", S_IFREG | 04755, NULL);           /* 9 */
    nodes[s].data = (char *)self_exe;
    nodes[s].size = self_exe_len;
    uint64_t nl = add_node(1, "null", S_IFCHR | 0666, NULL);           /* 10 */
    nodes[nl].rdev = (1 << 8) | 3;
    add_node(1, ".stats", S_IFREG | 0444, NULL);                       /* 11 */
}

static uint64_t child_of(uint64_t parent, const char *name)
{
    for (uint64_t i = 2; i < NN; i++)
        if (nodes[i].used && nodes[i].parent == parent && !strcmp(nodes[i].name, name)) return i;
    return 0;
}

static void stats_text(struct node *n)
{
    char t[256];
    snprintf(t, sizeof t, "inits=%ld lookups=%ld forgets=%ld batch=%ld interrupts=%ld reads=%ld releases=%ld plus=%ld creates=%ld opens=%ld early=%ld slowrel=%ld\n",
             st.inits, st.lookups, st.forgets, st.batch_forgets, st.interrupts, st.reads, st.releases, st.readdirplus,
             st.creates, st.opens, st.early_releases, st.slow_releases);
    if (n->data) free(n->data);
    n->data = strdup(t);
    n->size = strlen(t);
}

static void fill_attr(uint64_t id, struct fuse_attr *a)
{
    struct node *n = &nodes[id];
    if (!strcmp(n->name, ".stats") && n->parent == 1) stats_text(n);
    memset(a, 0, sizeof *a);
    a->ino = id + 100;
    a->size = S_ISLNK(n->mode) ? strlen(n->target) : n->size;
    a->blocks = (a->size + 511) / 512;
    a->atime = a->mtime = a->ctime = (uint64_t)n->mtime;
    a->mode = n->mode;
    a->nlink = n->nlink;
    a->uid = n->uid;
    a->gid = n->gid;
    a->rdev = n->rdev;
    a->blksize = 4096;
}

static void reply(uint64_t unique, int error, const void *data, size_t len)
{
    struct fuse_out_header h = { (uint32_t)(sizeof h + len), error, unique };
    struct iovec iov[2] = { { &h, sizeof h }, { (void *)data, len } };
    if (writev(dfd, iov, len ? 2 : 1) < 0) {}
}

static void reply_entry(uint64_t unique, uint64_t id)
{
    struct fuse_entry_out e = { 0 };
    e.nodeid = id;
    e.generation = 1;
    e.entry_valid = 10;
    e.attr_valid = 10;
    fill_attr(id, &e.attr);
    nodes[id].nlookup++;
    reply(unique, 0, &e, sizeof e);
}

static void reply_attr(uint64_t unique, uint64_t id)
{
    struct fuse_attr_out o = { 0 };
    o.attr_valid = !strcmp(nodes[id].name, ".stats") ? 0 : 10;
    fill_attr(id, &o.attr);
    reply(unique, 0, &o, sizeof o);
}

static void do_defer(uint64_t unique, uint64_t nodeid, int kind, double after)
{
    for (int i = 0; i < 16; i++)
        if (defer[i].kind == D_NONE) {
            defer[i] = (struct deferred){ unique, nodeid, kind, now_s() + after };
            return;
        }
    reply(unique, -EIO, NULL, 0);
}

static void remove_node(uint64_t id)
{
    struct node *n = &nodes[id];
    n->parent = 0;
    n->name[0] = 0;
    if (n->nlink) n->nlink--;
}

static void readdir_reply(const struct fuse_in_header *h, const struct fuse_read_in *ri, bool plus)
{
    char *out = calloc(1, ri->size + 1);
    size_t used = 0;
    uint64_t list[NN + 2];
    int n = 0;
    list[n++] = h->nodeid;          /* "." */
    list[n++] = nodes[h->nodeid].parent ? nodes[h->nodeid].parent : 1;   /* ".." */
    for (uint64_t i = 2; i < NN; i++)
        if (nodes[i].used && nodes[i].parent == h->nodeid) list[n++] = i;
    for (int i = (int)ri->offset; i < n; i++) {
        const char *name = i == 0 ? "." : i == 1 ? ".." : nodes[list[i]].name;
        size_t nl = strlen(name);
        size_t rec = FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + nl) + (plus ? sizeof(struct fuse_entry_out) : 0);
        if (used + rec > ri->size) break;
        struct fuse_dirent *de;
        if (plus) {
            struct fuse_direntplus *dp = (void *)(out + used);
            if (i >= 2) {
                dp->entry_out.nodeid = list[i];
                dp->entry_out.generation = 1;
                dp->entry_out.entry_valid = 10;
                dp->entry_out.attr_valid = 10;
                fill_attr(list[i], &dp->entry_out.attr);
                nodes[list[i]].nlookup++;
            }
            de = &dp->dirent;
        } else {
            de = (void *)(out + used);
        }
        de->ino = list[i] + 100;
        de->off = (uint64_t)i + 1;
        de->namelen = (uint32_t)nl;
        de->type = (nodes[list[i]].mode & S_IFMT) >> 12;
        memcpy(de->name, name, nl);
        used += rec;
    }
    reply(h->unique, 0, out, used);
    free(out);
}

static void handle(const unsigned char *buf, size_t len)
{
    const struct fuse_in_header *h = (const void *)buf;
    const void *in = buf + sizeof *h;
    uint64_t id = h->nodeid;
    struct node *n = id < NN ? &nodes[id] : NULL;
    if (h->opcode != FUSE_INIT && h->opcode != FUSE_FORGET && h->opcode != FUSE_BATCH_FORGET &&
        h->opcode != FUSE_INTERRUPT && (!n || !n->used)) {
        reply(h->unique, -ENOENT, NULL, 0);
        return;
    }
    switch (h->opcode) {
    case FUSE_INIT: {
        const struct fuse_init_in *ii = in;
        struct fuse_init_out o = { 0 };
        o.major = 7;
        o.minor = 31;
        o.max_readahead = ii->max_readahead;
        o.flags = ii->flags & (FUSE_ASYNC_READ | FUSE_BIG_WRITES | FUSE_DO_READDIRPLUS | FUSE_AUTO_INVAL_DATA);
        o.max_background = 16;
        o.congestion_threshold = 12;
        o.max_write = 131072;
        o.time_gran = 1;
        o.max_pages = 32;
        st.inits++;
        reply(h->unique, 0, &o, sizeof o);
        break;
    }
    case FUSE_LOOKUP: {
        const char *name = in;
        st.lookups++;
        if (!strcmp(name, "slowname")) { do_defer(h->unique, id, D_SLOW_LOOKUP, 1.5); break; }
        if (!strcmp(name, "slowhello")) { do_defer(h->unique, 2, D_SLOW_ENTRY, 1.0); break; }   /* "hello", late */
        uint64_t c = child_of(id, name);
        if (!c) reply(h->unique, -ENOENT, NULL, 0);
        else reply_entry(h->unique, c);
        break;
    }
    case FUSE_FORGET: {
        const struct fuse_forget_in *fi = in;
        st.forgets++;
        if (n) n->nlookup -= (int64_t)fi->nlookup;
        break;
    }
    case FUSE_BATCH_FORGET: {
        const struct fuse_batch_forget_in *bi = in;
        const struct fuse_forget_one *one = (const void *)(bi + 1);
        st.batch_forgets++;
        for (uint32_t i = 0; i < bi->count; i++) {
            st.forgets++;
            if (one[i].nodeid < NN) nodes[one[i].nodeid].nlookup -= (int64_t)one[i].nlookup;
        }
        break;
    }
    case FUSE_GETATTR:
        reply_attr(h->unique, id);
        break;
    case FUSE_SETATTR: {
        const struct fuse_setattr_in *si = in;
        if (si->valid & FATTR_MODE) n->mode = (n->mode & S_IFMT) | (si->mode & 07777);
        if (si->valid & FATTR_UID) n->uid = si->uid;
        if (si->valid & FATTR_GID) n->gid = si->gid;
        if (si->valid & FATTR_SIZE) {
            n->data = realloc(n->data, si->size + 1);
            if (si->size > n->size) memset(n->data + n->size, 0, si->size - n->size);
            n->size = si->size;
        }
        if (si->valid & FATTR_MTIME) n->mtime = (si->valid & FATTR_MTIME_NOW) ? (int64_t)time(NULL) : (int64_t)si->mtime;
        reply_attr(h->unique, id);
        break;
    }
    case FUSE_READLINK:
        reply(h->unique, 0, n->target, strlen(n->target));
        break;
    case FUSE_MKNOD:
    case FUSE_MKDIR:
    case FUSE_SYMLINK: {
        const char *name, *target = NULL;
        uint32_t mode;
        if (h->opcode == FUSE_MKNOD) { mode = ((const struct fuse_mknod_in *)in)->mode; name = (const char *)in + sizeof(struct fuse_mknod_in); }
        else if (h->opcode == FUSE_MKDIR) { mode = S_IFDIR | ((const struct fuse_mkdir_in *)in)->mode; name = (const char *)in + sizeof(struct fuse_mkdir_in); }
        else { mode = S_IFLNK | 0777; name = in; target = name + strlen(name) + 1; }
        if (child_of(id, name)) { reply(h->unique, -EEXIST, NULL, 0); break; }
        uint64_t c = add_node(id, name, mode, target);
        if (!c) { reply(h->unique, -ENOSPC, NULL, 0); break; }
        nodes[c].uid = h->uid;
        nodes[c].gid = h->gid;
        reply_entry(h->unique, c);
        break;
    }
    case FUSE_LINK: {
        uint64_t old = ((const struct fuse_link_in *)in)->oldnodeid;
        const char *name = (const char *)in + sizeof(struct fuse_link_in);
        /* one name per node in this little tree: the new name only counts */
        if (old >= NN || !nodes[old].used) { reply(h->unique, -ENOENT, NULL, 0); break; }
        (void)name;
        nodes[old].nlink++;
        reply_entry(h->unique, old);
        break;
    }
    case FUSE_UNLINK:
    case FUSE_RMDIR: {
        uint64_t c = child_of(id, in);
        if (!c) { reply(h->unique, -ENOENT, NULL, 0); break; }
        if (h->opcode == FUSE_RMDIR) {
            for (uint64_t i = 2; i < NN; i++)
                if (nodes[i].used && nodes[i].parent == c) { reply(h->unique, -ENOTEMPTY, NULL, 0); return; }
        }
        remove_node(c);
        reply(h->unique, 0, NULL, 0);
        break;
    }
    case FUSE_RENAME: {
        uint64_t nd = ((const struct fuse_rename_in *)in)->newdir;
        const char *on = (const char *)in + sizeof(struct fuse_rename_in), *nn = on + strlen(on) + 1;
        uint64_t c = child_of(id, on);
        if (!c) { reply(h->unique, -ENOENT, NULL, 0); break; }
        uint64_t victim = child_of(nd, nn);
        if (victim) remove_node(victim);
        nodes[c].parent = nd;
        snprintf(nodes[c].name, sizeof nodes[c].name, "%s", nn);
        reply(h->unique, 0, NULL, 0);
        break;
    }
    case FUSE_CREATE: {
        /* make and open in one step, as sshfs does over SFTP: the new file
           opens for writing whatever its mode says */
        if (no_create_op) { reply(h->unique, -ENOSYS, NULL, 0); break; }
        st.creates++;
        const struct fuse_create_in *ci = in;
        const char *name = (const char *)in + sizeof(struct fuse_create_in);
        uint64_t c = child_of(id, name);
        if (c && (ci->flags & O_EXCL)) { reply(h->unique, -EEXIST, NULL, 0); break; }
        if (!c) {
            c = add_node(id, name, S_IFREG | (ci->mode & 07777), NULL);
            if (!c) { reply(h->unique, -ENOSPC, NULL, 0); break; }
            nodes[c].uid = h->uid;
            nodes[c].gid = h->gid;
        }
        struct { struct fuse_entry_out e; struct fuse_open_out o; } r = { 0 };
        r.e.nodeid = c;
        r.e.generation = 1;
        r.e.entry_valid = r.e.attr_valid = 10;
        fill_attr(c, &r.e.attr);
        nodes[c].nlookup++;
        r.o.fh = c;
        reply(h->unique, 0, &r, sizeof r);
        break;
    }
    case FUSE_OPEN:
        /* the daemon decides who may (no default_permissions), as an SFTP
           server opening the file as its user would */
        st.opens++;
        if (h->uid != 0 && (((const struct fuse_open_in *)in)->flags & O_ACCMODE) != O_RDONLY &&
            !(n->mode & 0200) && strcmp(n->name, ".stats")) {
            reply(h->unique, -EACCES, NULL, 0);
            break;
        }
        /* fall through */
    case FUSE_OPENDIR: {
        struct fuse_open_out o = { id, FOPEN_KEEP_CACHE, 0 };
        if (!strcmp(n->name, ".stats")) o.open_flags = FOPEN_DIRECT_IO;
        reply(h->unique, 0, &o, sizeof o);
        break;
    }
    case FUSE_READ: {
        const struct fuse_read_in *ri = in;
        if (strcmp(n->name, ".stats")) st.reads++;
        if (!strcmp(n->name, "slow")) { do_defer(h->unique, id, D_SLOW_READ, 5); break; }
        if (!strcmp(n->name, "hang")) { do_defer(h->unique, id, D_HANG, 1e9); break; }
        if (!strcmp(n->name, ".stats")) stats_text(n);
        size_t off = ri->offset < n->size ? (size_t)ri->offset : n->size;
        size_t k = n->size - off < ri->size ? n->size - off : ri->size;
        reply(h->unique, 0, n->data + off, k);
        break;
    }
    case FUSE_WRITE: {
        const struct fuse_write_in *wi = in;
        const char *data = (const char *)(wi + 1);
        st.writes++;
        size_t end = (size_t)wi->offset + wi->size;
        if (end > n->size) {
            n->data = realloc(n->data, end + 1);
            memset(n->data + n->size, 0, end - n->size);
            n->size = end;
        }
        memcpy(n->data + wi->offset, data, wi->size);
        n->mtime++;
        struct fuse_write_out o = { wi->size, 0 };
        reply(h->unique, 0, &o, sizeof o);
        break;
    }
    case FUSE_STATFS: {
        struct fuse_statfs_out o = { 0 };
        o.st.blocks = 1000;
        o.st.bfree = o.st.bavail = 500;
        o.st.files = NN;
        o.st.ffree = 10;
        o.st.bsize = o.st.frsize = 4096;
        o.st.namelen = 255;
        reply(h->unique, 0, &o, sizeof o);
        break;
    }
    case FUSE_RELEASE:
    case FUSE_RELEASEDIR:
        st.releases++;
        if (!strcmp(n->name, "slowflush")) st.slow_releases++;
        if (flushing[id]) st.early_releases++;      /* the handle went while it was flushed */
        reply(h->unique, 0, NULL, 0);
        break;
    case FUSE_FLUSH:
        if (!strcmp(n->name, "slowflush")) { flushing[id] = true; do_defer(h->unique, id, D_SLOW_FLUSH, 0.5); break; }
        reply(h->unique, 0, NULL, 0);
        break;
    case FUSE_FSYNC:
    case FUSE_FSYNCDIR:
        reply(h->unique, 0, NULL, 0);
        break;
    case FUSE_READDIR:
    case FUSE_READDIRPLUS:
        if (h->opcode == FUSE_READDIRPLUS) st.readdirplus++;
        readdir_reply(h, in, h->opcode == FUSE_READDIRPLUS);
        break;
    case FUSE_INTERRUPT: {
        uint64_t u = ((const struct fuse_interrupt_in *)in)->unique;
        st.interrupts++;
        for (int i = 0; i < 16; i++)
            if (defer[i].kind != D_NONE && defer[i].unique == u) {
                reply(u, -EINTR, NULL, 0);
                defer[i].kind = D_NONE;
                return;
            }
        reply(h->unique, -EAGAIN, NULL, 0);     /* not seen yet: ask again */
        break;
    }
    case FUSE_DESTROY:
        st.destroys++;
        reply(h->unique, 0, NULL, 0);
        break;
    default:
        reply(h->unique, -ENOSYS, NULL, 0);
        break;
    }
    (void)len;
}

/* Serve until the kernel says the connection ended: 0 for ENODEV. */
static int serve(void)
{
    static unsigned char buf[132 * 1024 + 4096];
    for (;;) {
        double next = 1e18;
        for (int i = 0; i < 16; i++)
            if (defer[i].kind != D_NONE && defer[i].due < next) next = defer[i].due;
        int timeout = next > 1e17 ? -1 : (int)((next - now_s()) * 1000) + 1;
        if (timeout < -1) timeout = 0;
        struct pollfd p = { dfd, POLLIN, 0 };
        int pr = poll(&p, 1, timeout);
        for (int i = 0; i < 16; i++)
            if (defer[i].kind != D_NONE && defer[i].due <= now_s()) {
                if (defer[i].kind == D_SLOW_READ) reply(defer[i].unique, 0, "slow\n", 5);
                else if (defer[i].kind == D_SLOW_LOOKUP) reply(defer[i].unique, -ENOENT, NULL, 0);
                else if (defer[i].kind == D_SLOW_ENTRY) reply_entry(defer[i].unique, defer[i].nodeid);
                else if (defer[i].kind == D_SLOW_FLUSH) { flushing[defer[i].nodeid] = false; reply(defer[i].unique, 0, NULL, 0); }
                defer[i].kind = D_NONE;
            }
        if (pr <= 0) continue;
        if (p.revents & POLLERR) {
            /* aborted or unmounted: read() says which */
        }
        ssize_t n = read(dfd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == ENOENT) continue;
            return errno == ENODEV ? 0 : 3;
        }
        if ((size_t)n < sizeof(struct fuse_in_header)) return 4;
        handle(buf, (size_t)n);
    }
}

static void read_self(void)
{
    if (self_exe) return;
    int fd = open("/proc/self/exe", O_RDONLY);
    if (fd < 0) return;
    size_t cap = 1 << 20;
    self_exe = malloc(cap);
    ssize_t r;
    while ((r = read(fd, self_exe + self_exe_len, cap - self_exe_len)) > 0) {
        self_exe_len += (size_t)r;
        if (self_exe_len == cap) self_exe = realloc(self_exe, cap *= 2);
    }
    close(fd);
}

struct mnt { pid_t daemon; char dir[64]; };

/* Mount a fresh tree at dir as root does it; the daemon is a child. */
static bool do_mount(struct mnt *m, const char *dir, unsigned long flags, const char *extra, bool clone_fd)
{
    snprintf(m->dir, sizeof m->dir, "%s", dir);
    mkdir(dir, 0755);
    int fd = open("/dev/fuse", O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    char opts[256];
    snprintf(opts, sizeof opts, "fd=%d,rootmode=40000%s%s%s", fd, extra && strstr(extra, "user_id") ? "" : ",user_id=0,group_id=0",
             extra && *extra ? "," : "", extra ? extra : "");
    if (mount("ditto-test", dir, "fuse.ditto-test", flags, opts) < 0) { close(fd); return false; }
    read_self();
    m->daemon = fork();
    if (m->daemon == 0) {
        dfd = fd;
        if (clone_fd) {
            int nf = open("/dev/fuse", O_RDWR);
            uint32_t old = (uint32_t)fd;
            if (nf < 0 || ioctl(nf, FUSE_DEV_IOC_CLONE, &old) < 0) _exit(5);
            close(fd);
            dfd = nf;
        }
        setup_tree();
        _exit(serve());
    }
    close(fd);
    return m->daemon > 0;
}

/* The daemon's exit status (wait up to t seconds; -1 when it did not end). */
static int daemon_exit(struct mnt *m, double t)
{
    double end = now_s() + t;
    for (;;) {
        int s;
        pid_t p = waitpid(m->daemon, &s, WNOHANG);
        if (p == m->daemon) return WIFEXITED(s) ? WEXITSTATUS(s) : 100 + WTERMSIG(s);
        if (now_s() > end) return -1;
        msleep(20);
    }
}

static void stop(struct mnt *m)
{
    if (umount2(m->dir, MNT_DETACH) < 0) {}
    if (daemon_exit(m, 2) < 0) { kill(m->daemon, SIGKILL); daemon_exit(m, 2); }
    rmdir(m->dir);
    errno = 0;
}

static char *slurp(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 4096, n = 0;
    char *b = malloc(cap + 1);
    ssize_t r;
    while ((r = read(fd, b + n, cap - n)) > 0) {
        n += (size_t)r;
        if (n == cap) b = realloc(b, (cap *= 2) + 1);
    }
    close(fd);
    b[n] = 0;
    if (len) *len = n;
    return b;
}

static long stat_of(const char *mnt, const char *key)
{
    char path[128];
    snprintf(path, sizeof path, "%s/.stats", mnt);
    char *t = slurp(path, NULL);
    if (!t) return -1;
    char k[32];
    snprintf(k, sizeof k, "%s=", key);
    char *p = strstr(t, k);
    long v = p ? strtol(p + strlen(k), NULL, 10) : -1;
    free(t);
    return v;
}

static bool mounted(const char *dir)
{
    char *t = slurp("/proc/mounts", NULL);
    char want[96];
    snprintf(want, sizeof want, " %s fuse", dir);
    bool r = t && strstr(t, want);
    free(t);
    return r;
}

/* Run fn in a child as uid (and group uid); its exit status. */
static int as_uid(uid_t uid, int (*fn)(void *), void *arg)
{
    pid_t p = fork();
    if (p == 0) {
        if (setgroups(0, NULL) || setgid(uid) || setuid(uid)) _exit(100);
        _exit(fn(arg));
    }
    int s;
    waitpid(p, &s, 0);
    return WIFEXITED(s) ? WEXITSTATUS(s) : 200 + WTERMSIG(s);
}

/* ---- the cases ---- */

T(tree)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-a", 0, NULL, false));
    struct stat s;
    CHECK_EQ(stat("/tmp/fuse-a", &s), 0);
    CHECK(S_ISDIR(s.st_mode));
    CHECK_EQ(stat("/tmp/fuse-a/hello", &s), 0);
    CHECK_EQ(s.st_size, 13);
    CHECK_EQ(s.st_ino, 102);
    char *t = slurp("/tmp/fuse-a/hello", NULL);
    CHECK(t && !strcmp(t, "Hello, FUSE!\n"));
    free(t);
    t = slurp("/tmp/fuse-a/link", NULL);
    CHECK(t && !strcmp(t, "Hello, FUSE!\n"));
    free(t);
    char lb[64] = "";
    CHECK_EQ(readlink("/tmp/fuse-a/link", lb, sizeof lb), 5);
    CHECK(!strncmp(lb, "hello", 5));
    t = slurp("/tmp/fuse-a/dir/inner", NULL);
    CHECK(t && !strcmp(t, "inner\n"));
    free(t);
    CHECK_ERR(stat("/tmp/fuse-a/nothing", &s), ENOENT);
    DIR *d = opendir("/tmp/fuse-a");
    int seen = 0, dots = 0;
    struct dirent *de;
    while (d && (de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) dots++;
        else if (!strcmp(de->d_name, "hello") && de->d_type == DT_REG) seen++;
        else if (!strcmp(de->d_name, "dir") && de->d_type == DT_DIR) seen++;
        else if (!strcmp(de->d_name, "link") && de->d_type == DT_LNK) seen++;
    }
    if (d) closedir(d);
    CHECK_EQ(seen, 3);
    CHECK_EQ(dots, 2);
    struct statfs sf;
    CHECK_EQ(statfs("/tmp/fuse-a", &sf), 0);
    CHECK_EQ((unsigned long)sf.f_type, 0x65735546);
    CHECK_EQ(sf.f_blocks, 1000);
    CHECK_EQ(sf.f_bavail, 500);
    t = slurp("/proc/mounts", NULL);
    CHECK(t && strstr(t, "ditto-test /tmp/fuse-a fuse.ditto-test rw,relatime,user_id=0,group_id=0 0 0"));
    free(t);
    CHECK_EQ(stat_of("/tmp/fuse-a", "inits"), 1);
    stop(&m);
}

T(read_cache_and_mmap)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-b", 0, NULL, false));
    size_t n = 0;
    char *t = slurp("/tmp/fuse-b/big", &n);
    CHECK_EQ(n, 300000);
    bool ok = t != NULL;
    for (size_t i = 0; ok && i < n; i++) ok = t[i] == (char)('a' + (i * 7 + i / 4096) % 26);
    CHECK(ok);
    free(t);
    /* 300000 bytes in 128 KiB pieces: 3 reads, not 74 */
    long r1 = stat_of("/tmp/fuse-b", "reads");
    CHECK(r1 >= 3 && r1 <= 5);
    int fd = open("/tmp/fuse-b/big", O_RDONLY);
    CHECK(fd >= 0);
    char *p = mmap(NULL, 300000, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(p != MAP_FAILED);
    ok = p != MAP_FAILED;
    for (size_t i = 0; ok && i < 300000; i += 997) ok = p[i] == (char)('a' + (i * 7 + i / 4096) % 26);
    CHECK(ok);
    if (p != MAP_FAILED) munmap(p, 300000);
    close(fd);
    /* the pages came from the cache: no more reads */
    CHECK_EQ(stat_of("/tmp/fuse-b", "reads"), r1);
    stop(&m);
}

T(make_and_change)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-c", 0, NULL, false));
    int fd = open("/tmp/fuse-c/new", O_WRONLY | O_CREAT | O_EXCL, 0640);
    CHECK(fd >= 0);
    char block[4000];
    memset(block, 'x', sizeof block);
    CHECK_EQ(write(fd, block, sizeof block), 4000);
    CHECK_EQ(write(fd, block, sizeof block), 4000);
    CHECK_EQ(write(fd, "end", 3), 3);
    close(fd);
    struct stat s;
    CHECK_EQ(stat("/tmp/fuse-c/new", &s), 0);
    CHECK_EQ(s.st_size, 8003);
    CHECK_EQ(s.st_mode & 07777, 0640);
    size_t n;
    char *t = slurp("/tmp/fuse-c/new", &n);
    CHECK(n == 8003 && t && !memcmp(t + 8000, "end", 3) && t[3999] == 'x');
    free(t);
    CHECK_EQ(truncate("/tmp/fuse-c/new", 5), 0);
    CHECK_EQ(stat("/tmp/fuse-c/new", &s), 0);
    CHECK_EQ(s.st_size, 5);
    CHECK_EQ(chmod("/tmp/fuse-c/new", 0600), 0);
    CHECK_EQ(stat("/tmp/fuse-c/new", &s), 0);
    CHECK_EQ(s.st_mode & 07777, 0600);
    struct timespec ts[2] = { { 1600000000, 0 }, { 1600000000, 0 } };
    CHECK_EQ(utimensat(AT_FDCWD, "/tmp/fuse-c/new", ts, 0), 0);
    CHECK_EQ(stat("/tmp/fuse-c/new", &s), 0);
    CHECK_EQ(s.st_mtime, 1600000000);
    fd = open("/tmp/fuse-c/new", O_WRONLY | O_APPEND);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "++", 2), 2);
    close(fd);
    t = slurp("/tmp/fuse-c/new", &n);
    CHECK(n == 7 && t && !memcmp(t, "xxxxx++", 7));
    free(t);
    CHECK_EQ(rename("/tmp/fuse-c/new", "/tmp/fuse-c/dir/moved"), 0);
    CHECK_ERR(stat("/tmp/fuse-c/new", &s), ENOENT);
    CHECK_EQ(stat("/tmp/fuse-c/dir/moved", &s), 0);
    CHECK_EQ(mkdir("/tmp/fuse-c/sub", 0750), 0);
    CHECK_EQ(stat("/tmp/fuse-c/sub", &s), 0);
    CHECK(S_ISDIR(s.st_mode));
    CHECK_EQ(symlink("dir/moved", "/tmp/fuse-c/sym"), 0);
    t = slurp("/tmp/fuse-c/sym", &n);
    CHECK(n == 7 && t && !memcmp(t, "xxxxx++", 7));
    free(t);
    CHECK_EQ(link("/tmp/fuse-c/hello", "/tmp/fuse-c/hello2"), 0);
    CHECK_EQ(stat("/tmp/fuse-c/hello", &s), 0);
    CHECK_EQ(s.st_nlink, 2);
    CHECK_ERR(rmdir("/tmp/fuse-c/dir"), ENOTEMPTY);
    CHECK_EQ(rmdir("/tmp/fuse-c/sub"), 0);
    CHECK_EQ(unlink("/tmp/fuse-c/dir/moved"), 0);
    CHECK_EQ(unlink("/tmp/fuse-c/sym"), 0);
    CHECK_ERR(stat("/tmp/fuse-c/dir/moved", &s), ENOENT);
    /* the inodes that went are forgotten (FORGET, or BATCH_FORGET) */
    long f = -1;
    for (int i = 0; i < 50 && f <= 0; i++) { f = stat_of("/tmp/fuse-c", "forgets"); if (f <= 0) msleep(20); }
    CHECK(f > 0);
    stop(&m);
}


/* open(O_CREAT) is one FUSE_CREATE (Linux's atomic open): a new file whose
 * mode gives no write bit still opens for writing, as git's object files
 * (0444) need over sshfs; a daemon without CREATE gets MKNOD and OPEN. */
static int make_readonly_file(void *arg)
{
    (void)arg;
    int fd = open("/tmp/fuse-s/ro-new", O_RDWR | O_CREAT | O_EXCL, 0444);
    if (fd < 0) return 1;
    if (write(fd, "abc", 3) != 3) return 2;
    close(fd);
    errno = 0;
    if (open("/tmp/fuse-s/ro-new", O_WRONLY) >= 0 || errno != EACCES) return 3;     /* the daemon says no now */
    return 0;
}

T(create_opens_in_one_step)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-s", 0, "allow_other", false));
    CHECK_EQ(as_uid(1000, make_readonly_file, NULL), 0);
    CHECK_EQ(stat_of("/tmp/fuse-s", "creates"), 1);
    size_t n;
    char *t = slurp("/tmp/fuse-s/ro-new", &n);
    CHECK(t && n == 3 && !memcmp(t, "abc", 3));
    free(t);
    struct stat s;
    CHECK_EQ(stat("/tmp/fuse-s/ro-new", &s), 0);
    CHECK_EQ(s.st_mode & 07777, 0444);
    CHECK_EQ(s.st_uid, 1000);
    stop(&m);

    no_create_op = true;
    CHECK(do_mount(&m, "/tmp/fuse-t", 0, NULL, false));
    no_create_op = false;
    int fd = open("/tmp/fuse-t/made", O_WRONLY | O_CREAT, 0644);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "xy", 2), 2);
    close(fd);
    CHECK_EQ(stat_of("/tmp/fuse-t", "creates"), 0);
    CHECK(stat_of("/tmp/fuse-t", "opens") >= 1);
    t = slurp("/tmp/fuse-t/made", &n);
    CHECK(t && n == 2 && !memcmp(t, "xy", 2));
    free(t);
    stop(&m);
}
T(readdirplus_fills_names)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-d", 0, NULL, false));
    DIR *d = opendir("/tmp/fuse-d/dir");
    while (d && readdir(d)) {}
    if (d) closedir(d);
    CHECK(stat_of("/tmp/fuse-d", "plus") >= 1);
    long l0 = stat_of("/tmp/fuse-d", "lookups");
    struct stat s;
    CHECK_EQ(stat("/tmp/fuse-d/dir/inner", &s), 0);
    CHECK_EQ(s.st_size, 6);
    /* "inner" came with the listing: no LOOKUP for it */
    CHECK_EQ(stat_of("/tmp/fuse-d", "lookups"), l0);
    stop(&m);
}

static void on_usr1(int sig) { (void)sig; }

static int read_slow(void *arg)
{
    struct sigaction sa = { 0 };
    sa.sa_handler = on_usr1;        /* no SA_RESTART */
    sigaction(SIGUSR1, &sa, NULL);
    char b[16];
    int fd = open((const char *)arg, O_RDONLY);
    if (fd < 0) return 1;
    ssize_t r = read(fd, b, sizeof b);
    return r < 0 && errno == EINTR ? 0 : r < 0 ? 2 : 3;
}

T(signal_interrupts)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-e", 0, NULL, false));
    pid_t p = fork();
    if (p == 0) _exit(read_slow("/tmp/fuse-e/slow"));
    msleep(300);
    kill(p, SIGUSR1);
    int s = -1;
    double t0 = now_s();
    waitpid(p, &s, 0);
    CHECK(WIFEXITED(s) && WEXITSTATUS(s) == 0);
    CHECK(now_s() - t0 < 2);
    CHECK(stat_of("/tmp/fuse-e", "interrupts") >= 1);
    stop(&m);
}

T(sigkill_ends_a_hung_wait)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-f", 0, NULL, false));
    pid_t p = fork();
    if (p == 0) {
        char b[8];
        int fd = open("/tmp/fuse-f/hang", O_RDONLY);
        if (read(fd, b, sizeof b) < 0) {}
        _exit(0);
    }
    msleep(300);
    kill(p, SIGKILL);
    int s = -1;
    double t0 = now_s();
    waitpid(p, &s, 0);
    CHECK(WIFSIGNALED(s) && WTERMSIG(s) == SIGKILL);
    CHECK(now_s() - t0 < 2);
    stop(&m);
}


/* A lookup whose caller is killed while the daemon works on it: the answer
 * that comes later is given back (FORGET), or the daemon would keep the
 * node counted for good. */
T(a_killed_lookup_is_forgotten)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-u", 0, NULL, false));
    long before = stat_of("/tmp/fuse-u", "forgets") + stat_of("/tmp/fuse-u", "batch");
    pid_t p = fork();
    if (p == 0) {
        struct stat s;
        stat("/tmp/fuse-u/slowhello", &s);
        _exit(0);
    }
    msleep(300);
    kill(p, SIGKILL);
    int s = -1;
    waitpid(p, &s, 0);
    CHECK(WIFSIGNALED(s) && WTERMSIG(s) == SIGKILL);
    long after = before;
    for (int i = 0; i < 100 && after <= before; i++) {
        msleep(30);
        after = stat_of("/tmp/fuse-u", "forgets") + stat_of("/tmp/fuse-u", "batch");
    }
    CHECK(after > before);
    stop(&m);
}

/* close() of a written file: FLUSH, and the RELEASE only once the FLUSH is
 * answered, as on Linux.  libfuse serves requests on several threads, and
 * sshfs frees its handle in RELEASE while FLUSH still waits on it. */
T(release_waits_for_flush)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-v", 0, NULL, false));
    int fd = open("/tmp/fuse-v/slowflush", O_WRONLY | O_CREAT, 0644);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "x", 1), 1);
    close(fd);
    long rel = 0;
    for (int i = 0; i < 100 && rel < 1; i++) {
        msleep(30);
        rel = stat_of("/tmp/fuse-v", "slowrel");
    }
    CHECK_EQ(rel, 1);
    CHECK_EQ(stat_of("/tmp/fuse-v", "early"), 0);
    stop(&m);
}
static int stat_slowname(void *arg)
{
    struct stat s;
    return stat((const char *)arg, &s) < 0 && errno == ENOENT ? 0 : 1;
}

T(a_slow_daemon_holds_up_only_its_users)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-g", 0, NULL, false));
    pid_t p = fork();
    if (p == 0) _exit(stat_slowname("/tmp/fuse-g/slowname"));
    msleep(200);
    double t0 = now_s();
    struct stat s;
    CHECK_EQ(stat("/tmp", &s), 0);
    CHECK_EQ(stat("/proc/self/status", &s), 0);
    int fd = open("/tmp/fuse-g-other", O_WRONLY | O_CREAT, 0600);
    CHECK(fd >= 0);
    close(fd);
    unlink("/tmp/fuse-g-other");
    double took = now_s() - t0;
    CHECK(took < 0.5);
    int st2 = -1;
    waitpid(p, &st2, 0);
    CHECK(WIFEXITED(st2) && WEXITSTATUS(st2) == 0);
    stop(&m);
}

static int run_euid(void *arg)
{
    int pfd[2];
    if (pipe(pfd)) return 90;
    pid_t p = fork();
    if (p == 0) {
        dup2(pfd[1], 1);
        execl((const char *)arg, "suid", "--euid", (char *)NULL);
        _exit(91);
    }
    close(pfd[1]);
    char b[32] = "";
    ssize_t n = read(pfd[0], b, sizeof b - 1);
    if (n > 0) b[n] = 0;
    int s;
    waitpid(p, &s, 0);
    return atoi(b) == 0 && b[0] == '0' ? 10 : atoi(b) == 1000 ? 11 : 12;
}

static int open_null(void *arg)
{
    int fd = open((const char *)arg, O_RDWR);
    if (fd >= 0) { close(fd); return 0; }
    return errno == EACCES ? 1 : 2;
}

T(nosuid_nodev)
{
    struct mnt a, b;
    CHECK(do_mount(&a, "/tmp/fuse-h", 0, "allow_other", false));
    CHECK(do_mount(&b, "/tmp/fuse-i", MS_NOSUID | MS_NODEV, "allow_other", true));
    /* set-user-id root: honoured on the plain mount, not on the nosuid one */
    CHECK_EQ(as_uid(1000, run_euid, "/tmp/fuse-h/suid"), 10);
    CHECK_EQ(as_uid(1000, run_euid, "/tmp/fuse-i/suid"), 11);
    CHECK_EQ(open_null("/tmp/fuse-h/null"), 0);
    CHECK_EQ(open_null("/tmp/fuse-i/null"), 1);
    char *t = slurp("/proc/mounts", NULL);
    CHECK(t && strstr(t, "/tmp/fuse-i fuse.ditto-test rw,nosuid,nodev,relatime,user_id=0,group_id=0,allow_other"));
    free(t);
    stop(&a);
    stop(&b);
}

static int stat_hello(void *arg)
{
    struct stat s;
    char p[96];
    snprintf(p, sizeof p, "%s/hello", (const char *)arg);
    if (stat(p, &s) == 0) return 0;
    return errno == EACCES ? 1 : 2;
}

static int try_mount(void *arg)
{
    (void)arg;
    int fd = open("/dev/fuse", O_RDWR);
    if (fd < 0) return 3;
    char o[96];
    snprintf(o, sizeof o, "fd=%d,rootmode=40000,user_id=1000,group_id=1000", fd);
    if (mount("x", "/tmp", "fuse", 0, o) == 0) return 4;
    return errno == EPERM ? 0 : 5;
}

T(who_may_use_it)
{
    struct mnt a, b;
    CHECK(do_mount(&a, "/tmp/fuse-j", 0, "user_id=1000,group_id=1000", false));
    CHECK(do_mount(&b, "/tmp/fuse-k", 0, "user_id=1000,group_id=1000,allow_other", false));
    CHECK_EQ(as_uid(1000, stat_hello, "/tmp/fuse-j"), 0);
    CHECK_EQ(as_uid(1001, stat_hello, "/tmp/fuse-j"), 1);
    CHECK_EQ(stat_hello("/tmp/fuse-j"), 1);       /* root too, as on Linux */
    CHECK_EQ(as_uid(1001, stat_hello, "/tmp/fuse-k"), 0);
    CHECK_EQ(as_uid(1000, try_mount, NULL), 0);
    stop(&a);
    stop(&b);
}

static int read_err(void *arg)
{
    char b[8];
    int fd = open((const char *)arg, O_RDONLY);
    if (fd < 0) return 1;
    ssize_t r = read(fd, b, sizeof b);
    return r < 0 && errno == ENOTCONN ? 0 : 2;
}

T(abort_through_fusectl)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-l", 0, NULL, false));
    mkdir("/tmp/fusectl", 0755);
    CHECK_EQ(mount("fusectl", "/tmp/fusectl", "fusectl", 0, NULL), 0);
    struct stat s;
    CHECK_EQ(stat("/tmp/fuse-l", &s), 0);
    char path[96];
    snprintf(path, sizeof path, "/tmp/fusectl/%u/abort", (unsigned)s.st_dev);
    CHECK_EQ(access(path, F_OK), 0);
    char w[96];
    snprintf(w, sizeof w, "/tmp/fusectl/%u/waiting", (unsigned)s.st_dev);
    pid_t p = fork();
    if (p == 0) _exit(read_err("/tmp/fuse-l/hang"));
    msleep(300);
    char *t = slurp(w, NULL);
    CHECK(t && atoi(t) >= 1);
    free(t);
    int fd = open(path, O_WRONLY);
    CHECK(fd >= 0);
    CHECK_EQ(write(fd, "1", 1), 1);
    close(fd);
    int st2 = -1;
    waitpid(p, &st2, 0);
    CHECK(WIFEXITED(st2) && WEXITSTATUS(st2) == 0);
    CHECK_EQ(daemon_exit(&m, 2), 0);           /* its read() said ENODEV */
    msleep(100);
    CHECK(!mounted("/tmp/fuse-l"));             /* the daemon went: the mount too */
    CHECK_EQ(umount("/tmp/fusectl"), 0);
    rmdir("/tmp/fusectl");
    stop(&m);
}

T(the_daemon_dies)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-m", 0, NULL, false));
    pid_t p = fork();
    if (p == 0) _exit(read_err("/tmp/fuse-m/hang"));
    msleep(300);
    kill(m.daemon, SIGKILL);
    int st2 = -1;
    waitpid(p, &st2, 0);
    CHECK(WIFEXITED(st2) && WEXITSTATUS(st2) == 0);
    CHECK_EQ(daemon_exit(&m, 2), 100 + SIGKILL);
    CHECK(!mounted("/tmp/fuse-m"));
    struct stat s;
    CHECK_EQ(stat("/tmp/fuse-m", &s), 0);       /* the directory again */
    CHECK(s.st_dev != 0);
    rmdir("/tmp/fuse-m");
    errno = 0;
}

T(umount_tells_the_daemon)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-n", 0, NULL, false));
    struct stat s;
    CHECK_EQ(stat("/tmp/fuse-n/hello", &s), 0);
    CHECK_EQ(umount("/tmp/fuse-n"), 0);
    CHECK_EQ(daemon_exit(&m, 2), 0);
    CHECK(!mounted("/tmp/fuse-n"));
    rmdir("/tmp/fuse-n");
}

T(lazy_umount_waits_for_open_files)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-o", 0, NULL, false));
    int fd = open("/tmp/fuse-o/dir/inner", O_RDONLY);
    CHECK(fd >= 0);
    CHECK_EQ(umount2("/tmp/fuse-o", MNT_DETACH), 0);
    CHECK(!mounted("/tmp/fuse-o"));
    struct stat s;
    CHECK_ERR(stat("/tmp/fuse-o/hello", &s), ENOENT);
    CHECK_EQ(daemon_exit(&m, 0.3), -1);         /* still serving the open file */
    char b[16] = "";
    CHECK_EQ(pread(fd, b, sizeof b, 0), 6);
    CHECK(!memcmp(b, "inner\n", 6));
    close(fd);
    CHECK_EQ(daemon_exit(&m, 2), 0);
    rmdir("/tmp/fuse-o");
    errno = 0;
}

/* A mount namespace (unshare -m, as sandboxes start): the mounts from
 * outside are there and work; one made inside is the namespace's own; a
 * daemon that dies takes its mount away in every namespace that has it. */
static int ns_child(pid_t outer, int to_parent, int from_parent)
{
    if (unshare(CLONE_NEWNS)) return 10;
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) return 11;
    struct stat s;
    if (stat("/tmp/fuse-p/hello", &s) || s.st_size != 13) return 12;
    struct mnt q;
    if (!do_mount(&q, "/tmp/fuse-q", 0, NULL, false)) return 13;
    size_t n;
    char *t = slurp("/tmp/fuse-q/hello", &n);
    bool ok = t && n == 13;
    free(t);
    if (!ok) return 14;
    char c = 'm';
    if (write(to_parent, &c, 1) != 1 || read(from_parent, &c, 1) != 1) return 15;
    kill(q.daemon, SIGKILL);
    if (daemon_exit(&q, 2) != 100 + SIGKILL) return 16;
    if (mounted("/tmp/fuse-q")) return 17;
    /* the outer daemon dies too: its copy here goes as well */
    kill(outer, SIGKILL);
    for (int i = 0; i < 100 && mounted("/tmp/fuse-p"); i++) msleep(20);
    if (mounted("/tmp/fuse-p")) return 18;
    return 0;
}

T(in_a_mount_namespace)
{
    struct mnt p;
    CHECK(do_mount(&p, "/tmp/fuse-p", 0, NULL, false));
    mkdir("/tmp/fuse-q", 0755);
    int up[2], down[2];
    CHECK_EQ(pipe(up), 0);
    CHECK_EQ(pipe(down), 0);
    pid_t c = fork();
    if (c == 0) {
        close(up[0]), close(down[1]);
        _exit(ns_child(p.daemon, up[1], down[0]));
    }
    close(up[1]), close(down[0]);
    char ch = 0;
    CHECK_EQ(read(up[0], &ch, 1), 1);
    /* the namespace's own mount is not seen out here */
    CHECK(!mounted("/tmp/fuse-q"));
    struct stat s;
    CHECK_ERR(stat("/tmp/fuse-q/hello", &s), ENOENT);
    CHECK_EQ(write(down[1], &ch, 1), 1);
    int st2 = -1;
    waitpid(c, &st2, 0);
    CHECK_EQ(WIFEXITED(st2) ? WEXITSTATUS(st2) : 200 + WTERMSIG(st2), 0);
    CHECK_EQ(daemon_exit(&p, 2), 100 + SIGKILL);
    CHECK(!mounted("/tmp/fuse-p"));
    close(up[0]), close(down[1]);
    rmdir("/tmp/fuse-p");
    rmdir("/tmp/fuse-q");
    errno = 0;
}

/* Landlock: a sandboxed program reads a FUSE file system beneath a rule
 * that lets it, is refused what the rule does not give, and may not mount
 * or unmount. */
static int ll_child(void *arg)
{
    (void)arg;
    struct landlock_ruleset_attr a = { LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR |
                                       LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_MAKE_REG };
    int rs = (int)sbx_ll_create(&a, sizeof a, 0);
    if (rs < 0) return 10;
    int fd = open("/tmp/fuse-r", O_PATH | O_CLOEXEC);
    struct landlock_path_beneath_attr r = { LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR, fd };
    if (fd < 0 || sbx_ll_add(rs, LANDLOCK_RULE_PATH_BENEATH, &r, 0)) return 11;
    close(fd);
    int dev = open("/dev/fuse", O_RDWR | O_CLOEXEC);     /* for a mount it will try */
    if (dev < 0) return 13;
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || sbx_ll_restrict(rs, 0)) return 12;
    close(rs);
    size_t n;
    char *t = slurp("/tmp/fuse-r/dir/inner", &n);
    bool ok = t && n == 6 && !memcmp(t, "inner\n", 6);
    free(t);
    if (!ok) return 1;                              /* reading beneath the rule */
    DIR *d = opendir("/tmp/fuse-r");
    if (!d) return 2;
    closedir(d);
    errno = 0;
    if (open("/tmp/fuse-r/new", O_WRONLY | O_CREAT, 0644) >= 0 || errno != EACCES) return 3;
    if (open("/tmp/fuse-r/hello", O_WRONLY) >= 0 || errno != EACCES) return 4;
    DIR *top = opendir("/");                        /* outside the rule */
    if (top) { closedir(top); return 5; }
    if (errno != EACCES) return 5;
    char o[96];
    snprintf(o, sizeof o, "fd=%d,rootmode=40000,user_id=0,group_id=0", dev);
    if (mount("x", "/tmp/fuse-r/dir", "fuse", 0, o) == 0 || errno != EPERM) return 6;
    close(dev);
    if (umount2("/tmp/fuse-r", MNT_DETACH) == 0 || errno != EPERM) return 7;
    return 0;
}

/* A user namespace's root mounts FUSE in a mount namespace of its own, as
 * rootless containers do (Linux 4.18): the options' ids and those between
 * the kernel and the daemon are the namespace's ("0 1000 1": its 0 is uid
 * 1000), device nodes on it do not open, an id the namespace does not map
 * is refused, and nobody outside can get in. */
static int userns_child(int to_parent, int from_parent)
{
    if (setgroups(0, NULL) || setgid(1000) || setuid(1000)) return 9;
    if (unshare(CLONE_NEWUSER | CLONE_NEWNS)) return 10;
    if (sbx_write_file("/proc/self/setgroups", "deny\n") < 0 || sbx_write_file("/proc/self/uid_map", "0 1000 1\n") < 0 ||
        sbx_write_file("/proc/self/gid_map", "0 1000 1\n") < 0)
        return 11;
    if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL)) return 12;
    struct mnt m;
    if (!do_mount(&m, "/tmp/fuse-w", 0, NULL, false)) return 13;      /* user_id=0,group_id=0: uid 1000 */
    struct stat s;
    if (stat("/tmp/fuse-w", &s) || s.st_uid != 0 || s.st_gid != 0) return 14;
    if (stat("/tmp/fuse-w/hello", &s) || s.st_uid != 0 || s.st_size != 13) return 15;
    size_t n;
    char *t = slurp("/tmp/fuse-w/hello", &n);
    bool ok = t && n == 13 && !memcmp(t, "Hello, FUSE!\n", 13);
    free(t);
    if (!ok) return 16;
    /* the daemon is told the namespace's ids: it makes the file as 0 */
    int fd = open("/tmp/fuse-w/mine", O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0 || write(fd, "ns\n", 3) != 3) return 17;
    close(fd);
    if (stat("/tmp/fuse-w/mine", &s) || s.st_uid != 0 || s.st_gid != 0) return 18;
    if (stat_of("/tmp/fuse-w", "creates") != 1) return 19;
    errno = 0;
    if (open("/tmp/fuse-w/null", O_RDONLY) >= 0 || errno != EACCES) return 20;     /* no devices */
    char *mt = slurp("/proc/mounts", NULL);
    ok = mt && strstr(mt, "/tmp/fuse-w fuse.ditto-test ") && strstr(mt, "user_id=0,group_id=0");
    free(mt);
    if (!ok) return 21;
    /* an id the namespace has no name for */
    int dev = open("/dev/fuse", O_RDWR | O_CLOEXEC);
    mkdir("/tmp/fuse-x", 0755);
    char o[96];
    snprintf(o, sizeof o, "fd=%d,rootmode=40000,user_id=5,group_id=0", dev);
    errno = 0;
    if (dev < 0 || mount("x", "/tmp/fuse-x", "fuse", 0, o) == 0 || errno != EINVAL) return 22;
    close(dev);
    rmdir("/tmp/fuse-x");
    char c = 'u';
    if (write(to_parent, &c, 1) != 1 || read(from_parent, &c, 1) != 1) return 23;
    stop(&m);
    if (mounted("/tmp/fuse-w")) return 24;
    return 0;
}

T(in_a_user_namespace)
{
    int up[2], down[2];
    CHECK_EQ(pipe(up), 0);
    CHECK_EQ(pipe(down), 0);
    pid_t c = fork();
    if (c == 0) {
        close(up[0]), close(down[1]);
        _exit(userns_child(up[1], down[0]));
    }
    close(up[1]), close(down[0]);
    char ch = 0;
    bool reached = read(up[0], &ch, 1) == 1;
    if (reached) {
        /* out here, in the first namespaces, the mount is not even seen */
        CHECK(!mounted("/tmp/fuse-w"));
        CHECK_EQ(write(down[1], &ch, 1), 1);
    }
    int st2 = -1;
    waitpid(c, &st2, 0);
    CHECK_EQ(WIFEXITED(st2) ? WEXITSTATUS(st2) : 200 + WTERMSIG(st2), 0);
    close(up[0]), close(down[1]);
    rmdir("/tmp/fuse-w");
    errno = 0;
}

T(with_landlock_rules)
{
    struct mnt m;
    CHECK(do_mount(&m, "/tmp/fuse-r", 0, NULL, false));
    pid_t c = fork();
    if (c == 0) _exit(ll_child(NULL));
    int st2 = -1;
    waitpid(c, &st2, 0);
    CHECK_EQ(WIFEXITED(st2) ? WEXITSTATUS(st2) : 200 + WTERMSIG(st2), 0);
    CHECK(mounted("/tmp/fuse-r"));                 /* the sandbox could not take it away */
    stop(&m);
}

/* ---- serving through fusermount3, as a user (tools/fusetest.c) ---- */

static int fusermount_open(const char *dir, const char *extra)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) return -1;
    pid_t p = fork();
    if (p == 0) {
        close(sv[0]);
        char env[32];
        snprintf(env, sizeof env, "%d", sv[1]);
        setenv("_FUSE_COMMFD", env, 1);
        char o[256];
        snprintf(o, sizeof o, "rw,fsname=ditto-test,subtype=ditto-test%s%s", extra ? "," : "", extra ? extra : "");
        execlp("fusermount3", "fusermount3", "-o", o, "--", dir, (char *)NULL);
        _exit(127);
    }
    close(sv[1]);
    char cbuf[CMSG_SPACE(sizeof(int))], b[1];
    struct iovec iov = { b, 1 };
    struct msghdr mh = { 0 };
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    mh.msg_control = cbuf;
    mh.msg_controllen = sizeof cbuf;
    int fd = -1;
    if (recvmsg(sv[0], &mh, 0) > 0) {
        struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
        if (c && c->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(c), sizeof fd);
    }
    close(sv[0]);
    int s;
    waitpid(p, &s, 0);
    return fd;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--euid")) {
        printf("%d\n", (int)geteuid());
        return 0;
    }
    if (argc > 2 && !strcmp(argv[1], "--serve-fusermount")) {
        read_self();
        dfd = fusermount_open(argv[2], argc > 3 ? argv[3] : NULL);
        if (dfd < 0) { fprintf(stderr, "fuse: fusermount3 did not mount %s\n", argv[2]); return 1; }
        printf("fuse: mounted %s\n", argv[2]);
        fflush(stdout);
        setup_tree();
        return serve();
    }
    static const struct t_case cases[] = {
        TCASE(tree), TCASE(read_cache_and_mmap), TCASE(make_and_change), TCASE(create_opens_in_one_step),
        TCASE(readdirplus_fills_names),
        TCASE(signal_interrupts), TCASE(sigkill_ends_a_hung_wait), TCASE(a_killed_lookup_is_forgotten),
        TCASE(release_waits_for_flush), TCASE(a_slow_daemon_holds_up_only_its_users),
        TCASE(nosuid_nodev), TCASE(who_may_use_it), TCASE(abort_through_fusectl), TCASE(the_daemon_dies),
        TCASE(umount_tells_the_daemon), TCASE(lazy_umount_waits_for_open_files),
        TCASE(in_a_mount_namespace), TCASE(in_a_user_namespace), TCASE(with_landlock_rules),
    };
    return t_run("fuse", cases, (int)(sizeof cases / sizeof cases[0]));
}

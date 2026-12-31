/*
 * fs.c: character devices and their files for Linux drivers.
 *
 * Device numbers.  A major the linuxkpi holds (register_chrdev_region,
 * alloc_chrdev_region, register_chrdev) is a Ditto character device
 * whose file operations come here through the bridge (lkpi_chr_*).  The
 * regions held on a major are kept so that it goes back to Ditto with the
 * last; cdev_add() puts a cdev on its major's list, and an open finds the
 * cdev that covers its minor.  register_chrdev() is a region of every
 * minor and a cdev of its own, as in Linux.
 *
 * Files.  An open makes a struct file whose f_op is the cdev's (the
 * driver's open may replace it) and finds or makes the struct inode of
 * the Ditto inode, which the inode's open files share (i_rdev, i_private,
 * i_mapping).  The Ditto file owns the struct file: it is released with
 * the last descriptor and mapping, and the inode with its last file.
 *
 * Polling.  A driver's poll calls poll_wait() on its wait queues; each
 * queue gets one entry per file (kept until release), which wakes the
 * file's Ditto pollers (select, poll, epoll).  The entries come off
 * before the driver's release, which may free the queues.
 *
 * Device nodes: device_create() makes /dev/NAME, as udev would.  For
 * drivers that make none (NVIDIA's), a rule (lkpi/devnode.h) gives the
 * nodes a region's cdevs get when they are added, as nvidia-modprobe or
 * a udev rule would.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/poll.h>
#include <linux/file.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/list.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <lkpi/os.h>
#include <lkpi/devnode.h>

static DEFINE_MUTEX(chr_lock);         /* regions, cdevs, inodes, device nodes */
static DEFINE_MUTEX(node_lock);        /* the nodes rules make (lkpi/devnode.h); before chr_lock */
static void cdev_nodes_added(struct cdev *cdev);
static void cdev_nodes_gone(struct cdev *cdev);

/* ---- device numbers ---- */

struct chr_region {
    struct list_head link;
    unsigned major, baseminor, count;
    const char *name;
    struct cdev *own;                   /* register_chrdev()'s cdev */
};

static LIST_HEAD(regions);
static LIST_HEAD(cdevs);                /* added cdevs, every major */

static bool major_held(unsigned major)
{
    struct chr_region *r;
    list_for_each_entry(r, &regions, link)
        if (r->major == major) return true;
    return false;
}

/* Ditto's minors are 0-255: a range that runs past 255 is cut there (NVIDIA
 * asks for 8192 nvidia-caps minors, of which a PC uses a handful).  The
 * cut is the same wherever the range is named again, so unregistering
 * with the original count finds it. */
static unsigned minors_in_range(unsigned base, unsigned count)
{
    return base <= 255 && count > 256 - base ? 256 - base : count;
}

/* Add a region of minors on major (0: a free major); the major, or -errno. */
static int region_add(unsigned major, unsigned baseminor, unsigned count, const char *name,
                      struct chr_region **out)
{
    count = minors_in_range(baseminor, count);
    if (!count || baseminor > 255 || count > 256 - baseminor) return -EINVAL;
    if (major == 0) {
        int m = lkpi_os_chrdev_free_major();
        if (m < 0) return m;
        major = (unsigned)m;
    }
    if (major > 255) return -EINVAL;    /* Ditto's majors */
    struct chr_region *r;
    list_for_each_entry(r, &regions, link)
        if (r->major == major && baseminor < r->baseminor + r->count && r->baseminor < baseminor + count)
            return -EBUSY;
    struct chr_region *nr = kzalloc(sizeof *nr, GFP_KERNEL);
    if (!nr) return -ENOMEM;
    if (!major_held(major)) {
        int e = lkpi_os_chrdev_register(major, name);
        if (e) {
            kfree(nr);
            return e;
        }
    }
    nr->major = major;
    nr->baseminor = baseminor;
    nr->count = count;
    nr->name = name;
    list_add_tail(&nr->link, &regions);
    if (out) *out = nr;
    return (int)major;
}

static struct chr_region *region_find(unsigned major, unsigned baseminor, unsigned count)
{
    struct chr_region *r;
    list_for_each_entry(r, &regions, link)
        if (r->major == major && r->baseminor == baseminor && r->count == count) return r;
    return NULL;
}

static void region_remove(struct chr_region *r)
{
    list_del(&r->link);
    if (!major_held(r->major)) lkpi_os_chrdev_unregister(r->major);
    kfree(r);
}

int lkpi_register_chrdev_region(dev_t from, unsigned count, const char *name)
{
    mutex_lock(&chr_lock);
    int r = MAJOR(from) ? region_add(MAJOR(from), MINOR(from), count, name, NULL) : -EINVAL;
    mutex_unlock(&chr_lock);
    return r < 0 ? r : 0;
}

int lkpi_alloc_chrdev_region(dev_t *dev, unsigned baseminor, unsigned count, const char *name)
{
    mutex_lock(&chr_lock);
    int r = region_add(0, baseminor, count, name, NULL);
    mutex_unlock(&chr_lock);
    if (r < 0) return r;
    *dev = MKDEV((unsigned)r, baseminor);
    return 0;
}

void lkpi_unregister_chrdev_region(dev_t from, unsigned count)
{
    count = minors_in_range(MINOR(from), count);
    mutex_lock(&chr_lock);
    struct chr_region *r = region_find(MAJOR(from), MINOR(from), count);
    if (r) region_remove(r);
    else pr_warn("linuxkpi: unregister_chrdev_region(%u:%u, %u): not held\n", MAJOR(from), MINOR(from), count);
    mutex_unlock(&chr_lock);
}

void lkpi_cdev_init(struct cdev *cdev, const struct file_operations *fops)
{
    memset(cdev, 0, sizeof *cdev);
    INIT_LIST_HEAD(&cdev->list);
    cdev->ops = fops;
}

struct cdev *lkpi_cdev_alloc(void)
{
    struct cdev *c = kzalloc(sizeof *c, GFP_KERNEL);
    if (!c) return NULL;
    INIT_LIST_HEAD(&c->list);
    c->lkpi_allocated = true;
    return c;
}

int lkpi_cdev_add(struct cdev *cdev, dev_t dev, unsigned count)
{
    count = minors_in_range(MINOR(dev), count);
    if (!count || MINOR(dev) > 255 || count > 256 - MINOR(dev)) return -EINVAL;
    mutex_lock(&node_lock);
    mutex_lock(&chr_lock);
    struct cdev *c;
    int r = 0;
    list_for_each_entry(c, &cdevs, list) {
        if (MAJOR(c->dev) == MAJOR(dev) && MINOR(dev) < MINOR(c->dev) + c->count &&
            MINOR(c->dev) < MINOR(dev) + count) {
            r = -EBUSY;
            break;
        }
    }
    if (!r) {
        cdev->dev = dev;
        cdev->count = count;
        list_add_tail(&cdev->list, &cdevs);
    }
    mutex_unlock(&chr_lock);
    if (!r) cdev_nodes_added(cdev);
    mutex_unlock(&node_lock);
    return r;
}

void lkpi_cdev_del(struct cdev *cdev)
{
    mutex_lock(&node_lock);
    cdev_nodes_gone(cdev);
    mutex_lock(&chr_lock);
    if (!list_empty(&cdev->list)) list_del_init(&cdev->list);
    mutex_unlock(&chr_lock);
    mutex_unlock(&node_lock);
    /* Open files have their f_op already; nothing refers to the cdev. */
    if (cdev->lkpi_allocated) kfree(cdev);
}

int lkpi_register_chrdev(unsigned int major, unsigned int baseminor, unsigned int count, const char *name,
                         const struct file_operations *fops)
{
    struct cdev *c = lkpi_cdev_alloc();
    if (!c) return -ENOMEM;
    c->ops = fops;
    mutex_lock(&chr_lock);
    struct chr_region *reg = NULL;
    int m = region_add(major, baseminor, count, name, &reg);
    mutex_unlock(&chr_lock);
    if (m < 0) {
        kfree(c);
        return m;
    }
    int r = lkpi_cdev_add(c, MKDEV((unsigned)m, baseminor), count);
    if (r) {
        mutex_lock(&chr_lock);
        region_remove(reg);
        mutex_unlock(&chr_lock);
        kfree(c);
        return r;
    }
    reg->own = c;
    return major ? 0 : m;
}

void lkpi_unregister_chrdev(unsigned int major, unsigned int baseminor, unsigned int count, const char *name)
{
    (void)name;
    mutex_lock(&chr_lock);
    struct chr_region *r = region_find(major, baseminor, count);
    struct cdev *own = r ? r->own : NULL;
    if (r) region_remove(r);
    mutex_unlock(&chr_lock);
    if (own) lkpi_cdev_del(own);
}

/* ---- inodes ---- */

static LIST_HEAD(inodes);               /* the struct inode of each Ditto inode with open files */

static struct inode *inode_get(void *os_inode, dev_t rdev, struct cdev *cdev)
{
    struct inode *ino;
    list_for_each_entry(ino, &inodes, lkpi_link) {
        if (ino->lkpi_os == os_inode) {
            atomic_inc(&ino->i_count);
            ino->i_cdev = cdev;
            return ino;
        }
    }
    ino = kzalloc(sizeof *ino, GFP_KERNEL);
    if (!ino) return NULL;
    ino->lkpi_os = os_inode;
    ino->i_mode = S_IFCHR | 0600;
    ino->i_rdev = rdev;
    ino->i_cdev = cdev;
    ino->i_ino = (unsigned long)os_inode;
    address_space_init_once(&ino->i_data);
    ino->i_data.host = ino;
    ino->i_mapping = &ino->i_data;
    atomic_set(&ino->i_count, 1);
    list_add(&ino->lkpi_link, &inodes);
    return ino;
}

static void inode_put(struct inode *ino)
{
    mutex_lock(&chr_lock);
    if (atomic_dec_and_test(&ino->i_count)) {
        list_del(&ino->lkpi_link);
        kfree(ino);
    }
    mutex_unlock(&chr_lock);
}

/* ---- files ---- */

int lkpi_chr_open(void *os_file, void *os_inode, unsigned major, unsigned minor, unsigned flags,
                  void *os_pollwq, void **lfile)
{
    mutex_lock(&chr_lock);
    struct cdev *c, *found = NULL;
    list_for_each_entry(c, &cdevs, list) {
        if (MAJOR(c->dev) == major && minor >= MINOR(c->dev) && minor < MINOR(c->dev) + c->count) {
            found = c;
            break;
        }
    }
    const struct file_operations *fops = found ? found->ops : NULL;
    struct inode *ino = fops ? inode_get(os_inode, MKDEV(major, minor), found) : NULL;
    mutex_unlock(&chr_lock);
    if (!fops) return -ENXIO;
    if (!ino) return -ENOMEM;

    struct file *f = kzalloc(sizeof *f, GFP_KERNEL);
    if (!f) {
        inode_put(ino);
        return -ENOMEM;
    }
    f->f_op = fops;
    f->f_inode = ino;
    f->f_mapping = ino->i_mapping;
    f->f_flags = flags;
    unsigned acc = flags & O_ACCMODE;
    f->f_mode = FMODE_LSEEK | FMODE_PREAD | FMODE_PWRITE;
    if (acc == O_RDONLY || acc == O_RDWR) f->f_mode |= FMODE_READ;
    if (acc == O_WRONLY || acc == O_RDWR) f->f_mode |= FMODE_WRITE;
    if ((f->f_mode & FMODE_READ) && fops->read) f->f_mode |= FMODE_CAN_READ;
    if ((f->f_mode & FMODE_WRITE) && fops->write) f->f_mode |= FMODE_CAN_WRITE;
    mutex_init(&f->f_pos_lock);
    mutex_init(&f->lkpi_poll_lock);
    INIT_LIST_HEAD(&f->lkpi_polls);
    f->lkpi_os = os_file;
    f->lkpi_pollwq = os_pollwq;
    if (fops->open) {
        int r = fops->open(ino, f);
        if (r) {
            kfree(f);
            inode_put(ino);
            return r;
        }
    }
    *lfile = f;
    return 0;
}

struct poll_entry {
    struct list_head link;
    wait_queue_entry_t wait;
    wait_queue_head_t *wq;
    struct file *file;
};

static void polls_drop(struct file *f)
{
    mutex_lock(&f->lkpi_poll_lock);
    struct poll_entry *p, *n;
    list_for_each_entry_safe(p, n, &f->lkpi_polls, link) {
        remove_wait_queue(p->wq, &p->wait);
        list_del(&p->link);
        kfree(p);
    }
    mutex_unlock(&f->lkpi_poll_lock);
}

void lkpi_chr_release(void *lfile)
{
    struct file *f = lfile;
    polls_drop(f);
    if (f->f_op && f->f_op->release) f->f_op->release(f->f_inode, f);
    inode_put(f->f_inode);
    kfree(f);
}

long lkpi_chr_read(void *lfile, void *ubuf, size_t len, int64_t *pos)
{
    struct file *f = lfile;
    if (!(f->f_mode & FMODE_READ)) return -EBADF;
    if (!f->f_op->read) return -EINVAL;
    loff_t p = *pos;
    long r = f->f_op->read(f, ubuf, len, &p);
    *pos = p;
    return r;
}

long lkpi_chr_write(void *lfile, const void *ubuf, size_t len, int64_t *pos)
{
    struct file *f = lfile;
    if (!(f->f_mode & FMODE_WRITE)) return -EBADF;
    if (!f->f_op->write) return -EINVAL;
    loff_t p = *pos;
    long r = f->f_op->write(f, ubuf, len, &p);
    *pos = p;
    return r;
}

int64_t lkpi_chr_llseek(void *lfile, int64_t *pos, int64_t off, int whence)
{
    struct file *f = lfile;
    if (!f->f_op->llseek || !(f->f_mode & FMODE_LSEEK)) return -ESPIPE;
    f->f_pos = *pos;
    loff_t r = f->f_op->llseek(f, off, whence);
    if (r >= 0) *pos = f->f_pos = r;
    return r;
}

/* Linux's own llseek for files of a known size (SEEK_SET and SEEK_CUR). */
loff_t lkpi_default_llseek(struct file *file, loff_t offset, int whence)
{
    loff_t np;
    switch (whence) {
    case 0: np = offset; break;
    case 1: np = file->f_pos + offset; break;
    case 2: np = i_size_read(file->f_inode) + offset; break;
    default: return -EINVAL;
    }
    if (np < 0 && !(file->f_mode & FMODE_UNSIGNED_OFFSET)) return -EINVAL;
    file->f_pos = np;
    return np;
}

long lkpi_chr_ioctl(void *lfile, unsigned cmd, unsigned long arg, bool compat)
{
    struct file *f = lfile;
    long r = -ENOTTY;
    if (compat) {
        if (f->f_op->compat_ioctl) r = f->f_op->compat_ioctl(f, cmd, arg);
    } else if (f->f_op->unlocked_ioctl) {
        r = f->f_op->unlocked_ioctl(f, cmd, arg);
    }
    return r == -ENOIOCTLCMD ? -ENOTTY : r;
}

static int poll_wake(struct wait_queue_entry *e, unsigned mode, int flags, void *key)
{
    (void)mode; (void)flags; (void)key;
    struct poll_entry *p = container_of(e, struct poll_entry, wait);
    lkpi_os_poll_wake(p->file->lkpi_pollwq);
    return 1;
}

static void poll_queue(struct file *f, wait_queue_head_t *wq, poll_table *pt)
{
    (void)pt;
    mutex_lock(&f->lkpi_poll_lock);
    struct poll_entry *p;
    list_for_each_entry(p, &f->lkpi_polls, link) {
        if (p->wq == wq) goto out;      /* on it already */
    }
    p = kzalloc(sizeof *p, GFP_KERNEL);
    if (!p) goto out;                   /* the poller then only sees the next poll */
    p->wq = wq;
    p->file = f;
    init_waitqueue_func_entry(&p->wait, poll_wake);
    add_wait_queue(wq, &p->wait);
    list_add_tail(&p->link, &f->lkpi_polls);
out:
    mutex_unlock(&f->lkpi_poll_lock);
}

unsigned lkpi_chr_poll(void *lfile, bool wait)
{
    struct file *f = lfile;
    if (!f->f_op->poll) return DEFAULT_POLLMASK;
    poll_table pt = { wait ? poll_queue : NULL, ~(__poll_t)0 };
    return f->f_op->poll(f, &pt);
}

/* ---- classes and device nodes ---- */

struct class *lkpi_class_create(const char *name)
{
    struct class *c = kzalloc(sizeof *c, GFP_KERNEL);
    if (!c) return ERR_PTR(-ENOMEM);
    c->name = name;
    return c;
}

void lkpi_class_destroy(const struct class *cls)
{
    if (!IS_ERR_OR_NULL(cls)) kfree(cls);
}

static LIST_HEAD(devices);              /* device_create()'s */

struct device *lkpi_device_create(const struct class *cls, struct device *parent, dev_t devt,
                                  void *drvdata, const char *fmt, ...)
{
    struct device *d = kzalloc(sizeof *d, GFP_KERNEL);
    if (!d) return ERR_PTR(-ENOMEM);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d->lkpi_name, sizeof d->lkpi_name, fmt, ap);
    va_end(ap);
    d->parent = parent;
    d->class = cls;
    d->devt = devt;
    d->driver_data = drvdata;
    d->init_name = d->lkpi_name;
    umode_t mode = 0600;                /* udev's default for a node without rules */
    if (cls && cls->devnode) {
        char *n = cls->devnode(d, &mode);
        if (n) kfree(n);                /* a name of its own is not used: the node is NAME */
    }
    if (MAJOR(devt)) {
        int r = lkpi_os_devnode_add(d->lkpi_name, mode, MAJOR(devt), MINOR(devt));
        if (r) {
            kfree(d);
            return ERR_PTR(r);
        }
    }
    mutex_lock(&chr_lock);
    list_add_tail(&d->lkpi_link, &devices);
    mutex_unlock(&chr_lock);
    return d;
}

void lkpi_device_destroy(const struct class *cls, dev_t devt)
{
    mutex_lock(&chr_lock);
    struct device *d, *found = NULL;
    list_for_each_entry(d, &devices, lkpi_link) {
        if (d->class == cls && d->devt == devt) {
            found = d;
            list_del(&d->lkpi_link);
            break;
        }
    }
    mutex_unlock(&chr_lock);
    if (!found) return;
    if (MAJOR(devt)) lkpi_os_devnode_remove(found->lkpi_name);
    kfree(found);
}

/* ---- device nodes left to user space (lkpi/devnode.h) ---- */

/* node_lock is held across a rule's nodes() and the VFS calls; rules_lock
 * only over the list, so lkpi_devnodes_proc_changed() never waits for a
 * refresh. */
static DEFINE_MUTEX(rules_lock);
static LIST_HEAD(rules);

struct made_node {
    struct list_head link;
    const struct cdev *cdev;
    const struct lkpi_devnode_rule *rule;
    struct lkpi_devnode n;
};
static LIST_HEAD(made);                 /* under node_lock */

static bool node_same(const struct lkpi_devnode *a, const struct lkpi_devnode *b)
{
    return !strcmp(a->name, b->name) && a->mode == b->mode && a->uid == b->uid && a->gid == b->gid &&
           a->devt == b->devt;
}

static void node_drop(struct made_node *m)
{
    lkpi_os_devnode_remove(m->n.name);
    list_del(&m->link);
    kfree(m);
}

/* The name of the region that holds minor dev; chr_lock held. */
static const char *region_name(dev_t dev)
{
    struct chr_region *r;
    list_for_each_entry(r, &regions, link)
        if (r->major == MAJOR(dev) && MINOR(dev) >= r->baseminor && MINOR(dev) < r->baseminor + r->count)
            return r->name;
    return NULL;
}

static struct lkpi_devnode_rule *rule_for(const char *region)
{
    struct lkpi_devnode_rule *r, *found = NULL;
    if (!region) return NULL;
    mutex_lock(&rules_lock);
    list_for_each_entry(r, &rules, link)
        if (!strcmp(r->region, region)) { found = r; break; }
    mutex_unlock(&rules_lock);
    return found;
}

/* Make cdev c's nodes what rule (NULL: none) says now; node_lock held. */
static void nodes_sync(const struct cdev *c, dev_t first, unsigned count, const struct lkpi_devnode_rule *rule)
{
    struct lkpi_devnode *want = NULL;
    int n = 0;
    if (rule) {
        want = kcalloc(LKPI_DEVNODE_MAX, sizeof *want, GFP_KERNEL);
        if (!want) return;              /* keep what there is */
        n = rule->nodes(rule, first, count, want, LKPI_DEVNODE_MAX);
        if (n < 0) n = 0;
        if (n > LKPI_DEVNODE_MAX) n = LKPI_DEVNODE_MAX;
    }
    struct made_node *m, *t;
    list_for_each_entry_safe(m, t, &made, link) {
        if (m->cdev != c) continue;
        bool keep = false;
        for (int i = 0; i < n && !keep; i++) keep = m->rule == rule && node_same(&m->n, &want[i]);
        if (!keep) node_drop(m);
    }
    for (int i = 0; i < n; i++) {
        struct lkpi_devnode *w = &want[i];
        w->name[sizeof w->name - 1] = 0;
        bool have = false;
        list_for_each_entry(m, &made, link)
            if (m->cdev == c && node_same(&m->n, w)) { have = true; break; }
        if (have || !w->name[0]) continue;
        if (MAJOR(w->devt) != MAJOR(first) || MINOR(w->devt) < MINOR(first) ||
            MINOR(w->devt) >= MINOR(first) + count) {
            pr_warn("linuxkpi: %s: node %s (%u:%u) is not the cdev's\n", rule->region, w->name, MAJOR(w->devt),
                    MINOR(w->devt));
            continue;
        }
        m = kzalloc(sizeof *m, GFP_KERNEL);
        if (!m) break;
        int r = lkpi_os_devnode_add(w->name, w->mode & 07777, MAJOR(w->devt), MINOR(w->devt));
        if (r) {
            if (r != -EEXIST) pr_warn("linuxkpi: /dev/%s: %d\n", w->name, r);
            kfree(m);
            continue;
        }
        if (w->uid || w->gid) lkpi_os_devnode_owner(w->name, w->uid, w->gid);
        m->cdev = c;
        m->rule = rule;
        m->n = *w;
        list_add_tail(&m->link, &made);
    }
    kfree(want);
}

/* Every added cdev's nodes again (or those of one rule's region). */
static void nodes_sync_all(const char *only)
{
    struct snap { const struct cdev *c; dev_t dev; unsigned count; const char *region; } *s;
    mutex_lock(&node_lock);
    mutex_lock(&chr_lock);
    int n = 0;
    struct cdev *c;
    list_for_each_entry(c, &cdevs, list) n++;
    s = kcalloc(n ? n : 1, sizeof *s, GFP_KERNEL);
    int k = 0;
    if (s) {
        list_for_each_entry(c, &cdevs, list) {
            const char *name = region_name(c->dev);
            if (only && (!name || strcmp(name, only))) continue;
            s[k++] = (struct snap){ c, c->dev, c->count, name };
        }
    }
    mutex_unlock(&chr_lock);
    /* cdev_del takes node_lock first, so none of these goes meanwhile */
    for (int i = 0; i < k; i++) nodes_sync(s[i].c, s[i].dev, s[i].count, rule_for(s[i].region));
    mutex_unlock(&node_lock);
    kfree(s);
}

void lkpi_devnode_rule_add(struct lkpi_devnode_rule *rule)
{
    mutex_lock(&rules_lock);
    list_add_tail(&rule->link, &rules);
    mutex_unlock(&rules_lock);
    nodes_sync_all(rule->region);
}

void lkpi_devnode_rule_remove(struct lkpi_devnode_rule *rule)
{
    mutex_lock(&node_lock);
    mutex_lock(&rules_lock);
    list_del_init(&rule->link);
    mutex_unlock(&rules_lock);
    struct made_node *m, *t;
    list_for_each_entry_safe(m, t, &made, link)
        if (m->rule == rule) node_drop(m);
    mutex_unlock(&node_lock);
}

struct lkpi_devnode_rule *lkpi_devnode_rule_find(const char *region) { return rule_for(region); }

void lkpi_devnodes_refresh(void) { nodes_sync_all(NULL); }

static void refresh_fn(struct work_struct *w)
{
    (void)w;
    lkpi_devnodes_refresh();
}
static DECLARE_WORK(refresh_work, refresh_fn);

void lkpi_devnodes_flush(void) { flush_work(&refresh_work); }

void lkpi_devnodes_proc_changed(const char *path)
{
    bool watched = false;
    struct lkpi_devnode_rule *r;
    mutex_lock(&rules_lock);
    list_for_each_entry(r, &rules, link) {
        size_t l = r->proc_watch ? strlen(r->proc_watch) : 0;
        if (l && !strncmp(path, r->proc_watch, l)) { watched = true; break; }
    }
    mutex_unlock(&rules_lock);
    /* later, from a work item: the entry's driver may hold locks its
     * read takes */
    if (watched) schedule_work(&refresh_work);
}

/* cdev_add's and cdev_del's part. */
static void cdev_nodes_added(struct cdev *cdev)
{
    mutex_lock(&chr_lock);
    const char *name = list_empty(&cdev->list) ? NULL : region_name(cdev->dev);
    mutex_unlock(&chr_lock);
    struct lkpi_devnode_rule *rule = rule_for(name);
    if (rule) nodes_sync(cdev, cdev->dev, cdev->count, rule);
}

static void cdev_nodes_gone(struct cdev *cdev)
{
    struct made_node *m, *t;
    list_for_each_entry_safe(m, t, &made, link)
        if (m->cdev == cdev) node_drop(m);
}

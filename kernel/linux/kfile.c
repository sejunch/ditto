/*
 * kfile.c: files the kernel opens itself, firmware and /proc entries
 * for Linux drivers (docs/nvidia.md step 5).
 *
 * filp_open opens a path through Ditto's VFS (lkpi_os_kfile_*); the
 * struct file it gives has no f_op and serves kernel_read/kernel_write.
 * request_firmware reads /lib/firmware/<name> whole into vmalloc'd
 * memory the same way.
 *
 * /proc: proc_mkdir/proc_create_data add entries to the kernel's dynamic
 * /proc tree (lkpi_os_proc_*).  Reading a file opens the entry with the
 * driver's file_operations on a struct file marked FMODE_LKPI_KERNEL,
 * reads it to the end into kernel memory and releases it: the text is
 * the driver's own, under its own locks.  seq_read honours the mark.
 * Writes are refused (the kernel side gives no write method).
 *
 * seq_file: the text is made in one go on the first read, into a buffer
 * that doubles until the show functions fit.
 *
 * SPDX-License-Identifier: MIT
 */
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/mutex.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/firmware.h>
#include <linux/seq_file.h>
#include <linux/proc_fs.h>
#include <linux/pid_namespace.h>
#include <lkpi/os.h>
#include <lkpi/devnode.h>

struct pid_namespace lkpi_init_pid_ns;

/* ---- filp_open ---- */

struct file *lkpi_filp_open(const char *name, int flags, umode_t mode)
{
    struct file *f = kzalloc(sizeof *f, GFP_KERNEL);
    if (!f) return ERR_PTR(-ENOMEM);
    void *os = NULL;
    int r = lkpi_os_kfile_open(name, flags, mode, &os);
    if (r) { kfree(f); return ERR_PTR(r); }
    f->lkpi_os = os;
    f->f_flags = (unsigned)flags;
    f->f_mode = ((flags & O_ACCMODE) != O_WRONLY ? FMODE_READ : 0) |
                ((flags & O_ACCMODE) != O_RDONLY ? FMODE_WRITE : 0);
    mutex_init(&f->f_pos_lock);
    return f;
}

int lkpi_filp_close(struct file *file, void *id)
{
    (void)id;
    if (IS_ERR_OR_NULL(file)) return -EBADF;
    lkpi_os_kfile_close(file->lkpi_os);
    kfree(file);
    return 0;
}

ssize_t lkpi_kernel_read(struct file *file, void *buf, size_t count, loff_t *pos)
{
    loff_t p = pos ? *pos : file->f_pos;
    long n = lkpi_os_kfile_read(file->lkpi_os, buf, count, p);
    if (n > 0) { if (pos) *pos = p + n; else file->f_pos = p + n; }
    return n;
}

ssize_t lkpi_kernel_write(struct file *file, const void *buf, size_t count, loff_t *pos)
{
    loff_t p = pos ? *pos : file->f_pos;
    long n = lkpi_os_kfile_write(file->lkpi_os, buf, count, p);
    if (n > 0) { if (pos) *pos = p + n; else file->f_pos = p + n; }
    return n;
}

/* ---- firmware ---- */

int lkpi_request_firmware(const struct firmware **fwp, const char *name, struct device *dev, unsigned flags)
{
    (void)dev;
    *fwp = NULL;
    if (!name || !*name || strstr(name, "..")) return -EINVAL;
    char *path = kasprintf(GFP_KERNEL, "/lib/firmware/%s", name);
    if (!path) return -ENOMEM;
    void *os = NULL;
    int r = lkpi_os_kfile_open(path, O_RDONLY, 0, &os);
    if (r) {
        if (!(flags & LKPI_FW_NOWARN)) pr_warn("firmware: %s: not found (%d)\n", path, r);
        kfree(path);
        return r;
    }
    int64_t size = lkpi_os_kfile_size(os);
    struct firmware *fw = kzalloc(sizeof *fw, GFP_KERNEL);
    void *data = NULL;
    if (size < 0) r = (int)size;
    else if ((uint64_t)size > LKPI_FIRMWARE_MAX) r = -EFBIG;
    else if (!fw || !(data = vmalloc(size ? (size_t)size : 1))) r = -ENOMEM;
    for (int64_t done = 0; !r && done < size; ) {
        long n = lkpi_os_kfile_read(os, (char *)data + done, (size_t)(size - done), done);
        if (n < 0) r = (int)n;
        else if (n == 0) r = -EIO;             /* shrank under us */
        else done += n;
    }
    lkpi_os_kfile_close(os);
    if (r) {
        vfree(data);
        kfree(fw);
        pr_warn("firmware: %s: cannot read (%d)\n", path, r);
        kfree(path);
        return r;
    }
    kfree(path);
    fw->data = data;
    fw->size = (size_t)size;
    *fwp = fw;
    return 0;
}

void lkpi_release_firmware(const struct firmware *fw)
{
    if (!fw) return;
    vfree((void *)fw->data);
    kfree((void *)fw);
}

/* ---- seq_file ---- */

void lkpi_seq_vprintf(struct seq_file *m, const char *fmt, va_list ap)
{
    if (m->count >= m->size) return;
    int n = vsnprintf(m->buf + m->count, m->size - m->count, fmt, ap);
    if (n < 0 || (size_t)n >= m->size - m->count) m->count = m->size;  /* overflow: grow, retry */
    else m->count += (size_t)n;
}

void lkpi_seq_printf(struct seq_file *m, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    lkpi_seq_vprintf(m, fmt, ap);
    va_end(ap);
}

void lkpi_seq_write(struct seq_file *m, const void *data, size_t len)
{
    if (m->count + len >= m->size) { m->count = m->size; return; }
    memcpy(m->buf + m->count, data, len);
    m->count += len;
}

int lkpi_seq_open(struct file *file, const struct seq_operations *op)
{
    struct seq_file *m = kzalloc(sizeof *m, GFP_KERNEL);
    if (!m) return -ENOMEM;
    mutex_init(&m->lock);
    m->op = op;
    m->file = file;
    file->private_data = m;
    return 0;
}

int lkpi_seq_release(struct inode *inode, struct file *file)
{
    (void)inode;
    struct seq_file *m = file->private_data;
    if (m) { kvfree(m->buf); kfree(m); }
    file->private_data = NULL;
    return 0;
}

/* Run the whole sequence into m->buf, growing it until it fits. */
static int seq_make(struct seq_file *m)
{
    for (size_t size = PAGE_SIZE; size <= (64u << 20); size *= 2) {
        kvfree(m->buf);
        m->buf = kvmalloc(size, GFP_KERNEL);
        if (!m->buf) return -ENOMEM;
        m->size = size;
        m->count = 0;
        loff_t pos = 0;
        void *v = m->op->start(m, &pos);
        int err = 0;
        while (v && !IS_ERR(v) && m->count < m->size) {
            err = m->op->show(m, v);
            if (err < 0) break;
            v = m->op->next(m, v, &pos);
        }
        m->op->stop(m, v);
        if (IS_ERR(v)) return (int)PTR_ERR(v);
        if (err < 0) return err;
        if (m->count < m->size) { m->lkpi_done = true; return 0; }
    }
    return -EFBIG;
}

ssize_t lkpi_seq_read(struct file *file, char __user *buf, size_t size, loff_t *ppos)
{
    struct seq_file *m = file->private_data;
    mutex_lock(&m->lock);
    if (!m->lkpi_done) {
        int r = seq_make(m);
        if (r) { mutex_unlock(&m->lock); return r; }
    }
    ssize_t n = 0;
    if (*ppos >= 0 && (size_t)*ppos < m->count) {
        n = (ssize_t)min(size, m->count - (size_t)*ppos);
        if (file->f_mode & FMODE_LKPI_KERNEL) memcpy((void *)buf, m->buf + *ppos, (size_t)n);
        else if (copy_to_user(buf, m->buf + *ppos, (size_t)n)) n = -EFAULT;
        if (n > 0) *ppos += n;
    }
    mutex_unlock(&m->lock);
    return n;
}

loff_t lkpi_seq_lseek(struct file *file, loff_t offset, int whence)
{
    struct seq_file *m = file->private_data;
    loff_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? file->f_pos : -1;
    if (base < 0 || base + offset < 0) return -EINVAL;
    (void)m;
    file->f_pos = base + offset;
    return file->f_pos;
}

struct single_ops { struct seq_operations op; int (*show)(struct seq_file *, void *); };

static void *single_start(struct seq_file *m, loff_t *pos) { (void)m; return *pos ? NULL : SEQ_START_TOKEN; }
static void *single_next(struct seq_file *m, void *v, loff_t *pos) { (void)m; (void)v; ++*pos; return NULL; }
static void single_stop(struct seq_file *m, void *v) { (void)m; (void)v; }
static int single_show(struct seq_file *m, void *v)
{
    (void)v;
    const struct single_ops *s = container_of(m->op, struct single_ops, op);
    return s->show(m, m->private);
}

int lkpi_single_open(struct file *file, int (*show)(struct seq_file *, void *), void *data)
{
    struct single_ops *s = kzalloc(sizeof *s, GFP_KERNEL);
    if (!s) return -ENOMEM;
    s->op = (struct seq_operations){ single_start, single_stop, single_next, single_show };
    s->show = show;
    int r = lkpi_seq_open(file, &s->op);
    if (r) { kfree(s); return r; }
    ((struct seq_file *)file->private_data)->private = data;
    return 0;
}

int lkpi_single_release(struct inode *inode, struct file *file)
{
    struct seq_file *m = file->private_data;
    const struct seq_operations *op = m ? m->op : NULL;
    int r = lkpi_seq_release(inode, file);
    kfree((void *)container_of(op, struct single_ops, op));
    return r;
}

/* ---- /proc ---- */

struct proc_dir_entry {
    int id;                             /* the kernel's entry */
    const struct file_operations *fops; /* NULL for a directory */
    void *data;
    struct proc_dir_entry *parent;
    struct list_head children, link;
    char name[64];
};

static DEFINE_MUTEX(proc_lock);
static LIST_HEAD(proc_top);

/* de's path below /proc ("driver/nvidia/version"); proc_lock held. */
static void proc_path(const struct proc_dir_entry *de, char *buf, size_t len)
{
    const struct proc_dir_entry *chain[16];
    int n = 0;
    for (; de && n < 16; de = de->parent) chain[n++] = de;
    size_t at = 0;
    buf[0] = 0;
    while (n-- > 0 && at < len)
        at += (size_t)snprintf(buf + at, len - at, "%s%s", at ? "/" : "", chain[n]->name);
}

static void proc_changed(const struct proc_dir_entry *de)
{
    char path[256];
    mutex_lock(&proc_lock);
    proc_path(de, path, sizeof path);
    mutex_unlock(&proc_lock);
    lkpi_devnodes_proc_changed(path);
}

/* The entry at a path below /proc; proc_lock held. */
static struct proc_dir_entry *proc_lookup(const char *path)
{
    struct list_head *in = &proc_top;
    struct proc_dir_entry *de = NULL;
    while (*path) {
        const char *slash = strchr(path, '/');
        size_t n = slash ? (size_t)(slash - path) : strlen(path);
        struct proc_dir_entry *e, *found = NULL;
        list_for_each_entry(e, in, link)
            if (strlen(e->name) == n && !strncmp(e->name, path, n)) { found = e; break; }
        if (!found) return NULL;
        de = found;
        in = &found->children;
        path += n;
        while (*path == '/') path++;
    }
    return de;
}

struct walk_item { struct list_head link; char path[256]; };

static void walk_collect(struct proc_dir_entry *dir, struct list_head *out, int *n)
{
    struct proc_dir_entry *e;
    list_for_each_entry(e, &dir->children, link) {
        if (!e->fops) {
            walk_collect(e, out, n);
            continue;
        }
        struct walk_item *w = kmalloc(sizeof *w, GFP_KERNEL);
        if (!w) continue;
        proc_path(e, w->path, sizeof w->path);
        list_add_tail(&w->link, out);
        ++*n;
    }
}

int lkpi_proc_walk(const char *dir, void (*fn)(void *ctx, const char *path), void *ctx)
{
    LIST_HEAD(items);
    int n = 0;
    mutex_lock(&proc_lock);
    struct proc_dir_entry *d = proc_lookup(dir);
    bool is_dir = d && !d->fops;
    if (is_dir) walk_collect(d, &items, &n);
    mutex_unlock(&proc_lock);
    if (!is_dir) return -ENOENT;
    struct walk_item *w, *t;
    list_for_each_entry_safe(w, t, &items, link) {
        fn(ctx, w->path);
        list_del(&w->link);
        kfree(w);
    }
    return n;
}


/* The kernel's show: open the entry, read it to the end, release it. */
static int proc_show(void *ctx, void (*put)(void *out, const void *data, size_t n), void *out)
{
    struct proc_dir_entry *de = ctx;
    const struct file_operations *fops = de->fops;
    if (!fops || !fops->read) return -EACCES;
    struct inode *inode = kzalloc(sizeof *inode, GFP_KERNEL);
    struct file *file = kzalloc(sizeof *file, GFP_KERNEL);
    char *buf = kmalloc(PAGE_SIZE, GFP_KERNEL);
    int r = 0;
    if (!inode || !file || !buf) { r = -ENOMEM; goto out; }
    inode->i_private = de->data;
    inode->i_mode = S_IFREG | 0444;
    file->f_inode = inode;
    file->f_op = fops;
    file->f_mode = FMODE_READ | FMODE_LKPI_KERNEL;
    mutex_init(&file->f_pos_lock);
    if (fops->open && (r = fops->open(inode, file))) goto out;
    loff_t pos = 0;
    for (;;) {
        ssize_t n = fops->read(file, (char __user *)buf, PAGE_SIZE, &pos);
        if (n < 0) { r = (int)n; break; }
        if (n == 0) break;
        put(out, buf, (size_t)n);
    }
    if (fops->release) fops->release(inode, file);
out:
    kfree(buf);
    kfree(file);
    kfree(inode);
    return r;
}

static struct proc_dir_entry *proc_add(const char *name, umode_t mode, struct proc_dir_entry *parent,
                                       const struct file_operations *fops, void *data, bool dir)
{
    if (!name || !*name || strchr(name, '/') || strlen(name) >= 64) return NULL;
    struct proc_dir_entry *de = kzalloc(sizeof *de, GFP_KERNEL);
    if (!de) return NULL;
    strscpy(de->name, name, sizeof de->name);
    de->fops = fops;
    de->data = data;
    de->parent = parent;
    INIT_LIST_HEAD(&de->children);
    mutex_lock(&proc_lock);
    int id = lkpi_os_proc_add(parent ? parent->id : -1, name, dir, mode & 0777, dir ? NULL : proc_show, de);
    if (id < 0) {
        mutex_unlock(&proc_lock);
        kfree(de);
        return NULL;
    }
    de->id = id;
    list_add_tail(&de->link, parent ? &parent->children : &proc_top);
    mutex_unlock(&proc_lock);
    proc_changed(de);
    return de;
}

struct proc_dir_entry *lkpi_proc_mkdir_mode(const char *name, umode_t mode, struct proc_dir_entry *parent)
{
    /* "driver/nvidia" style paths: each part a directory */
    const char *slash = strchr(name, '/');
    if (slash) {
        char first[64];
        size_t n = (size_t)(slash - name);
        if (n >= sizeof first) return NULL;
        memcpy(first, name, n);
        first[n] = 0;
        struct proc_dir_entry *d = NULL, *e;
        mutex_lock(&proc_lock);
        list_for_each_entry(e, parent ? &parent->children : &proc_top, link)
            if (!e->fops && !strcmp(e->name, first)) { d = e; break; }
        mutex_unlock(&proc_lock);
        if (!d) d = proc_add(first, 0555, parent, NULL, NULL, true);
        return d ? lkpi_proc_mkdir_mode(slash + 1, mode, d) : NULL;
    }
    return proc_add(name, mode ? mode : 0555, parent, NULL, NULL, true);
}

struct proc_dir_entry *lkpi_proc_create_data(const char *name, umode_t mode, struct proc_dir_entry *parent,
                                             const struct file_operations *fops, void *data)
{
    return proc_add(name, (mode & 0777) ? (mode & 0444) : 0444, parent, fops, data, false);
}

static void proc_free(struct proc_dir_entry *de)
{
    struct proc_dir_entry *c, *t;
    list_for_each_entry_safe(c, t, &de->children, link) proc_free(c);
    list_del(&de->link);
    kfree(de);
}

void lkpi_proc_remove(struct proc_dir_entry *de)
{
    if (!de) return;
    char path[256];
    mutex_lock(&proc_lock);
    proc_path(de, path, sizeof path);
    lkpi_os_proc_remove(de->id);        /* and its children */
    proc_free(de);
    mutex_unlock(&proc_lock);
    lkpi_devnodes_proc_changed(path);
}

void lkpi_remove_proc_entry(const char *name, struct proc_dir_entry *parent)
{
    struct proc_dir_entry *e, *found = NULL;
    mutex_lock(&proc_lock);
    list_for_each_entry(e, parent ? &parent->children : &proc_top, link)
        if (!strcmp(e->name, name)) { found = e; break; }
    mutex_unlock(&proc_lock);
    lkpi_proc_remove(found);
}

void *lkpi_pde_data(const struct inode *inode)
{
    return inode->i_private;
}


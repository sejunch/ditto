/*
 * sys_copy.c: sendfile and copy_file_range, copying between descriptors
 * without a trip through user memory.
 *
 * Both move data through one kernel buffer, CHUNK bytes at a time:
 * read from the input, write to the output, and stop at the end of the
 * input, at a short write or at an error.  When some bytes were already
 * copied an error ends the call with that count instead, as on Linux, and
 * the input position is set back past only what was written.
 *
 *   sendfile(out, in, *off, n)   any readable input, any writable output;
 *                                with off, read at *off and update it
 *                                (the input's own position is untouched)
 *   copy_file_range(...)         regular files only, flags 0; a range may
 *                                not overlap itself in the same file
 *
 * For record/replay these are reads of the program's world like any
 * other: the input bytes never reach user memory, so a replay re-runs the
 * copy itself (the files are part of the recorded state).
 *
 * SPDX-License-Identifier: MIT
 */
#include "sys.h"

#define CHUNK     (64 * 1024)
#define MAX_COUNT 0x7ffff000UL      /* Linux's cap on one read or write */

/* Copy up to `count` bytes.  *in_off / *out_off: NULL to use (and move)
 * the file's own position, else read or write there and advance it. */
static int64_t copy_between(struct file *in, uint64_t *in_off, struct file *out,
                            uint64_t *out_off, uint64_t count)
{
    if (count > MAX_COUNT) count = MAX_COUNT;
    if (!count) return 0;
    char *buf = kmalloc(count < CHUNK ? count : CHUNK);
    if (!buf) return -ENOMEM;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < count) {
        uint64_t want = count - done < CHUNK ? count - done : CHUNK;
        int64_t n = in_off ? vfs_pread(in, buf, want, *in_off, false) : vfs_read(in, buf, want, false);
        if (n <= 0) { err = n; break; }
        int64_t w = out_off ? vfs_pwrite(out, buf, (uint64_t)n, *out_off, false)
                            : vfs_write(out, buf, (uint64_t)n, false);
        if (w < 0) { err = w; w = 0; }
        if (in_off) *in_off += (uint64_t)w;
        else if (w < n) vfs_lseek(in, w - n, SEEK_CUR);   /* un-read the rest, if seekable */
        if (out_off) *out_off += (uint64_t)w;
        done += (uint64_t)w;
        if (w < n) {
            if (!err) err = -EAGAIN;      /* only reported if nothing went through */
            break;
        }
        if ((uint64_t)n < want) break;    /* end of input */
        if (signal_pending(current)) { err = -ERESTARTSYS; break; }
    }
    kfree(buf);
    if (done) return (int64_t)done;
    if (err == -EAGAIN && !(out->flags & O_NONBLOCK)) err = 0;  /* a short write of 0 bytes */
    return err;
}

static bool readable(struct file *f) { return (f->flags & O_ACCMODE) != O_WRONLY; }
static bool writable(struct file *f) { return (f->flags & O_ACCMODE) != O_RDONLY; }

int64_t sys_sendfile(int out_fd, int in_fd, int64_t *uoff, uint64_t count)
{
    struct file *in = fd_get(in_fd), *out = fd_get(out_fd);
    int64_t r;
    if (!in || !out || !readable(in) || !writable(out)) { r = -EBADF; goto done; }
    r = -EINVAL;
    if (out->flags & O_APPEND) goto done;
    if (S_ISDIR(in->inode->mode)) goto done;
    if (uoff) {
        int64_t off;
        if (copy_from_user(&off, uoff, sizeof off)) { r = -EFAULT; goto done; }
        if (off < 0) goto done;
        uint64_t pos = (uint64_t)off;
        r = copy_between(in, &pos, out, NULL, count);
        off = (int64_t)pos;
        if (copy_to_user(uoff, &off, sizeof off)) r = -EFAULT;
    } else {
        r = copy_between(in, NULL, out, NULL, count);
    }
done:
    if (in) file_put(in);
    if (out) file_put(out);
    return r;
}

static int get_off(const int64_t *u, uint64_t *out)
{
    int64_t v;
    if (copy_from_user(&v, u, sizeof v)) return -EFAULT;
    if (v < 0) return -EINVAL;
    *out = (uint64_t)v;
    return 0;
}

static int put_off(int64_t *u, uint64_t v)
{
    int64_t s = (int64_t)v;
    return copy_to_user(u, &s, sizeof s) ? -EFAULT : 0;
}

int64_t sys_copy_file_range(int fd_in, int64_t *uoff_in, int fd_out, int64_t *uoff_out,
                            uint64_t len, uint32_t flags)
{
    if (flags) return -EINVAL;
    struct file *in = fd_get(fd_in), *out = fd_get(fd_out);
    int64_t r = -EBADF;
    if (!in || !out || !readable(in) || !writable(out)) goto done;
    r = (out->flags & O_APPEND) ? -EBADF : 0;
    if (r) goto done;
    r = -EISDIR;
    if (S_ISDIR(in->inode->mode) || S_ISDIR(out->inode->mode)) goto done;
    r = -EINVAL;
    if (!S_ISREG(in->inode->mode) || !S_ISREG(out->inode->mode)) goto done;

    uint64_t oin = 0, oout = 0;
    if (uoff_in && (r = get_off(uoff_in, &oin))) goto done;
    if (uoff_out && (r = get_off(uoff_out, &oout))) goto done;
    if (in->inode == out->inode) {
        uint64_t a = uoff_in ? oin : in->pos, b = uoff_out ? oout : out->pos;
        if (a < b + len && b < a + len) { r = -EINVAL; goto done; }
    }
    r = copy_between(in, uoff_in ? &oin : NULL, out, uoff_out ? &oout : NULL, len);
    if (r >= 0 && uoff_in && put_off(uoff_in, oin)) r = -EFAULT;
    if (r >= 0 && uoff_out && put_off(uoff_out, oout)) r = -EFAULT;
done:
    if (in) file_put(in);
    if (out) file_put(out);
    return r;
}

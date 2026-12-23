/*
 * dfstest: tests for mkfs.dittofs and fsck.dittofs on the build machine.
 *
 *   dfstest build/host
 *
 * Each case makes an image, damages it the way a crash, a bug or a bad
 * disk would, and checks that fsck.dittofs finds it, repairs it (exit 1),
 * and then finds nothing (exit 0), with every file still reading back
 * right.  The image is read with tools/dfs.c, written apart from the C
 * code of the file system and its tools.
 *
 * SPDX-License-Identifier: MIT
 */
#include "dfs.h"
#include "vm.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static char *MKFS, *FSCK;
static int failures, cases;

static int run(struct buf *out, ...)
{
    struct argv a = {0};
    va_list ap;
    va_start(ap, out);
    for (const char *s; (s = va_arg(ap, const char *));) argv_add(&a, s);
    va_end(ap);
    out->len = 0;
    return run_prog(argv_get(&a), out, ERR_MERGE);
}

static void check(bool cond, const char *what, const char *detail)
{
    if (cond) return;
    failures++;
    printf("  FAIL: %s\n", what);
    if (detail && *detail) {
        char *c = xstrdup(detail), *s = c;
        rstrip(c);
        while (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r') s++;
        printf("    ");
        for (; *s; s++) {
            putchar(*s);
            if (*s == '\n') printf("    ");
        }
        printf("\n");
        free(c);
    }
}

static void checkf(bool cond, const char *detail, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void checkf(bool cond, const char *detail, const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0) die("out of memory");
    va_end(ap);
    check(cond, s, detail);
    free(s);
}

static void write_bytes(const char *path, const void *p, size_t n) { write_file(path, p, n); }

static uint8_t *big_data(size_t *len)
{
    char *hex = sha256_hex("seed", 4);
    uint8_t d[32];
    for (int i = 0; i < 32; i++) sscanf(hex + 2 * i, "%2hhx", &d[i]);
    size_t n = 5 * 1024 * 1024 / 32 + 7;
    uint8_t *out = xmalloc(32 * n);
    for (size_t i = 0; i < n; i++) memcpy(out + 32 * i, d, 32);
    *len = 32 * n;
    return out;
}

/* A source tree that exercises every part of the format. */
static void make_tree(const char *root)
{
    char *p = xasprintf("mkdir -p '%s/etc/deep/er/still' '%s/many'", root, root);
    if (run_sh(p, NULL)) die("mkdir failed");
    p = xasprintf("%s/etc/hello.txt", root);
    write_file(p, "안녕하세요, Ditto!\n", strlen("안녕하세요, Ditto!\n"));
    p = xasprintf("%s/etc/deep/er/still/leaf", root);
    write_bytes(p, "leaf\n", 5);
    size_t bl;
    uint8_t *big = big_data(&bl);
    p = xasprintf("%s/big.bin", root);      /* past the single indirect block */
    write_bytes(p, big, bl);
    p = xasprintf("%s/sparse.bin", root);   /* a hole in the middle */
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, "start", 5) != 5 || pwrite(fd, "end", 3, 3 * 1024 * 1024) != 3 || close(fd))
        die_errno("%s", p);
    p = xasprintf("%s/short-link", root);
    if (symlink("etc/hello.txt", p)) die_errno("%s", p);
    char longt[201];
    memset(longt, 'x', 200);
    longt[200] = 0;
    p = xasprintf("%s/long-link", root);
    if (symlink(longt, p)) die_errno("%s", p);
    char *h = xasprintf("%s/etc/hello.txt", root);
    p = xasprintf("%s/hard", root);
    if (link(h, p)) die_errno("%s", p);
    p = xasprintf("%s/fifo", root);
    if (mkfifo(p, 0644)) die_errno("%s", p);
    p = xasprintf("%s/null", root);
    if (mknod(p, 0666 | S_IFCHR, makedev(1, 3))) die_errno("%s", p);
    for (int i = 0; i < 300; i++) {                 /* a directory of several blocks */
        p = xasprintf("%s/many/file-%03d-with-a-long-name", root, i);
        char num[16];
        snprintf(num, sizeof num, "%d", i);
        write_file(p, num, strlen(num));
    }
}

/* Every file under root reads back the same from the image. */
static void same_tree_dir(struct dfs *img, const char *root, const char *rel, struct buf *bad)
{
    char *dir = xasprintf("%s%s", root, strcmp(rel, "/") ? rel : "");
    uint32_t dn = dfs_lookup(img, rel);
    DIR *dp = opendir(dir);
    if (!dp) die_errno("%s", dir);
    struct dirent *e;
    char **subdirs = NULL;
    size_t nsub = 0;
    while ((e = readdir(dp))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        const char *n = e->d_name;
        const char *sep = strcmp(rel, "/") ? "/" : "";
        char *p = xasprintf("%s/%s", dir, n);
        struct stat st;
        lstat(p, &st);
        if (S_ISDIR(st.st_mode)) {
            subdirs = xrealloc(subdirs, (nsub + 1) * sizeof *subdirs);
            subdirs[nsub++] = xasprintf("%s%s%s", rel, sep, n);
        }
        uint32_t ino = dn ? dfs_find(img, dn, n) : 0;
        if (!ino) {
            buf_printf(bad, "%s%s/%s missing\n", rel, "", n);
            free(p);
            continue;
        }
        struct dfs_inode i = dfs_inode(img, ino);
        size_t len, flen;
        if ((i.mode & 0170000) != (st.st_mode & S_IFMT)) {
            buf_printf(bad, "%s/%s type\n", rel, n);
        } else if (S_ISREG(st.st_mode)) {
            uint8_t *a = dfs_data(img, ino, &len), *b = read_file(p, &flen);
            if (len != flen || memcmp(a, b, len)) buf_printf(bad, "%s/%s contents\n", rel, n);
            free(a), free(b);
        } else if (S_ISLNK(st.st_mode)) {
            char target[4096];
            ssize_t tl = readlink(p, target, sizeof target - 1);
            uint8_t *a = dfs_data(img, ino, &len);
            if (tl < 0 || (size_t)tl != len || memcmp(a, target, len)) buf_printf(bad, "%s/%s link target\n", rel, n);
            free(a);
        }
        free(p);
    }
    closedir(dp);
    for (size_t i = 0; i < nsub; i++) same_tree_dir(img, root, subdirs[i], bad);
    free(dir);
}

static char *same_tree(struct dfs *img, const char *root)
{
    struct buf bad = {0};
    buf_reserve(&bad, 0);
    same_tree_dir(img, root, "/", &bad);
    if (bad.len) bad.data[--bad.len] = 0;
    return (char *)bad.data;
}

static void case_(const char *name)
{
    cases++;
    printf("%s\n", name);
}

static char *fresh(const char *tmp, const char *tree, const char *size)
{
    char *img = xasprintf("%s/t.img", tmp);
    unlink(img);
    struct buf out = {0};
    int rc = tree ? run(&out, MKFS, "-q", "-d", tree, img, size, NULL) : run(&out, MKFS, "-q", img, size, NULL);
    check(rc == 0, "mkfs.dittofs", (char *)out.data);
    buf_free(&out);
    return img;
}

static int fsck(struct buf *out, const char *img, const char *opt)
{
    return opt ? run(out, FSCK, opt, img, NULL) : run(out, FSCK, img, NULL);
}

static void repaired(const char *img, const char *const *want)
{
    struct buf out = {0};
    int rc = fsck(&out, img, NULL);
    checkf(rc == 1, (char *)out.data, "fsck exits 1 after fixing (got %d)", rc);
    for (; *want; want++) {
        char *r = py_repr(*want);
        checkf(has((char *)out.data, *want), (char *)out.data, "fsck reports %s", r);
        free(r);
    }
    rc = fsck(&out, img, NULL);
    checkf(rc == 0, (char *)out.data, "fsck is clean afterwards (got %d)", rc);
    buf_free(&out);
}

static struct dfs open_img(const char *img)
{
    struct dfs d;
    if (!dfs_open(&d, img)) die_errno("%s", img);
    return d;
}

/* zero the inode number of NAME's record in directory dir */
static void unname(struct dfs *d, uint32_t dir, const char *name)
{
    size_t n;
    struct dfs_ent *e = dfs_entries(d, dir, &n);
    for (size_t i = 0; i < n; i++)
        if (!strcmp(e[i].name, name)) {
            uint8_t *b = dfs_block(d, e[i].blk);
            put32(b + e[i].off, 0);
            dfs_write_block(d, e[i].blk, b);
            free(b);
        }
}

static char *ls_str(struct dfs *d, uint32_t dir)
{
    size_t n;
    struct dfs_ent *e = dfs_entries(d, dir, &n);
    struct buf b = {0};
    buf_addc(&b, '{');
    bool first = true;
    for (size_t i = 0; i < n; i++) {
        if (!e[i].ino) continue;
        buf_printf(&b, "%s'%s': %u", first ? "" : ", ", e[i].name, e[i].ino);
        first = false;
    }
    buf_addc(&b, '}');
    return (char *)b.data;
}

static bool same_bytes(struct dfs *d, uint64_t blk, const uint8_t *want)
{
    uint8_t *b = dfs_block(d, blk);
    bool same = !memcmp(b, want, DFS_BS);
    free(b);
    return same;
}

int main(int argc, char **argv)
{
    tool_name = "dfstest";
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *bin = argc > 1 ? argv[1] : "build/host";
    MKFS = xasprintf("%s/mkfs.dittofs", bin);
    FSCK = xasprintf("%s/fsck.dittofs", bin);
    setenv("LANG", "en_US.UTF-8", 1);
    if (access(MKFS, X_OK) || access(FSCK, X_OK)) {
        fprintf(stderr, "dfstest: %s is missing; build it with make host-tools\n", access(MKFS, X_OK) ? MKFS : FSCK);
        return 1;
    }
    char *tmp = make_temp_dir("dfstest.");
    char *tree = xasprintf("%s/tree", tmp);
    make_tree(tree);
    struct buf out = {0};
    struct dfs i;
    char *img, *s;
    int rc;

    case_("mkfs makes a clean, empty file system");
    img = fresh(tmp, NULL, "64M");
    rc = fsck(&out, img, NULL);
    check(rc == 0, "fsck clean", (char *)out.data);
    i = open_img(img);
    check(i.sb.crc_ok, "superblock checksum", NULL);
    {
        size_t n, live = 0;
        struct dfs_ent *e = dfs_entries(&i, i.sb.root_ino, &n);
        bool ok = true;
        for (size_t k = 0; k < n; k++)
            if (e[k].ino) {
                live++;
                if (strcmp(e[k].name, ".") && strcmp(e[k].name, "..") && strcmp(e[k].name, "lost+found")) ok = false;
            }
        s = ls_str(&i, i.sb.root_ino);
        check(ok && live == 3 && dfs_find(&i, 2, ".") && dfs_find(&i, 2, "..") && dfs_find(&i, 2, "lost+found"),
              "root holds lost+found", s);
    }
    check(dfs_inode(&i, 2).nlink == 3, "root link count", NULL);
    dfs_close(&i);

    case_("mkfs refuses to overwrite a DittoFS without -f");
    rc = run(&out, MKFS, "-q", img, NULL);
    check(rc != 0, "refused", (char *)out.data);
    rc = run(&out, MKFS, "-q", "-f", img, NULL);
    check(rc == 0, "-f overwrites", (char *)out.data);

    case_("mkfs -d copies a tree: big files, holes, links, devices, large directories");
    img = fresh(tmp, tree, "64M");
    rc = fsck(&out, img, NULL);
    check(rc == 0, "fsck clean", (char *)out.data);
    i = open_img(img);
    s = same_tree(&i, tree);
    check(!*s, "contents", s);
    check(dfs_find(&i, 2, "hard") == dfs_lookup(&i, "/etc/hello.txt"), "hard link shares an inode", NULL);
    check(dfs_inode(&i, dfs_find(&i, 2, "hard")).nlink == 2, "hard link count", NULL);
    {
        struct dfs_inode sp = dfs_inode(&i, dfs_find(&i, 2, "sparse.bin"));
        checkf(sp.blocks == 3 * 8, NULL, "sparse file has 2 blocks and an indirect block (has %llu)",
               (unsigned long long)(sp.blocks / 8));
        check(dfs_inode(&i, dfs_find(&i, 2, "null")).rdev == ((1 << 8) | 3), "device number", NULL);
        check(dfs_inode(&i, dfs_find(&i, 2, "many")).size >= 3 * DFS_BS, "many-entry directory spans blocks", NULL);
        check(dfs_inode(&i, 2).nlink == 2 + 3, "root counts its subdirectories", NULL);
    }
    dfs_close(&i);

    case_("fsck -n reports and changes nothing");
    {
        i = open_img(img);
        uint32_t f = dfs_lookup(&i, "/etc/hello.txt");
        struct dfs_inode ino = dfs_inode(&i, f);
        ino.nlink = 7;
        dfs_put_inode(&i, f, &ino, true);
        dfs_close(&i);
        size_t bl, al;
        uint8_t *before = read_file(img, &bl);
        rc = fsck(&out, img, "-n");
        checkf(rc == 4, (char *)out.data, "exit 4 (got %d)", rc);
        uint8_t *after = read_file(img, &al);
        check(bl == al && !memcmp(before, after, bl), "image unchanged", NULL);
        free(before), free(after);
        const char *w[] = {"link count 7, should be 2", NULL};
        repaired(img, w);
    }

    case_("wrong bitmaps and free counts");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        struct dfs_inode big = dfs_inode(&i, dfs_find(&i, 2, "big.bin"));
        dfs_set_bit(&i, 'b', big.block[3], 0);             /* a used block marked free */
        dfs_set_bit(&i, 'b', i.sb.block_count - 1, 1);     /* a free block marked used */
        dfs_set_bit(&i, 'i', 4000, 1);
        i.sb.free_blocks = 5;
        dfs_put_super(&i);
        dfs_close(&i);
        const char *w[] = {"block bitmap is wrong in 2 places", "inode bitmap", "free counts", NULL};
        repaired(img, w);
    }

    case_("a file without a name goes to lost+found");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint32_t target = dfs_find(&i, 2, "big.bin");
        unname(&i, 2, "big.bin");
        dfs_close(&i);
        const char *w[] = {"has no name; moving it to lost+found", NULL};
        repaired(img, w);
        i = open_img(img);
        uint32_t lf = dfs_lookup(&i, "/lost+found");
        char name[32];
        snprintf(name, sizeof name, "#%u", target);
        uint32_t found = dfs_find(&i, lf, name);
        s = ls_str(&i, lf);
        check(found != 0, "found in lost+found", s);
        size_t a, b;
        uint8_t *x = found ? dfs_data(&i, found, &a) : NULL;
        char *bp = xasprintf("%s/big.bin", tree);
        uint8_t *y = read_file(bp, &b);
        check(x && a == b && !memcmp(x, y, a), "contents intact", NULL);
        dfs_close(&i);
    }

    case_("an unlinked inode with no links is freed (an orphan left by a crash)");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint32_t target = dfs_find(&i, 2, "big.bin");
        unname(&i, 2, "big.bin");
        struct dfs_inode ino = dfs_inode(&i, target);
        ino.nlink = 0, ino.flags = 1;
        dfs_put_inode(&i, target, &ino, true);
        i.sb.orphan_head = target;
        dfs_put_super(&i);
        uint64_t free_before = i.sb.free_blocks;
        dfs_close(&i);
        const char *w[] = {"is an orphan; freeing it", "orphan list", NULL};
        repaired(img, w);
        i = open_img(img);
        check(dfs_inode(&i, target).mode == 0, "inode freed", NULL);
        check(i.sb.free_blocks > free_before + 1000, "its blocks are free again", NULL);
        dfs_close(&i);
    }

    case_("a directory without a name is reconnected and its '..' fixed");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint32_t d = dfs_lookup(&i, "/etc/deep");
        unname(&i, dfs_lookup(&i, "/etc"), "deep");
        dfs_close(&i);
        char *w0 = xasprintf("directory %u is not connected", d);
        const char *w[] = {w0, NULL};
        repaired(img, w);
        i = open_img(img);
        char *p = xasprintf("/lost+found/#%u/er/still/leaf", d), *q = xasprintf("/lost+found/#%u", d);
        check(dfs_lookup(&i, p) > 0, "subtree intact", NULL);
        uint32_t qd = dfs_lookup(&i, q);
        check(qd && dfs_find(&i, qd, "..") == dfs_lookup(&i, "/lost+found"), "'..' points at lost+found", NULL);
        dfs_close(&i);
    }

    case_("a block used by two files");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint32_t a = dfs_find(&i, 2, "big.bin");
        uint32_t leaf = dfs_lookup(&i, "/etc/deep/er/still/leaf");
        uint32_t stolen = dfs_inode(&i, a).block[0];
        struct dfs_inode ino = dfs_inode(&i, leaf);
        ino.block[0] = stolen;
        dfs_put_inode(&i, leaf, &ino, true);
        dfs_close(&i);
        const char *w[] = {"used twice", NULL};
        repaired(img, w);
    }

    case_("damaged inode checksum, bad block numbers, blocks past the end");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint32_t hello = dfs_lookup(&i, "/etc/hello.txt");
        struct dfs_inode ino = dfs_inode(&i, hello);
        ino.uid = 99;
        dfs_put_inode(&i, hello, &ino, false);
        uint32_t leaf = dfs_lookup(&i, "/etc/deep/er/still/leaf");
        ino = dfs_inode(&i, leaf);
        ino.block[0] = 999999999;
        dfs_put_inode(&i, leaf, &ino, true);
        uint32_t sp = dfs_find(&i, 2, "sparse.bin");
        ino = dfs_inode(&i, sp);
        ino.block[5] = ino.block[0];                       /* also a second use of the block */
        ino.size = 10;
        dfs_put_inode(&i, sp, &ino, true);
        dfs_close(&i);
        const char *w[] = {"bad checksum", "bad block number", "past the end", "points at a free inode", NULL};
        repaired(img, w);
    }

    case_("damaged directory records");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        size_t n;
        struct dfs_ent *e = dfs_entries(&i, dfs_lookup(&i, "/many"), &n);
        if (n < 11) die("/many has %zu records", n);
        uint8_t *b = dfs_block(&i, e[10].blk);
        put16(b + e[10].off + 4, 3);                       /* rec_len not a multiple of 4 */
        dfs_write_block(&i, e[10].blk, b);
        dfs_close(&i);
        const char *w[] = {"damaged record", NULL};
        repaired(img, w);
    }

    case_("the journal: a committed transaction is replayed");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint32_t leaf = dfs_lookup(&i, "/etc/deep/er/still/leaf");
        struct dfs_inode ino = dfs_inode(&i, leaf);
        uint8_t *newdata = xcalloc(DFS_BS, 1);
        memcpy(newdata, "written by the journal\n", 23);
        put32(newdata, DFS_JMAGIC);                        /* the copy must be escaped */
        uint64_t home = ino.block[0];
        dfs_journal_commit(&i, &home, &newdata, 1);
        dfs_close(&i);
        /* A hand-made transaction is not escaped; check that the escaped
           form, which is what the kernel writes, also works. */
        i = open_img(img);
        uint64_t j = i.sb.journal_start;
        uint8_t *d = dfs_block(&i, j + 1);
        put32(d + 24 + 8, 3);                              /* tag flags: ESCAPED | LAST */
        put32(d + 20, crc32c(d + 24, 16, 0));
        dfs_write_block(&i, j + 1, d);
        uint8_t *c = dfs_block(&i, j + 2);
        memset(c, 0, 4);
        dfs_write_block(&i, j + 2, c);
        dfs_close(&i);
        rc = fsck(&out, img, NULL);
        checkf(rc == 0 && has((char *)out.data, "replayed 1 blocks"), (char *)out.data, "replayed (exit %d)", rc);
        i = open_img(img);
        check(same_bytes(&i, ino.block[0], newdata), "home block written", NULL);
        rc = fsck(&out, img, NULL);
        check(!has((char *)out.data, "replayed"), "the transaction is retired", (char *)out.data);
        dfs_close(&i);
    }

    case_("a damaged copy in the journal is discarded, not replayed");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint64_t home = dfs_inode(&i, dfs_lookup(&i, "/etc/deep/er/still/leaf")).block[0];
        uint8_t *before = dfs_block(&i, home), *x = xmalloc(DFS_BS);
        memset(x, 'x', DFS_BS);
        dfs_journal_commit(&i, &home, &x, 1);
        uint64_t j = i.sb.journal_start;
        uint8_t *c = dfs_block(&i, j + 2);
        c[100] ^= 1;
        dfs_write_block(&i, j + 2, c);
        dfs_close(&i);
        rc = fsck(&out, img, NULL);
        checkf(rc == 0 && has((char *)out.data, "discarding"), (char *)out.data, "discarded (exit %d)", rc);
        i = open_img(img);
        check(same_bytes(&i, home, before), "home block untouched", NULL);
        dfs_close(&i);
    }

    case_("a torn transaction (no commit block) is ignored");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint64_t home = dfs_inode(&i, dfs_lookup(&i, "/etc/deep/er/still/leaf")).block[0];
        uint8_t *before = dfs_block(&i, home), *y = xmalloc(DFS_BS), *zero = xcalloc(DFS_BS, 1);
        memset(y, 'y', DFS_BS);
        dfs_journal_commit(&i, &home, &y, 1);
        dfs_write_block(&i, i.sb.journal_start + 3, zero);
        dfs_close(&i);
        rc = fsck(&out, img, NULL);
        checkf(rc == 0 && !has((char *)out.data, "replayed"), (char *)out.data, "ignored (exit %d)", rc);
        i = open_img(img);
        check(same_bytes(&i, home, before), "home block untouched", NULL);
        dfs_close(&i);
    }

    case_("a lost lost+found is made again");
    {
        img = fresh(tmp, tree, "64M");
        i = open_img(img);
        uint32_t lf = dfs_lookup(&i, "/lost+found");
        struct dfs_inode ino = dfs_inode(&i, lf);
        ino.mode = 0, ino.nlink = 0, ino.size = 0, ino.blocks = 0;
        memset(ino.block, 0, sizeof ino.block);
        dfs_put_inode(&i, lf, &ino, true);
        uint32_t target = dfs_find(&i, 2, "big.bin");
        unname(&i, 2, "big.bin");
        dfs_close(&i);
        const char *w[] = {"made lost+found", "has no name", NULL};
        repaired(img, w);
        i = open_img(img);
        char name[32];
        snprintf(name, sizeof name, "#%u", target);
        lf = dfs_lookup(&i, "/lost+found");
        s = lf ? ls_str(&i, lf) : xstrdup("{}");
        check(lf && dfs_find(&i, lf, name), "reconnected", s);
        dfs_close(&i);
    }

    case_("an image too small is refused, a file is grown to the size asked");
    {
        img = xasprintf("%s/small.img", tmp);
        rc = run(&out, MKFS, "-q", img, "100K", NULL);
        check(rc != 0, "refused", (char *)out.data);
        rc = run(&out, MKFS, "-q", "-L", "작은디스크", img, "2M", NULL);
        struct stat st;
        check(rc == 0 && stat(img, &st) == 0 && st.st_size == 2 * 1024 * 1024, "2M image", (char *)out.data);
        i = open_img(img);
        check(!strncmp((char *)i.sb.label, "작은디스크", 32) && strlen("작은디스크") == strnlen((char *)i.sb.label, 32),
              "Korean label", NULL);
        dfs_close(&i);
        rc = fsck(&out, img, NULL);
        check(rc == 0, "clean", (char *)out.data);
    }
    remove_tree(tmp);
    printf("dfstest: %d cases, %d failures\n", cases, failures);
    return failures ? 1 : 0;
}

/*
 * fsck.dittofs: check and repair a DittoFS file system.
 *
 *   fsck.dittofs [-n] [-f] [-v] 장치
 *
 * It replays a transaction left in the journal, then checks everything
 * the journal cannot protect against (a bad disk, a bug, a write from
 * outside the file system) in five passes:
 *
 *   1. inodes: checksums, types, every block pointer (in range, used
 *      once, not past the end of the file) and the block counts
 *   2. directories: records, names, "." and "..", entries that point at
 *      free inodes, directories with two names, the type in each record
 *   3. the tree: every directory reachable from the root, ".." right;
 *      lost directories go to /lost+found
 *   4. link counts; unnamed inodes are freed (orphans) or, if still
 *      counted as linked, go to /lost+found
 *   5. the bitmaps and the free counts in the superblock
 *
 * -n only reports.  The exit status is the usual one for fsck:
 * 0 clean, 1 errors fixed, 4 errors left, 8 the check could not run.
 * The file system must not be mounted.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "dfslib.h"
#include "ko.h"

#include <dirent.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define BS DFS_BLOCK_SIZE
#define PER DFS_PTRS_PER_BLOCK

static struct dev dev;
static struct dfs_super sb;
static bool dry, verbose;
static unsigned long fixed, left;

static struct dfs_inode *itab;          /* every inode, index n-1 */
static uint8_t *ib_dirty;               /* one flag per inode table block */
static uint8_t *seen;                   /* blocks found in use */
static uint32_t *refs;                  /* names pointing at each inode */
static uint32_t *parent;                /* the directory naming each directory */
static uint32_t *dotdot;                /* what each directory's ".." says */
static uint32_t lost_found;

/* ---- reporting ---- */

/* A problem: fixed unless -n.  Returns whether to fix it. */
static bool problem(const char *k, const char *e, ...) __attribute__((format(printf, 1, 3)));
static bool problem(const char *k, const char *e, ...)
{
    va_list ap;
    va_start(ap, e);
    printf("%s: ", prog);
    vprintf(ko ? k : e, ap);
    va_end(ap);
    if (dry) { printf(ko ? " (고치지 않음)\n" : " (not fixed)\n"); left++; return false; }
    printf(ko ? " (고침)\n" : " (fixed)\n");
    fixed++;
    return true;
}

static void unfixable(const char *k, const char *e, ...) __attribute__((format(printf, 1, 3)));
static void unfixable(const char *k, const char *e, ...)
{
    va_list ap;
    va_start(ap, e);
    printf("%s: ", prog);
    vprintf(ko ? k : e, ap);
    va_end(ap);
    printf(ko ? " (고칠 수 없음)\n" : " (cannot fix)\n");
    left++;
}

/* ---- a cache of the blocks fsck reads and changes ---- */

struct cblk { uint64_t no; bool dirty; struct cblk *next; uint8_t d[BS]; };
static struct cblk *cache[4096];

static struct cblk *cget(uint64_t no)
{
    struct cblk **h = &cache[no % 4096];
    for (struct cblk *c = *h; c; c = c->next)
        if (c->no == no) return c;
    struct cblk *c = malloc(sizeof *c);
    if (!c) die("메모리가 부족합니다", "out of memory");
    c->no = no;
    c->dirty = false;
    if (dev_read(&dev, no, c->d)) die("%llu번 블록을 읽을 수 없습니다", "cannot read block %llu", (unsigned long long)no);
    c->next = *h;
    *h = c;
    return c;
}

static struct cblk *cnew(uint64_t no)
{
    struct cblk *c = cget(no);
    memset(c->d, 0, BS);
    c->dirty = true;
    return c;
}

static void cflush(void)
{
    for (int i = 0; i < 4096; i++)
        for (struct cblk *c = cache[i]; c; c = c->next)
            if (c->dirty && dev_write(&dev, c->no, c->d))
                die("%llu번 블록을 쓸 수 없습니다", "cannot write block %llu", (unsigned long long)c->no);
}

static struct dfs_inode *I(uint32_t n) { return &itab[n - 1]; }
static void idirty(uint32_t n) { ib_dirty[(n - 1) / DFS_INODES_PER_BLOCK] = 1; }

static uint64_t alloc_block(void)
{
    for (uint64_t b = sb.data_start; b < sb.block_count; b++)
        if (!bit_get(seen, b)) { bit_set(seen, b); return b; }
    return 0;
}

/* ---- block maps ---- */

static uint64_t file_blocks(const struct dfs_inode *di) { return (di->size + BS - 1) / BS; }

static bool fast_symlink(const struct dfs_inode *di) { return S_ISLNK(di->mode) && di->blocks == 0; }

/* The disk block holding file block idx, or 0 for a hole. */
static uint64_t bmap(const struct dfs_inode *di, uint64_t idx)
{
    if (idx < DFS_NDIRECT) return di->block[idx];
    idx -= DFS_NDIRECT;
    int level, root;
    if (idx < PER) { level = 1; root = DFS_IND; }
    else if ((idx -= PER) < (uint64_t)PER * PER) { level = 2; root = DFS_DIND; }
    else { idx -= (uint64_t)PER * PER; level = 3; root = DFS_TIND; }
    uint64_t b = di->block[root];
    for (int l = level; l > 0 && b; l--)
        b = ((uint32_t *)cget(b)->d)[(idx >> (10 * (l - 1))) & (PER - 1)];
    return b;
}

/* Pass 1's walk: check every pointer under *slot, which maps the file
 * blocks [base, base + span).  Returns the blocks counted. */
static uint64_t walk(uint32_t ino, uint32_t *slot, bool *slot_dirty, int level, uint64_t base, uint64_t span, uint64_t limit)
{
    uint32_t p = *slot;
    if (!p) return 0;
    if (base >= limit) {
        if (problem("아이노드 %u: 파일 끝 너머의 블록 %u", "inode %u: block %u past the end of the file", ino, p)) {
            *slot = 0;
            *slot_dirty = true;
        }
        return 0;
    }
    if (p < sb.data_start || p >= sb.block_count) {
        if (problem("아이노드 %u: 잘못된 블록 번호 %u", "inode %u: bad block number %u", ino, p)) {
            *slot = 0;
            *slot_dirty = true;
        }
        return 0;
    }
    if (bit_get(seen, p)) {
        if (problem("아이노드 %u: 블록 %u을 다른 파일도 쓰고 있어 이쪽에서 뗍니다",
                    "inode %u: block %u is used twice; detaching it here", ino, p)) {
            *slot = 0;
            *slot_dirty = true;
        }
        return 0;
    }
    bit_set(seen, p);
    uint64_t n = 1;
    if (level > 0) {
        struct cblk *c = cget(p);
        uint32_t *ptrs = (uint32_t *)c->d;
        uint64_t child = span / PER;
        for (uint32_t i = 0; i < PER; i++) {
            bool d = false;
            n += walk(ino, &ptrs[i], &d, level - 1, base + i * child, child, limit);
            if (d) c->dirty = true;
        }
    }
    return n;
}

/* Unmark the blocks of an inode that is being freed. */
static void unmark(uint32_t p, int level)
{
    if (!p || p < sb.data_start || p >= sb.block_count) return;
    bit_clear(seen, p);
    if (level > 0) {
        uint32_t *ptrs = (uint32_t *)cget(p)->d;
        for (uint32_t i = 0; i < PER; i++) unmark(ptrs[i], level - 1);
    }
}

static void free_inode(uint32_t n)
{
    struct dfs_inode *di = I(n);
    if (!fast_symlink(di)) {
        for (int i = 0; i < DFS_NDIRECT; i++) unmark(di->block[i], 0);
        unmark(di->block[DFS_IND], 1);
        unmark(di->block[DFS_DIND], 2);
        unmark(di->block[DFS_TIND], 3);
    }
    uint32_t gen = di->generation;
    memset(di, 0, sizeof *di);
    di->generation = gen;
    idirty(n);
}

static bool type_ok(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFREG: case S_IFDIR: case S_IFLNK: case S_IFCHR: case S_IFBLK: case S_IFIFO: case S_IFSOCK:
        return true;
    }
    return false;
}

static uint8_t dtype(uint32_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFREG: return DT_REG;
    case S_IFDIR: return DT_DIR;
    case S_IFLNK: return DT_LNK;
    case S_IFCHR: return DT_CHR;
    case S_IFBLK: return DT_BLK;
    case S_IFIFO: return DT_FIFO;
    case S_IFSOCK: return DT_SOCK;
    }
    return DT_UNKNOWN;
}

/* ---- pass 1 ---- */

static void pass1(void)
{
    if (verbose) printf(ko ? "1단계: 아이노드\n" : "pass 1: inodes\n");
    for (uint32_t n = DFS_ROOT_INO; n <= sb.inode_count; n++) {
        struct dfs_inode *di = I(n);
        if (di->mode == 0) {
            static const struct dfs_inode zero;
            if (memcmp(di, &zero, sizeof zero) && di->crc != inode_crc(n, di) &&
                problem("빈 아이노드 %u에 쓰레기가 있습니다", "free inode %u holds garbage", n)) {
                memset(di, 0, sizeof *di);
                idirty(n);
            }
            continue;
        }
        if (di->crc != inode_crc(n, di)) {
            if (n == DFS_ROOT_INO) {
                if (S_ISDIR(di->mode) && problem("루트 아이노드의 체크섬이 틀립니다", "root inode checksum mismatch"))
                    idirty(n);
            } else {
                if (problem("아이노드 %u의 체크섬이 틀려서 지웁니다", "inode %u has a bad checksum; clearing it", n)) {
                    memset(di, 0, sizeof *di);
                    idirty(n);
                }
                continue;
            }
        }
        if (!type_ok(di->mode)) {
            if (problem("아이노드 %u의 종류(%o)를 알 수 없어 지웁니다", "inode %u has an unknown type (%o); clearing it",
                        n, di->mode & S_IFMT)) {
                memset(di, 0, sizeof *di);
                idirty(n);
            }
            continue;
        }
        if (n == DFS_ROOT_INO && !S_ISDIR(di->mode)) {
            unfixable("루트가 디렉터리가 아닙니다", "the root is not a directory");
            continue;
        }
        if (di->flags & DFS_IF_ORPHAN || di->orphan_next) {
            if (!dry) { di->flags &= ~DFS_IF_ORPHAN; di->orphan_next = 0; idirty(n); }
        }
        if (fast_symlink(di)) {
            if (di->size >= DFS_FAST_SYMLINK && problem("심볼릭 링크 %u의 길이가 잘못되었습니다",
                                                       "symlink %u has a bad length", n)) {
                di->size = DFS_FAST_SYMLINK - 1;
                idirty(n);
            }
            continue;
        }
        if (S_ISDIR(di->mode) && (di->size == 0 || di->size % BS)) {
            if (problem("디렉터리 %u의 크기(%llu)가 블록 단위가 아닙니다", "directory %u has a bad size (%llu)",
                        n, (unsigned long long)di->size)) {
                di->size = di->size ? (di->size + BS - 1) / BS * BS : BS;
                idirty(n);
            }
        }
        uint64_t limit = file_blocks(di);
        uint64_t count = 0;
        bool d = false;
        for (int i = 0; i < DFS_NDIRECT; i++) count += walk(n, &di->block[i], &d, 0, (uint64_t)i, 1, limit);
        count += walk(n, &di->block[DFS_IND], &d, 1, DFS_NDIRECT, PER, limit);
        count += walk(n, &di->block[DFS_DIND], &d, 2, DFS_NDIRECT + PER, (uint64_t)PER * PER, limit);
        count += walk(n, &di->block[DFS_TIND], &d, 3, DFS_NDIRECT + PER + (uint64_t)PER * PER,
                      (uint64_t)PER * PER * PER, limit);
        if (d) idirty(n);
        if (di->blocks != count * (BS / 512) &&
            problem("아이노드 %u의 블록 수가 %llu인데 실제로는 %llu입니다", "inode %u counts %llu sectors, has %llu",
                    n, (unsigned long long)di->blocks, (unsigned long long)(count * (BS / 512)))) {
            di->blocks = count * (BS / 512);
            idirty(n);
        }
    }
}

/* ---- directories ---- */

static bool name_ok(const struct dfs_dirent *d)
{
    if (d->name_len == 0) return false;
    for (int i = 0; i < d->name_len; i++)
        if (d->name[i] == '/' || d->name[i] == 0) return false;
    return true;
}

static bool is_dot(const struct dfs_dirent *d, int dots) { return d->name_len == dots && !memcmp(d->name, "..", (size_t)dots); }

/* Remove the record at off whose predecessor in the block is at prev
 * (or -1). */
static void remove_rec(struct cblk *c, int prev, uint32_t off)
{
    struct dfs_dirent *d = (struct dfs_dirent *)(c->d + off);
    if (prev >= 0) ((struct dfs_dirent *)(c->d + prev))->rec_len += d->rec_len;
    else d->ino = 0;
    c->dirty = true;
}

/* A hole in a directory gets an empty block. */
static uint64_t dir_block(uint32_t n, uint64_t idx)
{
    uint64_t b = bmap(I(n), idx);
    if (b) return b;
    if (!problem("디렉터리 %u의 %llu번째 블록이 비어 있습니다", "directory %u has a hole at block %llu",
                 n, (unsigned long long)idx) || idx >= DFS_NDIRECT)
        return 0;
    b = alloc_block();
    if (!b) return 0;
    struct cblk *c = cnew(b);
    ((struct dfs_dirent *)c->d)->rec_len = BS;
    I(n)->block[idx] = (uint32_t)b;
    I(n)->blocks += BS / 512;
    idirty(n);
    return b;
}

static void check_dir(uint32_t n)
{
    struct dfs_inode *di = I(n);
    uint64_t nb = di->size / BS;
    for (uint64_t idx = 0; idx < nb; idx++) {
        uint64_t b = dir_block(n, idx);
        if (!b) continue;
        struct cblk *c = cget(b);
        uint32_t off = 0;
        int prev = -1, rec = 0;
        while (off < BS) {
            struct dfs_dirent *d = (struct dfs_dirent *)(c->d + off);
            if (d->rec_len < DFS_DIRENT_HEADER || d->rec_len % 4 || off + d->rec_len > BS ||
                (d->ino && d->rec_len < DFS_REC_LEN(d->name_len))) {
                if (problem("디렉터리 %u의 블록 %llu에 망가진 레코드가 있어 나머지를 버립니다",
                            "directory %u block %llu has a damaged record; dropping the rest of the block",
                            n, (unsigned long long)b)) {
                    if (prev >= 0) {
                        ((struct dfs_dirent *)(c->d + prev))->rec_len = (uint16_t)(BS - prev);
                    } else {
                        d->ino = 0;
                        d->rec_len = (uint16_t)(BS - off);
                    }
                    c->dirty = true;
                }
                break;
            }
            uint32_t here = off;
            off += d->rec_len;
            int r = rec++;
            if (!d->ino) { prev = (int)here; continue; }
            if (idx == 0 && r == 0) {
                if (!is_dot(d, 1)) unfixable("디렉터리 %u에 \".\"이 없습니다", "directory %u has no \".\"", n);
                else if (d->ino != n && problem("디렉터리 %u의 \".\"이 잘못되었습니다", "directory %u: bad \".\"", n)) {
                    d->ino = n;
                    c->dirty = true;
                }
                prev = (int)here;
                continue;
            }
            if (idx == 0 && r == 1) {
                if (!is_dot(d, 2)) unfixable("디렉터리 %u에 \"..\"이 없습니다", "directory %u has no \"..\"", n);
                else dotdot[n] = d->ino;
                prev = (int)here;
                continue;
            }
            uint32_t t = d->ino;
            const char *why = NULL, *whye = NULL;
            if (!name_ok(d) || is_dot(d, 1) || is_dot(d, 2)) { why = "이름이 잘못되었습니다"; whye = "bad name"; }
            else if (t < DFS_ROOT_INO || t > sb.inode_count) { why = "아이노드 번호가 범위 밖입니다"; whye = "inode number out of range"; }
            else if (I(t)->mode == 0) { why = "빈 아이노드를 가리킵니다"; whye = "points at a free inode"; }
            else if (S_ISDIR(I(t)->mode) && (t == DFS_ROOT_INO || parent[t])) {
                why = "디렉터리의 두 번째 이름입니다"; whye = "second name of a directory";
            }
            if (why) {
                if (problem("디렉터리 %u의 \"%.*s\" 항목: %s, 지웁니다", "directory %u entry \"%.*s\": %s; removing it",
                            n, d->name_len, d->name, ko ? why : whye)) {
                    remove_rec(c, prev, here);
                    if (prev < 0) prev = (int)here;     /* now an empty record */
                } else {
                    prev = (int)here;
                }
                continue;
            }
            if (d->type != dtype(I(t)->mode) &&
                problem("디렉터리 %u의 \"%.*s\" 항목의 종류가 틀립니다", "directory %u entry \"%.*s\" has the wrong type",
                        n, d->name_len, d->name)) {
                d->type = dtype(I(t)->mode);
                c->dirty = true;
            }
            if (S_ISDIR(I(t)->mode)) parent[t] = n;
            refs[t]++;
            prev = (int)here;
        }
    }
}

static bool dir_find(uint32_t n, const char *name, uint32_t *out)
{
    struct dfs_inode *di = I(n);
    size_t len = strlen(name);
    for (uint64_t idx = 0; idx < di->size / BS; idx++) {
        uint64_t b = bmap(di, idx);
        if (!b) continue;
        struct cblk *c = cget(b);
        for (uint32_t off = 0; off < BS;) {
            struct dfs_dirent *d = (struct dfs_dirent *)(c->d + off);
            if (d->rec_len < DFS_DIRENT_HEADER) break;
            if (d->ino && d->name_len == len && !memcmp(d->name, name, len)) { *out = d->ino; return true; }
            off += d->rec_len;
        }
    }
    return false;
}

static bool dir_add(uint32_t n, const char *name, uint32_t ino, uint8_t type)
{
    struct dfs_inode *di = I(n);
    size_t len = strlen(name);
    uint32_t need = DFS_REC_LEN(len);
    uint64_t nb = di->size / BS;
    for (uint64_t idx = 0; idx < nb; idx++) {
        uint64_t b = bmap(di, idx);
        if (!b) continue;
        struct cblk *c = cget(b);
        for (uint32_t off = 0; off < BS;) {
            struct dfs_dirent *d = (struct dfs_dirent *)(c->d + off);
            if (d->rec_len < DFS_DIRENT_HEADER) break;
            uint32_t used = d->ino ? DFS_REC_LEN(d->name_len) : 0;
            if (d->rec_len - used >= need) {
                struct dfs_dirent *e = d;
                if (used) {
                    e = (struct dfs_dirent *)(c->d + off + used);
                    e->rec_len = (uint16_t)(d->rec_len - used);
                    d->rec_len = (uint16_t)used;
                }
                e->ino = ino;
                e->name_len = (uint8_t)len;
                e->type = type;
                memcpy(e->name, name, len);
                c->dirty = true;
                return true;
            }
            off += d->rec_len;
        }
    }
    if (nb >= DFS_NDIRECT) return false;
    uint64_t b = alloc_block();
    if (!b) return false;
    struct cblk *c = cnew(b);
    struct dfs_dirent *e = (struct dfs_dirent *)c->d;
    e->ino = ino;
    e->rec_len = BS;
    e->name_len = (uint8_t)len;
    e->type = type;
    memcpy(e->name, name, len);
    di->block[nb] = (uint32_t)b;
    di->blocks += BS / 512;
    di->size += BS;
    idirty(n);
    return true;
}

static void set_dotdot(uint32_t n, uint32_t to)
{
    uint64_t b = bmap(I(n), 0);
    if (!b) return;
    struct cblk *c = cget(b);
    struct dfs_dirent *d = (struct dfs_dirent *)c->d;
    if (d->rec_len >= BS) return;
    d = (struct dfs_dirent *)(c->d + d->rec_len);
    if (!is_dot(d, 2)) return;
    d->ino = to;
    c->dirty = true;
    dotdot[n] = to;
}

/* lost+found, made if it is missing. */
static uint32_t get_lost_found(void)
{
    if (lost_found) return lost_found;
    uint32_t n;
    if (dir_find(DFS_ROOT_INO, "lost+found", &n) && n <= sb.inode_count && S_ISDIR(I(n)->mode))
        return lost_found = n;
    for (n = DFS_FIRST_INO; n <= sb.inode_count && I(n)->mode; n++) {}
    uint64_t b = n <= sb.inode_count ? alloc_block() : 0;
    if (!b) { unfixable("lost+found를 만들 자리가 없습니다", "no room to make lost+found"); return 0; }
    struct dfs_inode *di = I(n);
    memset(di, 0, sizeof *di);
    di->mode = S_IFDIR | 0700;
    di->nlink = 2;
    di->generation = 1;
    di->size = BS;
    di->blocks = BS / 512;
    di->block[0] = (uint32_t)b;
    di->atime = di->mtime = di->ctime = di->btime = (int64_t)time(NULL);
    idirty(n);
    struct cblk *c = cnew(b);
    struct dfs_dirent *d = (struct dfs_dirent *)c->d;
    d->ino = n; d->rec_len = 12; d->name_len = 1; d->type = DT_DIR; d->name[0] = '.';
    d = (struct dfs_dirent *)(c->d + 12);
    d->ino = DFS_ROOT_INO; d->rec_len = BS - 12; d->name_len = 2; d->type = DT_DIR; memcpy(d->name, "..", 2);
    if (!dir_add(DFS_ROOT_INO, "lost+found", n, DT_DIR)) {
        unfixable("루트에 lost+found를 넣을 수 없습니다", "cannot add lost+found to the root");
        free_inode(n);
        return 0;
    }
    parent[n] = DFS_ROOT_INO;
    dotdot[n] = DFS_ROOT_INO;
    refs[n] = 1;
    printf(ko ? "%s: lost+found를 만들었습니다\n" : "%s: made lost+found\n", prog);
    return lost_found = n;
}

/* Give inode n a name in lost+found. */
static bool reconnect(uint32_t n)
{
    uint32_t lf = get_lost_found();
    if (!lf) return false;
    char name[16];
    snprintf(name, sizeof name, "#%u", n);
    if (!dir_add(lf, name, n, dtype(I(n)->mode))) {
        unfixable("lost+found가 가득 찼습니다", "lost+found is full");
        return false;
    }
    refs[n]++;
    if (S_ISDIR(I(n)->mode)) {
        parent[n] = lf;
        set_dotdot(n, lf);
    }
    return true;
}

/* ---- passes 2 to 5 ---- */

static void pass2(void)
{
    if (verbose) printf(ko ? "2단계: 디렉터리\n" : "pass 2: directories\n");
    refs[DFS_ROOT_INO] = 0;
    for (uint32_t n = DFS_ROOT_INO; n <= sb.inode_count; n++)
        if (S_ISDIR(I(n)->mode)) check_dir(n);
}

static bool reachable(uint32_t n)
{
    for (uint32_t steps = 0; steps <= sb.inode_count; steps++) {
        if (n == DFS_ROOT_INO) return true;
        if (!parent[n]) return false;
        n = parent[n];
    }
    return false;                       /* a loop */
}

static void pass3(void)
{
    if (verbose) printf(ko ? "3단계: 디렉터리 트리\n" : "pass 3: the directory tree\n");
    for (uint32_t n = DFS_ROOT_INO + 1; n <= sb.inode_count; n++) {
        if (!S_ISDIR(I(n)->mode) || reachable(n)) continue;
        if (parent[n]) {
            unfixable("디렉터리 %u가 고리를 이룹니다", "directory %u is part of a loop", n);
            continue;
        }
        if (problem("디렉터리 %u가 트리에 연결되어 있지 않아 lost+found로 옮깁니다",
                    "directory %u is not connected; moving it to lost+found", n))
            reconnect(n);
    }
    for (uint32_t n = DFS_ROOT_INO; n <= sb.inode_count; n++) {
        if (!S_ISDIR(I(n)->mode)) continue;
        uint32_t want = n == DFS_ROOT_INO ? DFS_ROOT_INO : parent[n];
        if (want && dotdot[n] != want &&
            problem("디렉터리 %u의 \"..\"이 %u인데 %u여야 합니다", "directory %u: \"..\" is %u, should be %u",
                    n, dotdot[n], want))
            set_dotdot(n, want);
    }
}

static void pass4(void)
{
    if (verbose) printf(ko ? "4단계: 링크 수\n" : "pass 4: link counts\n");
    /* Files first: one may need lost+found made, which changes the root. */
    for (uint32_t n = DFS_ROOT_INO + 1; n <= sb.inode_count; n++) {
        struct dfs_inode *di = I(n);
        if (!di->mode || S_ISDIR(di->mode)) continue;
        if (refs[n] == 0) {
            if (di->nlink == 0) {
                if (problem("아이노드 %u는 이름 없이 남은 고아라서 해제합니다", "inode %u is an orphan; freeing it", n))
                    free_inode(n);
                continue;
            }
            if (!problem("아이노드 %u에 이름이 없어 lost+found로 옮깁니다", "inode %u has no name; moving it to lost+found", n) ||
                !reconnect(n))
                continue;
        }
        if (di->nlink != refs[n] &&
            problem("아이노드 %u의 링크 수가 %u인데 %u여야 합니다", "inode %u has link count %u, should be %u",
                    n, di->nlink, refs[n])) {
            di->nlink = refs[n];
            idirty(n);
        }
    }
    uint32_t *subdirs = calloc(sb.inode_count + 1, sizeof *subdirs);
    if (!subdirs) die("메모리가 부족합니다", "out of memory");
    for (uint32_t n = DFS_ROOT_INO + 1; n <= sb.inode_count; n++)
        if (S_ISDIR(I(n)->mode) && parent[n]) subdirs[parent[n]]++;
    for (uint32_t n = DFS_ROOT_INO; n <= sb.inode_count; n++) {
        struct dfs_inode *di = I(n);
        if (!S_ISDIR(di->mode) || (n != DFS_ROOT_INO && !parent[n])) continue;
        uint32_t want = 2 + subdirs[n];
        if (di->nlink != want &&
            problem("디렉터리 %u의 링크 수가 %u인데 %u여야 합니다", "directory %u has link count %u, should be %u",
                    n, di->nlink, want)) {
            di->nlink = want;
            idirty(n);
        }
    }
    free(subdirs);
}

static unsigned long compare_map(uint8_t *ondisk, const uint8_t *want, uint64_t bits)
{
    unsigned long diff = 0;
    for (uint64_t i = 0; i < bits; i++)
        if (bit_get(ondisk, i) != bit_get(want, i)) diff++;
    return diff;
}

static void pass5(uint8_t *imap, uint8_t *bmap_disk)
{
    if (verbose) printf(ko ? "5단계: 비트맵과 빈 공간 수\n" : "pass 5: bitmaps and free counts\n");
    uint64_t ibits = sb.ibitmap_blocks * DFS_BITS_PER_BLOCK, bbits = sb.bbitmap_blocks * DFS_BITS_PER_BLOCK;
    uint8_t *iwant = calloc(sb.ibitmap_blocks, BS);
    if (!iwant) die("메모리가 부족합니다", "out of memory");
    uint32_t free_inodes = 0;
    bit_set(iwant, 0);
    for (uint32_t n = DFS_ROOT_INO; n <= sb.inode_count; n++) {
        if (I(n)->mode) bit_set(iwant, n - 1);
        else free_inodes++;
    }
    for (uint64_t i = sb.inode_count; i < ibits; i++) bit_set(iwant, i);
    for (uint64_t b = 0; b < sb.data_start; b++) bit_set(seen, b);
    for (uint64_t b = sb.block_count; b < bbits; b++) bit_set(seen, b);
    uint64_t free_blocks = 0;
    for (uint64_t b = sb.data_start; b < sb.block_count; b++)
        if (!bit_get(seen, b)) free_blocks++;
    unsigned long di = compare_map(imap, iwant, ibits), db = compare_map(bmap_disk, seen, bbits);
    if (di && problem("아이노드 비트맵이 %lu곳 틀립니다", "the inode bitmap is wrong in %lu places", di))
        memcpy(imap, iwant, sb.ibitmap_blocks * BS);
    if (db && problem("블록 비트맵이 %lu곳 틀립니다", "the block bitmap is wrong in %lu places", db))
        memcpy(bmap_disk, seen, sb.bbitmap_blocks * BS);
    if ((sb.free_inodes != free_inodes || sb.free_blocks != free_blocks) &&
        problem("빈 공간 수가 틀립니다 (아이노드 %u→%u, 블록 %llu→%llu)",
                "the free counts are wrong (inodes %u→%u, blocks %llu→%llu)", sb.free_inodes, free_inodes,
                (unsigned long long)sb.free_blocks, (unsigned long long)free_blocks)) {
        sb.free_inodes = free_inodes;
        sb.free_blocks = free_blocks;
    }
    free(iwant);
}

/* ---- main ---- */

static void usage(void)
{
    if (ko)
        fprintf(stderr, "사용법: fsck.dittofs [-n] [-f] [-v] 장치\n"
                        "  DittoFS를 검사하고 고칩니다. 마운트되지 않은 상태여야 합니다.\n"
                        "  -n  고치지 않고 보고만 합니다   -v  단계마다 알립니다\n"
                        "  종료 상태: 0 문제 없음, 1 고침, 4 남은 문제 있음, 8 검사 실패\n");
    else
        fprintf(stderr, "usage: fsck.dittofs [-n] [-f] [-v] device\n"
                        "  Checks and repairs a DittoFS. It must not be mounted.\n"
                        "  -n  report only   -v  name each pass\n"
                        "  exit status: 0 clean, 1 fixed, 4 errors left, 8 the check failed\n");
    exit(8);
}

static void read_area(uint64_t start, uint64_t blocks, uint8_t *to)
{
    for (uint64_t i = 0; i < blocks; i++)
        if (dev_read(&dev, start + i, to + i * BS)) die("%llu번 블록을 읽을 수 없습니다", "cannot read block %llu",
                                                       (unsigned long long)(start + i));
}

static void write_area(uint64_t start, uint64_t blocks, const uint8_t *from)
{
    for (uint64_t i = 0; i < blocks; i++)
        if (dev_write(&dev, start + i, from + i * BS)) die("%llu번 블록을 쓸 수 없습니다", "cannot write block %llu",
                                                         (unsigned long long)(start + i));
}

static void load_super(void)
{
    static uint8_t blk[BS];
    if (dev_read(&dev, 0, blk)) die("슈퍼블록을 읽을 수 없습니다", "cannot read the superblock");
    memcpy(&sb, blk, sizeof sb);
    const char *why;
    if (!super_ok(&sb, dev.blocks, &why)) die("%s: %s", "%s: %s", dev.path, why);
}

static void reset_journal(void)
{
    static uint8_t blk[BS];
    memset(blk, 0, BS);
    if (dev_write(&dev, sb.journal_start + 1, blk)) die("저널을 쓸 수 없습니다", "cannot write the journal");
    struct dfs_jsuper *js = (struct dfs_jsuper *)blk;
    js->h.magic = DFS_JMAGIC;
    js->h.type = DFS_JT_SUPER;
    js->h.seq = 1;
    js->blocks = sb.journal_blocks;
    js->crc = crc32c(0, js, offsetof(struct dfs_jsuper, crc));
    if (dev_write(&dev, sb.journal_start, blk)) die("저널을 쓸 수 없습니다", "cannot write the journal");
}

int main(int argc, char **argv)
{
    ko = lang_is_korean();
    prog = "fsck.dittofs";
    int c;
    while ((c = getopt(argc, argv, "nfvyph")) != -1) {
        switch (c) {
        case 'n': dry = true; break;
        case 'v': verbose = true; break;
        case 'f': case 'y': case 'p': break;     /* always a full check; always fixes */
        default: usage();
        }
    }
    if (optind != argc - 1) usage();
    int r = dev_open(&dev, argv[optind], !dry);
    if (r) die("%s: 열 수 없습니다: %s", "%s: cannot open: %s", argv[optind], ko ? ko_strerror(-r) : strerror(-r));
    load_super();

    long rep = journal_replay(&dev, &sb, dry);
    if (rep == -1) die("저널을 읽거나 쓸 수 없습니다", "cannot read or write the journal");
    if (rep == -2) {
        if (problem("저널을 새로 만듭니다", "resetting the journal")) reset_journal();
    } else if (rep > 0) {
        if (dry) {
            printf(ko ? "%s: 저널에 반영되지 않은 변경(블록 %ld개)이 있습니다. -n이라서 재생하지 않았으므로 아래 결과는 재생 전 상태입니다\n"
                      : "%s: the journal holds a committed change (%ld blocks); with -n it was not replayed, so what follows is the state before it\n",
                   prog, rep);
            left++;
        } else {
            printf(ko ? "%s: 저널에서 블록 %ld개를 재생했습니다\n" : "%s: replayed %ld blocks from the journal\n", prog, rep);
            load_super();
        }
    }

    uint32_t N = sb.inode_count;
    uint8_t *imap = calloc(sb.ibitmap_blocks, BS), *bmap_disk = calloc(sb.bbitmap_blocks, BS);
    uint8_t *itable = malloc(sb.itable_blocks * BS);
    seen = calloc(sb.bbitmap_blocks, BS);
    ib_dirty = calloc(sb.itable_blocks, 1);
    refs = calloc(N + 1, sizeof *refs);
    parent = calloc(N + 1, sizeof *parent);
    dotdot = calloc(N + 1, sizeof *dotdot);
    if (!imap || !bmap_disk || !itable || !seen || !ib_dirty || !refs || !parent || !dotdot)
        die("메모리가 부족합니다", "out of memory");
    read_area(sb.ibitmap_start, sb.ibitmap_blocks, imap);
    read_area(sb.bbitmap_start, sb.bbitmap_blocks, bmap_disk);
    read_area(sb.itable_start, sb.itable_blocks, itable);
    itab = (struct dfs_inode *)itable;

    if (sb.state & DFS_STATE_ERRORS)
        printf(ko ? "%s: 커널이 이 파일 시스템에서 손상을 발견했다고 기록해 두었습니다\n"
                  : "%s: the kernel recorded damage on this file system\n", prog);

    pass1();
    pass2();
    pass3();
    pass4();
    pass5(imap, bmap_disk);

    if (sb.orphan_head && problem("고아 목록을 비웁니다", "clearing the orphan list")) sb.orphan_head = 0;
    if (!dry) {
        for (uint32_t n = DFS_ROOT_INO; n <= N; n++)
            if (ib_dirty[(n - 1) / DFS_INODES_PER_BLOCK]) I(n)->crc = inode_crc(n, I(n));
        for (uint64_t i = 0; i < sb.itable_blocks; i++)
            if (ib_dirty[i]) write_area(sb.itable_start + i, 1, itable + i * BS);
        cflush();
        if (fixed) {
            write_area(sb.ibitmap_start, sb.ibitmap_blocks, imap);
            write_area(sb.bbitmap_start, sb.bbitmap_blocks, bmap_disk);
        }
        uint32_t state = left ? DFS_STATE_ERRORS : DFS_STATE_CLEAN;
        if (fixed || sb.state != state) {
            sb.state = state;
            super_seal(&sb);
            static uint8_t blk[BS];
            memset(blk, 0, BS);
            memcpy(blk, &sb, sizeof sb);
            write_area(0, 1, blk);
        }
        if (dev_sync(&dev)) die("장치에 쓸 수 없습니다", "cannot sync the device");
    }

    uint32_t files = 0, dirs = 0;
    for (uint32_t n = DFS_ROOT_INO; n <= N; n++) {
        if (S_ISDIR(I(n)->mode)) dirs++;
        else if (I(n)->mode) files++;
    }
    uint64_t used = sb.block_count - sb.data_start - sb.free_blocks;
    if (ko)
        printf("%s: %s: 파일 %u개, 디렉터리 %u개, 데이터 블록 %llu/%llu개 사용. %s\n", prog, dev.path, files, dirs,
               (unsigned long long)used, (unsigned long long)(sb.block_count - sb.data_start),
               left ? "남은 문제가 있습니다" : fixed ? "고쳤습니다" : "문제 없습니다");
    else
        printf("%s: %s: %u files, %u directories, %llu/%llu data blocks used. %s\n", prog, dev.path, files, dirs,
               (unsigned long long)used, (unsigned long long)(sb.block_count - sb.data_start),
               left ? "errors remain" : fixed ? "fixed" : "clean");
    dev_close(&dev);
    return left ? 4 : fixed ? 1 : 0;
}

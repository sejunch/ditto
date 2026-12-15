/*
 * mkfs.dittofs: make a DittoFS file system.
 *
 *   mkfs.dittofs [-f] [-q] [-L 이름] [-N 아이노드] [-J 저널블록] [-d 디렉터리] 장치 [크기]
 *
 * The device is a block device (/dev/vda1) or a file.  A file is created
 * or grown to `크기` if one is given: a number with K, M or G, or a count
 * of 4 KiB blocks.  -d copies a directory tree in (files, directories,
 * symlinks, device nodes, hard links), owned by root, which is how the
 * Ditto disk image is made.  An existing DittoFS is kept unless -f.
 *
 * The same source builds for Ditto and for the build machine.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "dfslib.h"
#include "ko.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

#define BS DFS_BLOCK_SIZE
#define PER DFS_PTRS_PER_BLOCK

static struct dev dev;
static struct dfs_super sb;
static uint8_t *bmap_mem, *imap_mem;
static uint64_t next_free;
static uint32_t next_ino = DFS_FIRST_INO;
static bool quiet;
static int64_t now;
static uint64_t files_copied, bytes_copied;

static void io_check(int r, const char *what)
{
    if (r) die("%s: 쓰기 실패: %s", "%s: write failed: %s", what, ko ? ko_strerror(-r) : strerror(-r));
}

static void wblock(uint64_t blk, const void *data) { io_check(dev_write(&dev, blk, data), dev.path); }

static void rblock(uint64_t blk, void *data)
{
    if (dev_read(&dev, blk, data)) die("%s: 읽기 실패", "%s: read failed", dev.path);
}

static uint64_t alloc_block(void)
{
    while (next_free < sb.block_count && bit_get(bmap_mem, next_free)) next_free++;
    if (next_free >= sb.block_count) die("공간이 모자랍니다", "out of space");
    bit_set(bmap_mem, next_free);
    sb.free_blocks--;
    return next_free++;
}

static uint32_t alloc_ino(void)
{
    if (next_ino > sb.inode_count) die("아이노드가 모자랍니다 (-N으로 늘리세요)", "out of inodes (raise -N)");
    bit_set(imap_mem, next_ino - 1);
    sb.free_inodes--;
    return next_ino++;
}

static void put_inode(uint32_t n, struct dfs_inode *di)
{
    static uint8_t blk[BS];
    uint64_t b = sb.itable_start + (n - 1) / DFS_INODES_PER_BLOCK;
    rblock(b, blk);
    di->crc = inode_crc(n, di);
    memcpy(blk + ((n - 1) % DFS_INODES_PER_BLOCK) * DFS_INODE_SIZE, di, sizeof *di);
    wblock(b, blk);
}

/* Point file block idx of di at disk block blk, making indirect blocks. */
static void set_ptr(struct dfs_inode *di, uint64_t idx, uint64_t blk)
{
    if (idx < DFS_NDIRECT) { di->block[idx] = (uint32_t)blk; return; }
    idx -= DFS_NDIRECT;
    int level, root;
    if (idx < PER) { level = 1; root = DFS_IND; }
    else if ((idx -= PER) < (uint64_t)PER * PER) { level = 2; root = DFS_DIND; }
    else { idx -= (uint64_t)PER * PER; level = 3; root = DFS_TIND; }
    static uint32_t ind[PER];
    uint32_t *slot = &di->block[root];
    uint64_t holder = 0;
    for (int l = level; l > 0; l--) {
        if (!*slot) {
            uint64_t nb = alloc_block();
            static uint8_t zero[BS];
            wblock(nb, zero);
            *slot = (uint32_t)nb;
            di->blocks += BS / 512;
            if (holder) wblock(holder, ind);
        }
        holder = *slot;
        rblock(holder, ind);
        slot = &ind[(idx >> (10 * (l - 1))) & (PER - 1)];
    }
    *slot = (uint32_t)blk;
    wblock(holder, ind);
}

static void base_inode(struct dfs_inode *di, uint32_t mode, const struct stat *st)
{
    memset(di, 0, sizeof *di);
    di->mode = mode;
    di->nlink = 1;
    di->generation = 1;
    di->atime = di->mtime = di->ctime = di->btime = st ? st->st_mtime : now;
}

/* ---- directories under construction ---- */

struct mdir {
    uint8_t *data;
    size_t nblocks;
    uint32_t used;                  /* bytes used in the last block */
    uint32_t last;                  /* offset of the last record in the last block */
};

static void md_add(struct mdir *m, const char *name, uint32_t ino, uint8_t type)
{
    size_t len = strlen(name);
    if (len > DFS_NAME_MAX) die("이름이 너무 깁니다: %s", "name too long: %s", name);
    uint32_t need = DFS_REC_LEN(len);
    if (m->nblocks == 0 || m->used + need > BS) {
        if (m->nblocks) {
            struct dfs_dirent *l = (struct dfs_dirent *)(m->data + (m->nblocks - 1) * BS + m->last);
            l->rec_len = (uint16_t)(BS - m->last);
        }
        m->data = realloc(m->data, (m->nblocks + 1) * BS);
        if (!m->data) die("메모리가 부족합니다", "out of memory");
        memset(m->data + m->nblocks * BS, 0, BS);
        m->nblocks++;
        m->used = 0;
    }
    struct dfs_dirent *d = (struct dfs_dirent *)(m->data + (m->nblocks - 1) * BS + m->used);
    d->ino = ino;
    d->rec_len = (uint16_t)need;
    d->name_len = (uint8_t)len;
    d->type = type;
    memcpy(d->name, name, len);
    m->last = m->used;
    m->used += need;
}

static void md_write(struct mdir *m, struct dfs_inode *di)
{
    struct dfs_dirent *l = (struct dfs_dirent *)(m->data + (m->nblocks - 1) * BS + m->last);
    l->rec_len = (uint16_t)(BS - m->last);
    for (size_t i = 0; i < m->nblocks; i++) {
        uint64_t b = alloc_block();
        wblock(b, m->data + i * BS);
        set_ptr(di, i, b);
        di->blocks += BS / 512;
    }
    di->size = m->nblocks * BS;
    free(m->data);
}

/* ---- copying a tree in (-d) ---- */

struct hl { dev_t dev; ino_t ino; uint32_t n; };
static struct hl *links;
static size_t nlinks, caplinks;

static uint8_t dtype_of(mode_t m)
{
    if (S_ISDIR(m)) return DT_DIR;
    if (S_ISREG(m)) return DT_REG;
    if (S_ISLNK(m)) return DT_LNK;
    if (S_ISCHR(m)) return DT_CHR;
    if (S_ISBLK(m)) return DT_BLK;
    if (S_ISFIFO(m)) return DT_FIFO;
    if (S_ISSOCK(m)) return DT_SOCK;
    return DT_UNKNOWN;
}

static void copy_file(const char *path, struct dfs_inode *di, const struct stat *st)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("%s: 열 수 없습니다", "%s: cannot open", path);
    static uint8_t buf[BS];
    uint64_t idx = 0;
    for (;;) {
        ssize_t n = 0, got;
        while (n < (ssize_t)BS && (got = read(fd, buf + n, BS - (size_t)n)) > 0) n += got;
        if (n <= 0) break;
        if (n < (ssize_t)BS) memset(buf + n, 0, BS - (size_t)n);
        bool zero = true;
        for (size_t i = 0; i < BS && zero; i++) zero = buf[i] == 0;
        if (!zero) {
            uint64_t b = alloc_block();
            wblock(b, buf);
            set_ptr(di, idx, b);
            di->blocks += BS / 512;
        }
        idx++;
        if (n < (ssize_t)BS) break;
    }
    close(fd);
    di->size = (uint64_t)st->st_size;
    files_copied++;
    bytes_copied += (uint64_t)st->st_size;
}

static uint32_t copy_tree(const char *path, uint32_t self, uint32_t parent, struct dfs_inode *dino)
{
    DIR *d = opendir(path);
    if (!d) die("%s: 디렉터리를 열 수 없습니다", "%s: cannot open directory", path);
    struct mdir m = { 0 };
    md_add(&m, ".", self, DT_DIR);
    md_add(&m, "..", parent, DT_DIR);
    uint32_t subdirs = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *child;
        if (asprintf(&child, "%s/%s", path, e->d_name) < 0) die("메모리가 부족합니다", "out of memory");
        struct stat st;
        if (lstat(child, &st) < 0) die("%s: 알 수 없습니다", "%s: cannot stat", child);
        if (!S_ISDIR(st.st_mode) && st.st_nlink > 1) {
            size_t i;
            for (i = 0; i < nlinks; i++)
                if (links[i].dev == st.st_dev && links[i].ino == st.st_ino) break;
            if (i < nlinks) {
                /* Another name for a file already copied. */
                struct dfs_inode di;
                static uint8_t blk[BS];
                uint64_t b = sb.itable_start + (links[i].n - 1) / DFS_INODES_PER_BLOCK;
                rblock(b, blk);
                memcpy(&di, blk + ((links[i].n - 1) % DFS_INODES_PER_BLOCK) * DFS_INODE_SIZE, sizeof di);
                di.nlink++;
                put_inode(links[i].n, &di);
                md_add(&m, e->d_name, links[i].n, dtype_of(st.st_mode));
                free(child);
                continue;
            }
        }
        uint32_t n = alloc_ino();
        struct dfs_inode di;
        uint32_t mode = st.st_mode & (S_IFMT | 07777);
        base_inode(&di, mode, &st);
        if (S_ISDIR(st.st_mode)) {
            di.nlink = 2;
            copy_tree(child, n, self, &di);
            subdirs++;
        } else if (S_ISREG(st.st_mode)) {
            copy_file(child, &di, &st);
        } else if (S_ISLNK(st.st_mode)) {
            char target[BS];
            ssize_t len = readlink(child, target, sizeof target - 1);
            if (len <= 0) die("%s: 링크를 읽을 수 없습니다", "%s: cannot read link", child);
            if ((size_t)len < DFS_FAST_SYMLINK) {
                memcpy(di.block, target, (size_t)len);
            } else {
                static uint8_t blk[BS];
                memset(blk, 0, BS);
                memcpy(blk, target, (size_t)len);
                uint64_t b = alloc_block();
                wblock(b, blk);
                di.block[0] = (uint32_t)b;
                di.blocks = BS / 512;
            }
            di.size = (uint64_t)len;
        } else if (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode)) {
            di.rdev = ((uint64_t)major(st.st_rdev) << 8) | (minor(st.st_rdev) & 0xFF);
        }
        put_inode(n, &di);
        md_add(&m, e->d_name, n, dtype_of(st.st_mode));
        if (!S_ISDIR(st.st_mode) && st.st_nlink > 1) {
            if (nlinks == caplinks) {
                caplinks = caplinks ? caplinks * 2 : 64;
                links = realloc(links, caplinks * sizeof *links);
                if (!links) die("메모리가 부족합니다", "out of memory");
            }
            links[nlinks++] = (struct hl){ st.st_dev, st.st_ino, n };
        }
        free(child);
    }
    closedir(d);
    dino->nlink = 2 + subdirs;
    md_write(&m, dino);
    put_inode(self, dino);
    return subdirs;
}

/* ---- the file system ---- */

static uint64_t parse_size(const char *s)
{
    char *end;
    unsigned long long v = strtoull(s, &end, 10);
    if (end == s) die("크기를 알 수 없습니다: %s", "bad size: %s", s);
    switch (*end) {
    case 'k': case 'K': return v * 1024 / BS;
    case 'm': case 'M': return v * 1024 * 1024 / BS;
    case 'g': case 'G': return v * 1024 * 1024 * 1024 / BS;
    case 0: return v;
    default: die("크기를 알 수 없습니다: %s", "bad size: %s", s);
    }
}

static void usage(void)
{
    if (ko)
        fprintf(stderr, "사용법: mkfs.dittofs [-f] [-q] [-L 이름] [-N 아이노드수] [-J 저널블록수] [-d 디렉터리] 장치 [크기]\n"
                        "  장치에 DittoFS를 만듭니다. 크기: 블록 수, 또는 K/M/G가 붙은 바이트 수\n"
                        "  -f  이미 있는 DittoFS도 지웁니다   -d  디렉터리 내용을 복사해 넣습니다\n");
    else
        fprintf(stderr, "usage: mkfs.dittofs [-f] [-q] [-L label] [-N inodes] [-J journal-blocks] [-d dir] device [size]\n"
                        "  Makes a DittoFS. size: 4 KiB blocks, or bytes with K/M/G\n"
                        "  -f  overwrite an existing DittoFS   -d  copy a directory tree in\n");
    exit(1);
}

int main(int argc, char **argv)
{
    ko = lang_is_korean();
    prog = "mkfs.dittofs";
    const char *label = "", *srcdir = NULL;
    uint64_t want_inodes = 0, want_journal = 0;
    bool force = false;
    int c;
    while ((c = getopt(argc, argv, "fqL:N:J:d:h")) != -1) {
        switch (c) {
        case 'f': force = true; break;
        case 'q': quiet = true; break;
        case 'L': label = optarg; break;
        case 'N': want_inodes = strtoull(optarg, NULL, 10); break;
        case 'J': want_journal = strtoull(optarg, NULL, 10); break;
        case 'd': srcdir = optarg; break;
        default: usage();
        }
    }
    if (optind >= argc || argc - optind > 2) usage();
    const char *path = argv[optind];
    uint64_t want_blocks = optind + 1 < argc ? parse_size(argv[optind + 1]) : 0;
    now = (int64_t)time(NULL);

    struct stat st;
    if (want_blocks && (stat(path, &st) < 0 || S_ISREG(st.st_mode))) {
        int fd = open(path, O_RDWR | O_CREAT, 0644);
        if (fd < 0 || ftruncate(fd, (off_t)(want_blocks * BS)) < 0)
            die("%s: 만들 수 없습니다", "%s: cannot create", path);
        close(fd);
    }
    int r = dev_open(&dev, path, true);
    if (r) die("%s: 열 수 없습니다: %s", "%s: cannot open: %s", path, ko ? ko_strerror(-r) : strerror(-r));
    uint64_t B = want_blocks && want_blocks < dev.blocks ? want_blocks : dev.blocks;
    if (B > DFS_MAX_BLOCKS) B = DFS_MAX_BLOCKS;

    static uint8_t blk[BS];
    rblock(0, blk);
    if (!force && memcmp(blk, DFS_MAGIC, 8) == 0)
        die("%s에 이미 DittoFS가 있습니다. 지우고 새로 만들려면 -f를 붙이세요",
            "%s already holds a DittoFS; use -f to overwrite it", path);

    /* The layout. */
    uint64_t J = want_journal ? want_journal : B / 64;
    if (!want_journal) {
        if (J < 256) J = 256;
        if (J > 8192) J = 8192;
        if (J > B / 4) J = B / 4;
    }
    uint64_t N = want_inodes ? want_inodes : B / 4;
    if (N < 64) N = 64;
    if (N > 0xFFFFFF00ull) N = 0xFFFFFF00ull;
    N = (N + DFS_INODES_PER_BLOCK - 1) / DFS_INODES_PER_BLOCK * DFS_INODES_PER_BLOCK;
    uint64_t ib = (N + DFS_BITS_PER_BLOCK - 1) / DFS_BITS_PER_BLOCK;
    uint64_t bb = (B + DFS_BITS_PER_BLOCK - 1) / DFS_BITS_PER_BLOCK;
    uint64_t it = N / DFS_INODES_PER_BLOCK;
    uint64_t data = 1 + J + ib + bb + it;
    if (J < 64) die("너무 작습니다 (저널에 최소 64블록 필요)", "too small (the journal needs 64 blocks)");
    if (data + 16 > B)
        die("너무 작습니다: %llu블록 중 %llu블록이 관리 영역입니다", "too small: %llu of %llu blocks are metadata",
            (unsigned long long)B, (unsigned long long)data);

    memset(&sb, 0, sizeof sb);
    memcpy(sb.magic, DFS_MAGIC, 8);
    sb.version = DFS_VERSION;
    sb.block_size = BS;
    sb.block_count = B;
    sb.inode_count = (uint32_t)N;
    sb.free_inodes = (uint32_t)N;
    sb.free_blocks = B;
    sb.journal_start = 1;
    sb.journal_blocks = J;
    sb.ibitmap_start = 1 + J;
    sb.ibitmap_blocks = ib;
    sb.bbitmap_start = sb.ibitmap_start + ib;
    sb.bbitmap_blocks = bb;
    sb.itable_start = sb.bbitmap_start + bb;
    sb.itable_blocks = it;
    sb.data_start = data;
    sb.root_ino = DFS_ROOT_INO;
    sb.state = DFS_STATE_CLEAN;
    sb.mkfs_time = sb.write_time = now;
    snprintf(sb.label, sizeof sb.label, "%s", label);
    snprintf(sb.creator, sizeof sb.creator, "mkfs.dittofs %d", DFS_VERSION);
    int ufd = open("/dev/urandom", O_RDONLY);
    if (ufd < 0 || read(ufd, sb.uuid, sizeof sb.uuid) != (ssize_t)sizeof sb.uuid) {
        for (size_t i = 0; i < sizeof sb.uuid; i++) sb.uuid[i] = (uint8_t)(now >> (i % 8 * 8)) ^ (uint8_t)(i * 37);
    }
    if (ufd >= 0) close(ufd);
    sb.uuid[6] = (sb.uuid[6] & 0x0F) | 0x40;
    sb.uuid[8] = (sb.uuid[8] & 0x3F) | 0x80;

    bmap_mem = calloc(bb, BS);
    imap_mem = calloc(ib, BS);
    if (!bmap_mem || !imap_mem) die("메모리가 부족합니다", "out of memory");
    for (uint64_t i = 0; i < data; i++) bit_set(bmap_mem, i);
    for (uint64_t i = B; i < bb * DFS_BITS_PER_BLOCK; i++) bit_set(bmap_mem, i);
    for (uint64_t i = N; i < ib * DFS_BITS_PER_BLOCK; i++) bit_set(imap_mem, i);
    sb.free_blocks = B - data;
    next_free = data;
    bit_set(imap_mem, 0);                   /* inode 1: reserved */
    bit_set(imap_mem, DFS_ROOT_INO - 1);
    sb.free_inodes -= 2;

    /* Zero the metadata areas; the journal superblock opens the journal. */
    memset(blk, 0, BS);
    for (uint64_t i = 1; i < data; i++) wblock(i, blk);
    struct dfs_jsuper *js = (struct dfs_jsuper *)blk;
    js->h.magic = DFS_JMAGIC;
    js->h.type = DFS_JT_SUPER;
    js->h.seq = 1;
    js->blocks = J;
    js->crc = crc32c(0, js, offsetof(struct dfs_jsuper, crc));
    wblock(sb.journal_start, blk);

    /* The root, with lost+found for fsck.dittofs. */
    struct dfs_inode root;
    base_inode(&root, S_IFDIR | 0755, NULL);
    uint32_t lf = alloc_ino();
    struct dfs_inode lfi;
    base_inode(&lfi, S_IFDIR | 0700, NULL);
    lfi.nlink = 2;
    struct mdir lm = { 0 };
    md_add(&lm, ".", lf, DT_DIR);
    md_add(&lm, "..", DFS_ROOT_INO, DT_DIR);
    md_write(&lm, &lfi);
    put_inode(lf, &lfi);

    if (srcdir) {
        /* Copy the tree, then add lost+found to the root's records: the
         * root directory is rebuilt here with it included. */
        struct stat rs;
        if (stat(srcdir, &rs) < 0 || !S_ISDIR(rs.st_mode))
            die("%s: 디렉터리가 아닙니다", "%s: not a directory", srcdir);
        copy_tree(srcdir, DFS_ROOT_INO, DFS_ROOT_INO, &root);
        /* copy_tree wrote the root without lost+found; add it. */
        static uint8_t dblk[BS];
        uint64_t nb = root.size / BS;
        uint32_t lastb = root.block[0];
        if (nb <= DFS_NDIRECT) lastb = root.block[nb - 1];
        else die("루트 디렉터리가 너무 큽니다", "root directory too large");
        rblock(lastb, dblk);
        uint32_t off = 0;
        struct dfs_dirent *d = NULL;
        while (off < BS) {
            d = (struct dfs_dirent *)(dblk + off);
            if (off + d->rec_len >= BS) break;
            off += d->rec_len;
        }
        uint32_t used = DFS_REC_LEN(d->name_len);
        uint32_t need = DFS_REC_LEN(strlen("lost+found"));
        if (d->rec_len - used >= need) {
            struct dfs_dirent *n = (struct dfs_dirent *)(dblk + off + used);
            n->ino = lf;
            n->rec_len = (uint16_t)(d->rec_len - used);
            n->name_len = 10;
            n->type = DT_DIR;
            memcpy(n->name, "lost+found", 10);
            d->rec_len = (uint16_t)used;
            wblock(lastb, dblk);
        } else {
            memset(dblk, 0, BS);
            struct dfs_dirent *n = (struct dfs_dirent *)dblk;
            n->ino = lf;
            n->rec_len = BS;
            n->name_len = 10;
            n->type = DT_DIR;
            memcpy(n->name, "lost+found", 10);
            uint64_t b = alloc_block();
            wblock(b, dblk);
            set_ptr(&root, nb, b);
            root.blocks += BS / 512;
            root.size += BS;
        }
        root.nlink++;
        root.atime = root.mtime = root.ctime = root.btime = now;
    } else {
        struct mdir rm = { 0 };
        md_add(&rm, ".", DFS_ROOT_INO, DT_DIR);
        md_add(&rm, "..", DFS_ROOT_INO, DT_DIR);
        md_add(&rm, "lost+found", lf, DT_DIR);
        root.nlink = 3;
        md_write(&rm, &root);
    }
    put_inode(DFS_ROOT_INO, &root);

    for (uint64_t i = 0; i < ib; i++) wblock(sb.ibitmap_start + i, imap_mem + i * BS);
    for (uint64_t i = 0; i < bb; i++) wblock(sb.bbitmap_start + i, bmap_mem + i * BS);
    super_seal(&sb);
    memset(blk, 0, BS);
    memcpy(blk, &sb, sizeof sb);
    wblock(0, blk);
    io_check(dev_sync(&dev), path);

    if (!quiet) {
        double mib = (double)B * BS / (1024.0 * 1024.0);
        if (ko) {
            printf("%s: DittoFS를 만들었습니다 (%.1f MiB, %llu블록, 아이노드 %llu개, 저널 %llu블록)\n",
                   path, mib, (unsigned long long)B, (unsigned long long)N, (unsigned long long)J);
            if (srcdir) printf("  %s에서 파일 %llu개, %llu바이트를 넣었습니다\n", srcdir,
                               (unsigned long long)files_copied, (unsigned long long)bytes_copied);
        } else {
            printf("%s: made a DittoFS (%.1f MiB, %llu blocks, %llu inodes, %llu-block journal)\n",
                   path, mib, (unsigned long long)B, (unsigned long long)N, (unsigned long long)J);
            if (srcdir) printf("  copied %llu files, %llu bytes from %s\n",
                               (unsigned long long)files_copied, (unsigned long long)bytes_copied, srcdir);
        }
    }
    dev_close(&dev);
    return 0;
}

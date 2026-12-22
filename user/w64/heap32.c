/*
 * heap32.c: memory below 4 GiB for 32-bit programs (pe32.c).
 *
 * Every block a 32-bit program gets from a heap (HeapAlloc, LocalAlloc,
 * GlobalAlloc, the C runtime's malloc and new) has to have a 32-bit
 * address, which winrun's own malloc does not give.  So this is a
 * separate allocator over regions mapped below 4 GiB: blocks with a
 * 16-byte header (their size, the size of the block before them, whether
 * each is in use), payloads 16-byte aligned, free blocks merged with free
 * neighbours and kept in lists by size class.  Large blocks (1 MiB and
 * up) get a region of their own, unmapped on free.
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

#include "w64.h"

struct blk {
    uint32_t size;          /* the whole block, header included; low bits: flags */
    uint32_t prev;          /* the size of the block before it (0: the region's first) */
    uint32_t next_free;     /* in a free list (payload space otherwise) */
    uint32_t prev_free;
};
#define USED   1u
#define HUGE   2u           /* a region of its own */
#define FLAGS  15u
#define HDR    16u
#define MINBLK 32u
#define REGION (16u << 20)
#define BIG    (1u << 20)
#define NBINS  32

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t bins[NBINS];        /* first free block of each class, as an address */
static uint8_t *top;                /* the untouched rest of the newest region */
static uint32_t top_left;

static inline struct blk *B(uint32_t a) { return (struct blk *)(uintptr_t)a; }
static inline uint32_t A(const void *p) { return (uint32_t)(uintptr_t)p; }
static inline uint32_t bsize(const struct blk *b) { return b->size & ~FLAGS; }

static int bin_of(uint32_t n)
{
    int c = 0;
    for (n >>= 5; n && c < NBINS - 1; n >>= 1) c++;
    return c;
}

static void unlink_free(struct blk *b)
{
    if (b->prev_free) B(b->prev_free)->next_free = b->next_free;
    else bins[bin_of(bsize(b))] = b->next_free;
    if (b->next_free) B(b->next_free)->prev_free = b->prev_free;
}

static void link_free(struct blk *b)
{
    int c = bin_of(bsize(b));
    b->size &= ~USED;
    b->prev_free = 0;
    b->next_free = bins[c];
    if (bins[c]) B(bins[c])->prev_free = A(b);
    bins[c] = A(b);
}

/* The block after b; regions end with a zero-size block marked in use. */
static inline struct blk *after(struct blk *b) { return B(A(b) + bsize(b)); }

static void *map32(uint32_t n)
{
    for (uintptr_t a = 0x30000000; a + n < 0xf0000000u; a += 0x01000000) {
        void *p = mmap((void *)a, n, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS |
                       MAP_FIXED_NOREPLACE, -1, 0);
        if (p != MAP_FAILED && (uintptr_t)p == a) return p;
        if (p != MAP_FAILED) munmap(p, n);
    }
    return NULL;
}

/* A block of exactly n bytes from the region's untouched rest. */
static struct blk *from_top(uint32_t n)
{
    if (top_left < n + HDR) {
        uint8_t *r = map32(REGION);
        if (!r) return NULL;
        top = r;
        top_left = REGION - HDR;                /* room for the end marker */
        B(A(top))->prev = 0;
    }
    struct blk *b = (struct blk *)top;
    b->size = n | USED;
    top += n;
    top_left -= n;
    struct blk *end = (struct blk *)top;        /* the end marker, moved along */
    end->size = USED;
    end->prev = n;
    return b;
}

static void *alloc_locked(uint32_t need)
{
    for (int c = bin_of(need); c < NBINS; c++)
        for (uint32_t a = bins[c]; a; a = B(a)->next_free) {
            struct blk *b = B(a);
            uint32_t s = bsize(b);
            if (s < need) continue;
            unlink_free(b);
            if (s - need >= MINBLK) {           /* split: the rest stays free */
                b->size = need;
                struct blk *rest = after(b);
                rest->size = s - need;
                rest->prev = need;
                after(rest)->prev = s - need;
                link_free(rest);
            }
            b->size |= USED;
            return (uint8_t *)b + HDR;
        }
    struct blk *b = from_top(need);
    return b ? (uint8_t *)b + HDR : NULL;
}

void *h32_alloc(size_t n, int zero)
{
    if (n > 0x7fff0000u) return NULL;
    if (n >= BIG) {
        uint32_t m = (uint32_t)((n + HDR + 0xffff) & ~0xffffu);
        struct blk *b = map32(m);
        if (!b) return NULL;
        b->size = m | USED | HUGE;
        b->prev = 0;
        return (uint8_t *)b + HDR;              /* fresh pages: already zero */
    }
    uint32_t need = (uint32_t)((n + HDR + 15) & ~15u);
    if (need < MINBLK) need = MINBLK;
    pthread_mutex_lock(&lock);
    void *p = alloc_locked(need);
    pthread_mutex_unlock(&lock);
    if (p && zero) memset(p, 0, need - HDR);
    return p;
}

static struct blk *hdr(void *p) { return (struct blk *)((uint8_t *)p - HDR); }

int h32_owns(const void *p)
{
    return p && (uintptr_t)p < 0x100000000ull;
}

size_t h32_size(void *p)
{
    return p ? bsize(hdr(p)) - HDR : 0;
}

void h32_free(void *p)
{
    if (!p) return;
    struct blk *b = hdr(p);
    if (b->size & HUGE) {
        munmap(b, bsize(b));
        return;
    }
    pthread_mutex_lock(&lock);
    uint32_t s = bsize(b);
    struct blk *n = after(b);
    if (!(n->size & USED)) {                    /* merge with the next */
        unlink_free(n);
        s += bsize(n);
    }
    if (b->prev) {
        struct blk *pb = B(A(b) - b->prev);
        if (!(pb->size & USED)) {               /* and with the one before */
            unlink_free(pb);
            s += bsize(pb);
            b = pb;
        }
    }
    b->size = s;
    after(b)->prev = s;
    link_free(b);
    pthread_mutex_unlock(&lock);
}

void *h32_realloc(void *p, size_t n)
{
    if (!p) return h32_alloc(n, 0);
    size_t old = h32_size(p);
    if (n <= old && !(hdr(p)->size & HUGE)) return p;
    void *q = h32_alloc(n, 0);
    if (!q) return NULL;
    memcpy(q, p, old < n ? old : n);
    h32_free(p);
    return q;
}

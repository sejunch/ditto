/*
 * linux/slab.h: kmalloc and object caches.
 *
 * kmalloc is Ditto's heap (size classes to 2 KiB, then whole pages, up to
 * 4 MiB); kvmalloc falls back to vmalloc above that.  A kmem_cache keeps
 * the objects freed to it and hands them out again; objects come from
 * kmalloc, with the cache's alignment.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_SLAB_H
#define _LKPI_LINUX_SLAB_H
#include <linux/types.h>
#include <linux/gfp.h>
#include <linux/overflow.h>
#include <linux/string.h>

#define KMALLOC_MAX_SIZE   (4UL << 20)
#define KMALLOC_MAX_CACHE_SIZE 2048
#define ARCH_KMALLOC_MINALIGN 16
#define ARCH_SLAB_MINALIGN 16
#define ZERO_SIZE_PTR ((void *)16)
#define ZERO_OR_NULL_PTR(x) ((unsigned long)(x) <= (unsigned long)ZERO_SIZE_PTR)

#define SLAB_HWCACHE_ALIGN    0x00002000u
#define SLAB_CACHE_DMA        0x00004000u
#define SLAB_CACHE_DMA32      0x00008000u
#define SLAB_PANIC            0x00040000u
#define SLAB_TYPESAFE_BY_RCU  0x00080000u
#define SLAB_RECLAIM_ACCOUNT  0x00020000u
#define SLAB_ACCOUNT          0x04000000u
#define SLAB_POISON           0x00000800u
#define SLAB_RED_ZONE         0x00000400u
#define SLAB_NO_MERGE         0x01000000u
#define SLAB_MEM_SPREAD       0
#define SLAB_NOLEAKTRACE      0

void *lkpi_kmalloc(size_t size, gfp_t gfp);
void *lkpi_krealloc(const void *p, size_t size, gfp_t gfp);
void lkpi_kfree(const void *p);
void lkpi_kfree_sensitive(const void *p);
size_t lkpi_ksize(const void *p);
void *lkpi_kvmalloc(size_t size, gfp_t gfp);
void lkpi_kvfree(const void *p);
void *lkpi_kvrealloc(const void *p, size_t oldsize, size_t newsize, gfp_t gfp);

static inline void *kmalloc(size_t size, gfp_t gfp) { return lkpi_kmalloc(size, gfp); }
static inline void *kzalloc(size_t size, gfp_t gfp) { return lkpi_kmalloc(size, gfp | __GFP_ZERO); }
static inline void *kmalloc_node(size_t size, gfp_t gfp, int node) { (void)node; return lkpi_kmalloc(size, gfp); }
static inline void *kzalloc_node(size_t size, gfp_t gfp, int node) { (void)node; return lkpi_kmalloc(size, gfp | __GFP_ZERO); }
static inline void *kmalloc_array(size_t n, size_t size, gfp_t gfp)
{ size_t b; if (check_mul_overflow(n, size, &b)) return NULL; return lkpi_kmalloc(b, gfp); }
static inline void *kcalloc(size_t n, size_t size, gfp_t gfp) { return kmalloc_array(n, size, gfp | __GFP_ZERO); }
static inline void *kmalloc_array_node(size_t n, size_t size, gfp_t gfp, int node) { (void)node; return kmalloc_array(n, size, gfp); }
static inline void *kcalloc_node(size_t n, size_t size, gfp_t gfp, int node) { (void)node; return kcalloc(n, size, gfp); }
static inline void *krealloc(const void *p, size_t size, gfp_t gfp) { return lkpi_krealloc(p, size, gfp); }
static inline void *krealloc_array(void *p, size_t n, size_t size, gfp_t gfp)
{ size_t b; if (check_mul_overflow(n, size, &b)) return NULL; return lkpi_krealloc(p, b, gfp); }
static inline void kfree(const void *p) { lkpi_kfree(p); }
static inline void kfree_sensitive(const void *p) { lkpi_kfree_sensitive(p); }
#define kzfree(p) kfree_sensitive(p)
static inline size_t ksize(const void *p) { return lkpi_ksize(p); }
static inline size_t kmalloc_size_roundup(size_t size) { return size; }
static inline void *kvmalloc(size_t size, gfp_t gfp) { return lkpi_kvmalloc(size, gfp); }
static inline void *kvzalloc(size_t size, gfp_t gfp) { return lkpi_kvmalloc(size, gfp | __GFP_ZERO); }
static inline void *kvmalloc_node(size_t size, gfp_t gfp, int node) { (void)node; return lkpi_kvmalloc(size, gfp); }
static inline void *kvzalloc_node(size_t size, gfp_t gfp, int node) { (void)node; return lkpi_kvmalloc(size, gfp | __GFP_ZERO); }
static inline void *kvmalloc_array(size_t n, size_t size, gfp_t gfp)
{ size_t b; if (check_mul_overflow(n, size, &b)) return NULL; return lkpi_kvmalloc(b, gfp); }
static inline void *kvcalloc(size_t n, size_t size, gfp_t gfp) { return kvmalloc_array(n, size, gfp | __GFP_ZERO); }
static inline void *kvrealloc(const void *p, size_t oldsize, size_t newsize, gfp_t gfp) { return lkpi_kvrealloc(p, oldsize, newsize, gfp); }
static inline void kvfree(const void *p) { lkpi_kvfree(p); }
static inline void kvfree_sensitive(const void *p, size_t len) { if (p) memzero_explicit((void *)p, len); lkpi_kvfree(p); }

struct kmem_cache;
struct kmem_cache_args { unsigned int align; unsigned int useroffset, usersize; unsigned int freeptr_offset;
                         bool use_freeptr_offset; void (*ctor)(void *); };
struct kmem_cache *lkpi_kmem_cache_create(const char *name, unsigned int size, unsigned int align,
                                          slab_flags_t flags, void (*ctor)(void *));
void *lkpi_kmem_cache_alloc(struct kmem_cache *c, gfp_t gfp);
void lkpi_kmem_cache_free(struct kmem_cache *c, void *obj);
void lkpi_kmem_cache_destroy(struct kmem_cache *c);
int lkpi_kmem_cache_shrink(struct kmem_cache *c);
unsigned int lkpi_kmem_cache_size(struct kmem_cache *c);

static inline struct kmem_cache *kmem_cache_create(const char *name, unsigned int size, unsigned int align,
                                                   slab_flags_t flags, void (*ctor)(void *))
{ return lkpi_kmem_cache_create(name, size, align, flags, ctor); }
static inline struct kmem_cache *kmem_cache_create_usercopy(const char *name, unsigned int size, unsigned int align,
        slab_flags_t flags, unsigned int useroffset, unsigned int usersize, void (*ctor)(void *))
{ (void)useroffset; (void)usersize; return lkpi_kmem_cache_create(name, size, align, flags, ctor); }
#define KMEM_CACHE(__struct, __flags) \
        kmem_cache_create(#__struct, sizeof(struct __struct), __alignof__(struct __struct), (__flags), NULL)
#define KMEM_CACHE_USERCOPY(__struct, __flags, __field) KMEM_CACHE(__struct, __flags)
static inline void *kmem_cache_alloc(struct kmem_cache *c, gfp_t gfp) { return lkpi_kmem_cache_alloc(c, gfp); }
static inline void *kmem_cache_zalloc(struct kmem_cache *c, gfp_t gfp) { return lkpi_kmem_cache_alloc(c, gfp | __GFP_ZERO); }
static inline void *kmem_cache_alloc_node(struct kmem_cache *c, gfp_t gfp, int node) { (void)node; return lkpi_kmem_cache_alloc(c, gfp); }
static inline void kmem_cache_free(struct kmem_cache *c, void *obj) { lkpi_kmem_cache_free(c, obj); }
static inline void kmem_cache_destroy(struct kmem_cache *c) { lkpi_kmem_cache_destroy(c); }
static inline int kmem_cache_shrink(struct kmem_cache *c) { return lkpi_kmem_cache_shrink(c); }
static inline unsigned int kmem_cache_size(struct kmem_cache *c) { return lkpi_kmem_cache_size(c); }
#endif

/* slab.h: kernel heap.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_SLAB_H
#define KERNEL_SLAB_H

#include <kernel/types.h>

void slab_init(void);
void *kmalloc(size_t size);
void *kzalloc(size_t size);
void *krealloc(void *p, size_t size);
void kfree(void *p);
size_t ksize(const void *p);    /* usable size of an allocation */
char *kstrdup(const char *s);

struct slab_stats { const char *name; size_t obj_size, in_use, slabs; };
int slab_get_stats(struct slab_stats *out, int max);

#endif

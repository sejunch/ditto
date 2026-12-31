/* linux/shrinker.h: shrinkers (6.12's shrinker_alloc).  Ditto never reclaims memory under pressure, so a registered shrinker is kept but never called
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_SHRINKER_H
#define _LKPI_LINUX_SHRINKER_H
#include <linux/types.h>
#include <linux/slab.h>
struct shrink_control { gfp_t gfp_mask; int nid; unsigned long nr_to_scan; unsigned long nr_scanned; };
#define SHRINK_STOP (~0UL)
#define SHRINK_EMPTY (~0UL - 1)
#define SHRINKER_NUMA_AWARE (1 << 2)
#define SHRINKER_MEMCG_AWARE (1 << 3)
#define DEFAULT_SEEKS 2
struct shrinker {
    unsigned long (*count_objects)(struct shrinker *, struct shrink_control *);
    unsigned long (*scan_objects)(struct shrinker *, struct shrink_control *);
    long batch;
    int seeks;
    unsigned flags;
    void *private_data;
};
static inline struct shrinker *shrinker_alloc(unsigned int flags, const char *fmt, ...)
{
    (void)fmt;
    struct shrinker *s = kzalloc(sizeof *s, GFP_KERNEL);
    if (s) { s->flags = flags; s->seeks = DEFAULT_SEEKS; }
    return s;
}
static inline void shrinker_register(struct shrinker *s) { (void)s; }
static inline void shrinker_free(struct shrinker *s) { kfree(s); }
#endif

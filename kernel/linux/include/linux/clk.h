/* linux/clk.h: SoC clocks: none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_CLK_H
#define _LKPI_LINUX_CLK_H
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/err.h>
struct clk;
struct device;
struct clk_bulk_data { const char *id; struct clk *clk; };
static inline struct clk *clk_get(struct device *d, const char *id) { (void)d; (void)id; return ERR_PTR(-ENOENT); }
static inline struct clk *devm_clk_get(struct device *d, const char *id) { (void)d; (void)id; return ERR_PTR(-ENOENT); }
static inline void clk_put(struct clk *c) { (void)c; }
static inline int clk_prepare_enable(struct clk *c) { (void)c; return -ENOENT; }
static inline void clk_disable_unprepare(struct clk *c) { (void)c; }
static inline int clk_enable(struct clk *c) { (void)c; return -ENOENT; }
static inline void clk_disable(struct clk *c) { (void)c; }
static inline int clk_prepare(struct clk *c) { (void)c; return -ENOENT; }
static inline void clk_unprepare(struct clk *c) { (void)c; }
static inline unsigned long clk_get_rate(struct clk *c) { (void)c; return 0; }
static inline int clk_set_rate(struct clk *c, unsigned long r) { (void)c; (void)r; return -ENOENT; }
static inline long clk_round_rate(struct clk *c, unsigned long r) { (void)c; (void)r; return -ENOENT; }
static inline int clk_set_parent(struct clk *c, struct clk *p) { (void)c; (void)p; return -ENOENT; }
static inline struct clk *clk_get_parent(struct clk *c) { (void)c; return NULL; }
static inline bool clk_is_match(const struct clk *a, const struct clk *b) { return a == b; }
static inline int devm_clk_bulk_get_all(struct device *d, struct clk_bulk_data **c) { (void)d; (void)c; return -ENOENT; }
static inline int clk_bulk_prepare_enable(int n, const struct clk_bulk_data *c) { (void)n; (void)c; return -ENOENT; }
static inline void clk_bulk_disable_unprepare(int n, const struct clk_bulk_data *c) { (void)n; (void)c; }
#endif

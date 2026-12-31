/* linux/reset.h: SoC reset controllers: none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_RESET_H
#define _LKPI_LINUX_RESET_H
#include <linux/types.h>
#include <linux/err.h>
struct reset_control;
struct device;
static inline struct reset_control *devm_reset_control_get(struct device *d, const char *id) { (void)d; (void)id; return ERR_PTR(-ENOENT); }
static inline struct reset_control *devm_reset_control_get_exclusive(struct device *d, const char *id) { (void)d; (void)id; return ERR_PTR(-ENOENT); }
static inline struct reset_control *devm_reset_control_get_optional_exclusive(struct device *d, const char *id) { (void)d; (void)id; return NULL; }
static inline struct reset_control *devm_reset_control_array_get_exclusive(struct device *d) { (void)d; return ERR_PTR(-ENOENT); }
static inline int reset_control_assert(struct reset_control *r) { (void)r; return 0; }
static inline int reset_control_deassert(struct reset_control *r) { (void)r; return 0; }
static inline int reset_control_reset(struct reset_control *r) { (void)r; return 0; }
static inline void reset_control_put(struct reset_control *r) { (void)r; }
#endif

/* linux/clk-provider.h: clock providers: none
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_CLK_PROVIDER_H
#define _LKPI_LINUX_CLK_PROVIDER_H
#include <linux/clk.h>
struct clk_hw;
static inline const char *__clk_get_name(const struct clk *c) { (void)c; return NULL; }
static inline struct clk_hw *__clk_get_hw(struct clk *c) { (void)c; return NULL; }
#endif

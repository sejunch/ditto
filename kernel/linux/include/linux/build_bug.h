/*
 * linux/build_bug.h: compile-time checks.  Like Linux's, BUILD_BUG_ON
 * accepts any expression the optimiser can fold, not only constant
 * expressions, so it is a statement (in a function).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_BUILD_BUG_H
#define _LKPI_LINUX_BUILD_BUG_H
#define BUILD_BUG_ON_ZERO(e) ((int)(sizeof(struct { int:(-!!(e)); })))
#define __lkpi_compiletime_assert(cond, msg, line) do {                        \
        extern void __lkpi_build_bug_##line(void) __attribute__((error(msg))); \
        if (!(cond)) __lkpi_build_bug_##line();                                 \
    } while (0)
#define __lkpi_compiletime_assert2(cond, msg, line) __lkpi_compiletime_assert(cond, msg, line)
#define compiletime_assert(cond, msg) __lkpi_compiletime_assert2(cond, msg, __LINE__)
#define BUILD_BUG_ON_MSG(cond, msg) compiletime_assert(!(cond), msg)
#define BUILD_BUG_ON(cond) BUILD_BUG_ON_MSG(cond, "BUILD_BUG_ON failed: " #cond)
#define BUILD_BUG() BUILD_BUG_ON_MSG(1, "BUILD_BUG failed")
#define BUILD_BUG_ON_NOT_POWER_OF_2(n) BUILD_BUG_ON((n) == 0 || (((n) & ((n) - 1)) != 0))
#ifndef static_assert
#define static_assert(expr, ...) _Static_assert(expr, #expr)
#endif
#endif

/* linux/console.h: the console lock: nothing to lock out (Ditto's console is its own), so these do nothing
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_CONSOLE_H
#define _LKPI_LINUX_CONSOLE_H
static inline void console_lock(void) {}
static inline int console_trylock(void) { return 1; }
static inline void console_unlock(void) {}
#endif

/* linux/pm_runtime.h: runtime power management: none.  Devices stay powered (active); every call succeeds without doing anything, and pm_runtime_enabled is false
 * SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_PM_RUNTIME_H
#define _LKPI_LINUX_PM_RUNTIME_H
#include <linux/device.h>
#include <linux/pm.h>
static inline int pm_runtime_get(struct device *d) { (void)d; return 1; }
static inline int pm_runtime_get_sync(struct device *d) { (void)d; return 1; }
static inline int pm_runtime_resume_and_get(struct device *d) { (void)d; return 0; }
static inline int pm_runtime_get_noresume(struct device *d) { (void)d; return 0; }
static inline int pm_runtime_put(struct device *d) { (void)d; return 0; }
static inline int pm_runtime_put_sync(struct device *d) { (void)d; return 0; }
static inline int pm_runtime_put_noidle(struct device *d) { (void)d; return 0; }
static inline int pm_runtime_put_autosuspend(struct device *d) { (void)d; return 0; }
static inline int pm_runtime_put_sync_suspend(struct device *d) { (void)d; return 0; }
static inline void pm_runtime_mark_last_busy(struct device *d) { (void)d; }
static inline void pm_runtime_allow(struct device *d) { (void)d; }
static inline void pm_runtime_forbid(struct device *d) { (void)d; }
static inline void pm_runtime_enable(struct device *d) { (void)d; }
static inline void pm_runtime_disable(struct device *d) { (void)d; }
static inline int pm_runtime_set_active(struct device *d) { (void)d; return 0; }
static inline void pm_runtime_set_suspended(struct device *d) { (void)d; }
static inline bool pm_runtime_enabled(struct device *d) { (void)d; return false; }
static inline bool pm_runtime_suspended(struct device *d) { (void)d; return false; }
static inline bool pm_runtime_active(struct device *d) { (void)d; return true; }
static inline int pm_runtime_idle(struct device *d) { (void)d; return 0; }
static inline void pm_runtime_use_autosuspend(struct device *d) { (void)d; }
static inline void pm_runtime_dont_use_autosuspend(struct device *d) { (void)d; }
static inline void pm_runtime_set_autosuspend_delay(struct device *d, int delay) { (void)d; (void)delay; }
static inline void pm_runtime_get_noresume_lkpi(struct device *d) { (void)d; }
static inline int pm_runtime_barrier(struct device *d) { (void)d; return 0; }
static inline void pm_suspend_ignore_children(struct device *d, bool on) { (void)d; (void)on; }
#endif

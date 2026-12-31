/* linux/pm.h: power management callbacks, as drivers declare them.  The
 * linuxkpi never suspends a device yet.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_PM_H
#define _LKPI_LINUX_PM_H
#include <linux/types.h>

struct device;
typedef struct pm_message { int event; } pm_message_t;
#define PM_EVENT_ON      0x0000
#define PM_EVENT_FREEZE  0x0001
#define PM_EVENT_SUSPEND 0x0002
#define PM_EVENT_HIBERNATE 0x0004
#define PM_EVENT_QUIESCE 0x0008
#define PM_EVENT_RESUME  0x0010
#define PMSG_ON       ((struct pm_message){ .event = PM_EVENT_ON })
#define PMSG_FREEZE   ((struct pm_message){ .event = PM_EVENT_FREEZE })
#define PMSG_SUSPEND  ((struct pm_message){ .event = PM_EVENT_SUSPEND })
#define PMSG_HIBERNATE ((struct pm_message){ .event = PM_EVENT_HIBERNATE })
#define PMSG_RESUME   ((struct pm_message){ .event = PM_EVENT_RESUME })

struct dev_pm_ops {
    int (*prepare)(struct device *dev);
    void (*complete)(struct device *dev);
    int (*suspend)(struct device *dev);
    int (*resume)(struct device *dev);
    int (*freeze)(struct device *dev);
    int (*thaw)(struct device *dev);
    int (*poweroff)(struct device *dev);
    int (*restore)(struct device *dev);
    int (*suspend_late)(struct device *dev);
    int (*resume_early)(struct device *dev);
    int (*freeze_late)(struct device *dev);
    int (*thaw_early)(struct device *dev);
    int (*poweroff_late)(struct device *dev);
    int (*restore_early)(struct device *dev);
    int (*suspend_noirq)(struct device *dev);
    int (*resume_noirq)(struct device *dev);
    int (*freeze_noirq)(struct device *dev);
    int (*thaw_noirq)(struct device *dev);
    int (*poweroff_noirq)(struct device *dev);
    int (*restore_noirq)(struct device *dev);
    int (*runtime_suspend)(struct device *dev);
    int (*runtime_resume)(struct device *dev);
    int (*runtime_idle)(struct device *dev);
};
/* VT switching around suspend: there are no VTs to switch. */
static inline void pm_vt_switch_required(struct device *dev, bool required) { (void)dev; (void)required; }
static inline void pm_vt_switch_unregister(struct device *dev) { (void)dev; }
#endif

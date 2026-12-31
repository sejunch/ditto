/*
 * linux/pci.h: PCI devices and drivers (kernel/linux/pci.c).
 *
 * Every function Ditto's PCI layer found (kernel/drivers/pci.c) has a
 * struct pci_dev here, made the first time something asks for it and
 * kept for good (PCI devices do not go away: there is no hotplug), so
 * pci_dev_put() never frees one.  pci_register_driver() goes through
 * Ditto's own driver matching, so a device Ditto's drivers took (a disk,
 * a network card) is never offered to a Linux driver, and the other way
 * round; probe runs in the caller of pci_register_driver().
 *
 * Configuration space is Ditto's: 4 KiB through ECAM on PCI Express
 * functions when the machine has an MCFG table, else 256 bytes.
 * Interrupts: see linux/interrupt.h.  DMA masks are only recorded until
 * step 3 of docs/nvidia.md.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_PCI_H
#define _LKPI_LINUX_PCI_H
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/list.h>
#include <linux/atomic.h>
#include <linux/device.h>
#include <linux/pm.h>
#include <linux/ioport.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/mod_devicetable.h>
#include <linux/pci_regs.h>
#include <linux/pci_ids.h>

#define PCI_DEVFN(slot, func) ((((slot) & 0x1f) << 3) | ((func) & 0x07))
#define PCI_SLOT(devfn)       (((devfn) >> 3) & 0x1f)
#define PCI_FUNC(devfn)       ((devfn) & 0x07)
#define PCI_DEVID(bus, devfn) ((((u16)(bus)) << 8) | (devfn))
#define PCI_BUS_NUM(x)        (((x) >> 8) & 0xff)

enum {
    PCI_STD_RESOURCES,
    PCI_STD_RESOURCE_END = PCI_STD_RESOURCES + PCI_STD_NUM_BARS - 1,
    PCI_ROM_RESOURCE,
    PCI_IOV_RESOURCES,
    PCI_IOV_RESOURCE_END = PCI_IOV_RESOURCES + PCI_STD_NUM_BARS - 1,
    PCI_BRIDGE_RESOURCES,
    PCI_BRIDGE_RESOURCE_END = PCI_BRIDGE_RESOURCES + 3,
    PCI_NUM_RESOURCES,
    DEVICE_COUNT_RESOURCE = PCI_NUM_RESOURCES,
};

typedef int __bitwise pci_power_t;
#define PCI_D0          ((pci_power_t __force)0)
#define PCI_D1          ((pci_power_t __force)1)
#define PCI_D2          ((pci_power_t __force)2)
#define PCI_D3hot       ((pci_power_t __force)3)
#define PCI_D3cold      ((pci_power_t __force)4)
#define PCI_UNKNOWN     ((pci_power_t __force)5)
#define PCI_POWER_ERROR ((pci_power_t __force)-1)

typedef unsigned int __bitwise pci_channel_state_t;
enum pci_channel_state {
    pci_channel_io_normal = 1,
    pci_channel_io_frozen = 2,
    pci_channel_io_perm_failure = 3,
};
typedef unsigned int __bitwise pci_ers_result_t;
#define PCI_ERS_RESULT_NONE        ((pci_ers_result_t __force)1)
#define PCI_ERS_RESULT_CAN_RECOVER ((pci_ers_result_t __force)2)
#define PCI_ERS_RESULT_NEED_RESET  ((pci_ers_result_t __force)3)
#define PCI_ERS_RESULT_DISCONNECT  ((pci_ers_result_t __force)4)
#define PCI_ERS_RESULT_RECOVERED   ((pci_ers_result_t __force)5)
#define PCI_ERS_RESULT_NO_AER_DRIVER ((pci_ers_result_t __force)6)

/* config accessors' answers */
#define PCIBIOS_SUCCESSFUL          0x00
#define PCIBIOS_FUNC_NOT_SUPPORTED  0x81
#define PCIBIOS_BAD_VENDOR_ID       0x83
#define PCIBIOS_DEVICE_NOT_FOUND    0x86
#define PCIBIOS_BAD_REGISTER_NUMBER 0x87
#define PCIBIOS_SET_FAILED          0x88
#define PCIBIOS_BUFFER_TOO_SMALL    0x89
#define PCI_ERROR_RESPONSE          (~0ULL)
#define PCI_POSSIBLE_ERROR(val)     ((val) == ((typeof(val))PCI_ERROR_RESPONSE))
static inline int pcibios_err_to_errno(int err)
{
    if (err <= PCIBIOS_SUCCESSFUL) return err;
    switch (err) {
    case PCIBIOS_FUNC_NOT_SUPPORTED: return -ENOENT;
    case PCIBIOS_BAD_VENDOR_ID: return -ENOTTY;
    case PCIBIOS_DEVICE_NOT_FOUND: return -ENODEV;
    case PCIBIOS_BAD_REGISTER_NUMBER: return -EFAULT;
    case PCIBIOS_SET_FAILED: return -EIO;
    case PCIBIOS_BUFFER_TOO_SMALL: return -ENOSPC;
    }
    return -ERANGE;
}

struct pci_dev;
struct pci_bus {
    struct pci_bus *parent;         /* NULL for a root bus */
    struct pci_dev *self;           /* the bridge leading here, NULL for a root bus */
    unsigned char number, primary;
    int domain_nr;
};

struct msix_entry {
    u32 vector;                     /* filled by pci_enable_msix_range() */
    u16 entry;                      /* asked for; must be 0, 1, 2... in order here */
};

struct pci_driver;

struct pci_dev {
    struct pci_bus *bus;
    struct pci_bus *subordinate;    /* for a bridge, the bus behind it */
    unsigned int devfn;
    unsigned short vendor, device;
    unsigned short subsystem_vendor, subsystem_device;
    unsigned int class;             /* base << 16 | sub << 8 | prog-if */
    u8 revision, hdr_type, pin;
    u8 pcie_cap, msi_cap, msix_cap, pm_cap;
    u16 pcie_flags_reg;
    struct pci_driver *driver;
    u64 dma_mask;
    struct device_dma_parameters dma_parms;
    struct device dev;
    int cfg_size;
    unsigned int irq;               /* INTx, or the first MSI vector */
    struct resource resource[DEVICE_COUNT_RESOURCE];
    pci_power_t current_state;
    pci_channel_state_t error_state;
    unsigned int is_busmaster:1, msi_enabled:1, msix_enabled:1, is_virtfn:1, is_physfn:1,
                 no_msi:1, broken_intx_masking:1, is_hotplug_bridge:1, untrusted:1,
                 state_saved:1, block_cfg_access:1, ats_enabled:1;
    atomic_t enable_cnt;
    char lkpi_name[16];             /* 0000:bb:dd.f */
    unsigned int lkpi_intx_irq;
    u32 lkpi_regions;               /* BARs pci_request_region() holds */
    struct resource *lkpi_held[PCI_ROM_RESOURCE + 1];
    void *lkpi_os;                  /* Ditto's struct pci_dev */
    struct list_head lkpi_node;
};
#define to_pci_dev(n) container_of(n, struct pci_dev, dev)
#define for_each_pci_dev(d) while ((d = pci_get_device(PCI_ANY_ID, PCI_ANY_ID, d)) != NULL)

struct pci_error_handlers {
    pci_ers_result_t (*error_detected)(struct pci_dev *dev, pci_channel_state_t state);
    pci_ers_result_t (*mmio_enabled)(struct pci_dev *dev);
    pci_ers_result_t (*slot_reset)(struct pci_dev *dev);
    void (*reset_prepare)(struct pci_dev *dev);
    void (*reset_done)(struct pci_dev *dev);
    void (*resume)(struct pci_dev *dev);
};

struct pci_driver {
    const char *name;
    const struct pci_device_id *id_table;
    int (*probe)(struct pci_dev *dev, const struct pci_device_id *id);
    void (*remove)(struct pci_dev *dev);
    int (*suspend)(struct pci_dev *dev, pm_message_t state);
    int (*resume)(struct pci_dev *dev);
    void (*shutdown)(struct pci_dev *dev);
    int (*sriov_configure)(struct pci_dev *dev, int num_vfs);
    const struct pci_error_handlers *err_handler;
    struct device_driver driver;
    bool driver_managed_dma;
    void *lkpi_os;                  /* the bridge's record */
};
#define to_pci_driver(drv) container_of(drv, struct pci_driver, driver)

#define PCI_DEVICE(vend, dev) \
    .vendor = (vend), .device = (dev), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID
#define PCI_DEVICE_SUB(vend, dev, subvend, subdev) \
    .vendor = (vend), .device = (dev), .subvendor = (subvend), .subdevice = (subdev)
#define PCI_DEVICE_CLASS(dev_class, dev_class_mask) \
    .class = (dev_class), .class_mask = (dev_class_mask), \
    .vendor = PCI_ANY_ID, .device = PCI_ANY_ID, .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID
#define PCI_VDEVICE(vend, dev) \
    .vendor = PCI_VENDOR_ID_##vend, .device = (dev), .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID, 0, 0

/* ---- the linuxkpi's functions (kernel/linux/pci.c) ---- */
int lkpi_pci_register_driver(struct pci_driver *drv);
void lkpi_pci_unregister_driver(struct pci_driver *drv);
const struct pci_device_id *lkpi_pci_match_id(const struct pci_device_id *ids, struct pci_dev *dev);
int lkpi_pci_read_config(const struct pci_dev *dev, int where, int size, u32 *val);
int lkpi_pci_write_config(const struct pci_dev *dev, int where, int size, u32 val);
int lkpi_pci_bus_read_config(struct pci_bus *bus, unsigned int devfn, int where, int size, u32 *val);
int lkpi_pci_bus_write_config(struct pci_bus *bus, unsigned int devfn, int where, int size, u32 val);
int lkpi_pcie_capability_read(struct pci_dev *dev, int pos, int size, u32 *val);
int lkpi_pcie_capability_write(struct pci_dev *dev, int pos, int size, u32 val);
u8 lkpi_pci_find_next_capability(struct pci_dev *dev, u8 pos, int cap);
u16 lkpi_pci_find_next_ext_capability(struct pci_dev *dev, u16 start, int cap);
int lkpi_pci_enable_device(struct pci_dev *dev, unsigned long flags);
void lkpi_pci_disable_device(struct pci_dev *dev);
void lkpi_pci_set_master(struct pci_dev *dev, bool on);
void lkpi_pci_intx(struct pci_dev *dev, int enable);
int lkpi_pci_request_region(struct pci_dev *dev, int bar, const char *name);
void lkpi_pci_release_region(struct pci_dev *dev, int bar);
void __iomem *lkpi_pci_iomap(struct pci_dev *dev, int bar, unsigned long offset, unsigned long maxlen, bool wc);
int lkpi_pci_set_power_state(struct pci_dev *dev, pci_power_t state);
int lkpi_pci_save_state(struct pci_dev *dev);
void lkpi_pci_restore_state(struct pci_dev *dev);
int lkpi_pcie_flr(struct pci_dev *dev, bool probe);
int lkpi_pci_alloc_irq_vectors(struct pci_dev *dev, unsigned int min, unsigned int max, unsigned int flags);
void lkpi_pci_free_irq_vectors(struct pci_dev *dev);
int lkpi_pci_irq_vector(struct pci_dev *dev, unsigned int nr);
int lkpi_pci_vec_count(struct pci_dev *dev, bool msix);
int lkpi_pci_enable_msix_range(struct pci_dev *dev, struct msix_entry *entries, int minvec, int maxvec);
struct pci_dev *lkpi_pci_get_device(unsigned int vendor, unsigned int device, unsigned int subvendor,
                                    unsigned int subdevice, unsigned int cls, unsigned int cls_mask,
                                    struct pci_dev *from);
struct pci_dev *lkpi_pci_get_slot(int domain, unsigned int bus, unsigned int devfn);
struct pci_dev *lkpi_pci_dev_get(struct pci_dev *dev);
void lkpi_pci_stop_and_remove_bus_device(struct pci_dev *dev);
void lkpi_pci_dev_put(struct pci_dev *dev);

/* ---- drivers ---- */
static inline int pci_register_driver(struct pci_driver *drv) { return lkpi_pci_register_driver(drv); }
#define __pci_register_driver(drv, owner, name) lkpi_pci_register_driver(drv)
static inline void pci_unregister_driver(struct pci_driver *drv) { lkpi_pci_unregister_driver(drv); }
static inline const struct pci_device_id *pci_match_id(const struct pci_device_id *ids, struct pci_dev *dev)
{
    return lkpi_pci_match_id(ids, dev);
}
#define module_pci_driver(drv) \
    static int __init drv##_lkpi_init(void) { return pci_register_driver(&(drv)); } \
    module_init(drv##_lkpi_init); \
    static void __exit drv##_lkpi_exit(void) { pci_unregister_driver(&(drv)); } \
    module_exit(drv##_lkpi_exit)
static inline void *pci_get_drvdata(struct pci_dev *dev) { return dev_get_drvdata(&dev->dev); }
static inline void pci_set_drvdata(struct pci_dev *dev, void *data) { dev_set_drvdata(&dev->dev, data); }
static inline const char *pci_name(const struct pci_dev *dev) { return dev->lkpi_name; }
static inline bool dev_is_pci(const struct device *dev) { (void)dev; return true; }   /* the only bus here */

/* ---- configuration space ---- */
static inline int pci_read_config_byte(const struct pci_dev *dev, int where, u8 *val)
{
    u32 v; int r = lkpi_pci_read_config(dev, where, 1, &v); *val = (u8)v; return r;
}
static inline int pci_read_config_word(const struct pci_dev *dev, int where, u16 *val)
{
    u32 v; int r = lkpi_pci_read_config(dev, where, 2, &v); *val = (u16)v; return r;
}
static inline int pci_read_config_dword(const struct pci_dev *dev, int where, u32 *val)
{
    return lkpi_pci_read_config(dev, where, 4, val);
}
static inline int pci_write_config_byte(const struct pci_dev *dev, int where, u8 val) { return lkpi_pci_write_config(dev, where, 1, val); }
static inline int pci_write_config_word(const struct pci_dev *dev, int where, u16 val) { return lkpi_pci_write_config(dev, where, 2, val); }
static inline int pci_write_config_dword(const struct pci_dev *dev, int where, u32 val) { return lkpi_pci_write_config(dev, where, 4, val); }
static inline int pci_bus_read_config_byte(struct pci_bus *bus, unsigned int devfn, int where, u8 *val)
{
    u32 v; int r = lkpi_pci_bus_read_config(bus, devfn, where, 1, &v); *val = (u8)v; return r;
}
static inline int pci_bus_read_config_word(struct pci_bus *bus, unsigned int devfn, int where, u16 *val)
{
    u32 v; int r = lkpi_pci_bus_read_config(bus, devfn, where, 2, &v); *val = (u16)v; return r;
}
static inline int pci_bus_read_config_dword(struct pci_bus *bus, unsigned int devfn, int where, u32 *val)
{
    return lkpi_pci_bus_read_config(bus, devfn, where, 4, val);
}
static inline int pci_bus_write_config_byte(struct pci_bus *bus, unsigned int devfn, int where, u8 val) { return lkpi_pci_bus_write_config(bus, devfn, where, 1, val); }
static inline int pci_bus_write_config_word(struct pci_bus *bus, unsigned int devfn, int where, u16 val) { return lkpi_pci_bus_write_config(bus, devfn, where, 2, val); }
static inline int pci_bus_write_config_dword(struct pci_bus *bus, unsigned int devfn, int where, u32 val) { return lkpi_pci_bus_write_config(bus, devfn, where, 4, val); }

/* PCI Express capability registers (0 for registers the version lacks) */
static inline bool pci_is_pcie(const struct pci_dev *dev) { return dev->pcie_cap != 0; }
static inline u16 pcie_caps_reg(const struct pci_dev *dev) { return dev->pcie_flags_reg; }
static inline int pci_pcie_cap(const struct pci_dev *dev) { return dev->pcie_cap; }
static inline int pci_pcie_type(const struct pci_dev *dev) { return (pcie_caps_reg(dev) & PCI_EXP_FLAGS_TYPE) >> 4; }
static inline int pcie_capability_read_word(struct pci_dev *dev, int pos, u16 *val)
{
    u32 v; int r = lkpi_pcie_capability_read(dev, pos, 2, &v); *val = (u16)v; return r;
}
static inline int pcie_capability_read_dword(struct pci_dev *dev, int pos, u32 *val) { return lkpi_pcie_capability_read(dev, pos, 4, val); }
static inline int pcie_capability_write_word(struct pci_dev *dev, int pos, u16 val) { return lkpi_pcie_capability_write(dev, pos, 2, val); }
static inline int pcie_capability_write_dword(struct pci_dev *dev, int pos, u32 val) { return lkpi_pcie_capability_write(dev, pos, 4, val); }
static inline int pcie_capability_clear_and_set_word(struct pci_dev *dev, int pos, u16 clear, u16 set)
{
    u16 v; int r = pcie_capability_read_word(dev, pos, &v);
    return r ? r : pcie_capability_write_word(dev, pos, (u16)((v & ~clear) | set));
}
static inline int pcie_capability_clear_and_set_dword(struct pci_dev *dev, int pos, u32 clear, u32 set)
{
    u32 v; int r = pcie_capability_read_dword(dev, pos, &v);
    return r ? r : pcie_capability_write_dword(dev, pos, (v & ~clear) | set);
}
#define pcie_capability_set_word(dev, pos, set)     pcie_capability_clear_and_set_word(dev, pos, 0, set)
#define pcie_capability_clear_word(dev, pos, clear) pcie_capability_clear_and_set_word(dev, pos, clear, 0)
#define pcie_capability_set_dword(dev, pos, set)    pcie_capability_clear_and_set_dword(dev, pos, 0, set)
#define pcie_capability_clear_dword(dev, pos, clear) pcie_capability_clear_and_set_dword(dev, pos, clear, 0)

static inline u8 pci_find_capability(struct pci_dev *dev, int cap) { return lkpi_pci_find_next_capability(dev, 0, cap); }
static inline u8 pci_find_next_capability(struct pci_dev *dev, u8 pos, int cap) { return lkpi_pci_find_next_capability(dev, pos, cap); }
static inline u16 pci_find_ext_capability(struct pci_dev *dev, int cap) { return lkpi_pci_find_next_ext_capability(dev, 0, cap); }
static inline u16 pci_find_next_ext_capability(struct pci_dev *dev, u16 start, int cap) { return lkpi_pci_find_next_ext_capability(dev, start, cap); }

/* ---- enabling, BARs, MMIO ---- */
static inline int pci_enable_device(struct pci_dev *dev) { return lkpi_pci_enable_device(dev, IORESOURCE_IO | IORESOURCE_MEM); }
static inline int pci_enable_device_mem(struct pci_dev *dev) { return lkpi_pci_enable_device(dev, IORESOURCE_MEM); }
static inline int pci_enable_device_io(struct pci_dev *dev) { return lkpi_pci_enable_device(dev, IORESOURCE_IO); }
static inline void pci_disable_device(struct pci_dev *dev) { lkpi_pci_disable_device(dev); }
static inline bool pci_is_enabled(struct pci_dev *dev) { return atomic_read(&dev->enable_cnt) > 0; }
static inline void pci_set_master(struct pci_dev *dev) { lkpi_pci_set_master(dev, true); }
static inline void pci_clear_master(struct pci_dev *dev) { lkpi_pci_set_master(dev, false); }
static inline void pci_intx(struct pci_dev *dev, int enable) { lkpi_pci_intx(dev, enable); }

#define pci_resource_start(dev, bar) ((dev)->resource[(bar)].start)
#define pci_bus_address(dev, bar) ((dma_addr_t)pci_resource_start(dev, bar))   /* no IOMMU, no offset */
#define pci_resource_end(dev, bar)   ((dev)->resource[(bar)].end)
#define pci_resource_flags(dev, bar) ((dev)->resource[(bar)].flags)
#define pci_resource_len(dev, bar) \
    (pci_resource_end((dev), (bar)) ? resource_size(&(dev)->resource[(bar)]) : 0)
static inline int pci_select_bars(struct pci_dev *dev, unsigned long flags)
{
    int bars = 0;
    for (int i = 0; i <= PCI_ROM_RESOURCE; i++)
        if (pci_resource_flags(dev, i) & flags) bars |= 1 << i;
    return bars;
}
static inline int pci_request_region(struct pci_dev *dev, int bar, const char *name) { return lkpi_pci_request_region(dev, bar, name); }
static inline void pci_release_region(struct pci_dev *dev, int bar) { lkpi_pci_release_region(dev, bar); }
static inline int pci_request_selected_regions(struct pci_dev *dev, int bars, const char *name)
{
    for (int i = 0; i < PCI_STD_NUM_BARS; i++) {
        if (!(bars & (1 << i))) continue;
        int r = pci_request_region(dev, i, name);
        if (r) {
            while (i--) if (bars & (1 << i)) pci_release_region(dev, i);
            return r;
        }
    }
    return 0;
}
static inline void pci_release_selected_regions(struct pci_dev *dev, int bars)
{
    for (int i = 0; i < PCI_STD_NUM_BARS; i++) if (bars & (1 << i)) pci_release_region(dev, i);
}
static inline int pci_request_regions(struct pci_dev *dev, const char *name) { return pci_request_selected_regions(dev, (1 << PCI_STD_NUM_BARS) - 1, name); }
static inline void pci_release_regions(struct pci_dev *dev) { pci_release_selected_regions(dev, (1 << PCI_STD_NUM_BARS) - 1); }
static inline void __iomem *pci_iomap(struct pci_dev *dev, int bar, unsigned long maxlen) { return lkpi_pci_iomap(dev, bar, 0, maxlen, false); }
static inline void __iomem *pci_iomap_wc(struct pci_dev *dev, int bar, unsigned long maxlen) { return lkpi_pci_iomap(dev, bar, 0, maxlen, true); }
static inline void __iomem *pci_iomap_range(struct pci_dev *dev, int bar, unsigned long offset, unsigned long maxlen)
{
    return lkpi_pci_iomap(dev, bar, offset, maxlen, false);
}
static inline void pci_iounmap(struct pci_dev *dev, void __iomem *addr) { (void)dev; iounmap(addr); }
static inline void __iomem *pci_ioremap_bar(struct pci_dev *dev, int bar) { return lkpi_pci_iomap(dev, bar, 0, 0, false); }
static inline void __iomem *pci_ioremap_wc_bar(struct pci_dev *dev, int bar) { return lkpi_pci_iomap(dev, bar, 0, 0, true); }

/* ---- power and reset ---- */
#define PCI_RESET_DO_RESET 0
#define PCI_RESET_PROBE    1
static inline int pci_set_power_state(struct pci_dev *dev, pci_power_t state) { return lkpi_pci_set_power_state(dev, state); }
static inline int pci_save_state(struct pci_dev *dev) { return lkpi_pci_save_state(dev); }
static inline void pci_restore_state(struct pci_dev *dev) { lkpi_pci_restore_state(dev); }
static inline int pcie_flr(struct pci_dev *dev) { return lkpi_pcie_flr(dev, false); }
static inline int pcie_reset_flr(struct pci_dev *dev, bool probe) { return lkpi_pcie_flr(dev, probe); }
static inline int pci_reset_function(struct pci_dev *dev) { return lkpi_pcie_flr(dev, false); }
static inline int pci_reset_function_locked(struct pci_dev *dev) { return lkpi_pcie_flr(dev, false); }
static inline int pci_enable_wake(struct pci_dev *dev, pci_power_t state, bool enable)
{
    (void)dev; (void)state; return enable ? -EINVAL : 0;
}
static inline void pci_ignore_hotplug(struct pci_dev *dev) { (void)dev; }
/* AtomicOps routing to the root port is not set up: say so. */
static inline int pci_enable_atomic_ops_to_root(struct pci_dev *dev, u32 cap_mask)
{
    (void)dev; (void)cap_mask; return -EINVAL;
}

/* ---- MSI, MSI-X, INTx ---- */
#define PCI_IRQ_INTX     (1 << 0)
#define PCI_IRQ_LEGACY   PCI_IRQ_INTX
#define PCI_IRQ_MSI      (1 << 1)
#define PCI_IRQ_MSIX     (1 << 2)
#define PCI_IRQ_AFFINITY (1 << 3)
#define PCI_IRQ_ALL_TYPES (PCI_IRQ_INTX | PCI_IRQ_MSI | PCI_IRQ_MSIX)
static inline int pci_alloc_irq_vectors(struct pci_dev *dev, unsigned int min, unsigned int max, unsigned int flags)
{
    return lkpi_pci_alloc_irq_vectors(dev, min, max, flags);
}
#define pci_alloc_irq_vectors_affinity(dev, min, max, flags, affd) lkpi_pci_alloc_irq_vectors(dev, min, max, flags)
static inline void pci_free_irq_vectors(struct pci_dev *dev) { lkpi_pci_free_irq_vectors(dev); }
static inline int pci_irq_vector(struct pci_dev *dev, unsigned int nr) { return lkpi_pci_irq_vector(dev, nr); }
static inline int pci_enable_msi(struct pci_dev *dev)
{
    int r = lkpi_pci_alloc_irq_vectors(dev, 1, 1, PCI_IRQ_MSI);
    return r < 0 ? r : 0;
}
static inline void pci_disable_msi(struct pci_dev *dev) { if (dev->msi_enabled) lkpi_pci_free_irq_vectors(dev); }
static inline int pci_enable_msix_range(struct pci_dev *dev, struct msix_entry *entries, int minvec, int maxvec)
{
    return lkpi_pci_enable_msix_range(dev, entries, minvec, maxvec);
}
static inline int pci_enable_msix_exact(struct pci_dev *dev, struct msix_entry *entries, int nvec)
{
    int r = lkpi_pci_enable_msix_range(dev, entries, nvec, nvec);
    return r < 0 ? r : 0;
}
static inline void pci_disable_msix(struct pci_dev *dev) { if (dev->msix_enabled) lkpi_pci_free_irq_vectors(dev); }
static inline int pci_msi_vec_count(struct pci_dev *dev) { return lkpi_pci_vec_count(dev, false); }
static inline int pci_msix_vec_count(struct pci_dev *dev) { return lkpi_pci_vec_count(dev, true); }
static inline bool pci_dev_msi_enabled(struct pci_dev *dev) { return dev->msi_enabled || dev->msix_enabled; }

/* ---- finding devices ---- */
static inline struct pci_dev *pci_get_device(unsigned int vendor, unsigned int device, struct pci_dev *from)
{
    return lkpi_pci_get_device(vendor, device, PCI_ANY_ID, PCI_ANY_ID, 0, 0, from);
}
static inline struct pci_dev *pci_get_subsys(unsigned int vendor, unsigned int device, unsigned int ss_vendor,
                                             unsigned int ss_device, struct pci_dev *from)
{
    return lkpi_pci_get_device(vendor, device, ss_vendor, ss_device, 0, 0, from);
}
static inline struct pci_dev *pci_get_class(unsigned int cls, struct pci_dev *from)
{
    return lkpi_pci_get_device(PCI_ANY_ID, PCI_ANY_ID, PCI_ANY_ID, PCI_ANY_ID, cls, ~0u, from);
}
static inline struct pci_dev *pci_get_domain_bus_and_slot(int domain, unsigned int bus, unsigned int devfn)
{
    return lkpi_pci_get_slot(domain, bus, devfn);
}
static inline struct pci_dev *pci_get_slot(struct pci_bus *bus, unsigned int devfn)
{
    return lkpi_pci_get_slot(bus->domain_nr, bus->number, devfn);
}
static inline struct pci_dev *pci_dev_get(struct pci_dev *dev) { return lkpi_pci_dev_get(dev); }
static inline void pci_dev_put(struct pci_dev *dev) { lkpi_pci_dev_put(dev); }
/* "Removal" unbinds the driver; the function stays (and stays Ditto's
 * pci_driver's, so nothing else takes it). */
static inline void pci_stop_and_remove_bus_device(struct pci_dev *dev) { lkpi_pci_stop_and_remove_bus_device(dev); }
static inline void pci_stop_and_remove_bus_device_locked(struct pci_dev *dev) { lkpi_pci_stop_and_remove_bus_device(dev); }
static inline void pci_lock_rescan_remove(void) { }
static inline void pci_unlock_rescan_remove(void) { }
static inline int pci_domain_nr(struct pci_bus *bus) { return bus->domain_nr; }
static inline bool pci_is_root_bus(struct pci_bus *bus) { return !bus->parent; }
static inline struct pci_dev *pci_upstream_bridge(struct pci_dev *dev)
{
    return dev->bus ? dev->bus->self : NULL;
}
static inline u16 pci_dev_id(struct pci_dev *dev) { return PCI_DEVID(dev->bus->number, dev->devfn); }
static inline bool pci_is_bridge(struct pci_dev *dev)
{
    return dev->hdr_type == PCI_HEADER_TYPE_BRIDGE || dev->hdr_type == PCI_HEADER_TYPE_CARDBUS;
}

/* Whether any function matches an entry of ids (the ids end with an
 * all-zero entry). */
static inline int pci_dev_present(const struct pci_device_id *ids)
{
    for (; ids && (ids->vendor || ids->device || ids->class_mask); ids++) {
        struct pci_dev *d = pci_get_device(ids->vendor, ids->device, NULL);
        if (d) { pci_dev_put(d); return 1; }
    }
    return 0;
}
#endif

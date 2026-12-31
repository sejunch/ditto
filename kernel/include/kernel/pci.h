/*
 * pci.h: the PCI bus.
 *
 * Configuration space is read through mechanism #1 (ports 0xCF8/0xCFC),
 * which every PC and QEMU machine has, for the first 256 bytes of each
 * function.  PCI Express devices have 4 KiB; the part past 256 bytes
 * (extended capabilities: AER, Resizable BAR, SR-IOV...) is reached
 * through ECAM, the memory window the ACPI MCFG table describes, when
 * the machine has one (q35, every PCIe PC).  Without it those offsets
 * read as all ones and writes are dropped.
 *
 * pci_init() finds every function on every bus once, and sizes its BARs
 * (with decoding off meanwhile, as Linux does).  A driver names the
 * vendor and device it handles, or a class, or its own match function;
 * pci_register_driver() calls its probe for each match.
 *
 * Interrupts: INTx lines are shared between devices, so they go through
 * pci_request_irq(), which calls every handler on the line until one says
 * the interrupt was its own.  A device with MSI or MSI-X gets vectors of
 * its own instead: pci_intr_alloc() picks the kind, and
 * pci_intr_set_handler() attaches a handler to each message.
 */
#ifndef KERNEL_PCI_H
#define KERNEL_PCI_H

#include <kernel/deck.h>
#include <kernel/irq.h>
#include <kernel/types.h>

struct sbuf;

/* One BAR, or the expansion ROM (res[PCI_ROM_RES]). */
struct pci_res {
    uint64_t start, len;            /* len 0: not implemented */
    uint32_t flags;                 /* PCI_RES_* */
};
#define PCI_RES_IO       0x01
#define PCI_RES_MEM      0x02
#define PCI_RES_MEM64    0x04       /* with the next BAR as its high half */
#define PCI_RES_PREFETCH 0x08
#define PCI_RES_ROM      0x10
#define PCI_ROM_RES      6

/* Interrupt kinds, for pci_intr_alloc(). */
#define PCI_INTR_INTX 0x1
#define PCI_INTR_MSI  0x2
#define PCI_INTR_MSIX 0x4

struct pci_intr;                    /* MSI/MSI-X state, in pci.c */

struct pci_dev {
    uint8_t bus, slot, func;
    uint16_t vendor, device;
    uint16_t subvendor, subdevice;
    uint8_t class_code, subclass, prog_if, revision;
    uint8_t hdr_type;               /* 0 device, 1 PCI bridge, 2 CardBus */
    uint8_t irq_line, irq_pin;      /* line as the firmware routed it; pin 1-4, 0 none */
    uint16_t cfg_size;              /* 4096 with ECAM on a PCIe function, else 256 */
    uint32_t bar[6];                /* raw BAR values */
    struct pci_res res[7];          /* the BARs sized, and the ROM */
    volatile uint8_t *ecam;         /* this function's 4 KiB of ECAM, or NULL */
    struct pci_intr *intr;          /* MSI or MSI-X in use, or NULL */
    uint32_t saved[16];             /* pci_save_state(): the standard header */
    uint16_t saved_pcie[3];         /* and the PCIe device, link, device 2 controls */
    bool saved_valid;
    const struct pci_driver *driver;
    void *priv;
    struct deck_node node;
};

struct pci_driver {
    const char *name;
    uint16_t vendor, device;        /* device 0xFFFF: any device of the vendor */
    /* by_class: match on class, subclass and programming interface
     * instead (prog_if 0xFF: any), for standard controllers such as AHCI */
    bool by_class;
    uint8_t class_code, subclass, prog_if;
    /* match, if set, decides instead of the fields above */
    bool (*match)(const struct pci_driver *drv, struct pci_dev *dev);
    int (*probe)(struct pci_dev *dev);
    void (*remove)(struct pci_dev *dev);    /* for pci_unregister_driver() */
    void *ctx;                      /* the driver's own */
    struct deck_node node;
};

void pci_init(void);
void pci_register_driver(struct pci_driver *drv);
/* Call remove for every device drv has and forget drv. */
void pci_unregister_driver(struct pci_driver *drv);

/* Iterate every function found: start with NULL. */
struct pci_dev *pci_next(struct pci_dev *prev);
struct pci_dev *pci_find_slot(uint8_t bus, uint8_t slot, uint8_t func);
bool pci_ecam_available(void);

/* Configuration space.  Offsets past cfg_size read as all ones. */
uint32_t pci_read32(const struct pci_dev *d, uint16_t off);
uint16_t pci_read16(const struct pci_dev *d, uint16_t off);
uint8_t pci_read8(const struct pci_dev *d, uint16_t off);
void pci_write32(const struct pci_dev *d, uint16_t off, uint32_t v);
void pci_write16(const struct pci_dev *d, uint16_t off, uint16_t v);
void pci_write8(const struct pci_dev *d, uint16_t off, uint8_t v);

/* Capabilities: the offset of the first (or next after pos) with the
 * id, 0 if none.  Standard ones live in the first 256 bytes, extended
 * ones (PCIe, through ECAM) from 0x100. */
uint8_t pci_find_cap(const struct pci_dev *d, uint8_t id);
uint8_t pci_find_next_cap(const struct pci_dev *d, uint8_t pos, uint8_t id);
uint16_t pci_find_ext_cap(const struct pci_dev *d, uint16_t id);
uint16_t pci_find_next_ext_cap(const struct pci_dev *d, uint16_t pos, uint16_t id);
#define PCI_CAP_PM    0x01
#define PCI_CAP_MSI   0x05
#define PCI_CAP_VNDR  0x09
#define PCI_CAP_PCIE  0x10
#define PCI_CAP_MSIX  0x11

/* Turn on I/O and memory decoding and bus mastering (DMA). */
void pci_enable(struct pci_dev *d);
/* The command register bits one at a time. */
void pci_set_decode(struct pci_dev *d, bool io, bool mem);
void pci_set_master(struct pci_dev *d, bool on);
void pci_set_intx(struct pci_dev *d, bool on);      /* the INTx disable bit, inverted */
/* The I/O port base of an I/O BAR, 0 if the BAR is memory or unused. */
uint16_t pci_bar_io(const struct pci_dev *d, int bar);

/* Power states D0-D3hot through the PM capability; 0 or a negative
 * errno.  A function without the capability is always D0. */
int pci_power_state(const struct pci_dev *d);
int pci_set_power_state(struct pci_dev *d, int state);
/* Function level reset (PCIe FLR), keeping the configuration (saved
 * and restored around it); -ENOTTY if the function cannot. */
int pci_reset_function(struct pci_dev *d);
/* The header, the PCIe controls and the MSI/MSI-X programming. */
void pci_save_state(struct pci_dev *d);
void pci_restore_state(struct pci_dev *d);

/* Handler returns true if the interrupt was its device's. */
typedef bool (*pci_irq_fn)(void *ctx);
int pci_request_irq(struct pci_dev *d, pci_irq_fn fn, void *ctx);
void pci_free_irq(struct pci_dev *d, pci_irq_fn fn, void *ctx);
/* The same by line (the INTx line a firmware routed, 1-15). */
int pci_line_request(uint8_t line, pci_irq_fn fn, void *ctx, const char *name);
void pci_line_free(uint8_t line, pci_irq_fn fn, void *ctx);
void pci_line_mask(uint8_t line, bool masked);

/*
 * MSI and MSI-X.  pci_intr_alloc() gives the function between min and
 * max messages of the first kind in kinds that works, MSI-X before MSI
 * before INTx, and returns how many (INTx: 1) or a negative errno.  Each
 * message has a CPU vector of its own, masked until it has a handler.
 * pci_intr_free() goes back to INTx.
 */
int pci_intr_alloc(struct pci_dev *d, int min, int max, unsigned kinds);
int pci_intr_kind(const struct pci_dev *d);         /* PCI_INTR_*, INTX when none allocated */
int pci_intr_count(const struct pci_dev *d);
int pci_intr_vector(const struct pci_dev *d, int n); /* the CPU vector, or -EINVAL */
/* Attach fn to message n and unmask it (fn NULL: mask and detach). */
int pci_intr_set_handler(struct pci_dev *d, int n, irq_fn_t fn, void *ctx, const char *name);
void pci_intr_mask(struct pci_dev *d, int n, bool masked);
bool pci_intr_pending(const struct pci_dev *d, int n);  /* MSI-X PBA / MSI pending bits */
void pci_intr_free(struct pci_dev *d);
/* The function and message a vector belongs to; NULL if none. */
struct pci_dev *pci_intr_owner(int vector, int *n);
/* MSI capability limits, for drivers that ask: messages it can have. */
int pci_msi_count(const struct pci_dev *d);
int pci_msix_count(const struct pci_dev *d);

/* One line per function, for /proc/ditto/pci and lspci. */
void pci_describe(struct sbuf *s);
const char *pci_class_name(uint8_t class_code, uint8_t subclass);

#endif

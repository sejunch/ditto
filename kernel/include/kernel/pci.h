/*
 * pci.h: the PCI bus, through configuration mechanism #1 (ports
 * 0xCF8/0xCFC), which every PC and QEMU machine has.
 *
 * pci_init() finds every function on every bus once.  A driver names
 * the vendor and device it handles; pci_register_driver() calls its
 * probe for each match.  INTx lines are shared between devices, so
 * interrupts go through pci_request_irq(), which calls every handler
 * on the line until one says the interrupt was its own.
 */
#ifndef KERNEL_PCI_H
#define KERNEL_PCI_H

#include <kernel/deck.h>
#include <kernel/types.h>

struct sbuf;

struct pci_dev {
    uint8_t bus, slot, func;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if, revision;
    uint8_t irq_line, irq_pin;      /* line as the firmware routed it; pin 1-4, 0 none */
    uint32_t bar[6];                /* raw BAR values */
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
    int (*probe)(struct pci_dev *dev);
    struct deck_node node;
};

void pci_init(void);
void pci_register_driver(struct pci_driver *drv);

uint32_t pci_read32(const struct pci_dev *d, uint8_t off);
uint16_t pci_read16(const struct pci_dev *d, uint8_t off);
uint8_t pci_read8(const struct pci_dev *d, uint8_t off);
void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v);
void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v);

/* Turn on I/O and memory decoding and bus mastering (DMA). */
void pci_enable(struct pci_dev *d);
/* The I/O port base of an I/O BAR, 0 if the BAR is memory or unused. */
uint16_t pci_bar_io(const struct pci_dev *d, int bar);

/* Handler returns true if the interrupt was its device's. */
typedef bool (*pci_irq_fn)(void *ctx);
int pci_request_irq(struct pci_dev *d, pci_irq_fn fn, void *ctx);

/* One line per function, for /proc/ditto/pci and lspci. */
void pci_describe(struct sbuf *s);
const char *pci_class_name(uint8_t class_code, uint8_t subclass);

/* drivers/ac97.c: sound, /dev/dsp and /dev/mixer */
void ac97_init(void);
void ac97_describe(struct sbuf *s);

#endif

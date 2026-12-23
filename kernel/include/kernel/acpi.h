/* acpi.h: the ACPI tables Ditto reads (MADT, FADT, HPET, MCFG).
 * SPDX-License-Identifier: MIT */
#ifndef KERNEL_ACPI_H
#define KERNEL_ACPI_H

#include <kernel/types.h>

struct acpi_sdt {
    char sig[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __packed;

struct acpi_gas {               /* generic address structure */
    uint8_t space;              /* 0 = memory, 1 = I/O port */
    uint8_t bit_width, bit_offset, access_size;
    uint64_t address;
} __packed;

#define ACPI_MAX_IOAPICS 8
#define ACPI_MAX_ISO     16

struct acpi_ioapic {
    uint8_t id;
    paddr_t addr;
    uint32_t gsi_base;
};

/* An interrupt source override: ISA IRQ `source` arrives on `gsi`. */
struct acpi_iso {
    uint8_t source;
    uint32_t gsi;
    bool active_low;
    bool level;
};

struct acpi_info {
    bool present;
    uint8_t revision;
    char oem[7];
    /* MADT */
    paddr_t lapic_addr;
    bool has_8259;              /* legacy PICs present (must be masked) */
    int ncpus;
    uint8_t cpu_apic_ids[64];
    int nioapics;
    struct acpi_ioapic ioapics[ACPI_MAX_IOAPICS];
    int niso;
    struct acpi_iso isos[ACPI_MAX_ISO];
    /* FADT */
    uint16_t pm1a_cnt, pm1b_cnt;    /* I/O ports for sleep control */
    uint16_t pm1a_evt, pm1b_evt;    /* status and enable registers (events) */
    uint8_t pm1_evt_len;
    uint16_t sci_irq;
    uint32_t smi_cmd;
    uint8_t acpi_enable;
    bool pwrbtn_fixed;              /* the power button is the fixed feature */
    uint16_t pm_tmr;                /* ACPI PM timer port (3.579545 MHz) */
    bool pm_tmr_32bit;
    uint8_t century_reg;            /* CMOS register, 0 = none */
    struct acpi_gas reset_reg;
    uint8_t reset_value;
    bool has_reset;
    uint16_t boot_flags;            /* IA-PC boot architecture flags */
    paddr_t dsdt;
    /* HPET */
    paddr_t hpet_addr;
    /* MCFG (PCI express config space) */
    paddr_t mcfg_base;
    uint8_t mcfg_bus_start, mcfg_bus_end;
};

extern struct acpi_info acpi;

void acpi_init(void);
/* Map a table by signature (nth match); NULL if absent. */
const struct acpi_sdt *acpi_find(const char sig[4], int n);
/* GSI and polarity/trigger for an ISA IRQ, applying overrides. */
uint32_t acpi_isa_gsi(uint8_t irq, bool *active_low, bool *level);
/* The power button (the fixed-feature one) from the SCI interrupt: what
 * it does is /proc/ditto/power_button, "poweroff", "reboot" or "ignore". */
void acpi_button_init(void);
int acpi_button_action(void);           /* 0 poweroff, 1 reboot, 2 ignore */
void acpi_button_set_action(int a);
extern volatile uint64_t acpi_button_presses;
/* Power off through the \_S5 sleep state; returns only on failure. */
void acpi_poweroff(void);
/* Reset through the FADT reset register; returns only on failure. */
void acpi_reset(void);

#endif

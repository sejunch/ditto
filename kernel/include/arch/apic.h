/* apic.h: local APIC, I/O APIC and the legacy 8259 PIC.
 * SPDX-License-Identifier: MIT */
#ifndef ARCH_APIC_H
#define ARCH_APIC_H

#include <kernel/types.h>

/* Local APIC register offsets (xAPIC MMIO; x2APIC MSR = 0x800 + off/16). */
#define LAPIC_ID        0x020
#define LAPIC_VERSION   0x030
#define LAPIC_TPR       0x080
#define LAPIC_EOI       0x0B0
#define LAPIC_LDR       0x0D0
#define LAPIC_DFR       0x0E0
#define LAPIC_SVR       0x0F0
#define LAPIC_ESR       0x280
#define LAPIC_ICR_LO    0x300
#define LAPIC_ICR_HI    0x310
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_LVT_LINT0 0x350
#define LAPIC_LVT_LINT1 0x360
#define LAPIC_LVT_ERROR 0x370
#define LAPIC_TIMER_INIT 0x380
#define LAPIC_TIMER_CUR 0x390
#define LAPIC_TIMER_DIV 0x3E0

#define LVT_MASKED      (1u << 16)
#define LVT_PERIODIC    (1u << 17)
#define LVT_TSC_DEADLINE (2u << 17)
#define LVT_NMI         (4u << 8)

void lapic_init(void);              /* per CPU; BSP first */
void lapic_eoi(void);
uint32_t lapic_id(void);
bool lapic_x2apic(void);
void lapic_send_ipi(uint32_t apic_id, uint8_t vector);
void lapic_send_ipi_all_but_self(uint8_t vector);
void lapic_send_nmi_all_but_self(void);
void lapic_send_init_sipi(uint32_t apic_id, uint8_t page);
/* Start the per-CPU periodic timer at `hz`, using the BSP calibration. */
void lapic_timer_start(unsigned hz);
uint32_t lapic_timer_hz(void);      /* input clock after the /16 divider */
void lapic_timer_oneshot(void);     /* switch the timer to one-shot mode */
void lapic_timer_fire_in(uint64_t ns);  /* one-shot: interrupt after ns */

void ioapic_init(void);
/* Route GSI to vector on the CPU with `apic_id`; masked until unmasked. */
void ioapic_route(uint32_t gsi, uint8_t vector, uint32_t apic_id,
                  bool active_low, bool level);
void ioapic_mask(uint32_t gsi, bool masked);
int ioapic_count(void);

void pic_init(void);                /* remap to 0x20..0x2F, all masked */
void pic_mask(uint8_t irq, bool masked);
void pic_eoi(uint8_t irq);
void pic_disable(void);

#endif

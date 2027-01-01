/* irq.h: device interrupts.  SPDX-License-Identifier: MIT */
#ifndef KERNEL_IRQ_H
#define KERNEL_IRQ_H

#include <kernel/types.h>

typedef void (*irq_fn_t)(void *ctx);

void irq_init(void);            /* pick I/O APIC or PIC, set up vectors */
bool irq_using_ioapic(void);

/* Attach a handler to a legacy ISA IRQ (0-15) and unmask it.  The core
 * sends the end-of-interrupt after the handler returns.  Returns the
 * vector, or a negative errno. */
int irq_request_isa(uint8_t irq, irq_fn_t fn, void *ctx, const char *name);
/* Attach to a GSI with explicit polarity/trigger (PCI INTx). */
int irq_request_gsi(uint32_t gsi, bool active_low, bool level,
                    irq_fn_t fn, void *ctx, const char *name);
/* A free vector for MSI; the handler runs like any other. */
int irq_request_msi(irq_fn_t fn, void *ctx, const char *name);
/* count vectors (a power of two, at most 32) aligned to count, as
 * multiple-message MSI needs, with no handler yet; returns the first or a
 * negative errno.  irq_set_handler() attaches one (fn NULL: none, the
 * interrupt is only counted); irq_free_vector() gives one back. */
int irq_alloc_vectors(int count, const char *name);
void irq_set_handler(int vec, irq_fn_t fn, void *ctx, const char *name);
void irq_free_vector(int vec);
/* How many times the vector has come since it was handed out. */
uint64_t irq_vector_count(int vec);
void irq_mask_isa(uint8_t irq, bool masked);

/* Text like /proc/interrupts into buf; returns the length. */
size_t irq_describe(char *buf, size_t len);
bool irq_vector_info(int v, const char **name, const char **src, uint32_t *line);

#endif

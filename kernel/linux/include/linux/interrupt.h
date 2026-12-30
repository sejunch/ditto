/*
 * linux/interrupt.h: interrupt context queries for now.  Handlers
 * (request_irq, MSI) come in step 2 of docs/nvidia.md; tasklets are not
 * used by NVIDIA's glue.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_INTERRUPT_H
#define _LKPI_LINUX_INTERRUPT_H
#include <linux/kernel.h>
#include <linux/preempt.h>
#include <linux/irqflags.h>
#include <linux/bottom_half.h>
#include <linux/hardirq.h>
typedef enum irqreturn { IRQ_NONE = 0, IRQ_HANDLED = 1, IRQ_WAKE_THREAD = 2 } irqreturn_t;
#define IRQ_RETVAL(x) ((x) ? IRQ_HANDLED : IRQ_NONE)
#endif

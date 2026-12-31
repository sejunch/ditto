/*
 * linux/ioport.h: struct resource, as a PCI device's BARs appear.  There
 * is no resource tree: request_mem_region() and friends succeed for any
 * range nobody else in the linuxkpi holds, which Ditto's own drivers
 * (which take their devices first) never do.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_LINUX_IOPORT_H
#define _LKPI_LINUX_IOPORT_H
#include <linux/types.h>
#include <linux/compiler.h>

struct resource {
    resource_size_t start, end;     /* end inclusive */
    const char *name;
    unsigned long flags;
    unsigned long desc;
    struct resource *parent, *sibling, *child;
};

#define IORESOURCE_BITS         0x000000ff
#define IORESOURCE_TYPE_BITS    0x00001f00
#define IORESOURCE_IO           0x00000100
#define IORESOURCE_MEM          0x00000200
#define IORESOURCE_REG          0x00000300
#define IORESOURCE_IRQ          0x00000400
#define IORESOURCE_DMA          0x00000800
#define IORESOURCE_BUS          0x00001000
#define IORESOURCE_PREFETCH     0x00002000
#define IORESOURCE_READONLY     0x00004000
#define IORESOURCE_CACHEABLE    0x00008000
#define IORESOURCE_RANGELENGTH  0x00010000
#define IORESOURCE_SHADOWABLE   0x00020000
#define IORESOURCE_SIZEALIGN    0x00040000
#define IORESOURCE_STARTALIGN   0x00080000
#define IORESOURCE_MEM_64       0x00100000
#define IORESOURCE_WINDOW       0x00200000
#define IORESOURCE_MUXED        0x00400000
#define IORESOURCE_EXT_TYPE_BITS 0x01000000
#define IORESOURCE_SYSRAM       0x01000000
#define IORESOURCE_EXCLUSIVE    0x08000000
#define IORESOURCE_DISABLED     0x10000000
#define IORESOURCE_UNSET        0x20000000
#define IORESOURCE_AUTO         0x40000000
#define IORESOURCE_BUSY         0x80000000
#define IORESOURCE_ROM_ENABLE   (1 << 0)
#define IORESOURCE_ROM_SHADOW   (1 << 1)

#define DEFINE_RES_MEM(_start, _size) \
    ((struct resource){ .start = (_start), .end = (_start) + (_size) - 1, .flags = IORESOURCE_MEM })

static inline resource_size_t resource_size(const struct resource *r) { return r->end - r->start + 1; }
static inline unsigned long resource_type(const struct resource *r) { return r->flags & IORESOURCE_TYPE_BITS; }
static inline bool resource_contains(const struct resource *a, const struct resource *b)
{
    return resource_type(a) == resource_type(b) && a->start <= b->start && a->end >= b->end;
}

/* The roots of the resource tree, as Linux has them; nothing hangs
 * below them here. */
extern struct resource lkpi_iomem_resource, lkpi_ioport_resource;
#define iomem_resource lkpi_iomem_resource
#define ioport_resource lkpi_ioport_resource

/* Claimed ranges: a short list in the linuxkpi (kernel/linux/pci.c). */
struct resource *lkpi_request_region(resource_size_t start, resource_size_t n, const char *name, unsigned long type);
void lkpi_release_region(resource_size_t start, resource_size_t n, unsigned long type);
#define request_mem_region(start, n, name) lkpi_request_region((start), (n), (name), IORESOURCE_MEM)
#define request_mem_region_exclusive(start, n, name) lkpi_request_region((start), (n), (name), IORESOURCE_MEM)
#define release_mem_region(start, n) lkpi_release_region((start), (n), IORESOURCE_MEM)
#define request_region(start, n, name) lkpi_request_region((start), (n), (name), IORESOURCE_IO)
#define release_region(start, n) lkpi_release_region((start), (n), IORESOURCE_IO)
#endif

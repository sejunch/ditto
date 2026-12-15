/*
 * layout.h: the kernel's virtual address map.  Shared by C and assembly.
 *
 *   0x0000_0000_0000_0000 .. 0x0000_7fff_ffff_ffff   user space (128 TiB)
 *   0xffff_8000_0000_0000 .. +64 TiB                  direct map of all RAM
 *   0xffff_c000_0000_0000 .. +1 TiB                   kernel heap / vmalloc
 *   0xffff_ffff_8000_0000 .. 0xffff_ffff_ffff_ffff   kernel image (-2 GiB)
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ARCH_LAYOUT_H
#define ARCH_LAYOUT_H

#ifdef __ASSEMBLER__
#define _UL(x) x
#else
#define _UL(x) x##UL
#endif

#define KERNEL_VMA            _UL(0xFFFFFFFF80000000)
#define KERNEL_PHYS           _UL(0x100000)
#define DIRECT_MAP_BASE       _UL(0xFFFF800000000000)
#define DIRECT_MAP_SIZE       _UL(0x0000400000000000)
#define VMALLOC_BASE          _UL(0xFFFFC00000000000)
#define VMALLOC_SIZE          _UL(0x0000010000000000)

#define USER_BASE             _UL(0x0000000000010000)
#define USER_TOP              _UL(0x00007FFFFFFFF000)

#define KERNEL_BOOT_STACK_SIZE 16384
#define KERNEL_STACK_SIZE      16384

#define PAGE_SHIFT 12
#define PAGE_SIZE  _UL(4096)

#endif

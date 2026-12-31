/* linux/pci_ids.h: the vendor and class numbers the linuxkpi's users name.  SPDX-License-Identifier: MIT */
#ifndef _LKPI_LINUX_PCI_IDS_H
#define _LKPI_LINUX_PCI_IDS_H

#define PCI_CLASS_NOT_DEFINED           0x0000
#define PCI_BASE_CLASS_STORAGE          0x01
#define PCI_CLASS_STORAGE_SATA          0x0106
#define PCI_CLASS_STORAGE_EXPRESS       0x0108
#define PCI_BASE_CLASS_NETWORK          0x02
#define PCI_BASE_CLASS_DISPLAY          0x03
#define PCI_CLASS_DISPLAY_VGA           0x0300
#define PCI_CLASS_DISPLAY_XGA           0x0301
#define PCI_CLASS_DISPLAY_3D            0x0302
#define PCI_CLASS_DISPLAY_OTHER         0x0380
#define PCI_BASE_CLASS_MULTIMEDIA       0x04
#define PCI_CLASS_MULTIMEDIA_AUDIO      0x0401
#define PCI_CLASS_MULTIMEDIA_HD_AUDIO   0x0403
#define PCI_CLASS_MULTIMEDIA_OTHER      0x0480
#define PCI_BASE_CLASS_MEMORY           0x05
#define PCI_BASE_CLASS_BRIDGE           0x06
#define PCI_CLASS_BRIDGE_HOST           0x0600
#define PCI_CLASS_BRIDGE_ISA            0x0601
#define PCI_CLASS_BRIDGE_PCI            0x0604
#define PCI_CLASS_BRIDGE_OTHER          0x0680
#define PCI_BASE_CLASS_SYSTEM           0x08
#define PCI_BASE_CLASS_SERIAL           0x0c
#define PCI_CLASS_SERIAL_USB            0x0c03
#define PCI_CLASS_OTHERS                0xff

#define PCI_VENDOR_ID_AMD               0x1022
#define PCI_VENDOR_ID_ATI               0x1002
#define PCI_VENDOR_ID_NVIDIA            0x10de
#define PCI_VENDOR_ID_INTEL             0x8086
#define PCI_VENDOR_ID_REDHAT_QUMRANET   0x1af4
#define PCI_VENDOR_ID_REDHAT            0x1b36
#define PCI_VENDOR_ID_QEMU              0x1234
#define PCI_VENDOR_ID_IBM               0x1014
#define PCI_VENDOR_ID_MELLANOX          0x15b3
#define PCI_VENDOR_ID_PLX               0x10b5
#define PCI_VENDOR_ID_MICROSOFT         0x1414

#endif

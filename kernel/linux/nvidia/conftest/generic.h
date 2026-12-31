/*
 * conftest/generic.h: NVIDIA's "generic" conftest answers
 * for the one Linux the linuxkpi is (linux/version.h: 6.12, with the
 * APIs kernel/linux/include gives).  NVIDIA's
 * kernel-open/common/inc/conftest.h includes this instead of the file
 * conftest.sh would write; the script is never run.
 * The tests were read from conftest.sh, header-presence-tests.mk and
 * the *.Kbuild lists of 621.73.07.
 *
 * Answered now: what docs/nvidia.md steps 1 to 3 (the linuxkpi base,
 * PCI and interrupts, DMA and memory) provide.
 * The rest is "absent" until the step named above each group decides it
 * (steps of docs/nvidia.md; "SoC" and "virt" are features a laptop never
 * uses: Tegra, and virtualisation or confidential computing).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef _LKPI_NV_CONFTEST_GENERIC_H
#define _LKPI_NV_CONFTEST_GENERIC_H

/* ---- step 1, linuxkpi base: answered ---- */
#undef NV_MODULE_IMPORT_NS_TAKES_CONSTANT    /* Linux 6.13's form; MODULE_IMPORT_NS() is empty anyway */

/* ---- step 2, PCI and interrupts ---- */
#define NV_PCI_CLASS_MULTIMEDIA_HD_AUDIO_PRESENT    /* PCI_CLASS_MULTIMEDIA_HD_AUDIO (linux/pci_ids.h) */

/* ---- step 5, firmware, procfs, ACPI ---- */
#undef NV_PM_RUNTIME_AVAILABLE    /* no runtime PM: linux/pm_runtime.h keeps devices active */

/* ---- steps 6-7, nvidia-modeset and nvidia-drm ---- */
#undef NV_DRM_ALPHA_BLENDING_AVAILABLE

/* ---- SoC (Tegra): never ---- */
#undef NV_CMD_UPHY_DISPLAY_PORT_INIT_PRESENT
#undef NV_CMD_UPHY_DISPLAY_PORT_OFF_PRESENT

/* ---- virt (vGPU, Xen, Hyper-V, CXL, confidential computing): never ---- */
#undef NV_DEVICE_VM_BUILD
#undef NV_DOM0_KERNEL_PRESENT
#undef NV_GRID_BUILD
#undef NV_GRID_BUILD_CSP
#undef NV_VFIO_PCI_CORE_PRESENT
#undef NV_VGPU_KVM_BUILD

#endif

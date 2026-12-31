/*
 * conftest/symbols.h: NVIDIA's "symbols" conftest answers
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
#ifndef _LKPI_NV_CONFTEST_SYMBOLS_H
#define _LKPI_NV_CONFTEST_SYMBOLS_H

/* ---- step 1, linuxkpi base: answered ---- */
#define NV_IS_EXPORT_SYMBOL_GPL_mutex_destroy 0    /* nothing is GPL-only: all is linked in */
#define NV_IS_EXPORT_SYMBOL_PRESENT_hrtimer_setup 1    /* hrtimer_setup() (linux/hrtimer.h) */
#define NV_IS_EXPORT_SYMBOL_PRESENT_lockdep_register_key 1    /* a no-op (linux/lockdep.h) */
#define NV_IS_EXPORT_SYMBOL_PRESENT_timer_delete_sync 1    /* timer_delete_sync() (linux/timer.h) */

/* ---- step 2, PCI and interrupts ---- */
#define NV_IS_EXPORT_SYMBOL_GPL_pci_find_dvsec_capability 0
#define NV_IS_EXPORT_SYMBOL_PRESENT___iowrite64_lo_hi 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_pci_find_host_bridge 0

/* ---- step 3, DMA and memory ---- */
#define NV_IS_EXPORT_SYMBOL_GPL_dma_iova_try_alloc 0    /* no IOMMU: no IOVA allocator */
#define NV_IS_EXPORT_SYMBOL_GPL_vmap_pfn 0    /* nothing is GPL-only */
#define NV_IS_EXPORT_SYMBOL_PRESENT_swiotlb_dma_ops 0    /* no swiotlb (as 5.0+: dma-direct) */
#define NV_IS_EXPORT_SYMBOL_PRESENT_swiotlb_map_sg_attrs 0    /* no swiotlb */
#define NV_IS_EXPORT_SYMBOL_PRESENT_vmap_pfn 0    /* not yet: only confidential computing uses it; vmap() is there */

/* ---- step 4, device files and mmap ---- */
#define NV_IS_EXPORT_SYMBOL_PRESENT___close_fd 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_close_fd 1    /* linux/fdtable.h */
#define NV_IS_EXPORT_SYMBOL_PRESENT_follow_pfnmap_start 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_follow_pte 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_shmem_kernel_file_setup 0

/* ---- step 5, firmware, procfs, ACPI ---- */
#define NV_IS_EXPORT_SYMBOL_PRESENT_wait_for_device_probe 0

/* ---- steps 6-7, nvidia-modeset and nvidia-drm ---- */
#define NV_IS_EXPORT_SYMBOL_GPL_screen_info 0
#define NV_IS_EXPORT_SYMBOL_GPL_sysfb_primary_display 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_i2c_bus_status 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_screen_info 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_sysfb_primary_display 0

/* ---- step 8, nvidia-uvm ---- */
#define NV_IS_EXPORT_SYMBOL_GPL___vma_start_write 0
#define NV_IS_EXPORT_SYMBOL_GPL_iommu_dev_disable_feature 0
#define NV_IS_EXPORT_SYMBOL_GPL_iommu_dev_enable_feature 0
#define NV_IS_EXPORT_SYMBOL_GPL_pci_ats_supported 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_int_active_memcg 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_make_device_exclusive 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_memory_block_size_bytes 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_migrate_vma_setup 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_pxm_to_node 0

/* ---- SoC (Tegra): never ---- */
#define NV_IS_EXPORT_SYMBOL_GPL___platform_driver_register 0
#define NV_IS_EXPORT_SYMBOL_GPL_platform_device_put 0
#define NV_IS_EXPORT_SYMBOL_PRESENT___platform_driver_register 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_tegra_fuse_control_read 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_tsec_comms_alloc_mem_from_gscco 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_tsec_comms_clear_init_cb 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_tsec_comms_free_gscco_mem 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_tsec_comms_send_cmd 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_tsec_comms_set_init_cb 0

/* ---- virt (vGPU, Xen, Hyper-V, CXL, confidential computing): never ---- */
#define NV_CRYPTO_AKCIPHER_VERIFY_PRESENT 0
#define NV_CRYPTO_PRESENT 0
#define NV_ECC_DIGITS_FROM_BYTES_PRESENT 0
#define NV_IS_EXPORT_SYMBOL_GPL_cc_mkenc 0
#define NV_IS_EXPORT_SYMBOL_GPL_set_memory_decrypted 0
#define NV_IS_EXPORT_SYMBOL_GPL_set_memory_encrypted 0
#define NV_IS_EXPORT_SYMBOL_GPL_sme_active 0
#define NV_IS_EXPORT_SYMBOL_PRESENT_cc_mkenc 0
#define NV_MLNX_IB_PEER_MEM_SYMBOLS_PRESENT 0

#endif

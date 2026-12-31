/*
 * conftest/functions.h: NVIDIA's "functions" conftest answers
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
#ifndef _LKPI_NV_CONFTEST_FUNCTIONS_H
#define _LKPI_NV_CONFTEST_FUNCTIONS_H

/* ---- step 1, linuxkpi base: answered ---- */
#undef NV_JIFFIES_TO_TIMESPEC_PRESENT    /* gone since Linux 5.6; jiffies_to_timespec64() is there */
#define NV_KTIME_GET_RAW_TS64_PRESENT    /* ktime_get_raw_ts64() (linux/timekeeping.h) */
#define NV_LIST_IS_FIRST_PRESENT    /* list_is_first() (linux/list.h) */

/* ---- step 2, PCI and interrupts ---- */
#define NV_PCIE_RESET_FLR_PRESENT    /* pcie_reset_flr() (linux/pci.h) */
#define NV_PCI_ENABLE_ATOMIC_OPS_TO_ROOT_PRESENT    /* pci_enable_atomic_ops_to_root(): answers -EINVAL */
#undef NV_PCI_REBAR_GET_POSSIBLE_SIZES_PRESENT    /* BARs cannot be resized (no bridge window reassignment) */
#undef NV_VGA_TRYGET_PRESENT    /* no VGA arbiter (linux/vgaarb.h) */

/* ---- step 3, DMA and memory ---- */
#undef NV_GET_USER_PAGES_REMOTE_HAS_ARGS_TSK    /* 6.12 form (linux/mm.h; step 3) */
#undef NV_GET_USER_PAGES_REMOTE_HAS_ARGS_TSK_VMAS
#undef NV_PIN_USER_PAGES_HAS_ARGS_VMAS    /* no vmas argument since 6.5 */
#define NV_PIN_USER_PAGES_PRESENT    /* pin_user_pages() (linux/mm.h; step 3) */
#undef NV_PIN_USER_PAGES_REMOTE_HAS_ARGS_TSK_VMAS    /* no tsk (5.9) or vmas (6.5) */
#undef NV_PIN_USER_PAGES_REMOTE_HAS_ARGS_VMAS
#define NV_PIN_USER_PAGES_REMOTE_PRESENT    /* pin_user_pages_remote() (linux/mm.h; its mm_struct is step 4) */
#undef NV_SET_MEMORY_ARRAY_UC_PRESENT    /* gone from Linux; set_pages_array_*() instead */
#define NV_SET_MEMORY_UC_PRESENT    /* set_memory_uc/wc/wb() (asm/set_memory.h; step 3) */
#define NV_FLUSH_CACHE_ALL_PRESENT    /* a no-op, as Linux on x86 (asm/cacheflush.h) */
#define NV_FOR_EACH_SGTABLE_DMA_PAGE_PRESENT    /* linux/scatterlist.h */
#define NV_IOREMAP_CACHE_PRESENT    /* ioremap_cache() (asm/io.h) */
#define NV_IOREMAP_WC_PRESENT    /* ioremap_wc() (asm/io.h) */
#undef NV_PHYS_TO_DMA_PRESENT    /* in linux/dma-direct.h, not dma-mapping.h, as 6.12; the fallback is the same identity */
#define NV_SET_PAGES_ARRAY_UC_PRESENT    /* set_pages_array_uc/wc/wb() (asm/set_memory.h) */
#define NV_SET_PAGES_UC_PRESENT    /* set_pages_uc/wc/wb() (asm/set_memory.h) */

/* ---- step 4, device files and mmap ---- */
#undef NV_FOLLOW_PFN_PRESENT
#undef NV_GET_TASK_IOPRIO_PRESENT
#undef NV_PTEP_GET_PRESENT    /* only with follow_pte(), which 6.12 replaced (follow_pfnmap_start: not given) */
#undef NV_VMA_FLAGS_SET_WORD_PRESENT    /* later than 6.12 */
#undef NV_VMF_INSERT_MIXED_PRESENT    /* takes a pfn_t (linux/pfn_t.h, step 7); vm_insert_page() instead */
#define NV_VMF_INSERT_PFN_PRESENT    /* linux/mm.h (kernel/linux/vma.c) */
#define NV_VMF_INSERT_PFN_PROT_PRESENT    /* linux/mm.h: the cache bits of prot count */
#define NV_VM_FLAGS_SET_PRESENT    /* vm_flags_set() and the const vm_flags of 6.3 (linux/mm_types.h) */

/* ---- step 5, firmware, procfs, ACPI ---- */
#define NV_ASSIGN_STR_ARGUMENT_COUNT 1    /* 6.10's __assign_str(dst); tracepoints are empty (linux/tracepoint.h) */
#define NV_SHRINKER_ALLOC_PRESENT    /* linux/shrinker.h: kept, never called (no reclaim) */
#undef NV_PDE_DATA_LOWER_CASE_PRESENT    /* PDE_DATA (both spellings exist) */
#undef NV_SEQ_READ_ITER_PRESENT
#undef NV_STACK_TRACE_PRESENT
#undef NV_SYSFS_SLAB_UNLINK_PRESENT

/* ---- steps 6-7, nvidia-modeset and nvidia-drm ---- */
#undef NV_ACPI_VIDEO_BACKLIGHT_USE_NATIVE
#undef NV_ACPI_VIDEO_REGISTER_BACKLIGHT
#undef NV_APERTURE_REMOVE_CONFLICTING_DEVICES_PRESENT
#undef NV_APERTURE_REMOVE_CONFLICTING_PCI_DEVICES_PRESENT

#undef NV_DMA_FENCE_CHAIN_ALLOC_PRESENT
#undef NV_DMA_RESV_ADD_FENCE_PRESENT
#undef NV_DMA_RESV_RESERVE_FENCES_PRESENT
#undef NV_DRM_APERTURE_REMOVE_CONFLICTING_FRAMEBUFFERS_PRESENT
#undef NV_DRM_APERTURE_REMOVE_CONFLICTING_PCI_FRAMEBUFFERS_PRESENT
#undef NV_DRM_ATOMIC_HELPER_CONNECTOR_STATE_INIT
#undef NV_DRM_ATOMIC_HELPER_CRTC_STATE_INIT
#undef NV_DRM_ATOMIC_HELPER_LEGACY_GAMMA_SET_PRESENT
#undef NV_DRM_ATOMIC_HELPER_PLANE_STATE_INIT
#undef NV_DRM_CLIENT_SETUP_PRESENT
#undef NV_DRM_CONNECTOR_ATTACH_BROADCAST_RGB_PROPERTY_PRESENT
#undef NV_DRM_CONNECTOR_ATTACH_CONTENT_PROTECTION_PROPERTY_PRESENT
#undef NV_DRM_CONNECTOR_ATTACH_HDR_OUTPUT_METADATA_PROPERTY_PRESENT
#undef NV_DRM_CONNECTOR_FOR_EACH_POSSIBLE_ENCODER_ARGUMENT_COUNT
#undef NV_DRM_CONNECTOR_FUNCS_HAVE_MODE_IN_NAME
#undef NV_DRM_CONNECTOR_HAS_VRR_CAPABLE_PROPERTY
#undef NV_DRM_FBDEV_GENERIC_SETUP_PRESENT
#undef NV_DRM_FBDEV_TTM_SETUP_PRESENT
#undef NV_DRM_FILE_GET_MASTER_PRESENT
#undef NV_DRM_GEM_OBJECT_PUT_UNLOCK_PRESENT
#undef NV_DRM_GEM_PRIME_MMAP_PRESENT
#undef NV_DRM_HDCP_UPDATE_CONTENT_PROTECTION_PRESENT
#undef NV_DRM_MODESET_LOCK_ALL_END_ARGUMENT_COUNT
#undef NV_DRM_PLANE_CREATE_COLOR_PROPERTIES_PRESENT
#undef NV_DRM_SYSFS_CONNECTOR_PROPERTY_EVENT_PRESENT
#undef NV_DRM_SYSFS_CONNECTOR_STATUS_EVENT_PRESENT
#undef NV_GET_BACKLIGHT_DEVICE_BY_NAME_PRESENT
#undef NV_I2C_NEW_CLIENT_DEVICE_PRESENT

/* ---- step 8, nvidia-uvm ---- */
#undef NV_ADD_MEMORY_DRIVER_MANAGED_PRESENT
#undef NV_EGM_MODULE_HELPER_API_PRESENT
#undef NV_FOLIO_TEST_SWAPCACHE_PRESENT
#undef NV_IOMMU_IS_DMA_DOMAIN_PRESENT
#undef NV_MIGRATE_DEVICE_RANGE_PRESENT
#undef NV_OFFLINE_AND_REMOVE_MEMORY_PRESENT
#undef NV_PAGE_PGMAP_PRESENT
#undef NV_PFN_IS_MAP_MEMORY_PRESENT
#undef NV_SG_ALLOC_TABLE_FROM_PAGES_SEGMENT_PRESENT

#undef NV_USE_DMA_IOMMU_PRESENT
#undef NV_VMA_IS_HUGETLB_PRESENT

/* ---- SoC (Tegra): never ---- */
#undef NV_CC_PLATFORM_PRESENT
#undef NV_DEVM_CLK_BULK_GET_ALL_PRESENT
#undef NV_DEVM_ICC_GET_PRESENT
#undef NV_ICC_GET_PRESENT
#undef NV_ICC_PUT_PRESENT
#undef NV_ICC_SET_BW_PRESENT
#undef NV_NVHOST_DMA_FENCE_UNPACK_PRESENT
#undef NV_OF_DMA_CONFIGURE_ARGUMENT_COUNT
#undef NV_PM_DOMAIN_AVAILABLE
#undef NV_THERMAL_BIND_CDEV_TO_TRIP_PRESENT
#undef NV_THERMAL_UNBIND_CDEV_FROM_TRIP_PRESENT
#undef NV_THERMAL_ZONE_FOR_EACH_TRIP_PRESENT
#undef NV_UPDATE_DEVFREQ_PRESENT

/* ---- virt (vGPU, Xen, Hyper-V, CXL, confidential computing): never ---- */
#undef NV_CRYPTO_TFM_CTX_ALIGNED_PRESENT
#undef NV_HV_GET_ISOLATION_TYPE
#undef NV_IOASID_GET_PRESENT
#undef NV_MDEV_FROM_DEV_PRESENT
#undef NV_MDEV_GET_TYPE_GROUP_ID_PRESENT
#undef NV_MDEV_PARENT_DEV_PRESENT
#undef NV_MDEV_SET_IOMMU_DEVICE_PRESENT
#undef NV_MDEV_UUID_PRESENT
#undef NV_MM_PASID_DROP_PRESENT
#undef NV_PCIE_IS_CXL_PRESENT
#undef NV_VFIO_ALLOC_DEVICE_PRESENT
#undef NV_VFIO_FREE_DEVICE_PRESENT
#undef NV_VFIO_PIN_PAGES_HAS_PAGES_ARG
#undef NV_VFIO_PIN_PAGES_HAS_VFIO_DEVICE_ARG
#undef NV_VFIO_REGISTER_EMULATED_IOMMU_DEV_PRESENT
#undef NV_VFIO_UNINIT_GROUP_DEV_PRESENT
#undef NV_XEN_IOEMU_INJECT_MSI

#endif

/*
 * conftest/headers.h: NVIDIA's "headers" conftest answers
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
#ifndef _LKPI_NV_CONFTEST_HEADERS_H
#define _LKPI_NV_CONFTEST_HEADERS_H

/* ---- step 1, linuxkpi base: answered ---- */
#undef NV_ASM_CPUFEATURE_H_PRESENT    /* not shipped */
#undef NV_ASM_SYSTEM_H_PRESENT    /* gone from Linux long ago */
#define NV_GENERATED_AUTOCONF_H_PRESENT    /* kernel/linux/include/generated/autoconf.h */
#undef NV_GENERATED_COMPILE_H_PRESENT    /* not needed */
#define NV_GENERATED_UTSRELEASE_H_PRESENT    /* kernel/linux/include/generated/utsrelease.h */
#undef NV_LINUX_SLUB_DEF_H_PRESENT    /* kmem_cache is the linuxkpi's own (kernel/linux/mem.c) */
#define NV_LINUX_STDARG_H_PRESENT    /* the compiler's stdarg.h */

/* ---- step 3, DMA and memory ---- */
#define NV_ASM_SET_MEMORY_H_PRESENT    /* <asm/set_memory.h> (step 3) */
#define NV_ASM_PGTABLE_TYPES_H_PRESENT    /* <asm/pgtable_types.h>: pgprot_t, PAGE_KERNEL* */
#undef NV_LINUX_DMA_DIRECT_H_PRESENT    /* <linux/dma-direct.h>: only nvidia-uvm asks (step 8) */
#define NV_LINUX_DMA_MAP_OPS_H_PRESENT    /* <linux/dma-map-ops.h>: get_dma_ops() is NULL (dma-direct) */
#undef NV_LINUX_PFN_T_H_PRESENT    /* <linux/pfn_t.h>: only nvidia-drm asks (step 7) */

/* ---- steps 6-7, nvidia-modeset and nvidia-drm ---- */
#undef NV_DRM_CLIENTS_DRM_CLIENT_SETUP_H_PRESENT    /* <drm/clients/drm_client_setup.h> */
#undef NV_DRM_CLIENTS_DRM_FBDEV_HELPER_H_PRESENT    /* <drm/clients/drm_fbdev_helper.h> */
#undef NV_DRM_DISPLAY_DRM_HDCP_HELPER_H_PRESENT    /* <drm/display/drm_hdcp_helper.h> */
#undef NV_DRM_DISPLAY_DRM_HDCP_H_PRESENT    /* <drm/display/drm_hdcp.h> */
#undef NV_DRM_DRMP_H_PRESENT    /* <drm/drmP.h> */
#undef NV_DRM_DRM_APERTURE_H_PRESENT    /* <drm/drm_aperture.h> */
#undef NV_DRM_DRM_ATOMIC_STATE_HELPER_H_PRESENT    /* <drm/drm_atomic_state_helper.h> */
#undef NV_DRM_DRM_ATOMIC_UAPI_H_PRESENT    /* <drm/drm_atomic_uapi.h> */
#undef NV_DRM_DRM_CLIENT_SETUP_H_PRESENT    /* <drm/drm_client_setup.h> */
#undef NV_DRM_DRM_COLOROP_H_PRESENT    /* <drm/drm_colorop.h> */
#undef NV_DRM_DRM_FBDEV_GENERIC_H_PRESENT    /* <drm/drm_fbdev_generic.h> */
#undef NV_DRM_DRM_FBDEV_TTM_H_PRESENT    /* <drm/drm_fbdev_ttm.h> */
#undef NV_DRM_DRM_HDCP_H_PRESENT    /* <drm/drm_hdcp.h> */
#undef NV_DRM_DRM_PROBE_HELPER_H_PRESENT    /* <drm/drm_probe_helper.h> */
#undef NV_LINUX_APERTURE_H_PRESENT    /* <linux/aperture.h> */
#undef NV_LINUX_DMA_RESV_H_PRESENT    /* <linux/dma-resv.h> */
#undef NV_LINUX_FENCE_H_PRESENT    /* <linux/fence.h> */
#undef NV_LINUX_IOSYS_MAP_H_PRESENT    /* <linux/iosys-map.h> */
#undef NV_LINUX_SYSFB_H_PRESENT    /* <linux/sysfb.h> */
#undef NV_SOUND_HDA_CODEC_H_PRESENT    /* <sound/hda_codec.h> */

/* ---- step 8, nvidia-uvm ---- */
#undef NV_LINUX_IOMMU_DMA_H_PRESENT    /* <linux/iommu-dma.h> */
#undef NV_LINUX_NVGRACE_EGM_H_PRESENT    /* <linux/nvgrace-egm.h> */

/* ---- SoC (Tegra): never ---- */
#undef NV_DT_BINDINGS_INTERCONNECT_TEGRA_ICC_ID_H_PRESENT    /* <dt-bindings/interconnect/tegra_icc_id.h> */
#undef NV_LINUX_CC_PLATFORM_H_PRESENT    /* <linux/cc_platform.h> */
#undef NV_LINUX_HOST1X_NEXT_H_PRESENT    /* <linux/host1x-next.h> */
#undef NV_LINUX_INTERCONNECT_H_PRESENT    /* <linux/interconnect.h> */
#undef NV_LINUX_NVHOST_H_PRESENT    /* <linux/nvhost.h> */
#undef NV_LINUX_NVHOST_T194_H_PRESENT    /* <linux/nvhost_t194.h> */
#undef NV_LINUX_OF_GPIO_H_PRESENT    /* <linux/of_gpio.h> */
#undef NV_LINUX_PLATFORM_TEGRA_DCE_DCE_CLIENT_IPC_H_PRESENT    /* <linux/platform/tegra/dce/dce-client-ipc.h> */
#undef NV_LINUX_PLATFORM_TEGRA_MC_UTILS_H_PRESENT    /* <linux/platform/tegra/mc_utils.h> */
#undef NV_SOC_TEGRA_TEGRA_BPMP_H_PRESENT    /* <soc/tegra/tegra_bpmp.h> */

/* ---- virt (vGPU, Xen, Hyper-V, CXL, confidential computing): never ---- */
#undef NV_ASM_MSHYPERV_H_PRESENT    /* <asm/mshyperv.h> */
#undef NV_CRYPTO_SIG_H_PRESENT    /* <crypto/sig.h> */
#undef NV_CXL_CXL_H_PRESENT    /* <cxl/cxl.h> */
#undef NV_CXL_PCI_H_PRESENT    /* <cxl/pci.h> */
#undef NV_LINUX_IOASID_H_PRESENT    /* <linux/ioasid.h> */
#undef NV_LINUX_VFIO_PCI_CORE_H_PRESENT    /* <linux/vfio_pci_core.h> */
#undef NV_XEN_IOEMU_H_PRESENT    /* <xen/ioemu.h> */

#endif

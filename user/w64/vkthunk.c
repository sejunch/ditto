/*
 * Made by tools/vkgen.c from vulkan_core.h (Vulkan-Headers 1.3.275); do not edit.
 * Each Vulkan command a Windows program calls, passed to the Linux loader:
 * see tools/vkgen.c and user/w64/vulkan.c.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stddef.h>
#include <stdint.h>

#include "vk.h"

const char *const vk_cmd_names[VK_NCMDS] = {
    "vkVoidFunction",
    "vkCreateInstance",
    "vkDestroyInstance",
    "vkEnumeratePhysicalDevices",
    "vkGetPhysicalDeviceFeatures",
    "vkGetPhysicalDeviceFormatProperties",
    "vkGetPhysicalDeviceImageFormatProperties",
    "vkGetPhysicalDeviceProperties",
    "vkGetPhysicalDeviceQueueFamilyProperties",
    "vkGetPhysicalDeviceMemoryProperties",
    "vkGetInstanceProcAddr",
    "vkGetDeviceProcAddr",
    "vkCreateDevice",
    "vkDestroyDevice",
    "vkEnumerateInstanceExtensionProperties",
    "vkEnumerateDeviceExtensionProperties",
    "vkEnumerateInstanceLayerProperties",
    "vkEnumerateDeviceLayerProperties",
    "vkGetDeviceQueue",
    "vkQueueSubmit",
    "vkQueueWaitIdle",
    "vkDeviceWaitIdle",
    "vkAllocateMemory",
    "vkFreeMemory",
    "vkMapMemory",
    "vkUnmapMemory",
    "vkFlushMappedMemoryRanges",
    "vkInvalidateMappedMemoryRanges",
    "vkGetDeviceMemoryCommitment",
    "vkBindBufferMemory",
    "vkBindImageMemory",
    "vkGetBufferMemoryRequirements",
    "vkGetImageMemoryRequirements",
    "vkGetImageSparseMemoryRequirements",
    "vkGetPhysicalDeviceSparseImageFormatProperties",
    "vkQueueBindSparse",
    "vkCreateFence",
    "vkDestroyFence",
    "vkResetFences",
    "vkGetFenceStatus",
    "vkWaitForFences",
    "vkCreateSemaphore",
    "vkDestroySemaphore",
    "vkCreateEvent",
    "vkDestroyEvent",
    "vkGetEventStatus",
    "vkSetEvent",
    "vkResetEvent",
    "vkCreateQueryPool",
    "vkDestroyQueryPool",
    "vkGetQueryPoolResults",
    "vkCreateBuffer",
    "vkDestroyBuffer",
    "vkCreateBufferView",
    "vkDestroyBufferView",
    "vkCreateImage",
    "vkDestroyImage",
    "vkGetImageSubresourceLayout",
    "vkCreateImageView",
    "vkDestroyImageView",
    "vkCreateShaderModule",
    "vkDestroyShaderModule",
    "vkCreatePipelineCache",
    "vkDestroyPipelineCache",
    "vkGetPipelineCacheData",
    "vkMergePipelineCaches",
    "vkCreateGraphicsPipelines",
    "vkCreateComputePipelines",
    "vkDestroyPipeline",
    "vkCreatePipelineLayout",
    "vkDestroyPipelineLayout",
    "vkCreateSampler",
    "vkDestroySampler",
    "vkCreateDescriptorSetLayout",
    "vkDestroyDescriptorSetLayout",
    "vkCreateDescriptorPool",
    "vkDestroyDescriptorPool",
    "vkResetDescriptorPool",
    "vkAllocateDescriptorSets",
    "vkFreeDescriptorSets",
    "vkUpdateDescriptorSets",
    "vkCreateFramebuffer",
    "vkDestroyFramebuffer",
    "vkCreateRenderPass",
    "vkDestroyRenderPass",
    "vkGetRenderAreaGranularity",
    "vkCreateCommandPool",
    "vkDestroyCommandPool",
    "vkResetCommandPool",
    "vkAllocateCommandBuffers",
    "vkFreeCommandBuffers",
    "vkBeginCommandBuffer",
    "vkEndCommandBuffer",
    "vkResetCommandBuffer",
    "vkCmdBindPipeline",
    "vkCmdSetViewport",
    "vkCmdSetScissor",
    "vkCmdSetLineWidth",
    "vkCmdSetDepthBias",
    "vkCmdSetBlendConstants",
    "vkCmdSetDepthBounds",
    "vkCmdSetStencilCompareMask",
    "vkCmdSetStencilWriteMask",
    "vkCmdSetStencilReference",
    "vkCmdBindDescriptorSets",
    "vkCmdBindIndexBuffer",
    "vkCmdBindVertexBuffers",
    "vkCmdDraw",
    "vkCmdDrawIndexed",
    "vkCmdDrawIndirect",
    "vkCmdDrawIndexedIndirect",
    "vkCmdDispatch",
    "vkCmdDispatchIndirect",
    "vkCmdCopyBuffer",
    "vkCmdCopyImage",
    "vkCmdBlitImage",
    "vkCmdCopyBufferToImage",
    "vkCmdCopyImageToBuffer",
    "vkCmdUpdateBuffer",
    "vkCmdFillBuffer",
    "vkCmdClearColorImage",
    "vkCmdClearDepthStencilImage",
    "vkCmdClearAttachments",
    "vkCmdResolveImage",
    "vkCmdSetEvent",
    "vkCmdResetEvent",
    "vkCmdWaitEvents",
    "vkCmdPipelineBarrier",
    "vkCmdBeginQuery",
    "vkCmdEndQuery",
    "vkCmdResetQueryPool",
    "vkCmdWriteTimestamp",
    "vkCmdCopyQueryPoolResults",
    "vkCmdPushConstants",
    "vkCmdBeginRenderPass",
    "vkCmdNextSubpass",
    "vkCmdEndRenderPass",
    "vkCmdExecuteCommands",
    "vkEnumerateInstanceVersion",
    "vkBindBufferMemory2",
    "vkBindImageMemory2",
    "vkGetDeviceGroupPeerMemoryFeatures",
    "vkCmdSetDeviceMask",
    "vkCmdDispatchBase",
    "vkEnumeratePhysicalDeviceGroups",
    "vkGetImageMemoryRequirements2",
    "vkGetBufferMemoryRequirements2",
    "vkGetImageSparseMemoryRequirements2",
    "vkGetPhysicalDeviceFeatures2",
    "vkGetPhysicalDeviceProperties2",
    "vkGetPhysicalDeviceFormatProperties2",
    "vkGetPhysicalDeviceImageFormatProperties2",
    "vkGetPhysicalDeviceQueueFamilyProperties2",
    "vkGetPhysicalDeviceMemoryProperties2",
    "vkGetPhysicalDeviceSparseImageFormatProperties2",
    "vkTrimCommandPool",
    "vkGetDeviceQueue2",
    "vkCreateSamplerYcbcrConversion",
    "vkDestroySamplerYcbcrConversion",
    "vkCreateDescriptorUpdateTemplate",
    "vkDestroyDescriptorUpdateTemplate",
    "vkUpdateDescriptorSetWithTemplate",
    "vkGetPhysicalDeviceExternalBufferProperties",
    "vkGetPhysicalDeviceExternalFenceProperties",
    "vkGetPhysicalDeviceExternalSemaphoreProperties",
    "vkGetDescriptorSetLayoutSupport",
    "vkCmdDrawIndirectCount",
    "vkCmdDrawIndexedIndirectCount",
    "vkCreateRenderPass2",
    "vkCmdBeginRenderPass2",
    "vkCmdNextSubpass2",
    "vkCmdEndRenderPass2",
    "vkResetQueryPool",
    "vkGetSemaphoreCounterValue",
    "vkWaitSemaphores",
    "vkSignalSemaphore",
    "vkGetBufferDeviceAddress",
    "vkGetBufferOpaqueCaptureAddress",
    "vkGetDeviceMemoryOpaqueCaptureAddress",
    "vkGetPhysicalDeviceToolProperties",
    "vkCreatePrivateDataSlot",
    "vkDestroyPrivateDataSlot",
    "vkSetPrivateData",
    "vkGetPrivateData",
    "vkCmdSetEvent2",
    "vkCmdResetEvent2",
    "vkCmdWaitEvents2",
    "vkCmdPipelineBarrier2",
    "vkCmdWriteTimestamp2",
    "vkQueueSubmit2",
    "vkCmdCopyBuffer2",
    "vkCmdCopyImage2",
    "vkCmdCopyBufferToImage2",
    "vkCmdCopyImageToBuffer2",
    "vkCmdBlitImage2",
    "vkCmdResolveImage2",
    "vkCmdBeginRendering",
    "vkCmdEndRendering",
    "vkCmdSetCullMode",
    "vkCmdSetFrontFace",
    "vkCmdSetPrimitiveTopology",
    "vkCmdSetViewportWithCount",
    "vkCmdSetScissorWithCount",
    "vkCmdBindVertexBuffers2",
    "vkCmdSetDepthTestEnable",
    "vkCmdSetDepthWriteEnable",
    "vkCmdSetDepthCompareOp",
    "vkCmdSetDepthBoundsTestEnable",
    "vkCmdSetStencilTestEnable",
    "vkCmdSetStencilOp",
    "vkCmdSetRasterizerDiscardEnable",
    "vkCmdSetDepthBiasEnable",
    "vkCmdSetPrimitiveRestartEnable",
    "vkGetDeviceBufferMemoryRequirements",
    "vkGetDeviceImageMemoryRequirements",
    "vkGetDeviceImageSparseMemoryRequirements",
    "vkDestroySurfaceKHR",
    "vkGetPhysicalDeviceSurfaceSupportKHR",
    "vkGetPhysicalDeviceSurfaceCapabilitiesKHR",
    "vkGetPhysicalDeviceSurfaceFormatsKHR",
    "vkGetPhysicalDeviceSurfacePresentModesKHR",
    "vkCreateSwapchainKHR",
    "vkDestroySwapchainKHR",
    "vkGetSwapchainImagesKHR",
    "vkAcquireNextImageKHR",
    "vkQueuePresentKHR",
    "vkGetDeviceGroupPresentCapabilitiesKHR",
    "vkGetDeviceGroupSurfacePresentModesKHR",
    "vkGetPhysicalDevicePresentRectanglesKHR",
    "vkAcquireNextImage2KHR",
    "vkGetPhysicalDeviceDisplayPropertiesKHR",
    "vkGetPhysicalDeviceDisplayPlanePropertiesKHR",
    "vkGetDisplayPlaneSupportedDisplaysKHR",
    "vkGetDisplayModePropertiesKHR",
    "vkCreateDisplayModeKHR",
    "vkGetDisplayPlaneCapabilitiesKHR",
    "vkCreateDisplayPlaneSurfaceKHR",
    "vkCreateSharedSwapchainsKHR",
    "vkGetPhysicalDeviceVideoCapabilitiesKHR",
    "vkGetPhysicalDeviceVideoFormatPropertiesKHR",
    "vkCreateVideoSessionKHR",
    "vkDestroyVideoSessionKHR",
    "vkGetVideoSessionMemoryRequirementsKHR",
    "vkBindVideoSessionMemoryKHR",
    "vkCreateVideoSessionParametersKHR",
    "vkUpdateVideoSessionParametersKHR",
    "vkDestroyVideoSessionParametersKHR",
    "vkCmdBeginVideoCodingKHR",
    "vkCmdEndVideoCodingKHR",
    "vkCmdControlVideoCodingKHR",
    "vkCmdDecodeVideoKHR",
    "vkCmdBeginRenderingKHR",
    "vkCmdEndRenderingKHR",
    "vkGetPhysicalDeviceFeatures2KHR",
    "vkGetPhysicalDeviceProperties2KHR",
    "vkGetPhysicalDeviceFormatProperties2KHR",
    "vkGetPhysicalDeviceImageFormatProperties2KHR",
    "vkGetPhysicalDeviceQueueFamilyProperties2KHR",
    "vkGetPhysicalDeviceMemoryProperties2KHR",
    "vkGetPhysicalDeviceSparseImageFormatProperties2KHR",
    "vkGetDeviceGroupPeerMemoryFeaturesKHR",
    "vkCmdSetDeviceMaskKHR",
    "vkCmdDispatchBaseKHR",
    "vkTrimCommandPoolKHR",
    "vkEnumeratePhysicalDeviceGroupsKHR",
    "vkGetPhysicalDeviceExternalBufferPropertiesKHR",
    "vkGetMemoryFdKHR",
    "vkGetMemoryFdPropertiesKHR",
    "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR",
    "vkImportSemaphoreFdKHR",
    "vkGetSemaphoreFdKHR",
    "vkCmdPushDescriptorSetKHR",
    "vkCmdPushDescriptorSetWithTemplateKHR",
    "vkCreateDescriptorUpdateTemplateKHR",
    "vkDestroyDescriptorUpdateTemplateKHR",
    "vkUpdateDescriptorSetWithTemplateKHR",
    "vkCreateRenderPass2KHR",
    "vkCmdBeginRenderPass2KHR",
    "vkCmdNextSubpass2KHR",
    "vkCmdEndRenderPass2KHR",
    "vkGetSwapchainStatusKHR",
    "vkGetPhysicalDeviceExternalFencePropertiesKHR",
    "vkImportFenceFdKHR",
    "vkGetFenceFdKHR",
    "vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR",
    "vkGetPhysicalDeviceQueueFamilyPerformanceQueryPassesKHR",
    "vkAcquireProfilingLockKHR",
    "vkReleaseProfilingLockKHR",
    "vkGetPhysicalDeviceSurfaceCapabilities2KHR",
    "vkGetPhysicalDeviceSurfaceFormats2KHR",
    "vkGetPhysicalDeviceDisplayProperties2KHR",
    "vkGetPhysicalDeviceDisplayPlaneProperties2KHR",
    "vkGetDisplayModeProperties2KHR",
    "vkGetDisplayPlaneCapabilities2KHR",
    "vkGetImageMemoryRequirements2KHR",
    "vkGetBufferMemoryRequirements2KHR",
    "vkGetImageSparseMemoryRequirements2KHR",
    "vkCreateSamplerYcbcrConversionKHR",
    "vkDestroySamplerYcbcrConversionKHR",
    "vkBindBufferMemory2KHR",
    "vkBindImageMemory2KHR",
    "vkGetDescriptorSetLayoutSupportKHR",
    "vkCmdDrawIndirectCountKHR",
    "vkCmdDrawIndexedIndirectCountKHR",
    "vkGetSemaphoreCounterValueKHR",
    "vkWaitSemaphoresKHR",
    "vkSignalSemaphoreKHR",
    "vkGetPhysicalDeviceFragmentShadingRatesKHR",
    "vkCmdSetFragmentShadingRateKHR",
    "vkWaitForPresentKHR",
    "vkGetBufferDeviceAddressKHR",
    "vkGetBufferOpaqueCaptureAddressKHR",
    "vkGetDeviceMemoryOpaqueCaptureAddressKHR",
    "vkCreateDeferredOperationKHR",
    "vkDestroyDeferredOperationKHR",
    "vkGetDeferredOperationMaxConcurrencyKHR",
    "vkGetDeferredOperationResultKHR",
    "vkDeferredOperationJoinKHR",
    "vkGetPipelineExecutablePropertiesKHR",
    "vkGetPipelineExecutableStatisticsKHR",
    "vkGetPipelineExecutableInternalRepresentationsKHR",
    "vkMapMemory2KHR",
    "vkUnmapMemory2KHR",
    "vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR",
    "vkGetEncodedVideoSessionParametersKHR",
    "vkCmdEncodeVideoKHR",
    "vkCmdSetEvent2KHR",
    "vkCmdResetEvent2KHR",
    "vkCmdWaitEvents2KHR",
    "vkCmdPipelineBarrier2KHR",
    "vkCmdWriteTimestamp2KHR",
    "vkQueueSubmit2KHR",
    "vkCmdWriteBufferMarker2AMD",
    "vkGetQueueCheckpointData2NV",
    "vkCmdCopyBuffer2KHR",
    "vkCmdCopyImage2KHR",
    "vkCmdCopyBufferToImage2KHR",
    "vkCmdCopyImageToBuffer2KHR",
    "vkCmdBlitImage2KHR",
    "vkCmdResolveImage2KHR",
    "vkCmdTraceRaysIndirect2KHR",
    "vkGetDeviceBufferMemoryRequirementsKHR",
    "vkGetDeviceImageMemoryRequirementsKHR",
    "vkGetDeviceImageSparseMemoryRequirementsKHR",
    "vkCmdBindIndexBuffer2KHR",
    "vkGetRenderingAreaGranularityKHR",
    "vkGetDeviceImageSubresourceLayoutKHR",
    "vkGetImageSubresourceLayout2KHR",
    "vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR",
    "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR",
    "vkGetCalibratedTimestampsKHR",
    "vkCmdBindDescriptorSets2KHR",
    "vkCmdPushConstants2KHR",
    "vkCmdPushDescriptorSet2KHR",
    "vkCmdPushDescriptorSetWithTemplate2KHR",
    "vkCmdSetDescriptorBufferOffsets2EXT",
    "vkCmdBindDescriptorBufferEmbeddedSamplers2EXT",
    "vkCreateDebugReportCallbackEXT",
    "vkDestroyDebugReportCallbackEXT",
    "vkDebugReportMessageEXT",
    "vkDebugMarkerSetObjectTagEXT",
    "vkDebugMarkerSetObjectNameEXT",
    "vkCmdDebugMarkerBeginEXT",
    "vkCmdDebugMarkerEndEXT",
    "vkCmdDebugMarkerInsertEXT",
    "vkCmdBindTransformFeedbackBuffersEXT",
    "vkCmdBeginTransformFeedbackEXT",
    "vkCmdEndTransformFeedbackEXT",
    "vkCmdBeginQueryIndexedEXT",
    "vkCmdEndQueryIndexedEXT",
    "vkCmdDrawIndirectByteCountEXT",
    "vkCreateCuModuleNVX",
    "vkCreateCuFunctionNVX",
    "vkDestroyCuModuleNVX",
    "vkDestroyCuFunctionNVX",
    "vkCmdCuLaunchKernelNVX",
    "vkGetImageViewHandleNVX",
    "vkGetImageViewAddressNVX",
    "vkCmdDrawIndirectCountAMD",
    "vkCmdDrawIndexedIndirectCountAMD",
    "vkGetShaderInfoAMD",
    "vkGetPhysicalDeviceExternalImageFormatPropertiesNV",
    "vkCmdBeginConditionalRenderingEXT",
    "vkCmdEndConditionalRenderingEXT",
    "vkCmdSetViewportWScalingNV",
    "vkReleaseDisplayEXT",
    "vkGetPhysicalDeviceSurfaceCapabilities2EXT",
    "vkDisplayPowerControlEXT",
    "vkRegisterDeviceEventEXT",
    "vkRegisterDisplayEventEXT",
    "vkGetSwapchainCounterEXT",
    "vkGetRefreshCycleDurationGOOGLE",
    "vkGetPastPresentationTimingGOOGLE",
    "vkCmdSetDiscardRectangleEXT",
    "vkCmdSetDiscardRectangleEnableEXT",
    "vkCmdSetDiscardRectangleModeEXT",
    "vkSetHdrMetadataEXT",
    "vkSetDebugUtilsObjectNameEXT",
    "vkSetDebugUtilsObjectTagEXT",
    "vkQueueBeginDebugUtilsLabelEXT",
    "vkQueueEndDebugUtilsLabelEXT",
    "vkQueueInsertDebugUtilsLabelEXT",
    "vkCmdBeginDebugUtilsLabelEXT",
    "vkCmdEndDebugUtilsLabelEXT",
    "vkCmdInsertDebugUtilsLabelEXT",
    "vkCreateDebugUtilsMessengerEXT",
    "vkDestroyDebugUtilsMessengerEXT",
    "vkSubmitDebugUtilsMessageEXT",
    "vkCmdSetSampleLocationsEXT",
    "vkGetPhysicalDeviceMultisamplePropertiesEXT",
    "vkGetImageDrmFormatModifierPropertiesEXT",
    "vkCreateValidationCacheEXT",
    "vkDestroyValidationCacheEXT",
    "vkMergeValidationCachesEXT",
    "vkGetValidationCacheDataEXT",
    "vkCmdBindShadingRateImageNV",
    "vkCmdSetViewportShadingRatePaletteNV",
    "vkCmdSetCoarseSampleOrderNV",
    "vkCreateAccelerationStructureNV",
    "vkDestroyAccelerationStructureNV",
    "vkGetAccelerationStructureMemoryRequirementsNV",
    "vkBindAccelerationStructureMemoryNV",
    "vkCmdBuildAccelerationStructureNV",
    "vkCmdCopyAccelerationStructureNV",
    "vkCmdTraceRaysNV",
    "vkCreateRayTracingPipelinesNV",
    "vkGetRayTracingShaderGroupHandlesKHR",
    "vkGetRayTracingShaderGroupHandlesNV",
    "vkGetAccelerationStructureHandleNV",
    "vkCmdWriteAccelerationStructuresPropertiesNV",
    "vkCompileDeferredNV",
    "vkGetMemoryHostPointerPropertiesEXT",
    "vkCmdWriteBufferMarkerAMD",
    "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT",
    "vkGetCalibratedTimestampsEXT",
    "vkCmdDrawMeshTasksNV",
    "vkCmdDrawMeshTasksIndirectNV",
    "vkCmdDrawMeshTasksIndirectCountNV",
    "vkCmdSetExclusiveScissorEnableNV",
    "vkCmdSetExclusiveScissorNV",
    "vkCmdSetCheckpointNV",
    "vkGetQueueCheckpointDataNV",
    "vkInitializePerformanceApiINTEL",
    "vkUninitializePerformanceApiINTEL",
    "vkCmdSetPerformanceMarkerINTEL",
    "vkCmdSetPerformanceStreamMarkerINTEL",
    "vkCmdSetPerformanceOverrideINTEL",
    "vkAcquirePerformanceConfigurationINTEL",
    "vkReleasePerformanceConfigurationINTEL",
    "vkQueueSetPerformanceConfigurationINTEL",
    "vkGetPerformanceParameterINTEL",
    "vkSetLocalDimmingAMD",
    "vkGetBufferDeviceAddressEXT",
    "vkGetPhysicalDeviceToolPropertiesEXT",
    "vkGetPhysicalDeviceCooperativeMatrixPropertiesNV",
    "vkGetPhysicalDeviceSupportedFramebufferMixedSamplesCombinationsNV",
    "vkCreateHeadlessSurfaceEXT",
    "vkCmdSetLineStippleEXT",
    "vkResetQueryPoolEXT",
    "vkCmdSetCullModeEXT",
    "vkCmdSetFrontFaceEXT",
    "vkCmdSetPrimitiveTopologyEXT",
    "vkCmdSetViewportWithCountEXT",
    "vkCmdSetScissorWithCountEXT",
    "vkCmdBindVertexBuffers2EXT",
    "vkCmdSetDepthTestEnableEXT",
    "vkCmdSetDepthWriteEnableEXT",
    "vkCmdSetDepthCompareOpEXT",
    "vkCmdSetDepthBoundsTestEnableEXT",
    "vkCmdSetStencilTestEnableEXT",
    "vkCmdSetStencilOpEXT",
    "vkCopyMemoryToImageEXT",
    "vkCopyImageToMemoryEXT",
    "vkCopyImageToImageEXT",
    "vkTransitionImageLayoutEXT",
    "vkGetImageSubresourceLayout2EXT",
    "vkReleaseSwapchainImagesEXT",
    "vkGetGeneratedCommandsMemoryRequirementsNV",
    "vkCmdPreprocessGeneratedCommandsNV",
    "vkCmdExecuteGeneratedCommandsNV",
    "vkCmdBindPipelineShaderGroupNV",
    "vkCreateIndirectCommandsLayoutNV",
    "vkDestroyIndirectCommandsLayoutNV",
    "vkCmdSetDepthBias2EXT",
    "vkAcquireDrmDisplayEXT",
    "vkGetDrmDisplayEXT",
    "vkCreatePrivateDataSlotEXT",
    "vkDestroyPrivateDataSlotEXT",
    "vkSetPrivateDataEXT",
    "vkGetPrivateDataEXT",
    "vkCreateCudaModuleNV",
    "vkGetCudaModuleCacheNV",
    "vkCreateCudaFunctionNV",
    "vkDestroyCudaModuleNV",
    "vkDestroyCudaFunctionNV",
    "vkCmdCudaLaunchKernelNV",
    "vkGetDescriptorSetLayoutSizeEXT",
    "vkGetDescriptorSetLayoutBindingOffsetEXT",
    "vkGetDescriptorEXT",
    "vkCmdBindDescriptorBuffersEXT",
    "vkCmdSetDescriptorBufferOffsetsEXT",
    "vkCmdBindDescriptorBufferEmbeddedSamplersEXT",
    "vkGetBufferOpaqueCaptureDescriptorDataEXT",
    "vkGetImageOpaqueCaptureDescriptorDataEXT",
    "vkGetImageViewOpaqueCaptureDescriptorDataEXT",
    "vkGetSamplerOpaqueCaptureDescriptorDataEXT",
    "vkGetAccelerationStructureOpaqueCaptureDescriptorDataEXT",
    "vkCmdSetFragmentShadingRateEnumNV",
    "vkGetDeviceFaultInfoEXT",
    "vkCmdSetVertexInputEXT",
    "vkGetDeviceSubpassShadingMaxWorkgroupSizeHUAWEI",
    "vkCmdSubpassShadingHUAWEI",
    "vkCmdBindInvocationMaskHUAWEI",
    "vkGetMemoryRemoteAddressNV",
    "vkGetPipelinePropertiesEXT",
    "vkCmdSetPatchControlPointsEXT",
    "vkCmdSetRasterizerDiscardEnableEXT",
    "vkCmdSetDepthBiasEnableEXT",
    "vkCmdSetLogicOpEXT",
    "vkCmdSetPrimitiveRestartEnableEXT",
    "vkCmdSetColorWriteEnableEXT",
    "vkCmdDrawMultiEXT",
    "vkCmdDrawMultiIndexedEXT",
    "vkCreateMicromapEXT",
    "vkDestroyMicromapEXT",
    "vkCmdBuildMicromapsEXT",
    "vkBuildMicromapsEXT",
    "vkCopyMicromapEXT",
    "vkCopyMicromapToMemoryEXT",
    "vkCopyMemoryToMicromapEXT",
    "vkWriteMicromapsPropertiesEXT",
    "vkCmdCopyMicromapEXT",
    "vkCmdCopyMicromapToMemoryEXT",
    "vkCmdCopyMemoryToMicromapEXT",
    "vkCmdWriteMicromapsPropertiesEXT",
    "vkGetDeviceMicromapCompatibilityEXT",
    "vkGetMicromapBuildSizesEXT",
    "vkCmdDrawClusterHUAWEI",
    "vkCmdDrawClusterIndirectHUAWEI",
    "vkSetDeviceMemoryPriorityEXT",
    "vkGetDescriptorSetLayoutHostMappingInfoVALVE",
    "vkGetDescriptorSetHostMappingVALVE",
    "vkCmdCopyMemoryIndirectNV",
    "vkCmdCopyMemoryToImageIndirectNV",
    "vkCmdDecompressMemoryNV",
    "vkCmdDecompressMemoryIndirectCountNV",
    "vkGetPipelineIndirectMemoryRequirementsNV",
    "vkCmdUpdatePipelineIndirectBufferNV",
    "vkGetPipelineIndirectDeviceAddressNV",
    "vkCmdSetTessellationDomainOriginEXT",
    "vkCmdSetDepthClampEnableEXT",
    "vkCmdSetPolygonModeEXT",
    "vkCmdSetRasterizationSamplesEXT",
    "vkCmdSetSampleMaskEXT",
    "vkCmdSetAlphaToCoverageEnableEXT",
    "vkCmdSetAlphaToOneEnableEXT",
    "vkCmdSetLogicOpEnableEXT",
    "vkCmdSetColorBlendEnableEXT",
    "vkCmdSetColorBlendEquationEXT",
    "vkCmdSetColorWriteMaskEXT",
    "vkCmdSetRasterizationStreamEXT",
    "vkCmdSetConservativeRasterizationModeEXT",
    "vkCmdSetExtraPrimitiveOverestimationSizeEXT",
    "vkCmdSetDepthClipEnableEXT",
    "vkCmdSetSampleLocationsEnableEXT",
    "vkCmdSetColorBlendAdvancedEXT",
    "vkCmdSetProvokingVertexModeEXT",
    "vkCmdSetLineRasterizationModeEXT",
    "vkCmdSetLineStippleEnableEXT",
    "vkCmdSetDepthClipNegativeOneToOneEXT",
    "vkCmdSetViewportWScalingEnableNV",
    "vkCmdSetViewportSwizzleNV",
    "vkCmdSetCoverageToColorEnableNV",
    "vkCmdSetCoverageToColorLocationNV",
    "vkCmdSetCoverageModulationModeNV",
    "vkCmdSetCoverageModulationTableEnableNV",
    "vkCmdSetCoverageModulationTableNV",
    "vkCmdSetShadingRateImageEnableNV",
    "vkCmdSetRepresentativeFragmentTestEnableNV",
    "vkCmdSetCoverageReductionModeNV",
    "vkGetShaderModuleIdentifierEXT",
    "vkGetShaderModuleCreateInfoIdentifierEXT",
    "vkGetPhysicalDeviceOpticalFlowImageFormatsNV",
    "vkCreateOpticalFlowSessionNV",
    "vkDestroyOpticalFlowSessionNV",
    "vkBindOpticalFlowSessionImageNV",
    "vkCmdOpticalFlowExecuteNV",
    "vkCreateShadersEXT",
    "vkDestroyShaderEXT",
    "vkGetShaderBinaryDataEXT",
    "vkCmdBindShadersEXT",
    "vkGetFramebufferTilePropertiesQCOM",
    "vkGetDynamicRenderingTilePropertiesQCOM",
    "vkSetLatencySleepModeNV",
    "vkLatencySleepNV",
    "vkSetLatencyMarkerNV",
    "vkGetLatencyTimingsNV",
    "vkQueueNotifyOutOfBandNV",
    "vkCmdSetAttachmentFeedbackLoopEnableEXT",
    "vkCreateAccelerationStructureKHR",
    "vkDestroyAccelerationStructureKHR",
    "vkCmdBuildAccelerationStructuresKHR",
    "vkCmdBuildAccelerationStructuresIndirectKHR",
    "vkBuildAccelerationStructuresKHR",
    "vkCopyAccelerationStructureKHR",
    "vkCopyAccelerationStructureToMemoryKHR",
    "vkCopyMemoryToAccelerationStructureKHR",
    "vkWriteAccelerationStructuresPropertiesKHR",
    "vkCmdCopyAccelerationStructureKHR",
    "vkCmdCopyAccelerationStructureToMemoryKHR",
    "vkCmdCopyMemoryToAccelerationStructureKHR",
    "vkGetAccelerationStructureDeviceAddressKHR",
    "vkCmdWriteAccelerationStructuresPropertiesKHR",
    "vkGetDeviceAccelerationStructureCompatibilityKHR",
    "vkGetAccelerationStructureBuildSizesKHR",
    "vkCmdTraceRaysKHR",
    "vkCreateRayTracingPipelinesKHR",
    "vkGetRayTracingCaptureReplayShaderGroupHandlesKHR",
    "vkCmdTraceRaysIndirectKHR",
    "vkGetRayTracingShaderGroupStackSizeKHR",
    "vkCmdSetRayTracingPipelineStackSizeKHR",
    "vkCmdDrawMeshTasksEXT",
    "vkCmdDrawMeshTasksIndirectEXT",
    "vkCmdDrawMeshTasksIndirectCountEXT",
};

const unsigned char vk_cmd_kinds[VK_NCMDS] = {
    0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 1, 2, 0, 1, 0, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 2, 2, 2, 2, 2, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2,
    2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 2, 2, 2,
    2, 2, 2, 2, 1, 2, 1, 1, 1, 1, 1, 1, 1, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1,
    1, 1, 1, 1, 2, 2, 2, 2, 1, 1, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 2, 1, 1, 2, 2,
    1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 2, 2,
    2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 2,
    2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 1, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
};

const char *const vk_known_exts[] = {
    "VK_KHR_surface",
    "VK_KHR_swapchain",
    "VK_KHR_display",
    "VK_KHR_display_swapchain",
    "VK_KHR_sampler_mirror_clamp_to_edge",
    "VK_KHR_video_queue",
    "VK_KHR_video_decode_queue",
    "VK_KHR_video_encode_h264",
    "VK_KHR_video_encode_h265",
    "VK_KHR_video_decode_h264",
    "VK_KHR_dynamic_rendering",
    "VK_KHR_multiview",
    "VK_KHR_get_physical_device_properties2",
    "VK_KHR_device_group",
    "VK_KHR_shader_draw_parameters",
    "VK_KHR_maintenance1",
    "VK_KHR_device_group_creation",
    "VK_KHR_external_memory_capabilities",
    "VK_KHR_external_memory",
    "VK_KHR_external_memory_fd",
    "VK_KHR_external_semaphore_capabilities",
    "VK_KHR_external_semaphore",
    "VK_KHR_external_semaphore_fd",
    "VK_KHR_push_descriptor",
    "VK_KHR_shader_float16_int8",
    "VK_KHR_16bit_storage",
    "VK_KHR_incremental_present",
    "VK_KHR_descriptor_update_template",
    "VK_KHR_imageless_framebuffer",
    "VK_KHR_create_renderpass2",
    "VK_KHR_shared_presentable_image",
    "VK_KHR_external_fence_capabilities",
    "VK_KHR_external_fence",
    "VK_KHR_external_fence_fd",
    "VK_KHR_performance_query",
    "VK_KHR_maintenance2",
    "VK_KHR_get_surface_capabilities2",
    "VK_KHR_variable_pointers",
    "VK_KHR_get_display_properties2",
    "VK_KHR_dedicated_allocation",
    "VK_KHR_storage_buffer_storage_class",
    "VK_KHR_relaxed_block_layout",
    "VK_KHR_get_memory_requirements2",
    "VK_KHR_image_format_list",
    "VK_KHR_sampler_ycbcr_conversion",
    "VK_KHR_bind_memory2",
    "VK_KHR_maintenance3",
    "VK_KHR_draw_indirect_count",
    "VK_KHR_shader_subgroup_extended_types",
    "VK_KHR_8bit_storage",
    "VK_KHR_shader_atomic_int64",
    "VK_KHR_shader_clock",
    "VK_KHR_video_decode_h265",
    "VK_KHR_global_priority",
    "VK_KHR_driver_properties",
    "VK_KHR_shader_float_controls",
    "VK_KHR_depth_stencil_resolve",
    "VK_KHR_swapchain_mutable_format",
    "VK_KHR_timeline_semaphore",
    "VK_KHR_vulkan_memory_model",
    "VK_KHR_shader_terminate_invocation",
    "VK_KHR_fragment_shading_rate",
    "VK_KHR_spirv_1_4",
    "VK_KHR_surface_protected_capabilities",
    "VK_KHR_separate_depth_stencil_layouts",
    "VK_KHR_present_wait",
    "VK_KHR_uniform_buffer_standard_layout",
    "VK_KHR_buffer_device_address",
    "VK_KHR_deferred_host_operations",
    "VK_KHR_pipeline_executable_properties",
    "VK_KHR_map_memory2",
    "VK_KHR_shader_integer_dot_product",
    "VK_KHR_pipeline_library",
    "VK_KHR_shader_non_semantic_info",
    "VK_KHR_present_id",
    "VK_KHR_video_encode_queue",
    "VK_KHR_synchronization2",
    "VK_KHR_fragment_shader_barycentric",
    "VK_KHR_shader_subgroup_uniform_control_flow",
    "VK_KHR_zero_initialize_workgroup_memory",
    "VK_KHR_workgroup_memory_explicit_layout",
    "VK_KHR_copy_commands2",
    "VK_KHR_format_feature_flags2",
    "VK_KHR_ray_tracing_maintenance1",
    "VK_KHR_portability_enumeration",
    "VK_KHR_maintenance4",
    "VK_KHR_maintenance5",
    "VK_KHR_ray_tracing_position_fetch",
    "VK_KHR_cooperative_matrix",
    "VK_KHR_video_maintenance1",
    "VK_KHR_vertex_attribute_divisor",
    "VK_KHR_calibrated_timestamps",
    "VK_KHR_maintenance6",
    "VK_EXT_debug_report",
    "VK_NV_glsl_shader",
    "VK_EXT_depth_range_unrestricted",
    "VK_IMG_filter_cubic",
    "VK_AMD_rasterization_order",
    "VK_AMD_shader_trinary_minmax",
    "VK_AMD_shader_explicit_vertex_parameter",
    "VK_EXT_debug_marker",
    "VK_AMD_gcn_shader",
    "VK_NV_dedicated_allocation",
    "VK_EXT_transform_feedback",
    "VK_NVX_binary_import",
    "VK_NVX_image_view_handle",
    "VK_AMD_draw_indirect_count",
    "VK_AMD_negative_viewport_height",
    "VK_AMD_gpu_shader_half_float",
    "VK_AMD_shader_ballot",
    "VK_AMD_texture_gather_bias_lod",
    "VK_AMD_shader_info",
    "VK_AMD_shader_image_load_store_lod",
    "VK_NV_corner_sampled_image",
    "VK_IMG_format_pvrtc",
    "VK_NV_external_memory_capabilities",
    "VK_NV_external_memory",
    "VK_EXT_validation_flags",
    "VK_EXT_shader_subgroup_ballot",
    "VK_EXT_shader_subgroup_vote",
    "VK_EXT_texture_compression_astc_hdr",
    "VK_EXT_astc_decode_mode",
    "VK_EXT_pipeline_robustness",
    "VK_EXT_conditional_rendering",
    "VK_NV_clip_space_w_scaling",
    "VK_EXT_direct_mode_display",
    "VK_EXT_display_surface_counter",
    "VK_EXT_display_control",
    "VK_GOOGLE_display_timing",
    "VK_NV_sample_mask_override_coverage",
    "VK_NV_geometry_shader_passthrough",
    "VK_NV_viewport_array2",
    "VK_NVX_multiview_per_view_attributes",
    "VK_NV_viewport_swizzle",
    "VK_EXT_discard_rectangles",
    "VK_EXT_conservative_rasterization",
    "VK_EXT_depth_clip_enable",
    "VK_EXT_swapchain_colorspace",
    "VK_EXT_hdr_metadata",
    "VK_IMG_relaxed_line_rasterization",
    "VK_EXT_external_memory_dma_buf",
    "VK_EXT_queue_family_foreign",
    "VK_EXT_debug_utils",
    "VK_EXT_sampler_filter_minmax",
    "VK_AMD_gpu_shader_int16",
    "VK_AMD_mixed_attachment_samples",
    "VK_AMD_shader_fragment_mask",
    "VK_EXT_inline_uniform_block",
    "VK_EXT_shader_stencil_export",
    "VK_EXT_sample_locations",
    "VK_EXT_blend_operation_advanced",
    "VK_NV_fragment_coverage_to_color",
    "VK_NV_framebuffer_mixed_samples",
    "VK_NV_fill_rectangle",
    "VK_NV_shader_sm_builtins",
    "VK_EXT_post_depth_coverage",
    "VK_EXT_image_drm_format_modifier",
    "VK_EXT_validation_cache",
    "VK_EXT_descriptor_indexing",
    "VK_EXT_shader_viewport_index_layer",
    "VK_NV_shading_rate_image",
    "VK_NV_ray_tracing",
    "VK_NV_representative_fragment_test",
    "VK_EXT_filter_cubic",
    "VK_QCOM_render_pass_shader_resolve",
    "VK_EXT_global_priority",
    "VK_EXT_external_memory_host",
    "VK_AMD_buffer_marker",
    "VK_AMD_pipeline_compiler_control",
    "VK_EXT_calibrated_timestamps",
    "VK_AMD_shader_core_properties",
    "VK_AMD_memory_overallocation_behavior",
    "VK_EXT_vertex_attribute_divisor",
    "VK_EXT_pipeline_creation_feedback",
    "VK_NV_shader_subgroup_partitioned",
    "VK_NV_compute_shader_derivatives",
    "VK_NV_mesh_shader",
    "VK_NV_fragment_shader_barycentric",
    "VK_NV_shader_image_footprint",
    "VK_NV_scissor_exclusive",
    "VK_NV_device_diagnostic_checkpoints",
    "VK_INTEL_shader_integer_functions2",
    "VK_INTEL_performance_query",
    "VK_EXT_pci_bus_info",
    "VK_AMD_display_native_hdr",
    "VK_EXT_fragment_density_map",
    "VK_EXT_scalar_block_layout",
    "VK_GOOGLE_hlsl_functionality1",
    "VK_GOOGLE_decorate_string",
    "VK_EXT_subgroup_size_control",
    "VK_AMD_shader_core_properties2",
    "VK_AMD_device_coherent_memory",
    "VK_EXT_shader_image_atomic_int64",
    "VK_EXT_memory_budget",
    "VK_EXT_memory_priority",
    "VK_NV_dedicated_allocation_image_aliasing",
    "VK_EXT_buffer_device_address",
    "VK_EXT_tooling_info",
    "VK_EXT_separate_stencil_usage",
    "VK_EXT_validation_features",
    "VK_NV_cooperative_matrix",
    "VK_NV_coverage_reduction_mode",
    "VK_EXT_fragment_shader_interlock",
    "VK_EXT_ycbcr_image_arrays",
    "VK_EXT_provoking_vertex",
    "VK_EXT_headless_surface",
    "VK_EXT_line_rasterization",
    "VK_EXT_shader_atomic_float",
    "VK_EXT_host_query_reset",
    "VK_EXT_index_type_uint8",
    "VK_EXT_extended_dynamic_state",
    "VK_EXT_host_image_copy",
    "VK_EXT_shader_atomic_float2",
    "VK_EXT_surface_maintenance1",
    "VK_EXT_swapchain_maintenance1",
    "VK_EXT_shader_demote_to_helper_invocation",
    "VK_NV_device_generated_commands",
    "VK_NV_inherited_viewport_scissor",
    "VK_EXT_texel_buffer_alignment",
    "VK_QCOM_render_pass_transform",
    "VK_EXT_depth_bias_control",
    "VK_EXT_device_memory_report",
    "VK_EXT_acquire_drm_display",
    "VK_EXT_robustness2",
    "VK_EXT_custom_border_color",
    "VK_GOOGLE_user_type",
    "VK_NV_present_barrier",
    "VK_EXT_private_data",
    "VK_EXT_pipeline_creation_cache_control",
    "VK_NV_device_diagnostics_config",
    "VK_QCOM_render_pass_store_ops",
    "VK_NV_cuda_kernel_launch",
    "VK_NV_low_latency",
    "VK_EXT_descriptor_buffer",
    "VK_EXT_graphics_pipeline_library",
    "VK_AMD_shader_early_and_late_fragment_tests",
    "VK_NV_fragment_shading_rate_enums",
    "VK_NV_ray_tracing_motion_blur",
    "VK_EXT_ycbcr_2plane_444_formats",
    "VK_EXT_fragment_density_map2",
    "VK_QCOM_rotated_copy_commands",
    "VK_EXT_image_robustness",
    "VK_EXT_image_compression_control",
    "VK_EXT_attachment_feedback_loop_layout",
    "VK_EXT_4444_formats",
    "VK_EXT_device_fault",
    "VK_ARM_rasterization_order_attachment_access",
    "VK_EXT_rgba10x6_formats",
    "VK_VALVE_mutable_descriptor_type",
    "VK_EXT_vertex_input_dynamic_state",
    "VK_EXT_physical_device_drm",
    "VK_EXT_device_address_binding_report",
    "VK_EXT_depth_clip_control",
    "VK_EXT_primitive_topology_list_restart",
    "VK_HUAWEI_subpass_shading",
    "VK_HUAWEI_invocation_mask",
    "VK_NV_external_memory_rdma",
    "VK_EXT_pipeline_properties",
    "VK_EXT_frame_boundary",
    "VK_EXT_multisampled_render_to_single_sampled",
    "VK_EXT_extended_dynamic_state2",
    "VK_EXT_color_write_enable",
    "VK_EXT_primitives_generated_query",
    "VK_EXT_global_priority_query",
    "VK_EXT_image_view_min_lod",
    "VK_EXT_multi_draw",
    "VK_EXT_image_2d_view_of_3d",
    "VK_EXT_shader_tile_image",
    "VK_EXT_opacity_micromap",
    "VK_EXT_load_store_op_none",
    "VK_HUAWEI_cluster_culling_shader",
    "VK_EXT_border_color_swizzle",
    "VK_EXT_pageable_device_local_memory",
    "VK_ARM_shader_core_properties",
    "VK_ARM_scheduling_controls",
    "VK_EXT_image_sliced_view_of_3d",
    "VK_VALVE_descriptor_set_host_mapping",
    "VK_EXT_depth_clamp_zero_one",
    "VK_EXT_non_seamless_cube_map",
    "VK_ARM_render_pass_striped",
    "VK_QCOM_fragment_density_map_offset",
    "VK_NV_copy_memory_indirect",
    "VK_NV_memory_decompression",
    "VK_NV_device_generated_commands_compute",
    "VK_NV_linear_color_attachment",
    "VK_GOOGLE_surfaceless_query",
    "VK_EXT_image_compression_control_swapchain",
    "VK_QCOM_image_processing",
    "VK_EXT_nested_command_buffer",
    "VK_EXT_external_memory_acquire_unmodified",
    "VK_EXT_extended_dynamic_state3",
    "VK_EXT_subpass_merge_feedback",
    "VK_LUNARG_direct_driver_loading",
    "VK_EXT_shader_module_identifier",
    "VK_EXT_rasterization_order_attachment_access",
    "VK_NV_optical_flow",
    "VK_EXT_legacy_dithering",
    "VK_EXT_pipeline_protected_access",
    "VK_EXT_shader_object",
    "VK_QCOM_tile_properties",
    "VK_SEC_amigo_profiling",
    "VK_QCOM_multiview_per_view_viewports",
    "VK_NV_ray_tracing_invocation_reorder",
    "VK_NV_extended_sparse_address_space",
    "VK_EXT_mutable_descriptor_type",
    "VK_EXT_layer_settings",
    "VK_ARM_shader_core_builtins",
    "VK_EXT_pipeline_library_group_handles",
    "VK_EXT_dynamic_rendering_unused_attachments",
    "VK_NV_low_latency2",
    "VK_QCOM_multiview_per_view_render_areas",
    "VK_NV_per_stage_descriptor_set",
    "VK_QCOM_image_processing2",
    "VK_QCOM_filter_cubic_weights",
    "VK_QCOM_ycbcr_degamma",
    "VK_QCOM_filter_cubic_clamp",
    "VK_EXT_attachment_feedback_loop_dynamic_state",
    "VK_MSFT_layered_driver",
    "VK_NV_descriptor_pool_overallocation",
    "VK_KHR_acceleration_structure",
    "VK_KHR_ray_tracing_pipeline",
    "VK_KHR_ray_query",
    "VK_EXT_mesh_shader",
    NULL,
};

WINAPI uint64_t vulkan_vkVoidFunction(void)
{
    return ((uint64_t (*)(void))vk_glob_fn(VKI_vkVoidFunction))();
}

WINAPI uint64_t vulkan_vkEnumeratePhysicalDevices(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkEnumeratePhysicalDevices))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceFeatures(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceFeatures))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceFormatProperties(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceFormatProperties))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceImageFormatProperties(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceImageFormatProperties))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceProperties(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceProperties))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceQueueFamilyProperties(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceQueueFamilyProperties))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceMemoryProperties(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceMemoryProperties))(a0, a1);
}

WINAPI uint64_t vulkan_vkEnumerateInstanceLayerProperties(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_glob_fn(VKI_vkEnumerateInstanceLayerProperties))(a0, a1);
}

WINAPI uint64_t vulkan_vkEnumerateDeviceLayerProperties(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkEnumerateDeviceLayerProperties))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkAllocateMemory(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkAllocateMemory))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkFreeMemory(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkFreeMemory))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkMapMemory(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkMapMemory))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkUnmapMemory(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkUnmapMemory))(a0, a1);
}

WINAPI uint64_t vulkan_vkFlushMappedMemoryRanges(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkFlushMappedMemoryRanges))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkInvalidateMappedMemoryRanges(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkInvalidateMappedMemoryRanges))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDeviceMemoryCommitment(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceMemoryCommitment))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkBindBufferMemory(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindBufferMemory))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkBindImageMemory(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindImageMemory))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetBufferMemoryRequirements(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferMemoryRequirements))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageMemoryRequirements(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageMemoryRequirements))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageSparseMemoryRequirements(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageSparseMemoryRequirements))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceSparseImageFormatProperties(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceSparseImageFormatProperties))(a0, a1, a2, a3, a4, a5, a6, a7);
}

WINAPI uint64_t vulkan_vkCreateFence(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateFence))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyFence(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyFence))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkResetFences(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkResetFences))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetFenceStatus(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetFenceStatus))(a0, a1);
}

WINAPI uint64_t vulkan_vkWaitForFences(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkWaitForFences))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCreateSemaphore(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateSemaphore))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroySemaphore(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroySemaphore))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateEvent(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateEvent))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyEvent(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyEvent))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetEventStatus(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetEventStatus))(a0, a1);
}

WINAPI uint64_t vulkan_vkSetEvent(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetEvent))(a0, a1);
}

WINAPI uint64_t vulkan_vkResetEvent(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkResetEvent))(a0, a1);
}

WINAPI uint64_t vulkan_vkCreateQueryPool(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateQueryPool))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyQueryPool(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyQueryPool))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetQueryPoolResults(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetQueryPoolResults))(a0, a1, a2, a3, a4, a5, a6, a7);
}

WINAPI uint64_t vulkan_vkCreateBuffer(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateBuffer))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyBuffer(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyBuffer))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateBufferView(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateBufferView))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyBufferView(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyBufferView))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateImage(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateImage))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyImage(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyImage))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetImageSubresourceLayout(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageSubresourceLayout))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateImageView(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateImageView))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyImageView(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyImageView))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateShaderModule(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateShaderModule))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyShaderModule(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyShaderModule))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreatePipelineCache(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreatePipelineCache))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyPipelineCache(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyPipelineCache))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetPipelineCacheData(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPipelineCacheData))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkMergePipelineCaches(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkMergePipelineCaches))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateGraphicsPipelines(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateGraphicsPipelines))(a0, a1, a2, a3, 0, a5);
}

WINAPI uint64_t vulkan_vkCreateComputePipelines(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateComputePipelines))(a0, a1, a2, a3, 0, a5);
}

WINAPI uint64_t vulkan_vkDestroyPipeline(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyPipeline))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreatePipelineLayout(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreatePipelineLayout))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyPipelineLayout(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyPipelineLayout))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateSampler(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateSampler))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroySampler(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroySampler))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateDescriptorSetLayout(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateDescriptorSetLayout))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyDescriptorSetLayout(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyDescriptorSetLayout))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateDescriptorPool(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateDescriptorPool))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyDescriptorPool(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyDescriptorPool))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkResetDescriptorPool(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkResetDescriptorPool))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkAllocateDescriptorSets(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkAllocateDescriptorSets))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkFreeDescriptorSets(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkFreeDescriptorSets))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkUpdateDescriptorSets(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkUpdateDescriptorSets))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCreateFramebuffer(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateFramebuffer))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyFramebuffer(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyFramebuffer))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateRenderPass(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateRenderPass))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyRenderPass(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyRenderPass))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetRenderAreaGranularity(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetRenderAreaGranularity))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCreateCommandPool(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateCommandPool))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyCommandPool(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyCommandPool))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkResetCommandPool(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkResetCommandPool))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkAllocateCommandBuffers(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkAllocateCommandBuffers))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkFreeCommandBuffers(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkFreeCommandBuffers))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkBeginCommandBuffer(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBeginCommandBuffer))(a0, a1);
}

WINAPI uint64_t vulkan_vkEndCommandBuffer(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkEndCommandBuffer))(a0);
}

WINAPI uint64_t vulkan_vkResetCommandBuffer(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkResetCommandBuffer))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdBindPipeline(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindPipeline))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetViewport(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetViewport))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetScissor(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetScissor))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetLineWidth(uint64_t a0, float a1)
{
    return ((uint64_t (*)(uint64_t, float))vk_dev_fn((void *)a0, VKI_vkCmdSetLineWidth))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthBias(uint64_t a0, float a1, float a2, float a3)
{
    return ((uint64_t (*)(uint64_t, float, float, float))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthBias))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetBlendConstants(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetBlendConstants))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthBounds(uint64_t a0, float a1, float a2)
{
    return ((uint64_t (*)(uint64_t, float, float))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthBounds))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetStencilCompareMask(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetStencilCompareMask))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetStencilWriteMask(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetStencilWriteMask))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetStencilReference(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetStencilReference))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdBindDescriptorSets(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindDescriptorSets))(a0, a1, a2, a3, a4, a5, a6, a7);
}

WINAPI uint64_t vulkan_vkCmdBindIndexBuffer(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindIndexBuffer))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdBindVertexBuffers(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindVertexBuffers))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdDraw(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDraw))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdDrawIndexed(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndexed))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdDrawIndirect(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndirect))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdDrawIndexedIndirect(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndexedIndirect))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdDispatch(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDispatch))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdDispatchIndirect(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDispatchIndirect))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdCopyBuffer(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyBuffer))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdCopyImage(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyImage))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdBlitImage(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBlitImage))(a0, a1, a2, a3, a4, a5, a6, a7);
}

WINAPI uint64_t vulkan_vkCmdCopyBufferToImage(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyBufferToImage))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdCopyImageToBuffer(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyImageToBuffer))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdUpdateBuffer(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdUpdateBuffer))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdFillBuffer(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdFillBuffer))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdClearColorImage(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdClearColorImage))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdClearDepthStencilImage(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdClearDepthStencilImage))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdClearAttachments(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdClearAttachments))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdResolveImage(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdResolveImage))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdSetEvent(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetEvent))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdResetEvent(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdResetEvent))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdWaitEvents(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWaitEvents))(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10);
}

WINAPI uint64_t vulkan_vkCmdPipelineBarrier(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPipelineBarrier))(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9);
}

WINAPI uint64_t vulkan_vkCmdBeginQuery(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginQuery))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdEndQuery(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndQuery))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdResetQueryPool(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdResetQueryPool))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdWriteTimestamp(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWriteTimestamp))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdCopyQueryPoolResults(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyQueryPoolResults))(a0, a1, a2, a3, a4, a5, a6, a7);
}

WINAPI uint64_t vulkan_vkCmdPushConstants(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPushConstants))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdBeginRenderPass(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginRenderPass))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdNextSubpass(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdNextSubpass))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdEndRenderPass(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndRenderPass))(a0);
}

WINAPI uint64_t vulkan_vkCmdExecuteCommands(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdExecuteCommands))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkEnumerateInstanceVersion(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_glob_fn(VKI_vkEnumerateInstanceVersion))(a0);
}

WINAPI uint64_t vulkan_vkBindBufferMemory2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindBufferMemory2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkBindImageMemory2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindImageMemory2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDeviceGroupPeerMemoryFeatures(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceGroupPeerMemoryFeatures))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdSetDeviceMask(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDeviceMask))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdDispatchBase(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDispatchBase))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkEnumeratePhysicalDeviceGroups(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkEnumeratePhysicalDeviceGroups))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageMemoryRequirements2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageMemoryRequirements2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetBufferMemoryRequirements2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferMemoryRequirements2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageSparseMemoryRequirements2(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageSparseMemoryRequirements2))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceFeatures2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceFeatures2))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceProperties2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceProperties2))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceFormatProperties2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceFormatProperties2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceImageFormatProperties2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceImageFormatProperties2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceQueueFamilyProperties2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceQueueFamilyProperties2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceMemoryProperties2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceMemoryProperties2))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceSparseImageFormatProperties2(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceSparseImageFormatProperties2))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkTrimCommandPool(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkTrimCommandPool))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCreateSamplerYcbcrConversion(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateSamplerYcbcrConversion))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroySamplerYcbcrConversion(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroySamplerYcbcrConversion))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCreateDescriptorUpdateTemplate(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateDescriptorUpdateTemplate))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyDescriptorUpdateTemplate(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyDescriptorUpdateTemplate))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkUpdateDescriptorSetWithTemplate(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkUpdateDescriptorSetWithTemplate))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceExternalBufferProperties(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceExternalBufferProperties))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceExternalFenceProperties(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceExternalFenceProperties))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceExternalSemaphoreProperties(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceExternalSemaphoreProperties))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDescriptorSetLayoutSupport(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDescriptorSetLayoutSupport))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdDrawIndirectCount(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndirectCount))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdDrawIndexedIndirectCount(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndexedIndirectCount))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCreateRenderPass2(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateRenderPass2))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkCmdBeginRenderPass2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginRenderPass2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdNextSubpass2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdNextSubpass2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdEndRenderPass2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndRenderPass2))(a0, a1);
}

WINAPI uint64_t vulkan_vkResetQueryPool(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkResetQueryPool))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetSemaphoreCounterValue(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetSemaphoreCounterValue))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkWaitSemaphores(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkWaitSemaphores))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkSignalSemaphore(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSignalSemaphore))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetBufferDeviceAddress(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferDeviceAddress))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetBufferOpaqueCaptureAddress(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferOpaqueCaptureAddress))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetDeviceMemoryOpaqueCaptureAddress(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceMemoryOpaqueCaptureAddress))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceToolProperties(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceToolProperties))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCreatePrivateDataSlot(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreatePrivateDataSlot))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyPrivateDataSlot(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyPrivateDataSlot))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkSetPrivateData(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetPrivateData))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkGetPrivateData(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPrivateData))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdSetEvent2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetEvent2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdResetEvent2(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdResetEvent2))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdWaitEvents2(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWaitEvents2))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdPipelineBarrier2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPipelineBarrier2))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdWriteTimestamp2(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWriteTimestamp2))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdCopyBuffer2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyBuffer2))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyImage2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyImage2))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyBufferToImage2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyBufferToImage2))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyImageToBuffer2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyImageToBuffer2))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdBlitImage2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBlitImage2))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdResolveImage2(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdResolveImage2))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdBeginRendering(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginRendering))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdEndRendering(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndRendering))(a0);
}

WINAPI uint64_t vulkan_vkCmdSetCullMode(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCullMode))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetFrontFace(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetFrontFace))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetPrimitiveTopology(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPrimitiveTopology))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetViewportWithCount(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetViewportWithCount))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetScissorWithCount(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetScissorWithCount))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdBindVertexBuffers2(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindVertexBuffers2))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdSetDepthTestEnable(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthTestEnable))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthWriteEnable(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthWriteEnable))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthCompareOp(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthCompareOp))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthBoundsTestEnable(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthBoundsTestEnable))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetStencilTestEnable(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetStencilTestEnable))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetStencilOp(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetStencilOp))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdSetRasterizerDiscardEnable(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetRasterizerDiscardEnable))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthBiasEnable(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthBiasEnable))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetPrimitiveRestartEnable(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPrimitiveRestartEnable))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetDeviceBufferMemoryRequirements(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceBufferMemoryRequirements))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDeviceImageMemoryRequirements(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceImageMemoryRequirements))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDeviceImageSparseMemoryRequirements(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceImageSparseMemoryRequirements))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceDisplayPropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceDisplayPropertiesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceDisplayPlanePropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceDisplayPlanePropertiesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDisplayPlaneSupportedDisplaysKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetDisplayPlaneSupportedDisplaysKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetDisplayModePropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetDisplayModePropertiesKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateDisplayModeKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkCreateDisplayModeKHR))(a0, a1, a2, 0, a4);
}

WINAPI uint64_t vulkan_vkGetDisplayPlaneCapabilitiesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetDisplayPlaneCapabilitiesKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateDisplayPlaneSurfaceKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkCreateDisplayPlaneSurfaceKHR))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkCreateSharedSwapchainsKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateSharedSwapchainsKHR))(a0, a1, a2, 0, a4);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceVideoCapabilitiesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceVideoCapabilitiesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceVideoFormatPropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceVideoFormatPropertiesKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateVideoSessionKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateVideoSessionKHR))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyVideoSessionKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyVideoSessionKHR))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetVideoSessionMemoryRequirementsKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetVideoSessionMemoryRequirementsKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkBindVideoSessionMemoryKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindVideoSessionMemoryKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateVideoSessionParametersKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateVideoSessionParametersKHR))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkUpdateVideoSessionParametersKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkUpdateVideoSessionParametersKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkDestroyVideoSessionParametersKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyVideoSessionParametersKHR))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCmdBeginVideoCodingKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginVideoCodingKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdEndVideoCodingKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndVideoCodingKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdControlVideoCodingKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdControlVideoCodingKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdDecodeVideoKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDecodeVideoKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdBeginRenderingKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginRenderingKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdEndRenderingKHR(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndRenderingKHR))(a0);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceFeatures2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceFeatures2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceProperties2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceProperties2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceFormatProperties2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceFormatProperties2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceImageFormatProperties2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceImageFormatProperties2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceQueueFamilyProperties2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceQueueFamilyProperties2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceMemoryProperties2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceMemoryProperties2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceSparseImageFormatProperties2KHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceSparseImageFormatProperties2KHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetDeviceGroupPeerMemoryFeaturesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceGroupPeerMemoryFeaturesKHR))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdSetDeviceMaskKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDeviceMaskKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdDispatchBaseKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDispatchBaseKHR))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkTrimCommandPoolKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkTrimCommandPoolKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkEnumeratePhysicalDeviceGroupsKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkEnumeratePhysicalDeviceGroupsKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceExternalBufferPropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceExternalBufferPropertiesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetMemoryFdKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetMemoryFdKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetMemoryFdPropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetMemoryFdPropertiesKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceExternalSemaphorePropertiesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkImportSemaphoreFdKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkImportSemaphoreFdKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetSemaphoreFdKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetSemaphoreFdKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdPushDescriptorSetKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPushDescriptorSetKHR))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdPushDescriptorSetWithTemplateKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPushDescriptorSetWithTemplateKHR))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCreateDescriptorUpdateTemplateKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateDescriptorUpdateTemplateKHR))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyDescriptorUpdateTemplateKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyDescriptorUpdateTemplateKHR))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkUpdateDescriptorSetWithTemplateKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkUpdateDescriptorSetWithTemplateKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateRenderPass2KHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateRenderPass2KHR))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkCmdBeginRenderPass2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginRenderPass2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdNextSubpass2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdNextSubpass2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdEndRenderPass2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndRenderPass2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceExternalFencePropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceExternalFencePropertiesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkImportFenceFdKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkImportFenceFdKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetFenceFdKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetFenceFdKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkEnumeratePhysicalDeviceQueueFamilyPerformanceQueryCountersKHR))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceQueueFamilyPerformanceQueryPassesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceQueueFamilyPerformanceQueryPassesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkAcquireProfilingLockKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkAcquireProfilingLockKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkReleaseProfilingLockKHR(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkReleaseProfilingLockKHR))(a0);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceDisplayProperties2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceDisplayProperties2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceDisplayPlaneProperties2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceDisplayPlaneProperties2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDisplayModeProperties2KHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetDisplayModeProperties2KHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetDisplayPlaneCapabilities2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetDisplayPlaneCapabilities2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageMemoryRequirements2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageMemoryRequirements2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetBufferMemoryRequirements2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferMemoryRequirements2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageSparseMemoryRequirements2KHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageSparseMemoryRequirements2KHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateSamplerYcbcrConversionKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateSamplerYcbcrConversionKHR))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroySamplerYcbcrConversionKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroySamplerYcbcrConversionKHR))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkBindBufferMemory2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindBufferMemory2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkBindImageMemory2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindImageMemory2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDescriptorSetLayoutSupportKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDescriptorSetLayoutSupportKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdDrawIndirectCountKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndirectCountKHR))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdDrawIndexedIndirectCountKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndexedIndirectCountKHR))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkGetSemaphoreCounterValueKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetSemaphoreCounterValueKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkWaitSemaphoresKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkWaitSemaphoresKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkSignalSemaphoreKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSignalSemaphoreKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceFragmentShadingRatesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceFragmentShadingRatesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetFragmentShadingRateKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetFragmentShadingRateKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkWaitForPresentKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkWaitForPresentKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetBufferDeviceAddressKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferDeviceAddressKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetBufferOpaqueCaptureAddressKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferOpaqueCaptureAddressKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetDeviceMemoryOpaqueCaptureAddressKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceMemoryOpaqueCaptureAddressKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCreateDeferredOperationKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateDeferredOperationKHR))(a0, 0, a2);
}

WINAPI uint64_t vulkan_vkDestroyDeferredOperationKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyDeferredOperationKHR))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetDeferredOperationMaxConcurrencyKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeferredOperationMaxConcurrencyKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetDeferredOperationResultKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeferredOperationResultKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkDeferredOperationJoinKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDeferredOperationJoinKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPipelineExecutablePropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPipelineExecutablePropertiesKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPipelineExecutableStatisticsKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPipelineExecutableStatisticsKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPipelineExecutableInternalRepresentationsKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPipelineExecutableInternalRepresentationsKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkMapMemory2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkMapMemory2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkUnmapMemory2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkUnmapMemory2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceVideoEncodeQualityLevelPropertiesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetEncodedVideoSessionParametersKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetEncodedVideoSessionParametersKHR))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdEncodeVideoKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEncodeVideoKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetEvent2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetEvent2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdResetEvent2KHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdResetEvent2KHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdWaitEvents2KHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWaitEvents2KHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdPipelineBarrier2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPipelineBarrier2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdWriteTimestamp2KHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWriteTimestamp2KHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdWriteBufferMarker2AMD(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWriteBufferMarker2AMD))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkGetQueueCheckpointData2NV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetQueueCheckpointData2NV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdCopyBuffer2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyBuffer2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyImage2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyImage2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyBufferToImage2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyBufferToImage2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyImageToBuffer2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyImageToBuffer2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdBlitImage2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBlitImage2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdResolveImage2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdResolveImage2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdTraceRaysIndirect2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdTraceRaysIndirect2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetDeviceBufferMemoryRequirementsKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceBufferMemoryRequirementsKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDeviceImageMemoryRequirementsKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceImageMemoryRequirementsKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDeviceImageSparseMemoryRequirementsKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceImageSparseMemoryRequirementsKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdBindIndexBuffer2KHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindIndexBuffer2KHR))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkGetRenderingAreaGranularityKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetRenderingAreaGranularityKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDeviceImageSubresourceLayoutKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceImageSubresourceLayoutKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageSubresourceLayout2KHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageSubresourceLayout2KHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceCooperativeMatrixPropertiesKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetCalibratedTimestampsKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetCalibratedTimestampsKHR))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdBindDescriptorSets2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindDescriptorSets2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdPushConstants2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPushConstants2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdPushDescriptorSet2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPushDescriptorSet2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdPushDescriptorSetWithTemplate2KHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPushDescriptorSetWithTemplate2KHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDescriptorBufferOffsets2EXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDescriptorBufferOffsets2EXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdBindDescriptorBufferEmbeddedSamplers2EXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindDescriptorBufferEmbeddedSamplers2EXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkDestroyDebugReportCallbackEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkDestroyDebugReportCallbackEXT))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkDebugReportMessageEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkDebugReportMessageEXT))(a0, a1, a2, a3, a4, a5, a6, a7);
}

WINAPI uint64_t vulkan_vkDebugMarkerSetObjectTagEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDebugMarkerSetObjectTagEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkDebugMarkerSetObjectNameEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDebugMarkerSetObjectNameEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdDebugMarkerBeginEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDebugMarkerBeginEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdDebugMarkerEndEXT(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDebugMarkerEndEXT))(a0);
}

WINAPI uint64_t vulkan_vkCmdDebugMarkerInsertEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDebugMarkerInsertEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdBindTransformFeedbackBuffersEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindTransformFeedbackBuffersEXT))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdBeginTransformFeedbackEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginTransformFeedbackEXT))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdEndTransformFeedbackEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndTransformFeedbackEXT))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdBeginQueryIndexedEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginQueryIndexedEXT))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdEndQueryIndexedEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndQueryIndexedEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdDrawIndirectByteCountEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndirectByteCountEXT))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCreateCuModuleNVX(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateCuModuleNVX))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkCreateCuFunctionNVX(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateCuFunctionNVX))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyCuModuleNVX(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyCuModuleNVX))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkDestroyCuFunctionNVX(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyCuFunctionNVX))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCmdCuLaunchKernelNVX(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCuLaunchKernelNVX))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetImageViewHandleNVX(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageViewHandleNVX))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetImageViewAddressNVX(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageViewAddressNVX))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdDrawIndirectCountAMD(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndirectCountAMD))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdDrawIndexedIndirectCountAMD(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawIndexedIndirectCountAMD))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkGetShaderInfoAMD(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetShaderInfoAMD))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceExternalImageFormatPropertiesNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceExternalImageFormatPropertiesNV))(a0, a1, a2, a3, a4, a5, a6, a7);
}

WINAPI uint64_t vulkan_vkCmdBeginConditionalRenderingEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginConditionalRenderingEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdEndConditionalRenderingEXT(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndConditionalRenderingEXT))(a0);
}

WINAPI uint64_t vulkan_vkCmdSetViewportWScalingNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetViewportWScalingNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkReleaseDisplayEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkReleaseDisplayEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceSurfaceCapabilities2EXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceSurfaceCapabilities2EXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkDisplayPowerControlEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDisplayPowerControlEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkRegisterDeviceEventEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkRegisterDeviceEventEXT))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkRegisterDisplayEventEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkRegisterDisplayEventEXT))(a0, a1, a2, 0, a4);
}

WINAPI uint64_t vulkan_vkGetSwapchainCounterEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetSwapchainCounterEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetRefreshCycleDurationGOOGLE(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetRefreshCycleDurationGOOGLE))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPastPresentationTimingGOOGLE(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPastPresentationTimingGOOGLE))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetDiscardRectangleEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDiscardRectangleEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetDiscardRectangleEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDiscardRectangleEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDiscardRectangleModeEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDiscardRectangleModeEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkSetHdrMetadataEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetHdrMetadataEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkSetDebugUtilsObjectNameEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetDebugUtilsObjectNameEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkSetDebugUtilsObjectTagEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetDebugUtilsObjectTagEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkQueueBeginDebugUtilsLabelEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkQueueBeginDebugUtilsLabelEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkQueueEndDebugUtilsLabelEXT(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkQueueEndDebugUtilsLabelEXT))(a0);
}

WINAPI uint64_t vulkan_vkQueueInsertDebugUtilsLabelEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkQueueInsertDebugUtilsLabelEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdBeginDebugUtilsLabelEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBeginDebugUtilsLabelEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdEndDebugUtilsLabelEXT(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdEndDebugUtilsLabelEXT))(a0);
}

WINAPI uint64_t vulkan_vkCmdInsertDebugUtilsLabelEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdInsertDebugUtilsLabelEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkDestroyDebugUtilsMessengerEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkDestroyDebugUtilsMessengerEXT))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkSubmitDebugUtilsMessageEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkSubmitDebugUtilsMessageEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetSampleLocationsEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetSampleLocationsEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceMultisamplePropertiesEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceMultisamplePropertiesEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageDrmFormatModifierPropertiesEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageDrmFormatModifierPropertiesEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCreateValidationCacheEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateValidationCacheEXT))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyValidationCacheEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyValidationCacheEXT))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkMergeValidationCachesEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkMergeValidationCachesEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetValidationCacheDataEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetValidationCacheDataEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdBindShadingRateImageNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindShadingRateImageNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetViewportShadingRatePaletteNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetViewportShadingRatePaletteNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetCoarseSampleOrderNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCoarseSampleOrderNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateAccelerationStructureNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateAccelerationStructureNV))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyAccelerationStructureNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyAccelerationStructureNV))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetAccelerationStructureMemoryRequirementsNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetAccelerationStructureMemoryRequirementsNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkBindAccelerationStructureMemoryNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindAccelerationStructureMemoryNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdBuildAccelerationStructureNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBuildAccelerationStructureNV))(a0, a1, a2, a3, a4, a5, a6, a7, a8);
}

WINAPI uint64_t vulkan_vkCmdCopyAccelerationStructureNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyAccelerationStructureNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdTraceRaysNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t a8, uint64_t a9, uint64_t a10, uint64_t a11, uint64_t a12, uint64_t a13, uint64_t a14)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdTraceRaysNV))(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14);
}

WINAPI uint64_t vulkan_vkCreateRayTracingPipelinesNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateRayTracingPipelinesNV))(a0, a1, a2, a3, 0, a5);
}

WINAPI uint64_t vulkan_vkGetRayTracingShaderGroupHandlesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetRayTracingShaderGroupHandlesKHR))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkGetRayTracingShaderGroupHandlesNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetRayTracingShaderGroupHandlesNV))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkGetAccelerationStructureHandleNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetAccelerationStructureHandleNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdWriteAccelerationStructuresPropertiesNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWriteAccelerationStructuresPropertiesNV))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCompileDeferredNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCompileDeferredNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetMemoryHostPointerPropertiesEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetMemoryHostPointerPropertiesEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdWriteBufferMarkerAMD(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWriteBufferMarkerAMD))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetCalibratedTimestampsEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetCalibratedTimestampsEXT))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdDrawMeshTasksNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawMeshTasksNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdDrawMeshTasksIndirectNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawMeshTasksIndirectNV))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdDrawMeshTasksIndirectCountNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawMeshTasksIndirectCountNV))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdSetExclusiveScissorEnableNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetExclusiveScissorEnableNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetExclusiveScissorNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetExclusiveScissorNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetCheckpointNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCheckpointNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetQueueCheckpointDataNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetQueueCheckpointDataNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkInitializePerformanceApiINTEL(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkInitializePerformanceApiINTEL))(a0, a1);
}

WINAPI uint64_t vulkan_vkUninitializePerformanceApiINTEL(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkUninitializePerformanceApiINTEL))(a0);
}

WINAPI uint64_t vulkan_vkCmdSetPerformanceMarkerINTEL(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPerformanceMarkerINTEL))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetPerformanceStreamMarkerINTEL(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPerformanceStreamMarkerINTEL))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetPerformanceOverrideINTEL(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPerformanceOverrideINTEL))(a0, a1);
}

WINAPI uint64_t vulkan_vkAcquirePerformanceConfigurationINTEL(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkAcquirePerformanceConfigurationINTEL))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkReleasePerformanceConfigurationINTEL(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkReleasePerformanceConfigurationINTEL))(a0, a1);
}

WINAPI uint64_t vulkan_vkQueueSetPerformanceConfigurationINTEL(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkQueueSetPerformanceConfigurationINTEL))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPerformanceParameterINTEL(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPerformanceParameterINTEL))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkSetLocalDimmingAMD(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetLocalDimmingAMD))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetBufferDeviceAddressEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferDeviceAddressEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceToolPropertiesEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceToolPropertiesEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceCooperativeMatrixPropertiesNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceCooperativeMatrixPropertiesNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceSupportedFramebufferMixedSamplesCombinationsNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceSupportedFramebufferMixedSamplesCombinationsNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCreateHeadlessSurfaceEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkCreateHeadlessSurfaceEXT))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkCmdSetLineStippleEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetLineStippleEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkResetQueryPoolEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkResetQueryPoolEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetCullModeEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCullModeEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetFrontFaceEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetFrontFaceEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetPrimitiveTopologyEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPrimitiveTopologyEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetViewportWithCountEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetViewportWithCountEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetScissorWithCountEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetScissorWithCountEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdBindVertexBuffers2EXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindVertexBuffers2EXT))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdSetDepthTestEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthTestEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthWriteEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthWriteEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthCompareOpEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthCompareOpEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthBoundsTestEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthBoundsTestEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetStencilTestEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetStencilTestEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetStencilOpEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetStencilOpEXT))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCopyMemoryToImageEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyMemoryToImageEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCopyImageToMemoryEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyImageToMemoryEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCopyImageToImageEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyImageToImageEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkTransitionImageLayoutEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkTransitionImageLayoutEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageSubresourceLayout2EXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageSubresourceLayout2EXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkReleaseSwapchainImagesEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkReleaseSwapchainImagesEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetGeneratedCommandsMemoryRequirementsNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetGeneratedCommandsMemoryRequirementsNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdPreprocessGeneratedCommandsNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdPreprocessGeneratedCommandsNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdExecuteGeneratedCommandsNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdExecuteGeneratedCommandsNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdBindPipelineShaderGroupNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindPipelineShaderGroupNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateIndirectCommandsLayoutNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateIndirectCommandsLayoutNV))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyIndirectCommandsLayoutNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyIndirectCommandsLayoutNV))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCmdSetDepthBias2EXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthBias2EXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkAcquireDrmDisplayEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkAcquireDrmDisplayEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDrmDisplayEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetDrmDisplayEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreatePrivateDataSlotEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreatePrivateDataSlotEXT))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyPrivateDataSlotEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyPrivateDataSlotEXT))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkSetPrivateDataEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetPrivateDataEXT))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkGetPrivateDataEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPrivateDataEXT))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCreateCudaModuleNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateCudaModuleNV))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkGetCudaModuleCacheNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetCudaModuleCacheNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateCudaFunctionNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateCudaFunctionNV))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyCudaModuleNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyCudaModuleNV))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkDestroyCudaFunctionNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyCudaFunctionNV))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCmdCudaLaunchKernelNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCudaLaunchKernelNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetDescriptorSetLayoutSizeEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDescriptorSetLayoutSizeEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDescriptorSetLayoutBindingOffsetEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDescriptorSetLayoutBindingOffsetEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetDescriptorEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDescriptorEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdBindDescriptorBuffersEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindDescriptorBuffersEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetDescriptorBufferOffsetsEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDescriptorBufferOffsetsEXT))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdBindDescriptorBufferEmbeddedSamplersEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindDescriptorBufferEmbeddedSamplersEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetBufferOpaqueCaptureDescriptorDataEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetBufferOpaqueCaptureDescriptorDataEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageOpaqueCaptureDescriptorDataEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageOpaqueCaptureDescriptorDataEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetImageViewOpaqueCaptureDescriptorDataEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetImageViewOpaqueCaptureDescriptorDataEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetSamplerOpaqueCaptureDescriptorDataEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetSamplerOpaqueCaptureDescriptorDataEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetAccelerationStructureOpaqueCaptureDescriptorDataEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetAccelerationStructureOpaqueCaptureDescriptorDataEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetFragmentShadingRateEnumNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetFragmentShadingRateEnumNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDeviceFaultInfoEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceFaultInfoEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetVertexInputEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetVertexInputEXT))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkGetDeviceSubpassShadingMaxWorkgroupSizeHUAWEI(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceSubpassShadingMaxWorkgroupSizeHUAWEI))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSubpassShadingHUAWEI(uint64_t a0)
{
    return ((uint64_t (*)(uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSubpassShadingHUAWEI))(a0);
}

WINAPI uint64_t vulkan_vkCmdBindInvocationMaskHUAWEI(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindInvocationMaskHUAWEI))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetMemoryRemoteAddressNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetMemoryRemoteAddressNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPipelinePropertiesEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPipelinePropertiesEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetPatchControlPointsEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPatchControlPointsEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetRasterizerDiscardEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetRasterizerDiscardEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthBiasEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthBiasEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetLogicOpEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetLogicOpEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetPrimitiveRestartEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPrimitiveRestartEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetColorWriteEnableEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetColorWriteEnableEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdDrawMultiEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawMultiEXT))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdDrawMultiIndexedEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawMultiIndexedEXT))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCreateMicromapEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateMicromapEXT))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyMicromapEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyMicromapEXT))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCmdBuildMicromapsEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBuildMicromapsEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkBuildMicromapsEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBuildMicromapsEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCopyMicromapEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyMicromapEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCopyMicromapToMemoryEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyMicromapToMemoryEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCopyMemoryToMicromapEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyMemoryToMicromapEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkWriteMicromapsPropertiesEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkWriteMicromapsPropertiesEXT))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdCopyMicromapEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyMicromapEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyMicromapToMemoryEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyMicromapToMemoryEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyMemoryToMicromapEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyMemoryToMicromapEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdWriteMicromapsPropertiesEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWriteMicromapsPropertiesEXT))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkGetDeviceMicromapCompatibilityEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceMicromapCompatibilityEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetMicromapBuildSizesEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetMicromapBuildSizesEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdDrawClusterHUAWEI(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawClusterHUAWEI))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdDrawClusterIndirectHUAWEI(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawClusterIndirectHUAWEI))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkSetDeviceMemoryPriorityEXT(uint64_t a0, uint64_t a1, float a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, float))vk_dev_fn((void *)a0, VKI_vkSetDeviceMemoryPriorityEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDescriptorSetLayoutHostMappingInfoVALVE(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDescriptorSetLayoutHostMappingInfoVALVE))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetDescriptorSetHostMappingVALVE(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDescriptorSetHostMappingVALVE))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdCopyMemoryIndirectNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyMemoryIndirectNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdCopyMemoryToImageIndirectNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyMemoryToImageIndirectNV))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdDecompressMemoryNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDecompressMemoryNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdDecompressMemoryIndirectCountNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDecompressMemoryIndirectCountNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetPipelineIndirectMemoryRequirementsNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPipelineIndirectMemoryRequirementsNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdUpdatePipelineIndirectBufferNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdUpdatePipelineIndirectBufferNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPipelineIndirectDeviceAddressNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetPipelineIndirectDeviceAddressNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetTessellationDomainOriginEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetTessellationDomainOriginEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthClampEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthClampEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetPolygonModeEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetPolygonModeEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetRasterizationSamplesEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetRasterizationSamplesEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetSampleMaskEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetSampleMaskEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetAlphaToCoverageEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetAlphaToCoverageEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetAlphaToOneEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetAlphaToOneEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetLogicOpEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetLogicOpEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetColorBlendEnableEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetColorBlendEnableEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetColorBlendEquationEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetColorBlendEquationEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetColorWriteMaskEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetColorWriteMaskEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetRasterizationStreamEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetRasterizationStreamEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetConservativeRasterizationModeEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetConservativeRasterizationModeEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetExtraPrimitiveOverestimationSizeEXT(uint64_t a0, float a1)
{
    return ((uint64_t (*)(uint64_t, float))vk_dev_fn((void *)a0, VKI_vkCmdSetExtraPrimitiveOverestimationSizeEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthClipEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthClipEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetSampleLocationsEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetSampleLocationsEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetColorBlendAdvancedEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetColorBlendAdvancedEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetProvokingVertexModeEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetProvokingVertexModeEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetLineRasterizationModeEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetLineRasterizationModeEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetLineStippleEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetLineStippleEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetDepthClipNegativeOneToOneEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetDepthClipNegativeOneToOneEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetViewportWScalingEnableNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetViewportWScalingEnableNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetViewportSwizzleNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetViewportSwizzleNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetCoverageToColorEnableNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCoverageToColorEnableNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetCoverageToColorLocationNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCoverageToColorLocationNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetCoverageModulationModeNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCoverageModulationModeNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetCoverageModulationTableEnableNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCoverageModulationTableEnableNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetCoverageModulationTableNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCoverageModulationTableNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCmdSetShadingRateImageEnableNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetShadingRateImageEnableNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetRepresentativeFragmentTestEnableNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetRepresentativeFragmentTestEnableNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetCoverageReductionModeNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetCoverageReductionModeNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetShaderModuleIdentifierEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetShaderModuleIdentifierEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetShaderModuleCreateInfoIdentifierEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetShaderModuleCreateInfoIdentifierEXT))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetPhysicalDeviceOpticalFlowImageFormatsNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_inst_fn((void *)a0, VKI_vkGetPhysicalDeviceOpticalFlowImageFormatsNV))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCreateOpticalFlowSessionNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateOpticalFlowSessionNV))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyOpticalFlowSessionNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyOpticalFlowSessionNV))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkBindOpticalFlowSessionImageNV(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBindOpticalFlowSessionImageNV))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdOpticalFlowExecuteNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdOpticalFlowExecuteNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCreateShadersEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateShadersEXT))(a0, a1, a2, 0, a4);
}

WINAPI uint64_t vulkan_vkDestroyShaderEXT(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyShaderEXT))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkGetShaderBinaryDataEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetShaderBinaryDataEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdBindShadersEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBindShadersEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetFramebufferTilePropertiesQCOM(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetFramebufferTilePropertiesQCOM))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkGetDynamicRenderingTilePropertiesQCOM(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDynamicRenderingTilePropertiesQCOM))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkSetLatencySleepModeNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetLatencySleepModeNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkLatencySleepNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkLatencySleepNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkSetLatencyMarkerNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkSetLatencyMarkerNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetLatencyTimingsNV(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetLatencyTimingsNV))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkQueueNotifyOutOfBandNV(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkQueueNotifyOutOfBandNV))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdSetAttachmentFeedbackLoopEnableEXT(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetAttachmentFeedbackLoopEnableEXT))(a0, a1);
}

WINAPI uint64_t vulkan_vkCreateAccelerationStructureKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateAccelerationStructureKHR))(a0, a1, 0, a3);
}

WINAPI uint64_t vulkan_vkDestroyAccelerationStructureKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkDestroyAccelerationStructureKHR))(a0, a1, 0);
}

WINAPI uint64_t vulkan_vkCmdBuildAccelerationStructuresKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBuildAccelerationStructuresKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdBuildAccelerationStructuresIndirectKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdBuildAccelerationStructuresIndirectKHR))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkBuildAccelerationStructuresKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkBuildAccelerationStructuresKHR))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCopyAccelerationStructureKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyAccelerationStructureKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCopyAccelerationStructureToMemoryKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyAccelerationStructureToMemoryKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkCopyMemoryToAccelerationStructureKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCopyMemoryToAccelerationStructureKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkWriteAccelerationStructuresPropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkWriteAccelerationStructuresPropertiesKHR))(a0, a1, a2, a3, a4, a5, a6);
}

WINAPI uint64_t vulkan_vkCmdCopyAccelerationStructureKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyAccelerationStructureKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyAccelerationStructureToMemoryKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyAccelerationStructureToMemoryKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdCopyMemoryToAccelerationStructureKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdCopyMemoryToAccelerationStructureKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkGetAccelerationStructureDeviceAddressKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetAccelerationStructureDeviceAddressKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdWriteAccelerationStructuresPropertiesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdWriteAccelerationStructuresPropertiesKHR))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkGetDeviceAccelerationStructureCompatibilityKHR(uint64_t a0, uint64_t a1, uint64_t a2)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetDeviceAccelerationStructureCompatibilityKHR))(a0, a1, a2);
}

WINAPI uint64_t vulkan_vkGetAccelerationStructureBuildSizesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetAccelerationStructureBuildSizesKHR))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdTraceRaysKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdTraceRaysKHR))(a0, a1, a2, a3, a4, a5, a6, a7);
}

WINAPI uint64_t vulkan_vkCreateRayTracingPipelinesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCreateRayTracingPipelinesKHR))(a0, a1, a2, a3, a4, 0, a6);
}

WINAPI uint64_t vulkan_vkGetRayTracingCaptureReplayShaderGroupHandlesKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetRayTracingCaptureReplayShaderGroupHandlesKHR))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkCmdTraceRaysIndirectKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdTraceRaysIndirectKHR))(a0, a1, a2, a3, a4, a5);
}

WINAPI uint64_t vulkan_vkGetRayTracingShaderGroupStackSizeKHR(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkGetRayTracingShaderGroupStackSizeKHR))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdSetRayTracingPipelineStackSizeKHR(uint64_t a0, uint64_t a1)
{
    return ((uint64_t (*)(uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdSetRayTracingPipelineStackSizeKHR))(a0, a1);
}

WINAPI uint64_t vulkan_vkCmdDrawMeshTasksEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawMeshTasksEXT))(a0, a1, a2, a3);
}

WINAPI uint64_t vulkan_vkCmdDrawMeshTasksIndirectEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawMeshTasksIndirectEXT))(a0, a1, a2, a3, a4);
}

WINAPI uint64_t vulkan_vkCmdDrawMeshTasksIndirectCountEXT(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))vk_dev_fn((void *)a0, VKI_vkCmdDrawMeshTasksIndirectCountEXT))(a0, a1, a2, a3, a4, a5, a6);
}

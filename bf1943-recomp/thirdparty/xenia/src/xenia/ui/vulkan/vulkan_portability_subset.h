// Compatibility for SDKs that do not expose VK_KHR_portability_subset.
// The extension remains relevant to existing portability drivers (MoltenVK).
// ABI from Khronos Vulkan-Headers v1.4.350, vulkan_core.h and vulkan_beta.h
// (SPDX-License-Identifier: Apache-2.0 OR MIT, Copyright Khronos Group).
#pragma once
#include <vulkan/vulkan.h>

namespace xe::ui::vulkan {
#ifdef VK_KHR_portability_subset
using PortabilitySubsetFeatures = VkPhysicalDevicePortabilitySubsetFeaturesKHR;
inline constexpr VkStructureType kPortabilitySubsetFeaturesType =
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR;
#else
// The declarations are absent from Vulkan-Headers 1.4.370 even with beta
// extensions enabled. Keep the existing extension ABI for drivers that still
// advertise it; the device code only links this structure when advertised.
struct PortabilitySubsetFeatures {
  VkStructureType sType;
  void* pNext;
  VkBool32 constantAlphaColorBlendFactors;
  VkBool32 events;
  VkBool32 imageViewFormatReinterpretation;
  VkBool32 imageViewFormatSwizzle;
  VkBool32 imageView2DOn3DImage;
  VkBool32 multisampleArrayImage;
  VkBool32 mutableComparisonSamplers;
  VkBool32 pointPolygons;
  VkBool32 samplerMipLodBias;
  VkBool32 separateStencilMaskRef;
  VkBool32 shaderSampleRateInterpolationFunctions;
  VkBool32 tessellationIsolines;
  VkBool32 tessellationPointMode;
  VkBool32 triangleFans;
  VkBool32 vertexAttributeAccessBeyondStride;
};
inline constexpr VkStructureType kPortabilitySubsetFeaturesType =
    static_cast<VkStructureType>(1000163000);
#endif
}  // namespace xe::ui::vulkan

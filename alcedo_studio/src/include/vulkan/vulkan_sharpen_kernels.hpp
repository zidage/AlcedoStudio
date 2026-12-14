//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The kernel group `sharpen` (src/edit/runtime/vulkan/shader/sharpen.slang): Sharpen of a Color
// Grade and of the DRT/Post finish (#1492).

#pragma once

#include <volk.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::sharpen_kernels {

/// The horizontal Gaussian sums of the detail signal at both sigmas and its horizontal extrema.
inline constexpr std::string_view kBlurHorizontal     = "sharpen_blur_h";
/// The vertical sums, the detail bands and their weights, the composition, and the mix.
inline constexpr std::string_view kApply              = "sharpen_apply";
/// Pixels of one row segment of `sharpen_blur_h` (workgroup 256 x 1 x 1).
inline constexpr uint32_t         kRowGroup           = 256;
/// Workgroup 8 x 8 x 1 of `sharpen_apply`.
inline constexpr uint32_t         kTileEdge           = 8;
/// Bytes of the horizontal result of one pixel (`SharpenRow`: two floats and two halves).
inline constexpr uint32_t         kRowBytes           = 12;
/// The RGBA32F storage image of a cached source image; a dummy when the source is a buffer.
inline constexpr uint32_t         kSourceBinding      = 0;
/// The RGBA32F destination image of `sharpen_apply`; a dummy for a buffer destination.
inline constexpr uint32_t         kDestinationBinding = 1;
/// The RGBA32F storage image of a cached mix source; a dummy otherwise.
inline constexpr uint32_t         kMixSourceBinding   = 2;
/// The R8 storage image of the mask; a dummy without a mask.
inline constexpr uint32_t         kMaskBinding        = 3;

/// Push constants of `sharpen_blur_h` (scalar layout).
struct BlurPushConstants {
  VkDeviceAddress params     = 0;  ///< GradeNeighborParams (312 bytes)
  VkDeviceAddress source     = 0;  ///< RGBA32F row-major, or 0: the source image binding
  VkDeviceAddress horizontal = 0;  ///< kRowBytes for each pixel, row-major
  uint32_t        width      = 0;
  uint32_t        height     = 0;
};
static_assert(sizeof(BlurPushConstants) == 32);

/// Push constants of `sharpen_apply` (scalar layout).
struct ApplyPushConstants {
  VkDeviceAddress params      = 0;  ///< GradeNeighborParams (312 bytes)
  VkDeviceAddress source      = 0;  ///< RGBA32F row-major, or 0: the source image binding
  VkDeviceAddress horizontal  = 0;  ///< the result of `sharpen_blur_h`
  VkDeviceAddress destination = 0;  ///< RGBA32F row-major, or 0: the destination image binding
  VkDeviceAddress mix_source  = 0;  ///< RGBA32F row-major, or 0: the mix image binding
  uint32_t        width       = 0;
  uint32_t        height      = 0;
  uint32_t        apply_mix   = 0;
  uint32_t        has_mask    = 0;
  float           grade_mix   = 1.0F;
  uint32_t        pad         = 0;
};
static_assert(sizeof(ApplyPushConstants) == 64);

[[nodiscard]] inline auto BlurDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kBlurHorizontal),
          {{kSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(BlurPushConstants),
          {}};
}

[[nodiscard]] inline auto ApplyDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kApply),
          {{kSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
           {kDestinationBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
           {kMixSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
           {kMaskBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(ApplyPushConstants),
          {}};
}

[[nodiscard]] inline auto AllDescriptors() -> std::vector<VulkanKernelDescriptor> {
  return {BlurDescriptor(), ApplyDescriptor()};
}

}  // namespace alcedo::vulkan::sharpen_kernels

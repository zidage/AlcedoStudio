//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group `demosaic_lmmse`
// (src/decoders/processor/operators/gpu/vulkan_shader/demosaic_lmmse.slang): the Bayer demosaic
// by directional linear minimum mean square-error estimation (Zhang and Wu, 2005). The design is
// in docs/roadmap/alcedo_studio/edit/vulkan_lmmse_demosaic_design.md.

#pragma once

#include <volk.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"
#include "vulkan/vulkan_raw_pack_kernels.hpp"

namespace alcedo::vulkan::lmmse_kernels {

/// U16 CFA samples to the U16 CFA code, in place.
inline constexpr std::string_view kEncodeCfa          = "lmmse_encode_cfa";
/// The CFA code to the difference words: the fused estimate at each red and blue site.
inline constexpr std::string_view kEstimateDifference = "lmmse_estimate_difference";
/// The CFA code and the difference words to the destination image.
inline constexpr std::string_view kPack               = "lmmse_pack_crop_inverse_orient";
/// The CFA code and the difference words to R, G, B planes.
inline constexpr std::string_view kPlanes             = "lmmse_rgb_planes";
/// Workgroup 16 x 16 x 1 for the four kernels.
inline constexpr uint32_t         kGroupSize          = 16;
/// The RGBA32F storage image that `lmmse_pack_crop_inverse_orient` writes (set 0).
inline constexpr uint32_t         kDestinationBinding = 0;
/// The words in a row of the dispatch of `lmmse_encode_cfa`.
inline constexpr uint32_t         kEncodeGridWidth    = 4096;

/// The toe of the companding curve v = sqrt(x + toe^2) - toe of the CFA code.
inline constexpr float            kCompandToe         = 0.0625F;

/// Push constants of `lmmse_encode_cfa` (scalar layout).
struct EncodePushConstants {
  VkDeviceAddress cfa           = 0;  ///< width * height U16 values, 4-byte aligned
  VkDeviceAddress parameters    = 0;  ///< `raw_core_kernels::ToLinearRefParameters`
  uint32_t        sample_count  = 0;
  uint32_t        grid_width    = kEncodeGridWidth;
  float           toe           = kCompandToe;
  float           inverse_range = 1.0F;  ///< 1 / the companded value of `range_max`
  float           range_max     = 1.0F;  ///< upper limit of a linear sample
  uint32_t        reserved      = 0;
};
static_assert(sizeof(EncodePushConstants) == 40);

/// Push constants of `lmmse_estimate_difference` (scalar layout).
struct DifferencePushConstants {
  VkDeviceAddress cfa        = 0;
  VkDeviceAddress difference = 0;  ///< one 32-bit word for each 2 x 2 cell
  uint32_t        width      = 0;
  uint32_t        height     = 0;
  uint32_t        red_x      = 0;  ///< the position of red in a 2 x 2 cell
  uint32_t        red_y      = 0;
};
static_assert(sizeof(DifferencePushConstants) == 32);

/// Push constants of `lmmse_pack_crop_inverse_orient` (scalar layout).
struct PackPushConstants {
  VkDeviceAddress                    cfa        = 0;
  VkDeviceAddress                    difference = 0;
  raw_pack_kernels::PackOrientParams params;
  uint32_t                           width  = 0;
  uint32_t                           height = 0;
  uint32_t                           red_x  = 0;
  uint32_t                           red_y  = 0;
  float                              toe    = kCompandToe;
  float                              range  = 1.0F;  ///< the companded value of the sample limit
};
static_assert(sizeof(PackPushConstants) == 88);

/// Push constants of `lmmse_rgb_planes` (scalar layout).
struct PlanesPushConstants {
  VkDeviceAddress cfa        = 0;
  VkDeviceAddress difference = 0;
  VkDeviceAddress r          = 0;  ///< width * height float values each
  VkDeviceAddress g          = 0;
  VkDeviceAddress b          = 0;
  uint32_t        width      = 0;
  uint32_t        height     = 0;
  uint32_t        red_x      = 0;
  uint32_t        red_y      = 0;
  float           toe        = kCompandToe;
  float           range      = 1.0F;
};
static_assert(sizeof(PlanesPushConstants) == 64);

[[nodiscard]] inline auto EncodeCfaDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kEncodeCfa), {}, sizeof(EncodePushConstants), {}};
}

[[nodiscard]] inline auto EstimateDifferenceDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kEstimateDifference), {}, sizeof(DifferencePushConstants), {}};
}

[[nodiscard]] inline auto PackDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kPack),
          {{kDestinationBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(PackPushConstants),
          {}};
}

[[nodiscard]] inline auto PlanesDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kPlanes), {}, sizeof(PlanesPushConstants), {}};
}

[[nodiscard]] inline auto AllDescriptors() -> std::vector<VulkanKernelDescriptor> {
  return {EncodeCfaDescriptor(), EstimateDifferenceDescriptor(), PackDescriptor(),
          PlanesDescriptor()};
}

}  // namespace alcedo::vulkan::lmmse_kernels

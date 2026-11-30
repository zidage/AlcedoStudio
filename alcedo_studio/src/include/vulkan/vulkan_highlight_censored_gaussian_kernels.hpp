//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group `highlight_censored_gaussian`
// (src/decoders/processor/operators/gpu/vulkan_shader/highlight_censored_gaussian.slang): the
// highlight reconstruction by a local censored Gaussian estimate (#1275). The parameters are in
// include/decoders/processor/operators/highlight_censored_gaussian.hpp.

#pragma once

#include <volk.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"
#include "vulkan/vulkan_raw_pack_kernels.hpp"

namespace alcedo::vulkan::highlight_gaussian_kernels {

/// The moments of each 4 x 4 cell of the crop: level 0 of the moment pyramid.
inline constexpr std::string_view kCellStatistics     = "hcg_cell_statistics";
/// The next level of the moment pyramid (2 x 2 sums).
inline constexpr std::string_view kReduce             = "hcg_reduce";
/// One level of the combined pyramid.
inline constexpr std::string_view kCombine            = "hcg_combine";
/// The reconstruction of the crop and the pack into the destination image.
inline constexpr std::string_view kReconstructPack    = "hcg_reconstruct_pack";
/// Workgroup 16 x 16 x 1 for every kernel.
inline constexpr uint32_t         kGroupSize          = 16;
/// The RGBA32F storage image of `hcg_reconstruct_pack` (set 0).
inline constexpr uint32_t         kDestinationBinding = 0;

/// Push constants of `hcg_cell_statistics` (scalar layout).
struct StatisticsPushConstants {
  VkDeviceAddress r            = 0;  ///< the R plane, or the RGBA buffer when `rgba` is 1
  VkDeviceAddress g            = 0;  ///< the G plane; 0 for RGBA
  VkDeviceAddress b            = 0;  ///< the B plane; 0 for RGBA
  VkDeviceAddress moments      = 0;  ///< level 0 of the moment pyramid
  float           clip_r       = 0.0F;
  float           clip_g       = 0.0F;
  float           clip_b       = 0.0F;
  float           censor_start = 0.0F;
  float           min_value    = 0.0F;
  uint32_t        crop_x       = 0;
  uint32_t        crop_y       = 0;
  uint32_t        width        = 0;  ///< the crop width
  uint32_t        height       = 0;  ///< the crop height
  uint32_t        stride       = 0;  ///< texels in a row of the source
  uint32_t        rgba         = 0;
  uint32_t        reserved     = 0;
};
static_assert(sizeof(StatisticsPushConstants) == 80);

/// Push constants of `hcg_reduce` (scalar layout).
struct ReducePushConstants {
  VkDeviceAddress source        = 0;  ///< moment level k
  VkDeviceAddress destination   = 0;  ///< moment level k + 1
  uint32_t        source_width  = 0;
  uint32_t        source_height = 0;
  uint32_t        width         = 0;  ///< cells of level k + 1
  uint32_t        height        = 0;
};
static_assert(sizeof(ReducePushConstants) == 32);

/// Push constants of `hcg_combine` (scalar layout).
struct CombinePushConstants {
  VkDeviceAddress moments        = 0;  ///< moment level k
  VkDeviceAddress coarser        = 0;  ///< combined level k + 1; 0 for the last level
  VkDeviceAddress combined       = 0;  ///< combined level k
  uint32_t        width          = 0;  ///< cells of level k
  uint32_t        height         = 0;
  uint32_t        coarser_width  = 0;
  uint32_t        coarser_height = 0;
  float           coarser_weight = 0.0F;
  uint32_t        has_coarser    = 0;
};
static_assert(sizeof(CombinePushConstants) == 48);

/// Push constants of `hcg_reconstruct_pack` (scalar layout).
struct ReconstructPushConstants {
  VkDeviceAddress                    r        = 0;
  VkDeviceAddress                    g        = 0;
  VkDeviceAddress                    b        = 0;
  VkDeviceAddress                    combined = 0;  ///< combined level 0
  raw_pack_kernels::PackOrientParams pack;
  float                              clip_r         = 0.0F;
  float                              clip_g         = 0.0F;
  float                              clip_b         = 0.0F;
  float                              censor_start   = 0.0F;
  float                              min_value      = 0.0F;
  float                              prior_weight   = 0.0F;
  float                              prior_variance = 0.0F;
  float                              variance_floor = 0.0F;
  float                              chroma_keep    = 0.0F;
  uint32_t                           rgba           = 0;
};
static_assert(sizeof(ReconstructPushConstants) == 120);

[[nodiscard]] inline auto StatisticsDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kCellStatistics), {}, sizeof(StatisticsPushConstants), {}};
}

[[nodiscard]] inline auto ReduceDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kReduce), {}, sizeof(ReducePushConstants), {}};
}

[[nodiscard]] inline auto CombineDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kCombine), {}, sizeof(CombinePushConstants), {}};
}

[[nodiscard]] inline auto ReconstructPackDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kReconstructPack),
          {{kDestinationBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(ReconstructPushConstants),
          {}};
}

[[nodiscard]] inline auto AllDescriptors() -> std::vector<VulkanKernelDescriptor> {
  return {StatisticsDescriptor(), ReduceDescriptor(), CombineDescriptor(),
          ReconstructPackDescriptor()};
}

}  // namespace alcedo::vulkan::highlight_gaussian_kernels

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The kernel group `clarity` (src/edit/runtime/vulkan/shader/clarity.slang): Clarity of a Color
// Grade and of the DRT/Post finish (#1493). The pyramid levels use `local_tone_pyr_down` and
// `local_tone_collapse` of the group `local_tone`.

#pragma once

#include <volk.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::clarity_kernels {

/// The detail signal of each pixel into a plane.
inline constexpr std::string_view kSignal             = "clarity_signal";
/// Level 1 of the pyramid of the remap correction of one reference value.
inline constexpr std::string_view kRemapDown          = "clarity_remap_down";
/// The weighted Laplacian of one reference value into the correction of a band level.
inline constexpr std::string_view kAccumulate         = "clarity_accumulate";
/// The expand of a correction level.
inline constexpr std::string_view kExpand             = "clarity_expand";
/// The correction of each pixel, the composition, and the mix.
inline constexpr std::string_view kApply              = "clarity_apply";
/// Workgroup 16 x 16 x 1 of every kernel.
inline constexpr uint32_t         kGroupSize          = 16;
/// The RGBA32F storage image of a cached source image; a dummy when the source is a buffer.
inline constexpr uint32_t         kSourceBinding      = 0;
/// The RGBA32F destination image of `clarity_apply`; a dummy for a buffer destination.
inline constexpr uint32_t         kDestinationBinding = 1;
/// The RGBA32F storage image of a cached mix source; a dummy otherwise.
inline constexpr uint32_t         kMixSourceBinding   = 2;
/// The R8 storage image of the mask; a dummy without a mask.
inline constexpr uint32_t         kMaskBinding        = 3;

/// `ClarityAccumulatePushConstants::flags`: the first reference value; its tent extends below it.
inline constexpr uint32_t         kFirstSample        = 1;
/// The last reference value; its tent extends above it.
inline constexpr uint32_t         kLastSample         = 2;
/// Write the contribution instead of adding it.
inline constexpr uint32_t         kAssign             = 4;
/// Fade the contribution out near black (the scene signal).
inline constexpr uint32_t         kBlackFade          = 8;

/// Push constants of `clarity_signal` (scalar layout).
struct SignalPushConstants {
  VkDeviceAddress source = 0;  ///< RGBA32F row-major, or 0: the source image binding
  VkDeviceAddress output = 0;  ///< R32F plane of width x height
  uint32_t        width  = 0;
  uint32_t        height = 0;
  uint32_t        signal = 0;  ///< DetailSignal
  uint32_t        pad    = 0;
};
static_assert(sizeof(SignalPushConstants) == 32);

/// Push constants of `clarity_remap_down` (scalar layout).
struct RemapDownPushConstants {
  VkDeviceAddress source           = 0;  ///< the plane of the signal (level 0)
  VkDeviceAddress output           = 0;  ///< level 1 of the remap correction
  int32_t         src_width        = 0;
  int32_t         src_height       = 0;
  int32_t         dst_width        = 0;
  int32_t         dst_height       = 0;
  float           gamma            = 0.0F;
  float           gain             = 0.0F;
  float           inv_two_sigma_sq = 0.0F;
  uint32_t        pad              = 0;
};
static_assert(sizeof(RemapDownPushConstants) == 48);

/// Push constants of `clarity_accumulate` (scalar layout).
struct AccumulatePushConstants {
  VkDeviceAddress fine             = 0;  ///< the remap correction at this level, or 0 at level 0
  VkDeviceAddress coarse           = 0;  ///< the remap correction one level up
  VkDeviceAddress guide            = 0;  ///< the Gaussian pyramid of the signal at this level
  VkDeviceAddress output           = 0;  ///< the correction of this level
  int32_t         width            = 0;
  int32_t         height           = 0;
  int32_t         coarse_width     = 0;
  int32_t         coarse_height    = 0;
  float           gamma            = 0.0F;
  float           gamma_step       = 1.0F;
  float           gain             = 0.0F;
  float           inv_two_sigma_sq = 0.0F;
  float           level_weight     = 0.0F;
  float           midtone_emphasis = 0.0F;
  float           midtone_center   = 0.0F;
  float           inv_two_width_sq = 0.0F;
  float           black_fade_low   = 0.0F;
  float           black_fade_high  = 0.0F;
  uint32_t        flags            = 0;
  uint32_t        pad              = 0;
};
static_assert(sizeof(AccumulatePushConstants) == 96);

/// Push constants of `clarity_expand` (scalar layout).
struct ExpandPushConstants {
  VkDeviceAddress coarse        = 0;
  VkDeviceAddress output        = 0;
  int32_t         width         = 0;
  int32_t         height        = 0;
  int32_t         coarse_width  = 0;
  int32_t         coarse_height = 0;
};
static_assert(sizeof(ExpandPushConstants) == 32);

/// Push constants of `clarity_apply` (scalar layout).
struct ApplyPushConstants {
  VkDeviceAddress source        = 0;  ///< RGBA32F row-major, or 0: the source image binding
  VkDeviceAddress destination   = 0;  ///< RGBA32F row-major, or 0: the destination image binding
  VkDeviceAddress mix_source    = 0;  ///< RGBA32F row-major, or 0: the mix image binding
  VkDeviceAddress fine          = 0;  ///< the correction at level 0, or 0
  VkDeviceAddress coarse        = 0;  ///< the correction at level 1, or 0
  uint32_t        width         = 0;
  uint32_t        height        = 0;
  int32_t         coarse_width  = 0;
  int32_t         coarse_height = 0;
  uint32_t        signal        = 0;  ///< DetailSignal
  uint32_t        apply_mix     = 0;
  uint32_t        has_mask      = 0;
  float           grade_mix     = 1.0F;
};
static_assert(sizeof(ApplyPushConstants) == 72);

template <class PushConstants>
[[nodiscard]] inline auto Descriptor(std::string_view                 kernel,
                                     std::vector<VulkanKernelBinding> bindings)
    -> VulkanKernelDescriptor {
  return {std::string(kernel), std::move(bindings), sizeof(PushConstants), {}};
}

[[nodiscard]] inline auto SignalDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<SignalPushConstants>(kSignal,
                                         {{kSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}});
}

[[nodiscard]] inline auto RemapDownDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<RemapDownPushConstants>(kRemapDown, {});
}

[[nodiscard]] inline auto AccumulateDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<AccumulatePushConstants>(kAccumulate, {});
}

[[nodiscard]] inline auto ExpandDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ExpandPushConstants>(kExpand, {});
}

[[nodiscard]] inline auto ApplyDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ApplyPushConstants>(kApply,
                                        {{kSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
                                         {kDestinationBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
                                         {kMixSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
                                         {kMaskBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}});
}

[[nodiscard]] inline auto AllDescriptors() -> std::vector<VulkanKernelDescriptor> {
  return {SignalDescriptor(), RemapDownDescriptor(), AccumulateDescriptor(), ExpandDescriptor(),
          ApplyDescriptor()};
}

}  // namespace alcedo::vulkan::clarity_kernels

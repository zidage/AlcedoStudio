//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The kernel group `clarity` (src/edit/runtime/vulkan/shader/clarity.slang): Clarity of a Color
// Grade and of the DRT/Post finish (#1493). The levels of the signal pyramid use
// `local_tone_pyr_down`, and the band levels join with `local_tone_collapse` of the group
// `local_tone`. One pass handles kClaritySamplesPerPass (4) reference values as the channels of
// RGBA32F planes.

#pragma once

#include <volk.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::clarity_kernels {

/// The detail signal of each pixel into a plane; resets the range of the band level.
inline constexpr std::string_view kSignal             = "clarity_signal";
/// The lowest and the highest Gaussian value of the band level. A pass whose reference values no
/// texel of the band reads does nothing.
inline constexpr std::string_view kRange               = "clarity_range";
/// Level 2 (and level 1) of the remap pyramids of four reference values, from the signal.
inline constexpr std::string_view kRemapDown          = "clarity_remap_down";
/// A level down of the four remap pyramids.
inline constexpr std::string_view kDown                = "clarity_down";
/// The weighted Laplacians of four reference values into the corrections of both band levels.
inline constexpr std::string_view kAccumulate         = "clarity_accumulate";
/// The expand of a correction level.
inline constexpr std::string_view kExpand             = "clarity_expand";
/// The correction of each pixel, the composition, and the mix.
inline constexpr std::string_view kApply              = "clarity_apply";
/// Workgroup 16 x 16 x 1 of every kernel.
inline constexpr uint32_t         kGroupSize          = 16;
/// Level-2 texels along each axis of one workgroup of `clarity_remap_down`.
inline constexpr uint32_t         kRemapDownOutputTile = 8;
/// The RGBA32F storage image of a cached source image; a dummy when the source is a buffer.
inline constexpr uint32_t         kSourceBinding      = 0;
/// The RGBA32F destination image of `clarity_apply`; a dummy for a buffer destination.
inline constexpr uint32_t         kDestinationBinding = 1;
/// The RGBA32F storage image of a cached mix source; a dummy otherwise.
inline constexpr uint32_t         kMixSourceBinding   = 2;
/// The R8 storage image of the mask; a dummy without a mask.
inline constexpr uint32_t         kMaskBinding        = 3;

/// `AccumulatePushConstants::flags`: the first pass; the tent of its first reference value
/// extends below it.
inline constexpr uint32_t         kFirstPass           = 1;
/// The last pass; the tent of its last reference value extends above it.
inline constexpr uint32_t         kLastPass            = 2;
/// Write the contribution instead of adding it.
inline constexpr uint32_t         kAssign             = 4;
/// Fade the contribution out near black (the scene signal).
inline constexpr uint32_t         kBlackFade          = 8;
/// The fine remap already holds the dot product with the reference weights.
inline constexpr uint32_t         kInterpolatedFine    = 16;

/// Push constants of `clarity_signal` (scalar layout).
struct SignalPushConstants {
  VkDeviceAddress source = 0;  ///< RGBA32F row-major, or 0: the source image binding
  VkDeviceAddress output = 0;  ///< R32F plane of width x height
  VkDeviceAddress range  = 0;  ///< two uint32: reset to the empty range
  uint32_t        width  = 0;
  uint32_t        height = 0;
  uint32_t        signal = 0;  ///< DetailSignal
  uint32_t        pad    = 0;
};
static_assert(sizeof(SignalPushConstants) == 40);

/// Push constants of `clarity_range` (scalar layout).
struct RangePushConstants {
  VkDeviceAddress guide_upper = 0;  ///< Coarser guide for the same area
  VkDeviceAddress guide  = 0;  ///< R32F Gaussian pyramid of the signal at the band level
  VkDeviceAddress range       = 0;  ///< min/max keys for the image, then each group
  int32_t         width  = 0;
  int32_t         height = 0;
};
static_assert(sizeof(RangePushConstants) == 32);

/// Push constants of `clarity_remap_down` (scalar layout).
struct RemapDownPushConstants {
  VkDeviceAddress source           = 0;  ///< R32F plane of the signal (level 0)
  VkDeviceAddress output           = 0;  ///< RGBA32F level 2 of the four remap pyramids
  VkDeviceAddress output_level1    = 0;  ///< RGBA32F at band 0, R32F at band 1, else absent
  VkDeviceAddress guide_level1     = 0;  ///< Interpolate level 1 before storage at band 1
  VkDeviceAddress range            = 0;  ///< the range of the band level
  int32_t         src_width        = 0;
  int32_t         src_height       = 0;
  int32_t         level1_width     = 0;
  int32_t         level1_height    = 0;
  int32_t         dst_width        = 0;
  int32_t         dst_height       = 0;
  float           gamma            = 0.0F;  ///< channel x; channel i adds i * gamma_step
  float           gamma_step       = 1.0F;
  float           gain             = 0.0F;
  float           inv_two_sigma_sq = 0.0F;
  uint32_t        flags            = 0;  ///< kFirstPass | kLastPass
  uint32_t        band_level       = 0;
};
static_assert(sizeof(RemapDownPushConstants) == 88);

/// Push constants of `clarity_down` (scalar layout).
struct DownPushConstants {
  VkDeviceAddress source     = 0;  ///< RGBA32F
  VkDeviceAddress output     = 0;  ///< RGBA32F
  VkDeviceAddress range      = 0;  ///< the range of the band level
  int32_t         src_width  = 0;
  int32_t         src_height = 0;
  int32_t         dst_width  = 0;
  int32_t         dst_height = 0;
  float           gamma      = 0.0F;  ///< channel x of this pass
  float           gamma_step = 1.0F;
  uint32_t        flags      = 0;  ///< kFirstPass | kLastPass
  uint32_t        pad        = 0;
};
static_assert(sizeof(DownPushConstants) == 56);

/// Push constants of `clarity_accumulate` (scalar layout). The dispatch covers the band level;
/// each level up has (size + 1) / 2 texels along each axis.
struct AccumulatePushConstants {
  VkDeviceAddress fine               = 0;  ///< R32F at band 1, RGBA32F above, else absent
  VkDeviceAddress middle = 0;  ///< RGBA32F remap corrections one level up
  VkDeviceAddress coarse = 0;  ///< RGBA32F remap corrections two levels up
  VkDeviceAddress guide  = 0;  ///< R32F Gaussian pyramid of the signal at the band level
  VkDeviceAddress guide_upper        = 0;  ///< the same one level up
  VkDeviceAddress output             = 0;  ///< R32F correction of the band level
  VkDeviceAddress output_upper       = 0;  ///< R32F correction one level up
  VkDeviceAddress range              = 0;  ///< the range of the band level
  int32_t         width              = 0;
  int32_t         height             = 0;
  float           gamma              = 0.0F;  ///< channel x of this pass
  float           gamma_step         = 1.0F;
  float           gain               = 0.0F;
  float           inv_two_sigma_sq   = 0.0F;
  float           level_weight       = 0.0F;
  float           level_weight_upper = 0.0F;
  float           midtone_emphasis   = 0.0F;
  float           midtone_center     = 0.0F;
  float           inv_two_width_sq   = 0.0F;
  float           black_fade_low     = 0.0F;
  float           black_fade_high    = 0.0F;
  uint32_t        flags              = 0;
};
static_assert(sizeof(AccumulatePushConstants) == 120);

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

[[nodiscard]] inline auto RangeDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<RangePushConstants>(kRange, {});
}

[[nodiscard]] inline auto RemapDownDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<RemapDownPushConstants>(kRemapDown, {});
}

[[nodiscard]] inline auto DownDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<DownPushConstants>(kDown, {});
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
  return {SignalDescriptor(),     RangeDescriptor(),  RemapDownDescriptor(), DownDescriptor(),
          AccumulateDescriptor(), ExpandDescriptor(), ApplyDescriptor()};
}

}  // namespace alcedo::vulkan::clarity_kernels

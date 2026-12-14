//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The kernel group `clarity` (src/edit/runtime/vulkan/shader/clarity.slang): Clarity of a Color
// Grade and of the DRT/Post finish (#1493), the countershading of its light-and-shadow band
// (#1530). The levels of the signal pyramid and of the pooled texture use `local_tone_pyr_down`
// of the group `local_tone`. A float2 plane holds two values of each texel.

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
/// The band sum and the activity of one level, from the level above.
inline constexpr std::string_view kBand               = "clarity_band";
/// The gain map of the gain level from the blurred activity.
inline constexpr std::string_view kGain               = "clarity_gain";
/// sqrt|B_l| of a snap level.
inline constexpr std::string_view kTexture            = "clarity_texture";
/// The expand of a plane.
inline constexpr std::string_view kExpand             = "clarity_expand";
/// The correction of one level from the level above.
inline constexpr std::string_view kCorrect            = "clarity_correct";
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

/// `GainPushConstants::flags`: fade the gain out near black (the scene signal).
inline constexpr uint32_t         kBlackFade          = 1;
/// `CorrectPushConstants::flags` and `ApplyPushConstants::flags`: the coarse plane holds the band
/// sum and the gain map of the gain level, not a correction.
inline constexpr uint32_t         kFromBand           = 2;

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

/// Push constants of `clarity_band` (scalar layout), at level k of width x height.
struct BandPushConstants {
  VkDeviceAddress fine          = 0;  ///< R32F G_{k-1}
  VkDeviceAddress guide         = 0;  ///< R32F G_k
  VkDeviceAddress coarse_guide  = 0;  ///< R32F G_{k+1}, or 0 when band_weight is 0
  VkDeviceAddress upper         = 0;  ///< float2 (S, A) of level k + 1, or 0 at the top
  VkDeviceAddress output        = 0;  ///< float2 (S, A) of level k
  int32_t         fine_width    = 0;
  int32_t         fine_height   = 0;
  int32_t         width         = 0;
  int32_t         height        = 0;
  int32_t         coarse_width  = 0;
  int32_t         coarse_height = 0;
  float           band_weight   = 0.0F;  ///< of level k
  float           pool_weight   = 0.0F;  ///< the band weight of level k - 1
};
static_assert(sizeof(BandPushConstants) == 72);

/// Push constants of `clarity_gain` (scalar layout).
struct GainPushConstants {
  VkDeviceAddress band             = 0;  ///< float2 (S, A) of the gain level
  VkDeviceAddress guide            = 0;  ///< R32F G of the gain level
  VkDeviceAddress output           = 0;  ///< float2 (S, g) of the gain level
  int32_t         width            = 0;
  int32_t         height           = 0;
  float           gain_scale       = 0.0F;
  float           gain_rate        = 0.0F;
  float           midtone_emphasis = 0.0F;
  float           midtone_center   = 0.0F;
  float           inv_two_width_sq = 0.0F;
  float           black_fade_low   = 0.0F;
  float           black_fade_high  = 0.0F;
  uint32_t        flags            = 0;  ///< kBlackFade
};
static_assert(sizeof(GainPushConstants) == 64);

/// Push constants of `clarity_texture` (scalar layout).
struct TexturePushConstants {
  VkDeviceAddress guide         = 0;  ///< R32F G_l
  VkDeviceAddress coarse_guide  = 0;  ///< R32F G_{l+1}
  VkDeviceAddress output        = 0;  ///< R32F sqrt|B_l|
  int32_t         width         = 0;
  int32_t         height        = 0;
  int32_t         coarse_width  = 0;
  int32_t         coarse_height = 0;
};
static_assert(sizeof(TexturePushConstants) == 40);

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

/// Push constants of `clarity_correct` (scalar layout), at level l of width x height; the coarse
/// planes are level l + 1.
struct CorrectPushConstants {
  VkDeviceAddress guide         = 0;  ///< R32F G_l
  VkDeviceAddress coarse_guide  = 0;  ///< R32F G_{l+1}
  VkDeviceAddress coarse        = 0;  ///< float2 (S, g) with kFromBand, else (C, g)
  VkDeviceAddress pooled        = 0;  ///< R32F pooled sqrt|B_l| at level l + 1, or 0
  VkDeviceAddress output        = 0;  ///< float2 (C, g) of level l
  int32_t         width         = 0;
  int32_t         height        = 0;
  int32_t         coarse_width  = 0;
  int32_t         coarse_height = 0;
  float           band_weight   = 0.0F;
  float           snap_weight   = 0.0F;
  float           snap_ratio    = 0.0F;
  uint32_t        flags         = 0;  ///< kFromBand
};
static_assert(sizeof(CorrectPushConstants) == 72);

/// Push constants of `clarity_apply` (scalar layout); the coarse planes are level 1.
struct ApplyPushConstants {
  VkDeviceAddress source        = 0;  ///< RGBA32F row-major, or 0: the source image binding
  VkDeviceAddress destination   = 0;  ///< RGBA32F row-major, or 0: the destination image binding
  VkDeviceAddress mix_source    = 0;  ///< RGBA32F row-major, or 0: the mix image binding
  VkDeviceAddress coarse        = 0;  ///< float2 (S, g) with kFromBand, else (C, g), of level 1
  VkDeviceAddress coarse_guide  = 0;  ///< R32F G_1, or 0 when both weights are 0
  VkDeviceAddress pooled        = 0;  ///< R32F pooled sqrt|B_0| at level 1, or 0
  uint32_t        width         = 0;
  uint32_t        height        = 0;
  int32_t         coarse_width  = 0;
  int32_t         coarse_height = 0;
  uint32_t        signal        = 0;  ///< DetailSignal
  uint32_t        apply_mix     = 0;
  uint32_t        has_mask      = 0;
  uint32_t        flags         = 0;  ///< kFromBand
  float           grade_mix     = 1.0F;
  float           band_weight   = 0.0F;
  float           snap_weight   = 0.0F;
  float           snap_ratio    = 0.0F;
};
static_assert(sizeof(ApplyPushConstants) == 96);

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

[[nodiscard]] inline auto BandDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<BandPushConstants>(kBand, {});
}

[[nodiscard]] inline auto GainDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<GainPushConstants>(kGain, {});
}

[[nodiscard]] inline auto TextureDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<TexturePushConstants>(kTexture, {});
}

[[nodiscard]] inline auto ExpandDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ExpandPushConstants>(kExpand, {});
}

[[nodiscard]] inline auto CorrectDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<CorrectPushConstants>(kCorrect, {});
}

[[nodiscard]] inline auto ApplyDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ApplyPushConstants>(kApply,
                                        {{kSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
                                         {kDestinationBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
                                         {kMixSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
                                         {kMaskBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}});
}

[[nodiscard]] inline auto AllDescriptors() -> std::vector<VulkanKernelDescriptor> {
  return {SignalDescriptor(), BandDescriptor(),    GainDescriptor(), TextureDescriptor(),
          ExpandDescriptor(), CorrectDescriptor(), ApplyDescriptor()};
}

}  // namespace alcedo::vulkan::clarity_kernels

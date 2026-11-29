//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group `film_grain` (src/edit/runtime/vulkan/shader/film_grain.slang): the DRT/Post
// Film Grain (film_grain_post.cl) and the grain in the negative of the film print alone
// (film_grain_negative.cl), phase VK14.

#pragma once

#include <volk.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::film_grain_kernels {

inline constexpr std::string_view kPost               = "film_grain_post_rgba32f";
inline constexpr std::string_view kNegativeAmounts    = "film_grain_negative_amounts";

/// Workgroup 16 x 16 x 1 of both kernels (FILM_GRAIN_TILE of film_grain_tile.h).
inline constexpr uint32_t         kGroupSize          = 16;
/// The RGBA32F storage image of the source display image; a dummy when it is a buffer.
inline constexpr uint32_t         kSourceBinding      = 0;
/// The RGBA32F storage image of the destination; a dummy when it is a buffer.
inline constexpr uint32_t         kDestinationBinding = 1;

/// `film_grain_post_rgba32f`. A device address of 0 selects the image binding.
struct PostPushConstants {
  VkDeviceAddress source      = 0;  ///< RGBA32F row-major, or 0: the source image binding
  VkDeviceAddress destination = 0;  ///< RGBA32F row-major, or 0: the destination image binding
  VkDeviceAddress data        = 0;  ///< FilmGrainFieldParams, then FilmGrainPostParams
  uint32_t        width       = 0;
  uint32_t        height      = 0;
};
static_assert(sizeof(PostPushConstants) == 32);

/// `film_grain_negative_amounts`.
struct NegativeAmountsPushConstants {
  VkDeviceAddress amounts = 0;  ///< 3 floats per pixel, row by row, in place
  VkDeviceAddress data    = 0;  ///< FilmGrainFieldParams, then FilmGrainNegativeParams
  uint32_t        width   = 0;
  uint32_t        height  = 0;
};
static_assert(sizeof(NegativeAmountsPushConstants) == 24);

[[nodiscard]] inline auto PostDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kPost),
          {{kSourceBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
           {kDestinationBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(PostPushConstants),
          {}};
}

[[nodiscard]] inline auto NegativeAmountsDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kNegativeAmounts), {}, sizeof(NegativeAmountsPushConstants), {}};
}

/// The descriptors of the 2 kernels of the group, for the kernel catalog.
[[nodiscard]] inline auto AllDescriptors() -> std::array<VulkanKernelDescriptor, 2> {
  return {PostDescriptor(), NegativeAmountsDescriptor()};
}

}  // namespace alcedo::vulkan::film_grain_kernels

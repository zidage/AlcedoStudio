//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernels of the neural network layers (plan #1036, phase VK15): the kernel groups
// nn_conv_o6, nn_conv_o8 (src/vulkan/nn/shader/nn_conv.slangh), and nn_conv1x1. The push
// constant blocks are the structs of nn_conv.slangh in scalar layout. The kernels read and write
// buffers through device addresses only; they have no descriptor binding.

#pragma once

#include <volk.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::nn_conv_kernels {

inline constexpr std::string_view kConv3x3O6              = "nn_conv3x3_nhwc4_o6";
inline constexpr std::string_view kConv3x3O8              = "nn_conv3x3_nhwc4_o8";
inline constexpr std::string_view kConv3x3C6O6            = "nn_conv3x3_c6_nhwc4_o6";
inline constexpr std::string_view kConv3x3C6O8            = "nn_conv3x3_c6_nhwc4_o8";
inline constexpr std::string_view kPostOutputO6           = "nn_post_output_nhwc4_o6";
inline constexpr std::string_view kPostOutputO8           = "nn_post_output_nhwc4_o8";
inline constexpr std::string_view kConv1x1Out3I6          = "nn_conv1x1_out3_nhwc4_i6";
inline constexpr std::string_view kConv1x1Out3I8          = "nn_conv1x1_out3_nhwc4_i8";
inline constexpr std::string_view kConv1x1                = "nn_conv1x1_nhwc4";
/// The first trunk layer of DemosaicNet with its input blocks at compile time: Bayer 4 channels
/// in 1 block, X-Trans 12 channels in 3 blocks.
/// The residual 1x1 of DemosaicNet with its blocks at compile time: 24 or 32 channels to 12.
inline constexpr std::string_view kConv1x1ResidualI6      = "nn_conv1x1_residual_nhwc4_i6";
inline constexpr std::string_view kConv1x1ResidualI8      = "nn_conv1x1_residual_nhwc4_i8";

/// Lanes of a workgroup of the 1x1 kernels: 16 x 8, one pixel each.
inline constexpr uint32_t         kGroupWidth             = 16;
inline constexpr uint32_t         kGroupHeight            = 8;
/// The largest output block count of nn_conv1x1_nhwc4.
inline constexpr int              kConv1x1MaxOutBlocks    = 8;
/// Pixels of one workgroup of the residual kernels (NN_1X1_PIXELS), and the workgroups along x of
/// their dispatch (NN_1X1_GROUPS_X): workgroup index y * kConv1x1ResidualGroupsX + x.
inline constexpr uint32_t         kConv1x1ResidualPixels  = 64;
inline constexpr uint32_t         kConv1x1ResidualGroupsX = 65535;

/**
 * @brief The work division of the 3x3 kernels of one group: NN_PX, NN_LANES_Y, NN_PG, and NN_CG of
 * nn_conv_o6.slang and nn_conv_o8.slang (the values must agree).
 *
 * A workgroup has (pixel_groups * channel_groups) x lanes_y lanes and covers
 * pixel_groups * pixels_per_lane x lanes_y output pixels; the lanes of one pixel group split the
 * output blocks into channel_groups parts.
 */
struct Conv3x3Geometry {
  uint32_t                     pixels_per_lane = 1;   ///< NN_PX
  uint32_t                     lanes_y         = 8;   ///< NN_LANES_Y
  uint32_t                     pixel_groups    = 16;  ///< NN_PG
  uint32_t                     channel_groups  = 1;   ///< NN_CG

  [[nodiscard]] constexpr auto TileWidth() const -> uint32_t {
    return pixel_groups * pixels_per_lane;
  }
  [[nodiscard]] constexpr auto TileHeight() const -> uint32_t { return lanes_y; }
};

/// The geometry of the group with @p kernel_out_blocks (6: nn_conv_o6, 8: nn_conv_o8), the fastest
/// of the VK15 measurements on the RTX 3080 Laptop GPU (plan section 9.4).
[[nodiscard]] constexpr auto Conv3x3GeometryOf(uint32_t kernel_out_blocks) -> Conv3x3Geometry {
  return kernel_out_blocks == 6 ? Conv3x3Geometry{2, 8, 8, 2} : Conv3x3Geometry{4, 8, 8, 4};
}

/// Input blocks of one shared memory strip of a 3x3 kernel (NN_STRIP).
inline constexpr uint32_t    kConv3x3StripBlocks = 2;

/// The float4 of the input tile of a 3x3 workgroup with @p kernel_out_blocks (NN_OB).
[[nodiscard]] constexpr auto Conv3x3InputTileFloat4(uint32_t kernel_out_blocks) -> uint32_t {
  const auto g = Conv3x3GeometryOf(kernel_out_blocks);
  return kConv3x3StripBlocks * (g.TileWidth() + 2) * (g.TileHeight() + 2);
}

/// The shared memory of a 3x3 workgroup with @p kernel_out_blocks (NN_OB): the input tile and the
/// weights of a strip, and the output weights of the post kernel. The post kernel adds the RGB
/// sums of its channel groups in the input tile.
[[nodiscard]] constexpr auto Conv3x3SharedBytes(uint32_t kernel_out_blocks) -> uint32_t {
  const uint32_t weights = kConv3x3StripBlocks * 9 * kernel_out_blocks * 4 * 16;
  const uint32_t output  = kernel_out_blocks * 4 * 16;
  return Conv3x3InputTileFloat4(kernel_out_blocks) * 16 + weights + output;
}

/// True when the RGB sums of the tree of NnPostOutput (channel_groups / 2 x the lanes of one
/// channel group x pixels_per_lane float4) fit in the input tile.
[[nodiscard]] constexpr auto Conv3x3PartialFitsInputTile(uint32_t kernel_out_blocks) -> bool {
  const auto g = Conv3x3GeometryOf(kernel_out_blocks);
  return g.channel_groups / 2 * g.lanes_y * g.pixel_groups * g.pixels_per_lane <=
         Conv3x3InputTileFloat4(kernel_out_blocks);
}
static_assert(Conv3x3PartialFitsInputTile(6) && Conv3x3PartialFitsInputTile(8));
static_assert(Conv3x3SharedBytes(6) == 13056 && Conv3x3SharedBytes(8) == 20608);

/// NnConv3x3Push of nn_conv.slangh.
struct Conv3x3PushConstants {
  VkDeviceAddress input       = 0;
  VkDeviceAddress weights     = 0;
  VkDeviceAddress bias        = 0;  ///< 0: no bias
  VkDeviceAddress output      = 0;
  int32_t         batch       = 0;
  int32_t         in_h        = 0;
  int32_t         in_w        = 0;
  int32_t         out_h       = 0;
  int32_t         out_w       = 0;
  int32_t         pad_h       = 0;
  int32_t         pad_w       = 0;
  int32_t         in_blocks   = 0;
  int32_t         out_blocks  = 0;
  int32_t         in_logical  = 0;
  int32_t         out_logical = 0;
  int32_t         reserved    = 0;
};
static_assert(sizeof(Conv3x3PushConstants) == 80);

/// NnPostOutputPush of nn_conv.slangh.
struct PostOutputPushConstants {
  VkDeviceAddress input             = 0;
  VkDeviceAddress post_weights      = 0;
  VkDeviceAddress post_bias         = 0;  ///< 0: no bias
  VkDeviceAddress output_weights    = 0;
  VkDeviceAddress output_bias       = 0;  ///< 0: no bias
  VkDeviceAddress output            = 0;
  int32_t         batch             = 0;
  int32_t         in_h              = 0;
  int32_t         in_w              = 0;
  int32_t         out_h             = 0;
  int32_t         out_w             = 0;
  int32_t         pad_h             = 0;
  int32_t         pad_w             = 0;
  int32_t         post_logical      = 0;
  int32_t         apply_output_relu = 0;
  int32_t         in_blocks         = 0;  ///< 2: the post input is logical 6 in two blocks
  int32_t         in_logical        = 0;  ///< 6
  int32_t         reserved          = 0;
};
static_assert(sizeof(PostOutputPushConstants) == 96);

/// NnConv1x1Push of nn_conv.slangh.
struct Conv1x1PushConstants {
  VkDeviceAddress input       = 0;
  VkDeviceAddress weights     = 0;
  VkDeviceAddress bias        = 0;  ///< 0: no bias
  VkDeviceAddress output      = 0;
  int32_t         batch       = 0;
  int32_t         height      = 0;
  int32_t         width       = 0;
  int32_t         in_blocks   = 0;
  int32_t         out_blocks  = 0;
  int32_t         in_logical  = 0;
  int32_t         out_logical = 0;
  int32_t         apply_relu  = 0;
};
static_assert(sizeof(Conv1x1PushConstants) == 64);

/// A kernel of the group: it reads every buffer through a device address, so it has no binding.
[[nodiscard]] inline auto Descriptor(std::string_view kernel, uint32_t push_constant_bytes)
    -> VulkanKernelDescriptor {
  return {std::string(kernel), {}, push_constant_bytes, {}};
}

[[nodiscard]] inline auto AllDescriptors() -> std::array<VulkanKernelDescriptor, 11> {
  return {Descriptor(kConv3x3O6, sizeof(Conv3x3PushConstants)),
          Descriptor(kConv3x3O8, sizeof(Conv3x3PushConstants)),
          Descriptor(kConv3x3C6O6, sizeof(Conv3x3PushConstants)),
          Descriptor(kConv3x3C6O8, sizeof(Conv3x3PushConstants)),
          Descriptor(kPostOutputO6, sizeof(PostOutputPushConstants)),
          Descriptor(kPostOutputO8, sizeof(PostOutputPushConstants)),
          Descriptor(kConv1x1Out3I6, sizeof(Conv1x1PushConstants)),
          Descriptor(kConv1x1Out3I8, sizeof(Conv1x1PushConstants)),
          Descriptor(kConv1x1, sizeof(Conv1x1PushConstants)),
          Descriptor(kConv1x1ResidualI6, sizeof(Conv1x1PushConstants)),
          Descriptor(kConv1x1ResidualI8, sizeof(Conv1x1PushConstants))};
}

}  // namespace alcedo::vulkan::nn_conv_kernels

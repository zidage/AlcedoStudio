//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The structural kernels of the DemosaicNet product tile (plan #1036, phase VK16): the kernel
// group demosaicnet (src/decoders/processor/nn/vulkan_shader/demosaicnet.slang). The push
// constant blocks are the structs of the Slang source in scalar layout. The kernels read and write
// buffers through device addresses only; they have no descriptor binding.

#pragma once

#include <volk.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"
#include "vulkan/vulkan_raw_pack_kernels.hpp"

namespace alcedo::vulkan::demosaicnet_kernels {

inline constexpr std::string_view kPackBayer        = "demosaicnet_pack_bayer_mono";
inline constexpr std::string_view kPackXTrans       = "demosaicnet_pack_xtrans_mono";
inline constexpr std::string_view kUnpackConcat     = "demosaicnet_unpack_concat_mono";
inline constexpr std::string_view kAssembleRgba     = "demosaicnet_assemble_rgba";
inline constexpr std::string_view kAssembleOriented = "demosaicnet_assemble_oriented";
/// The RGBA32F storage image that demosaicnet_assemble_oriented writes (set 0).
inline constexpr uint32_t         kOutputBinding    = 0;

/// Lanes of a workgroup of every kernel of the group: 16 x 16, one output element each.
inline constexpr uint32_t         kGroupWidth       = 16;
inline constexpr uint32_t         kGroupHeight      = 16;
/// The largest CFA period of the color table (X-Trans: 6 x 6 entries of 2 bits in 3 words).
inline constexpr int              kMaxPeriod        = 6;

/// DemosaicNetTilePush of demosaicnet.slang.
struct TilePushConstants {
  VkDeviceAddress mono            = 0;
  VkDeviceAddress output          = 0;
  VkDeviceAddress residual        = 0;
  int32_t         src_w           = 0;
  int32_t         src_h           = 0;
  int32_t         crop_x          = 0;
  int32_t         crop_y          = 0;
  int32_t         aligned_w       = 0;
  int32_t         aligned_h       = 0;
  int32_t         origin_x        = 0;
  int32_t         origin_y        = 0;
  int32_t         tile_w          = 0;
  int32_t         tile_h          = 0;
  int32_t         residual_w      = 0;
  int32_t         residual_h      = 0;
  int32_t         residual_blocks = 0;
  int32_t         period          = 0;
  uint32_t        colors0         = 0;
  uint32_t        colors1         = 0;
  uint32_t        colors2         = 0;
  uint32_t        reserved        = 0;
};
static_assert(sizeof(TilePushConstants) == 96);

/// DemosaicNetAssemblePush of demosaicnet.slang.
struct AssemblePushConstants {
  VkDeviceAddress input     = 0;
  VkDeviceAddress canvas    = 0;
  int32_t         in_w      = 0;
  int32_t         in_h      = 0;
  int32_t         crop_left = 0;
  int32_t         crop_top  = 0;
  int32_t         tile_out  = 0;
  int32_t         canvas_w  = 0;
  int32_t         canvas_h  = 0;
  int32_t         dst_x     = 0;
  int32_t         dst_y     = 0;
  int32_t         owned_w   = 0;
  int32_t         owned_h   = 0;
  int32_t         src_x0    = 0;
  int32_t         src_y0    = 0;
  int32_t         reserved  = 0;
};
static_assert(sizeof(AssemblePushConstants) == 72);

/// DemosaicNetAssembleOrientedPush of demosaicnet.slang.
struct AssembleOrientedPushConstants {
  VkDeviceAddress                    input     = 0;
  int32_t                            in_w      = 0;
  int32_t                            in_h      = 0;
  int32_t                            crop_left = 0;
  int32_t                            crop_top  = 0;
  int32_t                            tile_out  = 0;
  int32_t                            dst_x     = 0;
  int32_t                            dst_y     = 0;
  int32_t                            owned_w   = 0;
  int32_t                            owned_h   = 0;
  int32_t                            src_x0    = 0;
  int32_t                            src_y0    = 0;
  int32_t                            reserved  = 0;
  raw_pack_kernels::PackOrientParams params;
};
static_assert(sizeof(AssembleOrientedPushConstants) == 104);

[[nodiscard]] inline auto Descriptor(std::string_view kernel, uint32_t push_constant_bytes)
    -> VulkanKernelDescriptor {
  return {std::string(kernel), {}, push_constant_bytes, {}};
}

[[nodiscard]] inline auto AssembleOrientedDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kAssembleOriented),
          {{kOutputBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(AssembleOrientedPushConstants),
          {}};
}

[[nodiscard]] inline auto AllDescriptors() -> std::array<VulkanKernelDescriptor, 5> {
  return {Descriptor(kPackBayer, sizeof(TilePushConstants)),
          Descriptor(kPackXTrans, sizeof(TilePushConstants)),
          Descriptor(kUnpackConcat, sizeof(TilePushConstants)),
          Descriptor(kAssembleRgba, sizeof(AssemblePushConstants)), AssembleOrientedDescriptor()};
}

}  // namespace alcedo::vulkan::demosaicnet_kernels

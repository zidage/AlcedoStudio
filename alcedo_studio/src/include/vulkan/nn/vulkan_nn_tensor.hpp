//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <volk.h>

#include <cstddef>
#include <cstdint>
#include <stdexcept>

namespace alcedo::vulkan::nn {

/// The float4 channel blocks of @p logical_channels channels: (c + 3) / 4.
/// @throws std::invalid_argument For a negative count.
[[nodiscard]] inline auto ChannelBlocks(int logical_channels) -> int {
  if (logical_channels < 0) {
    throw std::invalid_argument("ChannelBlocks: logical_channels must not be negative");
  }
  return (logical_channels + 3) / 4;
}

/**
 * @brief A view of an NHWC4 activation tensor in device memory (plan #1036, phase VK15): the
 * Vulkan form of `opencl::nn::Nhwc4TensorView`.
 *
 * Storage: float4 channel blocks, index ((n * height + y) * width + x) * channel_blocks + block,
 * from @ref address. The lanes at and above @ref logical_channels of the last block are padding:
 * the kernels read them as 0 and write them as 0. @ref capacity_bytes is the size of the memory
 * that the view may use from @ref address; a layer refuses a view whose tensor is larger.
 *
 * A view does not own memory. A slice of a workspace is a view with the address of the slice, so
 * no sub-buffer object exists (the OpenCL form needs `SubBuffer`).
 */
struct Nhwc4TensorView {
  VkDeviceAddress    address          = 0;
  std::size_t        capacity_bytes   = 0;
  int                batch            = 0;
  int                height           = 0;
  int                width            = 0;
  int                logical_channels = 0;
  int                channel_blocks   = 0;

  [[nodiscard]] auto empty() const noexcept -> bool {
    return address == 0 || batch <= 0 || height <= 0 || width <= 0 || channel_blocks <= 0;
  }

  /// float4 elements of the tensor.
  [[nodiscard]] auto Float4Count() const -> std::int64_t {
    if (batch < 0 || height < 0 || width < 0 || channel_blocks < 0) {
      throw std::invalid_argument("Nhwc4TensorView: negative dimension");
    }
    return static_cast<std::int64_t>(batch) * height * width * channel_blocks;
  }
  [[nodiscard]] auto FloatCount() const -> std::int64_t { return Float4Count() * 4; }
  [[nodiscard]] auto ByteSize() const -> std::size_t {
    return static_cast<std::size_t>(FloatCount()) * sizeof(float);
  }

  /// A view with ChannelBlocks(@p logical_c) blocks.
  static auto Contiguous(VkDeviceAddress address, std::size_t capacity_bytes, int n, int h, int w,
                         int logical_c) -> Nhwc4TensorView {
    return {address, capacity_bytes, n, h, w, logical_c, ChannelBlocks(logical_c)};
  }

  /// A view with @p blocks physical blocks (for example the post input of DemosaicNet: logical 6
  /// in two blocks). @throws std::invalid_argument When @p blocks is below the logical need.
  static auto ContiguousBlocked(VkDeviceAddress address, std::size_t capacity_bytes, int n, int h,
                                int w, int logical_c, int blocks) -> Nhwc4TensorView {
    if (blocks < ChannelBlocks(logical_c)) {
      throw std::invalid_argument(
          "Nhwc4TensorView::ContiguousBlocked: blocks smaller than the logical channels need");
    }
    return {address, capacity_bytes, n, h, w, logical_c, blocks};
  }
};

/// Output size of a stride-1 dilation-1 convolution; -1 for invalid arguments.
[[nodiscard]] inline auto ConvOutputSize(int input_size, int pad, int kernel) -> int {
  if (input_size < 0 || pad < 0 || kernel < 1) {
    return -1;
  }
  return input_size + 2 * pad - kernel + 1;
}

/// Host index of a scalar of an NHWC4 tensor (tests and packing helpers).
[[nodiscard]] inline auto Nhwc4ScalarIndex(int n, int y, int x, int channel, int height, int width,
                                           int channel_blocks) -> std::size_t {
  const int cb   = channel / 4;
  const int lane = channel % 4;
  return static_cast<std::size_t>((((n * height + y) * width + x) * channel_blocks + cb) * 4 +
                                  lane);
}

}  // namespace alcedo::vulkan::nn

#endif  // HAVE_VULKAN

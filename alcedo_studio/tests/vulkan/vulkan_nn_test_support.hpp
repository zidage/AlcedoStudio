//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Support of the tests and the benchmark of the Vulkan neural network layers (#1036, phase VK15):
// deterministic host tensors, the CPU references of the OpenCL layer tests, and device buffers of
// a `VulkanBackend` with their tensor views.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <random>
#include <span>
#include <vector>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "vulkan/nn/vulkan_nn_convolution.hpp"
#include "vulkan/nn/vulkan_nn_tensor.hpp"

namespace alcedo::vulkan_nn_test {

namespace nn                         = vulkan::nn;

/// The tolerance of the OpenCL layer tests (opencl_nn_primitives_test.cpp, kAbsTol).
inline constexpr float kAbsTolerance = 1e-4F;

struct ChannelShape {
  int         in_c  = 0;
  int         out_c = 0;
  const char* label = "";
};

/// The 3x3 shapes of the OpenCL DemosaicNet kernels.
inline constexpr ChannelShape kProduct3x3Shapes[] = {
    {4, 24, "bayer_pack_to_trunk"},
    {24, 24, "bayer_trunk"},
    {12, 32, "xtrans_pack_to_trunk"},
    {32, 32, "xtrans_trunk"},
};

/// The 1x1 shapes of the OpenCL DemosaicNet kernels.
inline constexpr ChannelShape kProduct1x1Shapes[] = {
    {24, 12, "bayer_residual"},
    {32, 12, "xtrans_residual"},
    {6, 3, "post_c6_to_rgb"},
};

/// Values in [-1.5, 2) in the logical lanes, 0 in the padded lanes (OpenCL MakeHostNhwc4).
inline auto MakeHostNhwc4(int batch, int height, int width, int logical_c, int channel_blocks,
                          std::uint32_t seed) -> std::vector<float> {
  std::vector<float> host(static_cast<std::size_t>(batch) * height * width * channel_blocks * 4,
                          0.0F);
  std::mt19937       rng(seed);
  std::uniform_real_distribution<float> dist(-1.5F, 2.0F);
  for (int n = 0; n < batch; ++n) {
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        for (int c = 0; c < logical_c; ++c) {
          host[nn::Nhwc4ScalarIndex(n, y, x, c, height, width, channel_blocks)] = dist(rng);
        }
      }
    }
  }
  return host;
}

/// Sets each padded lane (channel >= @p logical_c) to @p value, so a kernel that reads them fails.
inline void PoisonPaddedLanes(std::vector<float>& host, int batch, int height, int width,
                              int logical_c, int channel_blocks, float value) {
  for (int n = 0; n < batch; ++n) {
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        for (int c = logical_c; c < channel_blocks * 4; ++c) {
          host[nn::Nhwc4ScalarIndex(n, y, x, c, height, width, channel_blocks)] = value;
        }
      }
    }
  }
}

inline auto MakeHostOihw(int out_c, int in_c, int kh, int kw, std::uint32_t seed)
    -> std::vector<float> {
  std::vector<float>                    w(static_cast<std::size_t>(out_c) * in_c * kh * kw);
  std::mt19937                          rng(seed);
  std::uniform_real_distribution<float> dist(-0.25F, 0.25F);
  for (float& v : w) {
    v = dist(rng);
  }
  return w;
}

inline auto MakeHostBias(int out_c, std::uint32_t seed) -> std::vector<float> {
  std::vector<float>                    b(static_cast<std::size_t>(out_c));
  std::mt19937                          rng(seed);
  std::uniform_real_distribution<float> dist(-0.5F, 0.5F);
  for (float& v : b) {
    v = dist(rng);
  }
  return b;
}

/// CPU reference: NHWC4 direct 3x3, bias, ReLU, padded lanes 0. Reads only the logical lanes.
inline auto CpuConv3x3Nhwc4(const std::vector<float>& input, const std::vector<float>& oihw,
                            const float* bias, int batch, int in_h, int in_w, int pad, int in_c,
                            int out_c, int in_blocks, bool apply_relu) -> std::vector<float> {
  const int          out_h      = in_h + 2 * pad - 2;
  const int          out_w      = in_w + 2 * pad - 2;
  const int          out_blocks = nn::ChannelBlocks(out_c);
  std::vector<float> output(static_cast<std::size_t>(batch) * out_h * out_w * out_blocks * 4, 0.0F);
  for (int n = 0; n < batch; ++n) {
    for (int oy = 0; oy < out_h; ++oy) {
      for (int ox = 0; ox < out_w; ++ox) {
        for (int oc = 0; oc < out_c; ++oc) {
          double acc = 0.0;
          for (int ky = 0; ky < 3; ++ky) {
            const int iy = oy + ky - pad;
            if (iy < 0 || iy >= in_h) continue;
            for (int kx = 0; kx < 3; ++kx) {
              const int ix = ox + kx - pad;
              if (ix < 0 || ix >= in_w) continue;
              for (int ic = 0; ic < in_c; ++ic) {
                const float v = input[nn::Nhwc4ScalarIndex(n, iy, ix, ic, in_h, in_w, in_blocks)];
                const float w =
                    oihw[((static_cast<std::size_t>(oc) * in_c + ic) * 3 + ky) * 3 + kx];
                acc += static_cast<double>(v) * w;
              }
            }
          }
          if (bias != nullptr) acc += bias[oc];
          if (apply_relu) acc = std::max(acc, 0.0);
          output[nn::Nhwc4ScalarIndex(n, oy, ox, oc, out_h, out_w, out_blocks)] =
              static_cast<float>(acc);
        }
      }
    }
  }
  return output;
}

/// CPU reference: NHWC4 1x1, bias, optional ReLU, padded lanes 0.
inline auto CpuConv1x1Nhwc4(const std::vector<float>& input, const std::vector<float>& oihw,
                            const float* bias, int batch, int height, int width, int in_c,
                            int out_c, int in_blocks, bool apply_relu) -> std::vector<float> {
  const int          out_blocks = nn::ChannelBlocks(out_c);
  std::vector<float> output(static_cast<std::size_t>(batch) * height * width * out_blocks * 4,
                            0.0F);
  for (int n = 0; n < batch; ++n) {
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        for (int oc = 0; oc < out_c; ++oc) {
          double acc = 0.0;
          for (int ic = 0; ic < in_c; ++ic) {
            acc += static_cast<double>(
                       input[nn::Nhwc4ScalarIndex(n, y, x, ic, height, width, in_blocks)]) *
                   oihw[static_cast<std::size_t>(oc) * in_c + ic];
          }
          if (bias != nullptr) acc += bias[oc];
          if (apply_relu) acc = std::max(acc, 0.0);
          output[nn::Nhwc4ScalarIndex(n, y, x, oc, height, width, out_blocks)] =
              static_cast<float>(acc);
        }
      }
    }
  }
  return output;
}

struct MaxAbsDiff {
  float       max_diff = 0.0F;
  std::size_t index    = 0;
  float       expected = 0.0F;
  float       actual   = 0.0F;
};

inline auto ComputeMaxAbsDiff(std::span<const float> expected, std::span<const float> actual)
    -> MaxAbsDiff {
  MaxAbsDiff        stats;
  const std::size_t n = std::min(expected.size(), actual.size());
  for (std::size_t i = 0; i < n; ++i) {
    const float d = std::fabs(expected[i] - actual[i]);
    if (!(d <= stats.max_diff)) {  // also NaN
      stats.max_diff = std::isnan(d) ? INFINITY : d;
      stats.index    = i;
      stats.expected = expected[i];
      stats.actual   = actual[i];
    }
  }
  return stats;
}

/// A device buffer of floats with its upload and download.
struct DeviceFloats {
  VulkanBackend::Buffer buffer;
  std::size_t           floats = 0;

  [[nodiscard]] auto    Address() const -> VkDeviceAddress { return buffer.DeviceAddress(); }
  [[nodiscard]] auto    Bytes() const -> std::size_t { return floats * sizeof(float); }
};

/// A buffer with @p host uploaded (recorded into the open recording).
inline auto Upload(VulkanBackend& backend, VulkanCommandContext& command_context,
                   std::span<const float> host) -> DeviceFloats {
  DeviceFloats result;
  result.floats = host.size();
  result.buffer = backend.CreateBuffer(host.size_bytes());
  backend.UploadBufferRange(result.buffer, 0, std::as_bytes(host), command_context);
  return result;
}

/// A buffer of @p floats values, each @p value (recorded fill).
inline auto Filled(VulkanBackend& backend, VulkanCommandContext& command_context,
                   std::size_t floats, float value) -> DeviceFloats {
  DeviceFloats result;
  result.floats      = floats;
  result.buffer      = backend.CreateBuffer(floats * sizeof(float));
  std::uint32_t bits = 0;
  static_assert(sizeof(bits) == sizeof(value));
  std::memcpy(&bits, &value, sizeof(bits));
  backend.FillBufferRange(result.buffer, 0, result.Bytes(), bits, command_context);
  return result;
}

/// The first @p floats values of @p buffer (submits and waits).
inline auto Download(VulkanBackend& backend, VulkanCommandContext& command_context,
                     const DeviceFloats& buffer, std::size_t floats) -> std::vector<float> {
  std::vector<float> host(floats);
  backend.DownloadBufferRange(buffer.buffer, 0, std::as_writable_bytes(std::span<float>(host)),
                              command_context);
  return host;
}

/// All of @p buffer as the weights of a layer.
inline auto Range(const DeviceFloats& buffer) -> nn::NnBufferRange {
  return {&buffer.buffer, 0, buffer.Bytes()};
}

inline auto View(const DeviceFloats& buffer, int n, int h, int w, int logical_c)
    -> nn::Nhwc4TensorView {
  return nn::Nhwc4TensorView::Contiguous(buffer.Address(), buffer.Bytes(), n, h, w, logical_c);
}

inline auto BlockedView(const DeviceFloats& buffer, int n, int h, int w, int logical_c, int blocks)
    -> nn::Nhwc4TensorView {
  return nn::Nhwc4TensorView::ContiguousBlocked(buffer.Address(), buffer.Bytes(), n, h, w,
                                                logical_c, blocks);
}

}  // namespace alcedo::vulkan_nn_test

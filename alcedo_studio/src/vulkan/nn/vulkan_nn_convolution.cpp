//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "vulkan/nn/vulkan_nn_convolution.hpp"

#include <limits>
#include <stdexcept>
#include <string>

#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan/vulkan_nn_conv_kernels.hpp"

namespace alcedo::vulkan::nn {
namespace {

namespace kernels = nn_conv_kernels;

[[noreturn]] void Fail(const char* what, const std::string& message) {
  throw std::invalid_argument(std::string(what) + ": " + message);
}

void ValidateView(const Nhwc4TensorView* view, const char* what, const char* role) {
  if (view == nullptr) {
    Fail(what, std::string("null ") + role + " view");
  }
  if (view->address == 0) {
    Fail(what, std::string(role) + " has no device address");
  }
  if (view->batch <= 0 || view->height <= 0 || view->width <= 0) {
    Fail(what, std::string(role) + " has a non-positive batch or spatial size");
  }
  if (view->logical_channels <= 0 || view->channel_blocks <= 0 ||
      view->channel_blocks < ChannelBlocks(view->logical_channels)) {
    Fail(what, std::string(role) + " has invalid channel metadata");
  }
  if (view->ByteSize() > view->capacity_bytes) {
    Fail(what, std::string(role) + " needs " + std::to_string(view->ByteSize()) +
                   " bytes; the view has " + std::to_string(view->capacity_bytes));
  }
  // The kernels index float4 with 32-bit values.
  if (view->Float4Count() > std::numeric_limits<std::uint32_t>::max()) {
    Fail(what, std::string(role) + " has more float4 elements than a 32-bit index covers");
  }
  if ((view->address % 16) != 0) {
    Fail(what, std::string(role) + " address is not 16-byte aligned");
  }
}

void ValidateBuffer(VkDeviceAddress address, std::size_t bytes, std::size_t expected,
                    const char* what, const char* role, bool optional) {
  if (address == 0) {
    if (optional) {
      return;
    }
    Fail(what, std::string("no ") + role + " address");
  }
  if (bytes != expected) {
    Fail(what, std::string(role) + " has " + std::to_string(bytes) + " bytes; the layer needs " +
                   std::to_string(expected));
  }
  if ((address % 16) != 0 && expected % 16 == 0) {
    Fail(what, std::string(role) + " address is not 16-byte aligned");
  }
}

void ValidateWeights(const NnBufferRange& weights, std::size_t expected, const char* what,
                     const char* role) {
  if (weights.buffer == nullptr || weights.buffer->Empty()) {
    Fail(what, std::string("no ") + role + " buffer");
  }
  if (weights.bytes != expected) {
    Fail(what, std::string(role) + " has " + std::to_string(weights.bytes) +
                   " bytes; the layer needs " + std::to_string(expected));
  }
  if (weights.offset + weights.bytes > weights.buffer->Bytes()) {
    Fail(what, std::string(role) + " range is outside its buffer");
  }
  if (weights.offset % 16 != 0) {
    Fail(what, std::string(role) + " offset " + std::to_string(weights.offset) +
                   " is not a multiple of 16");
  }
}

void RequireConv3x3SharedMemory(int kernel_out_blocks, const char* what) {
  const auto needed = kernels::Conv3x3SharedBytes(static_cast<std::uint32_t>(kernel_out_blocks));
  const auto limit  = VulkanContext::Instance().Capabilities().limits.maxComputeSharedMemorySize;
  if (limit < needed) {
    throw std::runtime_error(std::string(what) + ": the device has " + std::to_string(limit) +
                             " bytes of shared memory per workgroup; the 3x3 kernel needs " +
                             std::to_string(needed));
  }
}

void ValidateConv3x3Geometry(const Conv3x3Dispatch& d, const char* what) {
  ValidateView(d.input, what, "input");
  ValidateView(d.output, what, "output");
  if (d.pad_h < 0 || d.pad_w < 0) {
    Fail(what, "negative padding");
  }
  const auto& in  = *d.input;
  const auto& out = *d.output;
  if (in.batch != out.batch) {
    Fail(what, "batch mismatch");
  }
  if (out.height != ConvOutputSize(in.height, d.pad_h, 3) ||
      out.width != ConvOutputSize(in.width, d.pad_w, 3)) {
    Fail(what, "output spatial size mismatch");
  }
  if (out.logical_channels > 32) {
    Fail(what, "more than 32 output channels");
  }
  if (out.channel_blocks != ChannelBlocks(out.logical_channels)) {
    Fail(what, "the output must have ChannelBlocks(logical) blocks");
  }
  if (in.channel_blocks != ChannelBlocks(in.logical_channels) &&
      !(in.logical_channels == 6 && in.channel_blocks == 2)) {
    Fail(what, "the input must have ChannelBlocks(logical) blocks");
  }
}

auto Conv3x3Push(const Conv3x3Dispatch& d) -> kernels::Conv3x3PushConstants {
  kernels::Conv3x3PushConstants push;
  push.input       = d.input->address;
  push.weights     = d.weights.Address();
  push.bias        = d.bias;
  push.output      = d.output->address;
  push.batch       = d.input->batch;
  push.in_h        = d.input->height;
  push.in_w        = d.input->width;
  push.out_h       = d.output->height;
  push.out_w       = d.output->width;
  push.pad_h       = d.pad_h;
  push.pad_w       = d.pad_w;
  push.in_blocks   = d.input->channel_blocks;
  push.out_blocks  = d.output->channel_blocks;
  push.in_logical  = d.input->logical_channels;
  push.out_logical = d.output->logical_channels;
  return push;
}

auto Conv3x3Groups(const Nhwc4TensorView& output, int kernel_blocks) -> VulkanWorkgroupCount {
  const auto geometry = kernels::Conv3x3GeometryOf(static_cast<std::uint32_t>(kernel_blocks));
  auto       groups   = WorkgroupsCovering(static_cast<std::uint32_t>(output.width),
                                           static_cast<std::uint32_t>(output.height), geometry.TileWidth(),
                                           geometry.TileHeight());
  groups.z            = static_cast<std::uint32_t>(output.batch);
  return groups;
}

auto PixelGroups(const Nhwc4TensorView& output) -> VulkanWorkgroupCount {
  auto groups = WorkgroupsCovering(static_cast<std::uint32_t>(output.width),
                                   static_cast<std::uint32_t>(output.height), kernels::kGroupWidth,
                                   kernels::kGroupHeight);
  groups.z    = static_cast<std::uint32_t>(output.batch);
  return groups;
}

auto ResidualGroups(const Nhwc4TensorView& output) -> VulkanWorkgroupCount {
  const auto pixels = static_cast<std::uint64_t>(output.batch) *
                      static_cast<std::uint64_t>(output.height) *
                      static_cast<std::uint64_t>(output.width);
  const auto groups =
      (pixels + kernels::kConv1x1ResidualPixels - 1) / kernels::kConv1x1ResidualPixels;
  if (groups <= kernels::kConv1x1ResidualGroupsX) {
    return {static_cast<std::uint32_t>(groups), 1, 1};
  }
  return {kernels::kConv1x1ResidualGroupsX,
          static_cast<std::uint32_t>((groups + kernels::kConv1x1ResidualGroupsX - 1) /
                                     kernels::kConv1x1ResidualGroupsX),
          1};
}

void RecordConv3x3With(VulkanBackend& backend, VulkanCommandContext& command_context,
                       const Conv3x3Dispatch& d, bool c6, const char* what) {
  ValidateConv3x3Geometry(d, what);
  const auto& in  = *d.input;
  const auto& out = *d.output;
  if (c6 && (in.logical_channels != 6 || in.channel_blocks != 2)) {
    Fail(what, "the input must be logical 6 in two blocks");
  }
  const int kernel_blocks = Conv3x3KernelOutBlocks(out.logical_channels);
  ValidateWeights(
      d.weights, Conv3x3WeightFloatCount(out.logical_channels, in.logical_channels) * sizeof(float),
      what, "weights");
  ValidateBuffer(d.bias, d.bias_bytes,
                 static_cast<std::size_t>(out.logical_channels) * sizeof(float), what, "bias",
                 true);
  RequireConv3x3SharedMemory(kernel_blocks, what);

  std::string_view name;
  if (c6) {
    name = kernel_blocks == 6 ? kernels::kConv3x3C6O6 : kernels::kConv3x3C6O8;
  } else {
    name = kernel_blocks == 6 ? kernels::kConv3x3O6 : kernels::kConv3x3O8;
  }
  const auto push = Conv3x3Push(d);
  RecordKernelDispatch(backend, command_context,
                       kernels::Descriptor(name, sizeof(kernels::Conv3x3PushConstants)), {},
                       PushConstantBytes(push), Conv3x3Groups(out, kernel_blocks));
}

void ValidateConv1x1Geometry(const Conv1x1Dispatch& d, const char* what) {
  ValidateView(d.input, what, "input");
  ValidateView(d.output, what, "output");
  const auto& in  = *d.input;
  const auto& out = *d.output;
  if (in.batch != out.batch || in.height != out.height || in.width != out.width) {
    Fail(what, "batch or spatial size mismatch");
  }
  if (out.channel_blocks != ChannelBlocks(out.logical_channels)) {
    Fail(what, "the output must have ChannelBlocks(logical) blocks");
  }
}

auto Conv1x1Push(const Conv1x1Dispatch& d) -> kernels::Conv1x1PushConstants {
  kernels::Conv1x1PushConstants push;
  push.input       = d.input->address;
  push.weights     = d.weights.Address();
  push.bias        = d.bias;
  push.output      = d.output->address;
  push.batch       = d.input->batch;
  push.height      = d.input->height;
  push.width       = d.input->width;
  push.in_blocks   = d.input->channel_blocks;
  push.out_blocks  = d.output->channel_blocks;
  push.in_logical  = d.input->logical_channels;
  push.out_logical = d.output->logical_channels;
  push.apply_relu  = d.apply_relu ? 1 : 0;
  return push;
}

}  // namespace

auto Conv3x3KernelOutBlocks(int out_channels) -> int {
  if (out_channels < 1 || out_channels > 32) {
    throw std::invalid_argument("Conv3x3KernelOutBlocks: " + std::to_string(out_channels) +
                                " output channels; the 3x3 kernels take 1 to 32");
  }
  return ChannelBlocks(out_channels) <= 6 ? 6 : 8;
}

auto Conv3x3WeightFloatCount(int out_channels, int in_channels) -> std::size_t {
  if (in_channels < 1) {
    throw std::invalid_argument("Conv3x3WeightFloatCount: invalid input channels");
  }
  return static_cast<std::size_t>(ChannelBlocks(in_channels)) * 9u *
         static_cast<std::size_t>(Conv3x3KernelOutBlocks(out_channels)) * 16u;
}

auto PackConv3x3Weights(const float* oihw, int out_channels, int in_channels)
    -> std::vector<float> {
  if (oihw == nullptr) {
    throw std::invalid_argument("PackConv3x3Weights: null weights");
  }
  const int          kernel_blocks = Conv3x3KernelOutBlocks(out_channels);
  const int          in_blocks     = ChannelBlocks(in_channels);
  std::vector<float> packed(Conv3x3WeightFloatCount(out_channels, in_channels), 0.0F);
  for (int ib = 0; ib < in_blocks; ++ib) {
    for (int ky = 0; ky < 3; ++ky) {
      for (int kx = 0; kx < 3; ++kx) {
        for (int ob = 0; ob < kernel_blocks; ++ob) {
          for (int in_lane = 0; in_lane < 4; ++in_lane) {
            for (int out_lane = 0; out_lane < 4; ++out_lane) {
              const int oc = ob * 4 + out_lane;
              const int ic = ib * 4 + in_lane;
              if (oc >= out_channels || ic >= in_channels) {
                continue;
              }
              const std::size_t src =
                  ((static_cast<std::size_t>(oc) * in_channels + ic) * 3 + ky) * 3 + kx;
              const std::size_t dst =
                  ((((static_cast<std::size_t>(ib) * 3 + ky) * 3 + kx) * kernel_blocks + ob) * 4 +
                   in_lane) *
                      4 +
                  out_lane;
              packed[dst] = oihw[src];
            }
          }
        }
      }
    }
  }
  return packed;
}

auto Conv1x1WeightFloatCount(int out_channels, int in_channels) -> std::size_t {
  if (out_channels < 1 || in_channels < 1) {
    throw std::invalid_argument("Conv1x1WeightFloatCount: invalid geometry");
  }
  return static_cast<std::size_t>(ChannelBlocks(in_channels)) *
         static_cast<std::size_t>(ChannelBlocks(out_channels)) * 16u;
}

auto PackConv1x1Weights(const float* oihw, int out_channels, int in_channels)
    -> std::vector<float> {
  if (oihw == nullptr) {
    throw std::invalid_argument("PackConv1x1Weights: null weights");
  }
  const int          out_blocks = ChannelBlocks(out_channels);
  const int          in_blocks  = ChannelBlocks(in_channels);
  std::vector<float> packed(Conv1x1WeightFloatCount(out_channels, in_channels), 0.0F);
  for (int ib = 0; ib < in_blocks; ++ib) {
    for (int ob = 0; ob < out_blocks; ++ob) {
      for (int in_lane = 0; in_lane < 4; ++in_lane) {
        for (int out_lane = 0; out_lane < 4; ++out_lane) {
          const int oc = ob * 4 + out_lane;
          const int ic = ib * 4 + in_lane;
          if (oc >= out_channels || ic >= in_channels) {
            continue;
          }
          const std::size_t dst =
              ((static_cast<std::size_t>(ib) * out_blocks + ob) * 4 + in_lane) * 4 + out_lane;
          packed[dst] = oihw[static_cast<std::size_t>(oc) * in_channels + ic];
        }
      }
    }
  }
  return packed;
}

void RecordConv3x3Nhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                        const Conv3x3Dispatch& dispatch) {
  RecordConv3x3With(backend, command_context, dispatch, false, "RecordConv3x3Nhwc4");
}

void RecordConv3x3C6Nhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                          const Conv3x3Dispatch& dispatch) {
  RecordConv3x3With(backend, command_context, dispatch, true, "RecordConv3x3C6Nhwc4");
}

void RecordConv1x1Nhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                        const Conv1x1Dispatch& dispatch) {
  constexpr const char* kWhat = "RecordConv1x1Nhwc4";
  ValidateConv1x1Geometry(dispatch, kWhat);
  const auto& in  = *dispatch.input;
  const auto& out = *dispatch.output;
  if (out.channel_blocks > kernels::kConv1x1MaxOutBlocks) {
    Fail(kWhat, "more than 32 output channels");
  }
  if (in.channel_blocks != ChannelBlocks(in.logical_channels)) {
    Fail(kWhat, "the input must have ChannelBlocks(logical) blocks");
  }
  ValidateWeights(
      dispatch.weights,
      Conv1x1WeightFloatCount(out.logical_channels, in.logical_channels) * sizeof(float), kWhat,
      "weights");
  ValidateBuffer(dispatch.bias, dispatch.bias_bytes,
                 static_cast<std::size_t>(out.logical_channels) * sizeof(float), kWhat, "bias",
                 true);
  const auto       push = Conv1x1Push(dispatch);
  // The DemosaicNet residual (24 or 32 channels to 12) has a kernel with its blocks at compile
  // time.
  std::string_view name = kernels::kConv1x1;
  if (out.channel_blocks == 3 && in.channel_blocks == 6) {
    name = kernels::kConv1x1ResidualI6;
  } else if (out.channel_blocks == 3 && in.channel_blocks == 8) {
    name = kernels::kConv1x1ResidualI8;
  }
  const bool residual = name != kernels::kConv1x1;
  RecordKernelDispatch(backend, command_context, kernels::Descriptor(name, sizeof(push)), {},
                       PushConstantBytes(push), residual ? ResidualGroups(out) : PixelGroups(out));
}

void RecordConv1x1Out3Nhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                            const Conv1x1Dispatch& dispatch) {
  constexpr const char* kWhat = "RecordConv1x1Out3Nhwc4";
  ValidateConv1x1Geometry(dispatch, kWhat);
  const auto& in  = *dispatch.input;
  const auto& out = *dispatch.output;
  if (out.logical_channels != 3 || out.channel_blocks != 1) {
    Fail(kWhat, "the output must be logical 3 in one block");
  }
  if (!((in.logical_channels == 24 && in.channel_blocks == 6) ||
        (in.logical_channels == 32 && in.channel_blocks == 8))) {
    Fail(kWhat, "the input must be 24 channels in 6 blocks or 32 channels in 8 blocks");
  }
  ValidateWeights(dispatch.weights, Conv1x1WeightFloatCount(3, in.logical_channels) * sizeof(float),
                  kWhat, "weights");
  ValidateBuffer(dispatch.bias, dispatch.bias_bytes, 3 * sizeof(float), kWhat, "bias", true);
  const auto push = Conv1x1Push(dispatch);
  const auto name = in.channel_blocks == 6 ? kernels::kConv1x1Out3I6 : kernels::kConv1x1Out3I8;
  RecordKernelDispatch(backend, command_context, kernels::Descriptor(name, sizeof(push)), {},
                       PushConstantBytes(push), PixelGroups(out));
}

void RecordPostOutputNhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                           const PostOutputDispatch& dispatch) {
  constexpr const char* kWhat = "RecordPostOutputNhwc4";
  ValidateView(dispatch.input, kWhat, "input");
  ValidateView(dispatch.output, kWhat, "output");
  const auto& in  = *dispatch.input;
  const auto& out = *dispatch.output;
  if (dispatch.post_channels != 24 && dispatch.post_channels != 32) {
    Fail(kWhat, "post_channels must be 24 or 32");
  }
  if (in.logical_channels != 6 || in.channel_blocks != 2) {
    Fail(kWhat, "the input must be logical 6 in two blocks");
  }
  if (out.logical_channels != 3 || out.channel_blocks != 1) {
    Fail(kWhat, "the output must be logical 3 in one block");
  }
  if (dispatch.pad_h < 0 || dispatch.pad_w < 0) {
    Fail(kWhat, "negative padding");
  }
  if (in.batch != out.batch || out.height != ConvOutputSize(in.height, dispatch.pad_h, 3) ||
      out.width != ConvOutputSize(in.width, dispatch.pad_w, 3)) {
    Fail(kWhat, "output size mismatch");
  }
  ValidateWeights(dispatch.post_weights,
                  Conv3x3WeightFloatCount(dispatch.post_channels, 6) * sizeof(float), kWhat,
                  "post weights");
  ValidateBuffer(dispatch.post_bias, dispatch.post_bias_bytes,
                 static_cast<std::size_t>(dispatch.post_channels) * sizeof(float), kWhat,
                 "post bias", true);
  ValidateWeights(dispatch.output_weights,
                  Conv1x1WeightFloatCount(3, dispatch.post_channels) * sizeof(float), kWhat,
                  "output weights");
  ValidateBuffer(dispatch.output_bias, dispatch.output_bias_bytes, 3 * sizeof(float), kWhat,
                 "output bias", true);
  const int kernel_blocks = Conv3x3KernelOutBlocks(dispatch.post_channels);
  RequireConv3x3SharedMemory(kernel_blocks, kWhat);

  kernels::PostOutputPushConstants push;
  push.input             = in.address;
  push.post_weights      = dispatch.post_weights.Address();
  push.post_bias         = dispatch.post_bias;
  push.output_weights    = dispatch.output_weights.Address();
  push.output_bias       = dispatch.output_bias;
  push.output            = out.address;
  push.batch             = in.batch;
  push.in_h              = in.height;
  push.in_w              = in.width;
  push.out_h             = out.height;
  push.out_w             = out.width;
  push.pad_h             = dispatch.pad_h;
  push.pad_w             = dispatch.pad_w;
  push.post_logical      = dispatch.post_channels;
  push.apply_output_relu = dispatch.apply_output_relu ? 1 : 0;
  push.in_blocks         = in.channel_blocks;
  push.in_logical        = in.logical_channels;
  const auto name        = kernel_blocks == 6 ? kernels::kPostOutputO6 : kernels::kPostOutputO8;
  RecordKernelDispatch(backend, command_context, kernels::Descriptor(name, sizeof(push)), {},
                       PushConstantBytes(push), Conv3x3Groups(out, kernel_blocks));
}

}  // namespace alcedo::vulkan::nn

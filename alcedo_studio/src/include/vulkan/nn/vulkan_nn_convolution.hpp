//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#ifdef HAVE_VULKAN

#include <cstddef>
#include <vector>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "vulkan/nn/vulkan_nn_tensor.hpp"

namespace alcedo::vulkan::nn {

/// A range of a backend buffer: the weights of a layer.
struct NnBufferRange {
  const VulkanBackend::Buffer* buffer = nullptr;
  std::size_t                  offset = 0;
  std::size_t                  bytes  = 0;

  [[nodiscard]] auto           Address() const -> VkDeviceAddress {
    return buffer == nullptr || buffer->Empty() ? 0 : buffer->DeviceAddress() + offset;
  }
};

// ---------------------------------------------------------------------------------------------
// Weight packing (host, one time for each model load; plan #1036, phase VK15)
//
// Source: PyTorch / safetensors OIHW [out_c, in_c, kH, kW], FP32. The padded lanes and blocks are
// 0. The layouts differ from the OpenCL OHWI4o4i: the input block is the outer index, so a strip of
// input blocks is one contiguous range that a workgroup copies to shared memory, and each float4
// holds the four output lanes of one input lane, so each input lane is one float4 multiply-add.
// ---------------------------------------------------------------------------------------------

/// The output blocks of the 3x3 kernel for @p out_channels: 6 (up to 24 channels) or 8 (up to
/// 32). @throws std::invalid_argument Above 32 channels or for a count below 1.
[[nodiscard]] auto Conv3x3KernelOutBlocks(int out_channels) -> int;

/// floats of PackConv3x3Weights.
[[nodiscard]] auto Conv3x3WeightFloatCount(int out_channels, int in_channels) -> std::size_t;

/**
 * @brief 3x3 weights in the "IHWO4i4o" layout of the 3x3 kernels: float4 index
 * (((in_block * 3 + ky) * 3 + kx) * kernel_out_blocks + out_block) * 4 + in_lane, the float4
 * over the output lanes; kernel_out_blocks = Conv3x3KernelOutBlocks(@p out_channels).
 * @throws std::invalid_argument For a null pointer or an invalid geometry.
 */
[[nodiscard]] auto PackConv3x3Weights(const float* oihw, int out_channels, int in_channels)
    -> std::vector<float>;

/// floats of PackConv1x1Weights.
[[nodiscard]] auto Conv1x1WeightFloatCount(int out_channels, int in_channels) -> std::size_t;

/**
 * @brief 1x1 weights in the "IO4i4o" layout of the 1x1 kernels: float4 index
 * (in_block * out_blocks + out_block) * 4 + in_lane, the float4 over the output lanes;
 * out_blocks = ChannelBlocks(@p out_channels).
 * @throws std::invalid_argument For a null pointer or an invalid geometry.
 */
[[nodiscard]] auto PackConv1x1Weights(const float* oihw, int out_channels, int in_channels)
    -> std::vector<float>;

// ---------------------------------------------------------------------------------------------
// Layer recording
//
// Each function validates the views and the weight sizes, then records one dispatch into the open
// recording of the command context through RecordKernelDispatch (a memory barrier before it when
// an earlier command wrote memory). No function submits or waits: the caller submits the layers of
// a forward pass as one batch and waits once (the OpenCL rule "no clFinish between layers").
//
// The weights are a range of a backend buffer (offset a multiple of 16); the biases are device
// addresses with their byte sizes; a bias address of 0 is no bias. Errors: std::invalid_argument
// before any command for invalid views, sizes, or addresses; std::runtime_error for a device with
// less shared memory than a 3x3 kernel needs; the errors of the pipeline cache propagate.
// ---------------------------------------------------------------------------------------------

struct Conv3x3Dispatch {
  const Nhwc4TensorView* input  = nullptr;
  const Nhwc4TensorView* output = nullptr;
  NnBufferRange          weights;         ///< PackConv3x3Weights
  VkDeviceAddress        bias       = 0;  ///< output logical floats, or 0
  std::size_t            bias_bytes = 0;
  int                    pad_h      = 0;
  int                    pad_w      = 0;
};

/// 3x3 stride-1 convolution + bias + ReLU (OpenCL demosaicnet_conv3x3_nhwc4). At most 32 output
/// channels; any input channel count. Output size: ConvOutputSize(input, pad, 3).
void RecordConv3x3Nhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                        const Conv3x3Dispatch& dispatch);

/// The post 3x3 of DemosaicNet (OpenCL demosaicnet_conv3x3_c6_nhwc4): the input is logical 6 in
/// exactly two blocks.
void RecordConv3x3C6Nhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                          const Conv3x3Dispatch& dispatch);

struct Conv1x1Dispatch {
  const Nhwc4TensorView* input  = nullptr;
  const Nhwc4TensorView* output = nullptr;
  NnBufferRange          weights;  ///< PackConv1x1Weights
  VkDeviceAddress        bias       = 0;
  std::size_t            bias_bytes = 0;
  bool                   apply_relu = true;
};

/// 1x1 convolution + bias + optional ReLU (OpenCL demosaicnet_conv1x1_nhwc4): at most 32 output
/// channels.
void RecordConv1x1Nhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                        const Conv1x1Dispatch& dispatch);

/// The output 1x1 of DemosaicNet (OpenCL demosaicnet_conv1x1_out3_nhwc4): 24 or 32 input channels
/// in 6 or 8 blocks to logical 3 in one block (lane 3 is 0).
void RecordConv1x1Out3Nhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                            const Conv1x1Dispatch& dispatch);

struct PostOutputDispatch {
  const Nhwc4TensorView* input         = nullptr;  ///< logical 6 in two blocks
  const Nhwc4TensorView* output        = nullptr;  ///< logical 3 in one block
  int                    post_channels = 0;        ///< 24 (Bayer) or 32 (X-Trans)
  NnBufferRange          post_weights;             ///< PackConv3x3Weights(post, 6)
  VkDeviceAddress        post_bias       = 0;
  std::size_t            post_bias_bytes = 0;
  NnBufferRange          output_weights;  ///< PackConv1x1Weights(3, post_channels)
  VkDeviceAddress        output_bias       = 0;
  std::size_t            output_bias_bytes = 0;
  int                    pad_h             = 0;
  int                    pad_w             = 0;
  bool                   apply_output_relu = false;
};

/**
 * @brief The post 3x3 (+ bias + ReLU) and the output 1x1 (+ bias, optional ReLU) of DemosaicNet in
 * one dispatch: the result of RecordConv3x3C6Nhwc4 followed by RecordConv1x1Out3Nhwc4, without the
 * full-resolution activation of post_channels channels in memory (the form of the CUDA
 * FusedPostOutputNhwcToHwc).
 */
void RecordPostOutputNhwc4(VulkanBackend& backend, VulkanCommandContext& command_context,
                           const PostOutputDispatch& dispatch);

}  // namespace alcedo::vulkan::nn

#endif  // HAVE_VULKAN

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#ifdef HAVE_VULKAN

#include "decoders/processor/operators/gpu/vulkan_lmmse_demosaic.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>

#include "decoders/processor/operators/gpu/vulkan_raw_encode.hpp"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "vulkan/vulkan_lmmse_kernels.hpp"

namespace alcedo::vulkan::raw {
namespace {

constexpr std::size_t kWordBytes       = sizeof(std::uint32_t);
constexpr std::size_t kFloatBytes      = sizeof(float);
/// The slot alignment of the parameter record.
constexpr std::size_t kRecordAlignment = 16;

[[noreturn]] void     ThrowRequestError(const char* operation, const std::string& message) {
  throw std::invalid_argument(std::string(operation) + ": " + message);
}

void RequireSize(const char* operation, std::uint32_t width, std::uint32_t height) {
  if (width < 2 || height < 2) {
    ThrowRequestError(operation, "the CFA of " + std::to_string(width) + " x " +
                                     std::to_string(height) + " is smaller than 2 x 2");
  }
}

/// The position of red in the 2 x 2 cell of a Bayer pattern.
struct RedSite {
  std::uint32_t x = 0;
  std::uint32_t y = 0;
};

auto RequireRedSite(const char* operation, const BayerPattern2x2& pattern) -> RedSite {
  int red  = -1;
  int blue = -1;
  for (int cell = 0; cell < 4; ++cell) {
    if (pattern.rgb_fc[cell] == 0) {
      red = red < 0 ? cell : 4;
    } else if (pattern.rgb_fc[cell] == 2) {
      blue = blue < 0 ? cell : 4;
    }
  }
  // Cell index: bit 0 is x, bit 1 is y; opposite corners have the indices 0 and 3, or 1 and 2.
  if (red < 0 || blue < 0 || red + blue != 3) {
    ThrowRequestError(operation,
                      "the pattern " + DescribeBayerPattern(pattern) + " is not a Bayer pattern");
  }
  return {static_cast<std::uint32_t>(red & 1), static_cast<std::uint32_t>(red >> 1)};
}

auto Compand(float linear) -> float {
  const float toe = lmmse_kernels::kCompandToe;
  return std::sqrt(linear + toe * toe) - toe;
}

auto Groups(std::uint32_t width, std::uint32_t height) -> VulkanWorkgroupCount {
  return WorkgroupsCovering(width, height, lmmse_kernels::kGroupSize, lmmse_kernels::kGroupSize);
}

}  // namespace

auto LmmseSampleLimit(const RawLinearizationParams& linearization, bool clamp_to_one) -> float {
  if (clamp_to_one || linearization.apply_as_shot_wb == 0) {
    return 1.0F;
  }
  // `RelativeWBMultiplier` of raw_utils.slangh: red and blue have the gain relative to green.
  const float green = linearization.cam_mul[1];
  if (!(green > 0.0F)) {
    return 1.0F;
  }
  float limit = 1.0F;
  for (const int color : {0, 2}) {
    const float gain = linearization.cam_mul[color] / green;
    if (std::isfinite(gain)) {
      limit = std::max(limit, gain);
    }
  }
  return limit;
}

void EncodeLmmseCfaCode(VulkanBackend& backend, VulkanCommandContext& command_context,
                        VulkanBufferView cfa, VulkanBufferView parameters, std::uint32_t width,
                        std::uint32_t height, const RawLinearizationParams& linearization,
                        const RawCfaPattern& pattern, float sample_limit) {
  constexpr const char* kOperation = "vulkan::raw::EncodeLmmseCfaCode";
  RequireSize(kOperation, width, height);
  if (pattern.kind != RawCfaKind::Bayer2x2) {
    ThrowRequestError(kOperation, "the CFA is not a Bayer CFA");
  }
  (void)RequireRedSite(kOperation, pattern.bayer_pattern);
  if (!(sample_limit > 0.0F) || !std::isfinite(sample_limit)) {
    ThrowRequestError(kOperation, "the sample limit " + std::to_string(sample_limit) +
                                      " is not a positive value");
  }
  lmmse_kernels::EncodePushConstants push;
  push.cfa =
      RequireBufferRange(cfa, LmmseCfaCodeBytes(width, height), kWordBytes, kOperation, "CFA");
  push.parameters    = RequireBufferRange(parameters, kToLinearRefParameterBytes, kRecordAlignment,
                                          kOperation, "parameters");
  push.sample_count  = width * height;
  push.inverse_range = 1.0F / Compand(sample_limit);
  push.range_max     = sample_limit;
  backend.UploadBufferRange(
      *parameters.buffer, parameters.offset_bytes,
      PushConstantBytes(MakeToLinearRefParameters(linearization, pattern, width, height)),
      command_context);
  const std::uint32_t words = (push.sample_count + 1) / 2;
  RecordKernelDispatch(
      backend, command_context, lmmse_kernels::EncodeCfaDescriptor(), {}, PushConstantBytes(push),
      Groups(lmmse_kernels::kEncodeGridWidth,
             (words + lmmse_kernels::kEncodeGridWidth - 1) / lmmse_kernels::kEncodeGridWidth));
}

void EncodeLmmseDifference(VulkanBackend& backend, VulkanCommandContext& command_context,
                           VulkanBufferView cfa_code, VulkanBufferView difference,
                           const BayerPattern2x2& pattern, std::uint32_t width,
                           std::uint32_t height) {
  constexpr const char* kOperation = "vulkan::raw::EncodeLmmseDifference";
  RequireSize(kOperation, width, height);
  const auto                             red = RequireRedSite(kOperation, pattern);
  lmmse_kernels::DifferencePushConstants push;
  push.cfa = RequireBufferRange(cfa_code, LmmseCfaCodeBytes(width, height), kWordBytes, kOperation,
                                "CFA code");
  push.difference = RequireBufferRange(difference, LmmseDifferenceBytes(width, height), kWordBytes,
                                       kOperation, "difference words");
  push.width      = width;
  push.height     = height;
  push.red_x      = red.x;
  push.red_y      = red.y;
  RecordKernelDispatch(backend, command_context, lmmse_kernels::EstimateDifferenceDescriptor(), {},
                       PushConstantBytes(push), Groups((width + 1) / 2, (height + 1) / 2));
}

void EncodeLmmsePackCropInverseOrient(VulkanBackend& backend, VulkanCommandContext& command_context,
                                      VulkanBufferView cfa_code, VulkanBufferView difference,
                                      VulkanBackend::Texture2D& destination, RectI crop,
                                      const BayerPattern2x2& pattern, std::uint32_t width,
                                      std::uint32_t height, float sample_limit,
                                      std::span<const float, 4> cam_mul, int flip) {
  constexpr const char* kOperation = "vulkan::raw::EncodeLmmsePackCropInverseOrient";
  RequireSize(kOperation, width, height);
  const auto                       red = RequireRedSite(kOperation, pattern);
  lmmse_kernels::PackPushConstants push;
  push.cfa = RequireBufferRange(cfa_code, LmmseCfaCodeBytes(width, height), kWordBytes, kOperation,
                                "CFA code");
  push.difference = RequireBufferRange(difference, LmmseDifferenceBytes(width, height), kWordBytes,
                                       kOperation, "difference words");
  MakeCropInverseOrientParams(destination, crop, width, height, cam_mul, flip, push.params);
  push.width                        = width;
  push.height                       = height;
  push.red_x                        = red.x;
  push.red_y                        = red.y;
  push.range                        = Compand(sample_limit);
  const VulkanImageBinding images[] = {{lmmse_kernels::kDestinationBinding, &destination}};
  RecordKernelDispatch(backend, command_context, lmmse_kernels::PackDescriptor(), images,
                       PushConstantBytes(push),
                       Groups(push.params.src_width, push.params.src_height));
}

void EncodeLmmsePlanes(VulkanBackend& backend, VulkanCommandContext& command_context,
                       VulkanBufferView cfa_code, VulkanBufferView difference, VulkanBufferView r,
                       VulkanBufferView g, VulkanBufferView b, const BayerPattern2x2& pattern,
                       std::uint32_t width, std::uint32_t height, float sample_limit) {
  constexpr const char* kOperation = "vulkan::raw::EncodeLmmsePlanes";
  RequireSize(kOperation, width, height);
  const auto        red         = RequireRedSite(kOperation, pattern);
  const std::size_t plane_bytes = static_cast<std::size_t>(width) * height * kFloatBytes;
  lmmse_kernels::PlanesPushConstants push;
  push.cfa = RequireBufferRange(cfa_code, LmmseCfaCodeBytes(width, height), kWordBytes, kOperation,
                                "CFA code");
  push.difference = RequireBufferRange(difference, LmmseDifferenceBytes(width, height), kWordBytes,
                                       kOperation, "difference words");
  push.r          = RequireBufferRange(r, plane_bytes, kFloatBytes, kOperation, "R");
  push.g          = RequireBufferRange(g, plane_bytes, kFloatBytes, kOperation, "G");
  push.b          = RequireBufferRange(b, plane_bytes, kFloatBytes, kOperation, "B");
  push.width      = width;
  push.height     = height;
  push.red_x      = red.x;
  push.red_y      = red.y;
  push.range      = Compand(sample_limit);
  RecordKernelDispatch(backend, command_context, lmmse_kernels::PlanesDescriptor(), {},
                       PushConstantBytes(push), Groups(width, height));
}

}  // namespace alcedo::vulkan::raw

#endif  // HAVE_VULKAN

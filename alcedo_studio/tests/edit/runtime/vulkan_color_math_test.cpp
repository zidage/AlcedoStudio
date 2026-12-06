//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The shared color math of the Vulkan kernels against a host evaluation of the same equations
// (plan phase VK3). The Vulkan side runs the check kernels of color_math_check.slang; the host
// side runs the transfer functions and the ACEScc functions of color_encoding_math.h and the OkLab
// functions of oklab_contrast_reference.hpp. Each test runs with the validation layer. Set
// ALCEDO_VULKAN_DEVICE (for example "Iris") to select the device.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "../../color/color_encoding_test_support.hpp"
#include "color/color_encoding_math.h"
#include "edit/runtime/vulkan/vulkan_kernel_dispatch.hpp"
#include "oklab_contrast_reference.hpp"
#include "vulkan/vulkan_color_math_check_kernels.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

namespace check = vulkan::color_math_check_kernels;

// The ACEScc and OkLab functions: |vulkan - host| / max(1, |host|) up to 1e-6, the tolerance of
// the host encoding tests (ScaledDifference).
constexpr double kEncodingTolerance         = 1.0e-6;
// The transfer functions: the tolerance of a separate implementation of each curve,
// CurvesMatchOcioBuiltinsOn4096CodeValues (1e-5 relative, absolute below 0.01). The Vulkan exp,
// exp2, log, and pow of math.slangh are about 1 ulp, and the shared formula amplifies one ulp of
// an intermediate value: 78.84 times in the ST 2084 encode (the exponent m2), 1.3e-6 in the LogC4
// decode (exp2 of an argument near 19). Plan, phase VK3 record.
constexpr double kTransferFunctionTolerance = 1.0e-5;
// OkLabToLinearAp1 is arithmetic only, and the compilers fuse other multiply-adds: about 2 ulp
// in l_, m_, s_, 3 times that after the cube, and the output matrix sums terms of about 3.35 times
// the result. The float32 limit is about 3.2e-6 of the result (plan, phase VK3 record).
constexpr double kOkLabInverseTolerance     = 4.0e-6;

/// How a difference of two values is measured.
enum class DifferenceRule {
  ScaledAboveOne,             ///< |vulkan - host| / max(1, |host|)
  RelativeAboveOneHundredth,  ///< |vulkan - host| / max(0.01, |host|)
};

auto Difference(float host, float vulkan, DifferenceRule rule) -> double {
  if (std::isnan(host) || std::isnan(vulkan)) {
    return std::isnan(host) && std::isnan(vulkan) ? 0.0 : INFINITY;
  }
  if (host == vulkan) {
    return 0.0;  // also equal infinities
  }
  const double difference = std::abs(static_cast<double>(vulkan) - static_cast<double>(host));
  const double floor      = rule == DifferenceRule::ScaledAboveOne ? 1.0 : 0.01;
  return difference / std::max(floor, std::abs(static_cast<double>(host)));
}

/// Expects that no value of @p vulkan differs from @p host by more than @p tolerance, and prints
/// the largest difference.
void ExpectEqualToHost(const std::string& label, std::span<const float> host,
                       std::span<const float> vulkan, double tolerance, DifferenceRule rule) {
  ASSERT_EQ(host.size(), vulkan.size()) << label;
  double      largest = 0.0;
  std::size_t index   = 0;
  std::size_t above   = 0;
  for (std::size_t i = 0; i < host.size(); ++i) {
    const double difference = Difference(host[i], vulkan[i], rule);
    if (difference > tolerance) {
      ++above;
    }
    if (difference > largest) {
      largest = difference;
      index   = i;
    }
  }
  std::printf(
      "[%s] Vulkan '%s' against the host: largest difference %.3e at index %zu (host %.9g, Vulkan "
      "%.9g); %zu of %zu values above %.1e\n",
      label.c_str(), vulkan::VulkanContext::Instance().Capabilities().name.c_str(), largest, index,
      static_cast<double>(host[index]), static_cast<double>(vulkan[index]), above, host.size(),
      tolerance);
  EXPECT_EQ(above, 0U) << label << ": largest difference " << largest << " at index " << index
                       << " (host " << host[index] << ", Vulkan " << vulkan[index]
                       << "), tolerance " << tolerance;
}

class VulkanColorMathTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  /// Runs a check kernel on @p input and returns @p output_count values.
  template <class PushConstants>
  auto RunVulkan(const vulkan::VulkanKernelDescriptor& kernel, std::span<const float> input,
                 std::size_t output_count, PushConstants push, std::uint32_t work_items)
      -> std::vector<float> {
    VulkanRenderDevice device;
    auto&              backend         = device.Workspace().Device();
    auto&              command_context = device.CommandContext();
    auto               input_buffer    = backend.CreateBuffer(input.size_bytes());
    auto               output_buffer   = backend.CreateBuffer(output_count * sizeof(float));
    backend.UploadBufferRange(input_buffer, 0, std::as_bytes(input), command_context);
    push.input  = input_buffer.DeviceAddress();
    push.output = output_buffer.DeviceAddress();
    RecordKernelDispatch(backend, command_context, kernel, {}, PushConstantBytes(push),
                         {(work_items + check::kGroupSize - 1) / check::kGroupSize, 1, 1});
    std::vector<float> output(output_count);
    backend.DownloadBufferRange(output_buffer, 0, std::as_writable_bytes(std::span<float>(output)),
                                command_context);
    return output;
  }

  /// CeEncode or CeDecode of each transfer function on each value of @p input: the values of
  /// function tf from tf * input.size().
  auto RunTransfer(const std::vector<float>& input, bool encode) -> std::vector<float> {
    const auto                   count = static_cast<std::uint32_t>(input.size());
    const auto                   total = static_cast<std::size_t>(count) * CE_TF_COUNT;
    check::TransferPushConstants push;
    push.count  = count;
    push.encode = encode ? 1U : 0U;
    return RunVulkan(check::TransferDescriptor(), input, total, push,
                     static_cast<std::uint32_t>(total));
  }

  auto RunColor(const std::vector<float>& rgba, check::ColorFunction function)
      -> std::vector<float> {
    const auto                count = static_cast<std::uint32_t>(rgba.size() / 4);
    check::ColorPushConstants push;
    push.count    = count;
    push.function = function;
    return RunVulkan(check::ColorDescriptor(), rgba, rgba.size(), push, count);
  }

  /// Compares the values of one transfer function at a time, so a failure names the function.
  static void ExpectEachTransferFunctionEqualToHost(const std::string&        direction,
                                                    const std::vector<float>& input, bool encode,
                                                    const std::vector<float>& vulkan) {
    const std::size_t count = input.size();
    for (int tf = 0; tf < CE_TF_COUNT; ++tf) {
      std::vector<float> host(count);
      for (std::size_t i = 0; i < count; ++i) {
        host[i] = encode ? CeEncode(tf, input[i]) : CeDecode(tf, input[i]);
      }
      const auto offset = static_cast<std::size_t>(tf) * count;
      ExpectEqualToHost(direction + " tf " + std::to_string(tf), host,
                        std::span<const float>(vulkan).subspan(offset, count),
                        kTransferFunctionTolerance, DifferenceRule::RelativeAboveOneHundredth);
    }
  }
};

/// RGBA ACEScc colors of the grade input of VX1 (section 9.1, "photo"): ACEScc 0.25 to 0.65 with
/// channel spreads of +-0.06 (+-1 stop), a neutral color in every 16, and ties of the largest
/// channel in every 16 (offset 8).
auto PhotoAcesccColors() -> std::vector<float> {
  constexpr int      kCount = 4096;
  std::vector<float> rgba;
  rgba.reserve(kCount * 4);
  for (int i = 0; i < kCount; ++i) {
    const float base = 0.25F + 0.4F * static_cast<float>(i) / (kCount - 1);
    float       r    = base + 0.06F * std::sin(0.7F * static_cast<float>(i));
    float       g    = base + 0.06F * std::cos(1.3F * static_cast<float>(i));
    float       b    = base - 0.06F * std::sin(2.1F * static_cast<float>(i));
    if (i % 16 == 0) {
      r = g = b = base;
    } else if (i % 16 == 8) {
      g = r;
    }
    rgba.insert(rgba.end(), {r, g, b, 1.0F});
  }
  return rgba;
}

/// The ACEScc decode of @p acescc on the host (the linear AP1 input of the linear functions).
auto HostLinear(const std::vector<float>& acescc) -> std::vector<float> {
  std::vector<float> linear(acescc.size());
  for (std::size_t i = 0; i < acescc.size(); ++i) {
    linear[i] = i % 4 == 3 ? 1.0F : CeAcesccDecode(acescc[i]);
  }
  return linear;
}

/// @p function on the host for each RGBA color of @p rgba; the alpha of the output is 0, as in
/// the check kernel.
auto HostColor(const std::vector<float>& rgba, check::ColorFunction function)
    -> std::vector<float> {
  using oklab_contrast_reference::Rgb;
  std::vector<float> output(rgba.size());
  for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
    const Rgb value = {rgba[i], rgba[i + 1], rgba[i + 2]};
    Rgb       result{};
    switch (function) {
      case check::ColorFunction::AcesccToLinearAp1:
        result = {CeAcesccDecode(value[0]), CeAcesccDecode(value[1]), CeAcesccDecode(value[2])};
        break;
      case check::ColorFunction::LinearAp1ToAcescc:
        result = {CeAcesccEncode(value[0]), CeAcesccEncode(value[1]), CeAcesccEncode(value[2])};
        break;
      case check::ColorFunction::LinearAp1ToOkLab:
        result = oklab_contrast_reference::LinearAp1ToOkLab(value);
        break;
      default:
        result = oklab_contrast_reference::OkLabToLinearAp1(value);
        break;
    }
    output[i]     = result[0];
    output[i + 1] = result[1];
    output[i + 2] = result[2];
    output[i + 3] = 0.0F;
  }
  return output;
}

TEST_F(VulkanColorMathTest, EveryTransferFunctionDecodesToTheHostValues) {
  const auto codes = color_encoding_test::CodeValues();
  ExpectEachTransferFunctionEqualToHost("decode", codes, false, RunTransfer(codes, false));
}

TEST_F(VulkanColorMathTest, EveryTransferFunctionEncodesToTheHostValues) {
  const auto linear = color_encoding_test::LinearValues();
  ExpectEachTransferFunctionEqualToHost("encode", linear, true, RunTransfer(linear, true));
}

TEST_F(VulkanColorMathTest, OkLabFunctionsGiveTheHostValues) {
  const auto acescc = PhotoAcesccColors();
  const auto linear = HostLinear(acescc);

  ExpectEqualToHost("AcesccToLinearAp1",
                    HostColor(acescc, check::ColorFunction::AcesccToLinearAp1),
                    RunColor(acescc, check::ColorFunction::AcesccToLinearAp1), kEncodingTolerance,
                    DifferenceRule::ScaledAboveOne);

  ExpectEqualToHost("LinearAp1ToAcescc",
                    HostColor(linear, check::ColorFunction::LinearAp1ToAcescc),
                    RunColor(linear, check::ColorFunction::LinearAp1ToAcescc), kEncodingTolerance,
                    DifferenceRule::ScaledAboveOne);

  const auto lab = HostColor(linear, check::ColorFunction::LinearAp1ToOkLab);
  ExpectEqualToHost("LinearAp1ToOkLab", lab,
                    RunColor(linear, check::ColorFunction::LinearAp1ToOkLab), kEncodingTolerance,
                    DifferenceRule::ScaledAboveOne);

  // One OkLab input for both sides: the host OkLab of the colors.
  ExpectEqualToHost("OkLabToLinearAp1", HostColor(lab, check::ColorFunction::OkLabToLinearAp1),
                    RunColor(lab, check::ColorFunction::OkLabToLinearAp1),
                    kOkLabInverseTolerance, DifferenceRule::ScaledAboveOne);
}

}  // namespace
}  // namespace alcedo

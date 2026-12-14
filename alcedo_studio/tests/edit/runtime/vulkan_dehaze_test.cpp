//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "edit/geometry/resolved_render_geometry.hpp"
#include "edit/graph/graph_ids.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/texture_format.hpp"
#include "edit/runtime/texture_pool.hpp"
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_dehaze_pass.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"
#include "vulkan/vulkan_api_counters.hpp"
#include "vulkan_pass_test_support.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using vulkan::ReadVulkanApiCounters;
using vulkan::VulkanApiCounterDelta;
using vulkan_pass_test::DownloadScene;
using vulkan_pass_test::ExpectFiniteImage;

constexpr std::uint32_t kWidth      = 193;
constexpr std::uint32_t kHeight     = 65;
constexpr std::size_t   kPixelCount = static_cast<std::size_t>(kWidth) * kHeight;

/// One texel in the generated RGBA32F fixtures.
auto Channel(std::uint32_t x, std::uint32_t y, std::uint32_t channel = 0) -> std::size_t {
  return 4 * (static_cast<std::size_t>(y) * kWidth + x) + channel;
}

void SetGray(std::vector<float>& pixels, std::uint32_t x, std::uint32_t y, float light,
             float alpha = 0.75F) {
  const auto offset  = Channel(x, y);
  pixels[offset]     = light;
  pixels[offset + 1] = light;
  pixels[offset + 2] = light;
  pixels[offset + 3] = alpha;
}

/// Identity mapping at a size that also exercises partial workgroups.
auto FullGeometry() -> ResolvedRenderGeometry {
  ResolvedRenderGeometry geometry;
  geometry.render_extent         = {kWidth, kHeight};
  geometry.full_reference_extent = geometry.render_extent;
  return geometry;
}

/// The RMS contrast of a neutral patch, measured away from every patch edge.
auto Contrast(std::span<const float> pixels, std::uint32_t first, std::uint32_t last) -> double {
  double sum     = 0.0;
  double squares = 0.0;
  for (std::uint32_t y = 8; y < kHeight - 8; ++y) {
    for (std::uint32_t x = first; x < last; ++x) {
      const double luma = pixels[Channel(x, y)];
      sum += luma;
      squares += luma * luma;
    }
  }
  const double count = (last - first) * (kHeight - 16);
  return std::sqrt(squares / count - (sum / count) * (sum / count));
}

void ExpectNeutralAndPreserveAlpha(std::span<const float> pixels, std::span<const float> input) {
  ASSERT_EQ(pixels.size(), input.size());
  for (std::size_t offset = 0; offset < pixels.size(); offset += 4) {
    const float tolerance = 1e-4F * std::max(1.0F, std::abs(pixels[offset]));
    EXPECT_NEAR(pixels[offset], pixels[offset + 1], tolerance);
    EXPECT_NEAR(pixels[offset], pixels[offset + 2], tolerance);
    EXPECT_EQ(pixels[offset + 3], input[offset + 3]);
  }
}

class VulkanDehazeTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  /// Render on one Vulkan recording and download the bound scene after the caller submits it.
  auto Render(std::span<const float> pixels, float strength, bool work_input = false,
              std::span<const std::uint8_t> coverage = {}) -> std::vector<float> {
    VulkanRenderDevice device;
    device.BeginRender();
    auto& workspace = device.Workspace();
    if (work_input || strength != 0.0F) {
      workspace.EnsureSceneWorkImages({kWidth, kHeight});
    }

    const auto         bytes = std::as_bytes(pixels);
    const GraphValueId input_id{NodeId{"dehaze_test"}, PortId{"input"}};
    const auto         input = work_input ? FrameSceneBinding::WorkImage(SceneWorkMember::Member1)
                                          : FrameSceneBinding::CachedImage(input_id);
    if (input.IsWorkImage()) {
      auto& member = workspace.SceneWork().Member(input.member);
      workspace.Device().UploadBufferRange(member.Storage(), 0, bytes, device.CommandContext());
    } else {
      auto& image =
          workspace.AcquireImageForWrite(input_id, {kWidth, kHeight, TextureFormat::Rgba32f});
      workspace.Device().UploadTexture2D(image.Texture(), bytes, device.CommandContext());
    }
    ResourceLease<VulkanBackend> coverage_lease;
    VulkanBackend::Texture2D*    coverage_image = nullptr;
    if (!coverage.empty()) {
      coverage_lease = workspace.Textures().Acquire({kWidth, kHeight, TextureFormat::R8});
      coverage_image = &coverage_lease.Texture();
      workspace.Device().UploadTexture2D(*coverage_image, std::as_bytes(coverage),
                                         device.CommandContext());
    }

    const auto before        = ReadVulkanApiCounters();
    const auto leased_before = workspace.Textures().LeasedBytes();
    const auto output =
        ExecuteVulkanDehaze(device, input, FullGeometry(), strength, coverage_image);
    const auto counts = VulkanApiCounterDelta(before, ReadVulkanApiCounters());
    EXPECT_EQ(counts.submits, 0U);
    EXPECT_EQ(counts.waits, 0U);
    EXPECT_EQ(counts.upload_bytes, 0U);
    EXPECT_EQ(counts.download_bytes, 0U);
    EXPECT_EQ(workspace.Textures().LeasedBytes(), leased_before)
        << "scratch leases must be released";
    if (strength == 0.0F) {
      EXPECT_EQ(output, input);
      EXPECT_EQ(counts.dispatches, 0U);
      EXPECT_EQ(counts.image_creations, 0U);
      EXPECT_EQ(counts.buffer_creations, 0U);
    } else {
      EXPECT_EQ(output, FrameSceneBinding::WorkImage(DestinationWorkMember(input)));
      EXPECT_GT(counts.dispatches, 0U);
    }
    device.EndRender();
    device.WaitIdle();
    return DownloadScene(device, output);
  }
};

TEST_F(VulkanDehazeTest, ZeroStrengthForwardsInputWithoutDispatch) {
  std::vector<float> pixels(kPixelCount * 4);
  SetGray(pixels, 0, 0, 2.5F);
  SetGray(pixels, kWidth - 1, kHeight - 1, -0.05F, 0.35F);
  for (bool work_input : {false, true}) {
    const auto result = Render(pixels, 0.0F, work_input);
    EXPECT_EQ(result, pixels);
  }
}

TEST_F(VulkanDehazeTest, PositiveStrengthRecoversContrastInHazyPatches) {
  constexpr float    kAtmosphericLight = 0.80F;
  std::vector<float> pixels(kPixelCount * 4);
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      const float radiance     = (x + y) % 2 == 0 ? 0.06F : 0.26F;
      const float transmission = x < 64 ? 0.30F : (x < 128 ? 0.85F : 0.0F);
      SetGray(pixels, x, y, radiance * transmission + kAtmosphericLight * (1.0F - transmission));
    }
  }

  const double hazy_input  = Contrast(pixels, 12, 52);
  const double clear_input = Contrast(pixels, 76, 116);
  double       last_gain   = 1.0;
  for (float amount : {25.0F, 50.0F, 75.0F}) {
    SCOPED_TRACE(amount);
    const auto result = Render(pixels, amount);
    ASSERT_EQ(result.size(), pixels.size());
    const double hazy_gain  = Contrast(result, 12, 52) / hazy_input;
    const double clear_gain = Contrast(result, 76, 116) / clear_input;
    RecordProperty("hazy_gain_" + std::to_string(static_cast<int>(amount)),
                   std::to_string(hazy_gain));
    EXPECT_GT(hazy_gain, last_gain);
    EXPECT_GT(hazy_gain, clear_gain);
    if (amount == 50.0F) {
      EXPECT_GE(hazy_gain, 1.15);
    }
    last_gain = hazy_gain;
    ExpectNeutralAndPreserveAlpha(result, pixels);
  }
}

TEST_F(VulkanDehazeTest, NegativeStrengthAddsVeilToClearImage) {
  std::vector<float> pixels(kPixelCount * 4);
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      SetGray(pixels, x, y, x < 64 ? 0.08F : 0.60F);
    }
  }
  const auto  dark             = Channel(32, 32);
  const auto  bright           = Channel(96, 32);
  const float initial_contrast = pixels[bright] - pixels[dark];
  float       last_contrast    = initial_contrast;
  float       last_dark        = pixels[dark];

  for (float amount : {-25.0F, -50.0F, -75.0F}) {
    SCOPED_TRACE(amount);
    const auto result = Render(pixels, amount, true);
    ASSERT_EQ(result.size(), pixels.size());
    const float contrast = result[bright] - result[dark];
    RecordProperty("clear_contrast_" + std::to_string(static_cast<int>(-amount)),
                   std::to_string(contrast / initial_contrast));
    EXPECT_GT(result[dark], last_dark);
    EXPECT_LT(contrast, last_contrast);
    if (amount == -50.0F) {
      EXPECT_LE(contrast, 0.90F * initial_contrast);
    }
    last_dark     = result[dark];
    last_contrast = contrast;
    ExpectNeutralAndPreserveAlpha(result, pixels);
  }
}

TEST_F(VulkanDehazeTest, NegativeDehazeKeepsForegroundContrastUnderAHighDynamicRangeSky) {
  std::vector<float> pixels(kPixelCount * 4);
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      const float light = x >= 128 ? 8.0F : ((x + y) % 2 == 0 ? 0.02F : 0.20F);
      SetGray(pixels, x, y, light);
    }
  }

  const auto result = Render(pixels, -50.0F);
  ExpectFiniteImage("backlit scene", result, kWidth, kHeight);
  ExpectNeutralAndPreserveAlpha(result, pixels);
  ASSERT_EQ(result.size(), pixels.size());
  const auto dark  = Channel(24, 24);
  const auto light = Channel(25, 24);
  const auto sky   = Channel(160, 24);
  EXPECT_GT(result[dark], pixels[dark]);
  EXPECT_LT(result[dark] - pixels[dark], 0.055F);
  EXPECT_GT(result[light] - result[dark], 0.75F * (pixels[light] - pixels[dark]));
  EXPECT_GT(result[sky], 6.0F);
}

TEST_F(VulkanDehazeTest, DenseHazeAndHdrStayFinite) {
  std::vector<float> pixels(kPixelCount * 4);
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      const float light = x < 148 ? 0.78F + 0.02F * static_cast<float>((x + y) % 2)
                                  : 2.0F + 0.25F * static_cast<float>(x - 148);
      const float alpha = x % 2 == 0 ? 0.375F : 0.9F;
      SetGray(pixels, x, y, light, alpha);
    }
  }
  const auto transparent = Channel(22, 24);
  SetGray(pixels, 22, 24, 7.0F, 0.0F);
  for (float amount : {-100.0F, 100.0F}) {
    const auto result = Render(pixels, amount);
    SCOPED_TRACE(amount);
    ExpectFiniteImage("Dehaze endpoints", result, kWidth, kHeight);
    ASSERT_EQ(result.size(), pixels.size());
    ExpectNeutralAndPreserveAlpha(result, pixels);
    EXPECT_GT(result[Channel(180, 32)], result[Channel(154, 32)]);
    EXPECT_GT(result[Channel(154, 32)], 1.0F);
    RecordProperty(amount > 0 ? "hdr_lower_highlight_positive" : "hdr_lower_highlight_negative",
                   std::to_string(result[Channel(154, 32)]));
    EXPECT_EQ(result[transparent], pixels[transparent]);
  }
}

TEST_F(VulkanDehazeTest, NeutralStepHasNoVisibleOvershootAtEitherEndpoint) {
  std::vector<float> pixels(kPixelCount * 4);
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      SetGray(pixels, x, y, x < 64 ? 0.12F : (x < 128 ? 0.55F : 0.95F));
    }
  }
  constexpr float kOvershoot = 0.02F * (0.55F - 0.12F);
  for (float amount : {-100.0F, 100.0F}) {
    const auto output = Render(pixels, amount);
    ASSERT_EQ(output.size(), pixels.size());
    for (std::uint32_t y : {8U, 32U, 56U}) {
      for (std::uint32_t x = 58; x < 70; ++x) {
        SCOPED_TRACE(x);
        const auto plateau = x < 64 ? 32U : 96U;
        EXPECT_NEAR(output[Channel(x, y)], output[Channel(plateau, y)], kOvershoot);
      }
    }
  }
}

TEST_F(VulkanDehazeTest, ExcludesUncoveredPixelsFromAnalysisAndForwardsTheirValues) {
  std::vector<float>        base(kPixelCount * 4);
  std::vector<float>        altered(kPixelCount * 4);
  std::vector<std::uint8_t> coverage(kPixelCount, 255);
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      const float light = 0.15F + 0.04F * static_cast<float>((x + y) % 7);
      SetGray(base, x, y, light);
      SetGray(altered, x, y, x < 128 ? light : 16.0F);
      if (x >= 128) {
        coverage[Channel(x, y) / 4] = 0;
      }
    }
  }

  const auto first  = Render(base, 60.0F, false, coverage);
  const auto second = Render(altered, 60.0F, false, coverage);
  ASSERT_EQ(first.size(), base.size());
  ASSERT_EQ(second.size(), altered.size());
  for (std::uint32_t y = 0; y < kHeight; ++y) {
    for (std::uint32_t x = 0; x < kWidth; ++x) {
      const auto channel = Channel(x, y);
      if (x < 128) {
        EXPECT_EQ(second[channel], first[channel]);
      } else {
        EXPECT_EQ(second[channel], altered[channel]);
      }
    }
  }
}

TEST_F(VulkanDehazeTest, InvalidAmountsAndGeometryRecordNoWork) {
  VulkanRenderDevice device;
  const auto         input    = FrameSceneBinding::WorkImage(SceneWorkMember::Member1);
  const auto         geometry = FullGeometry();
  const auto         before   = ReadVulkanApiCounters();
  EXPECT_THROW((void)ExecuteVulkanDehaze(device, input, geometry, 101.0F), std::invalid_argument);
  EXPECT_THROW((void)ExecuteVulkanDehaze(device, input, geometry, -101.0F), std::invalid_argument);
  EXPECT_THROW(
      (void)ExecuteVulkanDehaze(device, input, geometry, std::numeric_limits<float>::quiet_NaN()),
      std::invalid_argument);
  EXPECT_THROW((void)ExecuteVulkanDehaze(device, input, geometry, 25.0F), std::runtime_error);
  EXPECT_EQ(VulkanApiCounterDelta(before, ReadVulkanApiCounters()).dispatches, 0U);

  device.BeginRender();
  device.Workspace().EnsureSceneWorkImages({kWidth, kHeight});
  auto invalid = geometry;
  invalid.render_extent.width -= 1;
  const auto before_geometry = ReadVulkanApiCounters();
  EXPECT_THROW((void)ExecuteVulkanDehaze(device, input, invalid, 25.0F), std::invalid_argument);
  const auto counts = VulkanApiCounterDelta(before_geometry, ReadVulkanApiCounters());
  EXPECT_EQ(counts.dispatches, 0U);
  EXPECT_EQ(counts.image_creations, 0U);
  EXPECT_EQ(counts.buffer_creations, 0U);
  device.CancelRender();
  EXPECT_FALSE(device.Workspace().IsRendering());
}

}  // namespace
}  // namespace alcedo

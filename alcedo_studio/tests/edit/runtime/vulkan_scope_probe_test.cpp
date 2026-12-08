//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The color probe of the Vulkan scope analyzer (#1388): the probe kernel (SampleProbes) and the
// host copy (ReadProbeImage) of a staged frame read known pixels. These tests need no OpenCL, so
// they run on every Vulkan build (macOS with MoltenVK too).

#ifndef HAVE_VULKAN
#error "VulkanScopeProbeTest needs HAVE_VULKAN"
#endif

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <span>
#include <vector>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_command_context.hpp"
#include "edit/scope/detail/scope_vulkan_shared.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

using VulkanScopeProbeTest = vulkan_workspace_test::VulkanWorkspaceFixture;

/// A @p width x @p height RGBA32F image on Vulkan, staged by @p analyzer with an empty scope mask,
/// as the tap stages it for the color probe alone. @p read gets the analyzer and the staged frame.
template <class Read>
void WithStagedFrame(const std::vector<float>& image_pixels, int width, int height,
                     const std::shared_ptr<IScopeAnalyzer>& analyzer, const Read& read) {
  VulkanBackend        backend;
  VulkanCommandContext context;
  auto                 texture =
      backend.CreateTexture2D(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                              TextureFormat::Rgba32f);
  backend.UploadTexture2D(texture, std::as_bytes(std::span(image_pixels)), context);
  backend.Submit(context);

  FinalDisplayFrameView frame;
  auto                  image = std::make_shared<scope::vulkan_detail::VulkanImageResource>();
  image->image                = texture.Native();
  image->width                = width;
  image->height               = height;
  frame.image                 = SharedGpuImageHandle{GpuBackend::Vulkan,
                                     image,
                                     width,
                                     height,
                                     0,
                                     FramePixelFormat::RGBA32F,
                                     FrameWriteTargetType::LinearBuffer};
  frame.width                 = width;
  frame.height                = height;
  ScopeRequest request;
  request.enabled_mask = 0U;
  request.target_fps   = 0;
  EXPECT_TRUE(analyzer->SupportsProbeSampling());
  const auto staged = analyzer->StageFrame(frame, request);
  EXPECT_TRUE(static_cast<bool>(staged));
  read(staged);
  analyzer->ReleaseResources();
  backend.Wait(context);
}

/// The probe values of @p pixels of a @p width x @p height RGBA32F image on Vulkan.
auto ProbeOnVulkan(const std::vector<float>& image_pixels, int width, int height,
                   const std::vector<ScopeProbePixel>&    pixels,
                   const std::shared_ptr<IScopeAnalyzer>& analyzer = CreateVulkanScopeAnalyzer())
    -> std::vector<ScopeProbeValue> {
  std::vector<ScopeProbeValue> values;
  WithStagedFrame(image_pixels, width, height, analyzer, [&](const FinalDisplayFrameView& staged) {
    values = analyzer->SampleProbes(staged, pixels);
  });
  return values;
}

/// The mean of the clamped 3 x 3 texels around @p pixel that lie in the image.
auto ExpectedMean(const std::vector<float>& image, int width, int height,
                  const ScopeProbePixel& pixel) -> std::array<double, 3> {
  std::array<double, 3> sum{};
  int                   count = 0;
  for (int dy = -1; dy <= 1; ++dy) {
    for (int dx = -1; dx <= 1; ++dx) {
      const int x = pixel.x + dx;
      const int y = pixel.y + dy;
      if (x < 0 || y < 0 || x >= width || y >= height) {
        continue;
      }
      const float* texel = &image[(static_cast<std::size_t>(y) * width + x) * 4];
      for (int channel = 0; channel < 3; ++channel) {
        sum[static_cast<std::size_t>(channel)] += std::clamp(texel[channel], 0.0F, 1.0F);
      }
      ++count;
    }
  }
  for (double& channel : sum) {
    channel /= count;
  }
  return sum;
}

auto MakeTexelImage(int width, int height) -> std::vector<float> {
  std::vector<float> image(static_cast<std::size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      float* pixel = &image[(static_cast<std::size_t>(y) * width + x) * 4];
      pixel[0]     = static_cast<float>(x) / 64.0F;
      pixel[1]     = static_cast<float>(y) / 32.0F;
      pixel[2]     = (x + y) % 2 == 0 ? 1.5F : -0.5F;
      pixel[3]     = 1.0F;
    }
  }
  return image;
}

// The color probe (#1388): each point reads the mean of the clamped 3 x 3 texels around it, and
// at an edge or a corner only the texels inside the image.
TEST_F(VulkanScopeProbeTest, ProbeReadsTheClampedMeanOfTheTexelsAroundEachPoint) {
  constexpr int                      kFrameWidth  = 37;
  constexpr int                      kFrameHeight = 23;
  const auto                         image        = MakeTexelImage(kFrameWidth, kFrameHeight);
  const std::vector<ScopeProbePixel> points{
      {10, 5}, {0, 0}, {kFrameWidth - 1, kFrameHeight - 1}, {20, 0}, {kFrameWidth - 1, 11}};
  const auto values = ProbeOnVulkan(image, kFrameWidth, kFrameHeight, points);
  ASSERT_EQ(values.size(), points.size());
  for (std::size_t i = 0; i < points.size(); ++i) {
    const auto expected = ExpectedMean(image, kFrameWidth, kFrameHeight, points[i]);
    EXPECT_NEAR(values[i].red, expected[0], 1e-6) << i;
    EXPECT_NEAR(values[i].green, expected[1], 1e-6) << i;
    EXPECT_NEAR(values[i].blue, expected[2], 1e-6) << i;
  }
}

// The host copy reads on the host what the probe kernel reads on the device: the clamped 3 x 3
// mean, within the 16-bit codes of the copy, at every point, also at the edges.
TEST_F(VulkanScopeProbeTest, HostCopyReadsWhatTheProbeKernelReads) {
  constexpr int                         kFrameWidth  = 203;  // not a multiple of the workgroup
  constexpr int                         kFrameHeight = 77;
  std::mt19937                          random(1388);
  std::uniform_real_distribution<float> value(-0.2F, 1.2F);
  std::vector<float> image(static_cast<std::size_t>(kFrameWidth) * kFrameHeight * 4);
  for (std::size_t i = 0; i < image.size(); ++i) {
    image[i] = i % 4 == 3 ? 1.0F : value(random);
  }
  std::vector<ScopeProbePixel> points{
      {0, 0}, {kFrameWidth - 1, kFrameHeight - 1}, {kFrameWidth - 1, 0}, {0, kFrameHeight - 1}};
  std::uniform_int_distribution<int> column(0, kFrameWidth - 1);
  std::uniform_int_distribution<int> row(0, kFrameHeight - 1);
  for (int i = 0; i < 200; ++i) {
    points.push_back({column(random), row(random)});
  }

  const auto analyzer = CreateVulkanScopeAnalyzer();
  WithStagedFrame(
      image, kFrameWidth, kFrameHeight, analyzer, [&](const FinalDisplayFrameView& staged) {
        const auto copy = analyzer->ReadProbeImage(staged);
        ASSERT_NE(copy, nullptr);
        EXPECT_EQ(copy->width, kFrameWidth);
        EXPECT_EQ(copy->height, kFrameHeight);
        for (std::size_t first = 0; first < points.size(); first += kScopeProbeMaxPoints) {
          const std::vector<ScopeProbePixel> batch(
              points.begin() + static_cast<std::ptrdiff_t>(first),
              points.begin() + static_cast<std::ptrdiff_t>(
                                   std::min(points.size(), first + kScopeProbeMaxPoints)));
          const auto kernel = analyzer->SampleProbes(staged, batch);
          ASSERT_EQ(kernel.size(), batch.size());
          for (std::size_t i = 0; i < batch.size(); ++i) {
            const auto host     = copy->Sample(batch[i]);
            const auto expected = ExpectedMean(image, kFrameWidth, kFrameHeight, batch[i]);
            // Half a 16-bit code at most.
            EXPECT_NEAR(host.red, kernel[i].red, 1e-5) << first + i;
            EXPECT_NEAR(host.green, kernel[i].green, 1e-5) << first + i;
            EXPECT_NEAR(host.blue, kernel[i].blue, 1e-5) << first + i;
            EXPECT_NEAR(host.red, expected[0], 1e-5) << first + i;
          }
        }
      });
}

// The host copy of the next frame goes to the other memory while the copy of a frame is held;
// both copies keep their pixels.
TEST_F(VulkanScopeProbeTest, HeldHostCopyKeepsItsPixelsWhenTheNextFrameIsCopied) {
  constexpr int kFrameWidth  = 16;
  constexpr int kFrameHeight = 8;
  const auto    analyzer     = CreateVulkanScopeAnalyzer();
  const auto    fill         = [](float level) {
    std::vector<float> image(static_cast<std::size_t>(kFrameWidth) * kFrameHeight * 4, level);
    return image;
  };
  std::shared_ptr<const ScopeProbeImage> first_copy;
  WithStagedFrame(fill(0.25F), kFrameWidth, kFrameHeight, analyzer,
                  [&](const FinalDisplayFrameView& staged) {
                    first_copy = analyzer->ReadProbeImage(staged);
                    ASSERT_NE(first_copy, nullptr);
                  });
  WithStagedFrame(fill(0.75F), kFrameWidth, kFrameHeight, analyzer,
                  [&](const FinalDisplayFrameView& staged) {
                    const auto second_copy = analyzer->ReadProbeImage(staged);
                    ASSERT_NE(second_copy, nullptr);
                    EXPECT_NE(second_copy->codes, first_copy->codes);
                    EXPECT_NEAR(second_copy->Sample({4, 4}).green, 0.75, 1e-5);
                  });
  EXPECT_NEAR(first_copy->Sample({4, 4}).green, 0.25, 1e-5);
}

// The editor takes the default analyzer, which joins the analyzers of every backend of the build
// (Vulkan with CUDA and OpenCL on Windows): it offers the color probe and reads a Vulkan frame,
// with the probe kernel and with a host copy.
TEST_F(VulkanScopeProbeTest, DefaultAnalyzerReadsTheProbeOfAVulkanFrame) {
  constexpr int      kFrameWidth  = 8;
  constexpr int      kFrameHeight = 6;
  std::vector<float> image(static_cast<std::size_t>(kFrameWidth) * kFrameHeight * 4);
  for (std::size_t i = 0; i < image.size(); i += 4) {
    image[i]     = 0.25F;
    image[i + 1] = 0.5F;
    image[i + 2] = 0.75F;
    image[i + 3] = 1.0F;
  }
  const auto analyzer = CreateDefaultScopeAnalyzer();
  ASSERT_TRUE(analyzer->SupportsProbeSampling());
  WithStagedFrame(image, kFrameWidth, kFrameHeight, analyzer,
                  [&](const FinalDisplayFrameView& staged) {
                    const auto values = analyzer->SampleProbes(staged, {{3, 2}});
                    ASSERT_EQ(values.size(), 1U);
                    EXPECT_NEAR(values[0].red, 0.25, 1e-6);
                    EXPECT_NEAR(values[0].green, 0.5, 1e-6);
                    EXPECT_NEAR(values[0].blue, 0.75, 1e-6);
                    const auto copy = analyzer->ReadProbeImage(staged);
                    ASSERT_NE(copy, nullptr);
                    EXPECT_NEAR(copy->Sample({3, 2}).blue, 0.75, 1e-5);
                  });
}

// A frame that the analyzer did not stage (no Vulkan image) has no probe values and no copy.
TEST_F(VulkanScopeProbeTest, FrameThatTheAnalyzerDidNotStageReadsNothing) {
  auto                  analyzer = CreateVulkanScopeAnalyzer();
  FinalDisplayFrameView frame;
  frame.image =
      SharedGpuImageHandle{GpuBackend::None,          std::make_shared<int>(1),          4, 4, 0,
                           FramePixelFormat::RGBA32F, FrameWriteTargetType::LinearBuffer};
  frame.width  = 4;
  frame.height = 4;
  EXPECT_TRUE(analyzer->SampleProbes(frame, {{1, 1}}).empty());
  EXPECT_EQ(analyzer->ReadProbeImage(frame), nullptr);
}

}  // namespace
}  // namespace alcedo

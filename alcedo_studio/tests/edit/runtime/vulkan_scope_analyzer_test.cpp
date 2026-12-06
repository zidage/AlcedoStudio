//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The scope analyzer of the Vulkan backend against the OpenCL scope analyzer on the same GPU
// (#1036, phase VK17, decision B9): the histogram and waveform counts of one RGBA32F image. The
// bin of a sample is the float arithmetic of scope_analyzer.cl; a sample whose value lands within
// one ulp of a bin edge can go to the next bin when a driver fuses the multiply and the add, so
// the comparison allows a few moved samples and requires equal totals. The Overview, the RGB
// Parade, and the Vectorscope of the Inspect cards (#1379), and the color probe (#1388) have no
// OpenCL counterpart; their tests check known pixels.

#ifndef HAVE_VULKAN
#error "VulkanScopeAnalyzerTest needs HAVE_VULKAN"
#endif

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include "../../vulkan/vulkan_opencl_comparison.hpp"
#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_command_context.hpp"
#include "edit/scope/detail/scope_opencl_shared.hpp"
#include "edit/scope/detail/scope_vulkan_shared.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "opencl/opencl_context.hpp"
#include "vulkan/vulkan_context.hpp"
#include "vulkan_workspace_test_support.hpp"

namespace alcedo {
namespace {

constexpr int kWidth  = 1531;  // not a multiple of the workgroup or of the sample step
constexpr int kHeight = 1019;

/// Values in [-0.05, 1.05]: the clamp at both ends and every bin.
auto          MakePixels() -> std::vector<float> {
  std::mt19937                          random(1252);
  std::uniform_real_distribution<float> value(-0.05F, 1.05F);
  std::vector<float>                    pixels(static_cast<std::size_t>(kWidth) * kHeight * 4);
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    pixels[i] = (i % 4 == 3) ? 1.0F : value(random);
  }
  return pixels;
}

auto MakeRequest(int sample_step) -> ScopeRequest {
  ScopeRequest request;
  request.enabled_mask =
      static_cast<uint32_t>(ScopeType::Histogram) | static_cast<uint32_t>(ScopeType::Waveform);
  request.histogram_bins      = 256;
  request.waveform_width      = 384;
  request.waveform_height     = 192;
  request.analysis_downsample = sample_step;
  request.target_fps          = 0;
  return request;
}

struct Counts {
  std::vector<uint32_t> histogram;
  std::vector<uint32_t> waveform;
};

auto AnalyzeOnVulkan(const std::vector<float>& pixels, const ScopeRequest& request) -> Counts {
  VulkanBackend        backend;
  VulkanCommandContext context;
  auto                 texture = backend.CreateTexture2D(kWidth, kHeight, TextureFormat::Rgba32f);
  backend.UploadTexture2D(texture, std::as_bytes(std::span(pixels)), context);
  backend.Submit(context);

  auto                  analyzer = CreateVulkanScopeAnalyzer();
  FinalDisplayFrameView frame;
  auto                  image = std::make_shared<scope::vulkan_detail::VulkanImageResource>();
  image->image                = texture.Native();
  image->width                = kWidth;
  image->height               = kHeight;
  frame.image                 = SharedGpuImageHandle{GpuBackend::Vulkan,
                                     image,
                                     kWidth,
                                     kHeight,
                                     0,
                                     FramePixelFormat::RGBA32F,
                                     FrameWriteTargetType::LinearBuffer};
  frame.width                 = kWidth;
  frame.height                = kHeight;
  frame.image_identity        = 7;

  const auto staged           = analyzer->StageFrame(frame, request);
  EXPECT_TRUE(static_cast<bool>(staged));
  EXPECT_NE(staged.image.resource.get(), frame.image.resource.get());
  analyzer->SubmitFrame(staged, request);
  const auto output = analyzer->GetLatestOutput();
  EXPECT_GT(output.generation, 0U);
  EXPECT_EQ(output.image_identity, 7U);
  EXPECT_TRUE(output.histogram_valid);
  EXPECT_TRUE(output.waveform_valid);

  Counts counts;
  counts.histogram.resize(static_cast<std::size_t>(output.histogram_bins) * 3);
  counts.waveform.resize(static_cast<std::size_t>(output.waveform_width) * output.waveform_height *
                         4);
  const auto* histogram = static_cast<const scope::vulkan_detail::VulkanReadbackResource*>(
      output.histogram_buffer.resource.get());
  const auto* waveform = static_cast<const scope::vulkan_detail::VulkanReadbackResource*>(
      output.waveform_image.resource.get());
  EXPECT_TRUE(histogram != nullptr &&
              histogram->Read(std::as_writable_bytes(std::span(counts.histogram))));
  EXPECT_TRUE(waveform != nullptr &&
              waveform->Read(std::as_writable_bytes(std::span(counts.waveform))));

  // The snapshot of the editor reads the same memory.
  const auto snapshot = ReadScopeRenderSnapshot(output);
  EXPECT_TRUE(snapshot.histogram.valid);
  EXPECT_TRUE(snapshot.waveform.valid);
  analyzer->ReleaseResources();
  backend.Wait(context);
  return counts;
}

auto AnalyzeOnOpenCl(const std::vector<float>& pixels, const ScopeRequest& request) -> Counts {
  auto&           context = OpenClContext::Instance();
  cl_image_format format{CL_RGBA, CL_FLOAT};
  cl_image_desc   desc{};
  desc.image_type   = CL_MEM_OBJECT_IMAGE2D;
  desc.image_width  = kWidth;
  desc.image_height = kHeight;
  cl_int error      = CL_SUCCESS;
  auto   image      = std::make_shared<scope::opencl_detail::OpenClImageResource>();
  image->image =
      clCreateImage(context.Context(), CL_MEM_READ_WRITE, &format, &desc, nullptr, &error);
  image->width       = kWidth;
  image->height      = kHeight;
  image->owns_memory = true;
  EXPECT_EQ(error, CL_SUCCESS);
  const std::size_t origin[3] = {0, 0, 0};
  const std::size_t region[3] = {kWidth, kHeight, 1};
  EXPECT_EQ(clEnqueueWriteImage(context.ProductQueue(), image->image, CL_TRUE, origin, region, 0, 0,
                                pixels.data(), 0, nullptr, nullptr),
            CL_SUCCESS);

  auto                  analyzer = CreateOpenClScopeAnalyzer();
  FinalDisplayFrameView frame;
  frame.image        = SharedGpuImageHandle{GpuBackend::OpenCL,
                                     image,
                                     kWidth,
                                     kHeight,
                                     0,
                                     FramePixelFormat::RGBA32F,
                                     FrameWriteTargetType::OpenClImage};
  frame.ready_signal = GpuSignalHandle{
      GpuBackend::OpenCL, std::make_shared<scope::opencl_detail::OpenClEventSignalResource>()};
  frame.width       = kWidth;
  frame.height      = kHeight;
  const auto staged = analyzer->StageFrame(frame, request);
  EXPECT_TRUE(static_cast<bool>(staged));
  analyzer->SubmitFrame(staged, request);
  (void)clFinish(context.ScopeQueue());
  const auto output = analyzer->GetLatestOutput();
  EXPECT_TRUE(output.histogram_valid);
  EXPECT_TRUE(output.waveform_valid);

  Counts counts;
  counts.histogram.resize(static_cast<std::size_t>(output.histogram_bins) * 3);
  counts.waveform.resize(static_cast<std::size_t>(output.waveform_width) * output.waveform_height *
                         4);
  const auto* histogram = static_cast<const scope::opencl_detail::OpenClBufferResource*>(
      output.histogram_buffer.resource.get());
  const auto* waveform = static_cast<const scope::opencl_detail::OpenClLinearImageResource*>(
      output.waveform_image.resource.get());
  EXPECT_EQ(clEnqueueReadBuffer(context.ScopeQueue(), histogram->buffer, CL_TRUE, 0,
                                counts.histogram.size() * sizeof(uint32_t), counts.histogram.data(),
                                0, nullptr, nullptr),
            CL_SUCCESS);
  const std::size_t row = static_cast<std::size_t>(output.waveform_width) * 4 * sizeof(uint32_t);
  for (int y = 0; y < output.waveform_height; ++y) {
    EXPECT_EQ(clEnqueueReadBuffer(
                  context.ScopeQueue(), waveform->buffer, CL_TRUE,
                  static_cast<std::size_t>(y) * waveform->row_bytes, row,
                  counts.waveform.data() + static_cast<std::size_t>(y) * output.waveform_width * 4,
                  0, nullptr, nullptr),
              CL_SUCCESS);
  }
  analyzer->ReleaseResources();
  return counts;
}

struct CountDifference {
  std::uint64_t reference_total = 0;
  std::uint64_t vulkan_total    = 0;
  std::uint64_t absolute        = 0;  ///< sum of |vulkan - reference| over the bins
};

auto Compare(const std::vector<uint32_t>& reference, const std::vector<uint32_t>& vulkan)
    -> CountDifference {
  CountDifference difference;
  for (std::size_t i = 0; i < reference.size() && i < vulkan.size(); ++i) {
    difference.reference_total += reference[i];
    difference.vulkan_total += vulkan[i];
    difference.absolute +=
        reference[i] > vulkan[i] ? reference[i] - vulkan[i] : vulkan[i] - reference[i];
  }
  return difference;
}

class VulkanScopeAnalyzerTest : public vulkan_workspace_test::VulkanWorkspaceFixture {
 protected:
  void SetUp() override {
    VulkanWorkspaceFixture::SetUp();
    if (IsSkipped() || HasFatalFailure()) {
      return;
    }
    const std::string reason = vulkan_opencl_comparison::PrepareOpenClOnTheVulkanDevice();
    if (!reason.empty()) {
      GTEST_SKIP() << reason;
    }
  }
};

TEST_F(VulkanScopeAnalyzerTest, CountsEqualTheOpenClAnalyzer) {
  const auto pixels = MakePixels();
  for (const int step : {1, 4}) {
    const auto request = MakeRequest(step);
    const auto vulkan  = AnalyzeOnVulkan(pixels, request);
    const auto opencl  = AnalyzeOnOpenCl(pixels, request);
    ASSERT_EQ(vulkan.histogram.size(), opencl.histogram.size());
    ASSERT_EQ(vulkan.waveform.size(), opencl.waveform.size());
    const auto histogram = Compare(opencl.histogram, vulkan.histogram);
    const auto waveform  = Compare(opencl.waveform, vulkan.waveform);
    std::printf(
        "[scope] step %d: histogram total %llu, moved %llu; waveform total %llu, moved "
        "%llu\n",
        step, static_cast<unsigned long long>(histogram.reference_total),
        static_cast<unsigned long long>(histogram.absolute),
        static_cast<unsigned long long>(waveform.reference_total),
        static_cast<unsigned long long>(waveform.absolute));
    const std::uint64_t samples = static_cast<std::uint64_t>((kWidth + step - 1) / step) *
                                  static_cast<std::uint64_t>((kHeight + step - 1) / step);
    EXPECT_EQ(histogram.reference_total, samples * 3);
    EXPECT_EQ(histogram.vulkan_total, histogram.reference_total);
    EXPECT_EQ(waveform.vulkan_total, waveform.reference_total);
    // Each moved sample changes two bins by one.
    EXPECT_LE(histogram.absolute, 8U);
    EXPECT_LE(waveform.absolute, 16U);
  }
}

// A frame of another backend goes through unchanged and adds no output.
TEST_F(VulkanScopeAnalyzerTest, FramesOfOtherBackendsAreNotAnalyzed) {
  auto                  analyzer = CreateVulkanScopeAnalyzer();
  FinalDisplayFrameView frame;
  frame.image       = SharedGpuImageHandle{GpuBackend::OpenCL,
                                     std::make_shared<scope::opencl_detail::OpenClImageResource>(),
                                     16,
                                     16,
                                     0,
                                     FramePixelFormat::RGBA32F,
                                     FrameWriteTargetType::OpenClImage};
  frame.width       = 16;
  frame.height      = 16;
  const auto staged = analyzer->StageFrame(frame, MakeRequest(1));
  EXPECT_EQ(staged.image.resource.get(), frame.image.resource.get());
  analyzer->SubmitFrame(staged, MakeRequest(1));
  EXPECT_EQ(analyzer->GetLatestOutput().generation, 0U);
}

/// One Vulkan analysis of a @p width x @p height RGBA32F image of a display encoded in @p space;
/// @p read gets its output while the analyzer still holds it.
void AnalyzeImageOnVulkan(const std::vector<float>& pixels, int width, int height,
                          const ScopeRequest&                               request,
                          const std::function<void(const ScopeOutputSet&)>& read,
                          ColorUtils::ColorSpace space = ColorUtils::ColorSpace::REC709) {
  VulkanBackend        backend;
  VulkanCommandContext context;
  auto                 texture =
      backend.CreateTexture2D(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                              TextureFormat::Rgba32f);
  backend.UploadTexture2D(texture, std::as_bytes(std::span(pixels)), context);
  backend.Submit(context);

  auto                  analyzer = CreateVulkanScopeAnalyzer();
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
  frame.display_config.encoding_space = space;
  analyzer->SubmitFrame(analyzer->StageFrame(frame, request), request);
  read(analyzer->GetLatestOutput());
  analyzer->ReleaseResources();
  backend.Wait(context);
}

/// The snapshot of one Vulkan analysis of a @p width x @p height RGBA32F image.
auto SnapshotOnVulkan(const std::vector<float>& pixels, int width, int height,
                      const ScopeRequest& request) -> ScopeRenderSnapshot {
  ScopeRenderSnapshot snapshot;
  AnalyzeImageOnVulkan(pixels, width, height, request, [&snapshot](const ScopeOutputSet& output) {
    snapshot = ReadScopeRenderSnapshot(output);
  });
  return snapshot;
}

auto OverviewRequest() -> ScopeRequest {
  ScopeRequest request;
  request.enabled_mask = static_cast<uint32_t>(ScopeType::Overview);
  request.target_fps   = 0;
  return request;
}

auto OverviewPixel(const ScopeOverviewRenderData& overview, int x, int y) -> std::array<int, 4> {
  const std::size_t index = (static_cast<std::size_t>(y) * overview.width + x) * 4;
  return {overview.rgba[index], overview.rgba[index + 1], overview.rgba[index + 2],
          overview.rgba[index + 3]};
}

using VulkanScopeOverviewTest = vulkan_workspace_test::VulkanWorkspaceFixture;

// The Navigator's Overview (#1379): a 1024 x 600 frame becomes 512 x 300, each pixel the clamped
// average of the 2 x 2 texels under it.
TEST_F(VulkanScopeOverviewTest, OverviewAveragesTheClampedTexelsUnderEachPixel) {
  constexpr int      kFrameWidth  = 1024;
  constexpr int      kFrameHeight = 600;
  std::vector<float> pixels(static_cast<std::size_t>(kFrameWidth) * kFrameHeight * 4);
  for (int y = 0; y < kFrameHeight; ++y) {
    for (int x = 0; x < kFrameWidth; ++x) {
      float* pixel = &pixels[(static_cast<std::size_t>(y) * kFrameWidth + x) * 4];
      if (x < kFrameWidth / 2) {
        // Left half: R above 1 and B below 0 clamp; G is mid gray.
        pixel[0] = 1.2F;
        pixel[1] = 0.5F;
        pixel[2] = -0.1F;
      } else {
        // Right half: a texel checkerboard of black and white averages to mid gray.
        const float value = ((x + y) % 2 == 0) ? 0.0F : 1.0F;
        pixel[0] = pixel[1] = pixel[2] = value;
      }
      pixel[3] = 1.0F;
    }
  }

  const auto snapshot = SnapshotOnVulkan(pixels, kFrameWidth, kFrameHeight, OverviewRequest());
  ASSERT_TRUE(snapshot.overview.valid);
  EXPECT_FALSE(snapshot.histogram.valid);
  EXPECT_FALSE(snapshot.waveform.valid);
  ASSERT_EQ(snapshot.overview.width, 512);
  ASSERT_EQ(snapshot.overview.height, 300);
  ASSERT_EQ(snapshot.overview.rgba.size(), 512U * 300U * 4U);
  for (const auto& [x, y] : {std::pair{0, 0}, std::pair{255, 150}, std::pair{100, 299}}) {
    EXPECT_EQ(OverviewPixel(snapshot.overview, x, y), (std::array<int, 4>{255, 128, 0, 255}))
        << x << "," << y;
  }
  for (const auto& [x, y] : {std::pair{256, 0}, std::pair{400, 150}, std::pair{511, 299}}) {
    EXPECT_EQ(OverviewPixel(snapshot.overview, x, y), (std::array<int, 4>{128, 128, 128, 255}))
        << x << "," << y;
  }
}

// A frame smaller than the long edge keeps its size and its texels.
TEST_F(VulkanScopeOverviewTest, SmallFrameKeepsItsSize) {
  constexpr int      kFrameWidth  = 300;
  constexpr int      kFrameHeight = 200;
  std::vector<float> pixels(static_cast<std::size_t>(kFrameWidth) * kFrameHeight * 4);
  for (int y = 0; y < kFrameHeight; ++y) {
    for (int x = 0; x < kFrameWidth; ++x) {
      float* pixel = &pixels[(static_cast<std::size_t>(y) * kFrameWidth + x) * 4];
      pixel[0]     = static_cast<float>(x % 256) / 255.0F;
      pixel[1]     = static_cast<float>(y) / 255.0F;
      pixel[2]     = 0.0F;
      pixel[3]     = 1.0F;
    }
  }
  const auto snapshot = SnapshotOnVulkan(pixels, kFrameWidth, kFrameHeight, OverviewRequest());
  ASSERT_TRUE(snapshot.overview.valid);
  ASSERT_EQ(snapshot.overview.width, kFrameWidth);
  ASSERT_EQ(snapshot.overview.height, kFrameHeight);
  EXPECT_EQ(OverviewPixel(snapshot.overview, 17, 199), (std::array<int, 4>{17, 199, 0, 255}));
  EXPECT_EQ(OverviewPixel(snapshot.overview, 299, 0), (std::array<int, 4>{43, 0, 0, 255}));
}

// Without the Overview bit the analyzer makes no Overview.
TEST_F(VulkanScopeOverviewTest, MaskWithoutTheOverviewMakesNone) {
  std::vector<float> pixels(64U * 64U * 4U, 0.5F);
  const auto         snapshot = SnapshotOnVulkan(pixels, 64, 64, MakeRequest(1));
  EXPECT_TRUE(snapshot.histogram.valid);
  EXPECT_FALSE(snapshot.overview.valid);
  EXPECT_FALSE(snapshot.parade.valid);
}

using VulkanScopeParadeTest = vulkan_workspace_test::VulkanWorkspaceFixture;

// The RGB Parade (#1379): each channel lands only in its own third and only in its own slot of
// the cell, at the row of its level. A 64 x 40 frame: R is 0.75 on the left half and 0.25 on the
// right half, G is 0.5, and B is 1.2 (clamped to 1). With 16 columns per channel and 101 rows,
// level v is row 100 - round(v * 100), and frame columns 0-31 are parade columns 0-7.
TEST_F(VulkanScopeParadeTest, EachChannelLandsInItsThirdAtItsLevel) {
  constexpr int      kFrameWidth  = 64;
  constexpr int      kFrameHeight = 40;
  constexpr int      kColumns     = 16;
  constexpr int      kRows        = 101;
  std::vector<float> pixels(static_cast<std::size_t>(kFrameWidth) * kFrameHeight * 4);
  for (int y = 0; y < kFrameHeight; ++y) {
    for (int x = 0; x < kFrameWidth; ++x) {
      float* pixel = &pixels[(static_cast<std::size_t>(y) * kFrameWidth + x) * 4];
      pixel[0]     = x < kFrameWidth / 2 ? 0.75F : 0.25F;
      pixel[1]     = 0.5F;
      pixel[2]     = 1.2F;
      pixel[3]     = 1.0F;
    }
  }
  ScopeRequest request;
  request.enabled_mask        = static_cast<uint32_t>(ScopeType::RgbParade);
  request.parade_width        = 3 * kColumns + 2;  // the remainder of the division is dropped
  request.parade_height       = kRows;
  request.analysis_downsample = 1;
  request.target_fps          = 0;

  std::vector<uint32_t> counts;
  ScopeRenderSnapshot   snapshot;
  AnalyzeImageOnVulkan(
      pixels, kFrameWidth, kFrameHeight, request, [&](const ScopeOutputSet& output) {
        EXPECT_TRUE(output.parade_valid);
        EXPECT_FALSE(output.waveform_valid);
        EXPECT_FALSE(output.histogram_valid);
        ASSERT_EQ(output.parade_width, 3 * kColumns);
        ASSERT_EQ(output.parade_height, kRows);
        counts.resize(static_cast<std::size_t>(3 * kColumns) * kRows * 4);
        const auto* readback = static_cast<const scope::vulkan_detail::VulkanReadbackResource*>(
            output.parade_image.resource.get());
        ASSERT_NE(readback, nullptr);
        ASSERT_TRUE(readback->Read(std::as_writable_bytes(std::span(counts))));
        snapshot = ReadScopeRenderSnapshot(output);
      });
  ASSERT_FALSE(counts.empty());

  // Counts of each channel at the rows its level names; R is split by the half of the frame.
  constexpr std::uint64_t kHalf     = static_cast<std::uint64_t>(kFrameWidth / 2) * kFrameHeight;
  std::uint64_t           red_left  = 0;  // row 25, parade columns 0-7
  std::uint64_t           red_right = 0;  // row 75, parade columns 8-15
  std::uint64_t           green     = 0;  // row 50
  std::uint64_t           blue      = 0;  // row 0
  std::uint64_t           misplaced = 0;
  for (int row = 0; row < kRows; ++row) {
    for (int column = 0; column < 3 * kColumns; ++column) {
      const int channel = column / kColumns;
      const int x_bin   = column % kColumns;
      for (int slot = 0; slot < 4; ++slot) {
        const uint32_t count =
            counts[(static_cast<std::size_t>(row) * 3 * kColumns + column) * 4 + slot];
        if (count == 0) {
          continue;
        }
        if (slot == 0 && channel == 0 && row == 25 && x_bin < kColumns / 2) {
          red_left += count;
        } else if (slot == 0 && channel == 0 && row == 75 && x_bin >= kColumns / 2) {
          red_right += count;
        } else if (slot == 1 && channel == 1 && row == 50) {
          green += count;
        } else if (slot == 2 && channel == 2 && row == 0) {
          blue += count;
        } else {
          misplaced += count;
        }
      }
    }
  }
  EXPECT_EQ(red_left, kHalf);
  EXPECT_EQ(red_right, kHalf);
  EXPECT_EQ(green, 2 * kHalf);
  EXPECT_EQ(blue, 2 * kHalf);
  EXPECT_EQ(misplaced, 0U);

  // The snapshot holds the parade in the form of the waveform, with only R in the left third.
  ASSERT_TRUE(snapshot.parade.valid);
  EXPECT_FALSE(snapshot.waveform.valid);
  ASSERT_EQ(snapshot.parade.width, 3 * kColumns);
  ASSERT_EQ(snapshot.parade.height, kRows);
  const std::size_t red_cell = (static_cast<std::size_t>(25) * 3 * kColumns + 0) * 4;
  EXPECT_GT(snapshot.parade.rgba[red_cell], 0.0F);
  EXPECT_EQ(snapshot.parade.rgba[red_cell + 1], 0.0F);
  EXPECT_EQ(snapshot.parade.rgba[red_cell + 2], 0.0F);
}

using VulkanScopeVectorscopeTest = vulkan_workspace_test::VulkanWorkspaceFixture;

/// The Vectorscope counts of one Vulkan analysis, with the output's size and weights.
struct VectorscopeCounts {
  std::vector<uint32_t> counts;
  ScopeOutputSet        output;
  ScopeRenderSnapshot   snapshot;
};

auto VectorscopeOnVulkan(const std::vector<float>& pixels, int width, int height, int size,
                         ColorUtils::ColorSpace space) -> VectorscopeCounts {
  ScopeRequest request;
  request.enabled_mask        = static_cast<uint32_t>(ScopeType::Vectorscope);
  request.vectorscope_size    = size;
  request.analysis_downsample = 1;
  request.target_fps          = 0;

  VectorscopeCounts result;
  AnalyzeImageOnVulkan(
      pixels, width, height, request,
      [&](const ScopeOutputSet& output) {
        result.output = output;
        if (!output.vectorscope_valid) {
          return;
        }
        const auto* readback = static_cast<const scope::vulkan_detail::VulkanReadbackResource*>(
            output.vectorscope_image.resource.get());
        result.counts.resize(static_cast<std::size_t>(size) * static_cast<std::size_t>(size));
        if (readback == nullptr ||
            !readback->Read(std::as_writable_bytes(std::span(result.counts)))) {
          result.counts.clear();
        }
        result.snapshot = ReadScopeRenderSnapshot(output);
      },
      space);
  return result;
}

auto CountAt(const VectorscopeCounts& result, int size, const std::array<int, 2>& cell)
    -> uint32_t {
  return result.counts[static_cast<std::size_t>(cell[1]) * static_cast<std::size_t>(size) +
                       static_cast<std::size_t>(cell[0])];
}

// The Vectorscope (#1379): a 48 x 32 frame of three bands, a 75 percent red, a mid gray, and a
// blue above 1 (clamped to a pure blue). Each band lands only in its cell: the primaries in the
// cell of their Cb and Cr, the gray in the center. The density of the fullest cell is 1.
TEST_F(VulkanScopeVectorscopeTest, PrimariesLandInTheirTargetsAndGrayInTheCenter) {
  constexpr int      kWidth  = 48;
  constexpr int      kHeight = 32;
  constexpr int      kSize   = 129;
  std::vector<float> pixels(static_cast<std::size_t>(kWidth) * kHeight * 4);
  for (int y = 0; y < kHeight; ++y) {
    for (int x = 0; x < kWidth; ++x) {
      float* pixel = &pixels[(static_cast<std::size_t>(y) * kWidth + x) * 4];
      if (x < 16) {
        pixel[0] = 0.75F;
        pixel[1] = 0.0F;
        pixel[2] = 0.0F;
      } else if (x < 32) {
        pixel[0] = pixel[1] = pixel[2] = 0.5F;
      } else {
        pixel[0] = -0.2F;
        pixel[1] = 0.0F;
        pixel[2] = 1.3F;
      }
      pixel[3] = 1.0F;
    }
  }

  const auto result = VectorscopeOnVulkan(pixels, kWidth, kHeight, kSize,
                                          ColorUtils::ColorSpace::REC709);
  ASSERT_TRUE(result.output.vectorscope_valid);
  EXPECT_FALSE(result.output.histogram_valid);
  EXPECT_FALSE(result.output.waveform_valid);
  ASSERT_EQ(result.output.vectorscope_size, kSize);
  ASSERT_EQ(result.counts.size(), static_cast<std::size_t>(kSize) * kSize);

  const ScopeVectorscopeLuma luma{result.output.vectorscope_luma_red,
                                  result.output.vectorscope_luma_blue};
  EXPECT_NEAR(luma.red, 0.2126F, 1e-3F);
  EXPECT_NEAR(luma.blue, 0.0722F, 1e-3F);

  constexpr uint32_t kBand = 16U * kHeight;
  const auto         red   = ScopeVectorscopeChroma(0.75F, 0.0F, 0.0F, luma);
  const auto         blue  = ScopeVectorscopeChroma(0.0F, 0.0F, 1.0F, luma);
  const auto red_cell      = ScopeVectorscopeCell(red[0], red[1], kSize);
  const auto gray_cell     = ScopeVectorscopeCell(0.0F, 0.0F, kSize);
  const auto blue_cell     = ScopeVectorscopeCell(blue[0], blue[1], kSize);
  // Red is up and a little left of the center; pure blue is at the right edge; gray is the center.
  EXPECT_LT(red_cell[0], kSize / 2);
  EXPECT_LT(red_cell[1], kSize / 2);
  EXPECT_EQ(blue_cell[0], kSize - 1);
  EXPECT_EQ(gray_cell, (std::array<int, 2>{kSize / 2, kSize / 2}));
  EXPECT_EQ(CountAt(result, kSize, red_cell), kBand);
  EXPECT_EQ(CountAt(result, kSize, gray_cell), kBand);
  EXPECT_EQ(CountAt(result, kSize, blue_cell), kBand);
  std::uint64_t total = 0;
  for (const uint32_t count : result.counts) {
    total += count;
  }
  EXPECT_EQ(total, 3U * kBand);

  ASSERT_TRUE(result.snapshot.vectorscope.valid);
  EXPECT_FALSE(result.snapshot.parade.valid);
  ASSERT_EQ(result.snapshot.vectorscope.size, kSize);
  const auto density_at = [&](const std::array<int, 2>& cell) {
    return result.snapshot.vectorscope
        .density[static_cast<std::size_t>(cell[1]) * kSize + static_cast<std::size_t>(cell[0])];
  };
  EXPECT_FLOAT_EQ(density_at(gray_cell), 1.0F);
  EXPECT_FLOAT_EQ(density_at(red_cell), 1.0F);
  EXPECT_EQ(density_at({0, 0}), 0.0F);
}

// The weights follow the display primaries: a BT.2020 display moves a pure green to the cell of
// its BT.2020 Cb and Cr, and the output reports those weights for the graticule.
TEST_F(VulkanScopeVectorscopeTest, WeightsFollowTheDisplayPrimaries) {
  constexpr int      kSize = 256;
  std::vector<float> pixels(32U * 32U * 4U, 0.0F);
  for (std::size_t i = 0; i < pixels.size(); i += 4) {
    pixels[i + 1] = 1.0F;
    pixels[i + 3] = 1.0F;
  }
  const auto result = VectorscopeOnVulkan(pixels, 32, 32, kSize, ColorUtils::ColorSpace::REC2020);
  ASSERT_TRUE(result.output.vectorscope_valid);
  const ScopeVectorscopeLuma luma{result.output.vectorscope_luma_red,
                                  result.output.vectorscope_luma_blue};
  EXPECT_NEAR(luma.red, 0.2627F, 1e-3F);
  EXPECT_NEAR(luma.blue, 0.0593F, 1e-3F);
  const auto green = ScopeVectorscopeChroma(0.0F, 1.0F, 0.0F, luma);
  EXPECT_EQ(CountAt(result, kSize, ScopeVectorscopeCell(green[0], green[1], kSize)), 32U * 32U);
  EXPECT_FLOAT_EQ(result.snapshot.vectorscope.luma.red, luma.red);
}

// Without the Vectorscope bit the analyzer makes no Vectorscope.
TEST_F(VulkanScopeVectorscopeTest, MaskWithoutTheVectorscopeMakesNone) {
  std::vector<float> pixels(64U * 64U * 4U, 0.5F);
  const auto         snapshot = SnapshotOnVulkan(pixels, 64, 64, MakeRequest(1));
  EXPECT_TRUE(snapshot.histogram.valid);
  EXPECT_FALSE(snapshot.vectorscope.valid);
}

TEST(ScopeVectorscopeMathTest, ChromaOfPrimariesAndGray) {
  const ScopeVectorscopeLuma bt709{};
  const auto                 red = ScopeVectorscopeChroma(1.0F, 0.0F, 0.0F, bt709);
  EXPECT_NEAR(red[0], -0.2126F / (2.0F * (1.0F - 0.0722F)), 1e-6F);
  EXPECT_NEAR(red[1], 0.5F, 1e-6F);
  const auto blue = ScopeVectorscopeChroma(0.0F, 0.0F, 1.0F, bt709);
  EXPECT_NEAR(blue[0], 0.5F, 1e-6F);
  const auto yellow = ScopeVectorscopeChroma(1.0F, 1.0F, 0.0F, bt709);
  EXPECT_NEAR(yellow[0], -0.5F, 1e-6F);
  const auto gray = ScopeVectorscopeChroma(0.3F, 0.3F, 0.3F, bt709);
  EXPECT_NEAR(gray[0], 0.0F, 1e-6F);
  EXPECT_NEAR(gray[1], 0.0F, 1e-6F);
  // Values outside [0, 1] are clamped first.
  EXPECT_EQ(ScopeVectorscopeChroma(1.5F, -1.0F, -1.0F, bt709), red);
}

TEST(ScopeVectorscopeMathTest, CellsCountCbRightAndCrUp) {
  EXPECT_EQ(ScopeVectorscopeCell(0.0F, 0.0F, 256), (std::array<int, 2>{128, 127}));
  EXPECT_EQ(ScopeVectorscopeCell(-0.5F, 0.5F, 256), (std::array<int, 2>{0, 0}));
  EXPECT_EQ(ScopeVectorscopeCell(0.5F, -0.5F, 256), (std::array<int, 2>{255, 255}));
  EXPECT_EQ(ScopeVectorscopeCell(0.7F, -0.7F, 256), (std::array<int, 2>{255, 255}));
}

TEST(ScopeVectorscopeMathTest, LumaWeightsOfTheDisplayPrimaries) {
  const auto rec709 = ComputeScopeVectorscopeLuma(ColorUtils::ColorSpace::REC709);
  EXPECT_NEAR(rec709.red, 0.2126F, 1e-3F);
  EXPECT_NEAR(rec709.blue, 0.0722F, 1e-3F);
  const auto p3 = ComputeScopeVectorscopeLuma(ColorUtils::ColorSpace::P3_D65);
  EXPECT_NEAR(p3.red, 0.2290F, 1e-3F);
  EXPECT_NEAR(p3.blue, 0.0793F, 1e-3F);
  // CIE XYZ has no luma weights of R and B: the BT.709 weights.
  const auto xyz = ComputeScopeVectorscopeLuma(ColorUtils::ColorSpace::XYZ);
  EXPECT_FLOAT_EQ(xyz.red, ScopeVectorscopeLuma{}.red);
  EXPECT_FLOAT_EQ(xyz.blue, ScopeVectorscopeLuma{}.blue);
}

TEST(ScopeVectorscopeMathTest, DensityIsTheLogOfTheCountAgainstThePeak) {
  const std::vector<uint32_t> counts = {0U, 1U, 15U, 255U};
  const auto data = BuildScopeVectorscopeRenderData(counts, 2, ScopeVectorscopeLuma{0.25F, 0.05F});
  ASSERT_TRUE(data.valid);
  ASSERT_EQ(data.density.size(), 4U);
  EXPECT_EQ(data.density[0], 0.0F);
  EXPECT_NEAR(data.density[1], 1.0F / 8.0F, 1e-6F);
  EXPECT_NEAR(data.density[2], 0.5F, 1e-6F);
  EXPECT_FLOAT_EQ(data.density[3], 1.0F);
  EXPECT_FLOAT_EQ(data.luma.red, 0.25F);
  EXPECT_FALSE(BuildScopeVectorscopeRenderData(counts, 3, {}).valid);
  // A frame with no samples is a valid empty plot.
  const auto empty = BuildScopeVectorscopeRenderData(std::vector<uint32_t>(4, 0U), 2, {});
  EXPECT_TRUE(empty.valid);
  EXPECT_EQ(empty.density, std::vector<float>(4, 0.0F));
}

TEST(ScopeOverviewSizeTest, LongEdgeIsCappedAndTheAspectKept) {
  EXPECT_EQ(ComputeScopeOverviewSize(2560, 1707, 512).width, 512);
  EXPECT_EQ(ComputeScopeOverviewSize(2560, 1707, 512).height, 341);
  EXPECT_EQ(ComputeScopeOverviewSize(1000, 4000, 512).width, 128);
  EXPECT_EQ(ComputeScopeOverviewSize(1000, 4000, 512).height, 512);
  EXPECT_EQ(ComputeScopeOverviewSize(5000, 2, 512).height, 1);
  EXPECT_EQ(ComputeScopeOverviewSize(300, 200, 512).width, 300);
  EXPECT_EQ(ComputeScopeOverviewSize(0, 200, 512).width, 0);
}

using VulkanScopeProbeTest = vulkan_workspace_test::VulkanWorkspaceFixture;

/// The probe values of @p pixels of a @p width x @p height RGBA32F image on Vulkan: the image is
/// staged with an empty scope mask, as the tap stages it for the color probe alone.
auto ProbeOnVulkan(const std::vector<float>& image_pixels, int width, int height,
                   const std::vector<ScopeProbePixel>&     pixels,
                   const std::shared_ptr<IScopeAnalyzer>& analyzer = CreateVulkanScopeAnalyzer())
    -> std::vector<ScopeProbeValue> {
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
  auto values = analyzer->SampleProbes(staged, pixels);
  analyzer->ReleaseResources();
  backend.Wait(context);
  return values;
}

// The color probe (#1388): each point reads the mean of the clamped 3 x 3 texels around it, and
// at an edge or a corner only the texels inside the image.
TEST_F(VulkanScopeProbeTest, ProbeReadsTheClampedMeanOfTheTexelsAroundEachPoint) {
  constexpr int kFrameWidth  = 37;
  constexpr int kFrameHeight = 23;
  const auto    texel        = [](int x, int y) {
    return std::array<float, 3>{static_cast<float>(x) / 64.0F, static_cast<float>(y) / 32.0F,
                                (x + y) % 2 == 0 ? 1.5F : -0.5F};
  };
  std::vector<float> image(static_cast<std::size_t>(kFrameWidth) * kFrameHeight * 4);
  for (int y = 0; y < kFrameHeight; ++y) {
    for (int x = 0; x < kFrameWidth; ++x) {
      const auto value = texel(x, y);
      float*     pixel = &image[(static_cast<std::size_t>(y) * kFrameWidth + x) * 4];
      pixel[0]         = value[0];
      pixel[1]         = value[1];
      pixel[2]         = value[2];
      pixel[3]         = 1.0F;
    }
  }
  const std::vector<ScopeProbePixel> points{
      {10, 5}, {0, 0}, {kFrameWidth - 1, kFrameHeight - 1}, {20, 0}, {kFrameWidth - 1, 11}};
  const auto values = ProbeOnVulkan(image, kFrameWidth, kFrameHeight, points);
  ASSERT_EQ(values.size(), points.size());
  for (std::size_t i = 0; i < points.size(); ++i) {
    std::array<double, 3> sum{};
    int                   count = 0;
    for (int dy = -1; dy <= 1; ++dy) {
      for (int dx = -1; dx <= 1; ++dx) {
        const int x = points[i].x + dx;
        const int y = points[i].y + dy;
        if (x < 0 || y < 0 || x >= kFrameWidth || y >= kFrameHeight) {
          continue;
        }
        const auto value = texel(x, y);
        for (int channel = 0; channel < 3; ++channel) {
          sum[static_cast<std::size_t>(channel)] +=
              std::clamp(value[static_cast<std::size_t>(channel)], 0.0F, 1.0F);
        }
        ++count;
      }
    }
    EXPECT_NEAR(values[i].red, sum[0] / count, 1e-6) << i;
    EXPECT_NEAR(values[i].green, sum[1] / count, 1e-6) << i;
    EXPECT_NEAR(values[i].blue, sum[2] / count, 1e-6) << i;
  }
}

// The editor takes the default analyzer, which joins the analyzers of every backend of the build
// (Vulkan with CUDA and OpenCL on Windows): it offers the color probe and reads a Vulkan frame.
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
  const auto values = ProbeOnVulkan(image, kFrameWidth, kFrameHeight, {{3, 2}}, analyzer);
  ASSERT_EQ(values.size(), 1U);
  EXPECT_NEAR(values[0].red, 0.25, 1e-6);
  EXPECT_NEAR(values[0].green, 0.5, 1e-6);
  EXPECT_NEAR(values[0].blue, 0.75, 1e-6);
}

// A frame that the analyzer did not stage (another backend) has no probe values.
TEST_F(VulkanScopeProbeTest, FrameThatTheAnalyzerDidNotStageReadsNothing) {
  auto                  analyzer = CreateVulkanScopeAnalyzer();
  FinalDisplayFrameView frame;
  frame.image =
      SharedGpuImageHandle{GpuBackend::OpenCL,        std::make_shared<int>(1),          4, 4, 0,
                           FramePixelFormat::RGBA32F, FrameWriteTargetType::LinearBuffer};
  frame.width  = 4;
  frame.height = 4;
  EXPECT_TRUE(analyzer->SampleProbes(frame, {{1, 1}}).empty());
}

}  // namespace
}  // namespace alcedo

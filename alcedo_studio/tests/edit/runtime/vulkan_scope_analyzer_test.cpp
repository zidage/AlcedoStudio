//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The scope analyzer of the Vulkan backend against the OpenCL scope analyzer on the same GPU
// (#1036, phase VK17, decision B9): the histogram and waveform counts of one RGBA32F image. The
// bin of a sample is the float arithmetic of scope_analyzer.cl; a sample whose value lands within
// one ulp of a bin edge can go to the next bin when a driver fuses the multiply and the add, so
// the comparison allows a few moved samples and requires equal totals.

#ifndef HAVE_VULKAN
#error "VulkanScopeAnalyzerTest needs HAVE_VULKAN"
#endif

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <span>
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

}  // namespace
}  // namespace alcedo

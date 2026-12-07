//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The read times of the color probe on Vulkan (#1388). For each frame size it stages a frame as
// the scope tap does and measures, on the host clock:
//   kernel read  the probe kernel round trip of one pointer move (SampleProbes, 5 points): the
//                read that each pointer move waited for before the host copy;
//   host copy    the host copy of a staged frame (ReadProbeImage): once for each new frame;
//   host read    a read of 5 points from the copy (ScopeProbeImage::Sample): each pointer move.
// Usage: ColorProbeBenchmark [repeat]. A measurement tool; not a ctest test.

#ifndef HAVE_VULKAN
#error "ColorProbeBenchmark needs HAVE_VULKAN"
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <span>
#include <vector>

#include "edit/runtime/vulkan/vulkan_backend.hpp"
#include "edit/runtime/vulkan/vulkan_command_context.hpp"
#include "edit/scope/detail/scope_vulkan_shared.hpp"
#include "edit/scope/scope_analyzer.hpp"
#include "vulkan/vulkan_context.hpp"

namespace alcedo {
namespace {

using Clock = std::chrono::steady_clock;

struct Stats {
  double median = 0.0;
  double p10    = 0.0;
  double p90    = 0.0;
};

auto StatsOf(std::vector<double> values) -> Stats {
  std::sort(values.begin(), values.end());
  const auto at = [&values](double q) {
    return values[static_cast<std::size_t>(q * static_cast<double>(values.size() - 1))];
  };
  return {at(0.5), at(0.1), at(0.9)};
}

auto Microseconds(Clock::time_point start, Clock::time_point end) -> double {
  return std::chrono::duration<double, std::micro>(end - start).count();
}

void Run(int width, int height, int repeat) {
  std::mt19937                          random(1388);
  std::uniform_real_distribution<float> value(0.0F, 1.0F);
  std::vector<float> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
                            4U);
  for (float& component : pixels) {
    component = value(random);
  }

  VulkanBackend        backend;
  VulkanCommandContext context;
  auto                 texture =
      backend.CreateTexture2D(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                              TextureFormat::Rgba32f);
  backend.UploadTexture2D(texture, std::as_bytes(std::span(pixels)), context);
  backend.Submit(context);
  backend.Wait(context);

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

  const auto analyzer  = CreateVulkanScopeAnalyzer();
  const auto staged    = analyzer->StageFrame(frame, request);
  if (!staged) {
    std::printf("%dx%d: the frame was not staged\n", width, height);
    return;
  }
  std::uniform_int_distribution<int> column(0, width - 1);
  std::uniform_int_distribution<int> row(0, height - 1);
  const auto                         points = [&] {
    std::vector<ScopeProbePixel> batch;
    for (int i = 0; i < kScopeProbeMaxPoints; ++i) {
      batch.push_back({column(random), row(random)});
    }
    return batch;
  };

  // Warm up the pipelines and the memories.
  (void)analyzer->SampleProbes(staged, points());
  (void)analyzer->ReadProbeImage(staged);

  std::vector<double> kernel_read;
  for (int i = 0; i < repeat; ++i) {
    const auto batch = points();
    const auto start = Clock::now();
    const auto read  = analyzer->SampleProbes(staged, batch);
    kernel_read.push_back(Microseconds(start, Clock::now()));
    if (read.size() != batch.size()) {
      std::printf("kernel read failed\n");
      return;
    }
  }

  std::vector<double>                    host_copy;
  std::shared_ptr<const ScopeProbeImage> copy;
  for (int i = 0; i < std::max(5, repeat / 10); ++i) {
    copy.reset();
    const auto start = Clock::now();
    copy             = analyzer->ReadProbeImage(staged);
    host_copy.push_back(Microseconds(start, Clock::now()));
    if (!copy) {
      std::printf("host copy failed\n");
      return;
    }
  }

  // Many reads per sample: one read is below the clock resolution.
  constexpr int       kReadsPerSample = 1000;
  std::vector<double> host_read;
  double              checksum = 0.0;
  for (int i = 0; i < repeat; ++i) {
    const auto batch = points();
    const auto start = Clock::now();
    for (int k = 0; k < kReadsPerSample; ++k) {
      for (const auto& pixel : batch) {
        checksum += copy->Sample(pixel).green;
      }
    }
    host_read.push_back(Microseconds(start, Clock::now()) / kReadsPerSample);
  }

  const auto kernel = StatsOf(kernel_read);
  const auto copies = StatsOf(host_copy);
  const auto reads  = StatsOf(host_read);
  std::printf(
      "%5dx%-5d kernel read %8.1f us (p10 %7.1f, p90 %7.1f) | host copy %8.1f us "
      "(p10 %7.1f, p90 %7.1f) | host read %6.3f us (p10 %6.3f, p90 %6.3f) | "
      "per move %.0fx  [%g]\n",
      width, height, kernel.median, kernel.p10, kernel.p90, copies.median, copies.p10, copies.p90,
      reads.median, reads.p10, reads.p90, kernel.median / reads.median, checksum > 0.0 ? 1.0 : 0.0);
  copy.reset();
  analyzer->ReleaseResources();
}

}  // namespace
}  // namespace alcedo

auto main(int argc, char** argv) -> int {
  const int repeat = argc > 1 ? std::max(10, std::atoi(argv[1])) : 200;
  alcedo::vulkan::VulkanInitializationOptions init;
  init.device_name_filter =
      alcedo::vulkan::VulkanInitializationOptions::FromEnvironment().device_name_filter;
  alcedo::vulkan::VulkanContext::Create(init);
  std::printf("device: %s\n",
              alcedo::vulkan::VulkanContext::Instance().Capabilities().name.c_str());
  // The preview while dragging, and the settled 4K preview.
  alcedo::Run(2560, 1707, repeat);
  alcedo::Run(3840, 2560, repeat);
  alcedo::vulkan::VulkanContext::Destroy();
  return 0;
}

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <volk.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::dehaze_kernels {

inline constexpr std::uint32_t kGroupSize       = 16;
inline constexpr std::uint32_t kPackedBins      = 32;
inline constexpr std::uint32_t kReductionLanes  = 128;
inline constexpr std::uint32_t kMaxAnalysisEdge = kGroupSize * kReductionLanes;

inline constexpr std::uint32_t kScene           = 0;
inline constexpr std::uint32_t kCoverage        = 1;
inline constexpr std::uint32_t kScalarInput     = 2;
inline constexpr std::uint32_t kScalarOutput    = 3;
inline constexpr std::uint32_t kReductionInput  = 4;
inline constexpr std::uint32_t kReductionOutput = 5;
inline constexpr std::uint32_t kAtmosphere      = 6;

enum class Kernel : std::size_t {
  MinimumX,
  MinimumY,
  TileHistograms,
  HistogramRows,
  HistogramThresholds,
  AirlightTiles,
  ReduceAirlight,
  RefineTransmission,
  Apply,
  Count,
};

/// Affine mapping into a sample grid. Zero dimensions disable the decoded-domain check.
struct SamplingGrid {
  float         transform[6]{};
  std::uint32_t width  = 0;
  std::uint32_t height = 0;
};
static_assert(sizeof(SamplingGrid) == 32);

/// Push layouts also appear in dehaze.slang.
struct SceneConstants {
  VkDeviceAddress source       = 0;
  std::uint32_t   width        = 0;
  std::uint32_t   height       = 0;
  std::uint32_t   radius_x     = 0;
  std::uint32_t   radius_y     = 0;
  std::uint32_t   has_coverage = 0;
  std::uint32_t   normalize    = 0;
  SamplingGrid    decoded;
};
static_assert(sizeof(SceneConstants) == 64);

struct ReductionConstants {
  std::uint32_t width    = 0;
  std::uint32_t height   = 0;
  std::uint32_t finalize = 0;
  std::uint32_t padding  = 0;
};
static_assert(sizeof(ReductionConstants) == 16);

struct ApplyConstants {
  VkDeviceAddress source       = 0;
  VkDeviceAddress destination  = 0;
  std::uint32_t   width        = 0;
  std::uint32_t   height       = 0;
  std::uint32_t   has_coverage = 0;
  float           amount       = 0.0F;
  SamplingGrid    analysis;
  SamplingGrid    decoded;
};
static_assert(sizeof(ApplyConstants) == 96);

/// Storage image descriptors in dispatch order. The scene addresses use scalar layout.
[[nodiscard]] inline auto AllDescriptors()
    -> std::array<VulkanKernelDescriptor, static_cast<std::size_t>(Kernel::Count)> {
  auto descriptor = [](const char* name, std::uint32_t size,
                       std::initializer_list<std::uint32_t> slots) {
    VulkanKernelDescriptor kernel{name, {}, size, {}};
    for (const auto slot : slots) {
      kernel.bindings.push_back({slot, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE});
    }
    return kernel;
  };
  return {{
      descriptor("dehaze_minimum_x", sizeof(SceneConstants),
                 {kScene, kCoverage, kScalarOutput, kAtmosphere}),
      descriptor("dehaze_minimum_y", sizeof(SceneConstants),
                 {kScene, kCoverage, kScalarInput, kScalarOutput, kAtmosphere}),
      descriptor("dehaze_tile_histograms", sizeof(SceneConstants),
                 {kScene, kCoverage, kScalarInput, kReductionOutput}),
      descriptor("dehaze_histogram_rows", sizeof(ReductionConstants),
                 {kReductionInput, kReductionOutput}),
      descriptor("dehaze_histogram_thresholds", sizeof(ReductionConstants),
                 {kReductionInput, kReductionOutput}),
      descriptor("dehaze_airlight_tiles", sizeof(SceneConstants),
                 {kScene, kCoverage, kScalarInput, kReductionOutput, kAtmosphere}),
      descriptor("dehaze_reduce_airlight", sizeof(ReductionConstants),
                 {kReductionInput, kReductionOutput, kAtmosphere}),
      descriptor("dehaze_refine_transmission", sizeof(SceneConstants),
                 {kScene, kCoverage, kScalarInput, kReductionOutput, kAtmosphere}),
      descriptor("dehaze_apply", sizeof(ApplyConstants),
                 {kScene, kCoverage, kReductionInput, kAtmosphere}),
  }};
}

}  // namespace alcedo::vulkan::dehaze_kernels

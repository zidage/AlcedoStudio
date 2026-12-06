//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group `scope` (src/edit/scope/vulkan_shader/scope.slang): the image kernels of the
// OpenCL scope program (scope_analyzer.cl) for the histogram and the waveform of the final display
// image (phase VK17), and the Overview of the Navigator card (#1379).

#pragma once

#include <volk.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::scope_kernels {

/// The R, G, B counts of the histogram (`scope_accumulate_histogram_image`).
inline constexpr std::string_view kHistogram    = "scope_accumulate_histogram";
/// The R, G, B, and sum counts of the waveform (`scope_accumulate_waveform_image`).
inline constexpr std::string_view kWaveform     = "scope_accumulate_waveform";
/// The RGBA8 Overview of the Navigator card (#1379): one invocation for each output pixel.
inline constexpr std::string_view kOverview     = "scope_overview";

/// Workgroup 16 x 16 x 1; one invocation for each sample (every `sample_step`-th texel).
inline constexpr uint32_t         kGroupSize    = 16;
/// The RGBA32F storage image of the final display frame (the staged copy of the analyzer).
inline constexpr uint32_t         kInputBinding = 0;

/// Push constants of the histogram (scalar layout): `bins` counts for each channel at `counts`.
struct HistogramPushConstants {
  VkDeviceAddress counts      = 0;
  uint32_t        width       = 0;
  uint32_t        height      = 0;
  uint32_t        sample_step = 1;
  uint32_t        bins        = 0;
};
static_assert(sizeof(HistogramPushConstants) == 24);

/// Push constants of the waveform: four counts per cell, `pitch_cells` cells for each row.
struct WaveformPushConstants {
  VkDeviceAddress counts      = 0;
  uint32_t        width       = 0;
  uint32_t        height      = 0;
  uint32_t        sample_step = 1;
  uint32_t        pitch_cells = 0;
  uint32_t        columns     = 0;
  uint32_t        rows        = 0;
};
static_assert(sizeof(WaveformPushConstants) == 32);

/// Push constants of the Overview: `out_width` x `out_height` packed RGBA8 pixels at `pixels`.
struct OverviewPushConstants {
  VkDeviceAddress pixels     = 0;
  uint32_t        width      = 0;
  uint32_t        height     = 0;
  uint32_t        out_width  = 0;
  uint32_t        out_height = 0;
};
static_assert(sizeof(OverviewPushConstants) == 24);

template <class PushConstants>
[[nodiscard]] inline auto Descriptor(std::string_view kernel) -> VulkanKernelDescriptor {
  return {std::string(kernel),
          {{kInputBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(PushConstants),
          {}};
}

[[nodiscard]] inline auto HistogramDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<HistogramPushConstants>(kHistogram);
}

[[nodiscard]] inline auto WaveformDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<WaveformPushConstants>(kWaveform);
}

[[nodiscard]] inline auto OverviewDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<OverviewPushConstants>(kOverview);
}

/// The descriptors of the three kernels of the group, for the kernel catalog.
[[nodiscard]] inline auto AllDescriptors() -> std::array<VulkanKernelDescriptor, 3> {
  return {HistogramDescriptor(), WaveformDescriptor(), OverviewDescriptor()};
}

}  // namespace alcedo::vulkan::scope_kernels

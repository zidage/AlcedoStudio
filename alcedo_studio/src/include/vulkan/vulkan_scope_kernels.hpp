//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group `scope` (src/edit/scope/vulkan_shader/scope.slang): the image kernels of the
// OpenCL scope program (scope_analyzer.cl) for the histogram and the waveform of the final display
// image (phase VK17), the Overview, RGB Parade, and Vectorscope of the Inspect cards (#1379), and
// the color probe (#1388).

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
/// The R, G, B, and sum counts of the waveform (`scope_accumulate_waveform_image`), with each
/// sample split over the columns it covers (#599).
inline constexpr std::string_view kWaveform     = "scope_accumulate_waveform";
/// The RGBA8 Overview of the Navigator card (#1379): one invocation for each output pixel.
inline constexpr std::string_view kOverview     = "scope_overview";
/// The R, G, B waveforms of the RGB Parade card (#1379), side by side in one count image.
inline constexpr std::string_view kParade       = "scope_accumulate_parade";
/// The Cb, Cr density of the Vectorscope card (#1379).
inline constexpr std::string_view kVectorscope  = "scope_accumulate_vectorscope";
/// The 3 x 3 mean around each point of the color probe (#1388): one invocation for each point.
inline constexpr std::string_view kProbe          = "scope_probe";
/// Workgroup of the probe kernel: 16 x 1 x 1.
inline constexpr uint32_t         kProbeGroupSize = 16;
/// The most points of one probe dispatch.
inline constexpr uint32_t         kProbeMaxPoints = 5;
/// The host copy of the color probe (#1388): 16-bit R, G, B codes of every pixel, one invocation
/// for each pixel (workgroup kGroupSize x kGroupSize).
inline constexpr std::string_view kProbeImage     = "scope_probe_image";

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

/// Push constants of the waveform: four counts per cell, `pitch_cells` cells for each row. A
/// count is a coverage weight in units of 1 / `columns` of a frame column: each plot column gets
/// `width` units for each sampled row.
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

/// Push constants of the RGB Parade: the waveform cells, `3 * channel_columns` cells for each
/// row; channel c uses the columns [c * channel_columns, (c + 1) * channel_columns). Counts are
/// coverage weights in units of 1 / `channel_columns` of a frame column, as the waveform's.
struct ParadePushConstants {
  VkDeviceAddress counts          = 0;
  uint32_t        width           = 0;
  uint32_t        height          = 0;
  uint32_t        sample_step     = 1;
  uint32_t        channel_columns = 0;
  uint32_t        rows            = 0;
};
static_assert(sizeof(ParadePushConstants) == 32);

/// Push constants of the Vectorscope: `size` x `size` uint counts at `counts`, row-major, with
/// the luma weights of the display primaries.
struct VectorscopePushConstants {
  VkDeviceAddress counts      = 0;
  uint32_t        width       = 0;
  uint32_t        height      = 0;
  uint32_t        sample_step = 1;
  uint32_t        size        = 0;
  float           luma_red    = 0.0f;
  float           luma_blue   = 0.0f;
};
static_assert(sizeof(VectorscopePushConstants) == 32);

/// Push constants of the probe: `count` pixels (x, y) in `points`; the kernel writes one float4
/// per point at `values` (mean R, G, B, and the count of texels read).
struct ProbePushConstants {
  VkDeviceAddress                           values   = 0;
  uint32_t                                  width    = 0;
  uint32_t                                  height   = 0;
  uint32_t                                  count    = 0;
  uint32_t                                  reserved = 0;
  std::array<uint32_t, 2 * kProbeMaxPoints> points{};
};
static_assert(sizeof(ProbePushConstants) == 64);

/// Push constants of the probe host copy: a uint2 per pixel at `codes` (R | G << 16, then B).
struct ProbeImagePushConstants {
  VkDeviceAddress codes  = 0;
  uint32_t        width  = 0;
  uint32_t        height = 0;
};
static_assert(sizeof(ProbeImagePushConstants) == 16);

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

[[nodiscard]] inline auto ParadeDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ParadePushConstants>(kParade);
}

[[nodiscard]] inline auto VectorscopeDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<VectorscopePushConstants>(kVectorscope);
}

[[nodiscard]] inline auto ProbeDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ProbePushConstants>(kProbe);
}

[[nodiscard]] inline auto ProbeImageDescriptor() -> VulkanKernelDescriptor {
  return Descriptor<ProbeImagePushConstants>(kProbeImage);
}

/// The descriptors of the seven kernels of the group, for the kernel catalog.
[[nodiscard]] inline auto AllDescriptors() -> std::array<VulkanKernelDescriptor, 7> {
  return {HistogramDescriptor(),   WaveformDescriptor(), OverviewDescriptor(),  ParadeDescriptor(),
          VectorscopeDescriptor(), ProbeDescriptor(),    ProbeImageDescriptor()};
}

}  // namespace alcedo::vulkan::scope_kernels

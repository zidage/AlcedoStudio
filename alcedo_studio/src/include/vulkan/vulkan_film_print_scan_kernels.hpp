//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The kernel group `film_print_scan` (src/edit/runtime/vulkan/shader/film_print_scan.slang): FP6 of
// print material Negative Scan (film_print_scan.cl of the OpenCL DRT program) and the two passes of
// its prescan (film_print.cl), phase VK14.

#pragma once

#include <volk.h>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "vulkan/vulkan_compute_pipeline_cache.hpp"

namespace alcedo::vulkan::film_print_scan_kernels {

inline constexpr std::string_view kPrescanRows        = "film_print_scan_prescan_rows";
inline constexpr std::string_view kPrescanColumns     = "film_print_scan_prescan_columns";
inline constexpr std::string_view kDisplay            = "film_print_scan_display";
inline constexpr std::string_view kDisplayGrain       = "film_print_scan_display_grain";

/// Workgroup 16 x 16 x 1 of every kernel but the horizontal prescan.
inline constexpr uint32_t         kGroupSize          = 16;
/// Lanes of one workgroup of the horizontal prescan: one window (FILM_PRESCAN_LANES).
inline constexpr uint32_t         kPrescanLanes       = 32;
/// Rows of the tile of a workgroup of `film_print_scan_display_grain`.
inline constexpr uint32_t         kGrainTileRows      = 32;
/// The RGBA32F storage image of a cached scene; a dummy when the scene is a buffer.
inline constexpr uint32_t         kSceneBinding       = 0;
/// The RGBA32F storage image of the display output; a dummy when the output is a buffer.
inline constexpr uint32_t         kDestinationBinding = 1;
/// The RGBA32F canonical prescan that `film_print_scan_prescan_columns` writes.
inline constexpr uint32_t         kPrescanBinding     = 2;
/// Bytes of the terms (`FilmKernelNegativeScan`) before the DRT block in the scan value buffer.
inline constexpr uint32_t         kScanTermsBytes     = 48;

struct PrescanRowsPushConstants {
  VkDeviceAddress amounts  = 0;
  VkDeviceAddress table    = 0;  ///< The scanner table
  VkDeviceAddress windows  = 0;  ///< int32 windows of `film_negative_scan::PrescanPlanOf`
  VkDeviceAddress middle   = 0;
  VkDeviceAddress params   = 0;  ///< FilmKernelParams
  int32_t         width    = 0;
  int32_t         height   = 0;
  int32_t         columns  = 0;
  int32_t         reserved = 0;
};
static_assert(sizeof(PrescanRowsPushConstants) == 56);

struct PrescanColumnsPushConstants {
  VkDeviceAddress middle   = 0;
  VkDeviceAddress windows  = 0;
  int32_t         columns  = 0;
  int32_t         height   = 0;
  int32_t         rows     = 0;
  int32_t         reserved = 0;
};
static_assert(sizeof(PrescanColumnsPushConstants) == 32);

/// `film_print_scan_display` and `film_print_scan_display_grain`.
struct DisplayPushConstants {
  VkDeviceAddress amounts       = 0;
  VkDeviceAddress scene         = 0;  ///< RGBA32F row-major, or 0: the scene image (alpha)
  VkDeviceAddress destination   = 0;  ///< RGBA32F row-major, or 0: the destination image
  VkDeviceAddress table         = 0;  ///< The scanner table
  VkDeviceAddress params        = 0;  ///< FilmKernelParams
  VkDeviceAddress scan          = 0;  ///< FilmKernelNegativeScan, then the DRT block
  VkDeviceAddress grain         = 0;  ///< The grain of the negative; 0 for the kernel without it
  int32_t         width         = 0;
  int32_t         height        = 0;
  int32_t         linear_output = 0;
  int32_t         reserved      = 0;
};
static_assert(sizeof(DisplayPushConstants) == 72);

// clang-format off
[[nodiscard]] inline auto PrescanRowsDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kPrescanRows), {}, sizeof(PrescanRowsPushConstants), {}};
}
[[nodiscard]] inline auto PrescanColumnsDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kPrescanColumns), {{kPrescanBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(PrescanColumnsPushConstants), {}};
}
[[nodiscard]] inline auto DisplayDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kDisplay),
          {{kSceneBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
           {kDestinationBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(DisplayPushConstants), {}};
}
[[nodiscard]] inline auto DisplayGrainDescriptor() -> VulkanKernelDescriptor {
  return {std::string(kDisplayGrain),
          {{kSceneBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE},
           {kDestinationBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}},
          sizeof(DisplayPushConstants), {}};
}
// clang-format on

/// The descriptors of the 4 kernels of the group, for the kernel catalog.
[[nodiscard]] inline auto AllDescriptors() -> std::array<VulkanKernelDescriptor, 4> {
  return {PrescanRowsDescriptor(), PrescanColumnsDescriptor(), DisplayDescriptor(),
          DisplayGrainDescriptor()};
}

}  // namespace alcedo::vulkan::film_print_scan_kernels

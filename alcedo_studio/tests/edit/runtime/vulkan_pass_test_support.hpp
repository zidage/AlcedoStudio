//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// Support of the Vulkan pass tests: the download of a render result, the checks of one Vulkan
// result (finite values, a value range), and the comparison of a Vulkan result with a host
// evaluation of the same equations. The Vulkan tests compare with no other GPU backend (#1411).

#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "edit/graph/graph_ids.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/vulkan/vulkan_render_device.hpp"

namespace alcedo::vulkan_pass_test {

/// The RGBA32F values of the image @p id of @p device after the render.
inline auto DownloadImage(VulkanRenderDevice& device, const GraphValueId& id)
    -> std::vector<float> {
  auto* lease = device.Workspace().Images().Find(id);
  if (lease == nullptr || lease->Empty()) {
    ADD_FAILURE() << "the render has no image " << id.producer.Value();
    return {};
  }
  const auto&        texture = lease->Texture();
  std::vector<float> values(static_cast<std::size_t>(texture.Width()) * texture.Height() * 4);
  device.Workspace().Device().DownloadTexture2D(
      texture, std::as_writable_bytes(std::span<float>(values)), device.CommandContext());
  return values;
}

/// The RGBA32F values of the scene location @p binding of @p device after the render: a cached
/// image, or a buffer of the scene work.
inline auto DownloadScene(VulkanRenderDevice& device, const FrameSceneBinding& binding)
    -> std::vector<float> {
  if (!binding.IsWorkImage()) {
    return DownloadImage(device, binding.graph_id);
  }
  auto&              member = device.Workspace().SceneWork().Member(binding.member);
  std::vector<float> values(static_cast<std::size_t>(member.Width()) * member.Height() * 4);
  device.Workspace().Device().DownloadBufferRange(
      member.Storage(), 0, std::as_writable_bytes(std::span<float>(values)),
      device.CommandContext());
  return values;
}

/// Expects @p values not empty and each value finite (no NaN, no infinity).
inline void ExpectFinite(const std::string& label, std::span<const float> values) {
  ASSERT_FALSE(values.empty()) << label;
  std::size_t not_finite = 0;
  std::size_t first      = 0;
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (!std::isfinite(values[i])) {
      if (not_finite == 0) {
        first = i;
      }
      ++not_finite;
    }
  }
  EXPECT_EQ(not_finite, 0U) << label << ": " << not_finite << " of " << values.size()
                            << " values are not finite, the first at index " << first << " ("
                            << values[first] << ")";
}

/// Expects each value of @p values in [@p low, @p high].
inline void ExpectInRange(const std::string& label, std::span<const float> values, float low,
                          float high) {
  ASSERT_FALSE(values.empty()) << label;
  std::size_t outside = 0;
  std::size_t first   = 0;
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (!(values[i] >= low && values[i] <= high)) {
      if (outside == 0) {
        first = i;
      }
      ++outside;
    }
  }
  EXPECT_EQ(outside, 0U) << label << ": " << outside << " of " << values.size()
                         << " values are outside [" << low << ", " << high
                         << "], the first at index " << first << " (" << values[first] << ")";
}

/// Expects an RGBA32F image of @p width x @p height texels with finite values.
inline void ExpectFiniteImage(const std::string& label, std::span<const float> values,
                              std::uint32_t width, std::uint32_t height) {
  ASSERT_EQ(values.size(), static_cast<std::size_t>(width) * height * 4) << label;
  ExpectFinite(label, values);
}

/// The distance bands of a texel to the nearest image edge, for the report of a difference.
inline constexpr std::array<std::uint32_t, 3> kBorderBands = {4, 16, 64};

struct Difference {
  double                     largest     = 0.0;
  std::size_t                largest_at  = 0;
  std::size_t                above       = 0;
  std::size_t                differing   = 0;
  double                     sum_squares = 0.0;
  /// Values above the tolerance with an edge distance below 4, 16, 64, and from 64.
  std::array<std::size_t, 4> above_by_band{};
};

/// The largest difference of a value: @p border for a texel whose edge distance is below
/// @p border_band, @p interior for the others.
/// @p rms above 0 also bounds the root mean square of the differences of all values.
struct Tolerance {
  double        interior    = 0.0;
  double        border      = 0.0;
  std::uint32_t border_band = 0;
  double        rms         = 0.0;
};

constexpr auto Uniform(double tolerance) -> Tolerance { return {tolerance, tolerance, 0, 0.0}; }

/// |vulkan - reference| / max(1, |reference|) for each value; NaN on one side only is above.
/// @p width of 0: no border bands, the interior tolerance for each value.
inline auto    Compare(std::span<const float> reference, std::span<const float> vulkan,
                       const Tolerance& tolerance, std::uint32_t width = 0) -> Difference {
  Difference        result;
  const std::size_t height = width == 0 ? 0 : reference.size() / 4 / width;
  for (std::size_t i = 0; i < reference.size(); ++i) {
    const double a = reference[i];
    const double b = vulkan[i];
    double       d = 0.0;
    if (std::isnan(a) || std::isnan(b)) {
      d = (std::isnan(a) && std::isnan(b)) ? 0.0 : INFINITY;
    } else if (a != b) {
      d = std::abs(b - a) / std::max(1.0, std::abs(a));
    }
    if (d > 0.0) {
      ++result.differing;
      result.sum_squares += d * d;
    }
    if (d > result.largest) {
      result.largest    = d;
      result.largest_at = i;
    }
    if (d == 0.0) {
      continue;
    }
    std::size_t edge = SIZE_MAX;
    if (width != 0) {
      const std::size_t x = (i / 4) % width;
      const std::size_t y = (i / 4) / width;
      edge                = std::min({x, y, width - 1 - x, height - 1 - y});
    }
    if (d > (edge < tolerance.border_band ? tolerance.border : tolerance.interior)) {
      ++result.above;
      std::size_t band = 0;
      while (band < kBorderBands.size() && edge >= kBorderBands[band]) {
        ++band;
      }
      ++result.above_by_band[band];
    }
  }
  return result;
}

/**
 * @brief Prints the difference of @p vulkan from @p reference and expects it in @p tolerance.
 *
 * @p reference is a result of the host or of Vulkan itself (a host evaluation of the equations, a
 * chain of Vulkan functions, a render with identity parameters); @p reference_name names it in
 * the report.
 */
inline void ExpectEqualToReference(const std::string& label, std::span<const float> reference,
                                   std::span<const float> vulkan, std::uint32_t width,
                                   const Tolerance& tolerance, const char* reference_name) {
  ASSERT_FALSE(reference.empty()) << label;
  ASSERT_EQ(reference.size(), vulkan.size()) << label;
  const auto        result = Compare(reference, vulkan, tolerance, width);
  const std::size_t texel  = result.largest_at / 4;
  const auto        rms    = std::sqrt(result.sum_squares / static_cast<double>(reference.size()));
  const std::size_t row    = width == 0 ? 1 : width;
  std::printf(
      "%s: %s against Vulkan, %zu values, %zu differ, largest %.3g at (%zu, %zu) channel %zu "
      "(%s %.9g, Vulkan %.9g), rms %.3g, %zu above %.3g (border %.3g below %u) (edge distance "
      "<4: %zu, <16: %zu, <64: %zu, >=64: %zu)\n",
      label.c_str(), reference_name, reference.size(), result.differing, result.largest,
      texel % row, texel / row, result.largest_at % 4, reference_name,
      static_cast<double>(reference[result.largest_at]),
      static_cast<double>(vulkan[result.largest_at]), rms, result.above, tolerance.interior,
      tolerance.border, tolerance.border_band, result.above_by_band[0], result.above_by_band[1],
      result.above_by_band[2], result.above_by_band[3]);
  EXPECT_EQ(result.above, 0U) << label << ": largest difference " << result.largest;
  if (tolerance.rms > 0.0) {
    EXPECT_LE(rms, tolerance.rms) << label;
  }
}

}  // namespace alcedo::vulkan_pass_test

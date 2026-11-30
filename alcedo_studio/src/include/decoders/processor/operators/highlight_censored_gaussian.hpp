//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

/**
 * @file
 * @brief The parameters and the statistics layout of the highlight reconstruction by a local
 * censored Gaussian estimate (#1275). The Vulkan kernels, the Metal kernels, and the host form of
 * the tests use these values.
 *
 * The method is the local form of the Bayesian estimate of saturated pixel values of
 *   X. Zhang and D. H. Brainard, "Estimation of saturated pixel values in digital color imaging",
 *   Journal of the Optical Society of America A 21 (12), 2004.
 * It works on white balanced R, G, B values after the demosaic, in the log domain:
 * 1. Statistics: the weighted moments (weight, 3 means, 6 second moments) of the texels that have
 *    every channel below the censoring threshold and no censored texel near them, on a grid of
 *    4 x 4 texel cells.
 * 2. A pyramid of the cell moments (2 x 2 sums) and a combination of its levels from the coarsest
 *    level down: each level adds its blurred moments to the combination of the coarser level,
 *    with the coarser level at @ref kHighlightLevelWeight. The window that results has a heavy
 *    tail, so the statistics reach the inner part of a large clipped region.
 * 3. For each texel with a censored channel: the channels one at a time, the least censored
 *    channel first, each estimated from the known channels by the conditional mean of the local
 *    Gaussian with regression coefficients that sum to 1. An estimate is at or above the observed
 *    value. A texel with every channel censored takes the local chroma moved towards neutral,
 *    scaled to the smallest value at or above every observed value.
 * The design and the measurements are in
 * docs/roadmap/alcedo_studio/edit/highlight_censored_gaussian_design.md.
 */
namespace alcedo::highlight_censored_gaussian {

/// The clip level of green: the observed white level times this margin.
inline constexpr float         kClipMargin            = 0.987F;
/// The fraction of the clip level where the censoring starts. Between this value and the clip
/// level the censoring weight of a channel rises from 0 to 1 (smoothstep).
inline constexpr float         kCensorStart           = 0.95F;
/// The side of a statistics cell in texels.
inline constexpr std::uint32_t kCellSize              = 4;
/// A texel adds to the statistics only when no texel within this distance (on both axes) has a
/// censored channel.
inline constexpr std::uint32_t kGuardDistance         = 2;
/// The weight of each coarser pyramid level against the level below it, for one texel of area:
/// the decay 0.5 for each level, divided by the area ratio 4.
inline constexpr float         kHighlightLevelWeight  = 0.125F;
/// The smallest channel value of a texel of the statistics, and the smallest value in a log.
inline constexpr float         kMinValue              = 1.0e-5F;
/// The prior of the local moments: its weight, with mean 0 (neutral chroma) and a variance of
/// @ref kPriorVariance on each channel. It decides only where the image has no statistics.
inline constexpr float         kPriorWeight           = 1.0e-6F;
inline constexpr float         kPriorVariance         = 1.0e-2F;
/// Added to each variance of the local covariance: it keeps the covariance positive definite
/// and moves the regression coefficients of two known channels towards equal weights.
inline constexpr float         kVarianceFloor         = 1.0e-3F;
/// The fraction of the local chroma (log difference from the channel mean) that a texel with
/// every channel censored keeps; 0 is neutral.
inline constexpr float         kAllCensoredChromaKeep = 0.5F;

/// The values of one statistics cell: the weight, the weighted sums of the log values of R, G,
/// B, and the weighted sums of their products RR, GG, BB, RG, RB, GB.
inline constexpr std::uint32_t kMomentCount           = 10;

/// The clip level of each channel for the white balance @p cam_mul (R, G, B, G2 gains): green at
/// @ref kClipMargin, red and blue at the margin times their gain relative to green, limited to
/// [0.25, 4].
[[nodiscard]] inline auto ClipLevels(std::span<const float, 4> cam_mul) -> std::array<float, 3> {
  const float green = std::isfinite(cam_mul[1]) && cam_mul[1] > 0.0F ? cam_mul[1] : 1.0F;
  const auto  ratio = [green](float value) {
    if (!std::isfinite(value) || value <= 0.0F) {
      return 1.0F;
    }
    return std::clamp(value / green, 0.25F, 4.0F);
  };
  return {kClipMargin * ratio(cam_mul[0]), kClipMargin, kClipMargin * ratio(cam_mul[2])};
}

/// One level of the statistics pyramid: its cells on each axis and its first cell in the
/// pyramid storage.
struct PyramidLevel {
  std::uint32_t      width      = 0;
  std::uint32_t      height     = 0;
  std::size_t        first_cell = 0;

  [[nodiscard]] auto Cells() const -> std::size_t {
    return static_cast<std::size_t>(width) * height;
  }
};

/// The levels of the statistics pyramid of a @p width x @p height region: level 0 has one cell
/// for each @ref kCellSize x @ref kCellSize texels, each next level has half the cells on each
/// axis (rounded up), and the last level has one cell. Empty for an empty region.
[[nodiscard]] inline auto PyramidLevels(std::uint32_t width, std::uint32_t height)
    -> std::vector<PyramidLevel> {
  std::vector<PyramidLevel> levels;
  if (width == 0 || height == 0) {
    return levels;
  }
  PyramidLevel level{(width + kCellSize - 1) / kCellSize, (height + kCellSize - 1) / kCellSize, 0};
  while (true) {
    levels.push_back(level);
    if (level.width == 1 && level.height == 1) {
      return levels;
    }
    const std::size_t next = level.first_cell + level.Cells();
    level                  = PyramidLevel{(level.width + 1) / 2, (level.height + 1) / 2, next};
  }
}

/// The cells of all levels of @ref PyramidLevels.
[[nodiscard]] inline auto PyramidCells(std::uint32_t width, std::uint32_t height) -> std::size_t {
  const auto levels = PyramidLevels(width, height);
  return levels.empty() ? 0 : levels.back().first_cell + levels.back().Cells();
}

/// The float values of the scratch of one reconstruction of a @p width x @p height region: the
/// moment pyramid and the combined pyramid, @ref kMomentCount values for each cell of each.
[[nodiscard]] inline auto ScratchFloats(std::uint32_t width, std::uint32_t height) -> std::size_t {
  return 2 * PyramidCells(width, height) * kMomentCount;
}

}  // namespace alcedo::highlight_censored_gaussian

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>

#include "edit/runtime/adjustment_runtime.hpp"

namespace alcedo {

/// Limit the pyramid depth for enlarged renders. Scale 128 reaches level 5 at full size.
inline constexpr int kClarityMaxBandLevel = 6;

/// Reference values of one pass of the Clarity kernels: the remap pyramids of four values share
/// the reads of the signal and the dispatches, as the four channels of an RGBA32F plane. A pass
/// whose four values no texel of the band level reads is skipped on the device.
inline constexpr int kClaritySamplesPerPass = 4;

/**
 * @brief The Fast Local Laplacian evaluation of one Clarity (#1493), from its
 *        GradeNeighborParams.
 *
 * The detail signal L (DetailSignal) has a Gaussian pyramid of the 5-tap binomial filter, levels 0
 * to `band_level + 2`, each level `(size + 1) / 2` of the one below. Clarity changes the Laplacian
 * levels `band_level` and `band_level + 1` only, weighted by `level_weights`, so the finest levels
 * and the coarsest base stay as they are. At the position t of Scale between the two levels the
 * weights are cos(pi t / 2) and sin(pi t / 2). Opposite samples three texels away on each
 * axis measure a sustained brightness change across a contour. Its squared gradient reduces
 * the gain with the same range parameter as the remap. For positive amounts, the ratio
 * of squared curvature to combined curvature and slope favors texture peaks over ramps.
 * A floor of (0.05 sigma_r)^2 on squared curvature preserves faint detail.
 *
 * For each reference g_k, let d = L - g_k and x = d^2 / (4 sigma_r^2). Positive Clarity
 * uses f_k = gain d / (1 + x)^2. The slope of L + f_k is 1 + gain (1 - 3x) / (1 + x)^3,
 * with minimum 1 - gain / 4 at x = 1. At +100 this leaves a slope of 1/16. Negative
 * Clarity uses f_k = gain d exp(-2x), with minimum slope 1 + gain at d = 0.
 *
 * The correction of a band level is the Laplacian of f_k, interpolated linearly between
 * references at the Gaussian value of L (fast local Laplacian filter of Aubry et al., 2014).
 * Outside the reference range use the nearest endpoint.
 *
 * The correction of a band level is multiplied by the midtone weight of the Gaussian value g:
 * `1 - midtone_emphasis + midtone_emphasis * exp(-(g - midtone_center)^2 / (2 * midtone_width^2))`
 * and, for the scene signal, by smoothstep(black_fade_low, black_fade_high, g).
 *
 * The reference values depend only on the parameters, so a region render uses the same values as
 * the full render.
 */
struct ClarityPyramidPlan {
  /// The finer of the two Laplacian levels that Clarity changes.
  int                  band_level       = 0;
  /// The position of Scale between level `band_level` (0) and `band_level + 1` (1).
  float                band_position    = 0.0f;
  /// The weights of the corrections of level `band_level` and `band_level + 1`.
  std::array<float, 2> level_weights{1.0f, 0.0f};
  /// Levels of each pyramid: 0 to `band_level + 2`.
  int                  level_count      = 3;
  /// The normalized amount times 3.75 when positive, unchanged when negative.
  float                gain             = 0.0f;
  /// Range scale of the remap and contour protection in signal units.
  float                sigma_r          = 1.0f;
  float                gamma_first      = 0.0f;
  float                gamma_step       = 1.0f;
  /// A multiple of kClaritySamplesPerPass.
  int                  sample_count     = 4;
  /// 0 to 1.
  float                midtone_emphasis = 1.0f;
  float                midtone_center   = 0.0f;
  float                midtone_width    = 1.0f;
  /// The scene signal fades the correction out between these values of g; the display signal has
  /// no fade.
  bool                 black_fade       = false;
  float                black_fade_low   = 0.0f;
  float                black_fade_high  = 0.0f;
  bool                 scene            = false;
  /// Render pixels around an output pixel that the evaluation reads: 2^(band_level + 4).
  std::uint32_t        support          = 16;
  /// The origin of a region render, in render pixels of the full render, must be a multiple of
  /// this value, so that the pyramid levels of the region fall on those of the full render:
  /// 2^(band_level + 2).
  std::uint32_t        alignment        = 4;
};

/**
 * @brief The evaluation plan of the Clarity in @p params.
 *
 * Reads amount (the gain, -1 to 1), sigma_x (Scale in render pixels), midtone_emphasis and
 * edge_protection (0 to 1), and signal. Scale s selects the continuous level
 * log2(s / 4) for a texture period of s pixels; it is clamped to 0 to
 * kClarityMaxBandLevel.
 *
 * @throws std::invalid_argument When @p params is not Clarity, or when sigma_x is not positive and
 *         finite.
 */
[[nodiscard]] auto MakeClarityPyramidPlan(const GradeNeighborParams& params) -> ClarityPyramidPlan;

/// The extent of pyramid level @p level of an image of @p extent pixels along one axis.
[[nodiscard]] auto ClarityLevelExtent(std::uint32_t extent, int level) -> std::uint32_t;

}  // namespace alcedo

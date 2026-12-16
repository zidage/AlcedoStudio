//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>

#include "edit/runtime/adjustment_runtime.hpp"

namespace alcedo {

/// The deepest level of the Clarity pyramids. The band starts at most 5 levels below it.
inline constexpr int kClarityMaxLevel   = 14;
/// Whole Laplacian levels of the band. A band that starts between two levels has five levels, the
/// first and the last with a partial weight.
inline constexpr int kClarityBandLevels = 4;
/// Levels below the band whose edge part joins the correction (the edge snap).
inline constexpr int kClaritySnapLevels = 3;

/**
 * @brief The countershading evaluation of one Clarity (#1530), from its GradeNeighborParams.
 *
 * The detail signal L (DetailSignal) has a Gaussian pyramid G of the 5-tap binomial filter, each
 * level `(size + 1) / 2` of the one below, and the Laplacian levels B_l = G_l - expand(G_{l+1}).
 * Clarity raises the light-and-shadow structure of the band, levels `band_start` to
 * `band_start + 4`, with one smooth gain map, and leaves fine texture as it is (Trentacoste et
 * al., Eurographics 2012; Li, Sharan, Adelson, SIGGRAPH 2005).
 *
 * - Band. B_l takes `band_weights[l]`: 1 inside the band, the fractional parts at its two ends. S
 *   is the collapse of the weighted band levels at level `band_low`.
 * - Activity. A is the sum over the band of `band_weights[l] * down(|B_l|)` (pooled one level,
 *   at level l + 1), collapsed to `gain_level`, then blurred by the 5 x 5 binomial filter.
 * - Gain map, at `gain_level`: g = gain_scale * tanh(gain_rate * A) / A, so g is
 *   gain_scale * gain_rate (the amount times 1.5, or times 1 when negative) where A is small, and
 *   the correction g * A saturates at gain_scale (the amount times the bound) where A is large. It
 *   is multiplied by the midtone weight
 *   `1 - midtone_emphasis + midtone_emphasis * exp(-(G - midtone_center)^2 / (2 midtone_width^2))`
 *   and, for the scene signal, by smoothstep(black_fade_low, black_fade_high, G).
 * - Edge snap. Level l below the band adds `snap_weights[l]` times the part of B_l above
 *   `snap_ratio` times its local texture level T_l (soft threshold). T_l is the square of the
 *   mean of sqrt|B_l|, pooled three levels down and expanded back. A sparse edge passes; uniform
 *   texture and noise stay below the threshold. Negative Clarity has no edge snap, so it softens
 *   the band and keeps the edges.
 * - Correction. C at `band_low` is expand(g) * (expand(S) + the terms of `band_low`); each level
 *   below is expand(C) + expand(g) * its terms, and the change of a pixel is C at level 0.
 *
 * The plan depends only on the parameters, so a region render uses the same levels and weights as
 * the full render.
 */
struct ClarityPyramidPlan {
  /// The continuous first level of the band: log2(sigma_x / 4), 0 to kClarityMaxLevel - 5.
  float                                   band_start    = 0.0f;
  /// floor(band_start): the level of the band sum and of the first correction.
  int                                     band_low      = 0;
  /// The highest level with a band weight.
  int                                     band_high     = 3;
  /// The level of the activity and the gain map: `band_low + 1`.
  int                                     gain_level    = 1;
  /// The deepest level of the Gaussian pyramid: `band_high + 1`.
  int                                     deepest_level = 4;
  /// The lowest level with a snap weight, or `band_low + 1` when no level has one.
  int                                     snap_low      = 1;
  std::array<float, kClarityMaxLevel + 1> band_weights{};
  std::array<float, kClarityMaxLevel + 1> snap_weights{};
  /// The amount times the bound, in signal units: the largest correction, with its sign.
  float                                   gain_scale       = 0.0f;
  /// The gain of weak structure over gain_scale: 1.5 / bound (positive), 1 / bound (negative).
  float                                   gain_rate        = 0.0f;
  /// The bound of the correction in stops (Edge Protection).
  float                                   bound_stops      = 0.2f;
  /// The threshold of the edge snap in units of the local texture level.
  float                                   snap_ratio       = 3.0f;
  /// 0 to 1.
  float                                   midtone_emphasis = 1.0f;
  float                                   midtone_center   = 0.0f;
  float                                   midtone_width    = 1.0f;
  /// The scene signal fades the gain out between these values of G; the display signal has no
  /// fade.
  bool                                    black_fade       = false;
  float                                   black_fade_low   = 0.0f;
  float                                   black_fade_high  = 0.0f;
  bool                                    scene            = false;
  /// Render pixels around an output pixel that the evaluation reads.
  std::uint32_t                           support          = 16;
  /// The origin of a region render, in render pixels of the full render, must be a multiple of
  /// this value, so that the pyramid levels of the region fall on those of the full render:
  /// 2^deepest_level.
  std::uint32_t                           alignment        = 16;
};

/**
 * @brief The evaluation plan of the Clarity in @p params.
 *
 * Reads amount (-1 to 1), sigma_x (the period of the first band level in render pixels,
 * ClarityBandPeriod), midtone_emphasis and edge_protection (0 to 1), and signal. The first band
 * level is log2(sigma_x / 4), clamped to 0 to kClarityMaxLevel - 5. Edge protection p gives the
 * bound 0.8 * 2^(-10 p / 3) stops: 0.8 at 0, 0.2 at the default 60, and 0.079 at 100.
 *
 * @throws std::invalid_argument When @p params is not Clarity, or when sigma_x is not positive and
 *         finite.
 */
[[nodiscard]] auto MakeClarityPyramidPlan(const GradeNeighborParams& params) -> ClarityPyramidPlan;

/**
 * @brief The period of the first band level in render pixels, for Clarity @p scale (0 to 100) and
 *        a frame whose long edge has @p long_edge render pixels.
 *
 * Scale 50 puts the first band level at a period of 1/64 of the long edge, so the band reaches
 * 1/8 of it; each 25 of Scale is one octave. The band follows the frame, so a render at another
 * size (a preview, an export) gives the same profile relative to the image.
 */
[[nodiscard]] auto ClarityBandPeriod(float scale, float long_edge) -> float;

/// The extent of pyramid level @p level of an image of @p extent pixels along one axis.
[[nodiscard]] auto ClarityLevelExtent(std::uint32_t extent, int level) -> std::uint32_t;

}  // namespace alcedo

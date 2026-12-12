//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>

#include "edit/runtime/adjustment_runtime.hpp"

namespace alcedo {

/// The deepest Laplacian band of Clarity: level 6 holds relief of about 37 to 74 render pixels,
/// which a Scale of 128 source pixels reaches at full size (#1493).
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
 * weights are min(1, 2 (1 - t)) and min(1, 2 t): a level has the full gain from the middle of its
 * octave to the middle of the next one, and the weights change continuously with Scale.
 *
 * At each of `sample_count` reference values g_k = `gamma_first + k * gamma_step`, the remap
 * correction f_k(L) = gain * (L - g_k) * exp(-(L - g_k)^2 / (2 * sigma_r^2)) gets a Gaussian
 * pyramid. The correction of a band level at a pixel is the Laplacian of f_k, interpolated
 * linearly in g_k at the Gaussian pyramid value of L at that level (the fast local Laplacian
 * filter of Aubry et al., 2014). The values below the first and above the last reference value
 * take the first and the last. A difference far beyond sigma_r gets no correction, so strong
 * boundaries keep their shape (edge protection). The slope of the remap L + f_k(L) is at least
 * 1 - 2 e^(-3/2) gain for a positive gain and 1 + gain at a difference of 0 for a negative one, so
 * with the gain from -1 to 1.5 the remap is monotonic and an edge is never reversed.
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
  /// The amount times 1.5 when positive: -1 to 1.5.
  float                gain             = 0.0f;
  /// The difference of L at which the remap correction is largest, in signal units.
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
 * log4(3 s^2 + 1) - 1, whose band ends at a Gaussian sigma of s; it is clamped to 0 to
 * kClarityMaxBandLevel.
 *
 * @throws std::invalid_argument When @p params is not Clarity, or when sigma_x is not positive and
 *         finite.
 */
[[nodiscard]] auto MakeClarityPyramidPlan(const GradeNeighborParams& params) -> ClarityPyramidPlan;

/// The extent of pyramid level @p level of an image of @p extent pixels along one axis.
[[nodiscard]] auto ClarityLevelExtent(std::uint32_t extent, int level) -> std::uint32_t;

}  // namespace alcedo

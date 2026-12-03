//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <array>

#include "edit/graph/drt_node_model.hpp"
#include "edit/operators/utils/color_utils.hpp"

// ALDRT, the Alcedo display transform (aldrt_display_transform_plan.md, phase AL1). The stages are
// those of the design of the ALDRT lab (docs/design.md, aldrt/transform.py at the revision of
// aldrt_constants.hpp): reach, brilliance and tone, purity in the density domain, hue flow, display
// gamut and peak. Each stage is a closed form for one pixel.

namespace alcedo::aldrt {

/// Scene value of mid grey.
inline constexpr double kMidGreyIn          = 0.18;
/// Power of the brilliance norm (power mean in the norm basis).
inline constexpr int    kNormPower          = 16;
/// Power of the smooth minimum of the dye coupling.
inline constexpr int    kSmoothMinPower     = 8;
/// Power of the norm of the display distances of the gamut stage and the peak limiter.
inline constexpr int    kDistancePower      = 64;
/// Power of the display gamut cap.
inline constexpr int    kGamutPower         = 16;
/// Power of the cap of the peak limiter.
inline constexpr int    kLimiterPower       = 4;
/// Power of the reach cap.
inline constexpr int    kReachPower         = 32;
/// Lowest ratio of a channel to the largest channel after the reach.
inline constexpr double kReachFloor         = 0.005;
/// Largest shift of the hue flow field, in radians (180 degrees).
inline constexpr double kHueFlowGain        = 3.14159265358979323846;
/// Log-ratio radius below which the hue flow fades out.
inline constexpr double kHueFlowFade        = 0.15;
/// Zeros of the hue flow field in degrees from the yellow axis toward green: attractor yellow,
/// repeller, attractor cyan-blue, repeller.
inline constexpr std::array<double, 4> kHueFlowZerosDegrees = {0.0, 70.0, 138.0, 222.0};
/// Lower bound of a divisor of the stages.
inline constexpr double kEpsilon            = 1e-10;

/// Reference white of an SDR encoding, in nits.
inline constexpr double kSdrReferenceWhiteNits = 100.0;
/// Reference white of ST 2084 and HLG, in nits (ITU-R BT.2408).
inline constexpr double kHdrReferenceWhiteNits = 203.0;
/// Peak of the HLG reference display, in nits: display light 1.0 of the HLG encoding.
inline constexpr double kHlgReferencePeakNits  = ColorUtils::kHlgReferenceDisplayPeakNits;

/**
 * @brief Resolve the values of ALDRT that are equal for all pixels.
 *
 * The headroom follows the EOTF (plan section 2.4): 1 for an SDR EOTF, `max(1, peak / 203)` for
 * ST 2084 and HLG, `peak / 100` for Linear.
 *
 * @param params         The 7 values of the document (validated by `DrtParamsModel`).
 * @param encoding_space The display primaries: Rec.709, P3-D65, or Rec.2020.
 * @param eotf           The EOTF of the display encoding.
 * @param peak_luminance The display peak in nits. Read only for ST 2084, HLG, and Linear.
 * @throws std::runtime_error for a space other than the three display spaces, a non-finite or
 *         non-positive peak, or a headroom at or below `mid_grey_out`.
 */
[[nodiscard]] auto ResolveRuntime(const alcedo::AldrtParams& params,
                                  ColorUtils::ColorSpace encoding_space, ColorUtils::EOTF eotf,
                                  float peak_luminance) -> ColorUtils::AldrtParams;

/**
 * @brief The display-linear scale of the encoding stage: cd/m^2 of display light 1.0 for ST 2084,
 *        the part of the 1000-nit HLG reference peak for HLG, and 1 for the other EOTFs.
 */
[[nodiscard]] auto DisplayLinearScale(ColorUtils::EOTF eotf) -> float;

/**
 * @brief The host reference of ALDRT for one pixel, in double precision.
 *
 * It is the single source of the stage math for the tests and for the neutral response; the
 * Vulkan kernel (aldrt_display.slangh) is an algebraic rewrite of it.
 *
 * @param runtime The resolved runtime.
 * @param ap1     Scene-linear AP1, mid grey 0.18.
 * @return Display-linear RGB in the display primaries, 1.0 = reference white, in [0, headroom].
 */
[[nodiscard]] auto RenderPixel(const ColorUtils::AldrtParams& runtime,
                               const std::array<double, 3>&    ap1) -> std::array<double, 3>;

/**
 * @brief The display output of an AP1 neutral of value @p scene: the tone curve
 *        `N' = a u / (u + b)` with `u = (scene / 0.18)^g`. 0 for a scene value at or below 0.
 */
[[nodiscard]] auto NeutralResponse(const ColorUtils::AldrtParams& runtime, double scene) -> double;

/**
 * @brief The scene value of an AP1 neutral that renders to display light @p display, the closed
 *        form inverse of @ref NeutralResponse. @p display must be in [0, headroom).
 */
[[nodiscard]] auto InverseNeutralResponse(const ColorUtils::AldrtParams& runtime, double display)
    -> double;

}  // namespace alcedo::aldrt

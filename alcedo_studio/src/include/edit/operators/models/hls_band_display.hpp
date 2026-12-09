//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>

#include "edit/operators/models/hls_model.hpp"

namespace alcedo {

/**
 * @file
 * @brief Display colors of the Selective Color (HLS) panel (EY4, #1460).
 *
 * The HLS kernel (`ApplyHls`, `primary_grade.slang`) measures hue on ACEScc AP1 values. The panel
 * shows Rec.709 colors. A "display hue" is the hue of the encoded sRGB color
 * hsl(display hue, @ref kHlsDisplaySaturation, @ref kHlsDisplayLightness) (Rec.709 primaries,
 * D65). Its kernel hue is the hue that the kernel measures for that color after the conversion to
 * ACEScc AP1 (linear Rec.709 to AP1 with the Bradford D65 to D60 adaptation, then ACEScc). The
 * mapping is monotonic, so each kernel hue has one display hue. Every color that the panel shows
 * comes from these functions: the swatch of a band, the hue map, and the slider rails.
 */

/// HSL saturation of the display colors of the panel.
inline constexpr float kHlsDisplaySaturation = 0.6f;
/// HSL lightness of the display colors of the panel.
inline constexpr float kHlsDisplayLightness  = 0.5f;

/// Red, green, and blue of one color.
using HlsRgb                                 = std::array<float, 3>;

/**
 * @brief ACEScc AP1 values of the display color of @p display_hue degrees (any value; it wraps).
 */
[[nodiscard]] auto HlsDisplayHueToAcescc(float display_hue) -> HlsRgb;

/**
 * @brief Encoded sRGB (Rec.709 primaries, D65) of an ACEScc AP1 color, each channel clipped to
 * [0, 1] before the encode.
 */
[[nodiscard]] auto HlsAcesccToDisplay(const HlsRgb& acescc_ap1) -> HlsRgb;

/**
 * @brief Encoded sRGB of the display color of @p display_hue degrees.
 */
[[nodiscard]] auto HlsDisplayColor(float display_hue) -> HlsRgb;

/**
 * @brief Kernel hue in [0, 360) of the display color of @p display_hue degrees.
 */
[[nodiscard]] auto HlsKernelHueOfDisplayHue(float display_hue) -> float;

/**
 * @brief Display hue in [0, 360) whose kernel hue is @p kernel_hue degrees (any value; it wraps).
 *
 * The inverse of @ref HlsKernelHueOfDisplayHue within 0.01 degree.
 */
[[nodiscard]] auto HlsDisplayHueOfKernelHue(float kernel_hue) -> float;

/**
 * @brief Hue of an encoded sRGB color in [0, 360), or a negative value for a gray color.
 */
[[nodiscard]] auto HlsHueOfDisplayColor(const HlsRgb& srgb) -> float;

/**
 * @brief The HLS adjustment of the kernel on one ACEScc AP1 color.
 *
 * The same formula as `ApplyHls` of `primary_grade.slang`: the band shares of the hexcone hue
 * (@ref HlsBandShares with the formula of @p payload), the sum of the adjustments times their
 * shares, then the YIQ rotation and scale and the lightness lift. The panel uses it to show the
 * result of the adjustments of @p payload (`hue_bins`, `hls_adj_table`, `h_range_table`,
 * `band_formula`); the render runs the kernel.
 */
[[nodiscard]] auto ApplyHlsToAcescc(const HlsRgb& acescc_ap1, const HlsPayload& payload) -> HlsRgb;

}  // namespace alcedo

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>

// Qt-free HLS panel scale and hue equations. The editor parameter catalog and the QML HLS model
// read the same values. The band centers and widths are the values of the HLS Model
// (`HlsPanelBands`, hls_model.hpp).
namespace alcedo::ui::hls {

/// Number of bands that the panel shows: every band of the HLS Model.
constexpr int                  kBandCount             = 8;
constexpr float                kFixedTargetLightness  = 0.5f;
constexpr float                kFixedTargetSaturation = 0.5f;
constexpr float                kFixedLightnessRange   = 1.0f;
constexpr float                kFixedSaturationRange  = 1.0f;
constexpr float                kMaxHueShiftDegrees    = 30.0f;
constexpr float                kAdjUiMin              = -100.0f;
constexpr float                kAdjUiMax              = 100.0f;
constexpr float                kAdjUiToParamScale     = 1000.0f;
/// Hue Smoothness slider range in degrees: the hue range of one bin.
constexpr float                kHueRangeUiMin         = 1.0f;
constexpr float                kHueRangeUiMax         = 180.0f;
/// Display hue at the left end of the hue map: the map runs from 330 degrees to 330 degrees, so
/// the Red band is not cut at the ends.
constexpr float                kHueMapStartDisplayHue = 330.0f;

using HlsProfileArray                                 = std::array<float, kBandCount>;

inline auto MakeFilledArray(float value) -> HlsProfileArray {
  HlsProfileArray out{};
  out.fill(value);
  return out;
}

auto WrapHueDegrees(float hue) -> float;
auto HueDistanceDegrees(float a, float b) -> float;
/// Display hue at the position @p position in [0, 1] of the hue map.
auto HueMapDisplayHue(float position) -> float;
/// Position in [0, 1) of the display hue @p display_hue on the hue map.
auto HueMapPosition(float display_hue) -> float;

}  // namespace alcedo::ui::hls

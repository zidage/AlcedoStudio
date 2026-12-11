//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/editor_support/modules/hls_math.hpp"

#include <algorithm>
#include <cmath>

namespace alcedo::ui::hls {

auto WrapHueDegrees(float hue) -> float {
  hue = std::fmod(hue, 360.0f);
  if (hue < 0.0f) {
    hue += 360.0f;
  }
  return hue;
}

auto HueDistanceDegrees(float a, float b) -> float {
  const float diff = std::abs(WrapHueDegrees(a) - WrapHueDegrees(b));
  return std::min(diff, 360.0f - diff);
}

auto HueMapDisplayHue(float position) -> float {
  return WrapHueDegrees(kHueMapStartDisplayHue + 360.0f * position);
}

auto HueMapPosition(float display_hue) -> float {
  return WrapHueDegrees(display_hue - kHueMapStartDisplayHue) / 360.0f;
}

}  // namespace alcedo::ui::hls

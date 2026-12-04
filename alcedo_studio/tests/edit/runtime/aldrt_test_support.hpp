//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

// Inputs of the ALDRT tests (aldrt_runtime_test.cpp, vulkan_drt_test.cpp): the two displays of the
// plan, the exposure, hue, and purity sweeps of linear AP1, and the BT.2020 colours.

#include <array>
#include <cmath>
#include <vector>

#include "edit/graph/drt_node_model.hpp"
#include "edit/operators/utils/color_utils.hpp"
#include "edit/runtime/drt/aldrt_constants.hpp"

namespace alcedo::aldrt_test {

struct Display {
  const char*            name;
  DrtColorSpace          drt_space;
  DrtEotf                drt_eotf;
  ColorUtils::ColorSpace space;
  ColorUtils::EOTF       eotf;
  float                  peak;
  /// Y of the display primaries: the luminance weights of display-linear RGB.
  std::array<double, 3>  luminance;
};

/// SDR Rec.709 sRGB and Rec.2020 ST 2084 at 1000 nits (plan, phase AL1).
inline const std::array<Display, 2> kDisplays = {{
    {"Rec.709 sRGB", DrtColorSpace::Rec709, DrtEotf::SrgbPiecewise, ColorUtils::ColorSpace::REC709,
     ColorUtils::EOTF::SRGB_PIECEWISE, 100.0f, {0.2126729, 0.7151522, 0.0721750}},
    {"Rec.2020 ST 2084 1000 nits", DrtColorSpace::Rec2020, DrtEotf::St2084,
     ColorUtils::ColorSpace::REC2020, ColorUtils::EOTF::ST2084, 1000.0f,
     {0.2627002, 0.6779981, 0.0593017}},
}};

inline auto Luminance(const Display& display, const std::array<double, 3>& rgb) -> double {
  return display.luminance[0] * rgb[0] + display.luminance[1] * rgb[1] +
         display.luminance[2] * rgb[2];
}

using Mat3 = std::array<double, 9>;

inline auto Inverse(const Mat3& m) -> Mat3 {
  const double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) +
                     m[2] * (m[3] * m[7] - m[4] * m[6]);
  return {(m[4] * m[8] - m[5] * m[7]) / det, (m[2] * m[7] - m[1] * m[8]) / det,
          (m[1] * m[5] - m[2] * m[4]) / det, (m[5] * m[6] - m[3] * m[8]) / det,
          (m[0] * m[8] - m[2] * m[6]) / det, (m[2] * m[3] - m[0] * m[5]) / det,
          (m[3] * m[7] - m[4] * m[6]) / det, (m[1] * m[6] - m[0] * m[7]) / det,
          (m[0] * m[4] - m[1] * m[3]) / det};
}

inline auto Multiply(const Mat3& a, const Mat3& b) -> Mat3 {
  Mat3 out{};
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      out[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
    }
  }
  return out;
}

/// The BT.2020 primaries and secondaries mixed with white at the purities 0.25, 0.5, 0.75, and 1,
/// and white, in linear AP1 with the luminance 1 of the white.
inline auto Bt2020ColoursInAp1() -> std::vector<std::array<double, 3>> {
  const Mat3 bt2020_to_ap1 = Multiply(Inverse(aldrt::kAp1ToRender), Inverse(aldrt::kRenderToBt2020));
  const std::array<std::array<double, 3>, 6> hues = {{
      {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 1, 1}, {1, 0, 1}, {1, 1, 0}}};
  std::vector<std::array<double, 3>> colours = {{1.0, 1.0, 1.0}};
  for (const auto& hue : hues) {
    for (const double purity : {0.25, 0.5, 0.75, 1.0}) {
      std::array<double, 3> bt2020{};
      for (int i = 0; i < 3; ++i) {
        bt2020[i] = 1.0 - purity + purity * hue[i];
      }
      std::array<double, 3> ap1{};
      for (int r = 0; r < 3; ++r) {
        ap1[r] = bt2020_to_ap1[r * 3] * bt2020[0] + bt2020_to_ap1[r * 3 + 1] * bt2020[1] +
                 bt2020_to_ap1[r * 3 + 2] * bt2020[2];
      }
      colours.push_back(ap1);
    }
  }
  return colours;
}

/// Linear AP1 at the exposure @p stop (mid grey 0.18 at 0), the hue @p hue (radians), and the
/// chroma @p chroma: above 1 a channel is negative, a colour outside the AP1 gamut.
inline auto Ap1Colour(double stop, double hue, double chroma) -> std::array<double, 3> {
  const double level = 0.18 * std::exp2(stop);
  constexpr double kThird = 2.0943951023931957;
  return {level * (1.0 + chroma * std::cos(hue)), level * (1.0 + chroma * std::cos(hue - kThird)),
          level * (1.0 + chroma * std::cos(hue + kThird))};
}

/// The exposure, hue, and purity sweeps: 20 stops, 36 hues, chroma 0 to beyond the AP1 gamut.
inline auto Ap1Sweep() -> std::vector<std::array<double, 3>> {
  std::vector<std::array<double, 3>> pixels;
  for (double stop = -12.0; stop <= 8.0; stop += 0.5) {
    for (int hue = 0; hue < 36; ++hue) {
      for (const double chroma : {0.0, 0.1, 0.25, 0.5, 0.9, 1.2, 1.6, 2.5}) {
        pixels.push_back(Ap1Colour(stop, 0.17453292519943295 * hue, chroma));
      }
    }
  }
  return pixels;
}

}  // namespace alcedo::aldrt_test

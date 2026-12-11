//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/operators/models/hls_band_display.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "color/color_encoding_math.h"

namespace alcedo {
namespace {

constexpr float    kPi = 3.14159265358979323846f;

/// Linear Rec.709 (D65) to linear ACES AP1 (D60), Bradford adaptation: the inverse of
/// @ref LinearAp1ToLinearRec709.
[[nodiscard]] auto LinearRec709ToLinearAp1(const HlsRgb& rgb) -> HlsRgb {
  return {0.6130974024f * rgb[0] + 0.3395231462f * rgb[1] + 0.0473794514f * rgb[2],
          0.0701937225f * rgb[0] + 0.9163538790f * rgb[1] + 0.0134523985f * rgb[2],
          0.0206155929f * rgb[0] + 0.1095697730f * rgb[1] + 0.8698146342f * rgb[2]};
}

/// Linear ACES AP1 (D60) to linear Rec.709 (D65), Bradford adaptation (`mask_range_display.cpp`).
[[nodiscard]] auto LinearAp1ToLinearRec709(const HlsRgb& ap1) -> HlsRgb {
  return {1.7050509927f * ap1[0] - 0.6217921207f * ap1[1] - 0.0832588720f * ap1[2],
          -0.1302564175f * ap1[0] + 1.1408047366f * ap1[1] - 0.0105483191f * ap1[2],
          -0.0240033568f * ap1[0] - 0.1289689761f * ap1[1] + 1.1529723329f * ap1[2]};
}

[[nodiscard]] auto WrapDegrees(float hue) -> float {
  hue = std::fmod(hue, 360.0f);
  return hue < 0.0f ? hue + 360.0f : hue;
}

/// Encoded sRGB of hsl(@p hue, @p saturation, @p lightness), the CSS formula.
[[nodiscard]] auto HslToRgb(float hue, float saturation, float lightness) -> HlsRgb {
  const float h       = WrapDegrees(hue) / 360.0f;
  const float q       = lightness < 0.5f ? lightness * (1.0f + saturation)
                                         : lightness + saturation - lightness * saturation;
  const float p       = 2.0f * lightness - q;
  const auto  channel = [p, q](float t) {
    t = t - std::floor(t);
    if (t < 1.0f / 6.0f) {
      return p + (q - p) * 6.0f * t;
    }
    if (t < 0.5f) {
      return q;
    }
    if (t < 2.0f / 3.0f) {
      return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
    }
    return p;
  };
  return {channel(h + 1.0f / 3.0f), channel(h), channel(h - 1.0f / 3.0f)};
}

/// Kernel hue of display hue 0: the start of the unwrapped kernel hue scale.
[[nodiscard]] auto KernelHueOfDisplayHueZero() -> float {
  static const float hue = HlsKernelHueOfDisplayHue(0.0f);
  return hue;
}

/// Kernel hue of @p display_hue in [0, 360) as a distance from the kernel hue of display hue 0.
/// It grows from 0 to 360 with the display hue.
[[nodiscard]] auto UnwrappedKernelHue(float display_hue) -> float {
  return WrapDegrees(HlsKernelHueOfDisplayHue(display_hue) - KernelHueOfDisplayHueZero());
}

}  // namespace

auto HlsDisplayHueToAcescc(float display_hue) -> HlsRgb {
  const auto srgb = HslToRgb(display_hue, kHlsDisplaySaturation, kHlsDisplayLightness);
  const auto ap1  = LinearRec709ToLinearAp1(
      {CeSrgbDecode(srgb[0]), CeSrgbDecode(srgb[1]), CeSrgbDecode(srgb[2])});
  return {CeAcesccEncode(ap1[0]), CeAcesccEncode(ap1[1]), CeAcesccEncode(ap1[2])};
}

auto HlsAcesccToDisplay(const HlsRgb& acescc_ap1) -> HlsRgb {
  const auto linear =
      LinearAp1ToLinearRec709({CeAcesccDecode(acescc_ap1[0]), CeAcesccDecode(acescc_ap1[1]),
                               CeAcesccDecode(acescc_ap1[2])});
  return {CeSrgbEncode(std::min(linear[0], 1.0f)), CeSrgbEncode(std::min(linear[1], 1.0f)),
          CeSrgbEncode(std::min(linear[2], 1.0f))};
}

auto HlsDisplayColor(float display_hue) -> HlsRgb {
  return HslToRgb(display_hue, kHlsDisplaySaturation, kHlsDisplayLightness);
}

auto HlsKernelHueOfDisplayHue(float display_hue) -> float {
  const auto acescc = HlsDisplayHueToAcescc(display_hue);
  // A display color with saturation kHlsDisplaySaturation always has chroma.
  return HlsHueDegrees(acescc[0], acescc[1], acescc[2]).value_or(0.0f);
}

auto HlsDisplayHueOfKernelHue(float kernel_hue) -> float {
  const float target = WrapDegrees(kernel_hue - KernelHueOfDisplayHueZero());
  float       low    = 0.0f;
  float       high   = 360.0f;
  // UnwrappedKernelHue grows from 0 to 360 over [0, 360): bisection to below 0.01 degree.
  for (int i = 0; i < 20; ++i) {
    const float middle = 0.5f * (low + high);
    if (UnwrappedKernelHue(middle) < target) {
      low = middle;
    } else {
      high = middle;
    }
  }
  return WrapDegrees(0.5f * (low + high));
}

auto HlsHueOfDisplayColor(const HlsRgb& srgb) -> float {
  const float maximum = std::max({srgb[0], srgb[1], srgb[2]});
  const float minimum = std::min({srgb[0], srgb[1], srgb[2]});
  if (maximum - minimum <= 1.0e-4f) {
    return -1.0f;
  }
  return HlsHueDegrees(srgb[0], srgb[1], srgb[2]).value_or(-1.0f);
}

auto ApplyHlsToAcescc(const HlsRgb& c, const HlsPayload& payload) -> HlsRgb {
  const auto hue = HlsHueDegrees(c[0], c[1], c[2]);
  if (!hue.has_value()) {
    return c;
  }
  float sum_h = 0.0f;
  float sum_l = 0.0f;
  float sum_s = 0.0f;
  float sum_w = 0.0f;
  for (std::size_t i = 0; i < static_cast<std::size_t>(kHlsHueBinCount); ++i) {
    const float weight = HlsBandWeight(*hue, payload.hue_bins[i], payload.h_range_table[i]);
    sum_h += payload.hls_adj_table[i].h * weight;
    sum_l += payload.hls_adj_table[i].l * weight;
    sum_s += payload.hls_adj_table[i].s * weight;
    sum_w += weight;
  }
  if (sum_w <= 1.0e-6f) {
    return c;
  }
  const float adj_h = sum_h / sum_w;
  const float adj_l = sum_l / sum_w;
  const float adj_s = sum_s / sum_w;
  if (std::abs(adj_h) <= 1.0e-6f && std::abs(adj_l) <= 1.0e-6f && std::abs(adj_s) <= 1.0e-6f) {
    return c;
  }
  const float angle = -adj_h * 2.25f * kPi / 180.0f;
  const float scale = std::exp2(adj_s * 2.25f * (adj_s >= 0.0f ? 4.5f : 3.25f));
  const float lift  = adj_l * 1.125f;
  const float i     = 0.596f * c[0] - 0.274f * c[1] - 0.322f * c[2];
  const float q     = 0.211f * c[0] - 0.523f * c[1] + 0.312f * c[2];
  const float cos_a = std::cos(angle);
  const float sin_a = std::sin(angle);
  const float di    = (i * cos_a - q * sin_a) * scale - i;
  const float dq    = (i * sin_a + q * cos_a) * scale - q;
  return {c[0] + lift + 0.956f * di + 0.621f * dq, c[1] + lift - 0.272f * di - 0.647f * dq,
          c[2] + lift - 1.106f * di + 1.703f * dq};
}

}  // namespace alcedo

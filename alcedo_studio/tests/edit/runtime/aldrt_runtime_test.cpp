//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The host reference of ALDRT against the properties of the lab design (docs/design.md of the
// ALDRT lab; aldrt_display_transform_plan.md, phase AL1). No stored pixel values.

#include "edit/runtime/drt/aldrt_runtime.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "aldrt_test_support.hpp"
#include "edit/runtime/drt/aldrt_constants.hpp"

namespace alcedo {
namespace {

using aldrt_test::Display;
using aldrt_test::kDisplays;
using aldrt_test::Luminance;
using Vec3 = std::array<double, 3>;

auto Runtime(const Display& display, const AldrtParams& params = {}) -> ColorUtils::AldrtParams {
  return aldrt::ResolveRuntime(params, display.space, display.eotf, display.peak);
}

auto Neutral(double value) -> Vec3 { return {value, value, value}; }

TEST(AldrtRuntime, AldrtMidGreyRendersToMidGreyOut) {
  for (const auto& display : kDisplays) {
    for (const float mid_grey : {0.06f, 0.100f, 0.18f}) {
      AldrtParams params;
      params.mid_grey_out = mid_grey;
      const auto runtime  = Runtime(display, params);
      const auto out      = aldrt::RenderPixel(runtime, Neutral(0.18));
      for (const double channel : out) {
        EXPECT_NEAR(channel, static_cast<double>(mid_grey), 1e-12) << display.name;
      }
    }
  }
}

TEST(AldrtRuntime, AldrtSdrNeutralIsTheClosedFormMapOfTheHdrNeutral) {
  // T1 = C(T2), C(y) = A y / (y + B), A = a1 b2 / (b2 - b1), B = a2 b1 / (b2 - b1) (design,
  // stage 2): the SDR rendering of a neutral is a closed form tone map of the HDR rendering.
  const auto sdr = Runtime(kDisplays[0]);
  const auto hdr = Runtime(kDisplays[1]);
  ASSERT_GT(hdr.headroom, sdr.headroom);
  const double A = sdr.tone_a * hdr.tone_b / (hdr.tone_b - sdr.tone_b);
  const double B = hdr.tone_a * sdr.tone_b / (hdr.tone_b - sdr.tone_b);
  for (double stop = -12.0; stop <= 12.0; stop += 0.25) {
    const double scene = 0.18 * std::exp2(stop);
    const double t1    = aldrt::RenderPixel(sdr, Neutral(scene))[1];
    const double t2    = aldrt::RenderPixel(hdr, Neutral(scene))[1];
    EXPECT_NEAR(t1, A * t2 / (t2 + B), 1e-6) << "stop " << stop;
  }
}

TEST(AldrtRuntime, AldrtNeutralStaysNeutral) {
  for (const auto& display : kDisplays) {
    const auto runtime = Runtime(display);
    for (double stop = -16.0; stop <= 12.0; stop += 0.5) {
      const double scene = 0.18 * std::exp2(stop);
      const auto   out   = aldrt::RenderPixel(runtime, Neutral(scene));
      const double value = aldrt::NeutralResponse(runtime, scene);
      for (const double channel : out) {
        EXPECT_NEAR(channel, value, 1e-9 * std::max(value, 1e-6)) << display.name << " " << stop;
      }
    }
    EXPECT_EQ(aldrt::RenderPixel(runtime, Neutral(0.0)), (Vec3{0.0, 0.0, 0.0}));
    EXPECT_EQ(aldrt::RenderPixel(runtime, Neutral(-1.0)), (Vec3{0.0, 0.0, 0.0}));
  }
}

TEST(AldrtRuntime, AldrtOutputStaysInsideTheDisplayGamutAndBelowThePeak) {
  // The BT.2020 primaries and secondaries, mixed with white at four purities, over 20 stops, and
  // the AP1 sweep of hues and chromas beyond the AP1 gamut.
  for (const auto& display : kDisplays) {
    const auto runtime = Runtime(display);
    double     largest = 0.0;
    for (const auto& colour : aldrt_test::Bt2020ColoursInAp1()) {
      for (double stop = -10.0; stop <= 10.0; stop += 0.25) {
        const double level = 0.18 * std::exp2(stop);
        const auto   out   = aldrt::RenderPixel(
            runtime, {level * colour[0], level * colour[1], level * colour[2]});
        for (const double channel : out) {
          ASSERT_TRUE(std::isfinite(channel)) << display.name;
          EXPECT_GE(channel, 0.0) << display.name;
          EXPECT_LE(channel, runtime.headroom * (1.0 + 1e-12)) << display.name;
          largest = std::max(largest, channel);
        }
      }
    }
    for (const auto& pixel : aldrt_test::Ap1Sweep()) {
      const auto out = aldrt::RenderPixel(runtime, pixel);
      for (const double channel : out) {
        ASSERT_TRUE(std::isfinite(channel)) << display.name;
        EXPECT_GE(channel, 0.0) << display.name;
        EXPECT_LE(channel, runtime.headroom * (1.0 + 1e-12)) << display.name;
      }
    }
    // The sweep reaches the top of the display range.
    EXPECT_GT(largest, 0.95 * runtime.headroom) << display.name;
  }
}

/// Each range end of section 2.2 of the plan, with the other values at their defaults.
auto RangeEnds() -> std::vector<std::pair<std::string, AldrtParams>> {
  std::vector<std::pair<std::string, AldrtParams>> cases;
  for (const auto& spec : kAldrtFieldSpecs) {
    for (const float value : {spec.minimum, spec.maximum}) {
      AldrtParams params;
      switch (spec.field) {
        case AldrtField::Contrast:
          params.contrast = value;
          break;
        case AldrtField::MidGrey:
          params.mid_grey_out = value;
          break;
        case AldrtField::Purity:
          params.purity = value;
          break;
        case AldrtField::Rolloff:
          params.rolloff = value;
          break;
        case AldrtField::Coupling:
          params.coupling = value;
          break;
        case AldrtField::HueFlow:
          params.hue_flow = value;
          break;
        case AldrtField::GamutHueFlow:
          params.hue_flow_gamut = value;
          break;
      }
      cases.emplace_back(std::string{spec.key} + " " + std::to_string(value), params);
    }
  }
  return cases;
}

TEST(AldrtRuntime, AldrtLuminanceRisesWithExposureAtEachRangeEnd) {
  for (const auto& display : kDisplays) {
    for (const auto& [name, params] : RangeEnds()) {
      const auto runtime = Runtime(display, params);
      for (const auto& colour : aldrt_test::Bt2020ColoursInAp1()) {
        double previous = -1.0;
        for (double stop = -10.0; stop <= 10.0; stop += 0.125) {
          const double level = 0.18 * std::exp2(stop);
          const double luminance =
              Luminance(display, aldrt::RenderPixel(runtime, {level * colour[0], level * colour[1],
                                                               level * colour[2]}));
          ASSERT_GT(luminance, previous) << display.name << ", " << name << ", stop " << stop
                                         << ", colour " << colour[0] << " " << colour[1] << " "
                                         << colour[2];
          previous = luminance;
        }
      }
    }
  }
}

TEST(AldrtRuntime, AldrtOutputIsFiniteAtEachRangeEnd) {
  for (const auto& display : kDisplays) {
    for (const auto& [name, params] : RangeEnds()) {
      const auto runtime = Runtime(display, params);
      for (const auto& pixel : aldrt_test::Ap1Sweep()) {
        const auto out = aldrt::RenderPixel(runtime, pixel);
        for (const double channel : out) {
          ASSERT_TRUE(std::isfinite(channel)) << display.name << ", " << name;
          ASSERT_GE(channel, 0.0) << display.name << ", " << name;
          ASSERT_LE(channel, runtime.headroom * (1.0 + 1e-12)) << display.name << ", " << name;
        }
      }
    }
  }
}

TEST(AldrtRuntime, InverseNeutralResponseIsTheInverseOfTheToneCurve) {
  const auto runtime = Runtime(kDisplays[0]);
  for (double stop = -14.0; stop <= 14.0; stop += 0.5) {
    const double scene = 0.18 * std::exp2(stop);
    const double back  = aldrt::InverseNeutralResponse(runtime, aldrt::NeutralResponse(runtime, scene));
    EXPECT_NEAR(back / scene, 1.0, 1e-9) << "stop " << stop;
  }
  EXPECT_EQ(aldrt::InverseNeutralResponse(runtime, 0.0), 0.0);
  EXPECT_THROW((void)aldrt::InverseNeutralResponse(runtime, runtime.headroom), std::invalid_argument);
}

TEST(AldrtRuntime, ResolveRuntimeRejectsADisplayWithoutRoomForMidGrey) {
  // Linear has the headroom peak / 100: 5 nits gives 0.05, below the mid grey 0.10.
  EXPECT_THROW((void)aldrt::ResolveRuntime({}, ColorUtils::ColorSpace::REC709,
                                           ColorUtils::EOTF::LINEAR, 5.0f),
               std::runtime_error);
  EXPECT_THROW((void)aldrt::ResolveRuntime({}, ColorUtils::ColorSpace::ADOBE_RGB,
                                           ColorUtils::EOTF::GAMMA_2_2, 100.0f),
               std::runtime_error);
}

TEST(AldrtRuntime, HeadroomAndDisplayScaleFollowTheEotf) {
  const AldrtParams params;
  for (const auto eotf : {ColorUtils::EOTF::GAMMA_2_2, ColorUtils::EOTF::SRGB_PIECEWISE,
                          ColorUtils::EOTF::BT1886, ColorUtils::EOTF::GAMMA_2_6,
                          ColorUtils::EOTF::GAMMA_1_8}) {
    // An SDR display does not read the peak.
    EXPECT_EQ(aldrt::ResolveRuntime(params, ColorUtils::ColorSpace::REC709, eotf, 600.0f).headroom,
              1.0);
    EXPECT_EQ(aldrt::DisplayLinearScale(eotf), 1.0f);
  }
  const auto pq = aldrt::ResolveRuntime(params, ColorUtils::ColorSpace::REC2020,
                                        ColorUtils::EOTF::ST2084, 1000.0f);
  EXPECT_DOUBLE_EQ(pq.headroom, 1000.0 / 203.0);
  EXPECT_DOUBLE_EQ(pq.tone_a, pq.headroom);
  EXPECT_DOUBLE_EQ(pq.tone_b, pq.headroom / static_cast<double>(params.mid_grey_out) - 1.0);
  EXPECT_EQ(pq.render_to_display, aldrt::kRenderToRec2020);
  EXPECT_EQ(aldrt::DisplayLinearScale(ColorUtils::EOTF::ST2084), 203.0f);
  // HLG: max(1, peak / 203); display light 1.0 of the encoding is the 1000-nit reference peak.
  EXPECT_DOUBLE_EQ(aldrt::ResolveRuntime(params, ColorUtils::ColorSpace::P3_D65,
                                         ColorUtils::EOTF::HLG, 600.0f)
                       .headroom,
                   600.0 / 203.0);
  EXPECT_DOUBLE_EQ(aldrt::ResolveRuntime(params, ColorUtils::ColorSpace::P3_D65,
                                         ColorUtils::EOTF::HLG, 150.0f)
                       .headroom,
                   1.0);
  EXPECT_FLOAT_EQ(aldrt::DisplayLinearScale(ColorUtils::EOTF::HLG), 0.203f);
  EXPECT_DOUBLE_EQ(aldrt::ResolveRuntime(params, ColorUtils::ColorSpace::REC709,
                                         ColorUtils::EOTF::LINEAR, 400.0f)
                       .headroom,
                   4.0);
}

}  // namespace
}  // namespace alcedo

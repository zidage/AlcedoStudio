//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/mask/analytic_mask_edit.hpp"

#include <cmath>

#include <gtest/gtest.h>

namespace altraw {
namespace {

TEST(AnalyticMaskEditTest, CenterOutRadiiStayPositiveAndUnswapped) {
  const Vector2 center{0.40f, 0.55f};
  const auto    left_up = RadialFromCenterOut(center, Vector2{0.25f, 0.70f});
  EXPECT_FLOAT_EQ(left_up.center_x, 0.40f);
  EXPECT_FLOAT_EQ(left_up.center_y, 0.55f);
  EXPECT_FLOAT_EQ(left_up.major_radius, 0.15f);
  EXPECT_FLOAT_EQ(left_up.minor_radius, 0.15f);
  EXPECT_FLOAT_EQ(left_up.rotation, 0.0f);
  EXPECT_FLOAT_EQ(left_up.inner_feather, kAnalyticCreationDefaultInnerFeather);
  EXPECT_FLOAT_EQ(left_up.outer_feather, 0.0f);
  EXPECT_FALSE(RadialCreationIsValid(RadialFromCenterOut(center, center)));

  RadialMaskSource tall;
  tall.center_x     = 0.50f;
  tall.center_y     = 0.50f;
  tall.major_radius = 0.20f;
  tall.minor_radius = 0.08f;
  const auto across = UpdateRadialMajorRadius(tall, Vector2{0.50f - 0.05f, 0.50f}, 1.0f);
  ASSERT_TRUE(across.has_value());
  EXPECT_FLOAT_EQ(across->major_radius, 0.05f);
  EXPECT_FLOAT_EQ(across->minor_radius, 0.08f);
  EXPECT_EQ(across->center_x, tall.center_x);
}

TEST(AnalyticMaskEditTest, LinearEndpointsSetOriginNormalAndWidth) {
  const auto source = LinearFromEndpoints(Vector2{0.20f, 0.25f}, Vector2{0.80f, 0.25f}, 1.0f);
  EXPECT_FLOAT_EQ(source.origin_x, 0.50f);
  EXPECT_FLOAT_EQ(source.origin_y, 0.25f);
  EXPECT_FLOAT_EQ(source.normal_x, 1.0f);
  EXPECT_FLOAT_EQ(source.normal_y, 0.0f);
  EXPECT_FLOAT_EQ(source.transition_distance, 0.60f);
  EXPECT_FLOAT_EQ(source.start_value, 1.0f);
  EXPECT_FLOAT_EQ(source.end_value, 0.0f);
  EXPECT_TRUE(LinearCreationIsValid(source));
  EXPECT_FALSE(
      LinearCreationIsValid(LinearFromEndpoints(Vector2{0.3f, 0.3f}, Vector2{0.3f, 0.3f}, 1.0f)));
}

TEST(AnalyticMaskEditTest, RotationUnwrapsAcrossPi) {
  RadialMaskSource source;
  source.center_x     = 0.50f;
  source.center_y     = 0.50f;
  source.major_radius = 0.20f;
  source.minor_radius = 0.10f;
  float unwrapped     = 3.0f;
  source.rotation     = unwrapped;
  const float wrapped = -3.0f;
  const auto  next    = UpdateRadialRotation(
      source, Vector2{0.50f + std::cos(wrapped) * 0.2f, 0.50f + std::sin(wrapped) * 0.2f}, 1.0f,
      unwrapped);
  ASSERT_TRUE(next.has_value());
  EXPECT_NEAR(unwrapped, 3.0f + (wrapped - 3.0f + 2.0f * 3.14159265358979323846f), 1.0e-4f);
  EXPECT_FLOAT_EQ(next->rotation, unwrapped);
  EXPECT_GT(unwrapped, 3.0f);
}

// A 3:2 ReferenceSpace: the ellipse keeps its pixel semi-axes (major * W, minor * H) at every
// rotation, and the handles read the pixel angle and the pixel radii back.
TEST(AnalyticMaskEditTest, RadialRotationIsRigidOnANonSquareReference) {
  constexpr float  kWidth  = 300.0f;
  constexpr float  kHeight = 200.0f;
  constexpr float  kAspect = kWidth / kHeight;
  RadialMaskSource source;
  source.center_x      = 0.45f;
  source.center_y      = 0.55f;
  source.major_radius  = 0.20f;  // 60 px
  source.minor_radius  = 0.15f;  // 30 px
  const auto at_pixels = [&](float px, float py) {
    return Vector2{source.center_x + px / kWidth, source.center_y + py / kHeight};
  };
  for (const float rotation : {0.0f, 0.4f, 1.1f, 1.5707964f, 2.6f}) {
    source.rotation       = rotation;
    const float c         = std::cos(rotation);
    const float s         = std::sin(rotation);
    const auto  major_end = at_pixels(60.0f * c, 60.0f * s);
    const auto  minor_end = at_pixels(-30.0f * s, 30.0f * c);
    const auto  major_rho = RadialRho(source, major_end, kAspect);
    const auto  minor_rho = RadialRho(source, minor_end, kAspect);
    ASSERT_TRUE(major_rho.has_value());
    ASSERT_TRUE(minor_rho.has_value());
    EXPECT_NEAR(*major_rho, 1.0f, 1.0e-5f) << "rotation " << rotation;
    EXPECT_NEAR(*minor_rho, 1.0f, 1.0e-5f) << "rotation " << rotation;

    const auto major = UpdateRadialMajorRadius(source, major_end, kAspect);
    const auto minor = UpdateRadialMinorRadius(source, minor_end, kAspect);
    ASSERT_TRUE(major.has_value());
    ASSERT_TRUE(minor.has_value());
    EXPECT_NEAR(major->major_radius, 0.20f, 1.0e-5f) << "rotation " << rotation;
    EXPECT_NEAR(minor->minor_radius, 0.15f, 1.0e-5f) << "rotation " << rotation;

    float      unwrapped = rotation;
    const auto rotated   = UpdateRadialRotation(source, major_end, kAspect, unwrapped);
    ASSERT_TRUE(rotated.has_value());
    EXPECT_NEAR(rotated->rotation, rotation, 1.0e-5f);
  }
}

// The feather falls monotonically from 1 to 0 between the feather boundaries, with zero slope at
// both boundaries, so the ACEScc mix shows no Mach band at either edge.
TEST(AnalyticMaskEditTest, RadialFeatherFallsMonotonicallyWithFlatEnds) {
  constexpr float kInnerFeather = 0.4f;
  constexpr float kOuterFeather = 0.3f;
  constexpr float kInner        = 1.0f - kInnerFeather;
  constexpr float kOuter        = 1.0f + kOuterFeather;
  EXPECT_FLOAT_EQ(RadialFeatherCoverage(0.0f, kInnerFeather, kOuterFeather), 1.0f);
  EXPECT_FLOAT_EQ(RadialFeatherCoverage(kInner, kInnerFeather, kOuterFeather), 1.0f);
  EXPECT_FLOAT_EQ(RadialFeatherCoverage(kOuter, kInnerFeather, kOuterFeather), 0.0f);
  EXPECT_NEAR(RadialFeatherCoverage(0.5f * (kInner + kOuter), kInnerFeather, kOuterFeather), 0.5f,
              1.0e-6f);
  float previous = 1.0f;
  for (int step = 0; step <= 400; ++step) {
    const float rho      = 1.6f * static_cast<float>(step) / 400.0f;
    const float coverage = RadialFeatherCoverage(rho, kInnerFeather, kOuterFeather);
    EXPECT_LE(coverage, previous + 1.0e-7f) << "rho " << rho;
    previous = coverage;
  }
  constexpr float kStep = 1.0e-3f;
  const float     inner_drop =
      1.0f - RadialFeatherCoverage(kInner + kStep, kInnerFeather, kOuterFeather);
  const float outer_rise = RadialFeatherCoverage(kOuter - kStep, kInnerFeather, kOuterFeather);
  // A linear ramp would change by kStep / (kOuter - kInner) here.
  EXPECT_LT(inner_drop, 0.05f * kStep / (kOuter - kInner));
  EXPECT_LT(outer_rise, 0.05f * kStep / (kOuter - kInner));
}

// A 3:2 ReferenceSpace: the transition keeps its pixel width at every angle (height units), a
// vertical gradient keeps its old meaning, and the transition is flat at both boundaries.
TEST(AnalyticMaskEditTest, LinearGradientWidthIsRigidOnANonSquareReference) {
  constexpr float kWidth    = 300.0f;
  constexpr float kHeight   = 200.0f;
  constexpr float kAspect   = kWidth / kHeight;
  constexpr float kT        = 0.25f;  // 50 px
  const auto      at_pixels = [&](float px, float py) {
    return Vector2{0.5f + px / kWidth, 0.5f + py / kHeight};
  };
  for (const float angle : {0.0f, 0.5f, 1.5707964f, 2.2f}) {
    const float c        = std::cos(angle);
    const float s        = std::sin(angle);
    const auto  coverage = [&](float along_px) {
      return LinearGradientSourceCoverageAt(0.5f, 0.5f, c, s, kT, 1.0f, 0.0f, kAspect,
                                             at_pixels(along_px * c, along_px * s));
    };
    EXPECT_NEAR(coverage(-25.0f), 1.0f, 1.0e-5f) << "angle " << angle;
    EXPECT_NEAR(coverage(0.0f), 0.5f, 1.0e-5f) << "angle " << angle;
    EXPECT_NEAR(coverage(25.0f), 0.0f, 1.0e-5f) << "angle " << angle;
    // Flat ends: a linear ramp would move by 1/50 per pixel here.
    EXPECT_LT(1.0f - coverage(-24.5f), 0.002f) << "angle " << angle;
    EXPECT_LT(coverage(24.5f), 0.002f) << "angle " << angle;
    // Lines perpendicular to the normal on the image keep the value.
    EXPECT_NEAR(
        LinearGradientSourceCoverageAt(0.5f, 0.5f, c, s, kT, 1.0f, 0.0f, kAspect,
                                       at_pixels(10.0f * c - 40.0f * s, 10.0f * s + 40.0f * c)),
        coverage(10.0f), 1.0e-5f)
        << "angle " << angle;

    const auto from_drag = LinearFromEndpoints(at_pixels(-25.0f * c, -25.0f * s),
                                               at_pixels(25.0f * c, 25.0f * s), kAspect);
    EXPECT_NEAR(from_drag.transition_distance, kT, 1.0e-5f) << "angle " << angle;
    EXPECT_NEAR(from_drag.normal_x, c, 1.0e-5f) << "angle " << angle;
    EXPECT_NEAR(from_drag.normal_y, s, 1.0e-5f) << "angle " << angle;
  }
  // Vertical: the transition is transition_distance * H, as before.
  const auto vertical = LinearFromEndpoints(Vector2{0.4f, 0.2f}, Vector2{0.4f, 0.6f}, kAspect);
  EXPECT_NEAR(vertical.transition_distance, 0.4f, 1.0e-6f);
  EXPECT_FLOAT_EQ(vertical.normal_x, 0.0f);
  EXPECT_FLOAT_EQ(vertical.normal_y, 1.0f);
}

}  // namespace
}  // namespace altraw

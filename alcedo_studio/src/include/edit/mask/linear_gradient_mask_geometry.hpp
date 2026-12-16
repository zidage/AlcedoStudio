//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cmath>

#include "edit/geometry/types.hpp"

namespace alcedo {

/**
 * @file
 * @brief Linear Gradient Mask geometry and transition profile shared by the host evaluators, the
 *        edit handles, and the overlay. `mask.slang` repeats the same equations.
 *
 * The gradient lives in ReferenceSpace pixels (full reference extent W x H), measured in height
 * units (`pixel / H`), so only the aspect `W / H` enters the equations:
 *
 * - `origin` is a normalized point;
 * - `normal` is a direction in pixel space (its length is not used);
 * - `transition_distance` is the width of the transition in height units.
 *
 * The transition lines stay perpendicular to the normal on the image, and the transition keeps
 * its pixel width at every angle. A vertical gradient (normal along y) keeps its old meaning.
 *
 * With `d` the signed distance from the origin along the normal, `t = clamp(d / T + 0.5, 0, 1)`
 * and the coverage is `start + (end - start) * smoothstep(t)`. The Grade mixes in ACEScc, so the
 * change in stops follows the coverage; the smoothstep has zero slope at both transition
 * boundaries, so no Mach band appears there (see radial_mask_geometry.hpp).
 */

/// Evaluator epsilon of the Linear Gradient equations (same as the shader).
inline constexpr float    kLinearGradientMaskEpsilon = 1.0e-6f;

/// Unit normal in pixel space; the zero normal stays zero.
[[nodiscard]] inline auto LinearGradientUnitNormal(float normal_x, float normal_y) -> Vector2 {
  const float length = std::max(std::hypot(normal_x, normal_y), kLinearGradientMaskEpsilon);
  return Vector2{normal_x / length, normal_y / length};
}

/// Offset of @p normalized from the origin, in height units.
[[nodiscard]] inline auto LinearGradientOffset(float origin_x, float origin_y, float aspect,
                                               Vector2 normalized) -> Vector2 {
  return Vector2{(normalized.x - origin_x) * aspect, normalized.y - origin_y};
}

/// Normalized point at offset @p offset (height units) from the origin.
[[nodiscard]] inline auto LinearGradientNormalizedAt(float origin_x, float origin_y, float aspect,
                                                     Vector2 offset) -> Vector2 {
  return Vector2{origin_x + offset.x / aspect, origin_y + offset.y};
}

/// Normalized point at signed distance @p distance (height units) along the unit normal.
[[nodiscard]] inline auto LinearGradientPointAlongNormal(float origin_x, float origin_y,
                                                         float normal_x, float normal_y,
                                                         float aspect, float distance) -> Vector2 {
  const auto n = LinearGradientUnitNormal(normal_x, normal_y);
  return LinearGradientNormalizedAt(origin_x, origin_y, aspect,
                                    Vector2{n.x * distance, n.y * distance});
}

/// Signed distance of @p normalized from the origin along the normal, in height units.
[[nodiscard]] inline auto LinearGradientSignedDistance(float origin_x, float origin_y,
                                                       float normal_x, float normal_y, float aspect,
                                                       Vector2 normalized) -> float {
  const auto n      = LinearGradientUnitNormal(normal_x, normal_y);
  const auto offset = LinearGradientOffset(origin_x, origin_y, aspect, normalized);
  return offset.x * n.x + offset.y * n.y;
}

/// Source coverage of the Linear Gradient at @p normalized, before invert and opacity.
[[nodiscard]] inline auto LinearGradientSourceCoverageAt(
    float origin_x, float origin_y, float normal_x, float normal_y, float transition_distance,
    float start_value, float end_value, float aspect, Vector2 normalized) -> float {
  const float d =
      LinearGradientSignedDistance(origin_x, origin_y, normal_x, normal_y, aspect, normalized);
  const float t =
      std::clamp(d / std::max(transition_distance, kLinearGradientMaskEpsilon) + 0.5f, 0.0f, 1.0f);
  return start_value + (end_value - start_value) * (t * t * (3.0f - 2.0f * t));
}

}  // namespace alcedo

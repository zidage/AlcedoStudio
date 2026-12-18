//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cmath>

#include "edit/geometry/types.hpp"

namespace altraw {

/**
 * @file
 * @brief Radial Mask geometry and feather profile shared by the host evaluators, the edit
 *        handles, and the overlay. `mask.slang` repeats the same equations.
 *
 * A Radial Mask is an ellipse in ReferenceSpace pixels (full reference extent W x H):
 *
 * - center `(center_x * W, center_y * H)`;
 * - semi-axes `major_radius * W` along the local x axis and `minor_radius * H` along the local y
 *   axis;
 * - local axes rotated by `rotation` radians in pixel space (x right, y down).
 *
 * The rotation is rigid on every aspect ratio: the ellipse keeps its pixel shape at every angle.
 * At rotation 0 the stored fields keep their old meaning. The local coordinates are in width
 * units, `(pixel - center) / W`, so only the aspect `W / H` enters the equations.
 *
 * `rho` is the elliptical radius (1 on the ellipse). The coverage is 1 inside
 * `rho_inner = max(0, 1 - inner_feather)`, 0 outside `rho_outer = 1 + outer_feather`, and between
 * them `1 - smoothstep(t)` with `t = (rho - rho_inner) / (rho_outer - rho_inner)`. The Grade mixes
 * its result with its input in ACEScc, so the change in stops at a pixel is proportional to the
 * coverage. A linear ramp has kinks at both feather boundaries that read as Mach bands (a
 * brighter or darker ring where the effect seems to jump); the smoothstep has zero slope at both
 * boundaries, like the Brush Mask feather, so the transition looks continuous.
 */

/// Evaluator epsilon of the Radial equations (same as the shader).
inline constexpr float    kRadialMaskEpsilon = 1.0e-6f;

/// ReferenceSpace aspect `width / height`; 1 for an empty extent.
[[nodiscard]] inline auto RadialReferenceAspect(Extent2D full_reference) -> float {
  if (full_reference.Empty()) {
    return 1.0f;
  }
  return static_cast<float>(full_reference.width) / static_cast<float>(full_reference.height);
}

/// Rotated local coordinates of @p normalized, in width units. `x` lies on the major axis.
[[nodiscard]] inline auto RadialLocalFromNormalized(float center_x, float center_y, float rotation,
                                                    float aspect, Vector2 normalized) -> Vector2 {
  const float c  = std::cos(rotation);
  const float s  = std::sin(rotation);
  const float dx = normalized.x - center_x;
  const float dy = (normalized.y - center_y) / aspect;
  return Vector2{c * dx + s * dy, -s * dx + c * dy};
}

/// Inverse of @ref RadialLocalFromNormalized.
[[nodiscard]] inline auto RadialNormalizedFromLocal(float center_x, float center_y, float rotation,
                                                    float aspect, Vector2 local) -> Vector2 {
  const float c = std::cos(rotation);
  const float s = std::sin(rotation);
  return Vector2{center_x + c * local.x - s * local.y,
                 center_y + (s * local.x + c * local.y) * aspect};
}

/// Local major semi-axis in width units.
[[nodiscard]] inline auto RadialLocalMajor(float major_radius) -> float {
  return std::max(major_radius, kRadialMaskEpsilon);
}

/// Local minor semi-axis in width units (`minor_radius * H / W`).
[[nodiscard]] inline auto RadialLocalMinor(float minor_radius, float aspect) -> float {
  return std::max(minor_radius, kRadialMaskEpsilon) / aspect;
}

/// Elliptical radius of local point @p local (1 on the ellipse).
[[nodiscard]] inline auto RadialRhoFromLocal(Vector2 local, float major_radius, float minor_radius,
                                             float aspect) -> float {
  const float u = local.x / RadialLocalMajor(major_radius);
  const float v = local.y / RadialLocalMinor(minor_radius, aspect);
  return std::sqrt(u * u + v * v);
}

/// Feather profile: coverage of elliptical radius @p rho.
[[nodiscard]] inline auto RadialFeatherCoverage(float rho, float inner_feather, float outer_feather)
    -> float {
  const float inner = std::max(0.0f, 1.0f - inner_feather);
  const float outer = 1.0f + outer_feather;
  const float t =
      std::clamp((rho - inner) / std::max(outer - inner, kRadialMaskEpsilon), 0.0f, 1.0f);
  return 1.0f - t * t * (3.0f - 2.0f * t);
}

/// Source coverage of the Radial at @p normalized, before invert and opacity.
[[nodiscard]] inline auto RadialSourceCoverageAt(float center_x, float center_y, float major_radius,
                                                 float minor_radius, float rotation,
                                                 float inner_feather, float outer_feather,
                                                 float aspect, Vector2 normalized) -> float {
  const auto local = RadialLocalFromNormalized(center_x, center_y, rotation, aspect, normalized);
  return RadialFeatherCoverage(RadialRhoFromLocal(local, major_radius, minor_radius, aspect),
                               inner_feather, outer_feather);
}

}  // namespace altraw

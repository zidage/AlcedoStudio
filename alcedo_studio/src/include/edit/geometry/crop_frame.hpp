//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>

#include "edit/geometry/projective_transform.hpp"
#include "edit/geometry/types.hpp"

namespace alcedo {

/// Absolute straightening limit for new edits from the Geometry panel and crop handles.
inline constexpr float kCropStraighteningLimitDegrees = 45.0f;

/**
 * @brief Wraps @p degrees into [-180, 180]. Non-finite input returns 0.
 */
[[nodiscard]] auto NormalizeRotationDegrees(float degrees) -> float;

/**
 * @brief Constrains a document crop frame so every rotated corner stays inside the source.
 *
 * The crop frame is an axis-aligned rectangle in the output. Its center is
 * `(x + w / 2, y + h / 2)` in source-normalized coordinates, its size is `w * W` by `h * H`
 * source pixels, and the source is rotated by @p rotation_degrees about that center. With a
 * rotation the unrotated rectangle of the same center and size may leave [0, 1], so `x` and `y`
 * may be negative; the center and the rotated corners are what this function constrains.
 *
 * When the rotated frame does not fit, its size is reduced with the aspect kept, and the center
 * is then moved into the range where all four rotated corners lie inside `[0, W] x [0, H]`.
 * A frame that already fits is returned unchanged.
 *
 * @throws std::runtime_error if a component of @p crop is not finite or @p source is empty.
 */
[[nodiscard]] auto ClampCropToRotatedSource(NormalizedRect crop, float rotation_degrees,
                                            Extent2D source) -> NormalizedRect;

/**
 * @brief Corners of the crop frame in source reference pixels, clockwise from the output's
 *        top-left corner. Uses the same rotation as ResolveRenderGeometry.
 */
[[nodiscard]] auto CropFrameCornersInReference(NormalizedRect crop, float rotation_degrees,
                                               Extent2D source) -> std::array<Vector2, 4>;

/**
 * @brief Fits a crop of fixed ratio to clockwise convex coverage in the reference plane.
 *
 * The closest center must admit at least @p minimum_scale of the requested size. Moving the
 * center also moves the straightening pivot. @p coverage_dx and @p coverage_dy are the coverage
 * translations per unit change of the center along X and Y. Coverage starts at the requested
 * center. Throws when no frame of the requested ratio fits.
 */
[[nodiscard]] auto ConstrainCropToTransformedSource(Rectangle2d                   requested,
                                                    const std::array<Point2d, 4>& coverage,
                                                    double minimum_scale, Point2d coverage_dx,
                                                    Point2d coverage_dy) -> Rectangle2d;

}  // namespace alcedo

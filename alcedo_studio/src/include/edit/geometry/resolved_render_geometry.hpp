//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

#include "edit/geometry/projective_transform.hpp"
#include "edit/geometry/types.hpp"

namespace alcedo {

/**
 * @brief POD uniforms for GeometryResamplePass. No GPU resource types.
 */
struct GpuRenderGeometry {
  float         render_to_decoded[9] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  std::uint32_t decoded_width        = 0;
  std::uint32_t decoded_height       = 0;
  std::uint32_t render_width         = 0;
  std::uint32_t render_height        = 0;
  float         border_rgba[4]       = {0.0f, 0.0f, 0.0f, 1.0f};
  std::uint32_t filter               = 0;
};

/** @brief Host-only mappings in pixel coordinates, including the accepted pre-rounding frame. */
struct ProjectiveRenderGeometry {
  ProjectiveTransform reference_to_edit;
  ProjectiveTransform reference_to_render;
  ProjectiveTransform render_to_reference;
  ProjectiveTransform render_to_decoded;
  Rectangle2d         frame_in_reference_plane;
};

/**
 * @brief Single rounding result for crop, straightening, orientation, view, and resolution.
 *
 * Image, raster-mask UV, and LLF must read this object. They must not re-round.
 */
struct ResolvedRenderGeometry {
  Extent2D          decoded_extent{};
  Extent2D          full_reference_extent{};
  Extent2D          edit_extent{};
  Extent2D          render_extent{};

  Matrix3x3         decoded_to_reference = Matrix3x3::Identity();
  Matrix3x3         reference_to_edit    = Matrix3x3::Identity();
  Matrix3x3         edit_to_render       = Matrix3x3::Identity();
  Matrix3x3         reference_to_render  = Matrix3x3::Identity();
  Matrix3x3         render_to_reference  = Matrix3x3::Identity();
  Matrix3x3         render_to_decoded    = Matrix3x3::Identity();

  RectI             required_decoded_region{};
  RectI             required_reference_region{};

  TextureFilter     filter = TextureFilter::Bilinear;
  GpuRenderGeometry gpu_data{};
  /// Orientation already included in edit_extent and the reference-to-edit mapping.
  FrameOrientation  orientation = FrameOrientation::Identity;

  /// When present, these maps own the image geometry. The affine image maps and GPU uniforms
  /// above are unused. The decoded-to-reference and edit-to-render steps are still affine.
  std::optional<ProjectiveRenderGeometry> projective;
};

/**
 * @brief True when render_to_decoded is identity and decoded extent equals render extent.
 *
 * GraphCompiler (G4+) may skip GeometryResamplePass when this is true.
 */
[[nodiscard]] inline auto IsIdentityResample(const ResolvedRenderGeometry& geometry) -> bool {
  return !geometry.projective && geometry.decoded_extent == geometry.render_extent &&
         IsApproxIdentity(geometry.render_to_decoded);
}

/**
 * @brief True when this render covers the whole EditSpace, not a viewport ROI.
 *
 * A full-view dynamic-resolution frame still returns true. A visible subrect returns
 * false. LLF uses this to decide whether the frame can initialize the canonical reference.
 */
[[nodiscard]] inline auto CoversFullEditSpace(const ResolvedRenderGeometry& geometry) -> bool {
  if (geometry.edit_extent.Empty() || geometry.render_extent.Empty()) {
    return false;
  }
  const float det = geometry.edit_to_render.m[0] * geometry.edit_to_render.m[4] -
                    geometry.edit_to_render.m[1] * geometry.edit_to_render.m[3];
  if (!std::isfinite(det) || std::fabs(det) < 1e-12f) {
    return false;
  }
  const auto render_to_edit = InvertAffine(geometry.edit_to_render);
  const auto top_left       = TransformPoint(render_to_edit, {0.0f, 0.0f});
  const auto bottom_right =
      TransformPoint(render_to_edit, {static_cast<float>(geometry.render_extent.width),
                                      static_cast<float>(geometry.render_extent.height)});
  constexpr float kPixel = 1.5f;
  return top_left.x <= kPixel && top_left.y <= kPixel &&
         bottom_right.x >= static_cast<float>(geometry.edit_extent.width) - kPixel &&
         bottom_right.y >= static_cast<float>(geometry.edit_extent.height) - kPixel;
}

/**
 * @brief Render pixels per reference pixel along one render axis.
 *
 * Sizes in reference pixels become sizes in render pixels with this value. It is at most 1, so a
 * zoom above 1:1 keeps the size of a reference pixel.
 */
[[nodiscard]] inline auto RenderAxisScale(const ResolvedRenderGeometry& geometry, bool horizontal)
    -> float {
  const auto& matrix                            = geometry.render_to_reference.m;
  const float dx                                = horizontal ? matrix[0] : matrix[1];
  const float dy                                = horizontal ? matrix[3] : matrix[4];
  const float reference_pixels_per_render_pixel = std::hypot(dx, dy);
  if (!(reference_pixels_per_render_pixel > 0.0f) ||
      !std::isfinite(reference_pixels_per_render_pixel)) {
    return 1.0f;
  }
  return std::clamp(1.0f / reference_pixels_per_render_pixel, 1.0e-4f, 1.0f);
}

}  // namespace alcedo

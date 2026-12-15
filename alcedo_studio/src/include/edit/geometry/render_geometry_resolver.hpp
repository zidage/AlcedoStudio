//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>

#include "edit/geometry/render_request.hpp"
#include "edit/geometry/resolved_render_geometry.hpp"
#include "edit/geometry/source_geometry.hpp"
#include "edit/geometry/types.hpp"

namespace alcedo {

/**
 * @brief Resolves crop, orientation, manual transforms, and view resolution.
 *
 * Does not process pixels or allocate GPU memory. All integer rounding for image, mask,
 * and LLF happens here.
 *
 * @param source Decoded and full-reference extents. @p decoded_to_reference is rebuilt
 *        from those extents.
 * @param image Crop, straightening, manual transforms, and final frame orientation.
 * @param view Visible EditSpace rect and optional viewport size.
 * @param resolution Render scale, max edge, and filter quality.
 * @param footprint Source-pixel neighborhood. @p requires_full_reference forces full decoded
 *        and reference required rects (LLF).
 *
 * @throws std::runtime_error for invalid inputs, an impossible constrained frame, or a singular
 *         mapping or horizon crossing. The function has no shared state and publishes no result
 *         on error.
 */
[[nodiscard]] auto ResolveRenderGeometry(const SourceGeometry&     source,
                                         const ImageGeometryParams& image,
                                         const ViewRequest&         view,
                                         const ResolutionRequest&   resolution,
                                         const SamplingFootprint&   footprint)
    -> ResolvedRenderGeometry;

/// Resolves the full editing image without final crop or straightening. Also validates the
/// final crop and its placement against the editing image before returning a frame to render.
[[nodiscard]] auto ResolveGeometryEditingView(const SourceGeometry&      source,
                                              const ImageGeometryParams& image,
                                              const ViewRequest&         view,
                                              const ResolutionRequest&   resolution,
                                              const SamplingFootprint&   footprint)
    -> ResolvedRenderGeometry;

/// Placement of the final crop in the editing image, and the frame coordinates used by drags.
struct EditingCropPlacement {
  ProjectiveTransform crop_uv_to_render;
  ProjectiveTransform render_to_drag_plane;
  ProjectiveTransform crop_center_to_drag_center;
  Rectangle2d         drag_frame;
};

/// Projects crop UVs through the inverse final map and the presented editing map. Throws if
/// the frame, placement, or any of the mapped crop boundary points is invalid.
[[nodiscard]] auto ResolveEditingCropPlacement(const ResolvedRenderGeometry& editing,
                                               NormalizedRect crop, float rotation_degrees)
    -> EditingCropPlacement;

/// Returns the final frame after applying the same coverage rules used by the product render.
[[nodiscard]] auto ResolveEditingCropRect(const ResolvedRenderGeometry& editing,
                                          NormalizedRect crop, float rotation_degrees)
    -> NormalizedRect;

/// A render enlarged around its requested region, and that region in the enlarged render.
struct PaddedRenderGeometry {
  ResolvedRenderGeometry geometry;
  /// The requested render in render pixels of @ref geometry.
  RectI                  output_region;
};

/**
 * @brief Enlarge @p geometry by up to @p margin render pixels on each side, on the same render
 *        grid, without leaving EditSpace (#1492).
 *
 * A neighborhood operation reads pixels around each output pixel. A region render that holds
 * those pixels and crops after the last such read gives the pixels of a full render; at an edge of
 * EditSpace both renders extend the edge pixels. The enlarged render keeps the scale of
 * @p geometry: `edit_to_render` gains a whole-pixel translation, so each pixel of the requested
 * region samples the same point as before. A side with less room than @p margin takes the whole
 * render pixels that EditSpace has there.
 *
 * A pyramid of a neighborhood operation (Clarity, #1493) gives the pixels of a full render only
 * when its levels fall on those of the full render. With @p alignment above 1 the left and top
 * pads grow, by less than @p alignment, until the origin of the enlarged render is a multiple of
 * @p alignment render pixels from the edge of EditSpace, or reaches that edge.
 *
 * @param footprint The sampling footprint of the request, for the required regions.
 * @param alignment A power of two: the multiple of render pixels for the origin, or 1.
 * @return @p geometry with an output region of the whole render when @p margin is 0 or the render
 *         already reaches EditSpace on every side.
 */
[[nodiscard]] auto PadRenderGeometry(const ResolvedRenderGeometry& geometry, std::uint32_t margin,
                                     const SamplingFootprint& footprint,
                                     std::uint32_t alignment = 1) -> PaddedRenderGeometry;

}  // namespace alcedo

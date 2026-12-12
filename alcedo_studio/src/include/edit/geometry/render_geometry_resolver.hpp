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
 * @brief Interprets crop, rotation, view ROI, and dynamic resolution into matrices and rects.
 *
 * Does not process pixels or allocate GPU memory. All integer rounding for image, mask,
 * and LLF happens here.
 *
 * @param source Decoded and full-reference extents. @p decoded_to_reference is rebuilt
 *        from those extents.
 * @param image Document crop / rotation and the output frame (crop frame or preview bounds).
 * @param view Visible EditSpace rect and optional viewport size.
 * @param resolution Render scale, max edge, and filter quality.
 * @param footprint Source-pixel neighborhood. @p requires_full_reference forces full decoded
 *        and reference required rects (LLF).
 *
 * @throws std::runtime_error if extents are zero or non-finite, or @p render_scale is not
 *         positive and finite.
 *
 * Not thread-safe only in the sense that it has no shared mutable state; the function is pure.
 */
[[nodiscard]] auto ResolveRenderGeometry(const SourceGeometry&     source,
                                         const ImageGeometryParams& image,
                                         const ViewRequest&         view,
                                         const ResolutionRequest&   resolution,
                                         const SamplingFootprint&   footprint)
    -> ResolvedRenderGeometry;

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
 * @param footprint The sampling footprint of the request, for the required regions.
 * @return @p geometry with an output region of the whole render when @p margin is 0 or the render
 *         already reaches EditSpace on every side.
 */
[[nodiscard]] auto PadRenderGeometry(const ResolvedRenderGeometry& geometry, std::uint32_t margin,
                                     const SamplingFootprint& footprint) -> PaddedRenderGeometry;

}  // namespace alcedo

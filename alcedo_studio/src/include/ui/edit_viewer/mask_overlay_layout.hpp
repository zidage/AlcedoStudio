//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QPointF>
#include <QRectF>
#include <vector>

#include "edit/geometry/types.hpp"
#include "edit/mask/mask_model.hpp"
#include "ui/edit_viewer/mask_edit_geometry.hpp"
#include "ui/edit_viewer/mask_overlay_geometry.hpp"
#include "ui/edit_viewer/overlay_cursor.hpp"

namespace altraw {

/**
 * @brief Map a normalized ReferenceSpace point to item coordinates.
 *
 * @return Empty when @p mapping is invalid or the mapped point is not finite.
 */
[[nodiscard]] auto MapNormalizedMaskPointToItem(const MaskEditViewMapping& mapping,
                                                Vector2 normalized) -> std::optional<QPointF>;

/**
 * @brief Normalized Radial boundary point at @p rho and angle @p theta_radians.
 *
 * Inverse of the native Radial evaluator's local (u, v) frame:
 * @c u = rho * cos(theta), @c v = rho * sin(theta). @p aspect is the full ReferenceSpace
 * width / height (edit/mask/radial_mask_geometry.hpp).
 */
[[nodiscard]] auto RadialNormalizedPoint(const RadialMaskSource& source, float rho,
                                         float theta_radians, float aspect) -> Vector2;

/**
 * @brief Map the point of one Linear Gradient locus on the normal through the origin.
 *
 * The normal is a ReferenceSpace pixel direction and @p signed_distance is in height
 * units (edit/mask/linear_gradient_mask_geometry.hpp), so the locus is perpendicular
 * to the visible control axis.
 */
[[nodiscard]] auto MapLinearLocusNormalPointToItem(const MaskEditViewMapping&      mapping,
                                                   const LinearGradientMaskSource& source,
                                                   float signed_distance) -> std::optional<QPointF>;

/**
 * @brief Convert an item-space direction control point to an evaluator normal sample.
 *
 * This is the inverse interaction mapping for
 * @ref MapLinearLocusNormalPointToItem. The returned normalized point is one
 * height unit from the source origin in the pixel direction of @p item and can be
 * passed to @c UpdateLinearDirection.
 */
[[nodiscard]] auto MapItemPointToLinearDirectionSample(const MaskEditViewMapping&      mapping,
                                                       const LinearGradientMaskSource& source,
                                                       QPointF item) -> std::optional<Vector2>;

/**
 * @brief Tessellate a Radial iso-@p rho curve into item-space vertices.
 *
 * Subdivides until projected chord error is at most
 * @ref kMaskOverlayMaxChordDeviationLogicalPx or @ref kMaskOverlayMaxEllipseVertices
 * is reached. Degenerate or unmappable curves return an empty polyline.
 *
 * @param mapping Current viewer mapping.
 * @param source Radial parameters in normalized ReferenceSpace.
 * @param rho Evaluator rho (1 = radius, inner/outer feather boundaries differ).
 * @param clip Drop vertices whose item position lies outside @p clip expanded by
 *        one handle radius. Empty @p clip disables clipping.
 */
[[nodiscard]] auto TessellateRadialBoundaryItemPolyline(const MaskEditViewMapping& mapping,
                                                        const RadialMaskSource& source, float rho,
                                                        const QRectF& clip) -> std::vector<QPointF>;

#ifdef ALCEDO_ENABLE_BRUSH_MASK
/**
 * @brief Existing Brush: Move handle at @p placement_translation. No stroke path.
 */
[[nodiscard]] auto MakeBrushExistingOverlayDisplay(const MaskEditViewMapping& mapping,
                                                   Vector2                    placement_translation,
                                                   const QRectF& clip) -> MaskOverlayDisplay;

/**
 * @brief Existing Brush in Move mode: translated coverage bounds as a frame.
 *
 * The quad is the AABB of positive-strength Paint dab supports (each dab's
 * reference-pixel disc bounding box), expanded by @p source.feather_radius,
 * then mapped corner-by-corner so rotation stays faithful. CornerTick handles
 * anchor the four corners; pressing inside the frame or on an edge begins
 * BrushMove. A Brush with no painted coverage falls back to the single Move
 * handle at @c placement_translation.
 */
[[nodiscard]] auto MakeBrushMoveOverlayDisplay(const MaskEditViewMapping& mapping,
                                               const BrushMaskSource&     source,
                                               const QRectF& clip) -> MaskOverlayDisplay;

/**
 * @brief Translated Paint-dab support AABB of @p source in reference pixels.
 *
 * Empty @c RectF when no Paint dab carries positive strength. Feather is not
 * included; callers expand as needed.
 */
[[nodiscard]] auto BrushPaintSupportReferenceBounds(const BrushMaskSource& source) -> QRectF;
#endif

/**
 * @brief Existing Radial: center, axes, rotation, feather handles, and iso-rho lines.
 *
 * Shows the base ellipse (solid) and distinct inner/outer feather contours
 * (dashed). Coincident rhos are drawn once. No ellipse fill.
 */
[[nodiscard]] auto MakeRadialExistingOverlayDisplay(const MaskEditViewMapping& mapping,
                                                    const RadialMaskSource&    source,
                                                    const MaskOverlayStyle&    style,
                                                    const QRectF& clip) -> MaskOverlayDisplay;

/**
 * @brief Existing Linear Gradient: origin, direction, and three parallel loci.
 *
 * Guides are clipped to the photograph with Geometry crop-style dual strokes
 * and short edge grips. Ends are not joined into a kite or closed polygon.
 */
[[nodiscard]] auto MakeLinearExistingOverlayDisplay(const MaskEditViewMapping&      mapping,
                                                    const LinearGradientMaskSource& source,
                                                    const MaskOverlayStyle&         style,
                                                    const QRectF& clip) -> MaskOverlayDisplay;

#ifdef ALCEDO_ENABLE_BRUSH_MASK
/**
 * @brief Initial Brush drawing: cursor plus a temporary path through @p item_path.
 *
 * @p item_path must already be the canonical sample sequence mapped to item space.
 * This function does not resample pointer events. No area fill.
 */
[[nodiscard]] auto MakeBrushCreatingOverlayDisplay(const std::vector<QPointF>& item_path,
                                                   QPointF                     cursor_item,
                                                   float         cursor_radius_logical_px,
                                                   const QRectF& clip,
                                                   bool          erase_cursor = false)
    -> MaskOverlayDisplay;
#endif

/**
 * @brief Initial Radial drawing: selected contours and handles while the drag is open.
 */
[[nodiscard]] auto MakeRadialCreatingOverlayDisplay(const MaskEditViewMapping& mapping,
                                                    const RadialMaskSource&    source,
                                                    const MaskOverlayStyle&    style,
                                                    const QRectF& clip) -> MaskOverlayDisplay;

/**
 * @brief Initial Linear drawing: three photograph-clipped loci plus handles.
 */
[[nodiscard]] auto MakeLinearCreatingOverlayDisplay(const MaskEditViewMapping&      mapping,
                                                    const LinearGradientMaskSource& source,
                                                    const MaskOverlayStyle&         style,
                                                    const QRectF& clip) -> MaskOverlayDisplay;

[[nodiscard]] auto HitTestMaskOverlayHandle(const MaskOverlayDisplay& display, QPointF item,
                                            float hit_radius_logical_px) -> MaskOverlayHandleId;

/**
 * @brief Cursor for @p display's active handle, else its hovered handle.
 *
 * Center/origin and Brush Move handles move; rotation/direction handles
 * rotate. Radius, feather, and Gradient boundary handles resize along their
 * on-screen drag axis, quantized to the nearest of four resize cursors.
 */
[[nodiscard]] auto MaskOverlayCursorForDisplay(const MaskOverlayDisplay& display)
    -> OverlayCursor;

/**
 * @brief Axis-aligned photograph rectangle in item coordinates.
 *
 * Maps photograph UV (0,0) and (1,1) through the current view. Empty when mapping
 * is invalid.
 */
[[nodiscard]] auto PhotographItemRect(const MaskEditViewMapping& mapping) -> QRectF;

/**
 * @brief Item-space length of a ReferenceSpace radius around @p center_reference.
 *
 * Maps @p center_reference and a point one @p radius_reference_px along +X.
 * Empty when either map fails.
 */
[[nodiscard]] auto MapReferenceRadiusToItem(const MaskEditViewMapping& mapping,
                                            Vector2 center_reference, float radius_reference_px)
    -> std::optional<float>;

}  // namespace altraw

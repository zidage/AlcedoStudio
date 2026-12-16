//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <optional>

#include "edit/frame_presentation_types.hpp"

namespace alcedo::ui {

/// The magnifications of the Detail page: 100 % and 200 %.
inline constexpr int kDetailInspectMinMagnification = 1;
inline constexpr int kDetailInspectMaxMagnification = 2;

/**
 * @brief The region of the Detail page (#1490): the part of the edited photo that the
 *        view shows at 100 % or 200 %, one edited pixel on one physical screen pixel or on a
 *        square of 2 x 2 of them.
 *
 * Coordinates: image UV over the edit frame (the cropped and rotated photo, the frame of the
 * Navigator Overview and of EditorInteractionController::visibleImageRect).
 */
struct DetailInspectRegion {
  /// The request of the region: reference = the edit frame in full-resolution pixels, so x and y
  /// are pixels of the edited photo; target = one pixel for each photo pixel of the region.
  alcedo::ViewportRenderRegion region{};
  /// The center of the region after the clamp to the edit frame.
  QPointF                      center_uv{};
  /// The shown part of the photo.
  QRectF                       uv_rect{};
  /// The pixels of the rendered region: as many as the photo pixels it covers.
  QSize                        target_pixels{};
  /// The physical screen pixels of the view image: @ref target_pixels times the magnification.
  QSize                        screen_pixels{};
  /// The logical size of the view image: @ref screen_pixels divided by the device pixel ratio.
  QSizeF                       display_size{};
};

/**
 * @brief The region around @p center_uv for a pane of @p pane_size logical pixels, at
 *        @p magnification physical screen pixels for each photo pixel on each axis.
 *
 * The pane has `floor(pane × dpr)` physical pixels on each axis. The region covers
 * `floor(physical / magnification)` photo pixels, or the full extent of the edit frame where the
 * photo is smaller. Its center is clamped so that the region stays inside the edit frame; a photo
 * smaller than the region is shown whole.
 *
 * @param edit_extent The edit frame in full-resolution pixels (ResolvedRenderGeometry::edit_extent
 *        of the presented editor frame).
 * @param magnification kDetailInspectMinMagnification to kDetailInspectMaxMagnification.
 * @return nullopt for a pane smaller than one photo pixel, an empty edit frame, a ratio that is
 *         not positive and finite, a center that is not finite, or a magnification out of range.
 */
[[nodiscard]] auto ComputeDetailInspectRegion(QPointF center_uv, QSizeF pane_size,
                                              double device_pixel_ratio, QSize edit_extent,
                                              int magnification)
    -> std::optional<DetailInspectRegion>;

/**
 * @brief The center after a pan of the view image by @p delta logical pixels: the photo follows
 *        the pointer, so the center moves the other way by the photo pixels under the pointer
 *        path at @p magnification.
 *
 * The result is not clamped; @ref ComputeDetailInspectRegion clamps it. Returns @p center_uv
 * for an empty edit frame, a ratio that is not positive and finite, or a magnification out of
 * range.
 */
[[nodiscard]] auto PanDetailInspectCenter(QPointF center_uv, QPointF delta,
                                          double device_pixel_ratio, QSize edit_extent,
                                          int magnification) -> QPointF;

}  // namespace alcedo::ui

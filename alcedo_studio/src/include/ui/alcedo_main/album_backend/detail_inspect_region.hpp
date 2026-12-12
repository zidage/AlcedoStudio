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

/**
 * @brief The region of the Detail Inspect card (#1490): the part of the edited photo that the
 *        card shows at 100 %, one edited pixel on one physical screen pixel.
 *
 * Coordinates: image UV over the edit frame (the cropped and rotated photo, the frame of the
 * Navigator Overview and of EditorInteractionController::visibleImageRect).
 */
struct DetailInspectRegion {
  /// The request of the region: reference = the edit frame in full-resolution pixels, so x and y
  /// are pixels of the edited photo; target = the physical pixels of the card image.
  alcedo::ViewportRenderRegion region{};
  /// The center of the region after the clamp to the edit frame.
  QPointF                      center_uv{};
  /// The shown part of the photo.
  QRectF                       uv_rect{};
  /// The physical pixels of the card image: the pane, or less where the photo is smaller.
  QSize                        target_pixels{};
  /// The logical size of the card image: @ref target_pixels divided by the device pixel ratio.
  QSizeF                       display_size{};
};

/**
 * @brief The region at 100 % around @p center_uv for a pane of @p pane_size logical pixels.
 *
 * The region has `floor(pane × dpr)` physical pixels on each axis, or the full extent of the
 * edit frame where the photo is smaller. Its center is clamped so that the region stays inside
 * the edit frame; a photo smaller than the pane is shown whole.
 *
 * @param edit_extent The edit frame in full-resolution pixels (ResolvedRenderGeometry::edit_extent
 *        of the presented editor frame).
 * @return nullopt for an empty pane or edit frame, a ratio that is not positive and finite, or a
 *         center that is not finite.
 */
[[nodiscard]] auto ComputeDetailInspectRegion(QPointF center_uv, QSizeF pane_size,
                                              double device_pixel_ratio, QSize edit_extent)
    -> std::optional<DetailInspectRegion>;

/**
 * @brief The center after a pan of the card image by @p delta logical pixels: the photo follows
 *        the pointer, so the center moves the other way by the same count of edited pixels.
 *
 * The result is not clamped; @ref ComputeDetailInspectRegion clamps it. Returns @p center_uv
 * for an empty edit frame or a ratio that is not positive and finite.
 */
[[nodiscard]] auto PanDetailInspectCenter(QPointF center_uv, QPointF delta,
                                          double device_pixel_ratio, QSize edit_extent) -> QPointF;

}  // namespace alcedo::ui

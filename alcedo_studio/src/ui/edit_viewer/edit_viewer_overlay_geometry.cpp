//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/edit_viewer/edit_viewer_overlay_geometry.hpp"

#include <algorithm>
#include <array>
#include <cstddef>

#include "ui/edit_viewer/crop_interaction_controller.hpp"

namespace alcedo {
namespace {

auto ResolveZoomPan(const EditViewerOverlaySnapshot& snapshot) -> std::pair<float, QVector2D> {
  float     zoom = snapshot.mapping.zoom;
  QVector2D pan  = snapshot.viewer_state.view_transform.pan;
  if (snapshot.presentation_mode == FramePresentationMode::RoiFrame) {
    zoom = 1.0f;
    pan  = QVector2D(0.0f, 0.0f);
  }
  return {zoom, pan};
}

/// Order the mapped crop corners from the displayed top left for the angle badge.
/// Resize hit tests retain the stored corner indices.
auto DisplayedCropCorners(const std::array<QPointF, 4>& corners, FrameOrientation orientation)
    -> std::array<QPointF, 4> {
  constexpr std::array<std::array<std::size_t, 4>, 8> kStoredCornerAtDisplayedCorner{{
      {0, 1, 2, 3},  // Identity
      {3, 0, 1, 2},  // Rotate90Clockwise
      {2, 3, 0, 1},  // Rotate180
      {1, 2, 3, 0},  // Rotate90Counterclockwise
      {1, 0, 3, 2},  // FlipHorizontal
      {3, 2, 1, 0},  // FlipVertical
      {0, 3, 2, 1},  // Transpose
      {2, 1, 0, 3},  // Transverse
  }};
  const auto& order = kStoredCornerAtDisplayedCorner.at(static_cast<std::size_t>(orientation));
  return {corners[order[0]], corners[order[1]], corners[order[2]], corners[order[3]]};
}

}  // namespace

auto EditViewerOverlayGeometry::Build(const EditViewerOverlaySnapshot& snapshot)
    -> CropOverlayWidgetGeometry {
  CropOverlayWidgetGeometry geometry;
  if (snapshot.image_info.image_width <= 0 || snapshot.image_info.image_height <= 0) {
    return geometry;
  }

  const auto [zoom, pan] = ResolveZoomPan(snapshot);

  const auto image_top_left = ViewportMapper::ImageUvToWidgetPoint(
      QPointF(0.0, 0.0), snapshot.widget_info, snapshot.image_info, zoom, pan);
  const auto image_bottom_right = ViewportMapper::ImageUvToWidgetPoint(
      QPointF(1.0, 1.0), snapshot.widget_info, snapshot.image_info, zoom, pan);
  if (image_top_left.has_value() && image_bottom_right.has_value()) {
    geometry.image_rect       = QRectF(*image_top_left, *image_bottom_right).normalized();
    geometry.image_rect_valid = geometry.image_rect.isValid();
  }

  // Detail ROI is independent of crop overlay visibility.
  if (snapshot.detail_roi_visible && snapshot.detail_roi_uv.isValid()) {
    const QRectF roi = snapshot.detail_roi_uv.normalized();
    const std::array<QPointF, 4> roi_uv = {
        QPointF(roi.left(), roi.top()),
        QPointF(roi.right(), roi.top()),
        QPointF(roi.right(), roi.bottom()),
        QPointF(roi.left(), roi.bottom()),
    };
    bool roi_ok = true;
    for (size_t i = 0; i < roi_uv.size(); ++i) {
      const auto corner = ViewportMapper::ImageUvToWidgetPoint(
          roi_uv[i], snapshot.widget_info, snapshot.image_info, zoom, pan);
      if (!corner.has_value()) {
        roi_ok = false;
        break;
      }
      geometry.detail_roi_corners_widget[i] = *corner;
    }
    geometry.detail_roi_valid = roi_ok;
  }

  const auto& crop_state = snapshot.viewer_state.crop_overlay;
  if (!crop_state.overlay_visible) {
    return geometry;
  }

  const auto crop_corners =
      CropInteractionController::MapCropToWidget(crop_state, snapshot.mapping);
  if (!crop_corners.has_value()) {
    return geometry;
  }
  geometry.crop_corners_widget  = crop_corners->corners;
  geometry.crop_uv_to_widget    = crop_corners->uv_to_widget;
  geometry.crop_corners_valid   = true;
  geometry.angle_badge_widget   = CropGeometry::CropAngleBadgeWidgetPoint(
      DisplayedCropCorners(crop_corners->corners, snapshot.mapping.geometry.orientation));
  geometry.crop_rotation_active = snapshot.crop_rotation_active;
  geometry.crop_drag_active     = snapshot.crop_drag_active;
  const auto extent             = snapshot.mapping.geometry.full_reference_extent;
  geometry.crop_size_pixels     = {crop_state.rect.width() * extent.width,
                                   crop_state.rect.height() * extent.height};
  return geometry;
}

auto EditViewerOverlayGeometry::ComputeHover(const EditViewerOverlaySnapshot& snapshot,
                                             const CropOverlayWidgetGeometry& geometry,
                                             const QPointF& event_pos) -> EditViewerOverlayHover {
  EditViewerOverlayHover hover;
  if (snapshot.image_info.image_width <= 0 || snapshot.image_info.image_height <= 0) {
    return hover;
  }

  const auto [zoom, pan] = ResolveZoomPan(snapshot);
  hover.image_uv = ViewportMapper::WidgetPointToImageUv(event_pos, snapshot.widget_info,
                                                        snapshot.image_info, zoom, pan);
  hover.inside_image     = geometry.image_rect_valid && geometry.image_rect.contains(event_pos);

  const auto& crop_state = snapshot.viewer_state.crop_overlay;
  const bool  crop_tool  = crop_state.tool_enabled && crop_state.overlay_visible;
  // Frame controls reach past the photograph (outer edge bands, corner rotate zones), so the
  // crop hit test runs before the outside-image check.
  if (crop_tool && geometry.crop_corners_valid) {
    hover.crop_hit = CropGeometry::HitTestWidgetGeometry(geometry.crop_corners_widget, event_pos);
    hover.crop_hit.inside_crop =
        CropGeometry::IsPointInsideQuad(geometry.crop_corners_widget, event_pos);

    const auto cursor = OverlayCursorShape(CropGeometry::CursorForCropHit(hover.crop_hit));
    if (hover.crop_hit.rotate_hit) {
      hover.kind   = EditViewerOverlayHitKind::RotateZone;
      hover.cursor = cursor;
      return hover;
    }
    if (hover.crop_hit.corner_index >= 0) {
      hover.kind   = EditViewerOverlayHitKind::Corner;
      hover.cursor = cursor;
      return hover;
    }
    if (hover.crop_hit.edge != CropEdge::None) {
      hover.kind   = EditViewerOverlayHitKind::Edge;
      hover.cursor = cursor;
      return hover;
    }
    if (hover.crop_hit.inside_crop && hover.inside_image) {
      hover.kind   = EditViewerOverlayHitKind::InsideCrop;
      hover.cursor = cursor;
      return hover;
    }
  }

  if (!hover.inside_image) {
    hover.kind = EditViewerOverlayHitKind::OutsideImage;
    return hover;
  }
  if (!crop_tool || !geometry.crop_corners_valid) {
    hover.kind = EditViewerOverlayHitKind::BlankInImage;
    return hover;
  }
  hover.kind   = EditViewerOverlayHitKind::BlankInImage;
  hover.cursor = Qt::CrossCursor;
  return hover;
}

}  // namespace alcedo

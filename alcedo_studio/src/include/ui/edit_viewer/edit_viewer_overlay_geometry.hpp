//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QPointF>
#include <QRectF>
#include <QSizeF>
#include <Qt>
#include <array>
#include <optional>

#include "ui/edit_viewer/crop_geometry.hpp"
#include "ui/edit_viewer/mask_edit_geometry.hpp"
#include "ui/edit_viewer/viewer_state.hpp"
#include "ui/edit_viewer/viewport_mapper.hpp"

namespace alcedo {

struct EditViewerOverlaySnapshot {
  ViewerStateSnapshot   viewer_state{};
  ViewportWidgetInfo    widget_info{};
  // Displayed photograph size used for letterboxing (the render reference).
  ViewportImageInfo     image_info{};
  // Presented-frame mapping between item points and source reference pixels. The crop frame
  // is drawn and hit-tested through it.
  MaskEditViewMapping   mapping{};
  FramePresentationMode presentation_mode = FramePresentationMode::FullFrame;
  // Optional detail-patch / ROI bounds in source-image UV (0..1). When valid,
  // overlay drawing may show a guide rectangle independent of crop handles.
  bool                  detail_roi_visible = false;
  QRectF                detail_roi_uv      = QRectF(0.0, 0.0, 1.0, 1.0);
  // A crop rotate drag is changing the angle: the overlay adds the fine rotation grid.
  bool                  crop_rotation_active = false;
  bool                  crop_drag_active     = false;
};

struct CropOverlayWidgetGeometry {
  QRectF                 image_rect{};
  bool                   image_rect_valid    = false;
  std::array<QPointF, 4> crop_corners_widget{};
  ProjectiveTransform    crop_uv_to_widget;
  bool                   crop_corners_valid  = false;
  // Anchor of the crop angle badge (CropGeometry::CropAngleBadgeWidgetPoint).
  QPointF                angle_badge_widget{};
  bool                   crop_rotation_active = false;
  bool                   crop_drag_active     = false;
  QSizeF                 crop_size_pixels{};
  std::array<QPointF, 4> detail_roi_corners_widget{};
  bool                   detail_roi_valid    = false;
};

enum class EditViewerOverlayHitKind {
  None,
  OutsideImage,
  BlankInImage,
  InsideCrop,
  Edge,
  Corner,
  RotateZone,
};

struct EditViewerOverlayHover {
  EditViewerOverlayHitKind kind         = EditViewerOverlayHitKind::None;
  CropHitTestResult        crop_hit{};
  std::optional<QPointF>   image_uv{};
  bool                     inside_image = false;
  std::optional<Qt::CursorShape> cursor{};
};

class EditViewerOverlayGeometry {
 public:
  static auto Build(const EditViewerOverlaySnapshot& snapshot) -> CropOverlayWidgetGeometry;

  static auto ComputeHover(const EditViewerOverlaySnapshot& snapshot,
                           const CropOverlayWidgetGeometry& geometry, const QPointF& event_pos)
      -> EditViewerOverlayHover;
};

}  // namespace alcedo

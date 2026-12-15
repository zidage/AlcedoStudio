//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QColor>
#include <QPointF>
#include <QQuickItem>
#include <vector>

#include "ui/edit_viewer/crop_guide_paths.hpp"
#include "ui/edit_viewer/edit_viewer_overlay_geometry.hpp"
#include "ui/edit_viewer/mask_overlay_geometry.hpp"
#include "ui/edit_viewer/mask_overlay_layout.hpp"

namespace alcedo::editor_rhi {

class EditorInteractionController;

// Pure geometry description used by both the QSG item and overlay tests.
// Vertices are in item/logical coordinates (not physical pixels).
// All stroke content is triangle lists so D3D11 (no reliable lineWidth) matches
// OpenGL and the legacy QPainter overlay appearance.
struct OverlaySceneGeometry {
  // Triangle list (groups of 3) for the dim mask outside the crop (hole-safe).
  std::vector<QPointF> mask_triangles;
  // Outer then inner crop border strokes as triangle lists.
  std::vector<QPointF> border_outer_triangles;
  std::vector<QPointF> border_inner_triangles;
  // Edge grip and corner bracket strokes (outer thick, inner thin).
  std::vector<QPointF> grip_outer_triangles;
  std::vector<QPointF> grip_inner_triangles;
  // Composition strokes and the rotation aid's stronger thirds lines.
  std::vector<QPointF> grid_triangles;
  // Fine grid inside the frame while a rotate drag is active (thirds lines excluded).
  std::vector<QPointF> fine_grid_triangles;
  // Corner brackets drawn (one per frame corner).
  int handle_count = 0;
  // Detail ROI bounds stroke.
  std::vector<QPointF> detail_roi_triangles;
  bool has_crop = false;
  bool has_detail_roi = false;

  // Backward-compatible aliases used by earlier tests (border line pairs count).
  // Prefer the triangle fields above.
  [[nodiscard]] auto border_lines_empty() const -> bool {
    return border_outer_triangles.empty();
  }
};

/// Guide settings and current panel input used by the overlay. Pointer input comes from geometry.
struct CropGuideDisplay {
  CropGuide           guide              = CropGuide::Thirds;
  CropGuideVisibility visibility         = CropGuideVisibility::Always;
  int                 orientation        = 0;
  bool                panel_input_active = false;
};

/// Builds retained overlay primitives in logical pixels. No scene graph or GPU is required.
auto BuildOverlaySceneGeometry(const CropOverlayWidgetGeometry& geometry, bool crop_tool_visible,
                               const CropGuideDisplay& guide = {}) -> OverlaySceneGeometry;

// QQuickItem that renders crop mask/grid/handles, detail-ROI bounds, and Mask
// controls as retained QSGGeometryNode content. Photograph pixels stay in
// EditorViewportItem. The overlay accepts no pointer grab.
class EditorOverlayItem : public QQuickItem {
  Q_OBJECT
  Q_PROPERTY(EditorInteractionController* interaction READ interaction WRITE setInteraction NOTIFY
                 InteractionChanged)
  Q_PROPERTY(bool cropVisible READ cropVisible NOTIFY GeometryRevisionChanged)
  Q_PROPERTY(int geometryRevision READ geometryRevision NOTIFY GeometryRevisionChanged)
  Q_PROPERTY(int cropGuideIndex READ cropGuideIndex WRITE setCropGuideIndex NOTIFY CropGuideChanged)
  Q_PROPERTY(int cropGuideVisibility READ cropGuideVisibility WRITE setCropGuideVisibility NOTIFY
                 CropGuideChanged)
  Q_PROPERTY(int cropGuideOrientation READ cropGuideOrientation WRITE setCropGuideOrientation NOTIFY
                 CropGuideChanged)
  Q_PROPERTY(bool cropPanelInputActive READ cropPanelInputActive WRITE setCropPanelInputActive
                 NOTIFY CropGuideChanged)
  // Diagnostics for tests: rebuilds coalesce; paint updates vertices in place.
  Q_PROPERTY(int geometryRebuildCount READ geometryRebuildCount NOTIFY GeometryRevisionChanged)
  Q_PROPERTY(int paintNodeCreateCount READ paintNodeCreateCount NOTIFY GeometryRevisionChanged)
  Q_PROPERTY(int maskPaintNodeCreateCount READ maskPaintNodeCreateCount NOTIFY
                 MaskOverlayRevisionChanged)
  Q_PROPERTY(QColor maskOverlayControlColor READ maskOverlayControlColor WRITE
                 setMaskOverlayControlColor NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(QColor maskOverlayControlOutlineColor READ maskOverlayControlOutlineColor WRITE
                 setMaskOverlayControlOutlineColor NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(QColor maskOverlayInactiveColor READ maskOverlayInactiveColor WRITE
                 setMaskOverlayInactiveColor NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(qreal maskOverlayHandleRadius READ maskOverlayHandleRadius WRITE
                 setMaskOverlayHandleRadius NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(qreal maskOverlayHandleOutlineWidth READ maskOverlayHandleOutlineWidth WRITE
                 setMaskOverlayHandleOutlineWidth NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(qreal maskOverlayStrokeWidth READ maskOverlayStrokeWidth WRITE
                 setMaskOverlayStrokeWidth NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(qreal maskOverlayAntialiasWidth READ maskOverlayAntialiasWidth WRITE
                 setMaskOverlayAntialiasWidth NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(qreal maskOverlayGuideOuterWidth READ maskOverlayGuideOuterWidth WRITE
                 setMaskOverlayGuideOuterWidth NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(qreal maskOverlayGuideInnerWidth READ maskOverlayGuideInnerWidth WRITE
                 setMaskOverlayGuideInnerWidth NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(qreal maskOverlayGripOuterWidth READ maskOverlayGripOuterWidth WRITE
                 setMaskOverlayGripOuterWidth NOTIFY MaskOverlayStyleChanged)
  Q_PROPERTY(qreal maskOverlayGripInnerWidth READ maskOverlayGripInnerWidth WRITE
                 setMaskOverlayGripInnerWidth NOTIFY MaskOverlayStyleChanged)

 public:
  explicit EditorOverlayItem(QQuickItem* parent = nullptr);

  [[nodiscard]] auto interaction() const -> EditorInteractionController* { return interaction_; }
  void setInteraction(EditorInteractionController* controller);

  [[nodiscard]] auto cropGuideIndex() const -> int { return static_cast<int>(crop_guide_.guide); }
  [[nodiscard]] auto cropGuideVisibility() const -> int {
    return static_cast<int>(crop_guide_.visibility);
  }
  [[nodiscard]] auto cropGuideOrientation() const -> int { return crop_guide_.orientation; }
  [[nodiscard]] auto cropPanelInputActive() const -> bool { return crop_guide_.panel_input_active; }
  /// Update the requested overlay guide and schedule a redraw on the GUI thread.
  void               setCropGuideIndex(int index);
  /// Update the visibility rule and schedule a redraw on the GUI thread.
  void               setCropGuideVisibility(int index);
  /// Update the selected guide's orientation and schedule a redraw on the GUI thread.
  void               setCropGuideOrientation(int orientation);
  /// Report numeric or slider input from the Crop panel and schedule a redraw on the GUI thread.
  void               setCropPanelInputActive(bool active);

  [[nodiscard]] auto cropVisible() const -> bool;
  [[nodiscard]] auto geometryRevision() const -> int { return geometry_revision_; }
  [[nodiscard]] auto geometryRebuildCount() const -> int { return geometry_rebuild_count_; }
  [[nodiscard]] auto paintNodeCreateCount() const -> int { return paint_node_create_count_; }
  [[nodiscard]] auto maskPaintNodeCreateCount() const -> int {
    return mask_paint_node_create_count_;
  }

  [[nodiscard]] auto maskOverlayControlColor() const -> QColor {
    return mask_style_.control_fill;
  }
  void setMaskOverlayControlColor(const QColor& color);
  [[nodiscard]] auto maskOverlayControlOutlineColor() const -> QColor {
    return mask_style_.control_outline;
  }
  void setMaskOverlayControlOutlineColor(const QColor& color);
  [[nodiscard]] auto maskOverlayInactiveColor() const -> QColor { return mask_style_.inactive; }
  void setMaskOverlayInactiveColor(const QColor& color);
  [[nodiscard]] auto maskOverlayHandleRadius() const -> qreal {
    return static_cast<qreal>(mask_style_.handle_radius_logical_px);
  }
  void setMaskOverlayHandleRadius(qreal radius);
  [[nodiscard]] auto maskOverlayHandleOutlineWidth() const -> qreal {
    return static_cast<qreal>(mask_style_.handle_outline_width_logical_px);
  }
  void setMaskOverlayHandleOutlineWidth(qreal width);
  [[nodiscard]] auto maskOverlayStrokeWidth() const -> qreal {
    return static_cast<qreal>(mask_style_.stroke_width_logical_px);
  }
  void setMaskOverlayStrokeWidth(qreal width);
  [[nodiscard]] auto maskOverlayAntialiasWidth() const -> qreal {
    return static_cast<qreal>(mask_style_.antialias_width_logical_px);
  }
  void setMaskOverlayAntialiasWidth(qreal width);
  [[nodiscard]] auto maskOverlayGuideOuterWidth() const -> qreal {
    return static_cast<qreal>(mask_style_.guide_outer_width_logical_px);
  }
  void setMaskOverlayGuideOuterWidth(qreal width);
  [[nodiscard]] auto maskOverlayGuideInnerWidth() const -> qreal {
    return static_cast<qreal>(mask_style_.guide_inner_width_logical_px);
  }
  void setMaskOverlayGuideInnerWidth(qreal width);
  [[nodiscard]] auto maskOverlayGripOuterWidth() const -> qreal {
    return static_cast<qreal>(mask_style_.grip_outer_width_logical_px);
  }
  void setMaskOverlayGripOuterWidth(qreal width);
  [[nodiscard]] auto maskOverlayGripInnerWidth() const -> qreal {
    return static_cast<qreal>(mask_style_.grip_inner_width_logical_px);
  }
  void setMaskOverlayGripInnerWidth(qreal width);

  // Test access: last built crop scene geometry after a sync.
  [[nodiscard]] auto lastSceneGeometry() const -> const OverlaySceneGeometry& {
    return last_scene_geometry_;
  }

  /**
   * @brief Publish mapped Mask controls for the next scene-graph frame.
   *
   * @param display Item-space handles and optional creation guides. Hidden
   *        clears Mask overlay nodes. Does not lock the pipeline or read
   *        document/cache state.
   *
   * Thread: GUI. Schedules @c update(). @c updatePaintNode copies the derived
   * triangles while Qt blocks the GUI thread.
   */
  void setMaskOverlayDisplay(MaskOverlayDisplay display);
  [[nodiscard]] auto maskOverlayDisplay() const -> const MaskOverlayDisplay& {
    return mask_display_;
  }
  [[nodiscard]] auto lastMaskSceneGeometry() const -> const MaskOverlaySceneGeometry& {
    return last_mask_scene_geometry_;
  }
  [[nodiscard]] auto maskOverlayStyle() const -> const MaskOverlayStyle& { return mask_style_; }

  // Force a rebuild from the current interaction snapshot (also used by tests).
  Q_INVOKABLE void refreshFromInteraction();

 signals:
  void InteractionChanged();
  void GeometryRevisionChanged();
  void CropGuideChanged();
  void MaskOverlayRevisionChanged();
  void MaskOverlayStyleChanged();

 protected:
  auto updatePaintNode(QSGNode* old_node, UpdatePaintNodeData* data) -> QSGNode* override;
  void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;

 private:
  struct OverlayRootNode;
  void scheduleRebuildFromInteraction();
  void rebuildSceneGeometry();
  void rebuildMaskSceneGeometry();
  // Item cursor wins over the viewport HoverHandler while a Mask handle, or
  // a Crop rotate zone, is hovered or dragged; unset hands the cursor
  // back to the viewport.
  void applyOverlayCursor();
  void bindInteraction(EditorInteractionController* controller);
  void onInteractionOverlayChanged();
  /// Publish changed draw inputs and coalesce their redraw with geometry changes.
  void                         updateCropGuide();

  EditorInteractionController* interaction_ = nullptr;
  CropGuideDisplay             crop_guide_{};
  OverlaySceneGeometry last_scene_geometry_{};
  MaskOverlayDisplay mask_display_{};
  MaskOverlayStyle mask_style_ = DefaultMaskOverlayStyle();
  MaskOverlaySceneGeometry last_mask_scene_geometry_{};
  OverlayCursor overlay_cursor_ = OverlayCursor::None;
  int geometry_revision_ = 0;
  int geometry_rebuild_count_ = 0;
  int paint_node_create_count_ = 0;
  int mask_paint_node_create_count_ = 0;
  bool geometry_dirty_ = true;
  bool rebuild_scheduled_ = false;
};

}  // namespace alcedo::editor_rhi

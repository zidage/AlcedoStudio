//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/editor_rhi/editor_overlay_item.hpp"

#include "ui/editor_rhi/editor_interaction_controller.hpp"

#include <QCursor>
#include <QMetaObject>
#include <QSGGeometry>
#include <QSGGeometryNode>
#include <QSGNode>
#include <QSGVertexColorMaterial>

#include <algorithm>
#include <cmath>
#include <utility>

#include "ui/edit_viewer/crop_geometry.hpp"
#include "ui/edit_viewer/mask_overlay_geometry.hpp"
#include "ui/edit_viewer/overlay_cursor.hpp"

namespace alcedo::editor_rhi {
namespace {

constexpr int kCapSegments = 10;
constexpr float kMaskAlpha = 112.0f / 255.0f;

auto Cross(const QPointF& o, const QPointF& a, const QPointF& b) -> double {
  return (a.x() - o.x()) * (b.y() - o.y()) - (a.y() - o.y()) * (b.x() - o.x());
}

auto PolygonArea(const std::vector<QPointF>& poly) -> double {
  if (poly.size() < 3) {
    return 0.0;
  }
  double area = 0.0;
  for (size_t i = 0; i < poly.size(); ++i) {
    const QPointF& a = poly[i];
    const QPointF& b = poly[(i + 1) % poly.size()];
    area += (a.x() * b.y()) - (b.x() * a.y());
  }
  return area * 0.5;
}

// Clip a convex polygon to the half-plane where Cross(a, b, p) has the requested sign.
// keep_positive=true keeps Cross(a,b,p) >= 0 (left of directed edge a→b).
auto ClipPolygonToHalfPlane(const std::vector<QPointF>& input, const QPointF& a, const QPointF& b,
                            bool keep_positive) -> std::vector<QPointF> {
  if (input.empty()) {
    return {};
  }
  auto inside = [&](const QPointF& p) {
    const double c = Cross(a, b, p);
    return keep_positive ? (c >= -1e-9) : (c <= 1e-9);
  };
  auto intersect = [&](const QPointF& p, const QPointF& q) -> QPointF {
    const double c1 = Cross(a, b, p);
    const double c2 = Cross(a, b, q);
    const double t = c1 / (c1 - c2 + 1e-30);
    return {p.x() + t * (q.x() - p.x()), p.y() + t * (q.y() - p.y())};
  };

  std::vector<QPointF> output;
  output.reserve(input.size() + 1);
  for (size_t i = 0; i < input.size(); ++i) {
    const QPointF& cur = input[i];
    const QPointF& prev = input[(i + input.size() - 1) % input.size()];
    const bool cur_in = inside(cur);
    const bool prev_in = inside(prev);
    if (cur_in) {
      if (!prev_in) {
        output.push_back(intersect(prev, cur));
      }
      output.push_back(cur);
    } else if (prev_in) {
      output.push_back(intersect(prev, cur));
    }
  }
  return output;
}

void AppendConvexPolygonTriangles(std::vector<QPointF>& triangles,
                                  const std::vector<QPointF>& poly) {
  if (poly.size() < 3) {
    return;
  }
  // Convex poly → safe fan from vertex 0.
  for (size_t i = 1; i + 1 < poly.size(); ++i) {
    triangles.push_back(poly[0]);
    triangles.push_back(poly[i]);
    triangles.push_back(poly[i + 1]);
  }
}

// Dim = image \ crop for a convex crop. Complement of the intersection of four
// interior half-planes is the union of four exteriors. Partition into disjoint
// pieces so alpha-blended corners are not double-covered:
//   R0 = image ∩ exterior(e0)
//   Ri = image ∩ exterior(ei) ∩ interior(e0) ∩ … ∩ interior(e{i-1})
// Overlapping boundaries have measure zero and do not change final color.
void AppendDimMaskWithHole(std::vector<QPointF>& triangles, const QRectF& image,
                           const std::array<QPointF, 4>& crop_corners) {
  std::vector<QPointF> image_poly = {image.topLeft(), image.topRight(), image.bottomRight(),
                                     image.bottomLeft()};
  // Ensure CCW so interior is left of edges.
  if (PolygonArea(image_poly) < 0.0) {
    std::reverse(image_poly.begin(), image_poly.end());
  }

  // Determine crop winding: interior of crop is left of directed edges for CCW.
  std::array<QPointF, 4> ordered = crop_corners;
  double crop_area = 0.0;
  for (size_t i = 0; i < 4; ++i) {
    const QPointF& a = ordered[i];
    const QPointF& b = ordered[(i + 1) % 4];
    crop_area += (a.x() * b.y()) - (b.x() * a.y());
  }
  if (crop_area < 0.0) {
    std::reverse(ordered.begin(), ordered.end());
  }

  for (size_t i = 0; i < 4; ++i) {
    const QPointF& a = ordered[i];
    const QPointF& b = ordered[(i + 1) % 4];
    // Exterior of CCW crop edge a→b is Cross(a,b,p) < 0 (right of the edge).
    auto region = ClipPolygonToHalfPlane(image_poly, a, b, /*keep_positive=*/false);
    // Keep interiors of earlier edges so this region is disjoint from R0..R{i-1}.
    for (size_t j = 0; j < i && region.size() >= 3; ++j) {
      const QPointF& ja = ordered[j];
      const QPointF& jb = ordered[(j + 1) % 4];
      region = ClipPolygonToHalfPlane(region, ja, jb, /*keep_positive=*/true);
    }
    AppendConvexPolygonTriangles(triangles, region);
  }
}

auto PerpUnit(const QPointF& a, const QPointF& b) -> QPointF {
  const double dx = b.x() - a.x();
  const double dy = b.y() - a.y();
  const double len = std::hypot(dx, dy);
  if (len < 1e-9) {
    return {1.0, 0.0};
  }
  return {-dy / len, dx / len};
}

void AppendThickLine(std::vector<QPointF>& tris, const QPointF& a, const QPointF& b, float width) {
  const QPointF n = PerpUnit(a, b);
  const double half = static_cast<double>(width) * 0.5;
  const QPointF o = {n.x() * half, n.y() * half};
  const QPointF p0 = a + o;
  const QPointF p1 = a - o;
  const QPointF p2 = b - o;
  const QPointF p3 = b + o;
  tris.push_back(p0);
  tris.push_back(p1);
  tris.push_back(p2);
  tris.push_back(p0);
  tris.push_back(p2);
  tris.push_back(p3);
}

void AppendRoundCap(std::vector<QPointF>& tris, const QPointF& center, const QPointF& along,
                    float radius, int segments) {
  const double len = std::hypot(along.x(), along.y());
  if (len < 1e-9 || radius <= 0.0f || segments < 2) {
    return;
  }
  // `along` points outward past the endpoint. Diameter is perpendicular to that
  // direction; the arc must pass through center + dir * radius (beyond the tip).
  const QPointF dir = {along.x() / len, along.y() / len};
  const QPointF n = {-dir.y(), dir.x()};
  // Start at -n so the +π sweep goes through `dir` (outward), not through -dir
  // (which would fold the semicircle back over the stroke interior).
  const double start = std::atan2(-n.y(), -n.x());
  constexpr double kPi = 3.14159265358979323846;
  for (int i = 0; i < segments; ++i) {
    const double a0 = start + (kPi * static_cast<double>(i) / segments);
    const double a1 = start + (kPi * static_cast<double>(i + 1) / segments);
    tris.push_back(center);
    tris.push_back(QPointF(center.x() + std::cos(a0) * radius, center.y() + std::sin(a0) * radius));
    tris.push_back(QPointF(center.x() + std::cos(a1) * radius, center.y() + std::sin(a1) * radius));
  }
}

void AppendStrokeSegment(std::vector<QPointF>& tris, const QPointF& a, const QPointF& b, float width,
                         bool round_caps) {
  AppendThickLine(tris, a, b, width);
  if (round_caps) {
    const QPointF ab = b - a;
    AppendRoundCap(tris, a, a - b, width * 0.5f, kCapSegments);
    AppendRoundCap(tris, b, ab, width * 0.5f, kCapSegments);
  }
}

void AppendPolygonStroke(std::vector<QPointF>& tris, const std::array<QPointF, 4>& corners,
                         float width, bool closed) {
  const size_t n = corners.size();
  const size_t count = closed ? n : n - 1;
  for (size_t i = 0; i < count; ++i) {
    AppendStrokeSegment(tris, corners[i], corners[(i + 1) % n], width, /*round_caps=*/false);
  }
}

/// Tessellate and clip a one-logical-pixel guide stroke against the placed crop.
void AppendGuideStroke(std::vector<QPointF>& tris, const QPointF& a, const QPointF& b,
                       const std::array<QPointF, 4>& crop) {
  if (a == b) {
    return;
  }
  const QPointF    offset = PerpUnit(a, b) * 0.5;
  const std::array quad{a + offset, a - offset, b - offset, b + offset};
  if (std::all_of(quad.begin(), quad.end(), [&crop](const QPointF& point) {
        return CropGeometry::IsPointInsideQuad(crop, point);
      })) {
    tris.insert(tris.end(), {quad[0], quad[1], quad[2], quad[0], quad[2], quad[3]});
    return;
  }
  std::vector<QPointF> clipped(quad.begin(), quad.end());
  const bool           positive = Cross(crop[0], crop[1], crop[2]) > 0.0;
  for (size_t i = 0; i < crop.size(); ++i) {
    clipped = ClipPolygonToHalfPlane(clipped, crop[i], crop[(i + 1) % crop.size()], positive);
  }
  AppendConvexPolygonTriangles(tris, clipped);
}

/// Draw dashes in logical pixels, continuing the pattern across polyline segments.
void AppendDashedGuide(std::vector<QPointF>& tris, const QPointF& a, const QPointF& b,
                       const std::array<QPointF, 4>& crop, double& phase) {
  constexpr double kDash = 6.0;
  constexpr double kGap  = 4.0;
  const double dx = b.x() - a.x();
  const double dy = b.y() - a.y();
  const double len = std::hypot(dx, dy);
  if (len < 1e-6) {
    return;
  }
  const double ux = dx / len;
  const double uy = dy / len;
  constexpr double kPeriod = kDash + kGap;
  for (double start = -phase; start < len; start += kPeriod) {
    const double first = std::max(0.0, start);
    const double last  = std::min(len, start + kDash);
    if (last - first > 1e-6) {
      const QPointF p0(a.x() + ux * first, a.y() + uy * first);
      const QPointF p1(a.x() + ux * last, a.y() + uy * last);
      AppendGuideStroke(tris, p0, p1, crop);
    }
  }
  phase = std::fmod(phase + len, kPeriod);
}

/// Use the current crop placement to draw its crop-relative polylines.
void AppendCropGuide(std::vector<QPointF>& tris, CropGuide guide, int orientation,
                     const QSizeF& crop_pixels, const CropOverlayWidgetGeometry& geometry) {
  const auto& corners = geometry.crop_corners_widget;
  const auto place = [&geometry](const QPointF& point) {
    const auto widget = geometry.crop_uv_to_widget.Map({point.x(), point.y()});
    return QPointF(widget.x, widget.y);
  };
  for (const auto& path : BuildCropGuidePaths(guide, crop_pixels, orientation)) {
    auto   start = place(path.front());
    double phase = 0.0;
    for (size_t i = 1; i < path.size(); ++i) {
      const auto end = place(path[i]);
      AppendDashedGuide(tris, start, end, corners, phase);
      start = end;
    }
  }
}

void FillColoredGeometry(QSGGeometry* geometry, const std::vector<QPointF>& points,
                         const QColor& color) {
  geometry->allocate(static_cast<int>(points.size()));
  geometry->setDrawingMode(QSGGeometry::DrawTriangles);
  auto* vertices = geometry->vertexDataAsColoredPoint2D();
  const uchar r = static_cast<uchar>(color.red());
  const uchar g = static_cast<uchar>(color.green());
  const uchar b = static_cast<uchar>(color.blue());
  const uchar a = static_cast<uchar>(color.alpha());
  for (size_t i = 0; i < points.size(); ++i) {
    vertices[i].set(static_cast<float>(points[i].x()), static_cast<float>(points[i].y()), r, g, b,
                    a);
  }
  geometry->markVertexDataDirty();
}

// Update an existing node in place, or create once. Never deletes material.
void UpsertTriangleNode(QSGNode* root, QSGGeometryNode*& slot, const std::vector<QPointF>& points,
                        const QColor& color, int& create_count) {
  if (points.empty()) {
    if (slot) {
      slot->setFlag(QSGNode::OwnedByParent, false);
      root->removeChildNode(slot);
      delete slot;
      slot = nullptr;
    }
    return;
  }

  if (!slot) {
    slot = new QSGGeometryNode;
    auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(),
                                     static_cast<int>(points.size()));
    geometry->setDrawingMode(QSGGeometry::DrawTriangles);
    slot->setGeometry(geometry);
    slot->setFlag(QSGNode::OwnsGeometry);
    auto* material = new QSGVertexColorMaterial;
    slot->setMaterial(material);
    slot->setFlag(QSGNode::OwnsMaterial);
    root->appendChildNode(slot);
    ++create_count;
  }

  FillColoredGeometry(slot->geometry(), points, color);
  slot->markDirty(QSGNode::DirtyGeometry);
}

void FillPremultipliedGeometry(QSGGeometry* geometry,
                               const std::vector<alcedo::MaskOverlayVertex>& points) {
  geometry->allocate(static_cast<int>(points.size()));
  geometry->setDrawingMode(QSGGeometry::DrawTriangles);
  auto* vertices = geometry->vertexDataAsColoredPoint2D();
  for (size_t i = 0; i < points.size(); ++i) {
    vertices[i].set(points[i].x, points[i].y, points[i].r, points[i].g, points[i].b, points[i].a);
  }
  geometry->markVertexDataDirty();
}

void UpsertPremultipliedTriangleNode(QSGNode* root, QSGGeometryNode*& slot,
                                     const std::vector<alcedo::MaskOverlayVertex>& points,
                                     int& create_count) {
  if (points.empty()) {
    if (slot) {
      slot->setFlag(QSGNode::OwnedByParent, false);
      root->removeChildNode(slot);
      delete slot;
      slot = nullptr;
    }
    return;
  }

  if (!slot) {
    slot = new QSGGeometryNode;
    auto* geometry = new QSGGeometry(QSGGeometry::defaultAttributes_ColoredPoint2D(),
                                     static_cast<int>(points.size()));
    geometry->setDrawingMode(QSGGeometry::DrawTriangles);
    slot->setGeometry(geometry);
    slot->setFlag(QSGNode::OwnsGeometry);
    auto* material = new QSGVertexColorMaterial;
    slot->setMaterial(material);
    slot->setFlag(QSGNode::OwnsMaterial);
    root->appendChildNode(slot);
    ++create_count;
  }

  FillPremultipliedGeometry(slot->geometry(), points);
  slot->markDirty(QSGNode::DirtyGeometry);
}

}  // namespace

auto BuildOverlaySceneGeometry(const CropOverlayWidgetGeometry& geometry, bool crop_tool_visible,
                               const CropGuideDisplay& guide) -> OverlaySceneGeometry {
  OverlaySceneGeometry scene;

  if (geometry.detail_roi_valid) {
    scene.has_detail_roi = true;
    AppendPolygonStroke(scene.detail_roi_triangles, geometry.detail_roi_corners_widget, 1.5f,
                        /*closed=*/true);
  }

  if (!crop_tool_visible || !geometry.image_rect_valid || !geometry.crop_corners_valid) {
    return scene;
  }
  scene.has_crop = true;

  // Dim mask: hole-safe ear-clip of path-subtraction polygons (never fan a hole).
  AppendDimMaskWithHole(scene.mask_triangles, geometry.image_rect, geometry.crop_corners_widget);

  // Dual border strokes as triangles (legacy white 3.0 / dark 1.2).
  AppendPolygonStroke(scene.border_outer_triangles, geometry.crop_corners_widget, 3.0f, true);
  AppendPolygonStroke(scene.border_inner_triangles, geometry.crop_corners_widget, 1.2f, true);

  auto append_edge_grip = [&](const QPointF& a, const QPointF& b) {
    const QPointF grip_a = CropGeometry::LerpPoint(a, b, 0.38f);
    const QPointF grip_b = CropGeometry::LerpPoint(a, b, 0.62f);
    AppendStrokeSegment(scene.grip_outer_triangles, grip_a, grip_b, 5.0f, true);
    AppendStrokeSegment(scene.grip_inner_triangles, grip_a, grip_b, 2.4f, true);
  };
  append_edge_grip(geometry.crop_corners_widget[0], geometry.crop_corners_widget[1]);
  append_edge_grip(geometry.crop_corners_widget[1], geometry.crop_corners_widget[2]);
  append_edge_grip(geometry.crop_corners_widget[2], geometry.crop_corners_widget[3]);
  append_edge_grip(geometry.crop_corners_widget[3], geometry.crop_corners_widget[0]);

  const bool show_guide = guide.visibility == CropGuideVisibility::Always ||
                          (guide.visibility == CropGuideVisibility::DuringInput &&
                           (geometry.crop_drag_active || guide.panel_input_active));
  if (show_guide && !(geometry.crop_rotation_active && guide.guide == CropGuide::Thirds)) {
    AppendCropGuide(scene.grid_triangles, guide.guide, guide.orientation,
                    geometry.crop_size_pixels, geometry);
  }

  const auto crop_point = [&geometry](double u, double v) {
    const auto widget = geometry.crop_uv_to_widget.Map({u, v});
    return QPointF(widget.x, widget.y);
  };
  // Fine grid while a rotate drag is active: about kCropFineGridSpacingPx cells, each third
  // split evenly so the thirds lines stay on the grid. Thirds lines stay dashed above.
  if (geometry.crop_rotation_active) {
    const auto& c        = geometry.crop_corners_widget;
    // The reference thirds are part of the rotation aid and depend only on the placed corners.
    AppendCropGuide(scene.grid_triangles, CropGuide::Thirds, 0, QSizeF(1.0, 1.0), geometry);
    const auto  side_len = [](const QPointF& a, const QPointF& b) {
      return static_cast<float>(std::hypot(b.x() - a.x(), b.y() - a.y()));
    };
    const auto per_third = [](float length) {
      return std::max(
          2, static_cast<int>(std::lround(length / (3.0f * CropGeometry::kCropFineGridSpacingPx))));
    };
    const int split_x = per_third(side_len(c[0], c[1]));
    const int split_y = per_third(side_len(c[0], c[3]));
    const int lines_x = 3 * split_x;
    const int lines_y = 3 * split_y;
    for (int i = 1; i < lines_x; ++i) {
      if (i % split_x == 0) {
        continue;
      }
      const float t = static_cast<float>(i) / static_cast<float>(lines_x);
      AppendThickLine(scene.fine_grid_triangles, crop_point(t, 0.0), crop_point(t, 1.0), 1.0f);
    }
    for (int i = 1; i < lines_y; ++i) {
      if (i % split_y == 0) {
        continue;
      }
      const float t = static_cast<float>(i) / static_cast<float>(lines_y);
      AppendThickLine(scene.fine_grid_triangles, crop_point(0.0, t), crop_point(1.0, t), 1.0f);
    }
  }

  // Corner brackets: an L along both edges at each corner, in the edge grip style.
  for (size_t i = 0; i < geometry.crop_corners_widget.size(); ++i) {
    const auto&   c      = geometry.crop_corners_widget;
    const QPointF corner = c[i];
    const QPointF next   = c[(i + 1) % c.size()];
    const QPointF prev   = c[(i + c.size() - 1) % c.size()];
    for (const QPointF& toward : {next, prev}) {
      const QPointF edge   = toward - corner;
      const float   length = static_cast<float>(std::hypot(edge.x(), edge.y()));
      if (length <= 1e-4f) {
        continue;
      }
      const float   arm = std::min(CropGeometry::kCropCornerBracketLengthPx, length * 0.25f);
      const QPointF end = corner + (edge * (arm / length));
      AppendStrokeSegment(scene.grip_outer_triangles, corner, end, 5.0f, true);
      AppendStrokeSegment(scene.grip_inner_triangles, corner, end, 2.4f, true);
    }
    ++scene.handle_count;
  }

  (void)kMaskAlpha;
  return scene;
}

struct EditorOverlayItem::OverlayRootNode : public QSGNode {
  QSGGeometryNode* mask_node = nullptr;
  QSGGeometryNode* border_outer_node = nullptr;
  QSGGeometryNode* border_inner_node = nullptr;
  QSGGeometryNode* grip_outer_node = nullptr;
  QSGGeometryNode* grip_inner_node = nullptr;
  QSGGeometryNode* grid_node = nullptr;
  QSGGeometryNode* fine_grid_node = nullptr;
  QSGGeometryNode* detail_roi_node = nullptr;
  QSGGeometryNode* mask_handle_outline_node = nullptr;
  QSGGeometryNode* mask_handle_fill_node = nullptr;
  QSGGeometryNode* mask_connector_node = nullptr;
  QSGGeometryNode* mask_cursor_node = nullptr;
  QSGGeometryNode* mask_creation_guide_node = nullptr;
  QSGGeometryNode* mask_selected_guide_node = nullptr;
  QSGGeometryNode* mask_edge_grip_node = nullptr;
};

EditorOverlayItem::EditorOverlayItem(QQuickItem* parent) : QQuickItem(parent) {
  setFlag(ItemHasContents, true);
  setAcceptedMouseButtons(Qt::NoButton);
  setAcceptHoverEvents(false);
}

void EditorOverlayItem::setInteraction(EditorInteractionController* controller) {
  if (interaction_ == controller) {
    return;
  }
  bindInteraction(controller);
  emit InteractionChanged();
  scheduleRebuildFromInteraction();
}

auto EditorOverlayItem::cropVisible() const -> bool { return last_scene_geometry_.has_crop; }

void EditorOverlayItem::setCropGuideIndex(int index) {
  if (cropGuideIndex() != index) {
    crop_guide_.guide = static_cast<CropGuide>(index);
    updateCropGuide();
  }
}

void EditorOverlayItem::setCropGuideVisibility(int index) {
  if (cropGuideVisibility() != index) {
    crop_guide_.visibility = static_cast<CropGuideVisibility>(index);
    updateCropGuide();
  }
}

void EditorOverlayItem::setCropGuideOrientation(int orientation) {
  if (cropGuideOrientation() != orientation) {
    crop_guide_.orientation = orientation;
    updateCropGuide();
  }
}

void EditorOverlayItem::setCropPanelInputActive(bool active) {
  if (cropPanelInputActive() != active) {
    crop_guide_.panel_input_active = active;
    updateCropGuide();
  }
}

void EditorOverlayItem::updateCropGuide() {
  emit CropGuideChanged();
  scheduleRebuildFromInteraction();
}

void EditorOverlayItem::refreshFromInteraction() {
  rebuildSceneGeometry();
  // Mask scene geometry is a pure function of (mask_display_, mask_style_);
  // both owners rebuild it inline in their setters, so interaction signals
  // alone never change it. Skipping the rebuild here removes one full
  // contour/handle re-triangulation per interaction-driven refresh.
  ++geometry_revision_;
  ++geometry_rebuild_count_;
  geometry_dirty_ = true;
  rebuild_scheduled_ = false;
  emit GeometryRevisionChanged();
  update();
}

void EditorOverlayItem::scheduleRebuildFromInteraction() {
  if (rebuild_scheduled_) {
    return;
  }
  rebuild_scheduled_ = true;
  // Coalesce multi-signal bursts (view+crop+overlay) into one rebuild per event loop turn.
  QMetaObject::invokeMethod(
      this,
      [this]() {
        if (!rebuild_scheduled_) {
          return;
        }
        refreshFromInteraction();
      },
      Qt::QueuedConnection);
}

void EditorOverlayItem::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) {
  QQuickItem::geometryChange(newGeometry, oldGeometry);
  if (newGeometry.size() != oldGeometry.size()) {
    scheduleRebuildFromInteraction();
  }
}

void EditorOverlayItem::bindInteraction(EditorInteractionController* controller) {
  if (interaction_) {
    disconnect(interaction_, nullptr, this, nullptr);
  }
  interaction_ = controller;
  applyOverlayCursor();
  if (!interaction_) {
    return;
  }
  // Single slot for all geometry-affecting signals — coalesced by scheduleRebuild.
  connect(interaction_, &EditorInteractionController::overlayGeometryChanged, this,
          &EditorOverlayItem::onInteractionOverlayChanged);
  connect(interaction_, &EditorInteractionController::cropChanged, this,
          &EditorOverlayItem::onInteractionOverlayChanged);
  connect(interaction_, &EditorInteractionController::cursorChanged, this,
          &EditorOverlayItem::applyOverlayCursor);
  connect(interaction_, &EditorInteractionController::viewChanged, this,
          &EditorOverlayItem::onInteractionOverlayChanged);
  connect(interaction_, &EditorInteractionController::viewportMetricsChanged, this,
          &EditorOverlayItem::onInteractionOverlayChanged);
  connect(interaction_, &EditorInteractionController::imageGeometryChanged, this,
          &EditorOverlayItem::onInteractionOverlayChanged);
}

void EditorOverlayItem::onInteractionOverlayChanged() { scheduleRebuildFromInteraction(); }

void EditorOverlayItem::rebuildSceneGeometry() {
  if (!interaction_) {
    last_scene_geometry_ = {};
    return;
  }
  last_scene_geometry_ = BuildOverlaySceneGeometry(interaction_->overlayGeometry(),
                                                   interaction_->cropOverlayVisible(), crop_guide_);
}

void EditorOverlayItem::rebuildMaskSceneGeometry() {
  last_mask_scene_geometry_ = BuildMaskOverlaySceneGeometry(mask_display_, mask_style_);
}

void EditorOverlayItem::setMaskOverlayDisplay(MaskOverlayDisplay display) {
  mask_display_ = std::move(display);
  applyOverlayCursor();
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayRevisionChanged();
  update();
}

void EditorOverlayItem::applyOverlayCursor() {
  OverlayCursor next = MaskOverlayCursorForDisplay(mask_display_);
  // Crop reports its rotate zones through the Qt::CursorShape channel with a
  // marker shape; the bitmap cursor is shown here.
  if (next == OverlayCursor::None && interaction_ != nullptr &&
      interaction_->hasCustomCursor() &&
      interaction_->cursorShape() == static_cast<int>(kOverlayRotateCursorShape)) {
    next = OverlayCursor::Rotate;
  }
  if (next == overlay_cursor_) {
    return;
  }
  overlay_cursor_ = next;
  if (next == OverlayCursor::Rotate) {
    setCursor(OverlayRotateCursor());
  } else if (const auto shape = OverlayCursorShape(next)) {
    setCursor(*shape);
  } else {
    unsetCursor();
  }
}

void EditorOverlayItem::setMaskOverlayControlColor(const QColor& color) {
  if (mask_style_.control_fill == color) {
    return;
  }
  mask_style_.control_fill = color;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayControlOutlineColor(const QColor& color) {
  if (mask_style_.control_outline == color) {
    return;
  }
  mask_style_.control_outline = color;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayInactiveColor(const QColor& color) {
  if (mask_style_.inactive == color) {
    return;
  }
  mask_style_.inactive = color;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayHandleRadius(qreal radius) {
  const float value = static_cast<float>(radius);
  if (mask_style_.handle_radius_logical_px == value) {
    return;
  }
  mask_style_.handle_radius_logical_px = value;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayHandleOutlineWidth(qreal width) {
  const float value = static_cast<float>(width);
  if (mask_style_.handle_outline_width_logical_px == value) {
    return;
  }
  mask_style_.handle_outline_width_logical_px = value;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayStrokeWidth(qreal width) {
  const float value = static_cast<float>(width);
  if (mask_style_.stroke_width_logical_px == value) {
    return;
  }
  mask_style_.stroke_width_logical_px = value;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayAntialiasWidth(qreal width) {
  const float value = static_cast<float>(width);
  if (mask_style_.antialias_width_logical_px == value) {
    return;
  }
  mask_style_.antialias_width_logical_px = value;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayGuideOuterWidth(qreal width) {
  const float value = static_cast<float>(width);
  if (mask_style_.guide_outer_width_logical_px == value) {
    return;
  }
  mask_style_.guide_outer_width_logical_px = value;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayGuideInnerWidth(qreal width) {
  const float value = static_cast<float>(width);
  if (mask_style_.guide_inner_width_logical_px == value) {
    return;
  }
  mask_style_.guide_inner_width_logical_px = value;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayGripOuterWidth(qreal width) {
  const float value = static_cast<float>(width);
  if (mask_style_.grip_outer_width_logical_px == value) {
    return;
  }
  mask_style_.grip_outer_width_logical_px = value;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

void EditorOverlayItem::setMaskOverlayGripInnerWidth(qreal width) {
  const float value = static_cast<float>(width);
  if (mask_style_.grip_inner_width_logical_px == value) {
    return;
  }
  mask_style_.grip_inner_width_logical_px = value;
  rebuildMaskSceneGeometry();
  geometry_dirty_ = true;
  emit MaskOverlayStyleChanged();
  update();
}

auto EditorOverlayItem::updatePaintNode(QSGNode* old_node, UpdatePaintNodeData*) -> QSGNode* {
  auto* root = static_cast<OverlayRootNode*>(old_node);
  if (!root) {
    root = new OverlayRootNode;
    ++paint_node_create_count_;
  }

  if (!geometry_dirty_ && old_node) {
    return root;
  }
  geometry_dirty_ = false;

  const auto& scene = last_scene_geometry_;
  int creates = 0;

  UpsertTriangleNode(root, root->mask_node, scene.mask_triangles, QColor(0, 0, 0, 112), creates);
  UpsertTriangleNode(root, root->border_outer_node, scene.border_outer_triangles,
                     QColor(255, 255, 255, 235), creates);
  UpsertTriangleNode(root, root->border_inner_node, scene.border_inner_triangles,
                     QColor(22, 22, 22, 230), creates);
  UpsertTriangleNode(root, root->grip_outer_node, scene.grip_outer_triangles,
                     QColor(255, 255, 255, 245), creates);
  UpsertTriangleNode(root, root->grip_inner_node, scene.grip_inner_triangles,
                     QColor(28, 28, 28, 235), creates);
  UpsertTriangleNode(root, root->grid_node, scene.grid_triangles, QColor(255, 255, 255, 135),
                     creates);
  UpsertTriangleNode(root, root->fine_grid_node, scene.fine_grid_triangles,
                     QColor(255, 255, 255, 60), creates);
  UpsertTriangleNode(root, root->detail_roi_node, scene.detail_roi_triangles,
                     QColor(120, 200, 255, 200), creates);

  int mask_creates = 0;
  const auto& mask_scene = last_mask_scene_geometry_;
  UpsertPremultipliedTriangleNode(root, root->mask_handle_outline_node, mask_scene.handle_outline,
                                  mask_creates);
  UpsertPremultipliedTriangleNode(root, root->mask_handle_fill_node, mask_scene.handle_fill,
                                  mask_creates);
  UpsertPremultipliedTriangleNode(root, root->mask_connector_node, mask_scene.connectors,
                                  mask_creates);
  UpsertPremultipliedTriangleNode(root, root->mask_cursor_node, mask_scene.cursor, mask_creates);
  UpsertPremultipliedTriangleNode(root, root->mask_creation_guide_node, mask_scene.creation_guides,
                                  mask_creates);
  UpsertPremultipliedTriangleNode(root, root->mask_selected_guide_node, mask_scene.selected_guides,
                                  mask_creates);
  UpsertPremultipliedTriangleNode(root, root->mask_edge_grip_node, mask_scene.edge_grips,
                                  mask_creates);

  paint_node_create_count_ += creates;
  mask_paint_node_create_count_ += mask_creates;
  return root;
}

}  // namespace alcedo::editor_rhi

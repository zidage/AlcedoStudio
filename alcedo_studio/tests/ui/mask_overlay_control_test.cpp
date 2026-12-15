//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <QColor>
#include <QCoreApplication>
#include <QCursor>
#include <QImage>
#include <QPointF>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QVector2D>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <utility>
#include <vector>

#include "../edit/geometry/perspective_frame_test_support.hpp"
#include "edit/geometry/types.hpp"
#include "edit/mask/mask_model.hpp"
#include "ui/alcedo_main/app_theme.hpp"
#include "ui/edit_viewer/mask_edit_geometry.hpp"
#include "ui/edit_viewer/mask_overlay_geometry.hpp"
#include "ui/edit_viewer/mask_overlay_layout.hpp"
#include "ui/editor_rhi/editor_overlay_item.hpp"

namespace alcedo {
namespace {

[[nodiscard]] auto MakeMapping(int widget_w, int widget_h, int image_w, int image_h, float zoom,
                               QVector2D pan, float dpr) -> MaskEditViewMapping {
  MaskEditViewMapping mapping;
  mapping.widget     = {widget_w, widget_h, dpr};
  mapping.photograph = {image_w, image_h};
  mapping.zoom       = zoom;
  mapping.pan        = pan;
  mapping.geometry   = MaskEditGeometry::MakeIdentityPhotographGeometry(
      Extent2D{static_cast<std::uint32_t>(image_w), static_cast<std::uint32_t>(image_h)});
  return mapping;
}

[[nodiscard]] auto SampleRadial() -> RadialMaskSource {
  RadialMaskSource source;
  source.center_x      = 0.50f;
  source.center_y      = 0.50f;
  source.major_radius  = 0.28f;
  source.minor_radius  = 0.18f;
  source.rotation      = 0.35f;
  source.inner_feather = 0.25f;
  source.outer_feather = 0.20f;
  return source;
}

[[nodiscard]] auto SampleLinear() -> LinearGradientMaskSource {
  LinearGradientMaskSource source;
  source.origin_x            = 0.50f;
  source.origin_y            = 0.50f;
  source.normal_x            = 0.0f;
  source.normal_y            = 1.0f;
  source.transition_distance = 0.30f;
  return source;
}

// Independent inverse of the native Radial evaluator (not the overlay layout helper).
[[nodiscard]] auto IndependentRadialNormalized(const RadialMaskSource& source, float rho,
                                               float theta) -> Vector2 {
  const float c  = std::cos(source.rotation);
  const float s  = std::sin(source.rotation);
  const float u  = rho * std::cos(theta);
  const float v  = rho * std::sin(theta);
  const float dx = c * (u * source.major_radius) - s * (v * source.minor_radius);
  const float dy = s * (u * source.major_radius) + c * (v * source.minor_radius);
  return Vector2{source.center_x + dx, source.center_y + dy};
}

[[nodiscard]] auto IndependentRadialTheta(const RadialMaskSource& source, Vector2 normalized)
    -> float {
  const float c  = std::cos(source.rotation);
  const float s  = std::sin(source.rotation);
  const float dx = normalized.x - source.center_x;
  const float dy = normalized.y - source.center_y;
  const float u  = (c * dx + s * dy) / std::max(source.major_radius, 1.0e-6f);
  const float v  = (-s * dx + c * dy) / std::max(source.minor_radius, 1.0e-6f);
  return std::atan2(v, u);
}

[[nodiscard]] auto IndependentItemToNormalized(const MaskEditViewMapping& mapping,
                                               const QPointF&             item) -> Vector2 {
  const auto sample = MaskEditGeometry::MapItemToReference(mapping, item, true);
  EXPECT_TRUE(sample.has_value());
  return sample ? sample->normalized : Vector2{};
}

[[nodiscard]] auto IndependentMapNormalized(const MaskEditViewMapping& mapping, Vector2 normalized)
    -> QPointF {
  const Vector2 reference = MaskEditGeometry::ReferencePixelsFromNormalized(
      normalized, mapping.geometry.full_reference_extent);
  const auto item = MaskEditGeometry::MapReferenceToItem(mapping, reference);
  EXPECT_TRUE(item.has_value());
  return item.value_or(QPointF());
}

[[nodiscard]] auto PointInTriangle(const QPointF& p, const QPointF& a, const QPointF& b,
                                   const QPointF& c) -> bool {
  const auto cross = [](const QPointF& o, const QPointF& u, const QPointF& v) {
    return (u.x() - o.x()) * (v.y() - o.y()) - (u.y() - o.y()) * (v.x() - o.x());
  };
  const double c1      = cross(a, b, p);
  const double c2      = cross(b, c, p);
  const double c3      = cross(c, a, p);
  const bool   has_neg = (c1 < 0) || (c2 < 0) || (c3 < 0);
  const bool   has_pos = (c1 > 0) || (c2 > 0) || (c3 > 0);
  return !(has_neg && has_pos);
}

[[nodiscard]] auto VerticesCoverPoint(const std::vector<MaskOverlayVertex>& vertices,
                                      const QPointF&                        point) -> bool {
  for (std::size_t i = 0; i + 2 < vertices.size(); i += 3) {
    if (PointInTriangle(point, QPointF(vertices[i].x, vertices[i].y),
                        QPointF(vertices[i + 1].x, vertices[i + 1].y),
                        QPointF(vertices[i + 2].x, vertices[i + 2].y))) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] auto OverlayCoversPoint(const MaskOverlaySceneGeometry& scene, const QPointF& point)
    -> bool {
  return VerticesCoverPoint(scene.handle_fill, point) ||
         VerticesCoverPoint(scene.handle_outline, point) ||
         VerticesCoverPoint(scene.connectors, point) || VerticesCoverPoint(scene.cursor, point) ||
         VerticesCoverPoint(scene.creation_guides, point) ||
         VerticesCoverPoint(scene.selected_guides, point) ||
         VerticesCoverPoint(scene.edge_grips, point);
}

[[nodiscard]] auto MaxDistanceFrom(const std::vector<MaskOverlayVertex>& vertices,
                                   const QPointF&                        origin) -> float {
  float best = 0.0f;
  for (const auto& vertex : vertices) {
    best = std::max(best,
                    static_cast<float>(std::hypot(vertex.x - origin.x(), vertex.y - origin.y())));
  }
  return best;
}

[[nodiscard]] auto HandleById(const MaskOverlayDisplay& display, MaskOverlayHandleId id)
    -> const MaskOverlayHandle* {
  for (const auto& handle : display.handles) {
    if (handle.id == id) {
      return &handle;
    }
  }
  return nullptr;
}

struct OverlayWindow {
  QQuickWindow                   window;
  editor_rhi::EditorOverlayItem* overlay = nullptr;

  OverlayWindow() {
    window.setColor(QColor(32, 48, 64));
    window.resize(400, 300);
    overlay = new editor_rhi::EditorOverlayItem(window.contentItem());
    overlay->setWidth(400);
    overlay->setHeight(300);
    overlay->setVisible(true);
    window.show();
    const bool exposed = QTest::qWaitForWindowExposed(&window);
    EXPECT_TRUE(exposed);
  }

  void Present() {
    overlay->update();
    window.update();
    QSignalSpy spy(&window, &QQuickWindow::frameSwapped);
    if (!spy.wait(1500)) {
      QTest::qWait(80);
    }
    QCoreApplication::processEvents();
  }
};

}  // namespace

TEST(MaskOverlayControlTest, ExistingMaskEditHasControlsAndNoCoverageFill) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  const auto style   = DefaultMaskOverlayStyle();
  const auto radial  = MakeRadialExistingOverlayDisplay(mapping, SampleRadial(), style, {});
  const auto linear  = MakeLinearExistingOverlayDisplay(mapping, SampleLinear(), style, {});

  EXPECT_EQ(radial.mode, MaskOverlayMode::Existing);
  EXPECT_EQ(linear.mode, MaskOverlayMode::Existing);
  EXPECT_GE(radial.handles.size(), 3u);
  EXPECT_NE(HandleById(radial, MaskOverlayHandleId::RadialCenter), nullptr);
  EXPECT_NE(HandleById(linear, MaskOverlayHandleId::LinearOrigin), nullptr);
  EXPECT_TRUE(radial.creation_path.empty());
  EXPECT_TRUE(radial.creation_outline.empty());
#ifdef ALCEDO_ENABLE_BRUSH_MASK
  const auto brush = MakeBrushExistingOverlayDisplay(mapping, Vector2{200.0f, 150.0f}, {});
  EXPECT_EQ(brush.mode, MaskOverlayMode::Existing);
  EXPECT_NE(HandleById(brush, MaskOverlayHandleId::BrushMove), nullptr);
  EXPECT_TRUE(brush.creation_path.empty());
#endif

  const auto radial_scene = BuildMaskOverlaySceneGeometry(radial, style);
  const auto linear_scene = BuildMaskOverlaySceneGeometry(linear, style);
  EXPECT_EQ(radial_scene.coverage_fill_vertex_count, 0);
  EXPECT_EQ(radial_scene.settled_stroke_path_vertex_count, 0);
  EXPECT_TRUE(radial_scene.creation_guides.empty());
  EXPECT_GT(radial_scene.handle_count, 0);
  EXPECT_FALSE(radial_scene.handle_fill.empty());
#ifdef ALCEDO_ENABLE_BRUSH_MASK
  EXPECT_TRUE(BuildMaskOverlaySceneGeometry(brush, style).creation_guides.empty());
#endif
  EXPECT_EQ(linear_scene.coverage_fill_vertex_count, 0);

  const auto interior =
      IndependentMapNormalized(mapping, IndependentRadialNormalized(SampleRadial(), 0.40f, 1.05f));
  EXPECT_FALSE(OverlayCoversPoint(radial_scene, interior))
      << "existing Radial overlay filled coverage at " << interior.x() << "," << interior.y();

  OverlayWindow host;
  host.overlay->setMaskOverlayDisplay(radial);
  host.Present();
  const QImage grab = host.window.grabWindow();
  ASSERT_FALSE(grab.isNull());
  ASSERT_GT(grab.width(), 0);
  const qreal dpr = host.window.devicePixelRatio();
  const int px = std::clamp(static_cast<int>(std::lround(interior.x() * dpr)), 0, grab.width() - 1);
  const int py =
      std::clamp(static_cast<int>(std::lround(interior.y() * dpr)), 0, grab.height() - 1);
  const QColor sample = grab.pixelColor(px, py);
  const QColor clear  = host.window.color();
  EXPECT_LT(std::abs(sample.red() - clear.red()), 40);
  EXPECT_LT(std::abs(sample.green() - clear.green()), 40);
  EXPECT_LT(std::abs(sample.blue() - clear.blue()), 40)
      << "grabbed (" << sample.red() << "," << sample.green() << "," << sample.blue()
      << ") at interior; expected window color without Mask coverage tint";

  const auto* center = HandleById(radial, MaskOverlayHandleId::RadialCenter);
  ASSERT_NE(center, nullptr);
  const int hx =
      std::clamp(static_cast<int>(std::lround(center->item.x() * dpr)), 0, grab.width() - 1);
  const int hy =
      std::clamp(static_cast<int>(std::lround(center->item.y() * dpr)), 0, grab.height() - 1);
  const QColor handle_pixel = grab.pixelColor(hx, hy);
  EXPECT_GT(handle_pixel.red() + handle_pixel.green() + handle_pixel.blue(), 80);
}

TEST(MaskOverlayControlTest, MaskControlsUpdateWhileRenderIsHeld) {
  std::atomic<bool> render_busy{true};
  std::thread       renderer([&] {
    while (render_busy.load(std::memory_order_relaxed)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });

  const auto        mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  const auto        style   = DefaultMaskOverlayStyle();
  auto              display = MakeRadialExistingOverlayDisplay(mapping, SampleRadial(), style, {});
  ASSERT_FALSE(display.handles.empty());
  const QPointF before = display.handles.front().item;
  for (auto& handle : display.handles) {
    handle.item += QPointF(18.0, 0.0);
  }

  editor_rhi::EditorOverlayItem overlay;
  overlay.setMaskOverlayDisplay(display);
  const auto& scene = overlay.lastMaskSceneGeometry();
  EXPECT_GT(scene.handle_count, 0);
  EXPECT_EQ(scene.coverage_fill_vertex_count, 0);
  bool moved = false;
  for (const auto& vertex : scene.handle_fill) {
    if (std::abs(vertex.x - static_cast<float>(before.x() + 18.0)) < 8.0f) {
      moved = true;
      break;
    }
  }
  EXPECT_TRUE(moved);

  render_busy.store(false, std::memory_order_relaxed);
  renderer.join();
}

TEST(MaskOverlayControlTest, MaskOverlayReusesNodesForMovement) {
  OverlayWindow host;
  const auto    mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  auto          display =
      MakeRadialExistingOverlayDisplay(mapping, SampleRadial(), DefaultMaskOverlayStyle(), {});
  host.overlay->setMaskOverlayDisplay(display);
  host.Present();
  const int creates_after_first = host.overlay->maskPaintNodeCreateCount();
  ASSERT_GT(creates_after_first, 0);

  for (auto& handle : display.handles) {
    handle.item += QPointF(10.0, 6.0);
  }
  host.overlay->setMaskOverlayDisplay(display);
  host.Present();
  EXPECT_EQ(host.overlay->maskPaintNodeCreateCount(), creates_after_first);
  EXPECT_GT(host.overlay->lastMaskSceneGeometry().handle_count, 0);
}

TEST(MaskOverlayControlTest, MaskControlsRecreateAfterSceneInvalidation) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  const auto display =
      MakeLinearExistingOverlayDisplay(mapping, SampleLinear(), DefaultMaskOverlayStyle(), {});
  int handles_before  = 0;
  int vertices_before = 0;
  {
    OverlayWindow first;
    first.overlay->setMaskOverlayDisplay(display);
    first.Present();
    handles_before  = first.overlay->lastMaskSceneGeometry().handle_count;
    vertices_before = static_cast<int>(first.overlay->lastMaskSceneGeometry().handle_fill.size());
    ASSERT_GT(first.overlay->maskPaintNodeCreateCount(), 0);
    ASSERT_GT(handles_before, 0);
  }

  OverlayWindow second;
  second.overlay->setMaskOverlayDisplay(display);
  second.Present();
  EXPECT_GT(second.overlay->maskPaintNodeCreateCount(), 0);
  EXPECT_EQ(second.overlay->lastMaskSceneGeometry().handle_count, handles_before);
  EXPECT_EQ(static_cast<int>(second.overlay->lastMaskSceneGeometry().handle_fill.size()),
            vertices_before);
  EXPECT_EQ(second.overlay->lastMaskSceneGeometry().coverage_fill_vertex_count, 0);
}

TEST(MaskOverlayControlTest, MaskControlsKeepLogicalSizeAndThemeColors) {
  auto& theme = ui::AppTheme::Instance();
  theme.setCurrentThemeIndex(0);
  EXPECT_EQ(theme.maskOverlayHandleRadius(), static_cast<int>(kMaskOverlayHandleRadiusLogicalPx));
  EXPECT_NEAR(theme.maskOverlayHandleOutlineWidth(),
              static_cast<qreal>(kMaskOverlayHandleOutlineWidthLogicalPx), 1.0e-6);
  EXPECT_EQ(theme.maskOverlayHandleHitRadius(), static_cast<int>(kMaskHandleHitRadiusLogicalPx));
  EXPECT_EQ(theme.maskOverlayControlColor(), theme.textColor());
  EXPECT_EQ(theme.maskOverlayControlOutlineColor(), theme.bgCanvasColor());
  EXPECT_EQ(theme.maskOverlayInactiveColor(), theme.textMutedColor());

  MaskOverlayStyle style   = DefaultMaskOverlayStyle();
  style.control_fill       = theme.maskOverlayControlColor();
  style.control_outline    = theme.maskOverlayControlOutlineColor();
  style.inactive           = theme.maskOverlayInactiveColor();

  const auto  fit          = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  const auto  zoomed       = MakeMapping(400, 300, 400, 300, 2.0f, QVector2D(0, 0), 1.25f);
  const auto  fit_display  = MakeRadialExistingOverlayDisplay(fit, SampleRadial(), style, {});
  const auto  zoom_display = MakeRadialExistingOverlayDisplay(zoomed, SampleRadial(), style, {});
  const auto* fit_center   = HandleById(fit_display, MaskOverlayHandleId::RadialCenter);
  const auto* zoom_center  = HandleById(zoom_display, MaskOverlayHandleId::RadialCenter);
  ASSERT_NE(fit_center, nullptr);
  ASSERT_NE(zoom_center, nullptr);

  MaskOverlayDisplay fit_handle_only;
  fit_handle_only.mode        = MaskOverlayMode::Existing;
  fit_handle_only.source_kind = MaskOverlaySourceKind::Radial;
  fit_handle_only.handles.push_back(*fit_center);
  MaskOverlayDisplay zoom_handle_only   = fit_handle_only;
  zoom_handle_only.handles.front().item = zoom_center->item;

  const auto  fit_scene                 = BuildMaskOverlaySceneGeometry(fit_handle_only, style);
  const auto  zoom_scene                = BuildMaskOverlaySceneGeometry(zoom_handle_only, style);
  const float fit_span                  = MaxDistanceFrom(fit_scene.handle_fill, fit_center->item);
  const float zoom_span = MaxDistanceFrom(zoom_scene.handle_fill, zoom_center->item);
  EXPECT_NEAR(fit_span, zoom_span, 0.75f);
  EXPECT_NEAR(fit_span, style.handle_radius_logical_px, 0.75f);

  ASSERT_FALSE(fit_scene.handle_fill.empty());
  const float alpha = static_cast<float>(style.control_fill.alphaF());
  EXPECT_NEAR(fit_scene.handle_fill.front().r, style.control_fill.red() * alpha, 2.0);
  EXPECT_NEAR(fit_scene.handle_fill.front().g, style.control_fill.green() * alpha, 2.0);
  EXPECT_NEAR(fit_scene.handle_fill.front().b, style.control_fill.blue() * alpha, 2.0);

  const auto cursor_fit  = MapReferenceRadiusToItem(fit, Vector2{200.0f, 150.0f}, 40.0f);
  const auto cursor_zoom = MapReferenceRadiusToItem(zoomed, Vector2{200.0f, 150.0f}, 40.0f);
  ASSERT_TRUE(cursor_fit.has_value());
  ASSERT_TRUE(cursor_zoom.has_value());
  EXPECT_GT(*cursor_zoom, *cursor_fit);
}

TEST(MaskOverlayControlTest, DegenerateRadialProducesEmptyGeometry) {
  const auto       mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  RadialMaskSource source;
  source.major_radius = 0.0f;
  source.minor_radius = 0.0f;
  const auto display =
      MakeRadialExistingOverlayDisplay(mapping, source, DefaultMaskOverlayStyle(), {});
  EXPECT_EQ(display.mode, MaskOverlayMode::Hidden);
  const auto scene = BuildMaskOverlaySceneGeometry(display, DefaultMaskOverlayStyle());
  EXPECT_EQ(scene.handle_count, 0);
  EXPECT_TRUE(scene.handle_fill.empty());
}

TEST(MaskOverlayControlTest, RadialCreationOutlineStaysWithinChordTolerance) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  const auto source  = SampleRadial();
  const auto outline = TessellateRadialBoundaryItemPolyline(mapping, source, 1.0f, {});
  ASSERT_GE(outline.size(), 3u);
  float           max_error = 0.0f;
  constexpr float kPi       = 3.14159265358979323846f;
  for (std::size_t i = 0; i < outline.size(); ++i) {
    const QPointF a = outline[i];
    const QPointF b = outline[(i + 1) % outline.size()];
    const QPointF chord(0.5 * (a.x() + b.x()), 0.5 * (a.y() + b.y()));
    const float   t0 = IndependentRadialTheta(source, IndependentItemToNormalized(mapping, a));
    const float   t1 = IndependentRadialTheta(source, IndependentItemToNormalized(mapping, b));
    float         dt = t1 - t0;
    while (dt > kPi) {
      dt -= 2.0f * kPi;
    }
    while (dt < -kPi) {
      dt += 2.0f * kPi;
    }
    const QPointF truth = IndependentMapNormalized(
        mapping, IndependentRadialNormalized(source, 1.0f, t0 + 0.5f * dt));
    max_error = std::max(
        max_error, static_cast<float>(std::hypot(truth.x() - chord.x(), truth.y() - chord.y())));
  }
  EXPECT_LE(max_error, kMaskOverlayMaxChordDeviationLogicalPx + 0.05f);

  const auto creating =
      MakeRadialCreatingOverlayDisplay(mapping, source, DefaultMaskOverlayStyle(), {});
  EXPECT_EQ(creating.mode, MaskOverlayMode::Creating);
  EXPECT_TRUE(creating.creation_outline.empty());
  EXPECT_FALSE(creating.selected_contours.empty());
  const auto scene = BuildMaskOverlaySceneGeometry(creating, DefaultMaskOverlayStyle());
  EXPECT_EQ(scene.coverage_fill_vertex_count, 0);
  EXPECT_FALSE(scene.selected_guides.empty());
}

TEST(MaskOverlayControlTest, HiddenDisplayClearsMaskOverlayNodes) {
  OverlayWindow host;
  const auto    mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  host.overlay->setMaskOverlayDisplay(
      MakeRadialExistingOverlayDisplay(mapping, SampleRadial(), DefaultMaskOverlayStyle(), {}));
  host.Present();
  EXPECT_GT(host.overlay->lastMaskSceneGeometry().handle_count, 0);
  host.overlay->setMaskOverlayDisplay(MaskOverlayDisplay{});
  host.Present();
  EXPECT_EQ(host.overlay->lastMaskSceneGeometry().handle_count, 0);
  EXPECT_TRUE(host.overlay->lastMaskSceneGeometry().handle_fill.empty());
}

TEST(MaskOverlayControlTest, RadialSelectionShowsEllipseAndBothFeatherBoundaries) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  const auto source  = SampleRadial();
  const auto display =
      MakeRadialExistingOverlayDisplay(mapping, source, DefaultMaskOverlayStyle(), {});
  EXPECT_EQ(display.selected_contours.size(), 3u);
  EXPECT_NE(HandleById(display, MaskOverlayHandleId::RadialMajor), nullptr);
  EXPECT_NE(HandleById(display, MaskOverlayHandleId::RadialInnerFeather), nullptr);
  EXPECT_NE(HandleById(display, MaskOverlayHandleId::RadialOuterFeather), nullptr);
  const auto* inner = HandleById(display, MaskOverlayHandleId::RadialInnerFeather);
  const auto* outer = HandleById(display, MaskOverlayHandleId::RadialOuterFeather);
  ASSERT_NE(inner, nullptr);
  ASSERT_NE(outer, nullptr);
  EXPECT_EQ(inner->shape, MaskOverlayHandleShape::Ring);
  EXPECT_EQ(outer->shape, MaskOverlayHandleShape::Ring);
  EXPECT_EQ(HandleById(display, MaskOverlayHandleId::RadialMajor)->shape,
            MaskOverlayHandleShape::Disc);

  const auto scene = BuildMaskOverlaySceneGeometry(display, DefaultMaskOverlayStyle());
  EXPECT_GT(scene.selected_guide_segment_count, 0);
  EXPECT_EQ(scene.coverage_fill_vertex_count, 0);
  EXPECT_EQ(scene.closed_polygon_edge_count, 0);
  const auto interior =
      IndependentMapNormalized(mapping, IndependentRadialNormalized(source, 0.40f, 1.05f));
  EXPECT_FALSE(OverlayCoversPoint(scene, interior));
}

TEST(MaskOverlayControlTest, CoincidentRadialBoundariesKeepFeatherControlsReachable) {
  const auto       mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  RadialMaskSource source  = SampleRadial();
  source.inner_feather     = 0.0f;
  source.outer_feather     = 0.0f;
  const auto display =
      MakeRadialExistingOverlayDisplay(mapping, source, DefaultMaskOverlayStyle(), {});
  ASSERT_EQ(display.selected_contours.size(), 1u);
  EXPECT_FALSE(display.selected_contours.front().dashed);
  EXPECT_EQ(HandleById(display, MaskOverlayHandleId::RadialInnerFeather), nullptr);
  EXPECT_EQ(HandleById(display, MaskOverlayHandleId::RadialOuterFeather), nullptr);
  EXPECT_NE(HandleById(display, MaskOverlayHandleId::RadialMajor), nullptr);
  const auto scene = BuildMaskOverlaySceneGeometry(display, DefaultMaskOverlayStyle());
  EXPECT_EQ(scene.closed_polygon_edge_count, 0);
  EXPECT_GT(scene.selected_guide_segment_count, 0);
}

TEST(MaskOverlayControlTest, RadialFeatherContoursRenderDashedWithArcLengthGaps) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  const auto source  = SampleRadial();
  const auto display =
      MakeRadialExistingOverlayDisplay(mapping, source, DefaultMaskOverlayStyle(), {});
  ASSERT_EQ(display.selected_contours.size(), 3u);
  std::size_t dashed_count = 0;
  for (const auto& contour : display.selected_contours) {
    dashed_count += contour.dashed ? 1u : 0u;
  }
  EXPECT_EQ(dashed_count, 2u);

  // Densely sample the inner feather ellipse: a dashed stroke must leave some
  // samples in gaps while others land on dash segments.
  const auto scene          = BuildMaskOverlaySceneGeometry(display, DefaultMaskOverlayStyle());
  const float inner_rho     = 1.0f - source.inner_feather;
  int         covered_count = 0;
  int         gap_count     = 0;
  constexpr float kTwoPi    = 6.28318530718f;
  for (int i = 0; i < 720; ++i) {
    const float   theta = (static_cast<float>(i) / 720.0f) * kTwoPi;
    const QPointF sample =
        IndependentMapNormalized(mapping, IndependentRadialNormalized(source, inner_rho, theta));
    if (VerticesCoverPoint(scene.selected_guides, sample)) {
      ++covered_count;
    } else {
      ++gap_count;
    }
  }
  EXPECT_GT(covered_count, 0);
  EXPECT_GT(gap_count, 0);
  EXPECT_GT(scene.selected_guide_segment_count, 0);
}

TEST(MaskOverlayControlTest, GradientGuidesUseThreeParallelLinesWithoutClosedPolygon) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  const auto display =
      MakeLinearExistingOverlayDisplay(mapping, SampleLinear(), DefaultMaskOverlayStyle(), {});
  ASSERT_EQ(display.selected_guides.size(), 3u);
  EXPECT_EQ(display.edge_grips.size(), 3u);
  EXPECT_EQ(display.selected_guides[0].id, MaskOverlayHandleId::LinearStartBoundary);
  EXPECT_EQ(display.selected_guides[1].id, MaskOverlayHandleId::LinearOrigin);
  EXPECT_EQ(display.selected_guides[2].id, MaskOverlayHandleId::LinearEndBoundary);

  const auto unit = [](const QPointF& d) {
    const auto length = std::hypot(d.x(), d.y());
    EXPECT_GT(length, 1.0e-3);
    return QPointF(d.x() / length, d.y() / length);
  };
  const QPointF d0    = unit(display.selected_guides[0].b - display.selected_guides[0].a);
  const QPointF d1    = unit(display.selected_guides[1].b - display.selected_guides[1].a);
  const QPointF d2    = unit(display.selected_guides[2].b - display.selected_guides[2].a);
  const auto    cross = [](const QPointF& a, const QPointF& b) {
    return a.x() * b.y() - a.y() * b.x();
  };
  EXPECT_NEAR(cross(d0, d1), 0.0, 0.05);
  EXPECT_NEAR(cross(d1, d2), 0.0, 0.05);

  const auto scene = BuildMaskOverlaySceneGeometry(display, DefaultMaskOverlayStyle());
  EXPECT_EQ(scene.closed_polygon_edge_count, 0);
  EXPECT_EQ(scene.coverage_fill_vertex_count, 0);
  EXPECT_EQ(scene.selected_guide_segment_count, 3);
  EXPECT_FALSE(scene.edge_grips.empty());
  EXPECT_TRUE(display.creation_guides.empty());
}

TEST(MaskOverlayControlTest, GradientControlAxisIsPerpendicularAfterNonSquareMapping) {
  const auto mapping = MakeMapping(600, 400, 1200, 400, 1.0f, QVector2D(0, 0), 1.5f);
  auto       source  = SampleLinear();
  source.normal_x    = 0.6f;
  source.normal_y    = 0.8f;
  const auto display =
      MakeLinearExistingOverlayDisplay(mapping, source, DefaultMaskOverlayStyle(), {});
  ASSERT_EQ(display.selected_guides.size(), 3u);
  const auto* origin    = HandleById(display, MaskOverlayHandleId::LinearOrigin);
  const auto* boundary  = HandleById(display, MaskOverlayHandleId::LinearEndBoundary);
  const auto* direction = HandleById(display, MaskOverlayHandleId::LinearDirection);
  ASSERT_NE(origin, nullptr);
  ASSERT_NE(boundary, nullptr);
  ASSERT_NE(direction, nullptr);

  const QPointF guide       = display.selected_guides[1].b - display.selected_guides[1].a;
  const QPointF axis        = boundary->item - origin->item;
  const double  denominator = std::hypot(guide.x(), guide.y()) * std::hypot(axis.x(), axis.y());
  ASSERT_GT(denominator, 1.0e-3);
  EXPECT_NEAR(QPointF::dotProduct(guide, axis) / denominator, 0.0, 1.0e-5);

  const auto normalized = MapItemPointToLinearDirectionSample(mapping, source, direction->item);
  ASSERT_TRUE(normalized.has_value());
  const float dx = normalized->x - source.origin_x;
  const float dy = normalized->y - source.origin_y;
  EXPECT_NEAR(dx, source.normal_x, 1.0e-5f);
  EXPECT_NEAR(dy, source.normal_y, 1.0e-5f);
}

TEST(MaskOverlayControlTest, PerspectiveGradientGuidesAndHandlesStayOnSourceLoci) {
  auto               mapping = MakeMapping(640, 480, 64, 48, 1.0f, {}, 1.5f);
  constexpr Extent2D extent{64, 48};
  mapping.geometry =
      MaskEditGeometry::MakeDocumentPhotographGeometry(extent, gpu_dag_test::kTiltedFrame);
  const auto source = SampleLinear();
  const auto display =
      MakeLinearExistingOverlayDisplay(mapping, source, DefaultMaskOverlayStyle(), {});
  ASSERT_EQ(display.selected_guides.size(), 3u);
  const auto source_y = [extent](QPointF item) {
    return gpu_dag_test::InverseTiltedPosition(extent, item.x() / 10.0, item.y() / 10.0).y /
           extent.height;
  };
  for (const auto& guide : display.selected_guides) {
    const double sign = guide.id == MaskOverlayHandleId::LinearStartBoundary ? -1.0
                        : guide.id == MaskOverlayHandleId::LinearEndBoundary ? 1.0
                                                                             : 0.0;
    const double y    = source.origin_y + sign * source.transition_distance / 2.0;
    EXPECT_NEAR(source_y(guide.a), y, 1.0e-5);
    EXPECT_NEAR(source_y(guide.b), y, 1.0e-5);
    const auto* handle = HandleById(display, guide.id);
    ASSERT_NE(handle, nullptr);
    EXPECT_NEAR(source_y(handle->item), y, 1.0e-5);
  }
}

TEST(MaskOverlayControlTest, GradientBoundaryGuidesRenderDashedAndOriginStaysSolid) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  auto       display =
      MakeLinearExistingOverlayDisplay(mapping, SampleLinear(), DefaultMaskOverlayStyle(), {});
  ASSERT_EQ(display.selected_guides.size(), 3u);
  EXPECT_TRUE(display.selected_guides[0].dashed);
  EXPECT_FALSE(display.selected_guides[1].dashed);
  EXPECT_TRUE(display.selected_guides[2].dashed);

  // Grips and handles overlap the loci; drop them so only guides are sampled.
  display.edge_grips.clear();
  display.handles.clear();
  display.connectors.clear();
  const auto scene = BuildMaskOverlaySceneGeometry(display, DefaultMaskOverlayStyle());
  const auto coverage_along = [&](const MaskOverlayGuide& guide) {
    int covered = 0;
    int gaps    = 0;
    for (int i = 1; i < 400; ++i) {
      const double  t = static_cast<double>(i) / 400.0;
      const QPointF sample(guide.a.x() + (guide.b.x() - guide.a.x()) * t,
                           guide.a.y() + (guide.b.y() - guide.a.y()) * t);
      if (VerticesCoverPoint(scene.selected_guides, sample)) {
        ++covered;
      } else {
        ++gaps;
      }
    }
    return std::make_pair(covered, gaps);
  };
  const auto [start_covered, start_gaps] = coverage_along(display.selected_guides[0]);
  EXPECT_GT(start_covered, 0);
  EXPECT_GT(start_gaps, 0);
  const auto [end_covered, end_gaps] = coverage_along(display.selected_guides[2]);
  EXPECT_GT(end_covered, 0);
  EXPECT_GT(end_gaps, 0);
  const auto [origin_covered, origin_gaps] = coverage_along(display.selected_guides[1]);
  EXPECT_GT(origin_covered, 0);
  EXPECT_EQ(origin_gaps, 0);
  EXPECT_EQ(scene.selected_guide_segment_count, 3);
}

TEST(MaskOverlayControlTest, CursorFollowsHandleRoleAndDragAxis) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  auto       radial  = SampleRadial();
  radial.rotation    = 0.0f;
  auto display = MakeRadialExistingOverlayDisplay(mapping, radial, DefaultMaskOverlayStyle(), {});
  const auto cursor_for = [&](MaskOverlayHandleId hovered, MaskOverlayHandleId active) {
    display.hovered_handle = hovered;
    display.active_handle  = active;
    return MaskOverlayCursorForDisplay(display);
  };
  constexpr auto kNone = MaskOverlayHandleId::None;
  EXPECT_EQ(cursor_for(kNone, kNone), OverlayCursor::None);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::RadialCenter, kNone), OverlayCursor::Move);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::RadialRotate, kNone), OverlayCursor::Rotate);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::RadialMajor, kNone),
            OverlayCursor::ResizeHorizontal);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::RadialMinor, kNone),
            OverlayCursor::ResizeVertical);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::RadialOuterFeather, kNone),
            OverlayCursor::ResizeHorizontal);
  // A drag keeps its cursor even when the pointer hovers something else.
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::RadialCenter, MaskOverlayHandleId::RadialRotate),
            OverlayCursor::Rotate);

  radial.rotation = 0.785398f;  // 45 degrees clockwise on screen (y down).
  display = MakeRadialExistingOverlayDisplay(mapping, radial, DefaultMaskOverlayStyle(), {});
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::RadialMajor, kNone),
            OverlayCursor::ResizeDiagonalDown);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::RadialMinor, kNone),
            OverlayCursor::ResizeDiagonalUp);

  // SampleLinear's normal is +y: boundaries resize vertically.
  display = MakeLinearExistingOverlayDisplay(mapping, SampleLinear(), DefaultMaskOverlayStyle(), {});
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::LinearOrigin, kNone), OverlayCursor::Move);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::LinearDirection, kNone), OverlayCursor::Rotate);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::LinearStartBoundary, kNone),
            OverlayCursor::ResizeVertical);
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::LinearEndBoundary, kNone),
            OverlayCursor::ResizeVertical);

  display.mode = MaskOverlayMode::Hidden;
  EXPECT_EQ(cursor_for(MaskOverlayHandleId::LinearOrigin, kNone), OverlayCursor::None);
}

TEST(MaskOverlayControlTest, OverlayItemAppliesAndClearsHandleCursor) {
  const auto mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  auto       radial  = SampleRadial();
  radial.rotation    = 0.0f;
  auto display = MakeRadialExistingOverlayDisplay(mapping, radial, DefaultMaskOverlayStyle(), {});

  editor_rhi::EditorOverlayItem overlay;
  display.hovered_handle = MaskOverlayHandleId::RadialCenter;
  overlay.setMaskOverlayDisplay(display);
  EXPECT_EQ(overlay.cursor().shape(), Qt::SizeAllCursor);

  display.hovered_handle = MaskOverlayHandleId::RadialMinor;
  overlay.setMaskOverlayDisplay(display);
  EXPECT_EQ(overlay.cursor().shape(), Qt::SizeVerCursor);

  display.hovered_handle = MaskOverlayHandleId::RadialRotate;
  overlay.setMaskOverlayDisplay(display);
  EXPECT_EQ(overlay.cursor().shape(), Qt::BitmapCursor);
  EXPECT_FALSE(overlay.cursor().pixmap().isNull());

  // Leaving the handles, or hiding the overlay, hands the cursor back.
  display.hovered_handle = MaskOverlayHandleId::None;
  overlay.setMaskOverlayDisplay(display);
  EXPECT_EQ(overlay.cursor().shape(), Qt::ArrowCursor);
  display.hovered_handle = MaskOverlayHandleId::RadialCenter;
  overlay.setMaskOverlayDisplay(display);
  overlay.setMaskOverlayDisplay(MaskOverlayDisplay{});
  EXPECT_EQ(overlay.cursor().shape(), Qt::ArrowCursor);
}

#ifdef ALCEDO_ENABLE_BRUSH_MASK
TEST(MaskOverlayControlTest, MoveFrameEnclosesTranslatedPaintSupportWithFeather) {
  const auto      mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  BrushMaskSource source;
  source.placement_translation = {40.0f, 20.0f};
  source.feather_radius        = 6.0f;
  source.strokes.push_back(MakeBrushStroke(
      StrokeId{"paint.a"}, BrushStrokeMode::Paint,
      {{100.0f, 100.0f, 10.0f, 1.0f, 1.0f}, {140.0f, 110.0f, 10.0f, 0.8f, 0.5f}}));
  // Zero-strength and Erase samples must not widen the conservative frame.
  source.strokes.push_back(MakeBrushStroke(StrokeId{"faint"}, BrushStrokeMode::Paint,
                                           {{300.0f, 200.0f, 30.0f, 0.0f, 1.0f}}));
  source.strokes.push_back(MakeBrushStroke(StrokeId{"erase.b"}, BrushStrokeMode::Erase,
                                           {{500.0f, 250.0f, 40.0f, 1.0f, 1.0f}}));

  const auto display = MakeBrushMoveOverlayDisplay(mapping, source, {});
  EXPECT_EQ(display.mode, MaskOverlayMode::Existing);
  EXPECT_EQ(display.source_kind, MaskOverlaySourceKind::Brush);
  EXPECT_TRUE(display.move_frame_visible);
  ASSERT_EQ(display.handles.size(), 4u);
  for (const auto& handle : display.handles) {
    EXPECT_EQ(handle.id, MaskOverlayHandleId::BrushMove);
    EXPECT_EQ(handle.shape, MaskOverlayHandleShape::CornerTick);
  }

  // Identity mapping: image and reference pixels coincide. Expected AABB in
  // reference space: translated Paint supports expanded by feather.
  const float left   = 100.0f + 40.0f - 10.0f - 6.0f;
  const float right  = 140.0f + 40.0f + 10.0f + 6.0f;
  const float top    = 100.0f + 20.0f - 10.0f - 6.0f;
  const float bottom = 110.0f + 20.0f + 10.0f + 6.0f;
  EXPECT_NEAR(display.handles[0].item.x(), left, 0.5);
  EXPECT_NEAR(display.handles[0].item.y(), top, 0.5);
  EXPECT_NEAR(display.handles[2].item.x(), right, 0.5);
  EXPECT_NEAR(display.handles[2].item.y(), bottom, 0.5);

  const auto scene = BuildMaskOverlaySceneGeometry(display, DefaultMaskOverlayStyle());
  EXPECT_FALSE(scene.edge_grips.empty());
  EXPECT_FALSE(scene.selected_guides.empty());
  EXPECT_EQ(scene.coverage_fill_vertex_count, 0);

  // Interior and frame edges begin a move; a point outside the painted bounds
  // does not.
  const QPointF interior(0.5 * (left + right), 0.5 * (top + bottom));
  EXPECT_EQ(HitTestMaskOverlayHandle(display, interior, kMaskHandleHitRadiusLogicalPx),
            MaskOverlayHandleId::BrushMove);
  const QPointF outside(left - 60.0, top - 60.0);
  EXPECT_EQ(HitTestMaskOverlayHandle(display, outside, kMaskHandleHitRadiusLogicalPx),
            MaskOverlayHandleId::None);
}

TEST(MaskOverlayControlTest, MoveFrameWithoutPaintedCoverageKeepsSingleMoveAnchor) {
  const auto      mapping = MakeMapping(400, 300, 400, 300, 1.0f, QVector2D(0, 0), 1.0f);
  BrushMaskSource source;
  source.placement_translation = {120.0f, 80.0f};
  source.strokes.push_back(MakeBrushStroke(StrokeId{"erase"}, BrushStrokeMode::Erase,
                                           {{120.0f, 80.0f, 10.0f, 1.0f, 1.0f}}));
  const auto display = MakeBrushMoveOverlayDisplay(mapping, source, {});
  EXPECT_EQ(display.mode, MaskOverlayMode::Existing);
  EXPECT_FALSE(display.move_frame_visible);
  ASSERT_EQ(display.handles.size(), 1u);
  EXPECT_EQ(display.handles.front().id, MaskOverlayHandleId::BrushMove);
  // Identity mapping: the anchor sits at the placement translation itself.
  EXPECT_NEAR(display.handles.front().item.x(), 120.0, 0.5);
  EXPECT_NEAR(display.handles.front().item.y(), 80.0, 0.5);
}

TEST(MaskOverlayControlTest, PaintAndEraseCursorsStayDistinctFromMoveFrame) {
  const auto style  = DefaultMaskOverlayStyle();
  const auto paint  = MakeBrushCreatingOverlayDisplay({QPointF(10, 10), QPointF(20, 20)},
                                                      QPointF(30, 30), 12.0f, {}, false);
  const auto erase  = MakeBrushCreatingOverlayDisplay({}, QPointF(30, 30), 12.0f, {}, true);
  EXPECT_EQ(paint.mode, MaskOverlayMode::Creating);
  EXPECT_EQ(paint.source_kind, MaskOverlaySourceKind::Brush);
  EXPECT_TRUE(paint.cursor_visible);
  EXPECT_FALSE(paint.cursor_dashed);
  EXPECT_TRUE(erase.cursor_dashed);
  EXPECT_TRUE(paint.handles.empty());
  EXPECT_FALSE(paint.move_frame_visible);
  EXPECT_EQ(paint.creation_path.size(), 2u);

  const auto paint_scene = BuildMaskOverlaySceneGeometry(paint, style);
  const auto erase_scene = BuildMaskOverlaySceneGeometry(erase, style);
  EXPECT_FALSE(paint_scene.cursor.empty());
  EXPECT_FALSE(erase_scene.cursor.empty());
  // A dashed cursor must leave gaps: some ring samples carry no triangles.
  int covered = 0;
  int gapped  = 0;
  constexpr float kTwoPi = 6.28318530718f;
  for (int i = 0; i < 360; ++i) {
    const float   t = (static_cast<float>(i) / 360.0f) * kTwoPi;
    const QPointF ring(30.0 + 12.0 * std::cos(t), 30.0 + 12.0 * std::sin(t));
    if (VerticesCoverPoint(erase_scene.cursor, ring)) {
      ++covered;
    } else {
      ++gapped;
    }
  }
  EXPECT_GT(covered, 0);
  EXPECT_GT(gapped, 0);
}
#endif

}  // namespace alcedo

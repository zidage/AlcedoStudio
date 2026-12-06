//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/editor_navigator_item.hpp"

#include <qqml.h>

#include <QPainter>
#include <QPen>
#include <cmath>
#include <cstring>
#include <utility>

#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"
#include "ui/alcedo_main/album_backend/editor_scope_controller.hpp"

namespace alcedo::ui {
namespace {

// The live sample's crosshair over the Overview: 1 px dashes, 2 px on and 3 px off.
constexpr qreal kProbeCrosshairAlpha = 0.55;

}  // namespace

EditorNavigatorItem::EditorNavigatorItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
  setAntialiasing(false);
  setImplicitWidth(240);
  setImplicitHeight(160);
}

void EditorNavigatorItem::RegisterQmlType() {
  qmlRegisterType<EditorNavigatorItem>("Alcedo.Main", 1, 0, "EditorNavigatorItem");
}

auto EditorNavigatorItem::image_aspect() const -> qreal {
  if (image_.isNull() || image_.height() <= 0) {
    return 0.0;
  }
  return static_cast<qreal>(image_.width()) / static_cast<qreal>(image_.height());
}

void EditorNavigatorItem::set_controller(QObject* controller) {
  if (controller_ == controller) {
    return;
  }
  auto* typed_controller = qobject_cast<EditorScopeController*>(controller);
  bind_controller(typed_controller);
  controller_ = typed_controller;
  emit ControllerChanged();
  sync_snapshot();
}

auto EditorNavigatorItem::probe_model() const -> QObject* { return probe_model_.data(); }

void EditorNavigatorItem::set_probe_model(QObject* model) {
  auto* typed_model = qobject_cast<EditorColorProbeModel*>(model);
  if (probe_model_.data() == typed_model) {
    return;
  }
  if (probe_connection_) {
    QObject::disconnect(probe_connection_);
    probe_connection_ = {};
  }
  probe_model_ = typed_model;
  if (typed_model != nullptr) {
    probe_connection_ =
        connect(typed_model, &EditorColorProbeModel::SamplesChanged, this, [this] { update(); });
  }
  emit ProbeModelChanged();
  update();
}

void EditorNavigatorItem::set_probe_ring_color(const QColor& color) {
  if (probe_style_.ring == color) {
    return;
  }
  probe_style_.ring = color;
  emit ProbeStyleChanged();
  update();
}

void EditorNavigatorItem::set_probe_outline_color(const QColor& color) {
  if (probe_style_.outline == color) {
    return;
  }
  probe_style_.outline = color;
  emit ProbeStyleChanged();
  update();
}

void EditorNavigatorItem::set_probe_font(const QFont& font) {
  if (probe_style_.font == font) {
    return;
  }
  probe_style_.font = font;
  emit ProbeStyleChanged();
  update();
}

void EditorNavigatorItem::bind_controller(EditorScopeController* controller) {
  if (snapshot_connection_) {
    QObject::disconnect(snapshot_connection_);
    snapshot_connection_ = {};
  }
  if (controller_destroyed_connection_) {
    QObject::disconnect(controller_destroyed_connection_);
    controller_destroyed_connection_ = {};
  }
  scope_controller_ = controller;
  if (!scope_controller_) {
    return;
  }
  // The Overview is that of side A (#1379): the box and the divider are drawn on slot 0.
  snapshot_connection_ = connect(scope_controller_, &EditorScopeController::SlotSnapshotChanged,
                                 this, [this](int slot) {
                                   if (slot == EditorScopeController::kPrimarySlot) {
                                     sync_snapshot();
                                   }
                                 });
  controller_destroyed_connection_ = connect(scope_controller_, &QObject::destroyed, this, [this] {
    controller_                      = nullptr;
    scope_controller_                = nullptr;
    snapshot_connection_             = {};
    controller_destroyed_connection_ = {};
    sync_snapshot();
    emit ControllerChanged();
  });
}

void EditorNavigatorItem::sync_snapshot() {
  QImage next;
  if (scope_controller_ != nullptr &&
      scope_controller_->has_plot(alcedo::ScopeType::Overview,
                                  EditorScopeController::kPrimarySlot)) {
    const auto& overview =
        scope_controller_->snapshot_view(EditorScopeController::kPrimarySlot).overview;
    if (overview.width > 0 && overview.height > 0 &&
        overview.rgba.size() >=
            static_cast<size_t>(overview.width) * static_cast<size_t>(overview.height) * 4U) {
      // Bytes R, G, B, A with alpha 255; the copy owns its pixels.
      next                   = QImage(overview.width, overview.height, QImage::Format_RGBA8888);
      const size_t row_bytes = static_cast<size_t>(overview.width) * 4U;
      for (int y = 0; y < overview.height; ++y) {
        std::memcpy(next.scanLine(y), overview.rgba.data() + static_cast<size_t>(y) * row_bytes,
                    row_bytes);
      }
    }
  }
  const bool had_data = !image_.isNull();
  if (next.isNull() && !had_data) {
    return;
  }
  image_ = std::move(next);
  update_image_rect();
  emit ImageChanged();
  update();
}

void EditorNavigatorItem::geometryChange(const QRectF& new_geometry, const QRectF& old_geometry) {
  QQuickPaintedItem::geometryChange(new_geometry, old_geometry);
  update_image_rect();
}

void EditorNavigatorItem::update_image_rect() {
  QRectF next;
  if (!image_.isNull() && width() > 0.0 && height() > 0.0) {
    const qreal aspect = image_aspect();
    qreal       w      = width();
    qreal       h      = w / aspect;
    if (h > height()) {
      h = height();
      w = h * aspect;
    }
    next = QRectF((width() - w) * 0.5, (height() - h) * 0.5, w, h);
  }
  if (next == image_rect_) {
    return;
  }
  image_rect_ = next;
  emit ImageRectChanged();
}

void EditorNavigatorItem::paint(QPainter* painter) {
  if (image_.isNull() || image_rect_.isEmpty()) {
    return;
  }
  painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
  painter->drawImage(image_rect_, image_);
  paint_probe_markers(painter);
}

void EditorNavigatorItem::paint_probe_markers(QPainter* painter) const {
  if (probe_model_.isNull()) {
    return;
  }
  // The Overview is that of photo slot 0; the points are the same in both slots.
  const auto markers =
      scope_probe::MarkersOfPoints(*probe_model_, EditorScopeController::kPrimarySlot);
  if (markers.empty()) {
    return;
  }
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  for (const auto& marker : markers) {
    const QPointF point = scope_probe::NavigatorPoint(image_rect_, marker.u, marker.v);
    if (marker.live) {
      QColor line = probe_style_.ring;
      line.setAlphaF(static_cast<float>(kProbeCrosshairAlpha));
      QPen pen(line, 1.0);
      pen.setDashPattern({2.0, 3.0});
      painter->setOpacity(1.0);
      painter->setPen(pen);
      painter->setClipRect(image_rect_);
      const qreal x = std::round(point.x()) + 0.5;
      const qreal y = std::round(point.y()) + 0.5;
      painter->drawLine(QPointF(x, image_rect_.top()), QPointF(x, image_rect_.bottom()));
      painter->drawLine(QPointF(image_rect_.left(), y), QPointF(image_rect_.right(), y));
      painter->setClipping(false);
      scope_probe::PaintLiveRing(painter, point, probe_style_);
    } else {
      painter->setOpacity(marker.outside ? scope_probe::kOutsideOpacity : 1.0);
      scope_probe::PaintPinBadge(painter, point, marker.number, probe_style_);
    }
  }
  painter->restore();
}

}  // namespace alcedo::ui

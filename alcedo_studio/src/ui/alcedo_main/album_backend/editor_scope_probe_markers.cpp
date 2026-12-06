//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/editor_scope_probe_markers.hpp"

#include <QPainter>
#include <QPen>
#include <algorithm>
#include <cmath>
#include <utility>

#include "ui/alcedo_main/album_backend/editor_color_probe_model.hpp"

namespace alcedo::ui::scope_probe {
namespace {

// Histogram: the lowest bracket row sits this far above the baseline; each next row is one
// pitch higher.
constexpr qreal kHistogramRowInset = 6.0;
constexpr qreal kHistogramRowPitch = 14.0;
// Live ring: radius, line, and halo.
constexpr qreal kLiveRingRadius    = 5.5;
constexpr qreal kLiveRingWidth     = 1.5;
constexpr qreal kLiveHaloWidth     = 3.0;
constexpr qreal kLiveHaloAlpha     = 0.6;
constexpr qreal kPinBadgeLineWidth = 1.5;

auto            MarkerOf(const EditorColorProbeModel::Sample& sample, int slot) -> Marker {
  const auto& value = sample.values[static_cast<std::size_t>(slot)];
  Marker      marker;
  marker.number  = sample.point.number;
  marker.live    = sample.point.number == EditorColorProbeModel::kLiveNumber;
  marker.outside = value.outside;
  marker.u       = sample.point.u;
  marker.v       = sample.point.v;
  marker.value   = value.value;
  marker.column  = value.column;
  return marker;
}

auto Markers(const EditorColorProbeModel& model, int slot, bool with_value_only)
    -> std::vector<Marker> {
  std::vector<Marker> markers;
  if (slot < 0 || slot >= EditorColorProbeModel::kPhotoSlotCount) {
    return markers;
  }
  const auto add = [&markers, slot, with_value_only](const EditorColorProbeModel::Sample& sample) {
    if (!with_value_only || sample.values[static_cast<std::size_t>(slot)].valid) {
      markers.push_back(MarkerOf(sample, slot));
    }
  };
  for (const auto& pin : model.pins()) {
    add(pin);
  }
  if (model.live_sample()) {
    add(*model.live_sample());
  }
  return markers;
}

/// The center of cell @p index of @p count cells over [@p start, @p start + @p length].
auto CellCenter(qreal start, qreal length, int index, int count) -> qreal {
  return start + (static_cast<qreal>(index) + 0.5) / static_cast<qreal>(count) * length;
}

}  // namespace

auto MarkersWithValue(const EditorColorProbeModel& model, int slot) -> std::vector<Marker> {
  return Markers(model, slot, true);
}

auto MarkersOfPoints(const EditorColorProbeModel& model, int slot) -> std::vector<Marker> {
  return Markers(model, slot, false);
}

auto HistogramX(const QRectF& plot, float value, int bins) -> qreal {
  if (bins <= 1) {
    return plot.left();
  }
  const int bin = alcedo::ScopeBinOf(value, bins);
  return plot.left() + static_cast<qreal>(bin) / static_cast<qreal>(bins - 1) * plot.width();
}

auto HistogramRowY(const QRectF& plot, int row) -> qreal {
  return plot.bottom() - kHistogramRowInset - static_cast<qreal>(row) * kHistogramRowPitch;
}

auto WaveformPoint(const QRectF& plot, float column, float value, int columns, int rows)
    -> QPointF {
  if (columns <= 0 || rows <= 0) {
    return plot.bottomLeft();
  }
  const int cell_column = alcedo::ScopeBinOf(column, columns);
  const int cell_row    = rows - 1 - alcedo::ScopeBinOf(value, rows);
  return {CellCenter(plot.left(), plot.width(), cell_column, columns),
          CellCenter(plot.top(), plot.height(), cell_row, rows)};
}

auto ParadePoint(const QRectF& plot, int channel, float column, float value, int channel_columns,
                 int rows) -> QPointF {
  if (channel_columns <= 0 || rows <= 0) {
    return plot.bottomLeft();
  }
  const int columns = 3 * channel_columns;
  const int cell_column =
      std::clamp(channel, 0, 2) * channel_columns + alcedo::ScopeBinOf(column, channel_columns);
  const int cell_row = rows - 1 - alcedo::ScopeBinOf(value, rows);
  return {CellCenter(plot.left(), plot.width(), cell_column, columns),
          CellCenter(plot.top(), plot.height(), cell_row, rows)};
}

auto VectorscopePoint(const QRectF& square, float cb, float cr, int size, int gain) -> QPointF {
  if (size <= 0) {
    return square.center();
  }
  const auto  cell   = alcedo::ScopeVectorscopeCell(cb, cr, size);
  // The plot draws the middle size / gain cells over the square.
  const qreal cells  = static_cast<qreal>(size);
  const qreal shown  = cells / static_cast<qreal>(gain >= 2 ? 2 : 1);
  const qreal offset = (cells - shown) / 2.0;
  const qreal scale  = square.width() / shown;
  return {square.left() + (static_cast<qreal>(cell[0]) + 0.5 - offset) * scale,
          square.top() + (static_cast<qreal>(cell[1]) + 0.5 - offset) * scale};
}

auto NavigatorPoint(const QRectF& image_rect, float u, float v) -> QPointF {
  return {image_rect.left() + static_cast<qreal>(u) * image_rect.width(),
          image_rect.top() + static_cast<qreal>(v) * image_rect.height()};
}

void PaintLiveRing(QPainter* painter, const QPointF& center, const Style& style) {
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  painter->setBrush(Qt::NoBrush);
  QColor halo = style.outline;
  halo.setAlphaF(static_cast<float>(kLiveHaloAlpha));
  painter->setPen(QPen(halo, kLiveHaloWidth));
  painter->drawEllipse(center, kLiveRingRadius, kLiveRingRadius);
  painter->setPen(QPen(style.ring, kLiveRingWidth));
  painter->drawEllipse(center, kLiveRingRadius, kLiveRingRadius);
  painter->restore();
}

void PaintPinBadge(QPainter* painter, const QPointF& center, int number, const Style& style) {
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  painter->setRenderHint(QPainter::TextAntialiasing, true);
  painter->setPen(QPen(style.ring, kPinBadgeLineWidth));
  painter->setBrush(style.outline);
  painter->drawEllipse(center, kPinBadgeRadius, kPinBadgeRadius);
  painter->setFont(style.font);
  painter->setPen(style.ring);
  const QRectF box(center.x() - kPinBadgeRadius, center.y() - kPinBadgeRadius,
                   2.0 * kPinBadgeRadius, 2.0 * kPinBadgeRadius);
  painter->drawText(box, Qt::AlignCenter, QString::number(number));
  painter->restore();
}

void PaintDot(QPainter* painter, const QPointF& center, const QColor& fill, bool live, qreal radius,
              const Style& style) {
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  painter->setPen(live ? QPen(style.ring, 1.25) : QPen(style.outline, 1.0));
  painter->setBrush(fill);
  painter->drawEllipse(center, radius, radius);
  painter->restore();
}

auto SampleColor(const alcedo::ScopeProbeValue& value) -> QColor {
  const auto code = [](float component) {
    return static_cast<int>(std::lround(std::clamp(component, 0.0f, 1.0f) * 255.0f));
  };
  return QColor(code(value.red), code(value.green), code(value.blue));
}

auto LineShape(const QPointF& a, const QPointF& b, const QPen& pen, qreal opacity,
               const QRectF& clip) -> Shape {
  Shape shape;
  shape.kind    = Shape::Kind::kLine;
  shape.a       = a;
  shape.b       = b;
  shape.pen     = pen;
  shape.opacity = opacity;
  shape.clip    = clip;
  return shape;
}

auto DotShape(const QPointF& center, const QColor& fill, bool live, qreal radius, qreal opacity,
              const QRectF& clip) -> Shape {
  Shape shape;
  shape.kind    = Shape::Kind::kDot;
  shape.a       = center;
  shape.fill    = fill;
  shape.live    = live;
  shape.radius  = radius;
  shape.opacity = opacity;
  shape.clip    = clip;
  return shape;
}

auto LiveRingShape(const QPointF& center, qreal opacity, const QRectF& clip) -> Shape {
  Shape shape;
  shape.kind    = Shape::Kind::kLiveRing;
  shape.a       = center;
  shape.opacity = opacity;
  shape.clip    = clip;
  return shape;
}

auto PinBadgeShape(const QPointF& center, int number, qreal opacity, const QRectF& clip) -> Shape {
  Shape shape;
  shape.kind    = Shape::Kind::kPinBadge;
  shape.a       = center;
  shape.number  = number;
  shape.opacity = opacity;
  shape.clip    = clip;
  return shape;
}

void PaintShapes(QPainter* painter, const Shapes& shapes, const Style& style) {
  for (const auto& shape : shapes) {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setOpacity(shape.opacity);
    if (!shape.clip.isNull()) {
      // Intersect: the painter of a partial repaint is already clipped to the repainted area.
      painter->setClipRect(shape.clip, Qt::IntersectClip);
    }
    switch (shape.kind) {
      case Shape::Kind::kLine:
        painter->setPen(shape.pen);
        painter->drawLine(shape.a, shape.b);
        break;
      case Shape::Kind::kDot:
        PaintDot(painter, shape.a, shape.fill, shape.live, shape.radius, style);
        break;
      case Shape::Kind::kLiveRing:
        PaintLiveRing(painter, shape.a, style);
        break;
      case Shape::Kind::kPinBadge:
        PaintPinBadge(painter, shape.a, shape.number, style);
        break;
    }
    painter->restore();
  }
}

auto ShapesBounds(const Shapes& shapes) -> QRectF {
  // Room for antialiasing around each shape.
  constexpr qreal kMargin = 2.0;
  QRectF          bounds;
  for (const auto& shape : shapes) {
    qreal reach = 0.0;
    switch (shape.kind) {
      case Shape::Kind::kLine:
        reach = std::max<qreal>(shape.pen.widthF(), 1.0) / 2.0;
        break;
      case Shape::Kind::kDot:
        reach = shape.radius + 1.25;
        break;
      case Shape::Kind::kLiveRing:
        reach = kLiveRingRadius + kLiveHaloWidth / 2.0;
        break;
      case Shape::Kind::kPinBadge:
        reach = kPinBadgeRadius + kPinBadgeLineWidth / 2.0;
        break;
    }
    reach += kMargin;
    const QPointF end  = shape.kind == Shape::Kind::kLine ? shape.b : shape.a;
    QRectF        area = QRectF(shape.a, end).normalized().adjusted(-reach, -reach, reach, reach);
    if (!shape.clip.isNull()) {
      area = area.intersected(shape.clip.adjusted(-kMargin, -kMargin, kMargin, kMargin));
    }
    if (!area.isEmpty()) {
      bounds = bounds.united(area);
    }
  }
  return bounds;
}

ProbeOverlayItem::ProbeOverlayItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
  setOpaquePainting(false);
  setAntialiasing(false);
}

void ProbeOverlayItem::SetShapes(Shapes shapes) {
  if (shapes == shapes_) {
    return;
  }
  const QRectF dirty = ShapesBounds(shapes_).united(ShapesBounds(shapes));
  shapes_            = std::move(shapes);
  if (!dirty.isNull()) {
    update(dirty.toAlignedRect());
  }
}

void ProbeOverlayItem::SetStyle(const Style& style) {
  if (style.ring == style_.ring && style.outline == style_.outline &&
      style.channels == style_.channels && style.font == style_.font) {
    return;
  }
  style_ = style;
  update();
}

void ProbeOverlayItem::paint(QPainter* painter) { PaintShapes(painter, shapes_, style_); }

}  // namespace alcedo::ui::scope_probe

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/editor_scope_probe_markers.hpp"

#include <QPainter>
#include <QPen>
#include <algorithm>
#include <cmath>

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

}  // namespace alcedo::ui::scope_probe

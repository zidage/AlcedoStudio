//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/plot_pane/plot_probe_layer.hpp"

#include <QVariantMap>
#include <algorithm>
#include <utility>
#include <vector>

#include "ui/alcedo_main/plot_pane/plot_primitives.hpp"

namespace alcedo::ui {
namespace plot_probe {

auto LineValueAt(const QList<QPointF>& line, double x) -> double {
  if (line.isEmpty()) {
    return x;
  }
  if (x <= line.front().x()) {
    return line.front().y();
  }
  if (x >= line.back().x()) {
    return line.back().y();
  }
  const auto after =
      std::upper_bound(line.begin(), line.end(), x,
                       [](double value, const QPointF& point) { return value < point.x(); });
  const QPointF& high = *after;
  const QPointF& low  = *(after - 1);
  const double   span = high.x() - low.x();
  if (span <= 0.0) {
    return high.y();
  }
  return low.y() + (x - low.x()) / span * (high.y() - low.y());
}

auto CurvePoint(double input, int curve_channel, const QList<QPointF>& rgb_line,
                const QList<QPointF>& channel_line) -> QPointF {
  const double rgb_output = LineValueAt(rgb_line, input);
  if (curve_channel <= 0 || curve_channel > 3) {
    return {input, rgb_output};
  }
  return {rgb_output, LineValueAt(channel_line, rgb_output)};
}

auto ShownChannels(int curve_channel) -> std::vector<int> {
  if (curve_channel >= 1 && curve_channel <= 3) {
    return {curve_channel - 1};
  }
  return {0, 1, 2};
}

}  // namespace plot_probe

namespace {

// Shapes of the scope markers (editor_scope_probe_markers.cpp, the mock of #1388).
constexpr float kDotRadius      = 3.2f;
constexpr float kLiveRimWidth   = 1.25f;
constexpr float kPinRimWidth    = 1.0f;
constexpr float kGuideWidth     = 1.0f;
constexpr float kGuideDash      = 2.0f;
constexpr float kGuideGap       = 3.0f;
constexpr qreal kGuideAlpha     = 0.6;
constexpr float kBadgeRadius    = 7.0f;
constexpr float kBadgeLineWidth = 1.5f;
constexpr qreal kBadgeOffsetX   = -12.0;
constexpr qreal kBadgeOffsetY   = -10.0;

const QString   kCurveKeys[3]   = {QStringLiteral("curveRed"), QStringLiteral("curveGreen"),
                                   QStringLiteral("curveBlue")};

/// A sample with curve inputs, at its marked channels on the plot.
struct CurveMarker {
  int                  number = 0;
  bool                 live   = false;
  std::array<float, 3> input{};
};

auto CurveMarkers(const QVariantList& samples) -> std::vector<CurveMarker> {
  std::vector<CurveMarker> markers;
  for (const QVariant& entry : samples) {
    const QVariantMap map = entry.toMap();
    if (!map.value(QStringLiteral("curveValid")).toBool()) {
      continue;
    }
    CurveMarker marker;
    marker.number = map.value(QStringLiteral("number")).toInt();
    marker.live   = map.value(QStringLiteral("live")).toBool();
    for (int channel = 0; channel < 3; ++channel) {
      marker.input[static_cast<size_t>(channel)] = map.value(kCurveKeys[channel]).toFloat();
    }
    markers.push_back(marker);
  }
  return markers;
}

auto WithAlpha(QColor color, qreal alpha) -> QColor {
  color.setAlphaF(static_cast<float>(color.alphaF() * alpha));
  return color;
}

}  // namespace

PlotProbeLayer::PlotProbeLayer(QObject* parent) : PlotLayer(parent) {}

void PlotProbeLayer::set_samples(const QVariantList& samples) {
  if (SetContent(samples_, samples)) {
    emit samplesChanged();
  }
}

void PlotProbeLayer::set_channel(int channel) {
  if (SetContent(channel_, std::clamp(channel, 0, 3))) {
    emit channelChanged();
  }
}

void PlotProbeLayer::set_rgb_line(const QList<QPointF>& line) {
  if (SetContent(rgb_line_, line)) {
    emit linesChanged();
  }
}

void PlotProbeLayer::set_channel_line(const QList<QPointF>& line) {
  if (SetContent(channel_line_, line)) {
    emit linesChanged();
  }
}

void PlotProbeLayer::set_ring_color(const QColor& color) {
  if (SetContent(ring_color_, color)) {
    emit styleChanged();
  }
}

void PlotProbeLayer::set_outline_color(const QColor& color) {
  if (SetContent(outline_color_, color)) {
    emit styleChanged();
  }
}

void PlotProbeLayer::set_red_color(const QColor& color) { SetChannelColor(0, color); }

void PlotProbeLayer::set_green_color(const QColor& color) { SetChannelColor(1, color); }

void PlotProbeLayer::set_blue_color(const QColor& color) { SetChannelColor(2, color); }

void PlotProbeLayer::set_label_font(const QFont& font) {
  if (SetContent(label_font_, font)) {
    emit styleChanged();
  }
}

void PlotProbeLayer::SetChannelColor(int index, const QColor& color) {
  if (SetContent(channel_colors_[static_cast<size_t>(index)], color)) {
    emit styleChanged();
  }
}

void PlotProbeLayer::AppendGeometry(const PlotViewTransform& view,
                                    PlotLayerGeometry&       geometry) const {
  geometry.label_font  = label_font_;
  geometry.label_color = ring_color_;
  const auto markers   = CurveMarkers(samples_);
  if (markers.empty()) {
    return;
  }
  const QRectF& plot     = view.item_rect();
  const auto    channels = plot_probe::ShownChannels(channel_);

  struct Placed {
    const CurveMarker*                   marker = nullptr;
    std::vector<std::pair<int, QPointF>> dots;  // channel, item point
  };
  std::vector<Placed> placed;
  placed.reserve(markers.size());
  for (const auto& marker : markers) {
    Placed entry{&marker, {}};
    for (const int channel : channels) {
      const QPointF data = plot_probe::CurvePoint(marker.input[static_cast<size_t>(channel)],
                                                  channel_, rgb_line_, channel_line_);
      const QPointF item = view.ToItem(data);
      if (plot.contains(item)) {
        entry.dots.emplace_back(channel, item);
      }
    }
    placed.push_back(std::move(entry));
  }

  // The guides of the live sample, under every dot.
  for (const auto& entry : placed) {
    if (!entry.marker->live) {
      continue;
    }
    for (const auto& [channel, item] : entry.dots) {
      const std::vector<QPointF> guide = {QPointF(item.x(), plot.bottom()), item,
                                          QPointF(plot.left(), item.y())};
      plot_primitives::AppendDashedStroke(
          geometry.triangles, guide, kGuideWidth, kGuideDash, kGuideGap,
          WithAlpha(channel_colors_[static_cast<size_t>(channel)], kGuideAlpha), plot);
    }
  }
  // The dots: the pins first, so the live sample stays on top.
  for (const auto& entry : placed) {
    const bool    live      = entry.marker->live;
    const QColor& rim       = live ? ring_color_ : outline_color_;
    const float   rim_width = live ? kLiveRimWidth : kPinRimWidth;
    for (const auto& [channel, item] : entry.dots) {
      plot_primitives::AppendDisc(geometry.triangles, item, kDotRadius + rim_width, rim, QRectF());
      plot_primitives::AppendDisc(geometry.triangles, item, kDotRadius,
                                  channel_colors_[static_cast<size_t>(channel)], QRectF());
    }
  }
  // The badge of each pin, beside its highest dot.
  for (const auto& entry : placed) {
    if (entry.marker->live || entry.dots.empty()) {
      continue;
    }
    const auto highest = std::min_element(
        entry.dots.begin(), entry.dots.end(),
        [](const auto& lhs, const auto& rhs) { return lhs.second.y() < rhs.second.y(); });
    const QPointF center = highest->second + QPointF(kBadgeOffsetX, kBadgeOffsetY);
    plot_primitives::AppendDisc(geometry.triangles, center, kBadgeRadius, outline_color_, QRectF());
    plot_primitives::AppendRing(geometry.triangles, center, kBadgeRadius, kBadgeLineWidth,
                                ring_color_, QRectF());
    geometry.labels.push_back({QString::number(entry.marker->number), center, Qt::AlignCenter});
  }
}

}  // namespace alcedo::ui

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/alcedo_main/album_backend/editor_scope_item.hpp"

#include <qqml.h>

#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <array>
#include <cmath>

#include "ui/alcedo_main/album_backend/editor_scope_controller.hpp"
#include "ui/alcedo_main/plot_pane/plot_primitives.hpp"

namespace alcedo::ui {
namespace {

using plot_primitives::AdditiveChannelChroma;
using plot_primitives::ScaledChromaColor;
using plot_primitives::TintChroma;

// Fill and edge strengths of one histogram channel. The channels add up, so where all three
// overlap the plot shows a neutral tone at the same strength.
constexpr float kHistogramFillStrength = 0.36f;
constexpr float kHistogramEdgeStrength = 0.92f;
constexpr qreal kHistogramEdgeWidth    = 1.25;
// Clip marker: a corner triangle at the clipped end of the plot.
constexpr qreal kClipMarkerSize        = 7.0;
// Cut mark: a break across a peak that is higher than the plot.
constexpr qreal kPeakCutGapOffset      = 4.0;
constexpr qreal kPeakCutGapHeight      = 2.0;

// Vectorscope: the skin-tone line is the I axis, 123 degrees counterclockwise from +Cb.
constexpr qreal kSkinToneAngleDegrees  = 123.0;
// Vectorscope: the targets are the primaries and secondaries at 75 percent, as color bars.
constexpr float kVectorscopeTargetLevel = 0.75f;
constexpr qreal kVectorscopeTargetSize  = 5.0;
// Vectorscope: highest trace alpha, and the density under which a cell stays empty.
constexpr int   kVectorscopeTraceAlpha  = 230;
constexpr float kVectorscopeTraceFloor  = 0.02f;

auto            PlotRect(qreal width, qreal height, qreal padding) -> QRectF {
  return QRectF(padding, padding, std::max<qreal>(1.0, width - 2.0 * padding),
                           std::max<qreal>(1.0, height - 2.0 * padding));
}

/// The largest square inside the padded plot rectangle, centered: the Vectorscope plot.
auto VectorscopeSquare(qreal width, qreal height, qreal padding) -> QRectF {
  const QRectF plot = PlotRect(width, height, padding);
  const qreal  side = std::min(plot.width(), plot.height());
  return QRectF(plot.center().x() - side / 2.0, plot.center().y() - side / 2.0, side, side);
}

/// The point of @p cb, @p cr in @p square at @p gain: Cb to the right and Cr up; |C| = 0.5 /
/// gain is at the edge of the square.
auto VectorscopePoint(const QRectF& square, float cb, float cr, int gain) -> QPointF {
  const qreal scale = square.width() * static_cast<qreal>(gain);
  return {square.center().x() + static_cast<qreal>(cb) * scale,
          square.center().y() - static_cast<qreal>(cr) * scale};
}

/// R, G, B of the display color at @p cb, @p cr with luma 0.5 and the weights @p luma, scaled so
/// that the largest component is 1: the hue of a Vectorscope cell. A neutral cell is white.
auto VectorscopeCellHue(float cb, float cr, const alcedo::ScopeVectorscopeLuma& luma)
    -> std::array<float, 3> {
  constexpr float      kLuma = 0.5f;
  const float          red   = kLuma + 2.0f * (1.0f - luma.red) * cr;
  const float          blue  = kLuma + 2.0f * (1.0f - luma.blue) * cb;
  const float          green = (kLuma - luma.red * red - luma.blue * blue) /
                      std::max(1.0f - luma.red - luma.blue, 1e-3f);
  std::array<float, 3> rgb   = {std::max(red, 0.0f), std::max(green, 0.0f), std::max(blue, 0.0f)};
  const float          peak  = std::max({rgb[0], rgb[1], rgb[2], 1e-3f});
  for (float& component : rgb) {
    component /= peak;
  }
  return rgb;
}

}  // namespace

EditorScopeItem::EditorScopeItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
  setAntialiasing(false);
  setOpaquePainting(true);
  setImplicitWidth(240);
  setImplicitHeight(120);
}

void EditorScopeItem::set_controller(QObject* controller) {
  if (controller_ == controller) {
    return;
  }
  auto* typed_controller = qobject_cast<EditorScopeController*>(controller);
  bind_controller(typed_controller);
  controller_ = typed_controller;
  emit ControllerChanged();
  sync_snapshot();
}

void EditorScopeItem::set_background_color(const QColor& color) {
  if (background_color_ == color) {
    return;
  }
  background_color_ = color;
  emit ColorsChanged();
  update();
}

void EditorScopeItem::set_grid_color(const QColor& color) {
  if (grid_color_ == color) {
    return;
  }
  grid_color_ = color;
  emit ColorsChanged();
  update();
}

void EditorScopeItem::set_border_color(const QColor& color) {
  if (border_color_ == color) {
    return;
  }
  border_color_ = color;
  emit ColorsChanged();
  update();
}

void EditorScopeItem::set_histogram_red_color(const QColor& color) {
  if (histogram_red_color_ == color) {
    return;
  }
  histogram_red_color_ = color;
  // The waveform image carries the channel tints.
  sync_snapshot();
  emit ColorsChanged();
}

void EditorScopeItem::set_histogram_green_color(const QColor& color) {
  if (histogram_green_color_ == color) {
    return;
  }
  histogram_green_color_ = color;
  // The waveform image carries the channel tints.
  sync_snapshot();
  emit ColorsChanged();
}

void EditorScopeItem::set_histogram_blue_color(const QColor& color) {
  if (histogram_blue_color_ == color) {
    return;
  }
  histogram_blue_color_ = color;
  // The waveform image carries the channel tints.
  sync_snapshot();
  emit ColorsChanged();
}

void EditorScopeItem::set_marker_color(const QColor& color) {
  if (marker_color_ == color) {
    return;
  }
  marker_color_ = color;
  emit ColorsChanged();
  update();
}

void EditorScopeItem::set_plot_padding(qreal padding) {
  const qreal clamped = std::max<qreal>(0.0, padding);
  if (qFuzzyCompare(plot_padding_ + 1.0, clamped + 1.0)) {
    return;
  }
  plot_padding_ = clamped;
  emit PlotPaddingChanged();
  update();
}

void EditorScopeItem::set_gain(int gain) {
  const int next = gain >= 2 ? 2 : 1;
  if (gain_ == next) {
    return;
  }
  gain_ = next;
  emit GainChanged();
  update();
}

void EditorScopeItem::RegisterQmlType() {
  qmlRegisterType<EditorScopeItem>("Alcedo.Main", 1, 0, "EditorScopeItem");
}

auto EditorScopeItem::plot_type() const -> QString {
  switch (plot_type_) {
    case alcedo::ScopeType::Waveform:
      return QStringLiteral("waveform");
    case alcedo::ScopeType::RgbParade:
      return QStringLiteral("rgbParade");
    case alcedo::ScopeType::Vectorscope:
      return QStringLiteral("vectorscope");
    default:
      return QStringLiteral("histogram");
  }
}

void EditorScopeItem::set_plot_type(const QString& type) {
  auto next = alcedo::ScopeType::Histogram;
  if (type == QLatin1String("waveform")) {
    next = alcedo::ScopeType::Waveform;
  } else if (type == QLatin1String("rgbParade")) {
    next = alcedo::ScopeType::RgbParade;
  } else if (type == QLatin1String("vectorscope")) {
    next = alcedo::ScopeType::Vectorscope;
  }
  if (plot_type_ == next) {
    return;
  }
  plot_type_ = next;
  emit PlotTypeChanged();
  sync_snapshot();
}

void EditorScopeItem::set_slot(int slot) {
  if (slot_ == slot) {
    return;
  }
  slot_ = slot;
  emit SlotChanged();
  sync_snapshot();
}

void EditorScopeItem::update_has_data() {
  const bool has_data =
      scope_controller_ != nullptr && scope_controller_->has_plot(plot_type_, slot_);
  if (has_data_ == has_data) {
    return;
  }
  has_data_ = has_data;
  emit HasDataChanged();
}

void EditorScopeItem::bind_controller(EditorScopeController* controller) {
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
  // The snapshot of the other slot belongs to the cards of the other side.
  snapshot_connection_ = connect(scope_controller_, &EditorScopeController::SlotSnapshotChanged,
                                 this, [this](int changed_slot) {
                                   if (changed_slot == slot_) {
                                     sync_snapshot();
                                   }
                                 });
  controller_destroyed_connection_ = connect(scope_controller_, &QObject::destroyed, this, [this] {
    controller_                      = nullptr;
    scope_controller_                = nullptr;
    snapshot_connection_             = {};
    histogram_                       = {};
    waveform_image_                  = {};
    vectorscope_image_               = {};
    controller_destroyed_connection_ = {};
    update_has_data();
    update();
    emit ControllerChanged();
  });
}

void EditorScopeItem::sync_snapshot() {
  // Copy only the plot this item paints; the other plot of the snapshot belongs to another card.
  histogram_         = {};
  waveform_image_    = {};
  vectorscope_image_ = {};
  if (scope_controller_) {
    const auto& source = scope_controller_->snapshot_view(slot_);
    if (plot_type_ == alcedo::ScopeType::Waveform) {
      rebuild_waveform_image(source.waveform);
    } else if (plot_type_ == alcedo::ScopeType::RgbParade) {
      // The parade is in the form of the waveform: each third holds only its channel's density,
      // so the channel tints color the thirds.
      rebuild_waveform_image(source.parade);
    } else if (plot_type_ == alcedo::ScopeType::Vectorscope) {
      rebuild_vectorscope_image(source.vectorscope);
    } else {
      histogram_ = source.histogram;
    }
  }
  update_has_data();
  update();
}

void EditorScopeItem::rebuild_waveform_image(const alcedo::ScopeWaveformRenderData& waveform) {
  if (!waveform.valid || waveform.width <= 0 || waveform.height <= 0 ||
      waveform.rgba.size() <
          static_cast<size_t>(waveform.width) * static_cast<size_t>(waveform.height) * 4U) {
    waveform_image_ = {};
    return;
  }

  const auto red_chroma   = TintChroma(histogram_red_color_);
  const auto green_chroma = TintChroma(histogram_green_color_);
  const auto blue_chroma  = TintChroma(histogram_blue_color_);

  QImage     image(waveform.width, waveform.height, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::transparent);
  for (int y = 0; y < waveform.height; ++y) {
    auto* scanline = reinterpret_cast<QRgb*>(image.scanLine(y));
    for (int x = 0; x < waveform.width; ++x) {
      const size_t index =
          (static_cast<size_t>(y) * static_cast<size_t>(waveform.width) + static_cast<size_t>(x)) *
          4U;
      const std::array<float, 3> density = {
          std::sqrt(std::clamp(waveform.rgba[index], 0.0f, 1.0f)),
          std::sqrt(std::clamp(waveform.rgba[index + 1U], 0.0f, 1.0f)),
          std::sqrt(std::clamp(waveform.rgba[index + 2U], 0.0f, 1.0f))};
      const float peak = std::max({density[0], density[1], density[2]});
      if (peak <= 0.008f) {
        scanline[x] = qRgba(0, 0, 0, 0);
        continue;
      }

      std::array<float, 3> mixed = {};
      for (size_t component = 0; component < mixed.size(); ++component) {
        mixed[component] = red_chroma[component] * density[0] +
                           green_chroma[component] * density[1] +
                           blue_chroma[component] * density[2];
      }
      const float color_peak = std::max({mixed[0], mixed[1], mixed[2], 0.001f});
      const auto  to_byte    = [color_peak](float value) {
        return std::clamp(static_cast<int>(std::lround(value / color_peak * 255.0f)), 0, 255);
      };
      const int alpha = std::clamp(static_cast<int>(std::lround(peak * 210.0f)), 1, 210);
      scanline[x] =
          qPremultiply(qRgba(to_byte(mixed[0]), to_byte(mixed[1]), to_byte(mixed[2]), alpha));
    }
  }
  waveform_image_ = std::move(image);
}

void EditorScopeItem::rebuild_vectorscope_image(
    const alcedo::ScopeVectorscopeRenderData& vectorscope) {
  const int size = vectorscope.size;
  if (!vectorscope.valid || size <= 0 ||
      vectorscope.density.size() < static_cast<size_t>(size) * static_cast<size_t>(size)) {
    vectorscope_image_ = {};
    return;
  }
  // The targets of the graticule take the weights of the counts; they stay when data is missing.
  vectorscope_luma_ = vectorscope.luma;

  QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::transparent);
  const float last = static_cast<float>(std::max(size - 1, 1));
  for (int y = 0; y < size; ++y) {
    auto*       scanline = reinterpret_cast<QRgb*>(image.scanLine(y));
    const float cr       = 0.5f - static_cast<float>(y) / last;
    for (int x = 0; x < size; ++x) {
      const float density =
          vectorscope.density[static_cast<size_t>(y) * static_cast<size_t>(size) +
                              static_cast<size_t>(x)];
      if (density <= kVectorscopeTraceFloor) {
        continue;
      }
      // Each cell shows the hue it stands for, so a trace reads as the colors of the photograph.
      const auto hue     = VectorscopeCellHue(static_cast<float>(x) / last - 0.5f, cr, vectorscope.luma);
      const auto to_byte = [](float value) {
        return std::clamp(static_cast<int>(std::lround(value * 255.0f)), 0, 255);
      };
      const int alpha = std::clamp(
          static_cast<int>(std::lround(density * static_cast<float>(kVectorscopeTraceAlpha))), 1,
          kVectorscopeTraceAlpha);
      scanline[x] = qPremultiply(qRgba(to_byte(hue[0]), to_byte(hue[1]), to_byte(hue[2]), alpha));
    }
  }
  vectorscope_image_ = std::move(image);
}

void EditorScopeItem::paint_vectorscope(QPainter* painter) const {
  const QRectF square = VectorscopeSquare(width(), height(), plot_padding_);
  const QPointF center = square.center();
  const qreal   radius = square.width() / 2.0;

  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  // Graticule: the Cb and Cr axes and the circle of |C| = 0.5 / gain.
  painter->setPen(QPen(grid_color_, 1.0));
  painter->setBrush(Qt::NoBrush);
  painter->drawLine(QPointF(square.left(), center.y()), QPointF(square.right(), center.y()));
  painter->drawLine(QPointF(center.x(), square.top()), QPointF(center.x(), square.bottom()));
  painter->drawEllipse(center, radius - 0.5, radius - 0.5);

  if (!vectorscope_image_.isNull()) {
    // A gain of 2 shows the middle half of the density, |C| up to 0.25.
    const qreal  cells  = static_cast<qreal>(vectorscope_image_.width());
    const qreal  shown  = cells / static_cast<qreal>(gain_);
    const QRectF source((cells - shown) / 2.0, (cells - shown) / 2.0, shown, shown);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter->setClipRect(square);
    painter->drawImage(square, vectorscope_image_, source);
    painter->setClipping(false);
  }

  painter->setPen(QPen(border_color_, 1.0));
  // The skin-tone line, from the center to the circle.
  const qreal angle = kSkinToneAngleDegrees * 3.14159265358979323846 / 180.0;
  painter->drawLine(center, center + QPointF(std::cos(angle), -std::sin(angle)) * radius);
  // The 75 percent targets of R, Y, G, C, B, and M; a target outside the square is not drawn.
  constexpr float                             kLevel  = kVectorscopeTargetLevel;
  constexpr std::array<std::array<float, 3>, 6> kBars = {{{kLevel, 0.0f, 0.0f},
                                                          {kLevel, kLevel, 0.0f},
                                                          {0.0f, kLevel, 0.0f},
                                                          {0.0f, kLevel, kLevel},
                                                          {0.0f, 0.0f, kLevel},
                                                          {kLevel, 0.0f, kLevel}}};
  const qreal                                 half    = kVectorscopeTargetSize / 2.0;
  for (const auto& bar : kBars) {
    const auto    chroma = alcedo::ScopeVectorscopeChroma(bar[0], bar[1], bar[2], vectorscope_luma_);
    const QPointF point  = VectorscopePoint(square, chroma[0], chroma[1], gain_);
    const QRectF  target(point.x() - half, point.y() - half, kVectorscopeTargetSize,
                         kVectorscopeTargetSize);
    if (square.contains(target)) {
      painter->drawRect(target);
    }
  }
  painter->restore();
}

void EditorScopeItem::paint(QPainter* painter) {
  const QRectF plot = PlotRect(width(), height(), plot_padding_);
  painter->fillRect(boundingRect(), background_color_);

  if (plot_type_ == alcedo::ScopeType::Vectorscope) {
    // The Vectorscope has a graticule of its own and no baseline.
    paint_vectorscope(painter);
    return;
  }

  const bool parade   = plot_type_ == alcedo::ScopeType::RgbParade;
  const bool waveform = plot_type_ == alcedo::ScopeType::Waveform || parade;
  painter->setPen(QPen(grid_color_, 1.0));
  for (int i = 1; i < 4; ++i) {
    const qreal t = static_cast<qreal>(i) / 4.0;
    if (waveform) {
      // Waveform: signal levels at 25, 50, and 75 percent.
      const qreal y = std::round(plot.top() + t * plot.height()) + 0.5;
      painter->drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
    } else {
      // Histogram: shadow, midtone, and highlight zones. The height scale is not linear, so the
      // histogram has no level lines.
      const qreal x = std::round(plot.left() + t * plot.width()) + 0.5;
      painter->drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
    }
  }

  if (waveform && !waveform_image_.isNull()) {
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter->drawImage(plot, waveform_image_);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, false);
  } else if (!waveform && histogram_.valid && histogram_.bins > 1 &&
             histogram_.rgb.size() >= static_cast<size_t>(histogram_.bins) * 3U) {
    paint_histogram(painter, plot);
  }

  painter->setPen(QPen(border_color_, 1.0));
  if (parade) {
    // Parade: a divider between R and G and between G and B.
    for (int i = 1; i < 3; ++i) {
      const qreal x = std::round(plot.left() + static_cast<qreal>(i) / 3.0 * plot.width()) + 0.5;
      painter->drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
    }
  }
  const qreal baseline = std::round(plot.bottom()) + 0.5;
  painter->drawLine(QPointF(plot.left(), baseline), QPointF(plot.right(), baseline));

  if (!waveform && histogram_.valid) {
    paint_clip_markers(painter, plot);
  }
}

void EditorScopeItem::paint_histogram(QPainter* painter, const QRectF& plot) const {
  const int  bins  = histogram_.bins;
  const auto bin_x = [&plot, bins](qreal bin) {
    return plot.left() + (bin / static_cast<qreal>(bins - 1)) * plot.width();
  };
  // A populated bin stays at least one pixel above the baseline.
  const auto bin_y = [this, &plot](size_t index) {
    const qreal value = std::clamp(static_cast<qreal>(histogram_.rgb[index]), 0.0, 1.0);
    const qreal lift  = value > 0.0 ? std::max<qreal>(1.0, value * plot.height()) : 0.0;
    return plot.bottom() - lift;
  };
  const auto chroma =
      AdditiveChannelChroma({histogram_red_color_, histogram_green_color_, histogram_blue_color_});

  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  painter->setCompositionMode(QPainter::CompositionMode_Plus);
  for (size_t channel = 0; channel < 3U; ++channel) {
    const size_t offset    = channel * static_cast<size_t>(bins);
    const auto   populated = [this, offset, bins](int bin) {
      return bin >= 0 && bin < bins && histogram_.rgb[offset + static_cast<size_t>(bin)] > 0.0f;
    };
    QPainterPath area;
    // The edge leaves out empty runs, so it does not trace the baseline.
    QPainterPath edge;
    bool         edge_open = false;
    for (int bin = 0; bin < bins; ++bin) {
      const QPointF point(bin_x(bin), bin_y(offset + static_cast<size_t>(bin)));
      if (bin == 0) {
        area.moveTo(point);
      } else {
        area.lineTo(point);
      }
      if (!populated(bin - 1) && !populated(bin) && !populated(bin + 1)) {
        edge_open = false;
      } else if (!edge_open) {
        edge.moveTo(point);
        edge_open = true;
      } else {
        edge.lineTo(point);
      }
    }
    area.lineTo(plot.right(), plot.bottom());
    area.lineTo(plot.left(), plot.bottom());
    area.closeSubpath();

    painter->fillPath(area, ScaledChromaColor(chroma[channel], kHistogramFillStrength));
    painter->strokePath(
        edge, QPen(ScaledChromaColor(chroma[channel], kHistogramEdgeStrength), kHistogramEdgeWidth,
                   Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  }
  painter->restore();

  if (histogram_.peak_cut.size() < static_cast<size_t>(bins) * 3U) {
    return;
  }
  // A break across each run of bins whose peak is higher than the plot.
  const qreal gap_top   = plot.top() + kPeakCutGapOffset;
  int         run_start = -1;
  for (int bin = 0; bin <= bins; ++bin) {
    bool cut = false;
    for (size_t channel = 0; bin < bins && channel < 3U && !cut; ++channel) {
      cut =
          histogram_.peak_cut[channel * static_cast<size_t>(bins) + static_cast<size_t>(bin)] != 0U;
    }
    if (cut && run_start < 0) {
      run_start = bin;
    } else if (!cut && run_start >= 0) {
      const qreal left  = std::max(plot.left(), bin_x(static_cast<qreal>(run_start) - 0.5));
      const qreal right = std::min(plot.right(), bin_x(static_cast<qreal>(bin - 1) + 0.5));
      painter->fillRect(QRectF(left - 1.0, gap_top, right - left + 2.0, kPeakCutGapHeight),
                        background_color_);
      run_start = -1;
    }
  }
}

void EditorScopeItem::paint_clip_markers(QPainter* painter, const QRectF& plot) const {
  if (!histogram_.shadow_clip_warning && !histogram_.highlight_clip_warning) {
    return;
  }
  painter->save();
  painter->setRenderHint(QPainter::Antialiasing, true);
  painter->setPen(Qt::NoPen);
  painter->setBrush(marker_color_);
  if (histogram_.shadow_clip_warning) {
    const QPointF                corner = plot.topLeft();
    const std::array<QPointF, 3> points = {corner, corner + QPointF(kClipMarkerSize, 0.0),
                                           corner + QPointF(0.0, kClipMarkerSize)};
    painter->drawPolygon(points.data(), static_cast<int>(points.size()));
  }
  if (histogram_.highlight_clip_warning) {
    const QPointF                corner = plot.topRight();
    const std::array<QPointF, 3> points = {corner, corner - QPointF(kClipMarkerSize, 0.0),
                                           corner + QPointF(0.0, kClipMarkerSize)};
    painter->drawPolygon(points.data(), static_cast<int>(points.size()));
  }
  painter->restore();
}

}  // namespace alcedo::ui

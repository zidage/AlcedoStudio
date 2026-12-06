//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QColor>
#include <QFont>
#include <QPointF>
#include <QRectF>
#include <array>
#include <vector>

#include "edit/scope/scope_analyzer.hpp"

class QPainter;

namespace alcedo::ui {

class EditorColorProbeModel;

/// The markers of the color probe (#1388) on the Inspect cards: where a sample sits on each plot,
/// and the shapes the plots draw for it. EditorScopeItem and EditorNavigatorItem take the samples
/// from EditorColorProbeModel; each plot converts R, G, B (or the point) to its coordinates with
/// the functions here, which follow the arithmetic of the scope kernels, so a marker lands on
/// the bin, level, column, or cell where the kernels count the sample.
namespace scope_probe {

/// A sample as a plot draws it.
struct Marker {
  /// 0 for the live sample, 1 to EditorColorProbeModel::kMaxPins for a pin.
  int                     number  = 0;
  bool                    live    = false;
  /// The last reading found the point outside the frame of the photo slot; `value` is older.
  bool                    outside = false;
  /// Image UV of the point.
  float                   u       = 0.0f;
  float                   v       = 0.0f;
  /// The display-encoded R, G, B in photo slot `slot`.
  alcedo::ScopeProbeValue value   = {};
  /// The column of the point across the frame of `value` (ColorProbeReading::column).
  float                   column  = 0.0f;
};

/// The samples of @p model that have a value in photo slot @p slot: the pins by number, then the
/// live sample.
auto MarkersWithValue(const EditorColorProbeModel& model, int slot) -> std::vector<Marker>;
/// All the samples of @p model, also those without a value, in the same order; `outside` and
/// `value` are those of photo slot @p slot. The Navigator places the points only.
auto MarkersOfPoints(const EditorColorProbeModel& model, int slot) -> std::vector<Marker>;

/// Histogram: the x of the bin of @p value, where the plot draws bin b of @p bins at
/// plot.left + b / (bins - 1) * plot.width. The bin is alcedo::ScopeBinOf.
auto HistogramX(const QRectF& plot, float value, int bins) -> qreal;
/// Histogram: the y of the bracket row @p row (0 at the bottom) of the samples.
auto HistogramRowY(const QRectF& plot, int row) -> qreal;

/// Waveform: the center of the cell of @p column (ColorProbeReading::column) and @p value in a
/// waveform of @p columns x @p rows cells drawn over @p plot. The column is
/// alcedo::ScopeBinOf(column, columns); the row is rows - 1 - alcedo::ScopeBinOf(value, rows).
auto WaveformPoint(const QRectF& plot, float column, float value, int columns, int rows) -> QPointF;
/// RGB Parade: the center of the cell of @p value of channel @p channel (0 R, 1 G, 2 B) in a
/// parade of 3 * @p channel_columns x @p rows cells drawn over @p plot. The column in the third
/// of the channel is alcedo::ScopeBinOf(column, channel_columns).
auto ParadePoint(const QRectF& plot, int channel, float column, float value, int channel_columns,
                 int rows) -> QPointF;
/// Vectorscope: the center of the cell of @p cb, @p cr (alcedo::ScopeVectorscopeCell) in a
/// density of @p size cells on each side, drawn over @p square at @p gain (1 or 2; 2 shows the
/// middle half of the cells).
auto VectorscopePoint(const QRectF& square, float cb, float cr, int size, int gain) -> QPointF;
/// Navigator: the point of image UV @p u, @p v on the Overview drawn at @p image_rect.
auto NavigatorPoint(const QRectF& image_rect, float u, float v) -> QPointF;

/// The colors and the badge font of the markers.
struct Style {
  /// The live ring, the guides, and the badge line and number.
  QColor                ring     = QColor(0xE8, 0xE8, 0xE8);
  /// The halo of the live ring and the fill of a badge.
  QColor                outline  = QColor(0x0C, 0x0C, 0x0C);
  /// The dots of R, G, and B.
  std::array<QColor, 3> channels = {QColor(0xE8, 0x66, 0x66), QColor(0x74, 0xC2, 0x66),
                                    QColor(0x66, 0xA0, 0xE8)};
  QFont                 font     = {};
};

/// The live sample: an 11 px ring on a halo.
void PaintLiveRing(QPainter* painter, const QPointF& center, const Style& style);
/// A pin: a 14 px numbered badge.
void PaintPinBadge(QPainter* painter, const QPointF& center, int number, const Style& style);
/// A channel dot of @p radius filled with @p fill; the live sample's dots have a light rim, a
/// pin's a dark one.
void PaintDot(QPainter* painter, const QPointF& center, const QColor& fill, bool live, qreal radius,
              const Style& style);
/// The display color of @p value.
auto SampleColor(const alcedo::ScopeProbeValue& value) -> QColor;

/// Opacity of a pin whose point is outside the frame of the scopes.
inline constexpr qreal kOutsideOpacity = 0.45;
/// Radius of a pin badge.
inline constexpr qreal kPinBadgeRadius = 7.0;
/// Gap between a dot and the badge beside it.
inline constexpr qreal kPinBadgeOffset = 12.0;

}  // namespace scope_probe
}  // namespace alcedo::ui

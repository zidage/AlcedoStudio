//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QColor>
#include <QFont>
#include <QList>
#include <QPointF>
#include <QVariantList>
#include <array>
#include <vector>

#include "ui/alcedo_main/plot_pane/plot_layer.hpp"

namespace alcedo::ui {

/// Where the samples of the color probe (#1388) sit on the curves of the Tone Curve plot.
namespace plot_probe {

/// The y of the polyline @p line (x ascending) at @p x: linear between its points, the y of the
/// nearer end outside them. An empty line is the identity.
[[nodiscard]] auto LineValueAt(const QList<QPointF>& line, double x) -> double;

/**
 * @brief The point on the curve shown for @p curve_channel of a channel input @p input.
 *
 * The render applies the RGB curve to each channel, then the curve of the channel
 * (CurveChannel). On the RGB curve (@p curve_channel 0) the point is (input, rgb(input)); on the
 * red, green, or blue curve (1 to 3) the input of that curve is the output of the RGB curve:
 * (rgb(input), channel(rgb(input))).
 */
[[nodiscard]] auto CurvePoint(double input, int curve_channel, const QList<QPointF>& rgb_line,
                              const QList<QPointF>& channel_line) -> QPointF;

/// The sample channels (0 red, 1 green, 2 blue) that the plot of @p curve_channel marks: the
/// three on the RGB curve, the one of a channel curve.
[[nodiscard]] auto ShownChannels(int curve_channel) -> std::vector<int>;

}  // namespace plot_probe

/**
 * @brief The samples of the color probe on the curve of the Tone Curve plot (#1388).
 *
 * @ref samples are the entries of EditorColorProbeModel::samples; a sample with `curveValid`
 * has its red, green, and blue at the input of the Curve (`curveRed`, `curveGreen`,
 * `curveBlue`). Each marked channel (plot_probe::ShownChannels of @ref channel) of a sample is
 * a dot in the channel color on the curve (plot_probe::CurvePoint). The live sample draws dashed
 * guides from the dot to both axes and has a light rim; a pin has a dark rim and a numbered badge
 * beside its highest dot. The layer takes no input.
 */
class PlotProbeLayer : public PlotLayer {
  Q_OBJECT
  Q_PROPERTY(QVariantList samples READ samples WRITE set_samples NOTIFY samplesChanged)
  /// The curve that the plot shows: 0 RGB, 1 red, 2 green, 3 blue.
  Q_PROPERTY(int channel READ channel WRITE set_channel NOTIFY channelChanged)
  /// The sampled line of the RGB curve.
  Q_PROPERTY(QList<QPointF> rgbLine READ rgb_line WRITE set_rgb_line NOTIFY linesChanged)
  /// The sampled line of the curve of @ref channel; unused on the RGB curve.
  Q_PROPERTY(
      QList<QPointF> channelLine READ channel_line WRITE set_channel_line NOTIFY linesChanged)
  /// The live rim and the badge line and number.
  Q_PROPERTY(QColor ringColor READ ring_color WRITE set_ring_color NOTIFY styleChanged)
  /// The pin rim and the badge fill.
  Q_PROPERTY(QColor outlineColor READ outline_color WRITE set_outline_color NOTIFY styleChanged)
  Q_PROPERTY(QColor redColor READ red_color WRITE set_red_color NOTIFY styleChanged)
  Q_PROPERTY(QColor greenColor READ green_color WRITE set_green_color NOTIFY styleChanged)
  Q_PROPERTY(QColor blueColor READ blue_color WRITE set_blue_color NOTIFY styleChanged)
  /// The font of the pin numbers.
  Q_PROPERTY(QFont labelFont READ label_font WRITE set_label_font NOTIFY styleChanged)

 public:
  explicit PlotProbeLayer(QObject* parent = nullptr);

  [[nodiscard]] auto samples() const -> QVariantList { return samples_; }
  void               set_samples(const QVariantList& samples);
  [[nodiscard]] auto channel() const -> int { return channel_; }
  void               set_channel(int channel);
  [[nodiscard]] auto rgb_line() const -> const QList<QPointF>& { return rgb_line_; }
  void               set_rgb_line(const QList<QPointF>& line);
  [[nodiscard]] auto channel_line() const -> const QList<QPointF>& { return channel_line_; }
  void               set_channel_line(const QList<QPointF>& line);
  [[nodiscard]] auto ring_color() const -> QColor { return ring_color_; }
  void               set_ring_color(const QColor& color);
  [[nodiscard]] auto outline_color() const -> QColor { return outline_color_; }
  void               set_outline_color(const QColor& color);
  [[nodiscard]] auto red_color() const -> QColor { return channel_colors_[0]; }
  void               set_red_color(const QColor& color);
  [[nodiscard]] auto green_color() const -> QColor { return channel_colors_[1]; }
  void               set_green_color(const QColor& color);
  [[nodiscard]] auto blue_color() const -> QColor { return channel_colors_[2]; }
  void               set_blue_color(const QColor& color);
  [[nodiscard]] auto label_font() const -> QFont { return label_font_; }
  void               set_label_font(const QFont& font);

 signals:
  void samplesChanged();
  void channelChanged();
  void linesChanged();
  void styleChanged();

 protected:
  void AppendGeometry(const PlotViewTransform& view, PlotLayerGeometry& geometry) const override;

 private:
  void                  SetChannelColor(int index, const QColor& color);

  QVariantList          samples_{};
  int                   channel_ = 0;
  QList<QPointF>        rgb_line_{};
  QList<QPointF>        channel_line_{};
  // Defaults: AppTheme maskOverlayControlColor, maskOverlayControlOutlineColor, and the plot
  // channel colors (dark theme).
  QColor                ring_color_     = QColor(0xE8, 0xE8, 0xE8);
  QColor                outline_color_  = QColor(0x0C, 0x0C, 0x0C);
  std::array<QColor, 3> channel_colors_ = {QColor(0xE8, 0x66, 0x66), QColor(0x74, 0xC2, 0x66),
                                           QColor(0x66, 0xA0, 0xE8)};
  QFont                 label_font_{};
};

}  // namespace alcedo::ui

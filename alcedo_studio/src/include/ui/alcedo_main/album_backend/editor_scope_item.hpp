//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QColor>
#include <QFont>
#include <QImage>
#include <QMetaObject>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QString>

#include "edit/scope/scope_analyzer.hpp"
#include "ui/alcedo_main/album_backend/editor_scope_probe_markers.hpp"

namespace alcedo::ui {

class EditorColorProbeModel;
class EditorScopeController;

/// QPainter-backed plot for histogram, waveform, RGB Parade, and Vectorscope snapshots.
///
/// This follows the proven QWidget scope path: convert the shared backend
/// density snapshot to one small QImage, then let Qt Quick own presentation
/// across D3D11, Metal, and OpenGL-backed windows.
///
/// Each item paints one plot, `plotType` ("histogram", "waveform", "rgbParade", or
/// "vectorscope", the Inspect card types of EditorInspectCardsModel) of one photo slot
/// (`slot`, EditorScopeController::kPrimarySlot or kComparisonSlot); several items share one
/// controller.
///
/// With `probeModel` (EditorColorProbeModel, #1388) the plot also draws the samples of the color
/// probe that have a value in its slot, with the scope_probe geometry and shapes: the live
/// sample with guides, a pin with its number. A pin outside the frame of the scopes is dimmed on
/// the histogram and the Vectorscope, and not drawn on the waveform and the RGB Parade, whose
/// columns are those of the frame.
class EditorScopeItem : public QQuickPaintedItem {
  Q_OBJECT
  Q_PROPERTY(QObject* controller READ controller WRITE set_controller NOTIFY ControllerChanged)
  Q_PROPERTY(QString plotType READ plot_type WRITE set_plot_type NOTIFY PlotTypeChanged)
  /// The photo slot whose scope tap the plot shows: 0 (side A, and the editor outside a
  /// comparison) or 1 (side B). Another value shows no data.
  Q_PROPERTY(int slot READ slot WRITE set_slot NOTIFY SlotChanged)
  /// Whether the controller's snapshot holds data of `plotType`.
  Q_PROPERTY(bool hasData READ has_data NOTIFY HasDataChanged)
  Q_PROPERTY(
      QColor backgroundColor READ background_color WRITE set_background_color NOTIFY ColorsChanged)
  Q_PROPERTY(QColor gridColor READ grid_color WRITE set_grid_color NOTIFY ColorsChanged)
  Q_PROPERTY(QColor borderColor READ border_color WRITE set_border_color NOTIFY ColorsChanged)
  Q_PROPERTY(QColor histogramRedColor READ histogram_red_color WRITE set_histogram_red_color NOTIFY
                 ColorsChanged)
  Q_PROPERTY(QColor histogramGreenColor READ histogram_green_color WRITE set_histogram_green_color
                 NOTIFY ColorsChanged)
  Q_PROPERTY(QColor histogramBlueColor READ histogram_blue_color WRITE set_histogram_blue_color
                 NOTIFY ColorsChanged)
  Q_PROPERTY(QColor markerColor READ marker_color WRITE set_marker_color NOTIFY ColorsChanged)
  /// The names of the Vectorscope targets (R, Yl, G, Cy, B, Mg).
  Q_PROPERTY(QColor labelColor READ label_color WRITE set_label_color NOTIFY ColorsChanged)
  Q_PROPERTY(QFont labelFont READ label_font WRITE set_label_font NOTIFY LabelFontChanged)
  Q_PROPERTY(qreal plotPadding READ plot_padding WRITE set_plot_padding NOTIFY PlotPaddingChanged)
  /// Magnification of the Vectorscope about its center: 1 or 2. Other plots ignore it.
  Q_PROPERTY(int gain READ gain WRITE set_gain NOTIFY GainChanged)
  /// The color probe (EditorColorProbeModel) whose samples the plot marks; null marks none.
  Q_PROPERTY(QObject* probeModel READ probe_model WRITE set_probe_model NOTIFY ProbeModelChanged)
  /// The live ring, the guides, and the badge line and number of the probe markers.
  Q_PROPERTY(QColor probeRingColor READ probe_ring_color WRITE set_probe_ring_color NOTIFY
                 ProbeStyleChanged)
  /// The halo of the live ring and the fill of a badge.
  Q_PROPERTY(QColor probeOutlineColor READ probe_outline_color WRITE set_probe_outline_color NOTIFY
                 ProbeStyleChanged)
  /// The R, G, and B dots of the probe markers.
  Q_PROPERTY(
      QColor probeRedColor READ probe_red_color WRITE set_probe_red_color NOTIFY ProbeStyleChanged)
  Q_PROPERTY(QColor probeGreenColor READ probe_green_color WRITE set_probe_green_color NOTIFY
                 ProbeStyleChanged)
  Q_PROPERTY(QColor probeBlueColor READ probe_blue_color WRITE set_probe_blue_color NOTIFY
                 ProbeStyleChanged)
  /// The font of the pin numbers.
  Q_PROPERTY(QFont probeFont READ probe_font WRITE set_probe_font NOTIFY ProbeStyleChanged)

 public:
  explicit EditorScopeItem(QQuickItem* parent = nullptr);

  [[nodiscard]] auto controller() const -> QObject* { return controller_; }
  void               set_controller(QObject* controller);
  [[nodiscard]] auto plot_type() const -> QString;
  void               set_plot_type(const QString& type);
  [[nodiscard]] auto slot() const -> int { return slot_; }
  void               set_slot(int slot);
  [[nodiscard]] auto has_data() const -> bool { return has_data_; }

  [[nodiscard]] auto background_color() const -> QColor { return background_color_; }
  void               set_background_color(const QColor& color);
  [[nodiscard]] auto grid_color() const -> QColor { return grid_color_; }
  void               set_grid_color(const QColor& color);
  [[nodiscard]] auto border_color() const -> QColor { return border_color_; }
  void               set_border_color(const QColor& color);
  [[nodiscard]] auto histogram_red_color() const -> QColor { return histogram_red_color_; }
  void               set_histogram_red_color(const QColor& color);
  [[nodiscard]] auto histogram_green_color() const -> QColor { return histogram_green_color_; }
  void               set_histogram_green_color(const QColor& color);
  [[nodiscard]] auto histogram_blue_color() const -> QColor { return histogram_blue_color_; }
  void               set_histogram_blue_color(const QColor& color);
  [[nodiscard]] auto marker_color() const -> QColor { return marker_color_; }
  void               set_marker_color(const QColor& color);
  [[nodiscard]] auto label_color() const -> QColor { return label_color_; }
  void               set_label_color(const QColor& color);
  [[nodiscard]] auto label_font() const -> QFont { return label_font_; }
  void               set_label_font(const QFont& font);
  [[nodiscard]] auto plot_padding() const -> qreal { return plot_padding_; }
  void               set_plot_padding(qreal padding);
  [[nodiscard]] auto gain() const -> int { return gain_; }
  void               set_gain(int gain);
  [[nodiscard]] auto probe_model() const -> QObject*;
  void               set_probe_model(QObject* model);
  [[nodiscard]] auto probe_ring_color() const -> QColor { return probe_style_.ring; }
  void               set_probe_ring_color(const QColor& color);
  [[nodiscard]] auto probe_outline_color() const -> QColor { return probe_style_.outline; }
  void               set_probe_outline_color(const QColor& color);
  [[nodiscard]] auto probe_red_color() const -> QColor { return probe_style_.channels[0]; }
  void               set_probe_red_color(const QColor& color);
  [[nodiscard]] auto probe_green_color() const -> QColor { return probe_style_.channels[1]; }
  void               set_probe_green_color(const QColor& color);
  [[nodiscard]] auto probe_blue_color() const -> QColor { return probe_style_.channels[2]; }
  void               set_probe_blue_color(const QColor& color);
  [[nodiscard]] auto probe_font() const -> QFont { return probe_style_.font; }
  void               set_probe_font(const QFont& font);

  /// Register the item in the same URI used by the production QML module.
  static void        RegisterQmlType();

 signals:
  void ControllerChanged();
  void PlotTypeChanged();
  void SlotChanged();
  void HasDataChanged();
  void ColorsChanged();
  void LabelFontChanged();
  void PlotPaddingChanged();
  void GainChanged();
  void ProbeModelChanged();
  void ProbeStyleChanged();

 protected:
  void paint(QPainter* painter) override;
  void geometryChange(const QRectF& new_geometry, const QRectF& old_geometry) override;

 private:
  void     bind_controller(EditorScopeController* controller);
  void     sync_snapshot();
  void     rebuild_waveform_image(const alcedo::ScopeWaveformRenderData& waveform,
                                  bool                                   parade);
  void     rebuild_vectorscope_image(const alcedo::ScopeVectorscopeRenderData& vectorscope);
  void     paint_histogram(QPainter* painter, const QRectF& plot) const;
  void     paint_vectorscope(QPainter* painter) const;
  void     paint_clip_markers(QPainter* painter, const QRectF& plot) const;
  /// Gives the probe markers of the current samples and plot to the marker layer.
  void     refresh_probe_overlay();
  void     append_histogram_probes(scope_probe::Shapes& shapes, const QRectF& plot,
                                   const std::vector<scope_probe::Marker>& markers) const;
  void     append_waveform_probes(scope_probe::Shapes& shapes, const QRectF& plot,
                                  const std::vector<scope_probe::Marker>& markers) const;
  void     append_parade_probes(scope_probe::Shapes& shapes, const QRectF& plot,
                                const std::vector<scope_probe::Marker>& markers) const;
  void     append_vectorscope_probes(scope_probe::Shapes&                    shapes,
                                     const std::vector<scope_probe::Marker>& markers) const;
  void     set_probe_style(const scope_probe::Style& style);
  void     update_has_data();

  QObject* controller_                               = nullptr;
  EditorScopeController*           scope_controller_ = nullptr;
  alcedo::ScopeType                plot_type_        = alcedo::ScopeType::Histogram;
  int                              slot_             = 0;
  bool                             has_data_         = false;
  QMetaObject::Connection          snapshot_connection_{};
  QMetaObject::Connection          controller_destroyed_connection_{};
  alcedo::ScopeHistogramRenderData histogram_{};
  QImage                           waveform_image_{};
  QImage                           vectorscope_image_{};
  alcedo::ScopeVectorscopeLuma     vectorscope_luma_{};
  int                              gain_ = 1;

  QColor                           background_color_      = QColor(0x16, 0x17, 0x19);
  QColor                           grid_color_            = QColor(0x3A, 0x3B, 0x3D);
  QColor                           border_color_          = QColor(0x4A, 0x4B, 0x4D);
  QColor                           histogram_red_color_   = QColor(0xE2, 0x8A, 0x8A);
  QColor                           histogram_green_color_ = QColor(0xA8, 0xD6, 0x9B);
  QColor                           histogram_blue_color_  = QColor(0x8E, 0xB9, 0xE5);
  QColor                           marker_color_          = QColor(0xE8, 0xE8, 0xE8);
  QColor                           label_color_           = QColor(0x8A, 0x8B, 0x8D);
  QFont                            label_font_{};
  qreal                           plot_padding_          = 8.0;

  QPointer<EditorColorProbeModel>  probe_model_{};
  QMetaObject::Connection          probe_connection_{};
  scope_probe::Style               probe_style_{};
  /// The layer of the probe markers, a child item at the size of this item.
  scope_probe::ProbeOverlayItem*   probe_overlay_ = nullptr;
};

}  // namespace alcedo::ui

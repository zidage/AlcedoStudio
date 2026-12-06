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
#include <QRectF>

#include "ui/alcedo_main/album_backend/editor_scope_probe_markers.hpp"

namespace alcedo::ui {

class EditorColorProbeModel;
class EditorScopeController;

/// The image of the Navigator card (#1379): the scope's Overview of the whole frame
/// (`alcedo::ScopeType::Overview`), drawn at its aspect and centered in the item. The Overview
/// is that of photo slot 0 (EditorScopeController::kPrimarySlot): the editor, or side A of a
/// comparison.
///
/// The item paints the image only; the card draws the visible region and takes the input.
/// `imageRect` is where the image is drawn, in item coordinates, so the card can place the
/// region box on it. `imageAspect` (width / height) lets the card size its well.
///
/// With `probeModel` (EditorColorProbeModel, #1388) the item also draws the points of the color
/// probe on the Overview: the live sample as a ring with a dashed crosshair over the image, a pin
/// as its numbered badge, dimmed while it is outside the frame of the scopes.
///
/// Threading: GUI thread.
class EditorNavigatorItem : public QQuickPaintedItem {
  Q_OBJECT
  Q_PROPERTY(QObject* controller READ controller WRITE set_controller NOTIFY ControllerChanged)
  /// The color probe (EditorColorProbeModel) whose points the Overview marks; null marks none.
  Q_PROPERTY(QObject* probeModel READ probe_model WRITE set_probe_model NOTIFY ProbeModelChanged)
  /// The live ring, the crosshair, and the badge line and number of the probe markers.
  Q_PROPERTY(QColor probeRingColor READ probe_ring_color WRITE set_probe_ring_color NOTIFY
                 ProbeStyleChanged)
  /// The halo of the live ring and the fill of a badge.
  Q_PROPERTY(QColor probeOutlineColor READ probe_outline_color WRITE set_probe_outline_color NOTIFY
                 ProbeStyleChanged)
  /// The font of the pin numbers.
  Q_PROPERTY(QFont probeFont READ probe_font WRITE set_probe_font NOTIFY ProbeStyleChanged)
  /// Whether the controller's snapshot holds an Overview.
  Q_PROPERTY(bool hasData READ has_data NOTIFY ImageChanged)
  /// Width / height of the Overview; 0 without one.
  Q_PROPERTY(qreal imageAspect READ image_aspect NOTIFY ImageChanged)
  /// Where the Overview is drawn, in item coordinates; empty without one.
  Q_PROPERTY(QRectF imageRect READ image_rect NOTIFY ImageRectChanged)

 public:
  explicit EditorNavigatorItem(QQuickItem* parent = nullptr);

  [[nodiscard]] auto controller() const -> QObject* { return controller_; }
  void               set_controller(QObject* controller);
  [[nodiscard]] auto has_data() const -> bool { return !image_.isNull(); }
  [[nodiscard]] auto image_aspect() const -> qreal;
  [[nodiscard]] auto image_rect() const -> QRectF { return image_rect_; }
  [[nodiscard]] auto probe_model() const -> QObject*;
  void               set_probe_model(QObject* model);
  [[nodiscard]] auto probe_ring_color() const -> QColor { return probe_style_.ring; }
  void               set_probe_ring_color(const QColor& color);
  [[nodiscard]] auto probe_outline_color() const -> QColor { return probe_style_.outline; }
  void               set_probe_outline_color(const QColor& color);
  [[nodiscard]] auto probe_font() const -> QFont { return probe_style_.font; }
  void               set_probe_font(const QFont& font);

  /// Register the item in the URI of the production QML module.
  static void        RegisterQmlType();

 signals:
  void ControllerChanged();
  void ImageChanged();
  void ImageRectChanged();
  void ProbeModelChanged();
  void ProbeStyleChanged();

 protected:
  void paint(QPainter* painter) override;
  void geometryChange(const QRectF& new_geometry, const QRectF& old_geometry) override;

 private:
  void                    bind_controller(EditorScopeController* controller);
  void                    sync_snapshot();
  void                    update_image_rect();
  void                            refresh_probe_overlay();

  QObject*                controller_       = nullptr;
  EditorScopeController*  scope_controller_ = nullptr;
  QMetaObject::Connection snapshot_connection_{};
  QMetaObject::Connection controller_destroyed_connection_{};
  QImage                  image_{};
  QRectF                  image_rect_{};
  QPointer<EditorColorProbeModel> probe_model_{};
  QMetaObject::Connection         probe_connection_{};
  scope_probe::Style              probe_style_{};
  /// The layer of the probe markers, a child item at the size of this item.
  scope_probe::ProbeOverlayItem*  probe_overlay_ = nullptr;
};

}  // namespace alcedo::ui

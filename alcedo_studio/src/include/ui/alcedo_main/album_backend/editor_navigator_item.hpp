//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QImage>
#include <QMetaObject>
#include <QQuickPaintedItem>
#include <QRectF>

namespace alcedo::ui {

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
/// Threading: GUI thread.
class EditorNavigatorItem : public QQuickPaintedItem {
  Q_OBJECT
  Q_PROPERTY(QObject* controller READ controller WRITE set_controller NOTIFY ControllerChanged)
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

  /// Register the item in the URI of the production QML module.
  static void        RegisterQmlType();

 signals:
  void ControllerChanged();
  void ImageChanged();
  void ImageRectChanged();

 protected:
  void paint(QPainter* painter) override;
  void geometryChange(const QRectF& new_geometry, const QRectF& old_geometry) override;

 private:
  void                    bind_controller(EditorScopeController* controller);
  void                    sync_snapshot();
  void                    update_image_rect();

  QObject*                controller_       = nullptr;
  EditorScopeController*  scope_controller_ = nullptr;
  QMetaObject::Connection snapshot_connection_{};
  QMetaObject::Connection controller_destroyed_connection_{};
  QImage                  image_{};
  QRectF                  image_rect_{};
};

}  // namespace alcedo::ui

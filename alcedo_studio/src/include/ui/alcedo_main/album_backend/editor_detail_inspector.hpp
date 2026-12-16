//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "app/editor_render_intent.hpp"
#include "edit/frame_presentation_types.hpp"
#include "ui/edit_viewer/frame_sink.hpp"

namespace alcedo::editor_rhi {
class EditorViewportItem;
}

namespace alcedo::ui {

class PresentationRegistry;

/**
 * @brief Owner of the region of the Detail page (#1490): the part of the edited photo
 *        that the view shows at 100 % or 200 % in its own presentation target, apart from the
 *        main view.
 *
 * The view binds its EditorViewportItem (@ref bindViewport); the inspector registers slot 0 of
 * it as a presentation target and shows the region there with
 * EditorSessionController::ShowDetailRegion. The render controller renders the region again
 * after each document render, so the view follows every edit without a request of its own.
 *
 * Region: the center is image UV over the edit frame. It starts at the center of the part that
 * the main view shows, stays fixed through edits and node changes, moves with @ref panBy and
 * @ref centerOn, and is clamped to the crop. The size is the pane in physical pixels divided by
 * the magnification (@ref magnification: 1 for 100 %, 2 for 200 %), or the whole photo where it
 * is smaller; a change of magnification keeps the center. A change of center, pane, pixel ratio,
 * magnification, or edit frame shows the new region; an unchanged region requests nothing.
 *
 * The magnification and the height of the view (@ref viewHeight) are preferences of the page:
 * EditorSessionController keeps them in QSettings.
 *
 * Lifetime: hidden (@ref shown false), no image, or no edit frame closes the region, which
 * cancels its pending and in-flight render. Another image session clears the view image and
 * the center; the next frame of the editor gives the edit frame of the new photo. Unbinding
 * suspends the viewport, closes the region, and removes the target after its frames in flight.
 *
 * GUI thread.
 */
class EditorDetailInspector final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool shown READ shown WRITE setShown NOTIFY InputChanged)
  /// Logical size of the pane in which the view image is centered.
  Q_PROPERTY(QSizeF paneSize READ pane_size WRITE setPaneSize NOTIFY InputChanged)
  Q_PROPERTY(qreal devicePixelRatio READ device_pixel_ratio WRITE setDevicePixelRatio NOTIFY
                 InputChanged)
  /// Screen pixels on each axis for one photo pixel: 1 (100 %) or 2 (200 %). Other values are
  /// ignored.
  Q_PROPERTY(
      int magnification READ magnification WRITE setMagnification NOTIFY MagnificationChanged)
  /// The logical height of the view on the Detail page; 0 until the user sets one. The page
  /// clamps it to its own range.
  Q_PROPERTY(qreal viewHeight READ view_height WRITE setViewHeight NOTIFY ViewHeightChanged)
  /// A region of the open photo is shown in the bound target.
  Q_PROPERTY(bool hasRegion READ has_region NOTIFY RegionChanged)
  /// The shown part of the photo, image UV over the edit frame.
  Q_PROPERTY(QRectF regionRect READ region_rect NOTIFY RegionChanged)
  /// Logical size of the view image.
  Q_PROPERTY(QSizeF displaySize READ display_size NOTIFY RegionChanged)
  /// Pixels of the rendered region, one for each photo pixel.
  Q_PROPERTY(QSize targetPixels READ target_pixels NOTIFY RegionChanged)
  /// Physical screen pixels of the view image: the color buffer of the viewport.
  Q_PROPERTY(QSize screenPixels READ screen_pixels NOTIFY RegionChanged)
  /// The error of the last frame of the region; empty after a ready frame.
  Q_PROPERTY(QString errorText READ error_text NOTIFY ErrorChanged)

 public:
  struct Dependencies {
    std::shared_ptr<PresentationRegistry> registry;
    /// EditorSessionController::ShowDetailRegion and CloseDetailRegion.
    std::function<void(PresentationSinkId, const ViewportRenderRegion&)> show_region;
    std::function<void(PresentationSinkId)>                              close_region;
    /// The error of the last frame of a region target (IEditorSessionBackend).
    std::function<std::string(PresentationSinkId)>                       region_error;
    /// The center of the part of the photo that the main view shows, or nullopt.
    std::function<std::optional<QPointF>()>                              visible_center;
  };

  explicit EditorDetailInspector(Dependencies deps, QObject* parent = nullptr);
  ~EditorDetailInspector() override;

  [[nodiscard]] auto shown() const -> bool { return shown_; }
  void               setShown(bool shown);
  [[nodiscard]] auto pane_size() const -> QSizeF { return pane_size_; }
  void               setPaneSize(QSizeF size);
  [[nodiscard]] auto device_pixel_ratio() const -> qreal { return device_pixel_ratio_; }
  void               setDevicePixelRatio(qreal ratio);
  [[nodiscard]] auto magnification() const -> int { return magnification_; }
  void               setMagnification(int magnification);
  [[nodiscard]] auto view_height() const -> qreal { return view_height_; }
  void               setViewHeight(qreal height);
  [[nodiscard]] auto has_region() const -> bool { return shown_region_.has_value(); }
  [[nodiscard]] auto region_rect() const -> QRectF { return region_rect_; }
  [[nodiscard]] auto display_size() const -> QSizeF { return display_size_; }
  [[nodiscard]] auto target_pixels() const -> QSize { return target_pixels_; }
  [[nodiscard]] auto screen_pixels() const -> QSize { return screen_pixels_; }
  [[nodiscard]] auto error_text() const -> QString { return error_text_; }

  /// Register slot 0 of the EditorViewportItem @p viewportItem as the target of the view. The
  /// viewport draws its patch alone (EditorViewportItem::standaloneDetail).
  Q_INVOKABLE void   bindViewport(QObject* viewportItem);
  /// Release the target of @p viewportItem; no effect for another item.
  Q_INVOKABLE void   unbindViewport(QObject* viewportItem);
  /// Move the photo in the view by @p dx, @p dy logical pixels, as a drag of the view image.
  Q_INVOKABLE void   panBy(qreal dx, qreal dy);
  /// Center the region on image point (@p u, @p v), clamped to the crop.
  Q_INVOKABLE void   centerOn(qreal u, qreal v);

  /// Register @p sink as the target of the view, without a viewport (headless host, tests). The
  /// sink address names the target. @p sink must stay valid until @ref ReleaseTarget.
  void               AttachSink(alcedo::IFrameSink* sink);
  /// Close the region and remove the target after its frames in flight.
  void               ReleaseTarget();
  [[nodiscard]] auto target_id() const -> PresentationSinkId { return target_id_; }

  /// The image session of the editor: the durable image id and the presentation stamp of its
  /// load. @p active is false while no photo is open. A new session clears the region.
  void               SetImageSession(qulonglong image_id, qulonglong session_epoch, bool active);
  /// The edit frame of the presented editor frame, in full-resolution pixels.
  void               SetEditExtent(QSize extent);
  /// The display encoding of the editor viewport; the detail viewport shows its frames with it.
  void               SetDisplayConfig(const ViewerDisplayConfig& config);
  /// Read the error of the target again; the session notified a change.
  void               SyncError();

 signals:
  void InputChanged();
  void MagnificationChanged();
  void ViewHeightChanged();
  void RegionChanged();
  void ErrorChanged();

 private:
  /// Show the region of the current inputs, or close it when the view cannot show one.
  void Refresh();
  void CloseRegion();
  void SetError(QString text);
  void ApplyViewportSession();

  Dependencies                              deps_;
  QPointer<editor_rhi::EditorViewportItem>  viewport_;
  PresentationSinkId                        target_id_ = 0;
  bool                                      shown_     = false;
  QSizeF                                    pane_size_{};
  qreal                                     device_pixel_ratio_ = 1.0;
  int                                       magnification_      = 1;
  qreal                                     view_height_        = 0.0;
  qulonglong                                image_id_           = 0;
  qulonglong                                session_epoch_      = 0;
  bool                                      image_active_       = false;
  QSize                                     edit_extent_{};
  ViewerDisplayConfig                       display_config_{};
  /// Image UV; nullopt until the region of this image session starts.
  std::optional<QPointF>                    center_uv_;
  /// The region last sent to the session; nullopt while none is shown.
  std::optional<ViewportRenderRegion>       shown_region_;
  QRectF                                    region_rect_{};
  QSizeF                                    display_size_{};
  QSize                                     target_pixels_{};
  QSize                                     screen_pixels_{};
  QString                                   error_text_;
};

}  // namespace alcedo::ui

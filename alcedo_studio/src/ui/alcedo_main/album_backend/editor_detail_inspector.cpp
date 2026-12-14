//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_detail_inspector.hpp"

#include <cmath>
#include <cstdint>
#include <utility>

#include "ui/alcedo_main/album_backend/detail_inspect_region.hpp"
#include "ui/alcedo_main/album_backend/presentation_registry.hpp"
#include "ui/editor_rhi/direct_frame_sink.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"

namespace alcedo::ui {
namespace {

auto SameRegion(const ViewportRenderRegion& a, const ViewportRenderRegion& b) -> bool {
  return a.x_ == b.x_ && a.y_ == b.y_ && a.scale_x_ == b.scale_x_ && a.scale_y_ == b.scale_y_ &&
         a.reference_width_ == b.reference_width_ && a.reference_height_ == b.reference_height_ &&
         a.target_width_ == b.target_width_ && a.target_height_ == b.target_height_;
}

auto SinkId(const alcedo::IFrameSink* sink) -> PresentationSinkId {
  // The rule of the editor targets: the sink address names the target.
  return static_cast<PresentationSinkId>(reinterpret_cast<std::uintptr_t>(sink));
}

}  // namespace

EditorDetailInspector::EditorDetailInspector(Dependencies deps, QObject* parent)
    : QObject(parent), deps_(std::move(deps)) {}

EditorDetailInspector::~EditorDetailInspector() { ReleaseTarget(); }

void EditorDetailInspector::setShown(bool shown) {
  if (shown_ == shown) {
    return;
  }
  shown_ = shown;
  emit InputChanged();
  Refresh();
}

void EditorDetailInspector::setPaneSize(QSizeF size) {
  if (pane_size_ == size) {
    return;
  }
  pane_size_ = size;
  emit InputChanged();
  Refresh();
}

void EditorDetailInspector::setDevicePixelRatio(qreal ratio) {
  if (!std::isfinite(ratio) || ratio <= 0.0 || device_pixel_ratio_ == ratio) {
    return;
  }
  device_pixel_ratio_ = ratio;
  emit InputChanged();
  Refresh();
}

void EditorDetailInspector::setMagnification(int magnification) {
  if (magnification < kDetailInspectMinMagnification ||
      magnification > kDetailInspectMaxMagnification || magnification_ == magnification) {
    return;
  }
  magnification_ = magnification;
  emit MagnificationChanged();
  Refresh();
}

void EditorDetailInspector::setViewHeight(qreal height) {
  if (!std::isfinite(height) || height < 0.0 || view_height_ == height) {
    return;
  }
  view_height_ = height;
  emit ViewHeightChanged();
}

void EditorDetailInspector::bindViewport(QObject* viewportItem) {
  auto* item = qobject_cast<editor_rhi::EditorViewportItem*>(viewportItem);
  if (item == nullptr || viewport_ == item) {
    return;
  }
  ReleaseTarget();
  viewport_ = item;
  item->setStandaloneDetail(true);
  item->setDisplayConfig(display_config_);
  ApplyViewportSession();
  AttachSink(item->frameSink());
}

void EditorDetailInspector::unbindViewport(QObject* viewportItem) {
  if (viewportItem == nullptr || viewport_.data() != viewportItem) {
    return;
  }
  ReleaseTarget();
}

void EditorDetailInspector::AttachSink(alcedo::IFrameSink* sink) {
  if (sink == nullptr || !deps_.registry) {
    return;
  }
  const auto id = SinkId(sink);
  if (target_id_ == id) {
    return;
  }
  if (target_id_ != 0) {
    // Another sink: the previous target goes first. A viewport binding keeps its item.
    const QPointer<editor_rhi::EditorViewportItem> item = viewport_;
    ReleaseTarget();
    viewport_ = item;
  }
  if (!deps_.registry->Register(id, PresentationTarget{.frame_sink = sink})) {
    return;
  }
  target_id_ = id;
  Refresh();
}

void EditorDetailInspector::ReleaseTarget() {
  if (target_id_ == 0) {
    viewport_.clear();
    return;
  }
  if (viewport_) {
    // A frame in flight that waits for the scene graph fails at once, so the target can go
    // without waiting for the GUI thread.
    viewport_->suspendPresentation();
  }
  CloseRegion();
  const auto id = std::exchange(target_id_, 0);
  if (deps_.registry) {
    deps_.registry->Unregister(id);
  }
  viewport_.clear();
  SetError({});
}

void EditorDetailInspector::panBy(qreal dx, qreal dy) {
  if (!center_uv_.has_value()) {
    return;
  }
  center_uv_ = PanDetailInspectCenter(*center_uv_, QPointF(dx, dy), device_pixel_ratio_,
                                      edit_extent_, magnification_);
  Refresh();
}

void EditorDetailInspector::centerOn(qreal u, qreal v) {
  if (!std::isfinite(u) || !std::isfinite(v)) {
    return;
  }
  center_uv_ = QPointF(u, v);
  Refresh();
}

void EditorDetailInspector::SetImageSession(qulonglong image_id, qulonglong session_epoch,
                                            bool active) {
  const bool new_session = image_id != image_id_ || session_epoch != session_epoch_;
  image_active_          = active && image_id != 0;
  if (new_session) {
    image_id_      = image_id;
    session_epoch_ = session_epoch;
    // A region of the previous photo: the view starts again at the view of the next one, and
    // waits for the edit frame of its first editor frame.
    CloseRegion();
    center_uv_.reset();
    edit_extent_ = {};
    SetError({});
    ApplyViewportSession();
  }
  Refresh();
}

void EditorDetailInspector::SetEditExtent(QSize extent) {
  if (edit_extent_ == extent) {
    return;
  }
  edit_extent_ = extent;
  Refresh();
}

void EditorDetailInspector::SetDisplayConfig(const ViewerDisplayConfig& config) {
  display_config_ = config;
  if (viewport_) {
    viewport_->setDisplayConfig(config);
  }
}

void EditorDetailInspector::SyncError() {
  if (target_id_ == 0 || !deps_.region_error) {
    SetError({});
    return;
  }
  SetError(QString::fromStdString(deps_.region_error(target_id_)));
}

void EditorDetailInspector::Refresh() {
  if (target_id_ == 0 || !shown_ || !image_active_ || edit_extent_.isEmpty()) {
    CloseRegion();
    return;
  }
  if (!center_uv_.has_value()) {
    // The view opens on the middle of what the main view shows.
    std::optional<QPointF> center;
    if (deps_.visible_center) {
      center = deps_.visible_center();
    }
    center_uv_ = center.value_or(QPointF(0.5, 0.5));
  }
  const auto computed = ComputeDetailInspectRegion(*center_uv_, pane_size_, device_pixel_ratio_,
                                                   edit_extent_, magnification_);
  if (!computed.has_value()) {
    CloseRegion();
    return;
  }
  // The stored center is clamped too, so a drag past the crop edge does not build up.
  center_uv_ = computed->center_uv;
  // A photo smaller than the region at both magnifications keeps its region but not its size:
  // the view image grows without a new render.
  const bool same_region =
      shown_region_.has_value() && SameRegion(*shown_region_, computed->region);
  if (same_region && screen_pixels_ == computed->screen_pixels) {
    return;
  }
  shown_region_  = computed->region;
  region_rect_   = computed->uv_rect;
  display_size_  = computed->display_size;
  target_pixels_ = computed->target_pixels;
  screen_pixels_ = computed->screen_pixels;
  if (!same_region && deps_.show_region) {
    deps_.show_region(target_id_, computed->region);
  }
  emit RegionChanged();
}

void EditorDetailInspector::CloseRegion() {
  if (!shown_region_.has_value()) {
    return;
  }
  shown_region_.reset();
  if (target_id_ != 0 && deps_.close_region) {
    deps_.close_region(target_id_);
  }
  emit RegionChanged();
}

void EditorDetailInspector::SetError(QString text) {
  if (error_text_ == text) {
    return;
  }
  error_text_ = std::move(text);
  emit ErrorChanged();
}

void EditorDetailInspector::ApplyViewportSession() {
  if (!viewport_ || image_id_ == 0) {
    return;
  }
  // A new session drops the frames of the previous photo from the view image.
  viewport_->setImageIdentity(image_id_);
  viewport_->setSessionEpoch(session_epoch_);
}

}  // namespace alcedo::ui

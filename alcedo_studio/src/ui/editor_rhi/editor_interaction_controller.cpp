//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/editor_rhi/editor_interaction_controller.hpp"

#include <QtQml/qqml.h>

#include <QAbstractAnimation>
#include <QGuiApplication>
#include <QStyleHints>
#include <algorithm>
#include <cmath>
#include <mutex>

#include "edit/geometry/frame_orientation.hpp"
#include "ui/editor_rhi/ai_mask_input_overlay_item.hpp"
#include "ui/editor_rhi/editor_overlay_item.hpp"
#include "ui/editor_rhi/editor_viewport_item.hpp"
#include "ui/editor_rhi/viewport_photo_slots.hpp"

namespace alcedo::editor_rhi {
namespace {

constexpr float kMinInteractiveZoom = ViewTransformController::kMinInteractiveZoom;
constexpr float kMaxInteractiveZoom = ViewTransformController::kMaxInteractiveZoom;

}  // namespace

EditorInteractionController::EditorInteractionController(QObject* parent) : QObject(parent) {
  zoom_animation_ = new QVariantAnimation(this);
  zoom_animation_->setEasingCurve(QEasingCurve::OutCubic);
  connect(zoom_animation_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
    const auto result = view_transform_controller_.ApplyAnimationProgress(
        viewer_state_, widgetInfo(), interactionImageInfo(),
        std::clamp(static_cast<float>(value.toDouble()), 0.0f, 1.0f));
    applyViewTransformResult(result);
  });
  connect(zoom_animation_, &QVariantAnimation::finished, this, [this]() {
    // Keep routing suppressed while the final transform restarts the settle
    // timer. Clearing first would emit an immediate request and leave the
    // previous timer armed for a duplicate DetailRefresh.
    const auto result = view_transform_controller_.ApplyAnimationFinished(
        viewer_state_, widgetInfo(), interactionImageInfo());
    applyViewTransformResult(result);
    suppress_view_change_routing_ = false;
  });

  click_toggle_timer_ = new QTimer(this);
  click_toggle_timer_->setSingleShot(true);
  connect(click_toggle_timer_, &QTimer::timeout, this, [this]() {
    const auto result = view_transform_controller_.HandleClickToggleTimeout(
        viewer_state_, widgetInfo(), interactionImageInfo());
    applyViewTransformResult(result);
  });

  // Keep settled-interaction semantics. Progress
  // updates restart this timer, so a DetailRefresh is sent only for the final
  // stable viewport and does not depend solely on animation-finished delivery.
  view_interaction_settle_timer_ = new QTimer(this);
  view_interaction_settle_timer_->setSingleShot(true);
  connect(view_interaction_settle_timer_, &QTimer::timeout, this, [this] {
    emitViewChange(zoom() > 1.0f + 1.0e-4f ? ViewChangeKind::DetailRefresh
                                           : ViewChangeKind::ZoomPan);
  });

  // Every change of the view, the metrics, the render reference, or the presentation mode emits
  // one of these two.
  connect(this, &EditorInteractionController::viewChanged, this,
          &EditorInteractionController::updateVisibleImageRect);
  connect(this, &EditorInteractionController::viewStateChanged, this,
          &EditorInteractionController::updateVisibleImageRect);
}

auto EditorInteractionController::zoom() const -> float {
  return viewer_state_.GetViewTransform().zoom;
}

auto EditorInteractionController::panX() const -> float {
  return viewer_state_.GetViewTransform().pan.x();
}

auto EditorInteractionController::panY() const -> float {
  return viewer_state_.GetViewTransform().pan.y();
}

auto EditorInteractionController::cropToolEnabled() const -> bool {
  return viewer_state_.GetCropOverlay().tool_enabled;
}

auto EditorInteractionController::cropOverlayVisible() const -> bool {
  return viewer_state_.GetCropOverlay().overlay_visible;
}

auto EditorInteractionController::cropRectNormalized() const -> QRectF {
  return viewer_state_.GetCropOverlay().rect;
}

auto EditorInteractionController::cropRotationDegrees() const -> float {
  return viewer_state_.GetCropOverlay().rotation_degrees;
}

auto EditorInteractionController::rotationLabelDegrees() const -> float {
  const float angle = cropRotationDegrees();
  return FrameOrientationReflects(displayed_mask_geometry_.orientation) ? -angle : angle;
}

auto EditorInteractionController::aspectLocked() const -> bool {
  return viewer_state_.GetCropOverlay().aspect_locked;
}

auto EditorInteractionController::aspectRatio() const -> float {
  return viewer_state_.GetCropOverlay().aspect_ratio;
}

auto EditorInteractionController::angleBadgeItemPos() const -> QPointF {
  const auto geometry = overlayGeometry();
  if (!geometry.crop_corners_valid) {
    return {};
  }
  return geometry.angle_badge_widget;
}

auto EditorInteractionController::overlayGeometryValid() const -> bool {
  return overlayGeometry().crop_corners_valid;
}

void EditorInteractionController::setCropFitMargin(qreal margin) {
  if (crop_fit_margin_ == margin) {
    return;
  }
  crop_fit_margin_ = margin;
  emitViewAndOverlay();
}

void EditorInteractionController::setCropToolEnabled(bool enabled) {
  if (viewer_state_.GetCropOverlay().tool_enabled == enabled) {
    return;
  }
  stopZoomAnimation();
  // Disabling cancels an in-flight crop drag so a later
  // release cannot commit a stale rect after the tool is off.
  if (!enabled) {
    crop_interaction_controller_.Cancel(viewer_state_);
  }
  viewer_state_.SetCropToolEnabled(enabled);
  const auto result =
      view_transform_controller_.HandleCropToolEnabledChanged(viewer_state_, enabled);
  applyViewTransformResult(result);
  emit cropToolChanged();
  emit cropChanged();
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::setCropOverlayVisible(bool visible) {
  if (viewer_state_.GetCropOverlay().overlay_visible == visible) {
    return;
  }
  if (!visible) {
    crop_interaction_controller_.Cancel(viewer_state_);
    applyCursor(std::nullopt, true);
  }
  viewer_state_.SetCropOverlayVisible(visible);
  emit cropChanged();
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::setCropRectNormalized(const QRectF& rect) {
  auto         crop = viewer_state_.GetCropOverlay();
  const QRectF next = rect.normalized();
  if (crop.rect == next) {
    return;
  }
  // Pointer drags own the rect until release; a document echo must not move it.
  crop_interaction_controller_.Cancel();
  crop.rect = next;
  viewer_state_.SetCropOverlayState(crop);
  emit cropChanged();
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::setCropRotationDegrees(float degrees) {
  const float normalized = CropGeometry::NormalizeAngleDegrees(degrees);
  auto        crop       = viewer_state_.GetCropOverlay();
  if (std::abs(crop.rotation_degrees - normalized) < 1.0e-5f) {
    return;
  }
  crop_interaction_controller_.Cancel();
  crop.rotation_degrees = normalized;
  viewer_state_.SetCropOverlayState(crop);
  emit cropChanged();
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

QRectF EditorInteractionController::clampCropRect(const QRectF& rect, float degrees) const {
  const Extent2D source = displayed_mask_geometry_.full_reference_extent;
  if (source.Empty()) {
    return rect.normalized();
  }
  return CropGeometry::ClampCrop(rect, degrees, source);
}

void EditorInteractionController::setCropAspectLock(bool enabled, float aspect_ratio) {
  auto        crop  = viewer_state_.GetCropOverlay();
  const float ratio = CropGeometry::ClampAspectRatio(aspect_ratio);
  if (crop.aspect_locked == enabled && std::abs(crop.aspect_ratio - ratio) < 1.0e-5f) {
    return;
  }
  crop.aspect_locked = enabled;
  crop.aspect_ratio  = ratio;
  viewer_state_.SetCropOverlayState(crop);
  emit cropChanged();
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::setPresentationMode(int mode) {
  const auto next = mode == static_cast<int>(FramePresentationMode::RoiFrame)
                        ? FramePresentationMode::RoiFrame
                        : FramePresentationMode::FullFrame;
  if (presentation_mode_ == next) {
    return;
  }
  presentation_mode_ = next;
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::setDetailRoiVisible(bool visible) {
  if (detail_roi_visible_ == visible) {
    return;
  }
  detail_roi_visible_ = visible;
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::setDetailRoiNormalized(const QRectF& rect_uv) {
  const QRectF next = rect_uv.normalized();
  if (detail_roi_uv_ == next) {
    return;
  }
  detail_roi_uv_ = next;
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::resetPresentationStateForNewImage() {
  stopZoomAnimation();
  crop_interaction_controller_.Cancel(viewer_state_);
  applyCursor(std::nullopt, true);

  auto crop             = viewer_state_.GetCropOverlay();
  crop.tool_enabled     = false;
  crop.overlay_visible  = false;
  crop.rect             = QRectF(0.0, 0.0, 1.0, 1.0);
  crop.rotation_degrees = 0.0f;
  crop.aspect_locked    = false;
  viewer_state_.SetCropOverlayState(crop);

  presentation_mode_         = FramePresentationMode::FullFrame;
  detail_roi_visible_        = false;
  detail_roi_uv_             = QRectF(0.0, 0.0, 1.0, 1.0);
  displayed_mask_geometry_  = {};

  viewer_state_.SetViewTransform(ViewTransformController::kMinInteractiveZoom,
                                 QVector2D(0.0f, 0.0f));
  viewer_state_.SetRenderReferenceSize(0, 0);
  updateViewportRenderRegionCache();

  emit cropToolChanged();
  emit cropChanged();
  emit imageGeometryChanged();
  emit overlayGeometryChanged();
  emit viewChanged();
  emit viewStateChanged();
  emit viewZoomChanged(zoom());
  emit zoomLabelChanged();
}

void EditorInteractionController::setInteractionEnabled(bool enabled) {
  if (interaction_enabled_ == enabled) {
    return;
  }
  interaction_enabled_ = enabled;
  if (!enabled) {
    crop_interaction_controller_.Cancel(viewer_state_);
    stopZoomAnimation();
    applyCursor(std::nullopt, true);
    emit overlayGeometryChanged();
  }
  emit interactionEnabledChanged();
}

void EditorInteractionController::setViewportMetrics(qreal width, qreal height,
                                                     qreal devicePixelRatio) {
  const int   w   = std::max(1, static_cast<int>(std::lround(width)));
  const int   h   = std::max(1, static_cast<int>(std::lround(height)));
  const float dpr = static_cast<float>(std::max(devicePixelRatio, 1.0e-4));
  if (widget_info_.widget_width == w && widget_info_.widget_height == h &&
      std::abs(widget_info_.device_pixel_ratio - dpr) < 1.0e-5f) {
    return;
  }
  widget_info_ = {w, h, dpr};
  // The zoom-field ceiling depends on viewport size/DPR; update it before
  // reconciling so a clamp uses the new ceiling.
  applyMaxZoomToController();
  // Capture transform before reconcile so we can detect no-op clamps that still
  // need a viewChanged when the caller expects a metrics-driven push.
  const auto before = viewer_state_.GetViewTransform();
  reconcileViewTransformForRenderReference();
  updateViewportRenderRegionCache();
  emit       viewportMetricsChanged();
  emit       overlayGeometryChanged();
  emit       viewStateChanged();
  // If reconcile did not emit (no clamp change), still notify the viewport so
  // photograph sampling matches the new letterbox after a pure size change.
  const auto after = viewer_state_.GetViewTransform();
  if (std::abs(before.zoom - after.zoom) <= 1.0e-5f &&
      (before.pan - after.pan).lengthSquared() <= 1.0e-8f) {
    emit viewChanged();
  }
  // trueZoom depends on viewport size/DPR (fitFraction) even if the zoom field
  // is unchanged, so the readout must refresh.
  emit zoomLabelChanged();
  // Phase 5D: a metrics change (size/dpr) is a Resize — the viewport re-samples
  // the current full frame; render-pass QRhi objects are rebuilt in initialize()
  // without invalidating active image generation (D8). Emitted after the view
  // push so the sink region reflects the new letterbox.
  emitViewChange(ViewChangeKind::Resize);
}

void EditorInteractionController::setRenderReferenceSize(int width, int height) {
  width               = std::max(0, width);
  height              = std::max(0, height);
  const auto snapshot = viewer_state_.Snapshot();
  if (snapshot.render_reference_width == width && snapshot.render_reference_height == height) {
    return;
  }
  viewer_state_.SetRenderReferenceSize(width, height);
  reconcileViewTransformForRenderReference();
  updateViewportRenderRegionCache();
  emit imageGeometryChanged();
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::forceRenderReferenceSize(int width, int height) {
  width  = std::max(0, width);
  height = std::max(0, height);
  // Always write and notify so equal-output-size image switches re-bind crop/zoom
  // math to the pipeline output, even when the previous image used the same size.
  viewer_state_.SetRenderReferenceSize(width, height);
  reconcileViewTransformForRenderReference();
  updateViewportRenderRegionCache();
  emit imageGeometryChanged();
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::handleHoverMove(qreal x, qreal y) {
  if (!interaction_enabled_) {
    return;
  }
  const QPointF pos(x, y);
  const auto    snapshot = overlaySnapshot();
  const auto    geometry = EditViewerOverlayGeometry::Build(snapshot);
  const auto    hover    = EditViewerOverlayGeometry::ComputeHover(snapshot, geometry, pos);
  applyCursor(hover.cursor, !hover.cursor.has_value());
}

void EditorInteractionController::handlePress(qreal x, qreal y, int button) {
  if (!interaction_enabled_) {
    return;
  }
  const QPointF pos(x, y);
  const auto    qt_button = static_cast<Qt::MouseButton>(button);

  if (qt_button == Qt::LeftButton) {
    const auto crop_result =
        crop_interaction_controller_.HandlePress(viewer_state_, maskEditViewMapping(), pos);
    if (crop_result.consumed) {
      applyCropInteractionResult(crop_result);
      return;
    }
  }

  if ((qt_button == Qt::LeftButton || qt_button == Qt::MiddleButton) && !viewLockedToFit()) {
    const auto crop_state = viewer_state_.GetCropOverlay();
    stopZoomAnimation();
    const auto result = view_transform_controller_.HandlePanPress(
        crop_state.tool_enabled && crop_state.overlay_visible, pos.toPoint());
    if (result.consumed) {
      pointer_pan_active_  = true;
      pointer_pan_changed_ = false;
      applyViewTransformResult(result);
    }
  }
}

void EditorInteractionController::handleMove(qreal x, qreal y, int buttons) {
  if (!interaction_enabled_) {
    return;
  }
  const QPointF pos(x, y);
  const auto    qt_buttons  = static_cast<Qt::MouseButtons>(buttons);

  const auto    crop_result = crop_interaction_controller_.HandleMove(
      viewer_state_, maskEditViewMapping(), qt_buttons, pos);
  if (crop_result.consumed) {
    applyCropInteractionResult(crop_result);
    return;
  }

  const auto result = view_transform_controller_.HandlePanMove(
      viewer_state_, widgetInfo(), interactionImageInfo(), pos.toPoint());
  if (result.consumed) {
    applyViewTransformResult(result);
    return;
  }

  handleHoverMove(x, y);
}

void EditorInteractionController::handleRelease(qreal x, qreal y, int button) {
  if (!interaction_enabled_) {
    return;
  }
  const QPointF pos(x, y);
  const auto    qt_button = static_cast<Qt::MouseButton>(button);

  if (qt_button == Qt::LeftButton) {
    const auto crop_result = crop_interaction_controller_.HandleRelease(viewer_state_);
    if (crop_result.consumed) {
      applyCropInteractionResult(crop_result);
    }
  }

  const auto crop_state = viewer_state_.GetCropOverlay();
  const auto result     = view_transform_controller_.HandlePanRelease(
      viewer_state_, crop_state.tool_enabled && crop_state.overlay_visible, qt_button, pos);
  if (result.consumed) {
    applyViewTransformResult(result);
  }

  const bool request_final_detail =
      pointer_pan_active_ && pointer_pan_changed_ && zoom() > 1.0f + 1.0e-4f;
  pointer_pan_active_  = false;
  pointer_pan_changed_ = false;
  if (request_final_detail) {
    scheduleViewChangeAfterInteractionSettles();
  }

  handleHoverMove(x, y);
}

void EditorInteractionController::handleDoubleTap(qreal x, qreal y) {
  if (!interaction_enabled_) {
    return;
  }
  const auto crop_state = viewer_state_.GetCropOverlay();
  if (crop_state.tool_enabled && crop_state.overlay_visible) {
    const auto crop_result =
        crop_interaction_controller_.HandleDoubleClick(viewer_state_, maskEditViewMapping());
    if (crop_result.consumed) {
      applyCropInteractionResult(crop_result);
      return;
    }
  }

  if (viewLockedToFit()) {
    return;
  }
  stopZoomAnimation();
  const auto result = view_transform_controller_.HandleDoubleClick(
      viewer_state_, widgetInfo(), interactionImageInfo(), QPointF(x, y));
  applyViewTransformResult(result);
}

void EditorInteractionController::handleWheel(qreal x, qreal y, int angleDeltaY, int pixelDeltaX,
                                              int pixelDeltaY, int modifiers, bool synthesized) {
  if (!interaction_enabled_ || viewLockedToFit()) {
    return;
  }
  const QPointF pos(x, y);
  const auto    qt_modifiers = static_cast<Qt::KeyboardModifiers>(modifiers);

  // A mouse wheel step (no pixel delta) zooms with or without Ctrl. A trackpad
  // scroll (pixel delta) pans, and zooms only with Ctrl. Pinch also zooms.
  const bool    ctrl_held    = (qt_modifiers & Qt::ControlModifier) == Qt::ControlModifier;
  if (ctrl_held || !synthesized) {
    interruptZoomAnimation();
    const auto result = view_transform_controller_.HandleWheelZoom(
        viewer_state_, widgetInfo(), interactionImageInfo(), angleDeltaY, pos);
    applyViewTransformResult(result);
    return;
  }

  QPoint pixel_delta(pixelDeltaX, pixelDeltaY);
  if (pixel_delta.isNull() && angleDeltaY != 0) {
    pixel_delta = QPoint(0, angleDeltaY / 4);
  }
  if (!pixel_delta.isNull()) {
    interruptZoomAnimation();
    const auto result = view_transform_controller_.HandleWheelPan(
        viewer_state_, widgetInfo(), interactionImageInfo(), pixel_delta);
    applyViewTransformResult(result);
  }
}

void EditorInteractionController::handlePinch(qreal x, qreal y, qreal scaleDelta) {
  if (!interaction_enabled_ || viewLockedToFit()) {
    return;
  }
  interruptZoomAnimation();
  const float value = static_cast<float>(scaleDelta);
  if (std::abs(value) <= 1.0e-4f) {
    return;
  }
  const auto result = view_transform_controller_.HandlePinchZoom(
      viewer_state_, widgetInfo(), interactionImageInfo(), value, QPointF(x, y));
  applyViewTransformResult(result);
}

void EditorInteractionController::handlePinchTo(qreal x, qreal y, qreal targetZoom) {
  if (!interaction_enabled_ || viewLockedToFit()) {
    return;
  }
  interruptZoomAnimation();
  const auto result = view_transform_controller_.HandlePinchZoomTo(
      viewer_state_, widgetInfo(), interactionImageInfo(), static_cast<float>(targetZoom),
      QPointF(x, y));
  applyViewTransformResult(result);
}

void EditorInteractionController::beginViewInputSequence() {
  view_input_sequence_active_  = true;
  view_input_sequence_changed_ = false;
  if (view_interaction_settle_timer_) {
    view_interaction_settle_timer_->stop();
  }
}

void EditorInteractionController::finishViewInputSequence() {
  const bool request_final_detail =
      view_input_sequence_active_ && view_input_sequence_changed_ && zoom() > 1.0f + 1.0e-4f;
  view_input_sequence_active_  = false;
  view_input_sequence_changed_ = false;
  if (request_final_detail) {
    scheduleViewChangeAfterInteractionSettles();
  }
}

void EditorInteractionController::handleLeave() { applyCursor(std::nullopt, true); }

void EditorInteractionController::resetView() {
  stopZoomAnimation();
  const auto result = view_transform_controller_.ResetView(viewer_state_);
  applyViewTransformResult(result);
}

void EditorInteractionController::zoomToActualPixels() {
  if (!interaction_enabled_ || viewLockedToFit()) {
    return;
  }
  const float ff = fitFraction();
  if (ff <= 0.0f) {
    return;
  }
  stopZoomAnimation();
  // 1:1 = zoom field 1/fitFraction. Clamp to [fit, maxField] so images that
  // already exceed 100% at fit land at fit instead of below the floor.
  const float     target_field = std::clamp(1.0f / ff, kMinInteractiveZoom, maxZoomField());
  const QVector2D target_pan =
      ViewportMapper::ClampPanForZoom(widgetInfo(), interactionImageInfo(), target_field,
                                      QVector2D(0.0f, 0.0f), kMinInteractiveZoom, maxZoomField());
  viewer_state_.SetViewTransform(target_field, target_pan);
  updateViewportRenderRegionCache();
  emitViewAndOverlay();
  emit zoomLabelChanged();
  emit viewZoomChanged(target_field);
  // One-shot jump (no interaction ticks) routes immediately — DetailRefresh for
  // a zoomed-in 1:1 so the high-res patch renders, else a ZoomPan re-sample.
  emitViewChange(target_field > 1.0f + 1.0e-4f ? ViewChangeKind::DetailRefresh
                                               : ViewChangeKind::ZoomPan);
}

void EditorInteractionController::centerOnImagePoint(qreal u, qreal v) {
  const auto image = interactionImageInfo();
  if (!interaction_enabled_ || viewLockedToFit() || image.image_width <= 0 ||
      image.image_height <= 0) {
    return;
  }
  const float     current = zoom();
  const QVector2D pan     = ViewportMapper::ClampPanForZoom(
      widgetInfo(), image, current,
      ViewportMapper::PanCenteringImageUv(QPointF(u, v), widgetInfo(), image, current),
      kMinInteractiveZoom, maxZoomField());
  applyNavigatorView(current, pan);
}

void EditorInteractionController::zoomAtImagePoint(qreal u, qreal v, int angleDeltaY) {
  const auto image = interactionImageInfo();
  if (!interaction_enabled_ || viewLockedToFit() || angleDeltaY == 0 || image.image_width <= 0 ||
      image.image_height <= 0) {
    return;
  }
  const auto    view   = viewer_state_.GetViewTransform();
  const float   target = std::clamp(view.zoom * std::pow(ViewTransformController::kWheelZoomStep,
                                                         static_cast<float>(angleDeltaY) / 120.0f),
                                    kMinInteractiveZoom, maxZoomField());
  const QPointF uv(std::clamp(u, 0.0, 1.0), std::clamp(v, 0.0, 1.0));
  const auto    anchor =
      ViewportMapper::ImageUvToWidgetPoint(uv, widgetInfo(), image, view.zoom, view.pan);
  const bool on_screen = anchor.has_value() && anchor->x() >= 0.0 &&
                         anchor->x() <= widget_info_.widget_width && anchor->y() >= 0.0 &&
                         anchor->y() <= widget_info_.widget_height;
  QVector2D pan = on_screen
                      ? ViewportMapper::ComputeAnchoredPan(*anchor, widgetInfo(), image, view.zoom,
                                                           view.pan, target, view.pan)
                      : ViewportMapper::PanCenteringImageUv(uv, widgetInfo(), image, target);
  pan = ViewportMapper::ClampPanForZoom(widgetInfo(), image, target, pan, kMinInteractiveZoom,
                                        maxZoomField());
  if (target <= kMinInteractiveZoom + 1.0e-4f) {
    pan = QVector2D(0.0f, 0.0f);
  }
  applyNavigatorView(target, pan);
}

void EditorInteractionController::resetCropToFull() {
  setCropRectNormalized(QRectF(0.0, 0.0, 1.0, 1.0));
  setCropRotationDegrees(0.0f);
  setCropAspectLock(false, 1.0f);
}

QPointF EditorInteractionController::itemPointToImageUv(qreal x, qreal y) const {
  const auto view = presentation_mode_ == FramePresentationMode::RoiFrame
                        ? ViewTransformState{}
                        : cropFittedView(viewer_state_.GetViewTransform());
  const auto uv =
      ViewportMapper::WidgetPointToImageUv(QPointF(x, y), widgetInfo(), interactionImageInfo(),
                                           view.zoom, view.pan);
  return uv.value_or(QPointF());
}

QPointF EditorInteractionController::imageUvToItemPoint(qreal u, qreal v) const {
  const auto view = presentation_mode_ == FramePresentationMode::RoiFrame
                        ? ViewTransformState{}
                        : cropFittedView(viewer_state_.GetViewTransform());
  const auto point =
      ViewportMapper::ImageUvToWidgetPoint(QPointF(u, v), widgetInfo(), interactionImageInfo(),
                                           view.zoom, view.pan);
  return point.value_or(QPointF());
}

bool EditorInteractionController::isItemPointInsideImage(qreal x, qreal y) const {
  const auto view = presentation_mode_ == FramePresentationMode::RoiFrame
                        ? ViewTransformState{}
                        : cropFittedView(viewer_state_.GetViewTransform());
  return ViewportMapper::WidgetPointToImageUv(QPointF(x, y), widgetInfo(), interactionImageInfo(),
                                              view.zoom, view.pan)
      .has_value();
}

void EditorInteractionController::setDisplayedMaskGeometry(const ResolvedRenderGeometry& geometry) {
  const auto& current = displayed_mask_geometry_;
  const bool  same_projective =
      (!current.projective && !geometry.projective) ||
      (current.projective && geometry.projective &&
       current.projective->render_to_reference == geometry.projective->render_to_reference &&
       current.projective->reference_to_render == geometry.projective->reference_to_render);
  const bool same = same_projective && current.orientation == geometry.orientation &&
                    current.editing_crop_plane == geometry.editing_crop_plane &&
                    current.full_reference_extent == geometry.full_reference_extent &&
                    current.render_extent == geometry.render_extent &&
                    current.edit_extent == geometry.edit_extent &&
                    current.decoded_extent == geometry.decoded_extent &&
                    MatrixApproxEqual(current.render_to_reference, geometry.render_to_reference) &&
                    MatrixApproxEqual(current.reference_to_render, geometry.reference_to_render) &&
                    MatrixApproxEqual(current.reference_to_edit, geometry.reference_to_edit) &&
                    MatrixApproxEqual(current.edit_to_render, geometry.edit_to_render) &&
                    MatrixApproxEqual(current.decoded_to_reference, geometry.decoded_to_reference);
  if (same) {
    return;
  }
  const auto previous_fit    = cropFittedView({});
  const bool source_changed  = current.full_reference_extent != geometry.full_reference_extent;
  const bool display_changed = current.edit_extent != geometry.edit_extent;
  displayed_mask_geometry_   = geometry;
  const auto next_fit        = cropFittedView({});
  const bool fit_changed     = previous_fit.zoom != next_fit.zoom || previous_fit.pan != next_fit.pan;
  if (display_changed || fit_changed) {
    // True zoom and the zoom-field ceiling are defined against the displayed
    // photograph's source pixels.
    applyMaxZoomToController();
    reconcileViewTransformForRenderReference();
    emit zoomLabelChanged();
  }
  if (source_changed) {
    emit imageGeometryChanged();
  }
  if (fit_changed) {
    emit viewStateChanged();
  }
  // The Mask and crop mapping basis changed with the presented frame; overlays
  // holding mapped handles must rebuild even before the next pointer event.
  emit overlayGeometryChanged();
}

auto EditorInteractionController::maskEditViewMapping() const -> MaskEditViewMapping {
  MaskEditViewMapping mapping;
  mapping.widget = widgetInfo();
  // The displayed photograph (render-reference size once a frame arrived).
  mapping.photograph = interactionImageInfo();
  mapping.geometry   = displayed_mask_geometry_;
  mapping.presentation = presentation_mode_;
  const auto view      = cropFittedView(viewer_state_.GetViewTransform());
  mapping.zoom         = view.zoom;
  mapping.pan          = view.pan;
  if (presentation_mode_ == FramePresentationMode::RoiFrame) {
    mapping.zoom = 1.0f;
    mapping.pan  = QVector2D(0.0f, 0.0f);
    mapping.displayed_roi = FrameRoiRect{
        static_cast<float>(detail_roi_uv_.x()),
        static_cast<float>(detail_roi_uv_.y()),
        static_cast<float>(detail_roi_uv_.width()),
        static_cast<float>(detail_roi_uv_.height()),
    };
  }
  return mapping;
}

auto EditorInteractionController::MapItemToMaskReference(qreal x, qreal y, bool allow_outside) const
    -> std::optional<MaskReferenceSample> {
  return MaskEditGeometry::MapItemToReference(maskEditViewMapping(), QPointF(x, y),
                                               allow_outside);
}

auto EditorInteractionController::MapMaskReferenceToItem(Vector2 reference_pixels) const
    -> std::optional<QPointF> {
  return MaskEditGeometry::MapReferenceToItem(maskEditViewMapping(), reference_pixels);
}

auto EditorInteractionController::maskEditMappingIdentity() const -> MaskEditMappingIdentity {
  return MaskEditGeometry::Identity(maskEditViewMapping());
}

auto EditorInteractionController::overlaySnapshot() const -> EditViewerOverlaySnapshot {
  EditViewerOverlaySnapshot snapshot;
  snapshot.viewer_state       = viewer_state_.Snapshot();
  snapshot.widget_info        = widget_info_;
  snapshot.image_info         = interactionImageInfo();
  snapshot.mapping            = maskEditViewMapping();
  snapshot.presentation_mode  = presentation_mode_;
  snapshot.detail_roi_visible = detail_roi_visible_;
  snapshot.detail_roi_uv      = detail_roi_uv_;
  snapshot.crop_rotation_active = crop_interaction_controller_.RotationActive();
  snapshot.crop_drag_active     = crop_interaction_controller_.DragActive();
  return snapshot;
}

auto EditorInteractionController::overlayGeometry() const -> CropOverlayWidgetGeometry {
  return EditViewerOverlayGeometry::Build(overlaySnapshot());
}

auto EditorInteractionController::viewerViewState() const -> ViewerViewState {
  ViewerViewState state;
  state.snapshot                   = viewer_state_.Snapshot();
  state.prefer_interactive_primary = state.snapshot.view_transform.zoom > 1.0f + 1.0e-4f;
  state.allow_detail_patch         = state.prefer_interactive_primary;
  state.snapshot.view_transform = cropFittedView(state.snapshot.view_transform);
  return state;
}

void EditorInteractionController::applyViewStateToViewport(QObject* viewportItem) {
  auto* item = qobject_cast<EditorViewportItem*>(viewportItem);
  if (!item) {
    return;
  }
  // Always refresh the region cache before hand-off so DirectFrameSink ROI requests
  // match the controller after zoom/pan/resize.
  updateViewportRenderRegionCache();
  const auto state = viewerViewState();
  item->setViewState(state);
  // Photo slot 1 (side B of a comparison, #1326 step 3) shows the part of the source that slot 0
  // shows. Before slot 1 presented a frame there is nothing to map.
  const auto& slot_1_geometry = item->presentedFrameGeometry(1);
  if (!slot_1_geometry.render_extent.Empty()) {
    item->setPhotoSlotViewState(
        1, MapPhotoSlotViewState(state, item->presentedFrameGeometry(0), slot_1_geometry,
                                 widget_info_));
  }
}

void EditorInteractionController::applyViewTransformForTest(float next_zoom, float pan_x,
                                                            float pan_y) {
  stopZoomAnimation();
  const float     clamped_zoom = std::clamp(next_zoom, kMinInteractiveZoom, kMaxInteractiveZoom);
  const QVector2D pan = ViewportMapper::ClampPanForZoom(widgetInfo(), interactionImageInfo(),
                                                        clamped_zoom, QVector2D(pan_x, pan_y),
                                                        kMinInteractiveZoom, kMaxInteractiveZoom);
  viewer_state_.SetViewTransform(clamped_zoom, pan);
  updateViewportRenderRegionCache();
  emitViewAndOverlay();
  emit viewZoomChanged(clamped_zoom);
}

auto EditorInteractionController::interactionImageInfo() const -> ViewportImageInfo {
  const auto snapshot = viewer_state_.Snapshot();
  if (snapshot.render_reference_width > 0 && snapshot.render_reference_height > 0) {
    return {snapshot.render_reference_width, snapshot.render_reference_height};
  }
  return {0, 0};
}

auto EditorInteractionController::viewLockedToFit() const -> bool {
  const auto crop = viewer_state_.GetCropOverlay();
  return crop.tool_enabled && crop.overlay_visible;
}

auto EditorInteractionController::cropFittedView(ViewTransformState view) const
    -> ViewTransformState {
  if (!viewLockedToFit()) {
    return view;
  }
  const auto widget = widgetInfo();
  const auto image  = interactionImageInfo();
  if (widget.widget_width <= 0 || widget.widget_height <= 0 ||
      image.image_width <= 0 || image.image_height <= 0) {
    return view;
  }

  const auto& geometry = displayed_mask_geometry_;
  QPointF     pivot(0.5, 0.5);
  if (geometry.editing_crop_plane && geometry.projective && !geometry.edit_extent.Empty()) {
    // The tight render bounds move asymmetrically when the photo tilts. Center the view on
    // the projected source center so the physical pivot stays at the center of the viewport.
    const auto& source = geometry.full_reference_extent;
    const auto center = geometry.projective->reference_to_edit.Map(
        {0.5 * source.width, 0.5 * source.height});
    pivot = QPointF(center.x / geometry.edit_extent.width, center.y / geometry.edit_extent.height);
  }

  const auto   scale  = ViewportMapper::ComputeLetterboxScale(widget, image);
  const double width  = widget.widget_width;
  const double height = widget.widget_height;
  const double margin = std::clamp(crop_fit_margin_, 0.0, 0.25 * std::min(width, height));
  // Fit the farther edge on each axis after placing the pivot at the viewport center.
  const double reach_x = width * scale.x * (1.0 + std::abs(2.0 * pivot.x() - 1.0));
  const double reach_y = height * scale.y * (1.0 + std::abs(2.0 * pivot.y() - 1.0));
  view.zoom *= static_cast<float>(
      std::min({1.0, (width - 2.0 * margin) / reach_x, (height - 2.0 * margin) / reach_y}));
  view.pan += ViewportMapper::PanCenteringImageUv(pivot, widget, image, view.zoom);
  return view;
}

auto EditorInteractionController::fitFraction() const -> float {
  const Extent2D displayed = displayed_mask_geometry_.edit_extent;
  if (displayed.Empty() || widget_info_.widget_width <= 0 || widget_info_.widget_height <= 0) {
    return 0.0f;
  }
  // The presented frame's edit extent is the displayed photograph in source
  // pixels: the cropped output, or the editing image while the Geometry panel
  // is open. Letterbox scale is aspect-only, so it matches the render reference.
  const ViewportImageInfo effective{static_cast<int>(displayed.width),
                                    static_cast<int>(displayed.height)};
  const auto  scale      = ViewportMapper::ComputeLetterboxScale(widget_info_, effective);
  const float dpr        = std::max(widget_info_.device_pixel_ratio, 1e-4f);
  const float viewport_w = static_cast<float>(widget_info_.widget_width) * dpr;
  const float viewport_h = static_cast<float>(widget_info_.widget_height) * dpr;
  const float fx         = scale.x * viewport_w / static_cast<float>(effective.image_width);
  const float fy         = scale.y * viewport_h / static_cast<float>(effective.image_height);
  // fx and fy are equal (aspect preserved); min is robust to float rounding.
  return std::min(fx, fy) * cropFittedView({}).zoom;
}

auto EditorInteractionController::maxZoomField() const -> float {
  const float ff = fitFraction();
  if (ff <= 0.0f) {
    return ViewTransformController::kMaxInteractiveZoom;
  }
  // Guard min <= max: tiny images whose fit already exceeds kMaxTrueZoom clamp
  // the field ceiling to fit (zoom is locked at fit).
  return std::max(ViewTransformController::kMinInteractiveZoom, kMaxTrueZoom / ff);
}

void EditorInteractionController::applyMaxZoomToController() {
  view_transform_controller_.SetMaxZoom(maxZoomField());
}

auto EditorInteractionController::trueZoom() const -> float {
  const float ff = fitFraction();
  if (ff <= 0.0f) {
    return 0.0f;
  }
  return ff * zoom();
}

void EditorInteractionController::applyViewTransformResult(const ViewTransformResult& result) {
  if (result.stop_click_toggle_timer && click_toggle_timer_ && click_toggle_timer_->isActive()) {
    click_toggle_timer_->stop();
  }
  if (result.start_click_toggle_timer && click_toggle_timer_) {
    const int interval = QGuiApplication::styleHints()
                             ? QGuiApplication::styleHints()->mouseDoubleClickInterval()
                             : 400;
    click_toggle_timer_->start(interval);
  }
  applyCursor(result.cursor, result.unset_cursor);
  if (result.start_animation && zoom_animation_) {
    // Suppress render routing for the whole animation, including the synchronous
    // valueChanged(0) that start() may emit before state() reports Running.
    suppress_view_change_routing_ = true;
    zoom_animation_->setDuration(kZoomAnimationDurationMs);
    zoom_animation_->setStartValue(0.0);
    zoom_animation_->setEndValue(1.0);
    zoom_animation_->start();
  }
  if (result.request_repaint) {
    updateViewportRenderRegionCache();
    emitViewAndOverlay();
    // Phase 5D: report the view change for render routing. emitViewAndOverlay
    // fires viewStateChanged first so the QML push of the new view (and the sink
    // region) lands before the session routes the intent. While zoomed in (>1),
    // the visible viewport is an ROI that needs a DetailPatch; at fit it is a
    // pure re-sample that reuses the current full frame (ZoomPan).
    //
    // Detail rendering is always settled, not just for double-click animation.
    // Pointer pan, wheel zoom and pinch generate many progress ticks; routing a
    // DetailRefresh for every tick repeatedly cancels GPU work and can leave a
    // queue of obsolete ROI tasks ahead of the final viewport. Re-sample the
    // full-frame base during interaction and request exactly the final ROI.
    if (suppress_view_change_routing_ || zoom() > 1.0f + 1.0e-4f) {
      if (pointer_pan_active_) {
        pointer_pan_changed_ = true;
      } else if (view_input_sequence_active_) {
        view_input_sequence_changed_ = true;
      } else {
        scheduleViewChangeAfterInteractionSettles();
      }
    } else {
      // Zoomed to fit: a pending DetailRefresh (armed while zoomed in) is for a
      // stale viewport, so cancel it and emit an immediate ZoomPan re-sample.
      // (Wheel/pinch no longer stop the settle timer up-front, so cancel here.)
      if (view_interaction_settle_timer_) {
        view_interaction_settle_timer_->stop();
      }
      emitViewChange(ViewChangeKind::ZoomPan);
    }
  }
  // No-op (!request_repaint): leave the settle timer untouched. A pending
  // DetailRefresh from the last real change is still valid for this viewport;
  // cancelling it (e.g. zoom-in already at the ceiling) would drop the
  // high-quality ROI until the next real change, and re-arming would spin the
  // BusyIndicator on every no-op. A real change restarts the timer above.
  if (result.emitted_zoom.has_value()) {
    emit viewZoomChanged(*result.emitted_zoom);
    emit zoomLabelChanged();
  }
}

void EditorInteractionController::applyCropInteractionResult(const CropInteractionResult& result) {
  applyCursor(result.cursor, result.unset_cursor);
  if (result.rect_changed.has_value() || result.rotation_changed.has_value()) {
    const auto crop     = viewer_state_.GetCropOverlay();
    const bool is_final = result.rect_changed.has_value() ? result.rect_is_final
                                                          : result.rotation_is_final;
    emit cropChanged();
    emit cropFrameEdited(crop.rect, crop.rotation_degrees, is_final);
  }
  if (result.request_repaint) {
    emit overlayGeometryChanged();
    emit viewStateChanged();
  }
}

void EditorInteractionController::applyCursor(std::optional<Qt::CursorShape> cursor, bool unset) {
  if (unset) {
    if (!cursor_.has_value()) {
      return;
    }
    cursor_.reset();
    emit cursorChanged();
    return;
  }
  if (cursor.has_value()) {
    if (cursor_ == cursor) {
      return;
    }
    cursor_ = cursor;
    emit cursorChanged();
  }
}

void EditorInteractionController::stopZoomAnimation() {
  if (zoom_animation_ && zoom_animation_->state() == QAbstractAnimation::Running) {
    zoom_animation_->stop();
  }
  if (view_interaction_settle_timer_) {
    view_interaction_settle_timer_->stop();
  }
  // stop() does not emit finished; clear the suppress flag so a subsequent
  // non-animated transform can route DetailRefresh/ZoomPan again.
  suppress_view_change_routing_ = false;
}

void EditorInteractionController::interruptZoomAnimation() {
  if (zoom_animation_ && zoom_animation_->state() == QAbstractAnimation::Running) {
    zoom_animation_->stop();
  }
  // Cancel an armed single-click zoom toggle. Trackpad pinch/wheel often follows
  // a press/release that scheduled the click-toggle timer; if it fires during the pinch
  // it animates toward 2x / restore (often FIT) and fights the live zoom.
  if (click_toggle_timer_) {
    click_toggle_timer_->stop();
  }
  view_transform_controller_.CancelPendingClickToggle();
  // Do NOT stop the settle timer here: a no-op wheel/pinch (e.g. zoom-in already
  // at the ceiling) must not drop a pending DetailRefresh for the current
  // viewport. A real view change restarts the timer (superseding the pending
  // request) inside applyViewTransformResult; a no-op leaves it untouched.
  suppress_view_change_routing_ = false;
}

void EditorInteractionController::scheduleViewChangeAfterInteractionSettles() {
  if (view_interaction_settle_timer_) {
    view_interaction_settle_timer_->start(kViewInteractionSettleDelayMs);
  }
}

void EditorInteractionController::emitViewAndOverlay() {
  // viewChanged drives QML property bindings (zoom readout). viewStateChanged is
  // the single full-state push signal QML uses for applyViewStateToViewport.
  emit viewChanged();
  emit overlayGeometryChanged();
  emit viewStateChanged();
}

void EditorInteractionController::emitViewChange(ViewChangeKind kind) {
  // Phase 5D: report the view change for render routing. Emitted by callers
  // AFTER viewStateChanged so the QML push of the new view to the viewport (and
  // its DirectFrameSink region) lands before the session routes the intent.
  // Suppressed during a zoom animation; the settled transform reports once.
  if (suppress_view_change_routing_) {
    return;
  }
  emit viewChangeReported(static_cast<int>(kind));
}

void EditorInteractionController::applyNavigatorView(float next_zoom, const QVector2D& pan) {
  const auto before = viewer_state_.GetViewTransform();
  if (std::abs(before.zoom - next_zoom) <= 1.0e-5f &&
      (before.pan - pan).lengthSquared() <= 1.0e-10f) {
    return;
  }
  // Keep a pending settle timer: the routing below restarts it for a zoomed view.
  interruptZoomAnimation();
  viewer_state_.SetViewTransform(next_zoom, pan);
  ViewTransformResult result;
  result.request_repaint = true;
  if (std::abs(before.zoom - next_zoom) > 1.0e-5f) {
    result.emitted_zoom = next_zoom;
  }
  applyViewTransformResult(result);
}

void EditorInteractionController::updateVisibleImageRect() {
  QRectF next;
  if (presentation_mode_ == FramePresentationMode::RoiFrame) {
    next = detail_roi_uv_;
  } else {
    const auto view = viewer_state_.GetViewTransform();
    next = ViewportMapper::ComputeVisibleImageUvRect(widgetInfo(), interactionImageInfo(),
                                                     view.zoom, view.pan)
               .value_or(QRectF());
  }
  if (next == visible_image_rect_) {
    return;
  }
  visible_image_rect_ = next;
  emit visibleImageRectChanged();
}

void EditorInteractionController::updateViewportRenderRegionCache() {
  const auto snapshot = viewer_state_.Snapshot();
  if (snapshot.render_reference_width <= 0 || snapshot.render_reference_height <= 0) {
    viewer_state_.SetViewportRenderRegion(std::nullopt);
    return;
  }
  viewer_state_.SetViewportRenderRegion(ViewportMapper::ComputeViewportRenderRegion(
      widgetInfo(), snapshot.view_transform.zoom, snapshot.view_transform.pan,
      snapshot.render_reference_width, snapshot.render_reference_height));
}

void EditorInteractionController::reconcileViewTransformForRenderReference() {
  const auto snapshot = viewer_state_.Snapshot();
  if (snapshot.render_reference_width <= 0 || snapshot.render_reference_height <= 0) {
    return;
  }
  const float clamped_zoom =
      std::clamp(snapshot.view_transform.zoom, kMinInteractiveZoom, maxZoomField());
  QVector2D clamped_pan = ViewportMapper::ClampPanForZoom(
      widgetInfo(), {snapshot.render_reference_width, snapshot.render_reference_height},
      clamped_zoom, snapshot.view_transform.pan, kMinInteractiveZoom, maxZoomField());
  if (clamped_zoom <= (kMinInteractiveZoom + 1.0e-4f)) {
    clamped_pan = QVector2D(0.0f, 0.0f);
  }
  const bool zoom_changed = std::abs(clamped_zoom - snapshot.view_transform.zoom) > 1.0e-5f;
  const bool pan_changed  = (clamped_pan - snapshot.view_transform.pan).lengthSquared() > 1.0e-8f;
  if (!zoom_changed && !pan_changed) {
    return;
  }
  stopZoomAnimation();
  viewer_state_.SetViewTransform(clamped_zoom, clamped_pan);
  // QML only pushes photograph zoom/pan on viewChanged. Without this emit, a
  // resize/ref-size reconcile can leave the overlay at the new pan while the
  // viewport still samples the old transform.
  emit viewChanged();
  if (zoom_changed) {
    emit viewZoomChanged(clamped_zoom);
    // trueZoom tracks the zoom field; keep the readout in sync when reconcile
    // clamps the field (e.g. after image/viewport changed the ceiling).
    emit zoomLabelChanged();
  }
}

void RegisterEditorOverlayQmlTypes() {
  static std::once_flag once;
  std::call_once(once, [] {
    qmlRegisterModule("Alcedo.Main", 1, 0);
    qmlRegisterType<EditorInteractionController>("Alcedo.Main", 1, 0,
                                                 "EditorInteractionController");
    qmlRegisterType<EditorOverlayItem>("Alcedo.Main", 1, 0, "EditorOverlayItem");
    qmlRegisterType<AiMaskInputOverlayItem>("Alcedo.Main", 1, 0, "AiMaskInputOverlayItem");
  });
}

}  // namespace alcedo::editor_rhi

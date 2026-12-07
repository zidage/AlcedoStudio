//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "ui/editor_rhi/editor_viewport_item.hpp"

#include <QtQml/qqml.h>

#include <QMetaObject>
#include <QQuickWindow>
#include <QScreen>
#include <QThread>
#include <QVector2D>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>

#include "ui/edit_viewer/color_manager.hpp"
#include "ui/editor_rhi/direct_frame_sink.hpp"
#include "ui/editor_rhi/editor_interaction_controller.hpp"
#include "ui/editor_rhi/editor_viewport_renderer.hpp"
#include "utils/diagnostics/app_logging.hpp"
#include "utils/diagnostics/render_e2e_timing.hpp"

using alcedo::diag::editorLog;
using alcedo::diag::editorPresentLog;

namespace alcedo::editor_rhi {

EditorViewportItem::EditorViewportItem(QQuickItem* parent)
    : QQuickRhiItem(parent),
      coverage_queue_(std::make_shared<DirectPresentQueue>(ActiveEditorBackend())),
      detail_coverage_queue_(std::make_shared<DirectPresentQueue>(ActiveEditorBackend())) {
  setColorBufferFormat(QQuickRhiItem::TextureFormat::RGBA32F);
  setMirrorVertically(false);
  setAlphaBlending(false);
  for (int slot = 0; slot < kViewportPhotoSlotCount; ++slot) {
    auto& photo         = photo_slots_[static_cast<std::size_t>(slot)];
    photo.present_queue = std::make_shared<DirectPresentQueue>(ActiveEditorBackend());
    photo.frame_sink    = std::make_shared<DirectFrameSink>(this, slot);
  }
  coverage_sink_ = std::make_shared<ViewportMaskCoverageSink>(this, coverage_queue_);
  detail_coverage_sink_ = std::make_shared<ViewportMaskCoverageSink>(
      this, detail_coverage_queue_, LeaseFrameLayer::DetailMaskCoverage);
  connect(this, &QQuickItem::windowChanged, this, [this](QQuickWindow* window) {
    attachWindow(window);
    if (window && isVisible() && window->visibility() != QWindow::Hidden &&
        window->visibility() != QWindow::Minimized) {
      resumePresentation();
    } else {
      suspendPresentation();
    }
  });
  connect(this, &QQuickItem::visibleChanged, this, [this] {
    if (isVisible() && window() && window()->visibility() != QWindow::Hidden &&
        window()->visibility() != QWindow::Minimized) {
      // synchronize() is the render-thread acknowledgement that turns the
      // consumer back on. Merely becoming visible is not sufficient.
      resumePresentation();
      applyDisplayConfig();
    } else {
      suspendPresentation();
      // The CAMetalLayer is shared by the entire QML window. Leaving the
      // editor or entering its empty state must restore ordinary SDR chrome.
      resetWindowDisplayConfig();
    }
  });
  // Parent may already place this item in a window before windowChanged fires.
  if (window()) {
    attachWindow(window());
  }
  // The queue remains unavailable until EditorViewportRenderer::synchronize()
  // runs on the scene-graph thread. This prevents a producer from waiting on a
  // window that is exposed but has not created this item's renderer yet.
  for (auto& photo : photo_slots_) {
    photo.present_queue->SetConsumerAvailable(false);
  }
  coverage_queue_->SetConsumerAvailable(false);
  detail_coverage_queue_->SetConsumerAvailable(false);
}

EditorViewportItem::~EditorViewportItem() {
  stopInteractivePresentLoop();
  detachWindow();
  for (auto& photo : photo_slots_) {
    photo.present_queue->Shutdown();
  }
  coverage_queue_->Shutdown();
  detail_coverage_queue_->Shutdown();
  setStatusText(QStringLiteral("viewport shutting down"));
}

void EditorViewportItem::RegisterQmlType() { RegisterEditorViewportQmlTypes(); }

void RegisterEditorViewportQmlTypes() {
  static std::once_flag once;
  std::call_once(once, [] {
    qmlRegisterModule("Alcedo.Main", 1, 0);
    qmlRegisterType<EditorViewportItem>("Alcedo.Main", 1, 0, "EditorViewportItem");
  });
  // Overlay + interaction types share the same module and are idempotent.
  RegisterEditorOverlayQmlTypes();
}

auto EditorViewportItem::backendName() const -> QString {
  std::lock_guard lock(mutex_);
  return backend_name_;
}

auto EditorViewportItem::targetGeneration() const -> qulonglong {
  return present_queue()->DiagnosticsSnapshot().target_generation;
}

auto EditorViewportItem::lastPresentedSessionEpoch() const -> qulonglong {
  return present_queue()->DiagnosticsSnapshot().last_composed_session_epoch;
}

auto EditorViewportItem::lastPresentedRequestId() const -> qulonglong {
  return present_queue()->DiagnosticsSnapshot().last_composed_request_id;
}

auto EditorViewportItem::presentedFrameCount() const -> qulonglong {
  return present_queue()->DiagnosticsSnapshot().composed_frame_count;
}

auto EditorViewportItem::droppedStaleFrameCount() const -> qulonglong {
  return present_queue()->DiagnosticsSnapshot().dropped_stale_frame_count;
}

auto EditorViewportItem::liveTargetCount() const -> int {
  return static_cast<int>(present_queue()->DiagnosticsSnapshot().live_target_count);
}

auto EditorViewportItem::presentationAvailable() const -> bool {
  return present_queue()->DiagnosticsSnapshot().consumer_available;
}

auto EditorViewportItem::statusText() const -> QString {
  std::lock_guard lock(mutex_);
  return status_text_;
}

auto EditorViewportItem::displayConfig() const -> ViewerDisplayConfig {
  std::lock_guard lock(mutex_);
  return display_config_;
}

auto EditorViewportItem::extendedDynamicRangeRequested() const -> bool {
  const auto config = displayConfig();
  return config.encoding_eotf == ColorUtils::EOTF::ST2084 ||
         config.encoding_eotf == ColorUtils::EOTF::HLG;
}

void EditorViewportItem::setDisplayConfig(const ViewerDisplayConfig& config) {
  {
    std::lock_guard lock(mutex_);
    if (display_config_ == config) {
      return;
    }
    display_config_ = config;
  }
  window_color_space_applied_.store(false, std::memory_order_release);
  auto apply = [this] {
    emit DisplayConfigChanged();
    applyDisplayConfig();
  };
  if (thread() == QThread::currentThread()) {
    apply();
  } else {
    QMetaObject::invokeMethod(this, std::move(apply), Qt::QueuedConnection);
  }
}

void EditorViewportItem::setImageIdentity(qulonglong identity) {
  setPhotoSlotImageIdentity(0, identity);
}

void EditorViewportItem::setPhotoSlotImageIdentity(int slot, qulonglong identity) {
  auto& photo = photo_slots_.at(static_cast<std::size_t>(slot));
  if (identity != 0) {
    // A clean exit after an opened photo keeps the Vulkan session marker until a frame shows
    // (#1303).
    NoteEditorPhotoOpened();
  }
  const auto previous = photo.image_identity.exchange(identity, std::memory_order_acq_rel);
  if (previous == identity) {
    return;
  }
  photo.presented_geometry   = {};
  photo.presented_request_id = 0;
  if (slot == 0) {
    emit ImageIdentityChanged();
  }
}

void EditorViewportItem::NotePresentedFrameGeometry(int                           slot,
                                                    const ResolvedRenderGeometry& geometry,
                                                    qulonglong                    request_id) {
  auto& photo = photo_slots_.at(static_cast<std::size_t>(slot));
  if (request_id != 0 && request_id <= photo.presented_request_id) {
    return;
  }
  photo.presented_geometry   = geometry;
  photo.presented_request_id = request_id;
  if (slot == 0) {
    emit PresentedMaskGeometryChanged();
  }
  emit PresentedFrameGeometryChanged(slot);
}

void EditorViewportItem::notePhotoSlotRenderReferenceSize(int slot, int width, int height) {
  if (slot == 0) {
    emit targetSizeRequested(width, height);
  }
  emit photoSlotTargetSizeRequested(slot, width, height);
}

void EditorViewportItem::setSessionEpoch(qulonglong epoch) { setPhotoSlotSessionEpoch(0, epoch); }

void EditorViewportItem::setPhotoSlotSessionEpoch(int slot, qulonglong epoch) {
  auto&      photo    = photo_slots_.at(static_cast<std::size_t>(slot));
  const auto previous = photo.session_epoch.exchange(epoch, std::memory_order_acq_rel);
  if (previous == epoch) {
    return;
  }
  invalidatePhotoSlotSession(slot);
  if (slot == 0) {
    stopInteractivePresentLoop();
    emit SessionEpochChanged();
  }
  notifyDiagnosticsChanged();
  requestPresentUpdate();
}

void EditorViewportItem::invalidatePhotoSlotSession(int slot) {
  auto&      photo    = photo_slots_.at(static_cast<std::size_t>(slot));
  const auto epoch    = photo.session_epoch.load(std::memory_order_acquire);
  const auto identity = photo.image_identity.load(std::memory_order_acquire);
  photo.present_queue->InvalidateSessionEpoch(epoch, identity);
  if (slot != 0) {
    return;
  }
  // Coverage belongs to the image session of the editor: its frames end with the session.
  coverage_queue_->InvalidateSessionEpoch(epoch, identity);
  coverage_sink_->ClearPendingMetalCoverage();
  detail_coverage_queue_->InvalidateSessionEpoch(epoch, identity);
  detail_coverage_sink_->ClearPendingMetalCoverage();
}

void EditorViewportItem::beginImageSession(qulonglong imageIdentity) {
  setImageIdentity(imageIdentity);
  auto&      photo = photo_slots_[0];
  const auto next  = photo.session_epoch.load(std::memory_order_acquire) + 1;
  photo.session_epoch.store(next, std::memory_order_release);
  invalidatePhotoSlotSession(0);
  photo.frame_sink->ClearPendingImportedFrames();
  photo.frame_sink->ClearPendingHostFrames();
  stopInteractivePresentLoop();
  emit SessionEpochChanged();
  notifyDiagnosticsChanged();
  requestPresentUpdate();
}

void EditorViewportItem::setViewState(const ViewerViewState& state) {
  setPhotoSlotViewState(0, state);
}

void EditorViewportItem::setPhotoSlotViewState(int slot, const ViewerViewState& state) {
  auto& photo = photo_slots_.at(static_cast<std::size_t>(slot));
  view_state_push_count_.fetch_add(1, std::memory_order_acq_rel);
  {
    std::lock_guard lock(mutex_);
    photo.view_state = state;
  }
  photo.frame_sink->SetViewState(state);
  requestPresentUpdateOnGuiThread();
}

void EditorViewportItem::setViewTransform(float zoom, float panX, float panY) {
  std::array<std::optional<ViewerViewState>, kViewportPhotoSlotCount> changed;
  {
    std::lock_guard lock(mutex_);
    for (std::size_t slot = 0; slot < photo_slots_.size(); ++slot) {
      auto& state     = photo_slots_[slot].view_state;
      auto& transform = state.snapshot.view_transform;
      if (std::abs(transform.zoom - zoom) <= 1.0e-6f &&
          std::abs(transform.pan.x() - panX) <= 1.0e-6f &&
          std::abs(transform.pan.y() - panY) <= 1.0e-6f) {
        continue;
      }
      transform.zoom = zoom;
      transform.pan  = QVector2D(panX, panY);
      changed[slot]  = state;
    }
  }
  bool any_changed = false;
  for (std::size_t slot = 0; slot < photo_slots_.size(); ++slot) {
    if (changed[slot].has_value()) {
      photo_slots_[slot].frame_sink->SetViewState(*changed[slot]);
      any_changed = true;
    }
  }
  if (any_changed) {
    requestPresentUpdateOnGuiThread();
  }
}

auto EditorViewportItem::photoSlotLayout() const -> ViewportSlotLayout {
  std::lock_guard lock(mutex_);
  return photo_slot_layout_;
}

void EditorViewportItem::setPhotoSlotLayout(const ViewportSlotLayout& layout) {
  {
    std::lock_guard lock(mutex_);
    if (photo_slot_layout_ == layout) {
      return;
    }
    photo_slot_layout_ = layout;
  }
  requestPresentUpdateOnGuiThread();
}

auto EditorViewportItem::frameSink() -> DirectFrameSink* { return photoSlotFrameSink(0); }

auto EditorViewportItem::photoSlotFrameSink(int slot) -> DirectFrameSink* {
  return photo_slots_.at(static_cast<std::size_t>(slot)).frame_sink.get();
}

void EditorViewportItem::requestRendererInvalidation() {
  for (auto& photo : photo_slots_) {
    photo.present_queue->InvalidateTargetGeneration();
  }
  coverage_queue_->InvalidateTargetGeneration();
  detail_coverage_queue_->InvalidateTargetGeneration();
  requestPresentUpdate();
}

void EditorViewportItem::clearMaskCoverage() {
  coverage_sink_->ClearCoverage();
  detail_coverage_sink_->ClearCoverage();
}

void EditorViewportItem::reportLostMaskCoverage() {
  // Take both records: each loss is reported once.
  const bool base_lost   = coverage_sink_->TakeDisplayLost();
  const bool detail_lost = detail_coverage_sink_->TakeDisplayLost();
  if (!base_lost && !detail_lost) {
    return;
  }
  QMetaObject::invokeMethod(this, [this] { emit MaskCoverageDisplayLost(); }, Qt::QueuedConnection);
}

auto EditorViewportItem::maskCoverageColor() const -> QColor {
  return QColor::fromRgbF(mask_coverage_style_.red, mask_coverage_style_.green,
                          mask_coverage_style_.blue);
}

void EditorViewportItem::setMaskCoverageVisible(bool visible) {
  if (mask_coverage_style_.visible == visible) {
    return;
  }
  mask_coverage_style_.visible = visible;
  emit MaskCoverageStyleChanged();
  update();
}

void EditorViewportItem::setMaskCoverageColor(const QColor& color) {
  const auto rgb   = color.toRgb();
  const auto red   = static_cast<float>(rgb.redF());
  const auto green = static_cast<float>(rgb.greenF());
  const auto blue  = static_cast<float>(rgb.blueF());
  if (mask_coverage_style_.red == red && mask_coverage_style_.green == green &&
      mask_coverage_style_.blue == blue) {
    return;
  }
  mask_coverage_style_.red   = red;
  mask_coverage_style_.green = green;
  mask_coverage_style_.blue  = blue;
  emit MaskCoverageStyleChanged();
  update();
}

void EditorViewportItem::setMaskCoverageOpacity(qreal opacity) {
  if (!std::isfinite(opacity)) {
    return;
  }
  const auto clamped = static_cast<float>(std::clamp(opacity, 0.0, 1.0));
  if (mask_coverage_style_.opacity == clamped) {
    return;
  }
  mask_coverage_style_.opacity = clamped;
  emit MaskCoverageStyleChanged();
  update();
}

void EditorViewportItem::cancelPendingFrames() {
  for (int slot = 0; slot < kViewportPhotoSlotCount; ++slot) {
    invalidatePhotoSlotSession(slot);
    auto& sink = *photo_slots_[static_cast<std::size_t>(slot)].frame_sink;
    sink.ClearPendingImportedFrames();
    sink.ClearPendingHostFrames();
  }
  requestPresentUpdate();
}

void EditorViewportItem::suspendPresentation() {
  stopInteractivePresentLoop();
  presentation_requested_.store(false, std::memory_order_release);
  // Suspend before dropping the consumer so a producer woken by the consumer
  // change sees the suspension and fails at once.
  for (auto& photo : photo_slots_) {
    photo.present_queue->SetPresentationSuspended(true);
    photo.present_queue->SetConsumerAvailable(false);
  }
  coverage_queue_->SetPresentationSuspended(true);
  coverage_queue_->SetConsumerAvailable(false);
  detail_coverage_queue_->SetPresentationSuspended(true);
  detail_coverage_queue_->SetConsumerAvailable(false);
  notifyDiagnosticsChanged();
  if (!presentation_suspended_.exchange(true, std::memory_order_acq_rel)) {
    emit PresentationSuspendedChanged();
  }
}

void EditorViewportItem::resumePresentation() {
  presentation_requested_.store(true, std::memory_order_release);
  // Producers wait for the next synchronize() again, as at startup.
  for (auto& photo : photo_slots_) {
    photo.present_queue->SetPresentationSuspended(false);
  }
  coverage_queue_->SetPresentationSuspended(false);
  detail_coverage_queue_->SetPresentationSuspended(false);
  requestPresentUpdate();
  if (presentation_suspended_.exchange(false, std::memory_order_acq_rel)) {
    emit PresentationSuspendedChanged();
  }
}

void EditorViewportItem::requestPresentUpdate() { requestPresentUpdateOnGuiThread(); }

void EditorViewportItem::prepareForAdjustmentFrame() {
  adjustment_frame_requested_.store(true, std::memory_order_release);
  adjustment_frame_request_count_.fetch_add(1, std::memory_order_acq_rel);
  requestPresentUpdateOnGuiThread();
}

void EditorViewportItem::beginInteractivePresentLoop() {
  const bool was_active = interactive_present_loop_.exchange(true, std::memory_order_acq_rel);
  if (was_active) {
    return;
  }
  requestPresentUpdateOnGuiThread();
}

void EditorViewportItem::endInteractivePresentLoop() {
  stopInteractivePresentLoop();
  requestPresentUpdateOnGuiThread();
}

void EditorViewportItem::continueInteractivePresentLoop() {
  if (!interactive_present_loop_.load(std::memory_order_acquire)) {
    return;
  }
  if (!presentation_requested_.load(std::memory_order_acquire)) {
    return;
  }
  if (std::none_of(photo_slots_.begin(), photo_slots_.end(),
                   [](const PhotoSlot& photo) { return photo.present_queue->HasReadyFrame(); })) {
    return;
  }
  requestPresentUpdateOnGuiThread();
  interactive_present_loop_tick_count_.fetch_add(1, std::memory_order_acq_rel);
}

void EditorViewportItem::stopInteractivePresentLoop() {
  interactive_present_loop_.store(false, std::memory_order_release);
}

void EditorViewportItem::refreshPresentationAvailability() {
  if (isVisible() && window() && window()->visibility() != QWindow::Hidden &&
      window()->visibility() != QWindow::Minimized) {
    resumePresentation();
  } else {
    suspendPresentation();
  }
}

void EditorViewportItem::requestPresentUpdateOnGuiThread() {
  // Worker threads must not call QQuickItem::update() directly.
  auto request = [this] {
    // QQuickItem already coalesces update requests and schedules the window
    // frame. Do not also call QWindow::requestUpdate(): that path waits for
    // vsync and can add a full display period after a Ready frame arrives.
    update();
    diag::NoteRenderE2eGuiUpdate();
  };
  if (thread() == QThread::currentThread()) {
    request();
  } else {
    QMetaObject::invokeMethod(this, std::move(request), Qt::QueuedConnection);
  }
}

auto EditorViewportItem::createRenderer() -> QQuickRhiItemRenderer* {
  // Renderer destruction must not shut down the present queue; the item keeps
  // it for scene-graph recreation.
  qCDebug(editorPresentLog,
          "[EditorPresent] creating QQuickRhiItem renderer image=%llu epoch=%llu",
          static_cast<unsigned long long>(imageIdentity()),
          static_cast<unsigned long long>(sessionEpoch()));
  return new EditorViewportRenderer();
}

void EditorViewportItem::attachWindow(QQuickWindow* window) {
  if (attached_window_ == window) {
    return;
  }
  detachWindow();
  attached_window_ = window;
  if (!attached_window_) {
    suspendPresentation();
    return;
  }
  window_visibility_connection_ = connect(
      attached_window_, &QWindow::visibilityChanged, this, [this](QWindow::Visibility visibility) {
        if (visibility == QWindow::Hidden || visibility == QWindow::Minimized) {
          suspendPresentation();
        } else {
          // The next synchronize() confirms that the renderer is live.
          resumePresentation();
          applyDisplayConfig();
        }
      });
#ifdef _WIN32
  // Created before the screenChanged connection below, so that its own screenChanged slot reads
  // the new monitor first.
  display_destination_connection_ = connect(WindowDisplayDestination::ForWindow(attached_window_),
                                            &WindowDisplayDestination::DestinationChanged, this,
                                            [this] { applyDisplayConfig(); });
#endif
  window_screen_connection_ =
      connect(attached_window_, &QWindow::screenChanged, this, [this](QScreen*) {
        window_color_space_applied_.store(false, std::memory_order_release);
        applyDisplayConfig();
      });
  // sceneGraphInvalidated is emitted on the render thread. Direct connection
  // is required so blocked producers are released before Qt destroys QRhi
  // resources; the queue operation itself is thread-safe.
  std::array<std::shared_ptr<DirectPresentQueue>, kViewportPhotoSlotCount> photo_queues;
  for (std::size_t slot = 0; slot < photo_slots_.size(); ++slot) {
    photo_queues[slot] = photo_slots_[slot].present_queue;
  }
  scene_graph_invalidated_connection_ = connect(
      attached_window_, &QQuickWindow::sceneGraphInvalidated, this,
      [queues = std::move(photo_queues), coverage = coverage_queue_,
       detail = detail_coverage_queue_] {
        for (const auto& queue : queues) {
          queue->SetConsumerAvailable(false);
        }
        coverage->SetConsumerAvailable(false);
        detail->SetConsumerAvailable(false);
      },
      Qt::DirectConnection);
  scene_graph_initialized_connection_ = connect(
      attached_window_, &QQuickWindow::sceneGraphInitialized, this,
      [this] {
        refreshPresentationAvailability();
        applyDisplayConfig();
      },
      Qt::QueuedConnection);
  // Ready frames reach the renderer through the GUI thread only: every producer calls
  // requestPresentUpdate() after it publishes a frame, and update() puts the frame in the next
  // synchronized window frame. Do not request window frames from the render thread
  // (QQuickRhiItemRenderer::update() there): each such request adds a render-thread-only frame
  // whose vsync the next GUI synchronization waits out, which halved the GUI frame rate during
  // slider drags (two vsyncs per GUI frame).
  // afterRendering runs on the render thread (threaded loop). Queue the
  // continue onto the GUI thread so QQuickItem::update() stays thread-safe.
  // Present can wait for vsync while that queued request is processed.
  after_rendering_connection_ = connect(
      attached_window_, &QQuickWindow::afterRendering, this,
      [this] { continueInteractivePresentLoop(); }, Qt::QueuedConnection);
  // frameSwapped runs on the render thread after the frame went to the swap chain. The first swap
  // after a composed editor frame removes the Vulkan session marker (#1303) on the GUI thread.
  frame_swapped_connection_ = connect(
      attached_window_, &QQuickWindow::frameSwapped, this,
      [this] {
        diag::NoteRenderE2eFrameSwapped();
        if (!frame_shown_noted_.load(std::memory_order_acquire) &&
            std::any_of(photo_slots_.begin(), photo_slots_.end(),
                        [](const PhotoSlot& photo) {
                          return photo.present_queue->DiagnosticsSnapshot().composed_frame_count >
                                 0;
                        }) &&
            !frame_shown_noted_.exchange(true, std::memory_order_acq_rel)) {
          QMetaObject::invokeMethod(this, [] { NoteEditorFrameShown(); }, Qt::QueuedConnection);
        }
      },
      Qt::DirectConnection);
  after_frame_end_connection_ = connect(
      attached_window_, &QQuickWindow::afterFrameEnd, this, [] { diag::NoteRenderE2eFrameEnd(); },
      Qt::DirectConnection);
  if (interactive_present_loop_.load(std::memory_order_acquire)) {
    requestPresentUpdate();
  }
  applyDisplayConfig();
}

void EditorViewportItem::detachWindow(bool reset_display) {
  if (reset_display) {
    resetWindowDisplayConfig();
  }
  QObject::disconnect(window_visibility_connection_);
  QObject::disconnect(window_screen_connection_);
  QObject::disconnect(display_destination_connection_);
  QObject::disconnect(scene_graph_invalidated_connection_);
  QObject::disconnect(scene_graph_initialized_connection_);
  QObject::disconnect(after_rendering_connection_);
  QObject::disconnect(frame_swapped_connection_);
  QObject::disconnect(after_frame_end_connection_);
  window_visibility_connection_       = {};
  window_screen_connection_           = {};
  display_destination_connection_     = {};
  scene_graph_invalidated_connection_ = {};
  scene_graph_initialized_connection_ = {};
  after_rendering_connection_         = {};
  frame_swapped_connection_           = {};
  after_frame_end_connection_         = {};
  attached_window_                    = nullptr;
}

void EditorViewportItem::applyDisplayConfig() {
  if (!attached_window_ || !isVisible() || thread() != QThread::currentThread()) {
    return;
  }
  const auto native_handle = reinterpret_cast<void*>(attached_window_->winId());
  if (!native_handle) {
    return;
  }
#ifdef _WIN32
  // Windows has no window color space: the composite converts with the display table.
  const bool applied = updateDisplayTransform(displayConfig());
#else
  const bool applied = ColorManager::ApplyWindowColorSpace(native_handle, displayConfig());
#endif
  const bool previous = window_color_space_applied_.exchange(applied, std::memory_order_acq_rel);
  if (previous != applied) {
    emit DisplayConfigChanged();
  }
}

auto EditorViewportItem::displayTransform() const -> std::shared_ptr<const DisplayTransformLut> {
  std::lock_guard lock(mutex_);
  return display_transform_;
}

auto EditorViewportItem::updateDisplayTransform(const ViewerDisplayConfig& config) -> bool {
  auto destination = WindowDisplayDestination::ForWindow(attached_window_)->Destination();
  {
    std::lock_guard lock(mutex_);
    if (display_transform_destination_ == destination && display_transform_config_ == config) {
      return display_transform_ != nullptr;
    }
  }
  std::shared_ptr<const DisplayTransformLut> table;
  if (HasDisplayTransform(config) && !destination->profile_bytes.empty()) {
    const auto start = std::chrono::steady_clock::now();
    try {
      table = std::make_shared<const DisplayTransformLut>(
          BuildDisplayTransformLut(config, destination->profile_bytes));
      const double elapsed_ms =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
              .count();
      qCInfo(editorLog, "[DisplayProfile] viewport table %s %s to '%s': %.1f ms",
             ColorUtils::ColorSpaceToString(config.encoding_space).c_str(),
             ColorUtils::EOTFToString(config.encoding_eotf).c_str(),
             table->display_description.c_str(), elapsed_ms);
    } catch (const std::runtime_error& error) {
      // Plan decision D11: no conversion, and the reason in the log once for this destination.
      if (warned_display_destination_ != destination) {
        warned_display_destination_ = destination;
        const auto path             = destination->profile_path.u8string();
        qCWarning(editorLog, "[DisplayProfile] no viewport display conversion to %s: %s",
                  std::string(path.begin(), path.end()).c_str(), error.what());
      }
    }
  }
  {
    std::lock_guard lock(mutex_);
    display_transform_             = table;
    display_transform_config_      = config;
    display_transform_destination_ = std::move(destination);
  }
  update();
  return table != nullptr;
}

void EditorViewportItem::resetWindowDisplayConfig() {
  if (!attached_window_ || thread() != QThread::currentThread()) {
    return;
  }
  // A window without a native handle has no color space to reset. winId() would create a new
  // native window, and ~QQuickWindow detaches this item after its native window is gone.
  if (attached_window_->handle() != nullptr) {
    const auto native_handle = reinterpret_cast<void*>(attached_window_->winId());
    if (native_handle) {
      (void)ColorManager::ApplyWindowColorSpace(native_handle, ViewerDisplayConfig{});
    }
  }
  const bool previous = window_color_space_applied_.exchange(false, std::memory_order_acq_rel);
  if (previous) {
    emit DisplayConfigChanged();
  }
}

auto EditorViewportItem::photoSlotViewState(int slot) const -> ViewerViewState {
  std::lock_guard lock(mutex_);
  return photo_slots_.at(static_cast<std::size_t>(slot)).view_state;
}

void EditorViewportItem::setBackendName(const QString& name) {
  {
    std::lock_guard lock(mutex_);
    if (backend_name_ == name) {
      return;
    }
    backend_name_ = name;
  }
  QMetaObject::invokeMethod(this, [this] { emit DiagnosticsChanged(); }, Qt::QueuedConnection);
}

void EditorViewportItem::setStatusText(const QString& text) {
  {
    std::lock_guard lock(mutex_);
    if (status_text_ == text) {
      return;
    }
    status_text_ = text;
  }
  QMetaObject::invokeMethod(this, [this] { emit StatusChanged(); }, Qt::QueuedConnection);
}

void EditorViewportItem::notifyDiagnosticsChanged() {
  const auto diag                  = present_queue()->DiagnosticsSnapshot();
  const bool available             = diag.consumer_available;
  const auto target_gen            = diag.target_generation;
  const auto presented_image_gen   = diag.last_composed_session_epoch;
  const auto presented_request_id  = diag.last_composed_request_id;
  const auto presented_frame_count = diag.composed_frame_count;
  const auto dropped               = diag.dropped_stale_frame_count;
  const int  live                  = static_cast<int>(diag.live_target_count);
  if (available == last_diagnostics_available_ && target_gen == last_diag_target_gen_ &&
      presented_image_gen == last_diag_presented_session_epoch_ &&
      presented_request_id == last_diag_presented_request_id_ &&
      presented_frame_count == last_diag_presented_frame_count_ && dropped == last_diag_dropped_ &&
      live == last_diag_live_targets_) {
    return;
  }
  last_diagnostics_available_      = available;
  last_diag_target_gen_            = target_gen;
  last_diag_presented_session_epoch_   = presented_image_gen;
  last_diag_presented_request_id_  = presented_request_id;
  last_diag_presented_frame_count_ = presented_frame_count;
  last_diag_dropped_               = dropped;
  last_diag_live_targets_          = live;
  QMetaObject::invokeMethod(this, [this] { emit DiagnosticsChanged(); }, Qt::QueuedConnection);
}

}  // namespace alcedo::editor_rhi

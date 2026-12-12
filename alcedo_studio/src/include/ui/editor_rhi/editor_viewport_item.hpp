//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QColor>
#include <QMetaObject>
#include <QQuickRhiItem>
#include <QString>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

#include "edit/geometry/resolved_render_geometry.hpp"
#include "ui/edit_viewer/display_color_transform.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "ui/edit_viewer/window_display_destination.hpp"
#include "ui/editor_rhi/direct_present_queue.hpp"
#include "ui/editor_rhi/viewport_composite_pass.hpp"
#include "ui/editor_rhi/viewport_mask_coverage_sink.hpp"
#include "ui/editor_rhi/viewport_photo_slots.hpp"
#include "ui/viewer/viewer_view_state.hpp"

namespace alcedo::editor_rhi {

class EditorViewportRenderer;
class DirectFrameSink;

// Production QML viewport. Thin QML + render-thread boundary only: it owns no
// pipeline scheduler. Native target creation, mapping, ready-queue, and teardown
// live in DirectPresentQueue; QRhi import and host-upload presentation are owned
// by EditorViewportRenderer.
//
// Photo slots (#1326 step 2): the item holds kViewportPhotoSlotCount presentation targets. Each
// slot has its own present queue, frame sink, image session (identity and epoch), view state, and
// presented frame geometry, so a frame of one slot is never displayed in, or dropped as stale by,
// another. The editor uses slot 0: the accessors without a slot index (present_queue, frameSink,
// imageIdentity, sessionEpoch, setViewState, presentedMaskGeometry) are those of slot 0. The Mask
// coverage channels belong to slot 0. photoSlotLayout selects which slots the composite draws.
//
// Production call sequence (pipeline worker):
//   GPU: EnsureSize → MapResourceForWrite → GPU write → UnmapResource → NotifyFrameReady
//   OpenCL without GL sharing: GPU readback → scene-graph QRhi texture upload
class EditorViewportItem : public QQuickRhiItem {
  Q_OBJECT
  Q_PROPERTY(QString backendName READ backendName NOTIFY DiagnosticsChanged)
  // Durable image id (DB). Distinct from sessionEpoch (ImageLoadRequestId stamp).
  Q_PROPERTY(qulonglong imageIdentity READ imageIdentity WRITE setImageIdentity NOTIFY
                 ImageIdentityChanged)
  // Presentation stamp of the active ImageLoadRequestId; set by the session
  // controller on every open/switch including A→B→A.
  Q_PROPERTY(qulonglong sessionEpoch READ sessionEpoch WRITE setSessionEpoch NOTIFY
                 SessionEpochChanged)
  Q_PROPERTY(qulonglong targetGeneration READ targetGeneration NOTIFY DiagnosticsChanged)
  Q_PROPERTY(qulonglong lastPresentedSessionEpoch READ lastPresentedSessionEpoch NOTIFY
                 DiagnosticsChanged)
  Q_PROPERTY(
      qulonglong lastPresentedRequestId READ lastPresentedRequestId NOTIFY DiagnosticsChanged)
  Q_PROPERTY(qulonglong presentedFrameCount READ presentedFrameCount NOTIFY DiagnosticsChanged)
  Q_PROPERTY(
      qulonglong droppedStaleFrameCount READ droppedStaleFrameCount NOTIFY DiagnosticsChanged)
  Q_PROPERTY(int liveTargetCount READ liveTargetCount NOTIFY DiagnosticsChanged)
  Q_PROPERTY(bool presentationAvailable READ presentationAvailable NOTIFY DiagnosticsChanged)
  Q_PROPERTY(QString statusText READ statusText NOTIFY StatusChanged)
  Q_PROPERTY(bool extendedDynamicRangeRequested READ extendedDynamicRangeRequested NOTIFY
                 DisplayConfigChanged)
  Q_PROPERTY(bool windowColorSpaceApplied READ windowColorSpaceApplied NOTIFY DisplayConfigChanged)
  // Coverage composite style (SM8.6): presentation state only. A change redraws the viewport and
  // requests no photo render.
  Q_PROPERTY(bool maskCoverageVisible READ maskCoverageVisible WRITE setMaskCoverageVisible NOTIFY
                 MaskCoverageStyleChanged)
  Q_PROPERTY(QColor maskCoverageColor READ maskCoverageColor WRITE setMaskCoverageColor NOTIFY
                 MaskCoverageStyleChanged)
  Q_PROPERTY(qreal maskCoverageOpacity READ maskCoverageOpacity WRITE setMaskCoverageOpacity NOTIFY
                 MaskCoverageStyleChanged)
  // Detail Inspect card (#1490): slot 0 shows its newest DetailPatch alone, fitted into the
  // item with no zoom and pan. The patch needs no base frame, and a view state does not drop it.
  Q_PROPERTY(bool standaloneDetail READ standaloneDetail WRITE setStandaloneDetail NOTIFY
                 StandaloneDetailChanged)

 public:
  explicit EditorViewportItem(QQuickItem* parent = nullptr);
  ~EditorViewportItem() override;

  [[nodiscard]] auto backendName() const -> QString;
  [[nodiscard]] auto imageIdentity() const -> qulonglong { return photoSlotImageIdentity(0); }
  [[nodiscard]] auto sessionEpoch() const -> qulonglong { return photoSlotSessionEpoch(0); }
  /// Image identity and session epoch of photo slot @p slot. Any thread.
  /// @throws std::out_of_range when @p slot is not in [0, kViewportPhotoSlotCount).
  [[nodiscard]] auto photoSlotImageIdentity(int slot) const -> qulonglong {
    return photo_slots_.at(static_cast<std::size_t>(slot))
        .image_identity.load(std::memory_order_acquire);
  }
  [[nodiscard]] auto photoSlotSessionEpoch(int slot) const -> qulonglong {
    return photo_slots_.at(static_cast<std::size_t>(slot))
        .session_epoch.load(std::memory_order_acquire);
  }
  [[nodiscard]] auto targetGeneration() const -> qulonglong;
  [[nodiscard]] auto lastPresentedSessionEpoch() const -> qulonglong;
  [[nodiscard]] auto lastPresentedRequestId() const -> qulonglong;
  [[nodiscard]] auto presentedFrameCount() const -> qulonglong;
  [[nodiscard]] auto droppedStaleFrameCount() const -> qulonglong;
  [[nodiscard]] auto liveTargetCount() const -> int;
  [[nodiscard]] auto presentationAvailable() const -> bool;
  [[nodiscard]] auto statusText() const -> QString;
  [[nodiscard]] auto displayConfig() const -> ViewerDisplayConfig;
  [[nodiscard]] auto extendedDynamicRangeRequested() const -> bool;
  /// True while the display shows the encoding converted to the monitor: the CAMetalLayer has the
  /// encoding as its color space (macOS), or the viewport has a display table (Windows).
  [[nodiscard]] auto windowColorSpaceApplied() const -> bool {
    return window_color_space_applied_.load(std::memory_order_acquire);
  }
  /**
   * @brief The display table from the encoding to the destination of the window, or null when
   *        the viewport draws the encoding pixels.
   *
   * Null for an HDR encoding, for a destination without bytes (Unusable, NoWindow), and on
   * platforms other than Windows. The renderer reads it in synchronize().
   * @thread Any thread.
   */
  [[nodiscard]] auto displayTransform() const -> std::shared_ptr<const DisplayTransformLut>;

  void               setImageIdentity(qulonglong identity);
  void               setSessionEpoch(qulonglong epoch);
  /**
   * @brief Set the image session of photo slot @p slot: the durable image id and the presentation
   *        stamp of its ImageLoadRequestId.
   *
   * A new epoch drops the frames of the slot that are not displayed yet, and the renderer releases
   * the displayed layers of the slot before it shows a frame of the new session. The other slot
   * keeps its frames. Slot 0 is the editor slot: its changes also end the Mask coverage and emit
   * ImageIdentityChanged and SessionEpochChanged. GUI thread.
   */
  void               setPhotoSlotImageIdentity(int slot, qulonglong identity);
  void               setPhotoSlotSessionEpoch(int slot, qulonglong epoch);
  // Whole-window display state for the unified QML scene. The session
  // controller supplies the adjustment snapshot immediately; Metal frames
  // repeat the exact producer configuration when they arrive.
  void               setDisplayConfig(const ViewerDisplayConfig& config);
  // Harness helper: set identity and bump a local session_epoch. Production
  // uses setSessionEpoch(image_load_request_id) from the session controller.
  Q_INVOKABLE void   beginImageSession(qulonglong imageIdentity);

  void               setViewState(const ViewerViewState& state);
  /// View state of photo slot @p slot: its render region, detail rules, and view transform. The
  /// frame sink of the slot reports the render region of this state. Any thread.
  void               setPhotoSlotViewState(int slot, const ViewerViewState& state);
  // QML/session bridge: update zoom/pan without touching native targets. The viewport has one
  // view transform: every photo slot gets it.
  Q_INVOKABLE void   setViewTransform(float zoom, float panX, float panY);
  [[nodiscard]] auto present_queue() const -> const std::shared_ptr<DirectPresentQueue>& {
    return photoSlotQueue(0);
  }
  [[nodiscard]] auto photoSlotQueue(int slot) const -> const std::shared_ptr<DirectPresentQueue>& {
    return photo_slots_.at(static_cast<std::size_t>(slot)).present_queue;
  }
  /**
   * @brief Arrangement of the photo slots in the composite: slot 0 alone, two slots split by a
   *        divider, or two slots side by side.
   *
   * Presentation state only: a change draws the viewport again with the displayed frames and
   * requests no render. GUI thread; the renderer reads it in synchronize().
   */
  [[nodiscard]] auto photoSlotLayout() const -> ViewportSlotLayout;
  void               setPhotoSlotLayout(const ViewportSlotLayout& layout);
  /// See the property standaloneDetail. Presentation state only: a change draws the viewport
  /// again and requests no render. GUI thread; the renderer reads it in synchronize().
  [[nodiscard]] auto standaloneDetail() const -> bool { return standalone_detail_; }
  void               setStandaloneDetail(bool standalone);
  // Diagnostics: how many times setViewState was entered (tests assert once
  // per user input sequence / metrics change).
  [[nodiscard]] auto viewStatePushCount() const -> int {
    return view_state_push_count_.load(std::memory_order_acquire);
  }

  // Production IFrameSink of slot 0. Owned by the item; safe while the viewport exists.
  [[nodiscard]] auto frameSink() -> DirectFrameSink*;
  /// Production IFrameSink of photo slot @p slot; it writes into @ref photoSlotQueue of the slot.
  /// Owned by the item; safe while the viewport exists.
  [[nodiscard]] auto photoSlotFrameSink(int slot) -> DirectFrameSink*;

  /**
   * @brief Producer sink of the coverage presentation channel (SM8.5). Owned by the item; safe
   *        while the viewport exists.
   *
   * The channel has its own queue (@ref maskCoverageQueue) and native targets. It follows the
   * image session, suspension, and teardown of the photo queue, but a coverage frame never
   * changes a photo slot or a scope input.
   */
  [[nodiscard]] auto maskCoverageSink() -> ViewportMaskCoverageSink* {
    return coverage_sink_.get();
  }
  [[nodiscard]] auto maskCoverageQueue() const -> const std::shared_ptr<DirectPresentQueue>& {
    return coverage_queue_;
  }
  /// Shared owner of @ref maskCoverageSink for the render-thread coverage layer.
  [[nodiscard]] auto maskCoverageSinkShared() const
      -> const std::shared_ptr<ViewportMaskCoverageSink>& {
    return coverage_sink_;
  }
  /**
   * @brief Producer sink of the coverage channel of the detail ROI (Mask ranges D10). Owned by
   *        the item; safe while the viewport exists.
   *
   * A detail ROI render with a Mask coverage probe publishes here, so the zoomed overlay has the
   * resolution of the detail photo. The viewport samples it only inside the visible DetailPatch
   * ROI. Same queue rules as @ref maskCoverageSink, with its own queue and native targets.
   */
  [[nodiscard]] auto detailMaskCoverageSink() -> ViewportMaskCoverageSink* {
    return detail_coverage_sink_.get();
  }
  [[nodiscard]] auto detailMaskCoverageQueue() const -> const std::shared_ptr<DirectPresentQueue>& {
    return detail_coverage_queue_;
  }
  /// Shared owner of @ref detailMaskCoverageSink for the render-thread detail coverage layer.
  [[nodiscard]] auto detailMaskCoverageSinkShared() const
      -> const std::shared_ptr<ViewportMaskCoverageSink>& {
    return detail_coverage_sink_;
  }
  /// Stop displaying coverage on both channels (ViewportMaskCoverageSink::ClearCoverage). The
  /// render thread releases the displayed frames on its next pass; a frame published before the
  /// call is never displayed. Idempotent; thread-safe.
  void               clearMaskCoverage();
  /**
   * @brief Emit @ref MaskCoverageDisplayLost on the GUI thread when a coverage sink recorded that
   *        a QRhi release dropped published coverage (ViewportMaskCoverageSink::MarkDisplayLost,
   *        #514). Each recorded loss is reported once.
   *
   * Called by EditorViewportRenderer::synchronize() on the render thread while the GUI thread is
   * blocked.
   */
  void               reportLostMaskCoverage();

  /**
   * @brief Style of the coverage composite (SM8 C10): visibility, display-encoded tint, and
   *        opacity.
   *
   * GUI thread only. The renderer reads it in synchronize(), while the GUI thread is blocked. A
   * change calls update() only: the viewport draws again with the displayed photo and coverage,
   * and no photo frame, coverage frame, or render request is produced.
   */
  [[nodiscard]] auto maskCoverageStyle() const -> const MaskCoverageDisplayStyle& {
    return mask_coverage_style_;
  }
  [[nodiscard]] auto maskCoverageVisible() const -> bool { return mask_coverage_style_.visible; }
  [[nodiscard]] auto maskCoverageColor() const -> QColor;
  [[nodiscard]] auto maskCoverageOpacity() const -> qreal { return mask_coverage_style_.opacity; }
  void               setMaskCoverageVisible(bool visible);
  /// Alpha of @p color is ignored; the opacity is a separate property.
  void               setMaskCoverageColor(const QColor& color);
  /// Clamped to [0, 1]; a value that is not finite is ignored.
  void               setMaskCoverageOpacity(qreal opacity);

  Q_INVOKABLE void   requestRendererInvalidation();
  Q_INVOKABLE void   cancelPendingFrames();
  // Stop producer handshakes before a session close tears down this QML tree.
  // This is reversible: resumePresentation or a visibility refresh re-enables
  // a reused viewport.
  void               suspendPresentation();
  void               resumePresentation();
  // True between suspendPresentation and the next resumePresentation. While
  // suspended the frame sink refuses frames at once instead of waiting for a
  // consumer that a minimized window never provides.
  [[nodiscard]] auto presentationSuspended() const -> bool {
    return presentation_suspended_.load(std::memory_order_acquire);
  }
  // Re-evaluate window exposure / minimize state (also used by tests after
  // programmatic hide/show where Qt may not emit the expected signals promptly).
  Q_INVOKABLE void   refreshPresentationAvailability();
  // Request a render-thread pass only when content/state actually changed.
  void               requestPresentUpdate();
  // Called synchronously from the GUI-thread adjustment submit path. Marks the
  // item dirty before the pointer event returns, so Qt Quick's next scene-graph
  // frame can recycle stale presentation slots even if a worker-thread ready
  // notification is still queued behind continuous input events.
  void               prepareForAdjustmentFrame();
  // Arm a consume loop: afterRendering re-dirties this item only when a Ready
  // frame is waiting, so the scene graph can import without pumping empty
  // vsync frames. Used while a slider or trackball drag submits unsettled patches.
  void               beginInteractivePresentLoop();
  // Stop the vsync consume and request one more pass for the last Ready frame.
  void               endInteractivePresentLoop();
  // Re-request a scene-graph frame while the interactive present loop is armed.
  // QQuickWindow::afterRendering queues this onto the GUI thread. Tests may
  // call it directly.
  void               continueInteractivePresentLoop();

  [[nodiscard]] auto interactivePresentLoopActive() const -> bool {
    return interactive_present_loop_.load(std::memory_order_acquire);
  }
  [[nodiscard]] auto interactivePresentLoopTickCount() const -> std::uint64_t {
    return interactive_present_loop_tick_count_.load(std::memory_order_acquire);
  }

  [[nodiscard]] auto adjustmentFrameRequestCount() const -> std::uint64_t {
    return adjustment_frame_request_count_.load(std::memory_order_acquire);
  }

  /**
   * @brief Resolved geometry of the latest presented render-reference frame of photo slot
   *        @p slot.
   *
   * Written by the @c DirectFrameSink of the slot on the GUI thread after a submission is
   * accepted; an older request id of the slot does not replace it. Mask pointer mapping must use
   * the geometry of slot 0 (@ref presentedMaskGeometry) instead of a separately derived document
   * geometry so the mask always tracks the displayed pixels.
   */
  void               NotePresentedFrameGeometry(int slot, const ResolvedRenderGeometry& geometry,
                                                qulonglong request_id);
  [[nodiscard]] auto presentedFrameGeometry(int slot) const -> const ResolvedRenderGeometry& {
    return photo_slots_.at(static_cast<std::size_t>(slot)).presented_geometry;
  }
  [[nodiscard]] auto presentedMaskGeometry() const -> const ResolvedRenderGeometry& {
    return presentedFrameGeometry(0);
  }
  /// Emit the render-reference size of a frame of photo slot @p slot: @ref targetSizeRequested
  /// for slot 0, and @ref photoSlotTargetSizeRequested for every slot. GUI thread.
  void               notePhotoSlotRenderReferenceSize(int slot, int width, int height);

  // Called by the application composition root before loading QML. The
  // registration is idempotent and also makes visible-window QML tests use the
  // same real type.
  static void RegisterQmlType();

 signals:
  void DiagnosticsChanged();
  void ImageIdentityChanged();
  void SessionEpochChanged();
  void StatusChanged();
  void DisplayConfigChanged();
  // camelCase for QML handler onTargetSizeRequested. Slot 0 only.
  void targetSizeRequested(int width, int height);
  /// The render-reference size of a frame of photo slot @p slot (every slot).
  void photoSlotTargetSizeRequested(int slot, int width, int height);
  /// Emitted after @ref NotePresentedFrameGeometry stores a newer frame geometry of slot 0.
  void PresentedMaskGeometryChanged();
  /// Emitted after @ref NotePresentedFrameGeometry stores a newer frame geometry of @p slot.
  void PresentedFrameGeometryChanged(int slot);
  /// Emitted on the GUI thread when @ref presentationSuspended changes.
  void PresentationSuspendedChanged();
  /// Emitted on the GUI thread when @ref maskCoverageStyle changes.
  void MaskCoverageStyleChanged();
  void StandaloneDetailChanged();
  /// Emitted on the GUI thread after a QRhi release dropped the displayed Mask coverage: the
  /// coverage owner must present it again (#514).
  void MaskCoverageDisplayLost();

 protected:
  auto createRenderer() -> QQuickRhiItemRenderer* override;

 private:
  friend class EditorViewportRenderer;
  friend class DirectFrameSink;

  /// One presentation target of the viewport (#1326 step 2).
  struct PhotoSlot {
    std::shared_ptr<DirectPresentQueue> present_queue;
    // `photoSlotFrameSink()` returns the raw pointer to pipeline code.
    std::shared_ptr<DirectFrameSink>    frame_sink;
    // Durable image id (DB) and presentation stamp of the image session of the slot.
    std::atomic<qulonglong>             image_identity{0};
    std::atomic<qulonglong>             session_epoch{0};
    // Under mutex_; read by the renderer in synchronize().
    ViewerViewState                     view_state{};
    // GUI-thread only: geometry of the last accepted render-reference frame.
    ResolvedRenderGeometry              presented_geometry{};
    qulonglong                          presented_request_id = 0;
  };

  [[nodiscard]] auto photoSlotViewState(int slot) const -> ViewerViewState;
  /// Drop the queued frames of @p slot that are not of its current session; for slot 0 also the
  /// coverage frames, which belong to the image session of the editor.
  void               invalidatePhotoSlotSession(int slot);
  [[nodiscard]] auto presentationRequested() const -> bool {
    return presentation_requested_.load(std::memory_order_acquire);
  }
  [[nodiscard]] auto takeAdjustmentFrameRequest() -> bool {
    return adjustment_frame_requested_.exchange(false, std::memory_order_acq_rel);
  }
  void                                stopInteractivePresentLoop();
  void                                setBackendName(const QString& name);
  void                                setStatusText(const QString& text);
  void                                notifyDiagnosticsChanged();
  void                                attachWindow(QQuickWindow* window);
  void                                detachWindow(bool reset_display = true);
  void                                requestPresentUpdateOnGuiThread();
  void                                applyDisplayConfig();
  void                                resetWindowDisplayConfig();
  /// Build the display table for @p config and the current destination of the window when one of
  /// them differs from those of the current table. GUI thread. Returns true when a table exists.
  auto updateDisplayTransform(const ViewerDisplayConfig& config) -> bool;

  std::array<PhotoSlot, kViewportPhotoSlotCount> photo_slots_;
  // Under mutex_; read by the renderer in synchronize().
  ViewportSlotLayout                             photo_slot_layout_{};
  // Coverage presentation channel (SM8.5) of slot 0. The queue outlives the sink that writes into
  // it.
  std::shared_ptr<DirectPresentQueue>                   coverage_queue_;
  std::shared_ptr<ViewportMaskCoverageSink>             coverage_sink_;
  // Coverage channel of the detail ROI (Mask ranges D10); same lifecycle as the base channel.
  std::shared_ptr<DirectPresentQueue>                   detail_coverage_queue_;
  std::shared_ptr<ViewportMaskCoverageSink>             detail_coverage_sink_;
  // GUI thread only; read by the renderer in synchronize().
  MaskCoverageDisplayStyle                              mask_coverage_style_{};
  // GUI thread only; read by the renderer in synchronize().
  bool                                                  standalone_detail_ = false;
  mutable std::mutex                  mutex_;
  ViewerDisplayConfig                 display_config_{};
  /// The display table, and the encoding and destination that it was built for (under mutex_).
  std::shared_ptr<const DisplayTransformLut> display_transform_;
  ViewerDisplayConfig                        display_transform_config_{};
  std::shared_ptr<const DisplayDestination>  display_transform_destination_;
  /// GUI thread: the destination of the last build-failure warning, so that it is logged once.
  std::shared_ptr<const DisplayDestination>  warned_display_destination_;
  QString                             backend_name_ = QStringLiteral("uninitialized");
  QString                    status_text_ = QStringLiteral("waiting for a compatible frame");
  std::atomic<int>           view_state_push_count_{0};
  std::atomic<bool>          presentation_requested_{false};
  std::atomic<bool>          presentation_suspended_{false};
  std::atomic<bool>          adjustment_frame_requested_{false};
  std::atomic<std::uint64_t> adjustment_frame_request_count_{0};
  std::atomic<bool>          interactive_present_loop_{false};
  std::atomic<std::uint64_t> interactive_present_loop_tick_count_{0};
  QQuickWindow*              attached_window_ = nullptr;
  QMetaObject::Connection    window_visibility_connection_;
  QMetaObject::Connection    window_screen_connection_;
  QMetaObject::Connection    display_destination_connection_;
  QMetaObject::Connection    scene_graph_invalidated_connection_;
  QMetaObject::Connection    scene_graph_initialized_connection_;
  QMetaObject::Connection    after_rendering_connection_;
  QMetaObject::Connection    frame_swapped_connection_;
  QMetaObject::Connection    after_frame_end_connection_;
  std::atomic<bool>          window_color_space_applied_{false};
  bool                       last_diagnostics_available_      = false;
  qulonglong                 last_diag_target_gen_            = 0;
  qulonglong                 last_diag_presented_session_epoch_   = 0;
  qulonglong                 last_diag_presented_request_id_  = 0;
  qulonglong                 last_diag_presented_frame_count_ = 0;
  qulonglong                 last_diag_dropped_               = 0;
  int                        last_diag_live_targets_          = 0;
};

void RegisterEditorViewportQmlTypes();

}  // namespace alcedo::editor_rhi

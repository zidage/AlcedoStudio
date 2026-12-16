//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "app/editor_render_intent.hpp"
#include "app/editor_session_ports.hpp"
#include "app/editor_session_request_ids.hpp"
#include "app/editor_session_types.hpp"
#include "edit/input/ai_denoise_error.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "edit/runtime/render_progress.hpp"
#include "type/type.hpp"
#include "utils/diagnostics/error_record.hpp"

namespace alcedo {

/**
 * @brief One pipeline point sample request of the editor and the receiver of its result
 *        (issue #1457).
 *
 * The request that the render intents carry has this object as its sink. It forwards the first
 * sample or failure to @p receiver and drops each later one, so the receiver gets one result for
 * each request although more than one render can carry it. Called on the render thread.
 */
class PipelinePointSampleDelivery final
    : public IPipelinePointSampleSink,
      public std::enable_shared_from_this<PipelinePointSampleDelivery> {
 public:
  /// @pre @p receiver is not null; @p grade_id is empty exactly for DevelopCameraRgb.
  PipelinePointSampleDelivery(PipelineSampleStage stage, NodeId grade_id, float u, float v,
                              std::shared_ptr<IPipelinePointSampleSink> receiver);

  void               PublishPipelinePointSample(PipelinePointSample sample) override;
  void               PublishPipelinePointSampleFailure(PipelinePointSampleFailure failure) override;

  /// The request that the render intents carry; its sink is this delivery.
  [[nodiscard]] auto Request() -> PipelinePointSampleRequest;
  /// Whether a render gave this delivery its result.
  [[nodiscard]] auto Delivered() const -> bool { return delivered_.load(); }

 private:
  /// True for the first call only.
  auto                TakeDelivery() -> bool { return !delivered_.exchange(true); }

  PipelineSampleStage stage_;
  NodeId              grade_id_;
  float               u_;
  float               v_;
  std::shared_ptr<IPipelinePointSampleSink> receiver_;
  std::atomic<bool>                         delivered_{false};
};

/// Typed render events returned by the render controller to the facade. The
/// facade maps these to EditorSessionResult values and publishes them.
enum class EditorRenderEventKind : std::uint8_t {
  FirstFrameReady = 0,
  RenderFailed,
  RenderRouted,
  RenderReused,
  RenderRejected,
  BusyChanged,
  /// The AI Denoise error of the open photo was set or cleared (integration plan, DN7).
  AiDenoiseErrorChanged,
  /// The error record of the last frame of the open photo was set or cleared (#1299).
  RenderErrorChanged,
  /// The error of the last frame of a region target was set or cleared (#1490).
  DetailRegionErrorChanged,
};

struct EditorRenderEvent {
  EditorRenderEventKind kind         = EditorRenderEventKind::RenderRouted;
  std::uint64_t         operation_id = 0;
  std::uint64_t         request_id   = 0;
  EditorSessionState    state        = EditorSessionState::NoImage;
  EditorSessionIdentity identity{};
  EditorRenderReason    reason = EditorRenderReason::ZoomPan;
  std::string           message;
};

/// Owns the render and first-frame state for the focused editor session.
/// Manages the presentation sink/dimensions, first-frame and quality-base
/// request IDs, the single FrameReady check, pending initial render
/// routing, render-busy notification, and first-frame timing. Receives
/// immutable EditorRenderCommand values; never reads another component's
/// mutable state.
class EditorSessionRenderController final {
 public:
  using EventCallback = std::function<void(const EditorRenderEvent&)>;
  /// Receives the progress of a render of the image-load request that built its intent (DN14).
  /// Called on the render worker; the receiver hands the value to the owner of the session.
  using RenderProgressReceiver =
      std::function<void(ImageLoadRequestId image_load_request, const RenderProgress& progress)>;

  struct Dependencies {
    std::shared_ptr<IEditorRenderSubmitPort> render;
    EventCallback                            on_event;
  };

  explicit EditorSessionRenderController(Dependencies dependencies);
  ~EditorSessionRenderController();

  EditorSessionRenderController(const EditorSessionRenderController&)            = delete;
  EditorSessionRenderController& operator=(const EditorSessionRenderController&) = delete;

  void                           SetPresentationSinkId(PresentationSinkId sink_id);
  /// The presentation target of side B of a comparison (photo slot 1 of the viewport, #1326
  /// step 3); 0 when none is bound. Side A presents to the target of @ref SetPresentationSinkId.
  void                           SetComparisonPresentationSinkId(PresentationSinkId sink_id);
  [[nodiscard]] auto             comparison_presentation_sink_id() const -> PresentationSinkId;
  /**
   * @brief The documents of the open comparison (#1326 step 3), or null when none is open.
   *
   * While they are set, every intent built here carries an EditorComparisonFrame: A to the
   * editor target with the region of the command, and B to the comparison target with the
   * comparison region of the command. Owner thread of the session.
   */
  void SetComparisonDocuments(std::uint64_t                                pair_id,
                              std::shared_ptr<const PipelineGraphSnapshot> a,
                              std::shared_ptr<const PipelineGraphSnapshot> b);
  void ClearComparisonDocuments();
  void                           SetPresentationSize(int width, int height);
  /// Select source-frame rendering while the geometry panel owns the overlay.
  void                           SetGeometryOverlayActive(bool active);
  /**
   * @brief Source of the Mask coverage probe that every new render intent carries (Mask ranges
   *        D9). Called when an intent is built, on the thread that builds it; it must be
   *        thread-safe. Empty source: no probe.
   */
  void SetMaskCoverageProbeSource(std::function<std::optional<MaskCoverageProbe>()> source);
  /**
   * @brief Curve input histogram request that every new render intent carries (issue #888).
   *        nullopt: intents carry none, so no render counts a histogram. Any thread.
   */
  void SetCurveInputHistogramRequest(std::optional<CurveInputHistogramRequest> request);
  [[nodiscard]] auto curve_input_histogram_request() const
      -> std::optional<CurveInputHistogramRequest>;
  /**
   * @brief Pending pipeline point sample (issue #1457): every new render intent of the working
   *        document carries it until a render gives its delivery the sample or the failure.
   *        A later call replaces it. Any thread.
   *
   * The intent that first carries the request can be replaced in its quality slot by a newer
   * intent, or render a viewport region that does not sample; so the request stays pending until
   * it is delivered, and the delivery accepts only the first result of the renders that carry it.
   */
  void SetPipelinePointSampleRequest(std::shared_ptr<PipelinePointSampleDelivery> delivery);
  [[nodiscard]] auto pipeline_point_sample_request() const
      -> std::optional<PipelinePointSampleRequest>;
  /**
   * @brief Receiver of the render progress that every new render intent carries (AI Denoise
   *        plan, DN14). Empty: intents carry no progress callback. Any thread.
   */
  void SetRenderProgressReceiver(RenderProgressReceiver receiver);
  /**
   * @brief Keep @p progress as the progress of the open photo when @p image_load_request is
   *        @p active_image_load_request (DN14). Call on the owner of the session, ordered with
   *        @ref NotifyRenderResult.
   * @return True when the kept progress changed.
   */
  auto NotifyRenderProgress(ImageLoadRequestId image_load_request, const RenderProgress& progress,
                            ImageLoadRequestId active_image_load_request) -> bool;
  /**
   * @brief The step of the render of the open photo that reads the RAW file or runs the model
   *        (DN14); empty when no such render runs. A ready, failed, cancelled, or refused frame of
   *        the photo and the load of another photo clear it.
   */
  [[nodiscard]] auto render_progress() const -> std::optional<RenderProgress>;
  /// The viewport was minimized/hidden (true) or shown again (false). On resume,
  /// frames the sink refused while suspended are routed again for the current
  /// state: the first frame of a loading image, else a QualityBase refresh, and
  /// the newest refused detail patch after it.
  void SetPresentationSuspended(bool suspended, const EditorSessionIdentity& identity,
                                ImageLoadRequestId image_load_request, EditorSessionState state);
  [[nodiscard]] auto presentation_suspended() const -> bool;
  /// The editor GPU resources were released for an export or semantic generation (true), or the
  /// last holder of that release ended (false). The render port refuses frames like a suspended
  /// viewport meanwhile; after the release ends, the refused frames are routed again as on a
  /// viewport resume, unless the viewport is still suspended.
  void SetSuspendedForGpuRelease(bool suspended, const EditorSessionIdentity& identity,
                                 ImageLoadRequestId image_load_request, EditorSessionState state);
  [[nodiscard]] auto suspended_for_gpu_release() const -> bool;

  /// Route the initial render for a new image. Accepts the session identity,
  /// image-load request, and state as immutable inputs from the facade.
  auto RouteInitialRender(const EditorRenderCommand& command, const EditorSessionIdentity& identity,
                          ImageLoadRequestId image_load_request) -> std::uint64_t;

  /// Route a view change. The facade provides identity, image-load request, and
  /// state after advancing view stamps.
  auto RouteViewChange(const EditorRenderCommand& command, const EditorSessionIdentity& identity,
                       ImageLoadRequestId image_load_request, EditorSessionState state)
      -> EditorRenderEvent;

  /**
   * @brief Show @p region of the working document in the presentation target @p target, which
   *        is not the editor target (#1489).
   *
   * The region is rendered now and again after each render of a document change, so the target
   * shows the last edit. Its frames need no base frame of the editor target and carry no
   * comparison pair, Mask coverage, curve input histogram, or point sample. A second call for
   * the same target replaces its region. The load of another photo forgets every region target.
   *
   * @return RenderRouted with the request id, or RenderRejected with the reason. A rejected
   *         region of an open photo is kept and rendered with the next document render.
   */
  auto ShowDetailRegion(PresentationSinkId target, const ViewportRenderRegion& region,
                        const EditorSessionIdentity& identity,
                        ImageLoadRequestId image_load_request, EditorSessionState state)
      -> EditorRenderEvent;
  /// Forget the region of @p target and cancel its pending and in-flight render. Call before
  /// the target is removed from the presentation registry.
  void CloseDetailRegion(PresentationSinkId target);
  /// The error of the last frame of the region target @p target; empty after a ready frame.
  [[nodiscard]] auto detail_region_error(PresentationSinkId target) const -> std::string;
  /// No edit waits for the worker: a region that was held back for the next edit starts now.
  void               ReleaseRegionHold();
  /// The region requests that the last document render routed, one for each region target;
  /// the list is empty after the call. They render the document of that render, so the session
  /// gives them the input times of its edit.
  [[nodiscard]] auto TakeRoutedRegionRequests() -> std::vector<std::uint64_t>;
  /// The count of region targets that show a region.
  [[nodiscard]] auto detail_region_count() const -> std::size_t;

  /// Feed a render result from the coordinator. The facade provides the session
  /// identity and image-load request for filtering and first-frame state updates.
  void NotifyRenderResult(const EditorRenderResult&    render_result,
                          const EditorSessionIdentity& identity, ImageLoadRequestId image_load_request,
                          EditorSessionState state);

  /// True when the presentation target (sink + dimensions) is ready.
  [[nodiscard]] auto PresentationTargetReady() const -> bool;

  /// The current first-frame request id. Zero when no first frame is pending.
  [[nodiscard]] auto first_frame_request_id() const -> std::uint64_t;

  /// Wall time from open/switch first-frame route until the sink publishes the
  /// first Ready frame. Negative while no frame is ready.
  [[nodiscard]] auto first_frame_time_ms() const -> double;

  /// Aggregate coordinator busy state.
  [[nodiscard]] auto render_busy() const -> bool;

  /**
   * @brief The AI Denoise error of the last frame of the open photo (integration plan, DN7).
   *
   * A failed frame whose message has an AI Denoise error sets it; a ready frame of the photo and
   * the load of another photo clear it. Each change emits `AiDenoiseErrorChanged`.
   */
  [[nodiscard]] auto ai_denoise_error() const -> std::optional<AiDenoiseRenderError>;

  /**
   * @brief The error record of the last frame of the open photo (#1299).
   *
   * A failed frame sets it from its message (`ErrorRecordFromMessage`). A text that no
   * conversion knows sets it, with the photo scope, only for the first frame of the photo; a later
   * frame that fails so keeps the frame on screen. A ready frame of the photo and the load of
   * another photo clear it. Each change emits `RenderErrorChanged`.
   */
  [[nodiscard]] auto render_error() const -> std::optional<ErrorRecord>;

  /// Coordinator diagnostics pass-through.
  [[nodiscard]] auto render_diagnostics() const -> EditorRenderCoordinatorDiagnostics;

  /// The presentation sink id (for diagnostics).
  [[nodiscard]] auto presentation_sink_id() const -> PresentationSinkId;

  /// Reset the first-frame and render state for a new image. Called by the
  /// facade when opening or switching images.
  void               ResetForNewImage();

  /// Mark the image as acquired after guards succeed. Stays in Loading until
  /// the first frame is ready.
  void               MarkImageAcquired();

  /// Cancel pending/in-flight work for one image-load request without joining.
  void               CancelSession(ImageLoadRequestId image_load_request);
  /// Cancel without blocking and report actual scheduler idleness. The callback
  /// can originate on a render worker; callers must marshal state changes to
  /// their owner thread.
  void               CancelSession(ImageLoadRequestId image_load_request,
                                   std::function<void(ImageLoadRequestId)> on_idle);

 private:
  /// Build a fully-stamped render intent from the command and identity.
  /// Returns nullopt when the identity does not represent an active image.
  [[nodiscard]] auto MakeRenderIntent(const EditorRenderCommand&   command,
                                      const EditorSessionIdentity& identity,
                                      ImageLoadRequestId           image_load_request) const
      -> std::optional<EditorRenderIntent>;
  /// Emit a FirstFrameReady event when image acquisition and rendering finish.
  /// The facade applies the Interactive lifecycle transition in its handler.
  void                TryEnterInteractiveFromFirstFrame(const EditorSessionIdentity& identity);
  /// Record the end of the first frame (its time) once and enter Interactive.
  void                CompleteFirstFrame();
  /// Set or clear @ref ai_denoise_error_; emits `AiDenoiseErrorChanged` when it changes.
  void                SetAiDenoiseError(std::optional<AiDenoiseRenderError> error,
                                        const EditorSessionIdentity& identity, EditorSessionState state);
  /// Set or clear @ref render_error_; emits `RenderErrorChanged` when it changes.
  void SetRenderError(std::optional<ErrorRecord> error, const EditorSessionIdentity& identity,
                      EditorSessionState state);
  /// Check if a render result matches the active first-frame request and the
  /// provided identity.
  [[nodiscard]] auto  MatchesActiveFirstFrame(const EditorRenderResult&    render_result,
                                              const EditorSessionIdentity& identity,
                                              ImageLoadRequestId image_load_request) const -> bool;
  void                RoutePendingInitialRender(const EditorRenderCommand&   command,
                                                const EditorSessionIdentity& identity,
                                                ImageLoadRequestId           image_load_request);
  /// Aggregate coordinator in-flight/pending state.
  [[nodiscard]] auto  CoordinatorBusy() const -> bool;
  /// Emit a render event to the facade.
  void                EmitEvent(EditorRenderEvent event);
  /// Emit BusyChanged when the coordinator busy state moved.
  void                NotifyBusyIfChanged(std::uint64_t                operation_id,
                                          const EditorSessionIdentity& identity,
                                          EditorSessionState           state);
  /// Record a frame the sink refused while the viewport was suspended.
  void                NoteSuspendedPresentation(const EditorRenderResult&    render_result,
                                                const EditorSessionIdentity& identity,
                                                ImageLoadRequestId           image_load_request,
                                                EditorSessionState           state);
  /// Route the frames recorded by NoteSuspendedPresentation for the current state.
  void                RouteSuspendedRefresh(const EditorSessionIdentity& identity,
                                            ImageLoadRequestId           image_load_request,
                                            EditorSessionState           state);

  struct PendingDetailRender {
    EditorRenderCommand   command{};
    EditorSessionIdentity identity{};
    ImageLoadRequestId    image_load_request{};
  };
  /// One presentation target that shows a region of the working document (#1489).
  struct DetailRegionTarget {
    PresentationSinkId   target = 0;
    ViewportRenderRegion region{};
    /// The error of its last frame; empty after a ready frame.
    std::string          error;
    /// Its last frame was refused while presentation was suspended: the resume renders it.
    bool                 refused = false;
  };
  /// Submit the region of one target. Returns the result of the submit port.
  auto SubmitDetailRegion(const DetailRegionTarget&    region_target,
                          const EditorSessionIdentity& identity,
                          ImageLoadRequestId image_load_request) -> EditorRenderResult;
  /// Submit the region of every region target, or only of those whose frame was refused.
  void RouteDetailRegions(const EditorSessionIdentity& identity,
                          ImageLoadRequestId image_load_request, bool only_refused);
  /// Keep the outcome of a frame of a region target. The state of the editor target is not
  /// changed by it.
  void NoteDetailRegionResult(const EditorRenderResult& render_result,
                              const EditorSessionIdentity& identity, EditorSessionState state);

  struct Dependencies deps_;
  mutable std::recursive_mutex      mutex_;
  PresentationSinkId                presentation_sink_id_    = 0;
  /// Guarded by mutex_.
  PresentationSinkId                comparison_sink_id_      = 0;
  /// The documents of the open comparison; null when none is open. Guarded by mutex_.
  std::uint64_t                                comparison_pair_id_ = 0;
  std::shared_ptr<const PipelineGraphSnapshot> comparison_a_;
  std::shared_ptr<const PipelineGraphSnapshot> comparison_b_;
  int                               presentation_width_      = 0;
  int                               presentation_height_     = 0;
  std::uint64_t                     first_frame_request_id_  = 0;
  std::uint64_t                     quality_base_request_id_ = 0;
  bool                              image_acquired_          = false;
  bool                              first_frame_ready_       = false;
  bool                              quality_base_routed_     = false;
  bool                              quality_base_ready_      = false;
  std::optional<PendingDetailRender> pending_detail_render_{};
  /// The region targets of the open photo, in the order in which they were shown. Guarded by
  /// mutex_.
  std::vector<DetailRegionTarget>   detail_regions_;
  /// Request ids of the regions of the last document render. Guarded by mutex_.
  std::vector<std::uint64_t>        routed_region_requests_;
  std::optional<EditorRenderReason> pending_initial_reason_;
  std::uint64_t                     pending_operation_id_ = 0;
  /// Identity at the time the first frame was routed. Used to correlate the
  /// first-frame Ready event with the correct identity snapshot.
  EditorSessionIdentity                                pending_session_identity_{};
  ImageLoadRequestId                                   pending_image_load_request_{};
  bool                                                 last_notified_render_busy_ = false;
  std::optional<std::chrono::steady_clock::time_point> first_frame_route_time_{};
  double                                               first_frame_time_ms_ = -1.0;
  std::optional<AiDenoiseRenderError>                  ai_denoise_error_;
  std::optional<ErrorRecord>                           render_error_;
  std::atomic<bool>                                    geometry_overlay_active_{false};
  mutable std::mutex                                   probe_source_mutex_;
  std::function<std::optional<MaskCoverageProbe>()>    probe_source_;
  /// Guarded by probe_source_mutex_.
  std::optional<CurveInputHistogramRequest>            curve_input_histogram_;
  /// Guarded by probe_source_mutex_. Null: no pending point sample.
  std::shared_ptr<PipelinePointSampleDelivery>         pipeline_point_sample_;
  /// Guarded by probe_source_mutex_.
  RenderProgressReceiver                               render_progress_receiver_;
  /// Guarded by mutex_.
  std::optional<RenderProgress>                        render_progress_;
  /// Set one suspension reason and route the refused frames when no reason is left.
  void SetSuspension(bool EditorSessionRenderController::* reason, bool suspended,
                     const EditorSessionIdentity& identity, ImageLoadRequestId image_load_request,
                     EditorSessionState state);
  /// Last suspension reported by the viewport owner.
  bool                                                 presentation_suspended_ = false;
  /// An export or semantic generation holds the GPU resources the editor released.
  bool                                                 suspended_for_gpu_release_ = false;
  /// One refresh per resume: a refusal that lands after the resume routes the
  /// refresh itself, and a second refusal without a new resume does not loop.
  bool                                                 suspended_refresh_routed_ = false;
  /// Frames refused while suspended, for @ref suspended_image_load_request_.
  ImageLoadRequestId                                   suspended_image_load_request_{};
  bool                                                 suspended_first_frame_ = false;
  bool                                                 suspended_full_frame_  = false;
  std::optional<PendingDetailRender>                   suspended_detail_render_{};
};

}  // namespace alcedo

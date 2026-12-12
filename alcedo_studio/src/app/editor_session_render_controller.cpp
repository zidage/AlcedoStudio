//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/editor_session_render_controller.hpp"

#include <algorithm>
#include <utility>

namespace alcedo {

EditorSessionRenderController::EditorSessionRenderController(Dependencies dependencies)
    : deps_(std::move(dependencies)) {}

EditorSessionRenderController::~EditorSessionRenderController() {
  // The facade owns lifecycle and cancels sessions in its own destructor.
}

void EditorSessionRenderController::SetPresentationSinkId(PresentationSinkId sink_id) {
  EditorRenderCommand   pending_command;
  EditorSessionIdentity pending_identity;
  ImageLoadRequestId    pending_load_request;
  bool                  has_pending = false;
  {
    std::scoped_lock lock(mutex_);
    presentation_sink_id_ = sink_id;
    if (sink_id == 0) {
      presentation_width_  = 0;
      presentation_height_ = 0;
      return;
    }
    if (pending_initial_reason_.has_value()) {
      pending_command.reason       = *pending_initial_reason_;
      pending_command.operation_id = pending_operation_id_;
      pending_identity             = pending_session_identity_;
      pending_load_request         = pending_image_load_request_;
      has_pending                  = true;
    }
  }
  if (has_pending) {
    RoutePendingInitialRender(pending_command, pending_identity, pending_load_request);
  }
}

void EditorSessionRenderController::SetPresentationSize(int width, int height) {
  EditorRenderCommand   pending_command;
  EditorSessionIdentity pending_identity;
  ImageLoadRequestId    pending_load_request;
  bool                  has_pending = false;
  {
    std::scoped_lock lock(mutex_);
    presentation_width_  = std::max(0, width);
    presentation_height_ = std::max(0, height);
    if (pending_initial_reason_.has_value()) {
      pending_command.reason       = *pending_initial_reason_;
      pending_command.operation_id = pending_operation_id_;
      pending_identity             = pending_session_identity_;
      pending_load_request         = pending_image_load_request_;
      has_pending                  = true;
    }
  }
  if (has_pending) {
    RoutePendingInitialRender(pending_command, pending_identity, pending_load_request);
  }
}

auto EditorSessionRenderController::MakeRenderIntent(const EditorRenderCommand&   command,
                                                     const EditorSessionIdentity& identity,
                                                     ImageLoadRequestId image_load_request) const
    -> std::optional<EditorRenderIntent> {
  if (identity.element_id == 0 || identity.image_id == 0 || !image_load_request.valid()) {
    return std::nullopt;
  }
  EditorRenderIntent intent;
  intent.element_id            = identity.element_id;
  intent.image_id              = identity.image_id;
  intent.operation_id          = command.operation_id;
  intent.image_load_request_id = image_load_request;
  intent.reason                = command.reason;
  intent.quality               = DefaultQualityForReason(command.reason);
  intent.priority              = DefaultPriorityForReason(command.reason);
  intent.frame_role            = FrameRoleForQuality(intent.quality);
  intent.geometry_overlay_only = geometry_overlay_active_.load(std::memory_order_acquire);
  intent.requested_width       = presentation_width_;
  intent.requested_height      = presentation_height_;
  intent.presentation_sink_id  = presentation_sink_id_;
  intent.cancellation          = std::make_shared<EditorRenderCancellationToken>();
  intent.present_frame         = command.reason != EditorRenderReason::PipelinePointSampleRequested;
  {
    std::scoped_lock lock(mutex_);
    if (comparison_a_ && comparison_b_) {
      // The open comparison renders its pair in place of the working document (#1326 step 3).
      auto frame                      = std::make_shared<EditorComparisonFrame>();
      frame->pair_id                  = comparison_pair_id_;
      frame->documents[0].snapshot    = comparison_a_;
      frame->documents[0].target      = presentation_sink_id_;
      frame->documents[0].view_region = command.view_region;
      frame->documents[1].snapshot    = comparison_b_;
      frame->documents[1].target      = comparison_sink_id_;
      frame->documents[1].view_region = command.comparison_view_region;
      intent.comparison_frame         = std::move(frame);
    }
  }
  {
    std::scoped_lock lock(probe_source_mutex_);
    // A comparison frame shows neither a Mask coverage nor a curve input histogram: both
    // describe the working document, which the pair does not show.
    if (probe_source_ && !intent.comparison_frame) {
      intent.mask_coverage_probe = probe_source_();
    }
    if (!intent.comparison_frame) {
      intent.curve_input_histogram = curve_input_histogram_;
      // The point is UV over the edit frame: a frame of the uncropped source (Geometry panel)
      // does not sample it.
      if (pipeline_point_sample_ != nullptr && !pipeline_point_sample_->Delivered() &&
          !intent.geometry_overlay_only) {
        intent.pipeline_point_sample = pipeline_point_sample_->Request();
      }
    }
    if (render_progress_receiver_) {
      intent.render_progress = [receiver = render_progress_receiver_,
                                image_load_request](const RenderProgress& progress) {
        receiver(image_load_request, progress);
      };
    }
  }
  FillRenderIntentDefaults(intent);
  return intent;
}

void EditorSessionRenderController::SetGeometryOverlayActive(bool active) {
  geometry_overlay_active_.store(active, std::memory_order_release);
}

void EditorSessionRenderController::SetMaskCoverageProbeSource(
    std::function<std::optional<MaskCoverageProbe>()> source) {
  std::scoped_lock lock(probe_source_mutex_);
  probe_source_ = std::move(source);
}

void EditorSessionRenderController::SetCurveInputHistogramRequest(
    std::optional<CurveInputHistogramRequest> request) {
  std::scoped_lock lock(probe_source_mutex_);
  curve_input_histogram_ = std::move(request);
}

auto EditorSessionRenderController::curve_input_histogram_request() const
    -> std::optional<CurveInputHistogramRequest> {
  std::scoped_lock lock(probe_source_mutex_);
  return curve_input_histogram_;
}

void EditorSessionRenderController::SetPipelinePointSampleRequest(
    std::shared_ptr<PipelinePointSampleDelivery> delivery) {
  std::scoped_lock lock(probe_source_mutex_);
  pipeline_point_sample_ = std::move(delivery);
}

auto EditorSessionRenderController::pipeline_point_sample_request() const
    -> std::optional<PipelinePointSampleRequest> {
  std::scoped_lock lock(probe_source_mutex_);
  if (pipeline_point_sample_ == nullptr || pipeline_point_sample_->Delivered()) {
    return std::nullopt;
  }
  return pipeline_point_sample_->Request();
}

PipelinePointSampleDelivery::PipelinePointSampleDelivery(
    PipelineSampleStage stage, NodeId grade_id, float u, float v,
    std::shared_ptr<IPipelinePointSampleSink> receiver)
    : stage_(stage), grade_id_(std::move(grade_id)), u_(u), v_(v), receiver_(std::move(receiver)) {}

void PipelinePointSampleDelivery::PublishPipelinePointSample(PipelinePointSample sample) {
  if (TakeDelivery()) {
    receiver_->PublishPipelinePointSample(std::move(sample));
  }
}

void PipelinePointSampleDelivery::PublishPipelinePointSampleFailure(
    PipelinePointSampleFailure failure) {
  if (TakeDelivery()) {
    receiver_->PublishPipelinePointSampleFailure(std::move(failure));
  }
}

auto PipelinePointSampleDelivery::Request() -> PipelinePointSampleRequest {
  return PipelinePointSampleRequest{stage_, grade_id_, u_, v_, shared_from_this()};
}

void EditorSessionRenderController::SetRenderProgressReceiver(RenderProgressReceiver receiver) {
  std::scoped_lock lock(probe_source_mutex_);
  render_progress_receiver_ = std::move(receiver);
}

auto EditorSessionRenderController::NotifyRenderProgress(
    ImageLoadRequestId image_load_request, const RenderProgress& progress,
    ImageLoadRequestId active_image_load_request) -> bool {
  if (!image_load_request.valid() || image_load_request != active_image_load_request) {
    return false;
  }
  std::scoped_lock lock(mutex_);
  if (render_progress_ == progress) {
    return false;
  }
  render_progress_ = progress;
  return true;
}

auto EditorSessionRenderController::render_progress() const -> std::optional<RenderProgress> {
  std::scoped_lock lock(mutex_);
  return render_progress_;
}

void EditorSessionRenderController::SetPresentationSuspended(
    bool suspended, const EditorSessionIdentity& identity, ImageLoadRequestId image_load_request,
    EditorSessionState state) {
  SetSuspension(&EditorSessionRenderController::presentation_suspended_, suspended, identity,
                image_load_request, state);
}

auto EditorSessionRenderController::presentation_suspended() const -> bool {
  std::scoped_lock lock(mutex_);
  return presentation_suspended_;
}

void EditorSessionRenderController::SetSuspendedForGpuRelease(
    bool suspended, const EditorSessionIdentity& identity, ImageLoadRequestId image_load_request,
    EditorSessionState state) {
  SetSuspension(&EditorSessionRenderController::suspended_for_gpu_release_, suspended, identity,
                image_load_request, state);
}

auto EditorSessionRenderController::suspended_for_gpu_release() const -> bool {
  std::scoped_lock lock(mutex_);
  return suspended_for_gpu_release_;
}

void EditorSessionRenderController::SetSuspension(bool EditorSessionRenderController::* reason,
                                                  bool                         suspended,
                                                  const EditorSessionIdentity& identity,
                                                  ImageLoadRequestId           image_load_request,
                                                  EditorSessionState           state) {
  {
    std::scoped_lock lock(mutex_);
    if (this->*reason == suspended) {
      return;
    }
    this->*reason = suspended;
    if (presentation_suspended_ || suspended_for_gpu_release_) {
      return;
    }
    suspended_refresh_routed_ = false;
  }
  RouteSuspendedRefresh(identity, image_load_request, state);
}

void EditorSessionRenderController::NoteSuspendedPresentation(
    const EditorRenderResult& render_result, const EditorSessionIdentity& identity,
    ImageLoadRequestId image_load_request, EditorSessionState state) {
  const bool first_frame = MatchesActiveFirstFrame(render_result, identity, image_load_request);
  bool       route_now   = false;
  {
    std::scoped_lock lock(mutex_);
    if (suspended_image_load_request_ != image_load_request) {
      suspended_first_frame_ = false;
      suspended_full_frame_  = false;
      suspended_detail_render_.reset();
      suspended_image_load_request_ = image_load_request;
    }
    if (first_frame) {
      suspended_first_frame_ = true;
    } else if (render_result.intent.frame_role == FrameRole::DetailPatch) {
      EditorRenderCommand command;
      command.reason           = EditorRenderReason::DetailRefresh;
      command.view_region      = render_result.intent.view_region;
      suspended_detail_render_ = PendingDetailRender{command, identity, image_load_request};
    } else {
      suspended_full_frame_ = true;
    }
    // The viewport came back (or the GPU release ended) before this refusal reached the
    // owner: the resume found nothing to refresh, so this result routes it.
    if (!presentation_suspended_ && !suspended_for_gpu_release_ && !suspended_refresh_routed_) {
      route_now = true;
    }
  }
  if (route_now) {
    RouteSuspendedRefresh(identity, image_load_request, state);
  }
}

void EditorSessionRenderController::RouteSuspendedRefresh(const EditorSessionIdentity& identity,
                                                          ImageLoadRequestId image_load_request,
                                                          EditorSessionState state) {
  if (state == EditorSessionState::Interactive) {
    RouteDetailRegions(identity, image_load_request, /*only_refused=*/true);
  }
  bool                               first_frame = false;
  bool                               full_frame  = false;
  std::optional<PendingDetailRender> detail;
  EditorRenderCommand                retry;
  {
    std::scoped_lock lock(mutex_);
    if (suspended_image_load_request_ != image_load_request) {
      // Refusals of an image that is no longer open: its own open renders it.
      suspended_first_frame_ = false;
      suspended_full_frame_  = false;
      suspended_detail_render_.reset();
      return;
    }
    first_frame = std::exchange(suspended_first_frame_, false);
    full_frame  = std::exchange(suspended_full_frame_, false);
    detail      = std::exchange(suspended_detail_render_, std::nullopt);
    if (!first_frame && !full_frame && !detail.has_value()) {
      return;
    }
    suspended_refresh_routed_ = true;
    retry.reason              = EditorRenderReason::Retry;
    retry.operation_id        = pending_operation_id_;
  }
  if (identity.element_id == 0 || identity.image_id == 0 || !image_load_request.valid()) {
    return;
  }

  if (first_frame) {
    // The image is still loading: route its first frame again. Its Ready
    // result enters Interactive and routes the QualityBase as usual.
    if (state == EditorSessionState::Loading) {
      (void)RouteInitialRender(retry, identity, image_load_request);
    }
    return;
  }
  if (state != EditorSessionState::Interactive) {
    return;
  }
  if (full_frame) {
    // Re-render the current state as a QualityBase; its Ready result routes
    // the refused detail patch (each detail refresh waits for a QualityBase). A
    // detail deferred after the refusal is newer and is kept instead.
    if (detail.has_value()) {
      std::scoped_lock lock(mutex_);
      if (!pending_detail_render_.has_value()) {
        pending_detail_render_ = std::move(detail);
      }
    }
    EditorRenderCommand refresh;
    refresh.reason = EditorRenderReason::SettledAdjustment;
    (void)RouteInitialRender(refresh, identity, image_load_request);
    return;
  }
  (void)RouteViewChange(detail->command, detail->identity, detail->image_load_request, state);
}

auto EditorSessionRenderController::RouteInitialRender(const EditorRenderCommand&   command,
                                                       const EditorSessionIdentity& identity,
                                                       ImageLoadRequestId           image_load_request)
    -> std::uint64_t {
  if (!PresentationTargetReady()) {
    std::scoped_lock lock(mutex_);
    pending_initial_reason_     = command.reason;
    pending_operation_id_       = command.operation_id;
    pending_session_identity_   = identity;
    pending_image_load_request_ = image_load_request;
    return 0;
  }
  if (!deps_.render) {
    return 0;
  }
  auto intent = MakeRenderIntent(command, identity, image_load_request);
  if (!intent) {
    return 0;
  }
  // Bind stable session render inputs at open/switch before first schedule.
  deps_.render->BindSessionRenderContext(image_load_request.value, identity.element_id,
                                         identity.image_id, presentation_sink_id_);
  deps_.render->SetActiveImageLoadRequest(image_load_request.value);
  const EditorRenderResult routed = deps_.render->Submit(*intent);
  if (routed.kind == EditorRenderResultKind::RequestAccepted) {
    if (intent->frame_role == FrameRole::QualityBase) {
      std::scoped_lock lock(mutex_);
      quality_base_routed_     = true;
      quality_base_ready_      = false;
      quality_base_request_id_ = routed.request_id;
    }
    if (command.reason == EditorRenderReason::InitialFrame ||
        command.reason == EditorRenderReason::ImageSwitch ||
        command.reason == EditorRenderReason::Retry) {
      std::scoped_lock lock(mutex_);
      first_frame_request_id_     = routed.request_id;
      first_frame_ready_          = false;
      quality_base_routed_        = false;
      quality_base_ready_         = false;
      quality_base_request_id_    = 0;
      pending_detail_render_.reset();
      first_frame_route_time_     = std::chrono::steady_clock::now();
      first_frame_time_ms_        = -1.0;
      pending_session_identity_   = identity;
      pending_image_load_request_ = image_load_request;
    }
    // The region targets show the same document: each gets one request after this one (#1489).
    RouteDetailRegions(identity, image_load_request, /*only_refused=*/false);
    std::scoped_lock lock(mutex_);
    pending_initial_reason_.reset();
    EditorRenderEvent event;
    event.kind         = EditorRenderEventKind::RenderRouted;
    event.operation_id = command.operation_id;
    event.request_id   = routed.request_id;
    event.state        = EditorSessionState::Loading;
    event.identity     = identity;
    event.reason       = command.reason;
    EmitEvent(std::move(event));
    return routed.request_id;
  }
  return 0;
}

auto EditorSessionRenderController::SubmitDetailRegion(const DetailRegionTarget& region_target,
                                                       const EditorSessionIdentity& identity,
                                                       ImageLoadRequestId image_load_request)
    -> EditorRenderResult {
  EditorRenderResult  rejected;
  rejected.kind = EditorRenderResultKind::Failed;
  EditorRenderCommand command;
  command.reason      = EditorRenderReason::DetailRefresh;
  command.view_region = region_target.region;
  auto intent         = MakeRenderIntent(command, identity, image_load_request);
  if (!intent || !deps_.render) {
    rejected.message = "The detail region has no open image to render";
    return rejected;
  }
  intent->region_target = region_target.target;
  intent->view_region   = region_target.region;
  if (region_target.region.target_width_ > 0 && region_target.region.target_height_ > 0) {
    intent->requested_width  = region_target.region.target_width_;
    intent->requested_height = region_target.region.target_height_;
  }
  // The target shows the working document alone. The comparison pair, the Mask coverage, the
  // curve input histogram, and the point sample belong to the editor target.
  intent->comparison_frame.reset();
  intent->mask_coverage_probe.reset();
  intent->curve_input_histogram.reset();
  intent->pipeline_point_sample.reset();
  return deps_.render->Submit(*intent);
}

void EditorSessionRenderController::RouteDetailRegions(const EditorSessionIdentity& identity,
                                                       ImageLoadRequestId image_load_request,
                                                       bool               only_refused) {
  std::vector<DetailRegionTarget> regions;
  {
    std::scoped_lock lock(mutex_);
    for (auto& region_target : detail_regions_) {
      if (only_refused && !region_target.refused) {
        continue;
      }
      region_target.refused = false;
      regions.push_back(region_target);
    }
  }
  std::vector<std::uint64_t> routed;
  for (const auto& region_target : regions) {
    const auto result = SubmitDetailRegion(region_target, identity, image_load_request);
    if (result.kind == EditorRenderResultKind::RequestAccepted) {
      routed.push_back(result.request_id);
    }
  }
  if (!only_refused) {
    std::scoped_lock lock(mutex_);
    routed_region_requests_ = std::move(routed);
  }
}

auto EditorSessionRenderController::TakeRoutedRegionRequests() -> std::vector<std::uint64_t> {
  std::scoped_lock lock(mutex_);
  return std::exchange(routed_region_requests_, {});
}

auto EditorSessionRenderController::ShowDetailRegion(PresentationSinkId           target,
                                                     const ViewportRenderRegion&  region,
                                                     const EditorSessionIdentity& identity,
                                                     ImageLoadRequestId image_load_request,
                                                     EditorSessionState state)
    -> EditorRenderEvent {
  EditorRenderEvent event;
  event.kind     = EditorRenderEventKind::RenderRejected;
  event.state    = state;
  event.identity = identity;
  event.reason   = EditorRenderReason::DetailRefresh;
  if (target == 0) {
    event.message = "A detail region requires a presentation target";
    return event;
  }
  if (identity.element_id == 0 || identity.image_id == 0 || !image_load_request.valid()) {
    event.message = "A detail region requires an open image";
    return event;
  }
  DetailRegionTarget region_target;
  region_target.target = target;
  region_target.region = region;
  {
    std::scoped_lock lock(mutex_);
    if (target == presentation_sink_id_) {
      event.message = "The editor target shows its region through a view change";
      return event;
    }
    const auto it = std::find_if(
        detail_regions_.begin(), detail_regions_.end(),
        [target](const DetailRegionTarget& known) { return known.target == target; });
    if (it == detail_regions_.end()) {
      detail_regions_.push_back(region_target);
    } else {
      *it = region_target;
    }
  }
  if (state != EditorSessionState::Interactive) {
    // The first frame of the photo is not shown yet: its document render routes the region.
    event.message = "The detail region waits for an interactive session";
    return event;
  }
  const auto routed = SubmitDetailRegion(region_target, identity, image_load_request);
  if (routed.kind == EditorRenderResultKind::RequestAccepted) {
    event.kind       = EditorRenderEventKind::RenderRouted;
    event.request_id = routed.request_id;
    event.message    = "Detail region render routed";
  } else {
    event.message = routed.message.empty() ? "Detail region render rejected" : routed.message;
  }
  return event;
}

void EditorSessionRenderController::CloseDetailRegion(PresentationSinkId target) {
  {
    std::scoped_lock lock(mutex_);
    std::erase_if(detail_regions_,
                  [target](const DetailRegionTarget& known) { return known.target == target; });
  }
  if (deps_.render) {
    deps_.render->CancelRegionTarget(target);
  }
}

auto EditorSessionRenderController::detail_region_error(PresentationSinkId target) const
    -> std::string {
  std::scoped_lock lock(mutex_);
  const auto       it = std::find_if(
      detail_regions_.begin(), detail_regions_.end(),
      [target](const DetailRegionTarget& known) { return known.target == target; });
  return it == detail_regions_.end() ? std::string() : it->error;
}

void EditorSessionRenderController::ReleaseRegionHold() {
  if (deps_.render) {
    deps_.render->ReleaseRegionHold();
  }
}

auto EditorSessionRenderController::detail_region_count() const -> std::size_t {
  std::scoped_lock lock(mutex_);
  return detail_regions_.size();
}

void EditorSessionRenderController::NoteDetailRegionResult(
    const EditorRenderResult& render_result, const EditorSessionIdentity& identity,
    EditorSessionState state) {
  bool error_changed = false;
  {
    std::scoped_lock lock(mutex_);
    const auto       target = render_result.intent.region_target;
    const auto       it     = std::find_if(
        detail_regions_.begin(), detail_regions_.end(),
        [target](const DetailRegionTarget& known) { return known.target == target; });
    if (it == detail_regions_.end()) {
      return;
    }
    const std::string previous_error = it->error;
    switch (render_result.kind) {
      case EditorRenderResultKind::FrameReady:
        it->error.clear();
        it->refused = false;
        break;
      case EditorRenderResultKind::Failed:
        it->error = render_result.message.empty() ? "Render failed" : render_result.message;
        break;
      case EditorRenderResultKind::PresentationSuspended:
        it->refused = true;
        break;
      default:
        break;
    }
    error_changed = it->error != previous_error;
  }
  if (error_changed) {
    // The owner of the target reads detail_region_error() at the notification.
    EditorRenderEvent event;
    event.kind     = EditorRenderEventKind::DetailRegionErrorChanged;
    event.state    = state;
    event.identity = identity;
    EmitEvent(std::move(event));
  }
}

auto EditorSessionRenderController::RouteViewChange(const EditorRenderCommand&   command,
                                                    const EditorSessionIdentity& identity,
                                                    ImageLoadRequestId           image_load_request,
                                                    EditorSessionState           state)
    -> EditorRenderEvent {
  EditorRenderEvent event;
  const bool        detail_from_visible_loading_frame =
      command.reason == EditorRenderReason::DetailRefresh && state == EditorSessionState::Loading &&
      image_acquired_ && first_frame_ready_;
  if (state != EditorSessionState::Interactive && !detail_from_visible_loading_frame) {
    event.kind    = EditorRenderEventKind::RenderRejected;
    event.message = "View change requires an interactive session";
    return event;
  }
  if (identity.element_id == 0 || identity.image_id == 0 || !image_load_request.valid()) {
    event.kind    = EditorRenderEventKind::RenderRejected;
    event.message = "View change requires an open image";
    return event;
  }

  // A detail patch is a refinement of the current QualityBase. Never enqueue
  // it ahead of that base: doing so both wastes pipeline work and can produce a
  // patch whose content generation has no matching full-frame layer. Keep only
  // the newest stable viewport request and submit it when QualityBase is ready.
  if (command.reason == EditorRenderReason::DetailRefresh) {
    std::scoped_lock lock(mutex_);
    if (!quality_base_ready_) {
      pending_detail_render_ = PendingDetailRender{command, identity, image_load_request};
      event.kind              = EditorRenderEventKind::RenderReused;
      event.state             = state;
      event.identity          = identity;
      event.operation_id      = command.operation_id;
      event.reason            = command.reason;
      event.message           = "Detail refresh deferred until QualityBase is ready";
      return event;
    }
  }

  if (deps_.render) {
    deps_.render->SetActiveImageLoadRequest(image_load_request.value);
  }

  auto intent_opt = MakeRenderIntent(command, identity, image_load_request);
  if (!intent_opt) {
    event.kind    = EditorRenderEventKind::RenderRejected;
    event.message = "View change render intent could not be built";
    return event;
  }
  intent_opt->view_region = command.view_region;

  EditorRenderResult routed;
  if (deps_.render) {
    routed = deps_.render->Submit(*intent_opt);
  } else {
    routed.kind    = EditorRenderResultKind::Failed;
    routed.message = "Render submit port unavailable";
  }

  event.state        = state;
  event.identity     = identity;
  event.operation_id = command.operation_id;
  event.reason       = command.reason;
  switch (routed.kind) {
    case EditorRenderResultKind::RequestAccepted:
      event.kind       = EditorRenderEventKind::RenderRouted;
      event.request_id = routed.request_id;
      event.message    = "View change render routed";
      break;
    case EditorRenderResultKind::Reused:
      event.kind    = EditorRenderEventKind::RenderReused;
      event.message = "View change reused current frame";
      break;
    default:
      event.kind    = EditorRenderEventKind::RenderRejected;
      event.message = routed.message.empty() ? "View change render rejected" : routed.message;
      break;
  }
  return event;
}

void EditorSessionRenderController::NotifyRenderResult(
    const EditorRenderResult& render_result, const EditorSessionIdentity& identity,
    ImageLoadRequestId image_load_request, EditorSessionState state) {
  if (render_result.intent.image_load_request_id.valid() &&
      render_result.intent.image_load_request_id != image_load_request) {
    return;
  }
  if (render_result.intent.image_id != 0 && render_result.intent.image_id != identity.image_id) {
    return;
  }
  if (render_result.intent.element_id != 0 &&
      render_result.intent.element_id != identity.element_id) {
    return;
  }

  if (render_result.intent.region_target != 0) {
    // A frame of a region target (#1489) changes neither the first frame, the QualityBase, the
    // errors, nor the suspended frames of the editor target.
    NoteDetailRegionResult(render_result, identity, state);
    NotifyBusyIfChanged(render_result.intent.operation_id, identity, state);
    return;
  }

  // The render of the photo ended: its steps end with it (DN14). The renders run one at a
  // time, and the result of a render reaches the owner before the progress of the next one.
  switch (render_result.kind) {
    case EditorRenderResultKind::FrameReady:
    case EditorRenderResultKind::Failed:
    case EditorRenderResultKind::Cancelled:
    case EditorRenderResultKind::PresentationSuspended: {
      std::scoped_lock lock(mutex_);
      render_progress_.reset();
      break;
    }
    default:
      break;
  }

  if (render_result.kind == EditorRenderResultKind::PresentationSuspended) {
    NoteSuspendedPresentation(render_result, identity, image_load_request, state);
    NotifyBusyIfChanged(render_result.intent.operation_id, identity, state);
    return;
  }

  if (render_result.kind == EditorRenderResultKind::Failed) {
    // A model error of AI Denoise (DN7) is shown on the photo with the control that turns the
    // noise reduction off, so a first frame that fails with it still opens the photo.
    auto       denoise_error  = ParseAiDenoiseRenderError(render_result.message);
    const bool denoise_failed = denoise_error.has_value();
    if (denoise_failed) {
      SetAiDenoiseError(std::move(denoise_error), identity, state);
    }
    // The record of the error (#1299); the controller selects the display position from its
    // scope. A text that no conversion knows stops the photo only when it is the first frame:
    // a later frame that fails so (an admission rejection, a stale request, a detail patch)
    // leaves the frame on screen, as before.
    const bool first_frame = state == EditorSessionState::Loading &&
                             MatchesActiveFirstFrame(render_result, identity, image_load_request);
    auto record = ErrorRecordFromMessage(
        render_result.message.empty() ? "Render failed" : render_result.message, ErrorScope::Photo);
    if (first_frame || record.category != ErrorCategory::Unclassified) {
      SetRenderError(std::move(record), identity, state);
    }
    if (first_frame) {
      if (denoise_failed) {
        CompleteFirstFrame();
        return;
      }
      EditorRenderEvent event;
      event.kind         = EditorRenderEventKind::RenderFailed;
      event.operation_id = render_result.intent.operation_id;
      event.state        = state;
      event.identity     = identity;
      event.message      = render_result.message.empty() ? "Render failed" : render_result.message;
      EmitEvent(std::move(event));
    }
    return;
  }

  if (render_result.kind == EditorRenderResultKind::FrameReady) {
    SetAiDenoiseError(std::nullopt, identity, state);
    SetRenderError(std::nullopt, identity, state);
  }

  if (MatchesActiveFirstFrame(render_result, identity, image_load_request)) {
    if (render_result.kind == EditorRenderResultKind::FrameReady) {
      CompleteFirstFrame();
    }
    return;
  }

  std::optional<PendingDetailRender> pending_detail;
  {
    std::scoped_lock lock(mutex_);
    const bool matches_quality_base =
        quality_base_request_id_ != 0 &&
        render_result.request_id == quality_base_request_id_ &&
        render_result.intent.frame_role == FrameRole::QualityBase &&
        identity.element_id == pending_session_identity_.element_id &&
        identity.image_id == pending_session_identity_.image_id &&
        image_load_request == pending_image_load_request_;
    if (matches_quality_base && render_result.kind == EditorRenderResultKind::FrameReady) {
      quality_base_ready_ = true;
      pending_detail      = std::move(pending_detail_render_);
      pending_detail_render_.reset();
    }
  }
  if (pending_detail.has_value()) {
    (void)RouteViewChange(pending_detail->command, pending_detail->identity,
                          pending_detail->image_load_request, state);
  }

  NotifyBusyIfChanged(render_result.intent.operation_id, identity, state);
}

void EditorSessionRenderController::NotifyBusyIfChanged(std::uint64_t                operation_id,
                                                        const EditorSessionIdentity& identity,
                                                        EditorSessionState           state) {
  const bool busy          = CoordinatorBusy();
  bool       should_notify = false;
  {
    std::scoped_lock lock(mutex_);
    if (busy != last_notified_render_busy_) {
      last_notified_render_busy_ = busy;
      should_notify              = true;
    }
  }
  if (should_notify) {
    EditorRenderEvent event;
    event.kind         = EditorRenderEventKind::BusyChanged;
    event.operation_id = operation_id;
    event.state        = state;
    event.identity     = identity;
    EmitEvent(std::move(event));
  }
}

auto EditorSessionRenderController::PresentationTargetReady() const -> bool {
  std::scoped_lock lock(mutex_);
  return presentation_sink_id_ != 0 && presentation_width_ > 0 && presentation_height_ > 0;
}

auto EditorSessionRenderController::first_frame_request_id() const -> std::uint64_t {
  std::scoped_lock lock(mutex_);
  return first_frame_request_id_;
}

auto EditorSessionRenderController::first_frame_time_ms() const -> double {
  std::scoped_lock lock(mutex_);
  return first_frame_time_ms_;
}

auto EditorSessionRenderController::render_busy() const -> bool { return CoordinatorBusy(); }

auto EditorSessionRenderController::render_diagnostics() const
    -> EditorRenderCoordinatorDiagnostics {
  if (!deps_.render) {
    return {};
  }
  return deps_.render->diagnostics();
}

auto EditorSessionRenderController::presentation_sink_id() const -> PresentationSinkId {
  std::scoped_lock lock(mutex_);
  return presentation_sink_id_;
}

void EditorSessionRenderController::SetComparisonPresentationSinkId(PresentationSinkId sink_id) {
  std::scoped_lock lock(mutex_);
  comparison_sink_id_ = sink_id;
}

auto EditorSessionRenderController::comparison_presentation_sink_id() const -> PresentationSinkId {
  std::scoped_lock lock(mutex_);
  return comparison_sink_id_;
}

void EditorSessionRenderController::SetComparisonDocuments(
    std::uint64_t pair_id, std::shared_ptr<const PipelineGraphSnapshot> a,
    std::shared_ptr<const PipelineGraphSnapshot> b) {
  std::scoped_lock lock(mutex_);
  comparison_pair_id_ = pair_id;
  comparison_a_       = std::move(a);
  comparison_b_       = std::move(b);
}

void EditorSessionRenderController::ClearComparisonDocuments() {
  std::scoped_lock lock(mutex_);
  comparison_pair_id_ = 0;
  comparison_a_.reset();
  comparison_b_.reset();
}

void EditorSessionRenderController::ResetForNewImage() {
  // Drop prior image render inputs before the new open/switch binds a context.
  if (deps_.render) {
    deps_.render->ClearSessionRenderContext();
  }
  {
    // The point of a pending sample is a point of the previous photograph: no render samples it.
    std::scoped_lock probe_lock(probe_source_mutex_);
    pipeline_point_sample_.reset();
  }
  std::scoped_lock lock(mutex_);
  first_frame_request_id_  = 0;
  quality_base_request_id_ = 0;
  image_acquired_          = false;
  first_frame_ready_       = false;
  quality_base_routed_     = false;
  quality_base_ready_      = false;
  pending_detail_render_.reset();
  // A region is a region of the previous photograph: its target requests one of the new photo.
  detail_regions_.clear();
  pending_initial_reason_.reset();
  suspended_image_load_request_ = {};
  suspended_first_frame_        = false;
  suspended_full_frame_         = false;
  suspended_detail_render_.reset();
  pending_operation_id_       = 0;
  pending_session_identity_   = {};
  pending_image_load_request_ = {};
  first_frame_route_time_.reset();
  first_frame_time_ms_ = -1.0;
  // The error belongs to the photo; the session publishes the new image with its state change.
  ai_denoise_error_.reset();
  render_error_.reset();
  render_progress_.reset();
}

void EditorSessionRenderController::MarkImageAcquired() {
  std::scoped_lock lock(mutex_);
  image_acquired_ = true;
}

void EditorSessionRenderController::CancelSession(ImageLoadRequestId image_load_request) {
  if (deps_.render && image_load_request.valid()) {
    deps_.render->CancelSession(image_load_request.value);
  }
}

void EditorSessionRenderController::CancelSession(
    ImageLoadRequestId image_load_request,
    std::function<void(ImageLoadRequestId)> on_idle) {
  if (!image_load_request.valid()) {
    if (on_idle) {
      on_idle(image_load_request);
    }
    return;
  }
  if (!deps_.render) {
    if (on_idle) {
      on_idle(image_load_request);
    }
    return;
  }
  deps_.render->CancelSession(
      image_load_request.value,
      [on_idle = std::move(on_idle)](std::uint64_t request) {
        if (on_idle) {
          on_idle(ImageLoadRequestId{request});
        }
      });
}

void EditorSessionRenderController::CompleteFirstFrame() {
  EditorSessionIdentity first_frame_identity;
  {
    std::scoped_lock lock(mutex_);
    if (first_frame_ready_) {
      return;
    }
    first_frame_ready_ = true;
    if (first_frame_route_time_.has_value()) {
      const auto elapsed   = std::chrono::steady_clock::now() - *first_frame_route_time_;
      first_frame_time_ms_ = std::chrono::duration<double, std::milli>(elapsed).count();
    }
    first_frame_identity = pending_session_identity_;
  }
  TryEnterInteractiveFromFirstFrame(first_frame_identity);
}

void EditorSessionRenderController::SetAiDenoiseError(std::optional<AiDenoiseRenderError> error,
                                                      const EditorSessionIdentity&        identity,
                                                      EditorSessionState                  state) {
  {
    std::scoped_lock lock(mutex_);
    if (ai_denoise_error_ == error) {
      return;
    }
    ai_denoise_error_ = std::move(error);
  }
  EditorRenderEvent event;
  event.kind     = EditorRenderEventKind::AiDenoiseErrorChanged;
  event.state    = state;
  event.identity = identity;
  EmitEvent(std::move(event));
}

auto EditorSessionRenderController::ai_denoise_error() const
    -> std::optional<AiDenoiseRenderError> {
  std::scoped_lock lock(mutex_);
  return ai_denoise_error_;
}

void EditorSessionRenderController::SetRenderError(std::optional<ErrorRecord>   error,
                                                   const EditorSessionIdentity& identity,
                                                   EditorSessionState           state) {
  {
    std::scoped_lock lock(mutex_);
    if (render_error_ == error) {
      return;
    }
    render_error_ = std::move(error);
  }
  EditorRenderEvent event;
  event.kind     = EditorRenderEventKind::RenderErrorChanged;
  event.state    = state;
  event.identity = identity;
  EmitEvent(std::move(event));
}

auto EditorSessionRenderController::render_error() const -> std::optional<ErrorRecord> {
  std::scoped_lock lock(mutex_);
  return render_error_;
}

void EditorSessionRenderController::TryEnterInteractiveFromFirstFrame(
    const EditorSessionIdentity& identity) {
  bool ready = false;
  ImageLoadRequestId load_request;
  {
    std::scoped_lock lock(mutex_);
    if (!image_acquired_ || !first_frame_ready_) {
      return;
    }
    ready         = true;
    load_request  = pending_image_load_request_;
  }
  if (!ready) {
    return;
  }
  EditorRenderEvent event;
  event.kind               = EditorRenderEventKind::FirstFrameReady;
  event.operation_id       = pending_operation_id_;
  event.state              = EditorSessionState::Interactive;
  event.identity           = identity;
  event.message            = "First frame ready";
  EmitEvent(std::move(event));

  {
    std::scoped_lock lock(mutex_);
    if (quality_base_routed_) {
      return;
    }
  }
  EditorRenderCommand qb_command;
  qb_command.operation_id = pending_operation_id_;
  qb_command.reason       = EditorRenderReason::SettledAdjustment;
  auto intent             = MakeRenderIntent(qb_command, identity, load_request);
  if (intent && deps_.render && PresentationTargetReady()) {
    intent->quality    = EditorRenderQuality::Quality;
    intent->frame_role = FrameRole::QualityBase;
    intent->priority   = EditorRenderPriority::Normal;
    FillRenderIntentDefaults(*intent);
    deps_.render->SetActiveImageLoadRequest(load_request.value);
    const auto qb_routed = deps_.render->Submit(*intent);
    if (qb_routed.kind == EditorRenderResultKind::RequestAccepted) {
      std::scoped_lock lock(mutex_);
      quality_base_routed_     = true;
      quality_base_ready_      = false;
      quality_base_request_id_ = qb_routed.request_id;
    }
  }
}

auto EditorSessionRenderController::MatchesActiveFirstFrame(
    const EditorRenderResult& render_result, const EditorSessionIdentity& identity,
    ImageLoadRequestId image_load_request) const -> bool {
  std::scoped_lock lock(mutex_);
  if (first_frame_request_id_ == 0 || render_result.request_id != first_frame_request_id_ ||
      identity.element_id != pending_session_identity_.element_id ||
      identity.image_id != pending_session_identity_.image_id ||
      image_load_request != pending_image_load_request_) {
    return false;
  }
  const auto& intent = render_result.intent;
  return intent.element_id == pending_session_identity_.element_id &&
         intent.image_id == pending_session_identity_.image_id &&
         intent.image_load_request_id == pending_image_load_request_;
}

void EditorSessionRenderController::RoutePendingInitialRender(
    const EditorRenderCommand& command, const EditorSessionIdentity& identity,
    ImageLoadRequestId image_load_request) {
  if (!PresentationTargetReady()) {
    return;
  }
  if (identity.element_id == 0 || identity.image_id == 0 || !image_load_request.valid()) {
    return;
  }
  if (RouteInitialRender(command, identity, image_load_request) == 0) {
    EditorRenderEvent event;
    event.kind         = EditorRenderEventKind::RenderFailed;
    event.operation_id = command.operation_id;
    event.state        = EditorSessionState::Loading;
    event.identity     = identity;
    event.message      = "First frame could not be scheduled";
    EmitEvent(std::move(event));
  }
}

auto EditorSessionRenderController::CoordinatorBusy() const -> bool {
  if (!deps_.render) {
    return false;
  }
  const auto diag = deps_.render->diagnostics();
  return diag.has_inflight || diag.pending_count > 0;
}

void EditorSessionRenderController::EmitEvent(EditorRenderEvent event) {
  if (deps_.on_event) {
    deps_.on_event(event);
  }
}

}  // namespace alcedo

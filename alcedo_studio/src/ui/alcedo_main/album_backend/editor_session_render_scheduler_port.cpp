//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/editor_session_render_scheduler_port.hpp"

#include <QCoreApplication>
#include <QEventLoop>
#include <QString>
#include <QThread>
#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>

#include "app/editor_image_render_port.hpp"
#include "app/pipeline_service.hpp"
#include "edit/frame_presentation_types.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/executor_role.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "image/image.hpp"
#include "image/image_buffer.hpp"
#include "io/image/image_loader.hpp"
#include "renderer/pipeline_task.hpp"
#include "ui/alcedo_main/album_backend/editor_session_mask_asset_port.hpp"
#include "ui/alcedo_main/editor_support/controllers/image_controller.hpp"
#include "ui/edit_viewer/frame_sink.hpp"
#include "utils/diagnostics/app_logging.hpp"

namespace alcedo::ui {
using alcedo::diag::editorPresentLog;

namespace {

auto RenderTypeForIntent(const alcedo::EditorRenderIntent& intent) -> alcedo::RenderType {
  switch (intent.quality) {
    case alcedo::EditorRenderQuality::Detail:
      return alcedo::RenderType::DETAIL_ROI_PREVIEW;
    case alcedo::EditorRenderQuality::Quality:
      return alcedo::RenderType::QUALITY_BASE_PREVIEW;
    case alcedo::EditorRenderQuality::Interactive:
      return alcedo::RenderType::FAST_PREVIEW;
  }
  return alcedo::RenderType::FAST_PREVIEW;
}

auto FrameRoleToPreviewMetadata(const alcedo::EditorRenderIntent& intent)
    -> alcedo::FramePreviewMetadata {
  alcedo::FramePreviewMetadata meta;
  meta.frame_role              = intent.frame_role;
  meta.detail_serial           = 0;
  meta.image_identity          = static_cast<std::uint64_t>(intent.image_id);
  meta.session_epoch           = intent.image_load_request_id.value;
  meta.scope_update_allowed    = alcedo::ScopeUpdateAllowedForReason(intent.reason);
  meta.scope_refresh_requested = intent.reason == alcedo::EditorRenderReason::ScopeRefresh;
  return meta;
}

void TraceDetailRequest(const char* stage, const alcedo::EditorRenderRequest& request,
                        const char* outcome = "", long long elapsed_ms = -1) {
  if (request.intent.frame_role != alcedo::FrameRole::DetailPatch) {
    return;
  }
  if (!editorPresentLog().isDebugEnabled()) {
    return;
  }
  QString msg =
      QStringLiteral("[ROI_TRACE][%1] request=%2 image=%3 session_epoch=%4 requested=%5x%6")
          .arg(QLatin1String(stage))
          .arg(request.request_id)
          .arg(request.intent.image_id)
          .arg(request.intent.image_load_request_id.value)
          .arg(request.intent.requested_width)
          .arg(request.intent.requested_height);
  if (request.intent.view_region) {
    const auto& roi = *request.intent.view_region;
    msg += QStringLiteral(" region_px=%1,%2 scale=%3,%4 reference=%5x%6 target=%7x%8")
               .arg(roi.x_)
               .arg(roi.y_)
               .arg(roi.scale_x_)
               .arg(roi.scale_y_)
               .arg(roi.reference_width_)
               .arg(roi.reference_height_)
               .arg(roi.target_width_)
               .arg(roi.target_height_);
  } else {
    msg += QStringLiteral(" region=none");
  }
  if (outcome && *outcome) {
    msg += QStringLiteral(" outcome=%1").arg(QLatin1String(outcome));
  }
  if (elapsed_ms >= 0) {
    msg += QStringLiteral(" elapsed_ms=%1").arg(elapsed_ms);
  }
  qCDebug(editorPresentLog).noquote() << msg;
}

}  // namespace

auto MakeEditorRenderDesc(const alcedo::EditorRenderRequest& request) -> alcedo::RenderDesc {
  const auto&        intent = request.intent;
  alcedo::RenderDesc desc;
  desc.render_type_         = RenderTypeForIntent(intent);
  desc.use_viewport_region_ = intent.quality == alcedo::EditorRenderQuality::Detail ||
                              intent.reason == alcedo::EditorRenderReason::ScopeRefresh;
  desc.viewport_region_                        = intent.view_region;
  desc.frame_metadata_                         = FrameRoleToPreviewMetadata(intent);
  desc.frame_metadata_.presentation_request_id = request.request_id;
  desc.document_geometry_ = intent.geometry_overlay_only
                                ? alcedo::DocumentGeometryUse::RotatedUncroppedSource
                                : alcedo::DocumentGeometryUse::ApplyCropAndRotation;
  // PipelineTask::MakeApplyRequest keeps both only for a render of the whole frame.
  desc.curve_input_histogram_                  = intent.curve_input_histogram;
  desc.pipeline_point_sample_                  = intent.pipeline_point_sample;
  desc.present_frame_                          = intent.present_frame;
  return desc;
}

EditorSessionRenderSchedulerPort::EditorSessionRenderSchedulerPort(
    std::shared_ptr<alcedo::PipelineScheduler> pipeline_scheduler)
    : pipeline_scheduler_(std::move(pipeline_scheduler)) {}

EditorSessionRenderSchedulerPort::~EditorSessionRenderSchedulerPort() { Shutdown(); }

void EditorSessionRenderSchedulerPort::Shutdown() {
  std::shared_ptr<alcedo::EditorRenderCancellationToken> running_cancellation;
  {
    std::scoped_lock lock(mutex_);
    shutting_down_ = true;
    if (running_job_) {
      running_job_->cancelled = true;
      running_cancellation    = running_job_->request.intent.cancellation;
    }
    for (auto& image_job : image_jobs_) {
      // A document that has not started is skipped; a running one finishes and is dropped.
      image_job.cancelled = true;
    }
    presentation_registry_ = {};
  }
  if (running_cancellation) {
    running_cancellation->Cancel();
  }

  // Drain in-flight pool work before tearing down this port: its completion calls back into this
  // object. The in-flight frame may wait for the scene graph to hand over a present slot, which
  // needs the GUI thread, so a GUI-thread caller keeps delivering events while it waits.
  const auto drained = [this] {
    return !running_job_.has_value() && image_jobs_.empty() && !mask_coverage_job_ &&
           pending_mask_coverage_clears_ == 0;
  };
  for (;;) {
    {
      std::unique_lock lock(mutex_);
      if (drained()) {
        return;
      }
      jobs_changed_.wait_for(lock, std::chrono::milliseconds(16), drained);
      if (drained()) {
        return;
      }
    }
    if (QCoreApplication::instance() != nullptr &&
        QThread::currentThread() == QCoreApplication::instance()->thread()) {
      QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 16);
    }
  }
}

void EditorSessionRenderSchedulerPort::SetPresentationRegistry(
    std::shared_ptr<PresentationRegistry> registry) {
  std::scoped_lock lock(mutex_);
  presentation_registry_ = std::move(registry);
}

void EditorSessionRenderSchedulerPort::SetPipelinePort(
    std::shared_ptr<EditorSessionPipelinePort> pipeline_port) {
  std::scoped_lock lock(mutex_);
  pipeline_port_ = std::move(pipeline_port);
}

void EditorSessionRenderSchedulerPort::SetServices(EditorSessionSchedulerServices services) {
  std::scoped_lock lock(mutex_);
  services_ = std::move(services);
}

void EditorSessionRenderSchedulerPort::BindSessionContext(
    std::uint64_t epoch, sl_element_id_t element_id, image_id_t image_id,
    alcedo::PresentationSinkId presentation_sink_id) {
  std::scoped_lock lock(mutex_);
  // Same open image: keep Image / ImageBuffer. RouteInitialRender
  // (undo, head-move, quality re-route) rebinds with the same element/image and
  // must not force another full-file LoadImageInputBuffer or drop the payload.
  // Only a true image identity change replaces the whole context.
  if (session_context_ && session_context_->element_id == element_id &&
      session_context_->image_id == image_id) {
    session_context_->epoch                = epoch;
    session_context_->presentation_sink_id = presentation_sink_id;
    return;
  }
  EditorRenderSessionContext context;
  context.epoch                = epoch;
  context.element_id           = element_id;
  context.image_id             = image_id;
  context.presentation_sink_id = presentation_sink_id;
  session_context_             = std::move(context);
}

void EditorSessionRenderSchedulerPort::ClearSessionContext() {
  std::shared_ptr<alcedo::PipelineExecutor> executor;
  {
    std::scoped_lock lock(mutex_);
    session_context_.reset();
    executor = executor_;
  }
  if (!executor) {
    return;
  }
  // Every use of the executor runs on the single worker, which gives this work exclusive access
  // after the in-flight frame: the release never waits and never races a render. The editor
  // close also ends the AI Denoise model session (integration plan, 2.3).
  EnsurePipelineScheduler()->ScheduleWork([executor] {
    executor->ReleaseBinding();
    executor->ReleaseAiDenoiseSession();
  });
}

auto EditorSessionRenderSchedulerPort::AcquireGpuResourceRelease(
    EditorGpuReleaseHolder holder, EditorGpuResourceReleaseCompletion on_released) -> bool {
  std::shared_ptr<alcedo::PipelineExecutor> executor;
  bool                                      first = false;
  {
    std::scoped_lock lock(mutex_);
    first = GpuReleasedMessageLocked().empty();
    gpu_release_holders_[static_cast<std::size_t>(holder)] = true;
    executor                                               = executor_;
  }
  // The single worker runs this after the frame or job in flight; every later one reads the
  // holders on the worker and renders nothing.
  EnsurePipelineScheduler()->ScheduleWork(
      [executor = std::move(executor), on_released = std::move(on_released),
       holder_name = QString::fromUtf8(EditorGpuReleaseHolderName(holder))] {
        EditorGpuResourceRelease release;
        try {
          if (executor) {
            release.device_bytes_before = executor->DeviceResourceBytes();
            executor->ReleaseBinding();
            // DirectML uses the GPU memory of the editor resources too (integration plan, 2.3).
            executor->ReleaseAiDenoiseSession();
            release.device_bytes_after = executor->DeviceResourceBytes();
          }
          release.success = true;
        } catch (const std::exception& ex) {
          release.error = ex.what();
        } catch (...) {
          release.error = "Releasing the editor GPU resources failed";
        }
        if (release.success) {
          qCInfo(editorPresentLog).noquote()
              << QStringLiteral("editor GPU resources released for %1: %2 -> %3 bytes")
                     .arg(holder_name)
                     .arg(release.device_bytes_before)
                     .arg(release.device_bytes_after);
        } else {
          qCWarning(editorPresentLog).noquote()
              << QStringLiteral("editor GPU resource release for %1 failed: %2")
                     .arg(holder_name, QString::fromStdString(release.error));
        }
        if (on_released) {
          on_released(std::move(release));
        }
      });
  return first;
}

auto EditorSessionRenderSchedulerPort::EndGpuResourceRelease(EditorGpuReleaseHolder holder)
    -> bool {
  bool                                      last = false;
  std::shared_ptr<alcedo::PipelineExecutor> executor;
  {
    std::scoped_lock lock(mutex_);
    if (!std::exchange(gpu_release_holders_[static_cast<std::size_t>(holder)], false)) {
      return false;
    }
    last     = GpuReleasedMessageLocked().empty();
    executor = executor_;
  }
  // The work of the holder (an export) ran its own model runs; their session ends with it.
  if (executor) {
    EnsurePipelineScheduler()->ScheduleWork([executor] { executor->ReleaseAiDenoiseSession(); });
  }
  qCInfo(editorPresentLog).noquote()
      << QStringLiteral("editor GPU resource release for %1 ended; %2")
             .arg(QString::fromUtf8(EditorGpuReleaseHolderName(holder)),
                  last ? QStringLiteral("the editor renders again")
                       : QStringLiteral("another holder keeps it released"));
  return last;
}

auto EditorSessionRenderSchedulerPort::gpu_resources_released() const -> bool {
  return !GpuReleasedMessage().empty();
}

auto EditorSessionRenderSchedulerPort::GpuReleasedMessageLocked() const -> std::string {
  std::string holders;
  for (std::size_t index = 0; index < gpu_release_holders_.size(); ++index) {
    if (!gpu_release_holders_[index]) {
      continue;
    }
    if (!holders.empty()) {
      holders += " and ";
    }
    holders += EditorGpuReleaseHolderName(static_cast<EditorGpuReleaseHolder>(index));
  }
  if (holders.empty()) {
    return {};
  }
  return "the editor GPU resources are released for " + holders +
         "; the editor renders again when the release ends";
}

auto EditorSessionRenderSchedulerPort::GpuReleasedMessage() const -> std::string {
  std::scoped_lock lock(mutex_);
  return GpuReleasedMessageLocked();
}

void EditorSessionRenderSchedulerPort::InstallSessionContext(EditorRenderSessionContext context) {
  std::scoped_lock lock(mutex_);
  session_context_ = std::move(context);
}

auto EditorSessionRenderSchedulerPort::session_context() const
    -> std::optional<EditorRenderSessionContext> {
  std::scoped_lock lock(mutex_);
  return session_context_;
}

auto EditorSessionRenderSchedulerPort::context_payload_load_count() const -> std::uint64_t {
  std::scoped_lock lock(mutex_);
  return context_payload_load_count_;
}

auto EditorSessionRenderSchedulerPort::sink_resolve_count() const -> std::uint64_t {
  std::scoped_lock lock(mutex_);
  return sink_resolve_count_;
}

auto EditorSessionRenderSchedulerPort::ContextMatches(const EditorRenderSessionContext& context,
                                                      std::uint64_t                     epoch,
                                                      sl_element_id_t                   element_id,
                                                      image_id_t image_id) -> bool {
  return context.epoch == epoch && context.element_id == element_id && context.image_id == image_id;
}

auto EditorSessionRenderSchedulerPort::ContextMatchesRequest(
    const EditorRenderSessionContext& context, const alcedo::EditorRenderRequest& request) const
    -> bool {
  return ContextMatches(context, request.intent.image_load_request_id.value,
                        request.intent.element_id, request.intent.image_id);
}

auto EditorSessionRenderSchedulerPort::ContextPayloadReady(
    const EditorRenderSessionContext& context) const -> bool {
  return context.image && !context.image->image_path_.empty() && context.input;
}

auto EditorSessionRenderSchedulerPort::Schedule(
    const alcedo::EditorRenderRequest&       request,
    alcedo::EditorPipelineScheduleCompletion on_complete) -> std::uint64_t {
  if (!CanProduceFrame(request)) {
    TraceDetailRequest("scheduler-reject", request, "no-frame-source");
    return 0;
  }
  Job job;
  {
    std::scoped_lock lock(mutex_);
    // Coordinator is single-flight; reject a second job instead of queueing.
    if (shutting_down_ || running_job_) {
      TraceDetailRequest("scheduler-reject", request, "busy-or-shutdown");
      return 0;
    }
    job.job_id      = ++next_job_id_;
    job.request     = request;
    job.on_complete = std::move(on_complete);
    running_job_    = job;
    scheduled_.push_back(request);
  }
  TraceDetailRequest("scheduler-queued", request);
  const std::uint64_t job_id = job.job_id;
  DispatchJob(std::move(job));
  return job_id;
}

auto EditorSessionRenderSchedulerPort::CanProduceFrame(
    const alcedo::EditorRenderRequest& request) const -> bool {
  bool has_matching_context = false;
  bool payload_ready        = false;
  bool has_image_pool       = false;
  {
    std::scoped_lock lock(mutex_);
    if (session_context_ && ContextMatchesRequest(*session_context_, request)) {
      has_matching_context = true;
      payload_ready        = ContextPayloadReady(*session_context_);
    }
    has_image_pool = static_cast<bool>(services_.image_pool);
  }
  // Bound context with payload: no pool probe on the hot path.
  if (has_matching_context && payload_ready) {
    return true;
  }
  // Identity bound or services available: allow Schedule; EnsureContext loads once.
  if (has_matching_context || has_image_pool) {
    return request.intent.image_id != 0 && request.intent.element_id != 0;
  }
  return false;
}

auto EditorSessionRenderSchedulerPort::EnsureContextForRequest(
    const alcedo::EditorRenderRequest& request, std::string* error)
    -> std::optional<EditorRenderSessionContext> {
  return EnsureContext(request.intent.image_load_request_id.value, request.intent.element_id,
                       request.intent.image_id, request.intent.presentation_sink_id, error);
}

auto EditorSessionRenderSchedulerPort::EnsureContext(
    std::uint64_t epoch, sl_element_id_t element_id, image_id_t image_id,
    alcedo::PresentationSinkId presentation_sink_id, std::string* error)
    -> std::optional<EditorRenderSessionContext> {
  {
    std::scoped_lock lock(mutex_);
    if (session_context_ && ContextMatches(*session_context_, epoch, element_id, image_id) &&
        ContextPayloadReady(*session_context_)) {
      return session_context_;
    }
  }

  std::shared_ptr<EditorSessionPipelinePort>                 pipeline_port;
  std::function<std::shared_ptr<alcedo::ImagePoolService>()> image_pool_resolver;
  {
    std::scoped_lock lock(mutex_);
    pipeline_port       = pipeline_port_;
    image_pool_resolver = services_.image_pool;
    // Align identity with this request when open/switch bind was skipped.
    if (!session_context_ || !ContextMatches(*session_context_, epoch, element_id, image_id)) {
      EditorRenderSessionContext context;
      context.epoch                = epoch;
      context.element_id           = element_id;
      context.image_id             = image_id;
      context.presentation_sink_id = presentation_sink_id;
      session_context_             = std::move(context);
    }
  }

  if (!pipeline_port) {
    if (error) {
      *error = "Editor pipeline port is not configured";
    }
    return std::nullopt;
  }

  // Rendering only reads the image the editor session holds. A request for an image the
  // session no longer (or not yet) holds is stale; loading here would rebind that image's
  // history and working document behind the session.
  if (!pipeline_port->CurrentPreview(element_id)) {
    if (error) {
      *error = "Editor pipeline is not held for this image; the render request is stale";
    }
    return std::nullopt;
  }

  if (!image_pool_resolver) {
    if (error) {
      *error = "Image pool is unavailable";
    }
    return std::nullopt;
  }
  auto image_pool = image_pool_resolver();
  if (!image_pool) {
    if (error) {
      *error = "Image pool is unavailable";
    }
    return std::nullopt;
  }

  std::shared_ptr<alcedo::Image>       image_desc;
  std::shared_ptr<alcedo::ImageBuffer> input;
  try {
    image_desc = image_pool->Read<std::shared_ptr<alcedo::Image>>(
        image_id, [](const std::shared_ptr<alcedo::Image>& image) { return image; });
    if (!image_desc || image_desc->image_path_.empty()) {
      if (error) {
        *error = "Image descriptor is missing or has an empty path";
      }
      return std::nullopt;
    }
    input = controllers::LoadImageInputBuffer(image_pool, image_id);
  } catch (const std::exception& ex) {
    if (error) {
      *error = ex.what();
    }
    return std::nullopt;
  } catch (...) {
    if (error) {
      *error = "Failed to load session render context payload";
    }
    return std::nullopt;
  }

  std::scoped_lock lock(mutex_);
  // Another bind/switch may have replaced the identity while we loaded.
  if (!session_context_ || !ContextMatches(*session_context_, epoch, element_id, image_id)) {
    if (error) {
      *error = "Session render context was replaced during load";
    }
    return std::nullopt;
  }
  // Only the first successful payload load for this identity counts.
  if (!ContextPayloadReady(*session_context_)) {
    session_context_->image = std::move(image_desc);
    session_context_->input = std::move(input);
    ++context_payload_load_count_;
  }
  return session_context_;
}

auto EditorSessionRenderSchedulerPort::EnsurePipelineScheduler()
    -> std::shared_ptr<alcedo::PipelineScheduler> {
  std::scoped_lock lock(mutex_);
  if (!pipeline_scheduler_) {
    pipeline_scheduler_ = std::make_shared<alcedo::PipelineScheduler>(1);
  }
  return pipeline_scheduler_;
}

auto EditorSessionRenderSchedulerPort::EnsureExecutor()
    -> std::shared_ptr<alcedo::PipelineExecutor> {
  std::shared_ptr<EditorSessionPipelinePort> pipeline_port;
  {
    std::scoped_lock lock(mutex_);
    if (executor_) {
      return executor_;
    }
    pipeline_port = pipeline_port_;
  }
  // The backend preference is fixed at construction; a preference change takes effect after the
  // application restarts, like every other executor.
  const auto service = pipeline_port ? pipeline_port->PipelineMapper() : nullptr;
  // The executor lives for the application; its Mask asset reader reads from the open project.
  auto       mask_assets = std::make_shared<const CurrentProjectMaskAssetReader>(
      [pipeline_port]() -> std::shared_ptr<alcedo::PipelineMgmtService> {
        return pipeline_port ? pipeline_port->PipelineMapper() : nullptr;
      });
  auto executor = std::make_shared<alcedo::PipelineExecutor>(
      alcedo::ExecutorRole::Interactive, service ? service->LutResources() : nullptr,
      std::move(mask_assets));
  if (service) {
    executor->SetAcceleratorBackendPreference(service->GetAcceleratorBackendPreference());
  }
  std::scoped_lock lock(mutex_);
  if (!executor_) {
    executor_ = std::move(executor);
  }
  return executor_;
}

auto EditorSessionRenderSchedulerPort::interactive_executor() const
    -> std::shared_ptr<alcedo::PipelineExecutor> {
  std::scoped_lock lock(mutex_);
  return executor_;
}

void EditorSessionRenderSchedulerPort::DispatchJob(Job job) {
  std::shared_ptr<PresentationRegistry> registry;
  alcedo::PresentationSinkId            bound_sink_id = 0;
  bool                                  has_context   = false;
  {
    std::scoped_lock lock(mutex_);
    registry = presentation_registry_;
    if (session_context_) {
      has_context   = true;
      bound_sink_id = session_context_->presentation_sink_id;
    }
  }

  // Session-scoped sink identity is stamped at bind. Reject mismatched intents
  // before leasing a target for pipeline submit.
  if (has_context && bound_sink_id != 0 && job.request.intent.presentation_sink_id != 0 &&
      job.request.intent.presentation_sink_id != bound_sink_id) {
    auto scheduler = EnsurePipelineScheduler();
    scheduler->ScheduleWork([this, job]() mutable {
      FinishJob(job, false, "Presentation sink identity does not match session context");
    });
    return;
  }

  if (const auto& comparison = job.request.intent.comparison_frame) {
    // A comparison frame presents A and B to their own photo slot targets (#1326 step 3).
    std::array<PresentationTargetLease, 2> targets;
    for (std::size_t index = 0; index < targets.size(); ++index) {
      if (registry) {
        targets[index] = registry->Acquire(comparison->documents[index].target);
      }
    }
    {
      std::scoped_lock lock(mutex_);
      sink_resolve_count_ += targets.size();
      if (targets[0] && targets[1] && running_job_ && running_job_->job_id == job.job_id) {
        running_targets_.assign(targets.begin(), targets.end());
      }
    }
    if (!targets[0] || !targets[1]) {
      FailJobOnWorker(job, !targets[0] ? "No presentation frame sink bound for comparison side A"
                                       : "No presentation frame sink bound for comparison side B");
      return;
    }
    DispatchComparisonFrame(std::move(job), std::move(targets));
    return;
  }

  // The frame goes to the one target its intent names (#1326).
  // A detail region of another target presents to that target only (#1489).
  const auto target_id = job.request.intent.region_target != 0
                             ? job.request.intent.region_target
                             : job.request.intent.presentation_sink_id;
  auto       target    = registry ? registry->Acquire(target_id) : PresentationTargetLease{};
  {
    std::scoped_lock lock(mutex_);
    ++sink_resolve_count_;
    // Held until the frame completes: unregistering the target waits for it.
    if (target && running_job_ && running_job_->job_id == job.job_id) {
      running_targets_.assign(1, target);
    }
  }
  if (!target) {
    FailJobOnWorker(job, "No presentation frame sink bound");
    return;
  }

  DispatchPipelineFrame(std::move(job), target);
}

void EditorSessionRenderSchedulerPort::FailJobOnWorker(const Job& job, std::string message) {
  EnsurePipelineScheduler()->ScheduleWork(
      [this, job, message = std::move(message)]() mutable { FinishJob(job, false, std::move(message)); });
}

void EditorSessionRenderSchedulerPort::DispatchComparisonFrame(
    Job job, std::array<PresentationTargetLease, 2> targets) {
  const auto& comparison = *job.request.intent.comparison_frame;
  std::string error;
  auto        context = EnsureContextForRequest(job.request, &error);
  if (!context) {
    FailJobOnWorker(job, error.empty() ? "Session render context is unavailable" : std::move(error));
    return;
  }
  std::shared_ptr<EditorSessionPipelinePort> pipeline_port;
  {
    std::scoped_lock lock(mutex_);
    pipeline_port = pipeline_port_;
  }
  // Both documents must keep the executor binding of the held image (its lineage and element),
  // as an image job does: another binding would release its prepared source and sensor result.
  const auto current =
      pipeline_port ? pipeline_port->CurrentPreview(job.request.intent.element_id) : nullptr;
  if (!current) {
    FailJobOnWorker(job, "Editor pipeline is not held for this image; the render request is stale");
    return;
  }
  const auto binding = alcedo::RenderBindingKey::Of(*current);
  for (const auto& document : comparison.documents) {
    if (!document.snapshot || alcedo::RenderBindingKey::Of(*document.snapshot) != binding) {
      FailJobOnWorker(job, "A comparison document does not belong to the loaded editor image");
      return;
    }
  }

  try {
    auto                              executor = EnsureExecutor();
    std::vector<alcedo::PipelineTask> tasks;
    tasks.reserve(comparison.documents.size());
    for (std::size_t index = 0; index < comparison.documents.size(); ++index) {
      const auto& document          = comparison.documents[index];
      auto* const sink              = targets[index].frame_sink();
      auto        side_request      = job.request;
      side_request.intent.view_region = document.view_region;
      alcedo::PipelineTask task;
      task.input_                    = context->input;
      task.input_desc_               = context->image;
      task.pipeline_executor_        = executor;
      task.snapshot_                 = document.snapshot;
      task.options_.render_desc_     = MakeEditorRenderDesc(side_request);
      // The curve input histogram and the point sample describe the working document, which the
      // pair does not show.
      task.options_.render_desc_.curve_input_histogram_.reset();
      task.options_.render_desc_.pipeline_point_sample_.reset();
      task.request_id_               = job.request.request_id;
      task.options_.is_callback_     = false;
      task.options_.is_seq_callback_ = false;
      task.options_.is_blocking_     = false;
      task.prepare_ = [this, sink](alcedo::PipelineTask& prepared_task) {
        if (const auto released = GpuReleasedMessage(); !released.empty()) {
          throw std::runtime_error(std::string(alcedo::kPresentationSuspendedMessage) + released);
        }
        auto& prepared_executor = *prepared_task.pipeline_executor_;
        if (prepared_executor.GetFrameSink() != sink) {
          prepared_executor.AttachFrameSink(sink);
        }
        return true;
      };
      if (job.request.intent.cancellation) {
        task.cancel_requested_ = [token = job.request.intent.cancellation]() {
          return token && token->IsCancelled();
        };
      }
      task.render_progress_ = job.request.intent.render_progress;
      tasks.push_back(std::move(task));
    }
    TraceDetailRequest("pipeline-submit", job.request);
    EnsurePipelineScheduler()->ScheduleTaskGroup(
        std::move(tasks), [this, job](bool success, std::string message) mutable {
          TraceDetailRequest("pipeline-return", job.request, success ? "success" : "failed");
          if (JobIsCancelled(job)) {
            FinishJob(job, false, "Cancelled during execution");
            return;
          }
          if (success) {
            FinishJob(job, true, "Frame ready");
            return;
          }
          FinishJob(job, false,
                    message.empty() ? "Pipeline returned an empty result" : std::move(message));
        });
  } catch (const std::exception& ex) {
    FailJobOnWorker(job, ex.what());
  } catch (...) {
    FailJobOnWorker(job, "Pipeline render failed");
  }
}

void EditorSessionRenderSchedulerPort::DispatchPipelineFrame(
    Job job, const PresentationTargetLease& target) {
  auto* const sink      = target.frame_sink();
  auto        scheduler = EnsurePipelineScheduler();
  if (!scheduler) {
    // EnsurePipelineScheduler always creates one; defensive path only.
    FinishJob(job, false, "Editor pipeline scheduler is not fully configured");
    return;
  }

  std::string error;
  auto        context = EnsureContextForRequest(job.request, &error);
  if (!context) {
    scheduler->ScheduleWork([this, job, error = std::move(error)]() mutable {
      FinishJob(job, false,
                error.empty() ? "Session render context is unavailable" : std::move(error));
    });
    return;
  }

  // The latest preview the history published: the working document at dispatch. A frame that
  // starts after a later write renders that later preview, never a partly written document.
  std::shared_ptr<EditorSessionPipelinePort> pipeline_port;
  {
    std::scoped_lock lock(mutex_);
    pipeline_port = pipeline_port_;
  }
  // A frame with a Mask coverage probe presents its coverage to the channel of its frame role
  // in its target (Mask ranges D10). Without that channel the frame renders without the probe.
  const auto& probe        = job.request.intent.mask_coverage_probe;
  const bool  detail_frame = job.request.intent.frame_role == alcedo::FrameRole::DetailPatch;
  alcedo::IMaskCoverageSink* coverage_sink        = nullptr;
  alcedo::IMaskCoverageSink* detail_coverage_sink = nullptr;
  if (probe.has_value()) {
    detail_coverage_sink = target.detail_mask_coverage_sink();
    coverage_sink        = detail_frame ? detail_coverage_sink : target.mask_coverage_sink();
  }
  // A base frame with a probe makes the detail coverage of an earlier frame stale: the detail
  // channel is cleared before the base coverage is published, until the next detail frame.
  alcedo::IMaskCoverageSink* stale_detail_coverage =
      probe.has_value() && !detail_frame ? detail_coverage_sink : nullptr;
  auto snapshot =
      pipeline_port ? pipeline_port->CurrentPreview(job.request.intent.element_id) : nullptr;
  if (!snapshot) {
    scheduler->ScheduleWork([this, job]() mutable {
      FinishJob(job, false,
                "Editor pipeline is not held for this image; the render request is stale");
    });
    return;
  }

  try {
    TraceDetailRequest("pipeline-submit", job.request);
    alcedo::PipelineTask task;
    task.input_                      = context->input;
    task.input_desc_                 = context->image;
    task.pipeline_executor_          = EnsureExecutor();
    task.snapshot_                   = std::move(snapshot);
    task.options_.render_desc_       = MakeEditorRenderDesc(job.request);
    if (coverage_sink != nullptr) {
      task.options_.render_desc_.mask_coverage_probe_ = probe;
      task.options_.render_desc_.mask_coverage_sink_  = coverage_sink;
    }
    task.request_id_                 = job.request.request_id;
    task.options_.is_callback_       = false;
    task.options_.is_seq_callback_   = false;
    task.options_.is_blocking_       = false;
    // The executor belongs to this port and every use of it runs on the single worker, which has
    // exclusive access, so the target sink is attached there before the frame. It changes only
    // when the frame goes to another target.
    task.prepare_ = [this, sink, stale_detail_coverage](alcedo::PipelineTask& prepared_task) {
      // Read on the worker, which orders it against the release work item: a frame that runs
      // after AcquireGpuResourceRelease allocates nothing while a holder holds the GPU.
      if (const auto released = GpuReleasedMessage(); !released.empty()) {
        throw std::runtime_error(std::string(alcedo::kPresentationSuspendedMessage) + released);
      }
      auto& executor = *prepared_task.pipeline_executor_;
      if (executor.GetFrameSink() != sink) {
        executor.AttachFrameSink(sink);
      }
      if (stale_detail_coverage != nullptr) {
        stale_detail_coverage->ClearCoverage();
      }
      return true;
    };
    if (job.request.intent.cancellation) {
      task.cancel_requested_ = [token = job.request.intent.cancellation]() {
        return token && token->IsCancelled();
      };
    }
    task.render_progress_ = job.request.intent.render_progress;
    const auto request_for_trace = job.request;
    task.on_complete_            = [this, job, request_for_trace](bool success,
                                                       std::string message) mutable {
      TraceDetailRequest("pipeline-return", request_for_trace, success ? "success" : "failed");
      if (JobIsCancelled(job)) {
        FinishJob(job, false, "Cancelled during execution");
        return;
      }
      if (success) {
        FinishJob(job, true, "Frame ready");
        return;
      }
      FinishJob(job, false, message.empty() ? "Pipeline returned an empty result" : std::move(message));
    };
    scheduler->ScheduleTask(std::move(task));
  } catch (const std::exception& ex) {
    TraceDetailRequest("pipeline-exception", job.request, ex.what());
    scheduler->ScheduleWork([this, job, message = std::string(ex.what())]() mutable {
      FinishJob(job, false, std::move(message));
    });
  } catch (...) {
    scheduler->ScheduleWork(
        [this, job]() mutable { FinishJob(job, false, "Pipeline render failed"); });
  }
}

void EditorSessionRenderSchedulerPort::Cancel(std::uint64_t scheduler_job_id) {
  std::shared_ptr<alcedo::EditorRenderCancellationToken> cancellation;
  {
    std::scoped_lock lock(mutex_);
    if (!running_job_ || running_job_->job_id != scheduler_job_id) {
      return;
    }
    running_job_->cancelled = true;
    cancellation            = running_job_->request.intent.cancellation;
  }
  if (cancellation) {
    cancellation->Cancel();
  }
  // Completion arrives from the pipeline pool via on_complete_ / FinishJob.
}

auto EditorSessionRenderSchedulerPort::ScheduleImages(
    alcedo::EditorImageRenderRequest request, alcedo::EditorImageRenderCompletion on_complete,
    std::string* error) -> std::uint64_t {
  const auto reject = [error](std::string message) -> std::uint64_t {
    if (error) {
      *error = std::move(message);
    }
    return 0;
  };
  if (request.snapshots.empty() || request.snapshots.size() > alcedo::kMaxEditorImagesPerJob) {
    return reject("An image job renders one or two documents");
  }
  for (const auto& snapshot : request.snapshots) {
    if (!snapshot) {
      return reject("An image job document is missing");
    }
  }

  std::shared_ptr<EditorSessionPipelinePort> pipeline_port;
  {
    std::scoped_lock lock(mutex_);
    if (shutting_down_) {
      return reject("The editor render port is shutting down");
    }
    if (auto released = GpuReleasedMessageLocked(); !released.empty()) {
      return reject(std::move(released));
    }
    // An image job renders the image the session bound; it never binds another one.
    if (!session_context_ || !ContextMatches(*session_context_, request.image_load_request_id.value,
                                             request.element_id, request.image_id)) {
      return reject("The requested image is not the bound editor image");
    }
    pipeline_port = pipeline_port_;
  }

  // Every document must keep the executor binding of the held image (its lineage and element);
  // another binding would release the image's prepared source and sensor result.
  const auto current = pipeline_port ? pipeline_port->CurrentPreview(request.element_id) : nullptr;
  if (!current) {
    return reject("Editor pipeline is not held for this image; the image job is stale");
  }
  const auto binding = alcedo::RenderBindingKey::Of(*current);
  for (const auto& snapshot : request.snapshots) {
    if (alcedo::RenderBindingKey::Of(*snapshot) != binding) {
      return reject("An image job document does not belong to the loaded editor image");
    }
  }

  std::string context_error;
  const auto  context =
      EnsureContext(request.image_load_request_id.value, request.element_id, request.image_id,
                    alcedo::PresentationSinkId{0}, &context_error);
  if (!context) {
    return reject(context_error.empty() ? "Session render context is unavailable"
                                        : std::move(context_error));
  }

  auto          executor  = EnsureExecutor();
  auto          scheduler = EnsurePipelineScheduler();
  std::uint64_t job_id    = 0;
  {
    std::scoped_lock lock(mutex_);
    if (shutting_down_) {
      return reject("The editor render port is shutting down");
    }
    job_id = ++next_image_job_id_;
    image_jobs_.push_back(ImageJob{.job_id = job_id});
  }
  // One work item for the whole job: the single worker runs no frame between its documents. The
  // worker runs work items in submission order, so accepted jobs render in acceptance order.
  scheduler->ScheduleWork([this, job_id, executor = std::move(executor), input = context->input,
                           request     = std::move(request),
                           on_complete = std::move(on_complete)]() mutable {
    RunImageJob(job_id, executor, input, request, std::move(on_complete));
  });
  return job_id;
}

void EditorSessionRenderSchedulerPort::CancelImages(std::uint64_t job_id) {
  std::scoped_lock lock(mutex_);
  if (auto* image_job = FindImageJob(job_id)) {
    image_job->cancelled = true;
  }
}

auto EditorSessionRenderSchedulerPort::HasImageJob() const -> bool {
  std::scoped_lock lock(mutex_);
  return !image_jobs_.empty();
}

void EditorSessionRenderSchedulerPort::RunImageJob(
    std::uint64_t job_id, const std::shared_ptr<alcedo::PipelineExecutor>& executor,
    const std::shared_ptr<alcedo::ImageBuffer>& input,
    const alcedo::EditorImageRenderRequest&     request,
    alcedo::EditorImageRenderCompletion         on_complete) {
  alcedo::EditorImageRenderResult result;
  try {
    // A release that started after this job was accepted released the executor; the job must
    // not allocate it again.
    if (auto released = GpuReleasedMessage(); !released.empty()) {
      throw std::runtime_error(std::move(released));
    }
    alcedo::FramePreviewMetadata metadata;
    metadata.image_identity       = static_cast<std::uint64_t>(request.image_id);
    metadata.session_epoch        = request.image_load_request_id.value;
    // A one-shot image is not a viewport frame; scope analysis must not read it.
    metadata.scope_update_allowed = false;
    auto apply = alcedo::MakeQualityBaseApplyRequest(metadata, request.geometry.document_geometry);
    apply.geometry            = request.geometry;
    apply.require_host_output = true;
    apply.output_color        = request.output_color;
    // The request's own sink: null, so the executor's viewport sink is never presented to.
    apply.sink                = nullptr;

    // The executor render lock for the whole job, as a frame holds it for its whole task.
    std::unique_lock render_lock(executor->GetRenderLock());
    for (const auto& snapshot : request.snapshots) {
      if (ImageJobIsCancelled(job_id)) {
        break;
      }
      // ApplyImage downloads this image before it returns, so the next document starts only after
      // the host pixels of this one exist.
      result.images.push_back(executor->ApplyImage(*snapshot, input, apply));
    }
    result.status = alcedo::EditorImageRenderStatus::Completed;
  } catch (const std::exception& ex) {
    result.status  = alcedo::EditorImageRenderStatus::Failed;
    result.message = ex.what();
  } catch (...) {
    result.status  = alcedo::EditorImageRenderStatus::Failed;
    result.message = "Image render failed";
  }
  if (result.status == alcedo::EditorImageRenderStatus::Failed) {
    // A partial job publishes nothing; the host pixels of earlier documents are released here.
    result.images.clear();
  }
  FinishImageJob(job_id, std::move(result), on_complete);
}

void EditorSessionRenderSchedulerPort::FinishImageJob(
    std::uint64_t job_id, alcedo::EditorImageRenderResult result,
    const alcedo::EditorImageRenderCompletion& on_complete) {
  if (ImageJobIsCancelled(job_id)) {
    result.status  = alcedo::EditorImageRenderStatus::Cancelled;
    result.message = "Image job was cancelled";
    result.images.clear();
  }
  // The job stays accepted until its completion returns: Shutdown waits for the completion,
  // which calls into the owner that requested the job.
  if (on_complete) {
    try {
      on_complete(std::move(result));
    } catch (...) {
    }
  }
  std::scoped_lock lock(mutex_);
  std::erase_if(image_jobs_,
                [job_id](const ImageJob& image_job) { return image_job.job_id == job_id; });
  jobs_changed_.notify_all();
}

auto EditorSessionRenderSchedulerPort::ImageJobIsCancelled(std::uint64_t job_id) const -> bool {
  std::scoped_lock lock(mutex_);
  const auto*      image_job = FindImageJob(job_id);
  return shutting_down_ || image_job == nullptr || image_job->cancelled;
}

auto EditorSessionRenderSchedulerPort::FindImageJob(std::uint64_t job_id) const -> const ImageJob* {
  const auto found = std::find_if(image_jobs_.begin(), image_jobs_.end(),
                                  [job_id](const ImageJob& job) { return job.job_id == job_id; });
  return found == image_jobs_.end() ? nullptr : &*found;
}

auto EditorSessionRenderSchedulerPort::FindImageJob(std::uint64_t job_id) -> ImageJob* {
  const auto found = std::find_if(image_jobs_.begin(), image_jobs_.end(),
                                  [job_id](const ImageJob& job) { return job.job_id == job_id; });
  return found == image_jobs_.end() ? nullptr : &*found;
}

auto EditorSessionRenderSchedulerPort::ScheduleMaskCoverage(
    alcedo::EditorMaskCoverageRequest request, alcedo::EditorMaskCoverageJobCompletion on_complete,
    std::string* error) -> std::uint64_t {
  const auto reject = [error](std::string message) -> std::uint64_t {
    if (error) {
      *error = std::move(message);
    }
    return 0;
  };
  std::shared_ptr<PresentationRegistry>     registry;
  std::shared_ptr<alcedo::PipelineExecutor> executor;
  {
    std::scoped_lock lock(mutex_);
    if (shutting_down_) {
      return reject("The editor render port is shutting down");
    }
    if (const auto released = GpuReleasedMessageLocked(); !released.empty()) {
      return reject(std::string(alcedo::kPresentationSuspendedMessage) + released);
    }
    if (mask_coverage_job_) {
      return reject("Another coverage job is running");
    }
    // Coverage belongs to the image the session bound; it never binds another one.
    if (!session_context_ || !ContextMatches(*session_context_, request.image_load_request_id.value,
                                             request.element_id, request.image_id)) {
      return reject("The requested image is not the bound editor image");
    }
    registry = presentation_registry_;
    executor = executor_;
  }
  // The coverage frame uses the grid and device of the photo frames: without a frame there is
  // neither.
  if (!executor) {
    return reject("Mask coverage display: the editor has not presented a photo frame of the image");
  }
  // Coverage belongs to the primary target, where the editor shows its image. The lease holds it
  // until the job completes.
  auto  target = registry ? registry->AcquirePrimary() : PresentationTargetLease{};
  auto* sink   = target.mask_coverage_sink();
  if (sink == nullptr) {
    return reject("No viewport coverage channel is bound");
  }
  // A coverage-only frame has no detail ROI frame: the detail coverage of a range probe goes.
  auto*         detail_sink = target.detail_mask_coverage_sink();
  std::uint64_t job_id      = 0;
  {
    std::scoped_lock lock(mutex_);
    if (shutting_down_ || mask_coverage_job_) {
      return reject(shutting_down_ ? "The editor render port is shutting down"
                                   : "Another coverage job is running");
    }
    job_id             = ++next_mask_coverage_job_id_;
    mask_coverage_job_ = true;
  }
  // The lease in the capture keeps the target registered until the job has completed.
  EnsurePipelineScheduler()->ScheduleWork([this, executor = std::move(executor),
                                           request = std::move(request), target, sink, detail_sink,
                                           on_complete = std::move(on_complete)] {
    if (detail_sink != nullptr) {
      detail_sink->ClearCoverage();
    }
    RunMaskCoverageJob(executor, request, *sink, on_complete);
  });
  return job_id;
}

void EditorSessionRenderSchedulerPort::RunMaskCoverageJob(
    const std::shared_ptr<alcedo::PipelineExecutor>& executor,
    const alcedo::EditorMaskCoverageRequest& request, alcedo::IMaskCoverageSink& sink,
    const alcedo::EditorMaskCoverageJobCompletion& on_complete) {
  alcedo::EditorMaskCoverageJobResult result;
  try {
    // A release that started after this job was accepted released the executor; the job must
    // not allocate it again.
    if (const auto released = GpuReleasedMessage(); !released.empty()) {
      throw std::runtime_error(std::string(alcedo::kPresentationSuspendedMessage) + released);
    }
    const alcedo::MaskCoverageFrameIdentity identity{
        .request_id     = request.request_id,
        .session_epoch  = request.image_load_request_id.value,
        .image_identity = static_cast<std::uint64_t>(request.image_id)};
    std::unique_lock render_lock(executor->GetRenderLock());
    const auto       publication =
        executor->PresentMaskCoverage(request.selection, request.mask, identity, sink);
    result.status = publication == alcedo::MaskCoveragePublication::Published
                        ? alcedo::EditorMaskCoverageJobStatus::Presented
                        : alcedo::EditorMaskCoverageJobStatus::DiscardedForImageChange;
  } catch (const std::exception& ex) {
    result.status  = alcedo::EditorMaskCoverageJobStatus::Failed;
    result.message = ex.what();
  } catch (...) {
    result.status  = alcedo::EditorMaskCoverageJobStatus::Failed;
    result.message = "Mask coverage display failed";
  }
  if (result.status == alcedo::EditorMaskCoverageJobStatus::Failed) {
    qCWarning(editorPresentLog).noquote()
        << QStringLiteral("editor coverage presentation failed: %1")
               .arg(QString::fromStdString(result.message));
  }
  // The job stays accepted until its completion returns: Shutdown waits for the completion,
  // which calls into the owner that requested the job.
  if (on_complete) {
    try {
      on_complete(std::move(result));
    } catch (...) {
    }
  }
  FinishMaskCoverageWork(true);
}

void EditorSessionRenderSchedulerPort::ClearMaskCoverage() {
  std::shared_ptr<PresentationRegistry> registry;
  {
    std::scoped_lock lock(mutex_);
    if (shutting_down_) {
      return;
    }
    registry = presentation_registry_;
  }
  auto  target      = registry ? registry->AcquirePrimary() : PresentationTargetLease{};
  auto* sink        = target.mask_coverage_sink();
  auto* detail_sink = target.detail_mask_coverage_sink();
  if (sink == nullptr && detail_sink == nullptr) {
    return;
  }
  {
    std::scoped_lock lock(mutex_);
    ++pending_mask_coverage_clears_;
  }
  // The single worker runs it after the accepted coverage job and the frames scheduled before
  // it, so their coverage frames are cleared on both channels.
  // The lease in the capture keeps the target registered until the clear has run.
  EnsurePipelineScheduler()->ScheduleWork([this, target, sink, detail_sink] {
    if (sink != nullptr) {
      sink->ClearCoverage();
    }
    if (detail_sink != nullptr) {
      detail_sink->ClearCoverage();
    }
    FinishMaskCoverageWork(false);
  });
}

auto EditorSessionRenderSchedulerPort::HasMaskCoverageWork() const -> bool {
  std::scoped_lock lock(mutex_);
  return mask_coverage_job_ || pending_mask_coverage_clears_ != 0;
}

void EditorSessionRenderSchedulerPort::FinishMaskCoverageWork(bool coverage_job) {
  std::scoped_lock lock(mutex_);
  if (coverage_job) {
    mask_coverage_job_ = false;
  } else if (pending_mask_coverage_clears_ != 0) {
    --pending_mask_coverage_clears_;
  }
  jobs_changed_.notify_all();
}

auto EditorSessionRenderSchedulerPort::last_scheduled() const
    -> std::vector<alcedo::EditorRenderRequest> {
  std::scoped_lock lock(mutex_);
  return scheduled_;
}

auto EditorSessionRenderSchedulerPort::JobIsCancelled(const Job& job) const -> bool {
  std::scoped_lock lock(mutex_);
  if (shutting_down_) {
    return true;
  }
  if (running_job_ && running_job_->job_id == job.job_id) {
    if (running_job_->cancelled) {
      return true;
    }
  }
  return job.request.intent.cancellation && job.request.intent.cancellation->IsCancelled();
}

void EditorSessionRenderSchedulerPort::FinishJob(const Job& job, bool success,
                                                 std::string message) {
  bool                                     should_complete = false;
  alcedo::EditorPipelineScheduleCompletion on_complete;
  std::vector<PresentationTargetLease>     finished_targets;
  {
    std::scoped_lock lock(mutex_);
    if (running_job_ && running_job_->job_id == job.job_id) {
      if (running_job_->cancelled || (running_job_->request.intent.cancellation &&
                                      running_job_->request.intent.cancellation->IsCancelled())) {
        success = false;
        if (message.empty() || message == "Frame ready") {
          message = "Cancelled during execution";
        }
      }
      on_complete = std::move(running_job_->on_complete);
      running_job_.reset();
      finished_targets = std::exchange(running_targets_, {});
      should_complete  = true;
    }
    jobs_changed_.notify_all();
  }
  // The frame no longer presents: its targets may go.
  finished_targets.clear();
  if (should_complete) {
    CompleteJob(job.request, success, std::move(message), std::move(on_complete));
  }
}

void EditorSessionRenderSchedulerPort::CompleteJob(
    const alcedo::EditorRenderRequest& /*request*/, bool success, std::string message,
    alcedo::EditorPipelineScheduleCompletion on_complete) {
  if (!on_complete) {
    return;
  }
  // Forward-only: coordinator installed this at Schedule. Pool completion already
  // deferred ScheduleNext; the callback typically ends with Pump().
  on_complete(success, std::move(message));
}

}  // namespace alcedo::ui

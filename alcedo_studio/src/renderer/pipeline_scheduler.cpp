//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "renderer/pipeline_scheduler.hpp"

#include <algorithm>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "edit/runtime/pipeline_apply_request.hpp"
#include "image/image_buffer.hpp"
#include "io/image/image_loader.hpp"
#include "renderer/pipeline_task.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "utils/logging/log.hpp"
#include "utils/profiler/profiler.hpp"

namespace alcedo {
namespace {
constexpr float kFullFrameRegionEpsilon        = 1e-4f;
// Long edge of the interactive editor frame. 2048 since #1499: a display of 2560 px or less
// shows no difference, and each frame has 36 % fewer pixels.
constexpr int   kFastPreviewMaxLongEdge        = 2048;
constexpr int   kFullResPreviewMaxLongEdge     = 8192;

auto BuildSourceRoiRect(const std::optional<ViewportRenderRegion>& viewport_region, int region_x,
                        int region_y, float region_scale_x, float region_scale_y) -> FrameRoiRect {
  if (viewport_region.has_value() && viewport_region->reference_width_ > 0 &&
      viewport_region->reference_height_ > 0) {
    const float reference_width =
        static_cast<float>(std::max(1, viewport_region->reference_width_));
    const float reference_height =
        static_cast<float>(std::max(1, viewport_region->reference_height_));
    return {
        std::clamp(static_cast<float>(std::max(0, region_x)) / reference_width, 0.0f, 1.0f),
        std::clamp(static_cast<float>(std::max(0, region_y)) / reference_height, 0.0f, 1.0f),
        std::clamp(region_scale_x, 1e-4f, 1.0f),
        std::clamp(region_scale_y, 1e-4f, 1.0f),
    };
  }
  return {0.0f, 0.0f, 1.0f, 1.0f};
}

auto ViewportTargetLongEdge(const std::optional<ViewportRenderRegion>& viewport_region) -> int {
  if (!viewport_region.has_value()) {
    return 0;
  }
  return std::max(viewport_region->target_width_, viewport_region->target_height_);
}

auto MetadataFromRegion(const FramePreviewMetadata&                base_metadata,
                        const std::optional<ViewportRenderRegion>& viewport_region, int region_x,
                        int region_y, float region_scale_x, float region_scale_y)
    -> FramePreviewMetadata {
  FramePreviewMetadata metadata = base_metadata;
  metadata.source_roi_norm =
      BuildSourceRoiRect(viewport_region, region_x, region_y, region_scale_x, region_scale_y);
  return metadata;
}

auto LoadViewportRegion(const std::shared_ptr<PipelineExecutor>&   pipeline_executor,
                        bool                                       should_use_viewport_region,
                        const std::optional<ViewportRenderRegion>& requested_region)
    -> std::optional<ViewportRenderRegion> {
  if (!pipeline_executor || !should_use_viewport_region) {
    return std::nullopt;
  }
  if (requested_region) {
    return requested_region;
  }
  return pipeline_executor->GetViewportRenderRegion();
}
}  // namespace

namespace {

auto MakeGeometryRequest(const std::optional<ViewportRenderRegion>& viewport, int max_edge,
                         bool export_quality) -> RenderRequest {
  RenderRequest request;
  if (viewport.has_value() && viewport->reference_width_ > 0 && viewport->reference_height_ > 0) {
    request.view.visible_rect_in_edit_space = {
        static_cast<float>(viewport->x_) / static_cast<float>(viewport->reference_width_),
        static_cast<float>(viewport->y_) / static_cast<float>(viewport->reference_height_),
        viewport->scale_x_, viewport->scale_y_};
    if (viewport->target_width_ > 0 && viewport->target_height_ > 0) {
      request.view.viewport_extent = {static_cast<std::uint32_t>(viewport->target_width_),
                                      static_cast<std::uint32_t>(viewport->target_height_)};
    }
  }
  request.resolution.max_edge = static_cast<std::uint32_t>(std::max(0, max_edge));
  request.resolution.quality  = export_quality ? RenderQuality::Export : RenderQuality::Preview;
  return request;
}

}  // namespace

auto PipelineTask::MakeApplyRequest() const -> PipelineApplyRequest {
  PipelineApplyRequest request;
  if (!pipeline_executor_) {
    return request;
  }
  request.cancel_requested = cancel_requested_;
  request.prepared_input   = prepared_input_;
  request.progress         = render_progress_;
  auto&      desc          = options_.render_desc_;
  const auto requested_render_type        = desc.render_type_;

  int        region_x                     = desc.x_;
  int        region_y                     = desc.y_;
  float      region_scale_x               = desc.scale_factor_x_;
  float      region_scale_y               = desc.scale_factor_y_;
  const bool viewport_region_render       = (requested_render_type == RenderType::FAST_PREVIEW ||
                                       requested_render_type == RenderType::DETAIL_ROI_PREVIEW) &&
                                      desc.use_viewport_region_;
  const auto viewport_region =
      LoadViewportRegion(pipeline_executor_, viewport_region_render, desc.viewport_region_);
  if (viewport_region.has_value()) {
    region_x       = viewport_region->x_;
    region_y       = viewport_region->y_;
    region_scale_x = viewport_region->scale_x_;
    region_scale_y = viewport_region->scale_y_;
  }

  FramePreviewMetadata  frame_metadata    = desc.frame_metadata_;
  FramePresentationMode presentation_mode = FramePresentationMode::FullFrame;

  auto finish = [&](DecodeRes decode, bool host_output, ExecutorRole role, int max_edge,
                    bool export_quality, std::optional<ViewportRenderRegion> view) {
    // Only interactive renders present. A batch render returns host pixels and never reads the
    // executor's frame sink, whatever executor it runs on.
    request.sink = role == ExecutorRole::Interactive && desc.present_frame_
                                        ? pipeline_executor_->GetFrameSink()
                                        : nullptr;
    if (role == ExecutorRole::Interactive && desc.present_frame_ &&
        desc.mask_coverage_probe_.has_value() && desc.mask_coverage_sink_ != nullptr) {
      request.mask_coverage_probe = desc.mask_coverage_probe_;
      request.mask_coverage_sink  = desc.mask_coverage_sink_;
    }
    // The curve input histogram describes the whole image: a viewport region frame and a Detail
    // patch do not carry it.
    if (role == ExecutorRole::Interactive && presentation_mode != FramePresentationMode::RoiFrame &&
        frame_metadata.frame_role != FrameRole::DetailPatch) {
      request.curve_input_histogram = desc.curve_input_histogram_;
      // The point is UV over the edit frame: only a frame of the whole edit frame samples it.
      request.pipeline_point_sample = desc.pipeline_point_sample_;
    }
    request.decode_res          = decode;
    request.require_host_output = host_output;
    request.role                = role;
    request.geometry            = MakeGeometryRequest(view, max_edge, export_quality);
    request.geometry.document_geometry = desc.document_geometry_;
    request.geometry.final_frame_geometry = desc.final_frame_geometry_;
    request.submission          = FrameCompletionSubmission{.metadata = frame_metadata,
                                                            .mode     = presentation_mode};
  };

  if (requested_render_type == RenderType::FAST_PREVIEW) {
    frame_metadata.frame_role    = FrameRole::InteractivePrimary;
    const bool full_frame_region = region_x == 0 && region_y == 0 &&
                                   region_scale_x >= (1.0f - kFullFrameRegionEpsilon) &&
                                   region_scale_y >= (1.0f - kFullFrameRegionEpsilon);
    if (full_frame_region) {
      presentation_mode              = FramePresentationMode::ViewportTransformed;
      frame_metadata.source_roi_norm = {};
      finish(DecodeRes::FULL, false, ExecutorRole::Interactive, kFastPreviewMaxLongEdge,
             false, viewport_region);
      return request;
    }
    presentation_mode = FramePresentationMode::RoiFrame;
    frame_metadata    = MetadataFromRegion(frame_metadata, viewport_region, region_x, region_y,
                                           region_scale_x, region_scale_y);
    frame_metadata.scope_update_allowed = frame_metadata.scope_refresh_requested;
    finish(DecodeRes::FULL, false, ExecutorRole::Interactive, kFastPreviewMaxLongEdge,
           false, viewport_region);
    return request;
  }
  if (requested_render_type == RenderType::QUALITY_BASE_PREVIEW) {
    auto quality             = MakeQualityBaseApplyRequest(frame_metadata, desc.document_geometry_);
    quality.geometry.final_frame_geometry = desc.final_frame_geometry_;
    // A render that only samples a point presents no frame (issue #1457).
    quality.sink             = desc.present_frame_ ? pipeline_executor_->GetFrameSink() : nullptr;
    quality.cancel_requested = request.cancel_requested;
    quality.prepared_input   = request.prepared_input;
    quality.progress         = request.progress;
    // A settled frame carries the Mask coverage probe like an interactive frame does, so the
    // coverage follows the committed document and "Show selection" presents without a drag.
    if (desc.present_frame_ && desc.mask_coverage_probe_.has_value() &&
        desc.mask_coverage_sink_ != nullptr) {
      quality.mask_coverage_probe = desc.mask_coverage_probe_;
      quality.mask_coverage_sink  = desc.mask_coverage_sink_;
    }
    // A Quality Base frame renders the whole edit frame, so it carries the curve input histogram.
    quality.curve_input_histogram = desc.curve_input_histogram_;
    quality.pipeline_point_sample = desc.pipeline_point_sample_;
    return quality;
  }
  if (requested_render_type == RenderType::DETAIL_ROI_PREVIEW) {
    frame_metadata.frame_role = (region_scale_x < (1.0f - 1e-4f) || region_scale_y < (1.0f - 1e-4f))
                                    ? FrameRole::DetailPatch
                                    : FrameRole::QualityBase;
    frame_metadata    = MetadataFromRegion(frame_metadata, viewport_region, region_x, region_y,
                                           region_scale_x, region_scale_y);
    presentation_mode = FramePresentationMode::ViewportTransformed;
    const int detail_target_long_edge = ViewportTargetLongEdge(viewport_region);
    finish(DecodeRes::FULL, false, ExecutorRole::Interactive,
           detail_target_long_edge > 0 ? detail_target_long_edge : 0, false, viewport_region);
    return request;
  }
  if (requested_render_type == RenderType::THUMBNAIL) {
    presentation_mode    = FramePresentationMode::ViewportTransformed;
    // Empty for a thumbnail; a preview render of a library photo (ThumbnailService::RenderPreview)
    // sets the SDR encoding of a browser tile for an HDR document.
    request.output_color = options_.export_output_color_;
    finish(desc.decode_res_, true, ExecutorRole::Batch,
           static_cast<int>(desc.max_edge_), false, std::nullopt);
    return request;
  }
  if (requested_render_type == RenderType::FULL_RES_PREVIEW) {
    presentation_mode = FramePresentationMode::ViewportTransformed;
    finish(DecodeRes::FULL, false, ExecutorRole::Interactive, kFullResPreviewMaxLongEdge,
           false, std::nullopt);
    return request;
  }
  if (requested_render_type == RenderType::FULL_RES_EXPORT) {
    presentation_mode    = FramePresentationMode::ViewportTransformed;
    request.output_color = options_.export_output_color_;
    finish(DecodeRes::FULL, true, ExecutorRole::Batch, 0, true, std::nullopt);
    return request;
  }
  throw std::runtime_error("[ERROR] PipelineTask: Unknown render type");
}

PipelineScheduler::PipelineScheduler() : thread_pool_(1) {}

PipelineScheduler::PipelineScheduler(size_t thread_count) : thread_pool_(thread_count) {}

void PipelineScheduler::Shutdown() { thread_pool_.Shutdown(); }

auto PipelineScheduler::IsStaleForSink(IFrameSink* sink, std::uint64_t request_id) -> bool {
  if (!sink || request_id == 0) {
    return false;
  }
  std::lock_guard<std::mutex> lock(scheduler_lock_);
  const auto                  it = latest_submitted_request_id_.find(sink);
  if (it == latest_submitted_request_id_.end()) {
    return false;
  }
  return request_id < it->second;
}

void PipelineScheduler::MarkSinkApplyStarted(IFrameSink* sink, std::uint64_t request_id) {
  if (!sink || request_id == 0) {
    return;
  }
  std::lock_guard<std::mutex> lock(scheduler_lock_);
  auto&                       latest = latest_submitted_request_id_[sink];
  latest                             = std::max(latest, request_id);
}

void PipelineScheduler::ScheduleWork(std::function<void()> work) {
  thread_pool_.Submit(std::move(work));
}

void PipelineScheduler::ScheduleTask(PipelineTask&& task) {
  {
    std::lock_guard<std::mutex> lock(scheduler_lock_);
    task.task_id_ = id_generator_.GenerateID();
    if (task.request_id_ == 0) {
      task.request_id_ = next_request_id_++;
    } else {
      next_request_id_ = std::max(next_request_id_, task.request_id_ + 1);
    }
    task.options_.render_desc_.frame_metadata_.presentation_request_id = task.request_id_;
  }
  thread_pool_.Submit([this, task = std::move(task)]() mutable {
    diag::PreviewPerformance::NoteWorkerStart(task.request_id_);
    // RunTask has returned, so the executor render lock and every render resource of the task
    // are released before the owner's completion runs.
    auto outcome = RunTask(task);
    if (task.on_complete_) {
      try {
        task.on_complete_(outcome.success, std::move(outcome.message));
      } catch (...) {
      }
    }
  });
}

void PipelineScheduler::ScheduleTaskGroup(
    std::vector<PipelineTask>&& tasks, std::function<void(bool success, std::string message)> on_complete) {
  {
    std::lock_guard<std::mutex> lock(scheduler_lock_);
    std::uint64_t               group_request_id = 0;
    for (auto& task : tasks) {
      task.task_id_ = id_generator_.GenerateID();
      if (task.request_id_ == 0) {
        if (group_request_id == 0) {
          group_request_id = next_request_id_++;
        }
        task.request_id_ = group_request_id;
      } else {
        next_request_id_ = std::max(next_request_id_, task.request_id_ + 1);
      }
      task.options_.render_desc_.frame_metadata_.presentation_request_id = task.request_id_;
    }
  }
  thread_pool_.Submit([this, tasks = std::move(tasks),
                       on_complete = std::move(on_complete)]() mutable {
    TaskOutcome outcome{.success = !tasks.empty(), .message = {}};
    for (auto& task : tasks) {
      diag::PreviewPerformance::NoteWorkerStart(task.request_id_);
      outcome = RunTask(task);
      if (!outcome.success) {
        break;
      }
    }
    // Every RunTask has returned: no render lock of the group is held.
    if (on_complete) {
      try {
        on_complete(outcome.success, std::move(outcome.message));
      } catch (...) {
      }
    }
  });
}

auto PipelineScheduler::RunTask(PipelineTask& task) -> TaskOutcome {
  const auto set_blocking_value = [&task](std::shared_ptr<ImageBuffer> value) {
    if (!task.options_.is_blocking_ || !task.result_) {
      return;
    }
    try {
      task.result_->set_value(std::move(value));
    } catch (...) {
    }
  };

  const auto set_blocking_exception = [&task]() {
    if (!task.options_.is_blocking_ || !task.result_) {
      return;
    }
    try {
      task.result_->set_exception(std::current_exception());
    } catch (...) {
    }
  };

  const auto task_cancelled = [&task]() {
    if (!task.cancel_requested_) {
      return false;
    }
    try {
      return task.cancel_requested_();
    } catch (...) {
      return true;
    }
  };

  const auto abandon = [&set_blocking_value]() {
    set_blocking_value(nullptr);
    return TaskOutcome{};
  };

  try {
    if (task_cancelled()) {
      return abandon();
    }
    if (task.prepare_) {
      bool prepared = false;
      try {
        prepared = (*task.prepare_)(task);
      } catch (const std::exception& ex) {
        set_blocking_exception();
        return {.success = false, .message = ex.what()};
      } catch (...) {
        set_blocking_exception();
        return {.success = false, .message = "Pipeline render failed"};
      }
      if (!prepared) {
        return abandon();
      }
    }
    if (task_cancelled()) {
      return abandon();
    }
    if (task.input_desc_ && !task.input_ && !task.prepared_input_) {
      task.input_ = std::make_shared<ImageBuffer>(
          ByteBufferLoader::LoadByteBufferFromImage(task.input_desc_));
    }
    if (task_cancelled()) {
      return abandon();
    }
    if ((!task.input_ && !task.prepared_input_) || !task.pipeline_executor_) {
      return abandon();
    }

    std::shared_ptr<ImageBuffer> result_copy;
    {
      // The executor's own lock: this task has the executor to itself from Apply through the
      // present handoff. Every executor belongs to one owner, so the lock is not shared with any
      // other module.
      std::unique_lock<std::mutex> render_lock(task.pipeline_executor_->GetRenderLock());
      const auto&                  render_desc   = task.options_.render_desc_;
      const PipelineApplyRequest   apply_request = task.MakeApplyRequest();

      IFrameSink*                  output_sink   = apply_request.sink;
      if (IsStaleForSink(output_sink, task.request_id_) || task_cancelled()) {
        return abandon();
      }

      if (!task.snapshot_) {
        throw std::runtime_error("PipelineScheduler: render task has no snapshot");
      }

      MarkSinkApplyStarted(output_sink, task.request_id_);

      auto result = task.pipeline_executor_->Apply(*task.snapshot_, task.input_, apply_request);

      if (IsStaleForSink(output_sink, task.request_id_)) {
        ALCEDO_LOG_DEBUG(Render) << "PipelineScheduler: request " << task.request_id_
                                 << " is stale for its sink after Apply";
        return abandon();
      }

      if (render_desc.render_type_ == RenderType::FAST_PREVIEW ||
          render_desc.render_type_ == RenderType::QUALITY_BASE_PREVIEW ||
          render_desc.render_type_ == RenderType::DETAIL_ROI_PREVIEW ||
          render_desc.render_type_ == RenderType::FULL_RES_PREVIEW) {
        const bool ok = result != nullptr;
        set_blocking_value(result);
        return {.success = ok, .message = {}};
      }

      bool result_has_cpu = false;
      if (result && result->cpu_data_valid_) {
        try {
          result_has_cpu = !result->GetCPUData().empty();
        } catch (...) {
          result_has_cpu = false;
        }
      }
      if (!result_has_cpu) {
        // Batch renders exist to return host pixels; a result without them is a failure.
        set_blocking_value(nullptr);
        return {.success = false, .message = "PipelineScheduler: render produced no host pixels"};
      }
      result_copy = std::make_shared<ImageBuffer>(result->GetCPUData());
    }

    if (task.options_.is_callback_ && task.callback_) {
      (*task.callback_)(*result_copy);
    }
    if (task.options_.is_seq_callback_ && task.seq_callback_) {
      (*task.seq_callback_)(*result_copy, task.task_id_);
    }
    set_blocking_value(result_copy);
    return {.success = true, .message = {}};
  } catch (const std::exception& ex) {
    set_blocking_exception();
    return {.success = false, .message = ex.what()};
  } catch (...) {
    set_blocking_exception();
    return {.success = false, .message = "Pipeline render failed"};
  }
}
};  // namespace alcedo

//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>

#include "edit/geometry/render_request.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/pipeline/pipeline_executor.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "edit/runtime/render_progress.hpp"
#include "image/image.hpp"
#include "image/image_buffer.hpp"
#include "type/type.hpp"
#include "ui/edit_viewer/frame_sink.hpp"

namespace alcedo {
struct PreparedRawInput;

enum class RenderType {
  FAST_PREVIEW,
  QUALITY_BASE_PREVIEW,
  DETAIL_ROI_PREVIEW,
  FULL_RES_PREVIEW,
  FULL_RES_EXPORT,
  THUMBNAIL
};

struct RenderDesc {
  RenderType           render_type_         = RenderType::FAST_PREVIEW;

  int                  x_                   = 0;
  int                  y_                   = 0;
  float                scale_factor_x_      = 1.0f;
  float                scale_factor_y_      = 1.0f;
  bool                 use_viewport_region_ = true;
  // Session renders freeze the viewport region when the request is submitted.
  // Legacy callers leave this empty and retain the live sink fallback.
  std::optional<ViewportRenderRegion> viewport_region_;
  FramePreviewMetadata frame_metadata_      = {};
  uint32_t             max_edge_            = 1024;       // max edge for thumbnail/export resize
  DecodeRes            decode_res_ = DecodeRes::QUARTER;  // RAW decode resolution for thumbnails
  // Copied unchanged into PipelineApplyRequest::geometry. Only the editor viewport port sets
  // RotatedUncroppedSource (Geometry panel open); thumbnail, export, and the remote image analysis
  // rendition keep the default. The AI Mask analysis render does not use a PipelineTask.
  DocumentGeometryUse  document_geometry_ = DocumentGeometryUse::ApplyCropAndRotation;
  /// Explicit internal final frame for a render whose transform is not stored in the document.
  std::optional<ImageGeometryParams>        final_frame_geometry_;
  // Editor frames only: the Mask coverage probe of the frame and the coverage channel of its frame
  // role (Mask ranges D9, D10). An interactive render copies both into PipelineApplyRequest.
  std::optional<MaskCoverageProbe> mask_coverage_probe_;
  IMaskCoverageSink*               mask_coverage_sink_ = nullptr;
  // Editor frames only: the Color Grade whose curve input the frame also counts (issue #888).
  // Only an interactive render of the whole edit frame copies it into PipelineApplyRequest; a
  // viewport region and a Detail patch render without it.
  std::optional<CurveInputHistogramRequest> curve_input_histogram_;
  // Editor frames only: the point that the frame also samples (issue #1457). Only an interactive
  // render of the whole edit frame copies it into PipelineApplyRequest, by the rule of the curve
  // input histogram.
  std::optional<PipelinePointSampleRequest> pipeline_point_sample_;
  // Editor frames only: false for a render that only samples a point (issue #1457). The interactive
  // render then has no frame sink and no Mask coverage probe, so it presents nothing; the point
  // sample and the curve input histogram still reach their sinks.
  bool                                      present_frame_ = true;
};

struct TaskOptions {
  RenderDesc                                render_desc_;

  bool                                      is_blocking_;      // if true, wait for the task to finish
  bool                                      is_callback_;      // if true, use callback to return result
  bool                                      is_seq_callback_;  // if true, use sequential callback to return result
  PriorityLevel                             task_priority_;    // task priority level, not used yet
  std::optional<ExportColorProfileConfig>   export_output_color_;
};
struct PipelineTask {
  uint32_t                                                    task_id_;
  std::shared_ptr<PipelineExecutor>                           pipeline_executor_;
  std::shared_ptr<ImageBuffer>                                input_;
  std::shared_ptr<Image>                                      input_desc_;
  // Batch only: a source already decoded at the task's decode resolution. A task that has it
  // needs neither input_ nor input_desc_.
  std::shared_ptr<const PreparedRawInput>                     prepared_input_;

  std::shared_ptr<std::promise<std::shared_ptr<ImageBuffer>>> result_;    // used for blocking tasks
  std::optional<std::function<void(ImageBuffer&)>>            callback_;  // used for callback tasks
  std::optional<std::function<void(ImageBuffer&, uint32_t)>>
                                                    seq_callback_;  // used for callback tasks
  // Runs on the worker before the input is loaded and before the executor render lock is taken.
  // The owner attaches its frame sink here; returning false drops the task without a result.
  std::optional<std::function<bool(PipelineTask&)>> prepare_;
  // Immutable graph this task renders. The owner freezes it before it schedules the task. Required
  // for every task that renders; a task without one fails.
  std::shared_ptr<const PipelineGraphSnapshot>           snapshot_;
  std::function<bool()>                             cancel_requested_;
  // Editor frames only: receives the steps of a render that reads the RAW file or runs the AI
  // Denoise model (AI Denoise plan, DN14). Copied into PipelineApplyRequest::progress.
  RenderProgressCallback                            render_progress_;
  // Optional control-plane completion (preview + export). Invoked once on every
  // terminal path so callers do not need a dedicated blocking worker thread.
  std::function<void(bool success, std::string message)> on_complete_;

  TaskOptions                                       options_;

  // Monotonic render request identity. Immutable after ScheduleTask stamps it.
  std::uint64_t                                     request_id_ = 0;

  [[nodiscard]] auto MakeApplyRequest() const -> PipelineApplyRequest;
};
};  // namespace alcedo

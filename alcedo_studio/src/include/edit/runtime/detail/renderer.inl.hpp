//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/graph/pipeline_graph_snapshot.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/develop_demosaic.hpp"
#include "edit/runtime/drt_display.hpp"
#include "edit/runtime/frame_presenter.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/mask_coverage_probe_record.hpp"
#include "edit/runtime/pipeline_apply_request.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "edit/runtime/render_progress.hpp"
#include "edit/runtime/renderer.hpp"
#include "edit/runtime/result_persistence.hpp"
#include "gpu/transient_allocation_policy.hpp"
#include "image/image_buffer.hpp"
#include "utils/diagnostics/error_record.hpp"
#include "utils/diagnostics/preview_performance.hpp"
#include "utils/logging/log.hpp"

namespace alcedo {
namespace detail {

/// The camera matrix of the AI Denoise gain match: the camera matrix of the render of @p develop
/// at D65 (issue 1055). A profile without one fails the render here, as it fails the camera colour
/// pass without AI Denoise.
inline auto AiDenoiseXyzToCamera(const DevelopPayload& develop) -> std::array<double, 9> {
  const auto resolved = ResolveDevelopXyzToCameraD65(develop);
  if (!resolved.ok) {
    throw std::runtime_error("AI Denoise: " +
                             ColorTransformFailureMessage(develop, resolved.error));
  }
  return resolved.xyz_to_camera;
}

/// ROI geometry of one GPU DAG render, at Debug level in alcedo.render.roi. Release builds compile
/// it out; Debug builds write it when QT_LOGGING_RULES enables alcedo.render.roi.debug.
template <class Backend>
void TraceGpuDagGeometry(const ExecutionPlan& plan, const RenderRequest& request,
                         const FrameCompletionSubmission& submission) {
  const auto& view     = request.view.visible_rect_in_edit_space;
  const auto& geometry = plan.geometry;
  ALCEDO_LOG_DEBUG(RenderRoi)
      << "gpu-dag-geometry backend=" << Backend::kName
      << " request=" << submission.metadata.presentation_request_id
      << " role=" << static_cast<int>(submission.metadata.frame_role)
      << " mode=" << static_cast<int>(submission.mode)
      << " decoded=" << geometry.decoded_extent.width << "x" << geometry.decoded_extent.height
      << " full_ref=" << geometry.full_reference_extent.width << "x"
      << geometry.full_reference_extent.height << " edit=" << geometry.edit_extent.width << "x"
      << geometry.edit_extent.height << " roi=" << view.x << "," << view.y << "," << view.w << ","
      << view.h << " native_roi=" << static_cast<float>(geometry.edit_extent.width) * view.w << "x"
      << static_cast<float>(geometry.edit_extent.height) * view.h
      << " viewport_target=" << request.view.viewport_extent.width << "x"
      << request.view.viewport_extent.height << " max_edge=" << request.resolution.max_edge
      << " render=" << geometry.render_extent.width << "x" << geometry.render_extent.height
      << " filter=" << static_cast<int>(geometry.filter) << " viewer_nearest_expand="
      << (!view.IsFullFrame() &&
                  (request.view.viewport_extent.width > geometry.render_extent.width ||
                   request.view.viewport_extent.height > geometry.render_extent.height)
              ? 1
              : 0)
      << " required_decoded=" << geometry.required_decoded_region.x << ","
      << geometry.required_decoded_region.y << "," << geometry.required_decoded_region.width << ","
      << geometry.required_decoded_region.height;
}

}  // namespace detail

template <class Backend>
auto Renderer<Backend>::Render(const PipelineGraphSnapshot&        snapshot,
                               const std::shared_ptr<ImageBuffer>& input, DecodeRes decode_res,
                               const RenderRequest& request, IFrameSink* sink,
                               const FrameCompletionSubmission& submission,
                               bool require_host_output,
                               const std::optional<ExportColorProfileConfig>& output_color)
    -> std::shared_ptr<ImageBuffer> {
  PipelineApplyRequest apply;
  apply.geometry            = request;
  apply.decode_res          = decode_res;
  apply.role                = role_;
  apply.require_host_output = require_host_output;
  apply.sink                = sink;
  apply.submission          = submission;
  apply.output_color        = output_color;
  return Render(snapshot, input, apply);
}

template <class Backend>
auto Renderer<Backend>::Render(const PipelineGraphSnapshot&        snapshot,
                               const std::shared_ptr<ImageBuffer>& input,
                               const PipelineApplyRequest&         request)
    -> std::shared_ptr<ImageBuffer> {
  return RenderImage(snapshot, input, request).pixels;
}

template <class Backend>
auto Renderer<Backend>::RenderImage(const PipelineGraphSnapshot&        snapshot,
                                    const std::shared_ptr<ImageBuffer>& input,
                                    const PipelineApplyRequest& request) -> RenderedPipelineImage {
  try {
    return RenderImageWithMemoryRetry(snapshot, input, request);
  } catch (const std::exception& error) {
    // The point sample of a failed render: its receiver gets the reason once, after the last try.
    if (request.pipeline_point_sample.has_value() &&
        request.pipeline_point_sample->sink != nullptr) {
      const auto& sample = *request.pipeline_point_sample;
      sample.sink->PublishPipelinePointSampleFailure(
          PipelinePointSampleFailure{sample.stage, sample.grade_id, sample.u, sample.v,
                                     std::string("the render failed: ") + error.what()});
    }
    throw;
  }
}

template <class Backend>
auto Renderer<Backend>::RenderImageWithMemoryRetry(const PipelineGraphSnapshot&        snapshot,
                                                   const std::shared_ptr<ImageBuffer>& input,
                                                   const PipelineApplyRequest&         request)
    -> RenderedPipelineImage {
  if constexpr (requires { requires Backend::kEnforcesDeviceMemoryLimit; }) {
    // Out of device memory (#1301): the render gives back the GPU caches of this renderer (the
    // published results, the transients, the kept memory, and the AI Denoise session) and runs one
    // more time. The prepared sources and plans are host memory and stay.
    try {
      return RenderImageOnce(snapshot, input, request);
    } catch (const std::exception& error) {
      if (ErrorRecordFromException(error).category != ErrorCategory::OutOfDeviceMemory) {
        throw;
      }
      ALCEDO_LOG_WARN(Render) << Backend::kName
                              << " render is out of device memory; the GPU caches are released and "
                                 "the render runs again: "
                              << error.what();
      ReleaseDeviceResources();
    }
    try {
      return RenderImageOnce(snapshot, input, request);
    } catch (const std::exception& error) {
      // The smallest preview size failed too: the record of the text gets the backend scope.
      if (request.decode_res == DecodeRes::EIGHTH &&
          ErrorRecordFromException(error).category == ErrorCategory::OutOfDeviceMemory) {
        throw std::runtime_error(std::string(error.what()) +
                                 std::string(kSmallestRenderOutOfDeviceMemoryText));
      }
      throw;
    }
  } else {
    return RenderImageOnce(snapshot, input, request);
  }
}

template <class Backend>
auto Renderer<Backend>::RenderImageOnce(const PipelineGraphSnapshot&        snapshot,
                                        const std::shared_ptr<ImageBuffer>& input,
                                        const PipelineApplyRequest&         request)
    -> RenderedPipelineImage {
  if (request.role != role_) {
    throw std::invalid_argument("Renderer: request role does not match the renderer role");
  }
  const bool interactive = role_ == ExecutorRole::Interactive;
  if (request.prepared_input) {
    if (interactive) {
      throw std::invalid_argument("Renderer: an interactive render takes encoded bytes only");
    }
    // PNG, TIFF and OpenEXR decode at full size at every decode resolution, and
    // GeometryResample scales them on the device; only scaled decodes must match the request.
    const auto& prepared_input   = *request.prepared_input;
    const bool  full_size_raster = prepared_input.input_kind == RawInputKind::RasterRgb &&
                                  prepared_input.downsample_passes == 0;
    if (!full_size_raster &&
        prepared_input.downsample_passes != DecodeResToDownsamplePasses(request.decode_res)) {
      throw std::invalid_argument("Renderer: prepared input does not match the decode resolution");
    }
  } else if (!input || !input->buffer_valid_) {
    throw std::runtime_error("Renderer: product path requires encoded image bytes");
  }
  if (request.mask_coverage_probe.has_value()) {
    if (!interactive || request.sink == nullptr || request.mask_coverage_sink == nullptr) {
      throw std::invalid_argument(
          "Renderer: a Mask coverage probe needs an interactive render with a frame sink and a "
          "coverage sink");
    }
  }
  if (request.curve_input_histogram.has_value() &&
      (!interactive || request.curve_input_histogram->sink == nullptr)) {
    throw std::invalid_argument(
        "Renderer: a curve input histogram needs an interactive render and a histogram sink");
  }
  if (request.pipeline_point_sample.has_value() &&
      (!interactive || request.pipeline_point_sample->sink == nullptr)) {
    throw std::invalid_argument(
        "Renderer: a pipeline point sample needs an interactive render and a sample sink");
  }
  if (interactive) {
    const auto key = RenderBindingKey::Of(snapshot);
    if (binding_.has_value() && *binding_ != key) {
      ReleaseBinding();
    }
    binding_ = key;
  }
  const PipelineDocument& document = snapshot.Document();
  // AI Denoise (integration plan, DN6, D12): the model runs for a full-size render with the switch
  // on. A reduced render (thumbnail, semantic input image) renders the CFA path.
  const auto* const       denoise_develop = document.Develop();
  const bool run_ai_denoise = ai_denoise_ != nullptr && request.decode_res == DecodeRes::FULL &&
                              denoise_develop != nullptr &&
                              denoise_develop->Params().Params().ai_denoise.has_value();

  // Encoded bytes; empty when the request carries a prepared input.
  std::span<const std::byte> encoded_bytes;
  if (input && input->buffer_valid_) {
    auto& encoded = input->GetBuffer();
    encoded_bytes = std::span<const std::byte>{reinterpret_cast<const std::byte*>(encoded.data()),
                                               encoded.size()};
  }
  EnsureDevice();
  if constexpr (requires(RenderDevice& device) { device.CommandContext().SetExportSplit(true); }) {
    // Vulkan (plan #1036 section 4.2): a full-resolution export goes to the queue in submissions
    // of a bounded GPU time; a preview and a thumbnail are one submission each.
    device_->CommandContext().SetExportSplit(
        !interactive && request.geometry.resolution.quality == RenderQuality::Export);
  }
  if constexpr (requires(RenderDevice& device) {
                  device.Workspace().Device().SetKeepFreedMemory(true);
                }) {
    // Vulkan (#1283): an export keeps the device memory it gives back for the next export of the
    // queue, which then takes no new memory that Windows clears first, and the AI Denoise session
    // (#1287). The owner of the queue gives it back with ReleaseBinding when the queue ends; any
    // other render gives it back now.
    device_->Workspace().Device().SetKeepFreedMemory(
        !interactive && request.geometry.resolution.quality == RenderQuality::Export);
  }

  std::optional<PreparedSourceCache::Lease> prepared_lease;
  std::shared_ptr<const PreparedRawInput>   batch_prepared;
  ExecutionPlan                             plan;
  RenderDevice* const                       render_device = device_.get();
  struct BoundPreviewRequest {
    BoundPreviewRequest(RenderDevice& render_device, std::uint64_t request_id, bool present)
        : device(render_device) {
      diag::PreviewPerformance::BindCurrentRequest(request_id);
      if constexpr (requires { device.CommandContext().SetPreviewTimingRequest(request_id); }) {
        device.CommandContext().SetPreviewTimingRequest(
            present && diag::PreviewPerformanceEnabled() ? request_id : 0);
      }
    }
    ~BoundPreviewRequest() {
      if constexpr (requires { device.CommandContext().SetPreviewTimingRequest(0); }) {
        device.CommandContext().SetPreviewTimingRequest(0);
      }
      diag::PreviewPerformance::ClearCurrentRequest();
    }
    RenderDevice& device;
  };
  BoundPreviewRequest    bound_request(*render_device,
                                       request.submission.metadata.presentation_request_id,
                                       interactive && request.sink != nullptr);
  // The steps of the render (DN14): only a render that reads the RAW file or runs the model
  // reports them; a render that reads the caches reports nothing.
  RenderProgressReporter progress;
  // The tiles of a model run, for DenoiseModelSession::Denoise.
  const auto denoise_with_progress = [&](const PreparedRawInput& cfa, std::string_view version,
                                         const std::array<double, 9>& camera) {
    progress.AiDenoiseTiles(0, 0);
    DenoiseRunMemory run_memory;
    if constexpr (requires { requires Backend::kEnforcesDeviceMemoryLimit; }) {
      auto& backend = render_device->Workspace().Device();
      if (backend.KeepsFreedMemory()) {
        // An export (#1287) keeps the tile size of a loaded session: a larger one would take the
        // memory of the Develop after the run.
        run_memory.keep_held_tile_size = true;
        if (!ai_denoise_->IsSessionLoaded()) {
          // An export that creates the session: the device gives back the memory that it kept
          // for this Develop, so that the session has room for its tiles, and the tile size
          // leaves that much free for the Develop after the run, with the reserve of the memory
          // limit of the device. A session that the Develop then keeps stays for the next photos
          // of the queue with their kept memory.
          run_memory.reserve_bytes = backend.KeptMemoryBytes() + Backend::kBudgetReserveBytes;
          backend.ReleaseKeptMemory();
        }
      }
    }
    auto denoised = ai_denoise_->Denoise(
        cfa, version, camera,
        [&](int completed, int total) { progress.AiDenoiseTiles(completed, total); },
        run_memory);
    if constexpr (requires { requires Backend::kEnforcesDeviceMemoryLimit; }) {
      // The session keeps its memory arena for the next run (up to 2.7 GB with tiles of 1536),
      // on the heap that the Develop of this render allocates from next (#1271).
      auto& backend = render_device->Workspace().Device();
      if (backend.KeepsFreedMemory()) {
        // An export keeps the session for the next export of its queue, which then creates no
        // session and compiles no tile shape (#1287). The session is kept memory of the device:
        // the device releases it with its own kept memory at the end of the queue, and before a
        // Develop allocation that would go above the memory limit.
        backend.KeepMemoryOutsideTheDevice([session = ai_denoise_]() noexcept {
          try {
            session->Release();
          } catch (...) {
          }
        });
      } else {
        // The next run creates the session again.
        ai_denoise_->Release();
      }
    }
    return denoised;
  };
  if (interactive) {
    if (run_ai_denoise) {
      const auto version = ai_denoise_->InstalledModelVersion();
      const auto camera  = detail::AiDenoiseXyzToCamera(denoise_develop->Params().Params());
      if (request.progress && !source_cache_.HoldsDenoised(encoded_bytes, version, camera)) {
        const bool read_raw = !source_cache_.HoldsEncoded(encoded_bytes, DecodeRes::FULL);
        progress            = RenderProgressReporter(request.progress, read_raw, true);
        if (read_raw) {
          progress.ReadRawStarted();
        }
      }
      prepared_lease.emplace(source_cache_.AcquireDenoised(
          encoded_bytes, version, camera, [&](const PreparedRawInput& cfa) {
            return denoise_with_progress(cfa, version, camera);
          }));
    } else {
      if (request.progress && !source_cache_.HoldsEncoded(encoded_bytes, request.decode_res)) {
        progress = RenderProgressReporter(request.progress, true, false);
        progress.ReadRawStarted();
      }
      prepared_lease.emplace(source_cache_.AcquireEncoded(encoded_bytes, request.decode_res));
    }
    plan = plan_cache_.GetOrCompile(document, prepared_lease->Get().CompileSource());
  } else {
    // A batch render unpacks at each render, so it runs the model at each render.
    const bool batch_unpack = !request.prepared_input;
    progress = RenderProgressReporter(request.progress, batch_unpack, run_ai_denoise && batch_unpack);
    if (batch_unpack) {
      progress.ReadRawStarted();
    }
    batch_prepared = request.prepared_input
                         ? request.prepared_input
                         : std::make_shared<const PreparedRawInput>(
                               unpack_(encoded_bytes, request.decode_res));
    if (run_ai_denoise && batch_unpack &&
        batch_prepared->CompileSource().kind == DevelopInputKind::BayerCfa) {
      const auto version = ai_denoise_->InstalledModelVersion();
      const auto camera  = detail::AiDenoiseXyzToCamera(denoise_develop->Params().Params());
      batch_prepared     = std::make_shared<const PreparedRawInput>(
          denoise_with_progress(*batch_prepared, version, camera));
    }
    diag::PreviewCpuInterval compile(diag::PreviewCpuStage::PlanCompile);
    plan = GraphCompiler::CompileStatic(document, batch_prepared->CompileSource(),
                                        Backend::kCapabilityVersion);
  }
  GraphCompiler::BindFrameGeometry(plan, document, request.geometry);
  plan.output_color_override = request.output_color;
  if (diag::PreviewPerformanceEnabled()) {
    diag::PreviewPerformance::NoteRenderExtent(plan.geometry.render_extent.width,
                                               plan.geometry.render_extent.height);
  }
  detail::TraceGpuDagGeometry<Backend>(plan, request.geometry, request.submission);
  const auto& prepared = interactive ? prepared_lease->Get() : *batch_prepared;
  const auto  persistence =
      interactive ? ResultPersistenceScopeForRole(request.submission.metadata.frame_role)
                  : ResultPersistenceScope::AllCurrentResults;
  if (diag::PreviewPerformanceEnabled()) {
    diag::PreviewDevelopDecodeParams develop;
    switch (request.decode_res) {
      case DecodeRes::HALF:
        develop.decode_res = diag::PreviewDecodeRes::Half;
        break;
      case DecodeRes::QUARTER:
        develop.decode_res = diag::PreviewDecodeRes::Quarter;
        break;
      case DecodeRes::EIGHTH:
        develop.decode_res = diag::PreviewDecodeRes::Eighth;
        break;
      case DecodeRes::FULL:
      default:
        develop.decode_res = diag::PreviewDecodeRes::Full;
        break;
    }
    switch (prepared.CompileSource().kind) {
      case DevelopInputKind::XTransCfa:
        develop.cfa = diag::PreviewCfaKind::XTrans;
        break;
      case DevelopInputKind::DenoisedRgb:
        develop.cfa        = diag::PreviewCfaKind::Bayer;
        develop.upload_rgb = true;
        develop.layout     = diag::PreviewDevelopLayout::UploadRgb;
        break;
      case DevelopInputKind::DirectRgb:
      case DevelopInputKind::Raster:
        develop.cfa        = diag::PreviewCfaKind::DirectRgb;
        develop.upload_rgb = true;
        develop.layout     = diag::PreviewDevelopLayout::UploadRgb;
        break;
      case DevelopInputKind::BayerCfa:
      default:
        develop.cfa = diag::PreviewCfaKind::Bayer;
        break;
    }
    const auto* develop_node = document.Develop();
    const auto  method       = develop_node == nullptr
                                   ? RawDemosaicMethod::Legacy
                                   : ResolveDevelopDemosaicMethod(develop_node->Params().Params(),
                                                                  prepared.CompileSource());
    develop.demosaic         = method == RawDemosaicMethod::NeuralEngine
                                   ? diag::PreviewDemosaicMethod::NeuralEngine
                               : method == RawDemosaicMethod::Lmmse ? diag::PreviewDemosaicMethod::Lmmse
                                                                    : diag::PreviewDemosaicMethod::Legacy;
    develop.highlights_reconstruct =
        develop_node != nullptr && develop_node->Params().Params().highlights_reconstruct;
    develop.downsample_passes = prepared.downsample_passes;
    develop.host_width        = prepared.host_extent.width;
    develop.host_height       = prepared.host_extent.height;
    develop.develop_width     = plan.source.develop_output_extent.width;
    develop.develop_height    = plan.source.develop_output_extent.height;
    develop.full_ref_width    = plan.source.full_reference_extent.width;
    develop.full_ref_height   = plan.source.full_reference_extent.height;
    diag::PreviewPerformance::NoteDevelopDecode(develop);
  }
  const auto release_batch_resources = [&]() {
    if (interactive) {
      return;
    }
    render_device->Workspace().Images().DiscardUnpublished();
    render_device->WaitIdle();
    render_device->Workspace().ReleaseSessionResources();
    render_device->ReleaseNeuralDemosaicWorkspace();
  };
  // A batch task is one binding: it releases every result resource after a failure too.
  // The release must not replace the render error, so a release error is not reported.
  const auto release_batch_resources_after_failure = [&]() noexcept {
    try {
      release_batch_resources();
    } catch (...) {
    }
  };

  std::optional<MaskCoverageProbeRecord<Backend>> probe;
  if (request.mask_coverage_probe.has_value()) {
    probe.emplace(MaskCoverageProbeRecord<Backend>{*request.mask_coverage_probe});
  }
  std::optional<CurveInputHistogramRecord> histogram;
  if (request.curve_input_histogram.has_value()) {
    histogram.emplace(CurveInputHistogramRecord{request.curve_input_histogram->grade_id});
  }
  std::optional<PipelinePointSampleRecord> point_sample;
  if (request.pipeline_point_sample.has_value()) {
    point_sample.emplace(PipelinePointSampleRecord::Of(*request.pipeline_point_sample));
  }
  if (interactive && request.sink != nullptr) {
    // Each display target keeps the results of its own viewport (#1498). A frame without a sink
    // (a point sample) reads the results of the target that rendered last.
    render_device->Workspace().SetResultView(reinterpret_cast<std::uintptr_t>(request.sink));
  }
  GraphValueId output_id;
  try {
    diag::PreviewCpuInterval encode(diag::PreviewCpuStage::Encode);
    output_id = render_device->Execute(plan, prepared, document, false,
                                       interactive ? TransientAllocationPolicy::SessionPacked
                                                   : TransientAllocationPolicy::ExactRelease,
                                       persistence, probe.has_value() ? &*probe : nullptr,
                                       histogram.has_value() ? &*histogram : nullptr,
                                       progress.Active() ? &progress : nullptr,
                                       point_sample.has_value() ? &*point_sample : nullptr);
  } catch (...) {
    // PlanExecutor has already cancelled the render and reported the error.
    release_batch_resources_after_failure();
    throw;
  }
  if (diag::PreviewPerformanceEnabled()) {
    diag::PreviewPerformance::NoteResourceSnapshot(
        render_device->Workspace().CaptureResourceSnapshot());
  }

  ViewerDisplayConfig display_config{};
  if (request.output_color.has_value()) {
    display_config.encoding_space = request.output_color->encoding_space;
    display_config.encoding_eotf  = request.output_color->encoding_eotf;
    display_config.peak_luminance = request.output_color->peak_luminance;
  } else if (const auto* drt = document.Drt()) {
    display_config = ViewerDisplayConfigFromDrt(drt->Params().Params());
  }

  const auto finish_successful_session = [&]() {
    if (!interactive) {
      release_batch_resources();
      return;
    }
    render_device->PublishResults();
    render_device->Workspace().ResultInvalidation().CompleteMatchingImages(
        render_device->Workspace().Images());
    if (persistence != ResultPersistenceScope::SensorDevelopOnly) {
      return;
    }
    render_device->WaitIdle();
    if (request.sink == nullptr) {
      render_device->Workspace().Images().DiscardUnpublished();
    } else {
      render_device->Workspace().Images().ReleaseUnpublishedExcept(output_id);
    }
  };

  // The probed coverage follows its photo frame: same identity, same geometry.
  const auto publish_probe = [&]() -> MaskCoverageProbeOutcome {
    if (!probe.has_value()) {
      return MaskCoverageProbeOutcome::NotRequested;
    }
    const auto& metadata = request.submission.metadata;
    return PublishMaskCoverageProbe<Backend>(
        *render_device, *probe,
        MaskCoveragePresentation{
            MaskCoverageFrameIdentity{metadata.presentation_request_id, metadata.session_epoch,
                                      metadata.image_identity},
            plan.output_geometry},
        *request.mask_coverage_sink, plan.output_region);
  };

  // The curve input histogram follows its photo frame: same identity. A plan without the
  // requested Grade gives a histogram with no counts, so the receiver shows no older counts.
  const auto publish_histogram = [&]() {
    if (!histogram.has_value()) {
      return;
    }
    const auto&         metadata = request.submission.metadata;
    CurveInputHistogram result;
    result.grade_id                = histogram->grade_id;
    result.image_identity          = metadata.image_identity;
    result.session_epoch           = metadata.session_epoch;
    result.presentation_request_id = metadata.presentation_request_id;
    if (histogram->recorded) {
      result.counts       = ReadCurveInputHistogramCounts(*render_device, histogram->grade_id);
      result.sample_count = histogram->sample_count;
      if (histogram->map.has_value()) {
        result.input_map = ReadCurveInputMap(*render_device, histogram->grade_id, *histogram->map);
      }
    }
    request.curve_input_histogram->sink->PublishCurveInputHistogram(std::move(result));
  };

  // The point sample follows its photo frame. A plan without the requested Color Grade reports a
  // failure, so the receiver knows that no sample of this request comes.
  const auto publish_point_sample = [&]() {
    if (!point_sample.has_value()) {
      return;
    }
    auto&      sink    = *request.pipeline_point_sample->sink;
    const auto failure = [&](std::string_view reason) {
      return PipelinePointSampleFailure{point_sample->stage, point_sample->grade_id,
                                        point_sample->u, point_sample->v, std::string(reason)};
    };
    if (!point_sample->recorded) {
      sink.PublishPipelinePointSampleFailure(failure(kPipelinePointSampleGradeNotInPlan));
      return;
    }
    auto sample =
        PipelinePointSampleFromSums(*point_sample, ReadPipelinePointSampleSums(*render_device));
    if (!sample.has_value()) {
      sink.PublishPipelinePointSampleFailure(failure("no pixel of the square is in the image"));
      return;
    }
    sink.PublishPipelinePointSample(std::move(*sample));
  };

  try {
    if (request.sink != nullptr) {
      // Attach the exact resolved geometry so viewer-side Mask mapping uses the
      // frame being presented instead of a separately derived document mapping.
      FrameCompletionSubmission presented = request.submission;
      presented.geometry                  = plan.output_geometry;
      // A region frame enlarged for its neighborhood operations presents its requested pixels
      // (#1492).
      FramePresenter<Backend>::Present(*render_device, output_id, *request.sink, presented,
                                       display_config, plan.output_region);
      if (IsRenderReferenceFrame(presented.mode, presented.metadata.frame_role)) {
        presented_frame_geometry_ = plan.output_geometry;
      }
    }
    if (request.require_host_output) {
      auto host = FramePresenter<Backend>::Download(*render_device, output_id, plan.output_region);
      finish_successful_session();
      const auto coverage = publish_probe();
      publish_histogram();
      publish_point_sample();
      return {.pixels        = std::move(host),
              .geometry      = plan.output_geometry,
              .display       = display_config,
              .mask_coverage = coverage};
    }
    finish_successful_session();
    const auto coverage = publish_probe();
    publish_histogram();
    publish_point_sample();
    return {.pixels        = std::make_shared<ImageBuffer>(),
            .geometry      = plan.output_geometry,
            .display       = display_config,
            .mask_coverage = coverage};
  } catch (const std::exception& ex) {
    try {
      if (render_device->Workspace().IsRendering()) {
        render_device->CancelRender();
      } else {
        render_device->WaitIdle();
      }
      render_device->Workspace().Images().DiscardUnpublished();
    } catch (...) {
      // Preserve the original presentation/download error. The device destructor or
      // session teardown still owns the last-resort wait and resource release.
    }
    release_batch_resources_after_failure();
    render_device->ReportError(ex.what());
    throw;
  }
}

}  // namespace alcedo

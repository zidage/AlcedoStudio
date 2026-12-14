//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <exception>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/runtime/compiled_grade_mask.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/dehaze_analysis_plan.hpp"
#include "edit/runtime/develop_ai_denoise.hpp"
#include "edit/runtime/develop_demosaic.hpp"
#include "edit/runtime/develop_transient.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/gpu_node_pass_stats.hpp"
#include "edit/runtime/gpu_work_sample.hpp"
#include "edit/runtime/graph_compiler.hpp"
#include "edit/runtime/mask_coverage_probe_record.hpp"
#include "edit/runtime/pass_encoder.hpp"
#include "edit/runtime/pass_kind.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "edit/runtime/render_progress.hpp"
#include "edit/runtime/result_persistence.hpp"
#include "edit/runtime/runtime_invalidation.hpp"
#include "edit/runtime/texture_format.hpp"
#include "gpu/transient_allocation_policy.hpp"
#include "utils/diagnostics/preview_performance.hpp"

namespace alcedo {

/**
 * @brief Shared validity skip, encode, cancel, and publish flow for one plan.
 *
 * Skip units match CUDA DAG cache boundaries. A failed encode cancels the
 * incomplete submission and does not publish new revisions. There is no
 * CPU or alternate-backend substitute.
 *
 * @tparam Backend Render backend whose PassEncoder specializations perform GPU work.
 */
template <class Backend>
class PlanExecutor {
 public:
  /**
   * @brief Execute compiled passes that miss the result cache.
   *
   * @param device Interactive or batch device that owns workspace and stats.
   * @param publish_on_success When true, publishes unpublished writes after EndRender.
   *        Product present paths pass false and publish after the sink succeeds.
   * @param persistence Which published results this task may look up or replace.
   *        QualityBase uses @ref ResultPersistenceScope::SensorDevelopOnly.
   * @param probe Optional Mask coverage probe (Mask ranges plan D8). When the R8
   *        `effective_output` of the probed Mask is bound (executed or a valid result), the
   *        render also records RecordMaskValueDisplay into a coverage display target and sets
   *        `probe->target`. A probe with a candidate (#604) records the candidate of the probed
   *        Grade with RecordMaskCandidateRangeDisplay instead. The probe changes no result key
   *        and no photo pass.
   * @param histogram Optional curve input histogram (issue #888). The grade pass of the Grade
   *        with `histogram->grade_id` also records the histogram of its curve input and sets
   *        `recorded`. It changes no result key and no photo pixel.
   * @param progress Optional receiver of the Develop groups (AI Denoise plan, DN14): each group
   *        (Sensor, Lens and geometry, Color, each Color Grade, Display) is reported when it
   *        starts, also when its result is valid and it records nothing. The Sensor group ends
   *        with a wait for the device; the later groups wait only with ExactRelease.
   * @param point_sample Optional pipeline point sample (issue #1457). DevelopCameraRgb records
   *        the square of `geometry:scene_source` after GeometryResample (or its valid result) and
   *        before ExactRelease releases it. GradeInput and GradeHlsInput are recorded by the grade
   *        pass of the Grade with `point_sample->grade_id`. Sets `recorded`; when the plan has no
   *        such Grade, `recorded` stays false. It changes no result key and no photo pixel.
   * @return Display GraphValueId of the compiled plan.
   * @throws std::exception from encode, upload, or submit after CancelRender.
   */
  template <class Device>
  static auto Execute(
      Device& device, const ExecutionPlan& plan, const PreparedRawInput& input,
      const PipelineDocument& document, bool publish_on_success,
      TransientAllocationPolicy         transient_policy = TransientAllocationPolicy::SessionPacked,
      ResultPersistenceScope            persistence = ResultPersistenceScope::AllCurrentResults,
      MaskCoverageProbeRecord<Backend>* probe       = nullptr,
      CurveInputHistogramRecord* histogram = nullptr, RenderProgressReporter* progress = nullptr,
      PipelinePointSampleRecord* point_sample = nullptr) -> GraphValueId {
    try {
      const int  grade_count = static_cast<int>(plan.grade_nodes.size());
      const int  group_count = DevelopGroupCount(grade_count);
      const auto report_group = [&](DevelopGroup group, int index, int grade_index = 0) {
        if (progress != nullptr) {
          progress->DevelopGroupStarted(group, index, group_count, grade_index,
                                        group == DevelopGroup::ColorGrade ? grade_count : 0);
        }
      };
      if (probe != nullptr) {
        probe->target = nullptr;
      }
      if (histogram != nullptr) {
        histogram->recorded     = false;
        histogram->sample_count = 0;
      }
      if (point_sample != nullptr) {
        point_sample->recorded = false;
      }
      auto& workspace = device.Workspace();
      workspace.TransientBuffers().SetAllocationPolicy(transient_policy);
      const bool exact_release =
          transient_policy == TransientAllocationPolicy::ExactRelease;
      if constexpr (requires(Backend& backend, const ExecutionPlan& compiled) {
                      backend.WarmUpPlan(compiled);
                    }) {
        workspace.Device().WarmUpPlan(plan);
      }
      device.BeginRender();
      workspace.SetResultPersistence(persistence, plan.sensor_linear_output);
      workspace.AlignParameterLayout(plan.static_key.topology_hash);
      auto&      invalidation  = workspace.ResultInvalidation();
      workspace.PrepareResultValidity(plan, document, input);
      const ImageExtent sensor_extent{plan.source.develop_output_extent.width,
                                      plan.source.develop_output_extent.height};
      const ImageExtent geometry_extent{plan.geometry.render_extent.width,
                                        plan.geometry.render_extent.height};
      const auto completed     = workspace.Device().CompletedSubmission();
      auto&      stats         = device.PassStats();
      const auto hits_before      = workspace.Images().ContentHitCount();
      const auto misses_before    = workspace.Images().ContentMissCount();
      const auto lookups_before   = workspace.Images().LookupCount();
      const auto revision_before  = workspace.Images().RevisionMissCount();
      const auto represent_before = workspace.Images().RepresentationMissCount();
      const auto publishes_before = workspace.Images().PersistentPublishCount();

      report_group(DevelopGroup::Sensor, 0);
      bool sensor_developed = false;
      {
        const auto develop_kind = plan.Contains(GpuPassKind::UploadRgb)
                                      ? diag::PreviewPassKind::UploadRgb
                                      : diag::PreviewPassKind::UploadRaw;
        diag::PreviewPassInterval develop_pass(plan.sensor_linear_output.producer.Value(),
                                               develop_kind);
        // A render that needs the AI Denoise model and has no denoised input reports the error;
        // it never renders the photo without the noise reduction (plan section 1.4).
        if (const auto* develop_node = document.Develop(); develop_node != nullptr) {
          RequireDevelopInputForAiDenoise(develop_node->Params().Params(), plan.source);
        }
        if (BindOrMiss(workspace, invalidation, plan.sensor_linear_output, sensor_extent, completed,
                       stats)) {
          develop_pass.SetState(diag::PreviewExecutionState::Skipped);
          ++stats.sensor_develop_skip;
        } else {
          const auto* develop_node = document.Develop();
          const auto  develop_method =
              develop_node == nullptr
                  ? RawDemosaicMethod::Legacy
                  : ResolveDevelopDemosaicMethod(develop_node->Params().Params(), plan.source);
          const bool highlights_reconstruct =
              develop_node != nullptr && develop_node->Params().Params().highlights_reconstruct;
          const auto h2d_before = workspace.Device().HostToDeviceBytes();
          workspace.ReleaseStalePublishedImagesAndIdleTextures(plan.sensor_linear_output);
          {
            GpuWorkSample<Device> gpu(device);
            try {
              if (plan.Contains(GpuPassKind::UploadRgb)) {
                PassEncoder<Backend, GpuPassKind::UploadRgb>::Encode(device, plan, input, document);
              } else {
                PassEncoder<Backend, GpuPassKind::UploadRaw>::Encode(device, plan, input, document);
              }
            } catch (const std::exception& ex) {
              const std::string_view what = ex.what();
              if (what.find("TransientBufferArena") == std::string_view::npos) {
                throw;
              }
              throw std::runtime_error(DescribeDevelopTransientFailure(
                  plan.source, RawDemosaicMethodToString(develop_method), highlights_reconstruct,
                  ex.what()));
            }
          }
          stats.source_h2d_bytes += workspace.Device().HostToDeviceBytes() - h2d_before;
          ++stats.source_h2d_count;
          Record(device, invalidation, plan.sensor_linear_output, sensor_extent);
          ++stats.sensor_develop_execute;
          sensor_developed = true;
          // Develop intermediates are not a cache. Finish remaining recorded work so
          // backend-owned scratch can be destroyed before Geometry allocates display textures.
          {
            diag::PreviewCpuInterval wait(diag::PreviewCpuStage::Wait);
            workspace.Device().SynchronizeRecordedWork(device.CommandContext());
          }
        }
      }
      if constexpr (requires(Device& d) { d.ReleaseNeuralDemosaicWorkspace(); }) {
        device.ReleaseNeuralDemosaicWorkspace();
      }
      workspace.TransientBuffers().Reset();
      if (sensor_developed) {
        // Only Develop scratch is freed. A render that reuses the developed image keeps the slabs
        // of the later stages: taking them from the driver again for each slider step cost the
        // Vulkan preview about 8 ms, while Windows cleared the new memory (#1269).
        workspace.TransientBuffers().ReleaseDeviceMemory();
      }

      if (plan.dehaze) {
        PrepareDehazeAnalysis(device, plan, input, document, persistence);
      }
      const auto scene = EncodeScene(device, plan, input, document, exact_release, probe, histogram,
                                     point_sample, report_group);

      report_group(DevelopGroup::Display, group_count - 1);
      {
        // The display result covers both passes: a valid display skips the scene decode too.
        const bool display_valid = BindOrMiss(workspace, invalidation, plan.display_output,
                                              geometry_extent, completed, stats);
        FrameSceneBinding linear_scene = scene;
        if (!display_valid && plan.dehaze) {
          linear_scene = ApplyDehaze(device, plan, scene);
        }
        {
          diag::PreviewPassInterval diffusion_pass(plan.drt.node_id.Value(),
                                                   diag::PreviewPassKind::DiffusionFilter);
          if (display_valid) {
            diffusion_pass.SetState(diag::PreviewExecutionState::Skipped);
            ++stats.diffusion_filter_skip;
          } else {
            GpuWorkSample<Device> gpu(device);
            linear_scene = PassEncoder<Backend, GpuPassKind::DiffusionFilter>::Encode(
                device, plan, input, document, linear_scene);
            ++stats.diffusion_filter_execute;
          }
        }
        diag::PreviewPassInterval drt_pass(plan.display_output.producer.Value(),
                                           diag::PreviewPassKind::Drt);
        if (display_valid) {
          drt_pass.SetState(diag::PreviewExecutionState::Skipped);
          ++stats.drt_skip;
        } else {
          GpuWorkSample<Device> gpu(device);
          PassEncoder<Backend, GpuPassKind::Drt>::Encode(device, plan, input, document,
                                                         linear_scene);
          Record(device, invalidation, plan.display_output, geometry_extent);
          ++stats.drt_execute;
        }
      }
      if (exact_release && scene.IsCachedImage()) {
        workspace.Device().SynchronizeRecordedWork(device.CommandContext());
        workspace.ReleaseConsumedImage(scene.graph_id);
      }

      stats.result_content_hits += workspace.Images().ContentHitCount() - hits_before;
      stats.result_content_misses += workspace.Images().ContentMissCount() - misses_before;
      stats.result_revision_misses += workspace.Images().RevisionMissCount() - revision_before;
      stats.result_representation_misses +=
          workspace.Images().RepresentationMissCount() - represent_before;
      stats.persistent_result_lookups += workspace.Images().LookupCount() - lookups_before;
      device.EndRender();
      if (publish_on_success) {
        device.PublishResults();
        stats.persistent_result_publishes +=
            workspace.Images().PersistentPublishCount() - publishes_before;
        invalidation.CompleteMatchingImages(workspace.Images());
      }
      return plan.display_output;
    } catch (const std::exception& ex) {
      device.CancelRender();
      if constexpr (requires(Device& d) { d.ReleaseNeuralDemosaicWorkspace(); }) {
        device.ReleaseNeuralDemosaicWorkspace();
      }
      device.ReportError(ex.what());
      throw;
    } catch (...) {
      device.CancelRender();
      if constexpr (requires(Device& d) { d.ReleaseNeuralDemosaicWorkspace(); }) {
        device.ReleaseNeuralDemosaicWorkspace();
      }
      device.ReportError("DAG execution failed with an unknown error");
      throw;
    }
  }

 private:
  static constexpr TextureFormat kResultFormat = TextureFormat::Rgba32f;

  /// Reuse the geometry, camera color, and grade commands for either scene grid.
  /// The caller owns Sensor Develop and the active submission.
  template <class Device, class ReportGroup>
  static auto EncodeScene(Device& device, const ExecutionPlan& plan, const PreparedRawInput& input,
                          const PipelineDocument& document, bool exact_release,
                          MaskCoverageProbeRecord<Backend>* probe,
                          CurveInputHistogramRecord*        histogram,
                          PipelinePointSampleRecord* point_sample, const ReportGroup& report_group)
      -> FrameSceneBinding {
    auto&             workspace    = device.Workspace();
    auto&             invalidation = workspace.ResultInvalidation();
    auto&             stats        = device.PassStats();
    const auto        completed    = workspace.Device().CompletedSubmission();
    const ImageExtent geometry_extent{plan.geometry.render_extent.width,
                                      plan.geometry.render_extent.height};
    report_group(DevelopGroup::LensAndGeometry, 1);
    {
      diag::PreviewPassInterval geometry_pass(plan.geometry_output.producer.Value(),
                                              diag::PreviewPassKind::GeometryResample);
      if (BindOrMiss(workspace, invalidation, plan.geometry_output, geometry_extent, completed,
                     stats)) {
        geometry_pass.SetState(diag::PreviewExecutionState::Skipped);
        ++stats.geometry_skip;
      } else {
        GpuWorkSample<Device> gpu(device);
        PassEncoder<Backend, GpuPassKind::GeometryResample>::Encode(device, plan, input, document);
        Record(device, invalidation, plan.geometry_output, geometry_extent);
        ++stats.geometry_execute;
      }
    }
    // The camera RGB is the bound geometry value (executed or valid), on the render grid of the
    // edit frame. CameraToAp1 releases it with ExactRelease, so the sample is recorded first.
    if (point_sample != nullptr && point_sample->stage == PipelineSampleStage::DevelopCameraRgb) {
      RecordPipelinePointSample(device, FrameSceneBinding::CachedImage(plan.geometry_output), {},
                                *point_sample);
    }
    if (exact_release && plan.encode_geometry_resample) {
      workspace.Device().SynchronizeRecordedWork(device.CommandContext());
      workspace.ReleaseConsumedImage(plan.sensor_linear_output);
    }

    report_group(DevelopGroup::Color, 2);
    {
      // CameraToAp1 for RAW input, DisplayToAp1 for raster input; both write develop_output.
      const bool                raster = plan.Contains(GpuPassKind::DisplayToAp1);
      diag::PreviewPassInterval camera_pass(
          plan.develop_output.producer.Value(),
          raster ? diag::PreviewPassKind::DisplayToAp1 : diag::PreviewPassKind::CameraToAp1);
      if (BindOrMiss(workspace, invalidation, plan.develop_output, geometry_extent, completed,
                     stats)) {
        camera_pass.SetState(diag::PreviewExecutionState::Skipped);
        ++(raster ? stats.display_to_ap1_skip : stats.camera_color_skip);
      } else {
        GpuWorkSample<Device> gpu(device);
        if (raster) {
          PassEncoder<Backend, GpuPassKind::DisplayToAp1>::Encode(device, plan, input, document);
        } else {
          PassEncoder<Backend, GpuPassKind::CameraToAp1>::Encode(device, plan, input, document);
        }
        Record(device, invalidation, plan.develop_output, geometry_extent);
        ++(raster ? stats.display_to_ap1_execute : stats.camera_color_execute);
      }
    }
    if (exact_release) {
      workspace.Device().SynchronizeRecordedWork(device.CommandContext());
      workspace.ReleaseConsumedImage(plan.geometry_output);
      if (!plan.encode_geometry_resample) {
        workspace.ReleaseConsumedImage(plan.sensor_linear_output);
      }
    }

    // The DiffusionFilter pass writes linear AP1 into a scene-work member in every plan.
    workspace.EnsureSceneWorkImages(geometry_extent);

    FrameSceneBinding scene              = FrameSceneBinding::CachedImage(plan.develop_output);
    bool              released_key_stage = false;
    if (plan.grade_nodes.empty()) {
      ++stats.primary_grade_skip;
    }
    int grade_index = 0;
    for (const auto& compiled_grade : plan.grade_nodes) {
      report_group(DevelopGroup::ColorGrade, 3 + grade_index, grade_index);
      ++grade_index;
      if (compiled_grade.mask_stack.has_value()) {
        for (const auto& source : compiled_grade.mask_stack->sources) {
          if (!MaskSourceIsEnabled(document, compiled_grade.node_id, source.mask_id)) {
            continue;
          }
          {
            diag::PreviewPassInterval mask_pass(compiled_grade.node_id.Value(),
                                                diag::PreviewPassKind::MaskEvaluate, 0,
                                                source.mask_id.Value());
            if (BindOrMiss(workspace, invalidation, source.effective_output, geometry_extent,
                           completed, stats, TextureFormat::R8)) {
              mask_pass.SetState(diag::PreviewExecutionState::Skipped);
              ++stats.mask_skip;
            } else {
              GpuWorkSample<Device> gpu(device);
              // `scene` is still this Grade's input: the ranges never read its output.
              PassEncoder<Backend, GpuPassKind::MaskEvaluate>::Encode(
                  device, plan, input, document, compiled_grade, source, scene);
              Record(device, invalidation, source.effective_output, geometry_extent,
                     TextureFormat::R8);
              ++stats.mask_execute;
            }
          }
          if (probe != nullptr && compiled_grade.node_id == probe->probe.grade_id &&
              source.mask_id == probe->probe.mask_id) {
            RecordProbedMask(device, plan, source.effective_output, *probe);
          }
        }
        {
          diag::PreviewPassInterval union_pass(compiled_grade.node_id.Value(),
                                               diag::PreviewPassKind::MaskUnion);
          if (BindOrMiss(workspace, invalidation, compiled_grade.mask_output, geometry_extent,
                         completed, stats, TextureFormat::R8)) {
            union_pass.SetState(diag::PreviewExecutionState::Skipped);
            ++stats.mask_union_skip;
          } else {
            GpuWorkSample<Device> gpu(device);
            PassEncoder<Backend, GpuPassKind::MaskUnion>::Encode(device, plan, input, document,
                                                                 compiled_grade);
            Record(device, invalidation, compiled_grade.mask_output, geometry_extent,
                   TextureFormat::R8);
            ++stats.mask_union_execute;
          }
        }
        workspace.TransientBuffers().Reset();
      }
      if (probe != nullptr && probe->probe.candidate.has_value() &&
          compiled_grade.node_id == probe->probe.grade_id) {
        // `scene` is still this Grade's input, as for its own Masks.
        RecordProbedCandidate(device, plan, *probe->probe.candidate, scene, *probe);
      }

      {
        diag::PreviewPassInterval grade_pass(compiled_grade.node_id.Value(),
                                             diag::PreviewPassKind::PrimaryColorGrade);
        GpuWorkSample<Device>     gpu(device);
        auto*                     grade_histogram =
            histogram != nullptr && histogram->grade_id == compiled_grade.node_id ? histogram
                                                                                  : nullptr;
        auto* grade_point_sample =
            point_sample != nullptr && point_sample->ReadsGrade(compiled_grade.node_id)
                ? point_sample
                : nullptr;
        scene = PassEncoder<Backend, GpuPassKind::PrimaryColorGrade>::Encode(
            device, plan, input, document, compiled_grade, scene, grade_histogram,
            grade_point_sample);
        ++stats.primary_grade_execute;
      }
      if (exact_release) {
        workspace.Device().SynchronizeRecordedWork(device.CommandContext());
        if (compiled_grade.mask_stack.has_value()) {
          for (const auto& source : compiled_grade.mask_stack->sources) {
            if (workspace.Images().Find(source.effective_output) != nullptr &&
                source.effective_output != compiled_grade.mask_output) {
              workspace.ReleaseConsumedImage(source.effective_output);
            }
          }
          workspace.ReleaseConsumedImage(compiled_grade.mask_output);
        }
        if (scene.IsWorkImage() && !released_key_stage) {
          workspace.ReleaseConsumedImage(plan.develop_output);
          released_key_stage = true;
        }
      }
    }

    return scene;
  }

  /// On a cache miss, encode only the whole-image scene prefix before the requested view.
  template <class Device>
  static void PrepareDehazeAnalysis(Device& device, const ExecutionPlan& plan,
                                    const PreparedRawInput& input, const PipelineDocument& document,
                                    ResultPersistenceScope persistence) {
    using Encoder = PassEncoder<Backend, GpuPassKind::Dehaze>;
    if constexpr (requires { Encoder::BindAnalysis(device, plan); }) {
      if (Encoder::BindAnalysis(device, plan)) {
        diag::PreviewPassInterval pass(plan.drt.node_id.Value(),
                                       diag::PreviewPassKind::DehazeAnalysis);
        pass.SetState(diag::PreviewExecutionState::Skipped);
        ++device.PassStats().dehaze_analysis_reuse;
        return;
      }
      auto analysis     = GraphCompiler::CompileStatic(document, input.CompileSource(),
                                                       plan.static_key.backend_capability_version);
      analysis.geometry = plan.dehaze->analysis_geometry;
      analysis.encode_geometry_resample = !IsIdentityResample(analysis.geometry);
      auto& workspace                   = device.Workspace();
      // The temporary prefix may read the sensor result but must not look up or publish
      // geometry, masks, or LLF maps from the product view.
      workspace.SetResultPersistence(ResultPersistenceScope::SensorDevelopOnly,
                                     plan.sensor_linear_output);
      const auto scene = EncodeScene(device, analysis, input, document, false, nullptr, nullptr,
                                     nullptr, [](DevelopGroup, int, int = 0) {});
      {
        diag::PreviewPassInterval pass(plan.drt.node_id.Value(),
                                       diag::PreviewPassKind::DehazeAnalysis);
        Encoder::RecordAnalysis(device, plan, scene);
      }
      ++device.PassStats().dehaze_analysis_build;
      const std::array keep{plan.sensor_linear_output, DehazeTransmissionId(plan.drt.node_id),
                            DehazeAtmosphereId(plan.drt.node_id)};
      workspace.Images().ReleaseUnpublishedExcept(keep);
      workspace.SetResultPersistence(persistence, plan.sensor_linear_output);
      if (analysis.geometry.render_extent != plan.geometry.render_extent) {
        // Scene-work storage may be replaced by the real view. Complete its last read first.
        workspace.Device().SynchronizeRecordedWork(device.CommandContext());
      }
    } else {
      throw std::runtime_error("PlanExecutor: Dehaze requires a Vulkan pass");
    }
  }

  /// Apply the bound analysis before Diffusion consumes the linear AP1 scene.
  template <class Device>
  static auto ApplyDehaze(Device& device, const ExecutionPlan& plan, const FrameSceneBinding& scene)
      -> FrameSceneBinding {
    using Encoder = PassEncoder<Backend, GpuPassKind::Dehaze>;
    if constexpr (requires { Encoder::Apply(device, plan, scene); }) {
      diag::PreviewPassInterval pass(plan.drt.node_id.Value(), diag::PreviewPassKind::DehazeApply);
      return Encoder::Apply(device, plan, scene);
    } else {
      throw std::runtime_error("PlanExecutor: Dehaze requires a Vulkan pass");
    }
  }

  template <class Workspace>
  static auto BindOrMiss(Workspace& images_owner, RuntimeInvalidationState& invalidation,
                         const GraphValueId& id, ImageExtent extent, std::uint64_t completed,
                         GpuNodePassStats& stats, TextureFormat format = kResultFormat) -> bool {
    if (!images_owner.PersistsResult(id)) {
      ++stats.result_policy_bypass;
      return false;
    }
    const auto required = invalidation.RequiredRevision(id);
    const auto needed   = invalidation.MakeImageRepresentation(id, extent, format);
    return images_owner.Images().BindValidResult(id, required, needed, completed) != nullptr;
  }

  /// Display write of the probed Mask: its bound R8 on the render grid into a coverage display
  /// target of the render extent, in the same submission as the photo passes.
  template <class Device>
  static void RecordProbedMask(Device& device, const ExecutionPlan& plan,
                               const GraphValueId&               effective_output,
                               MaskCoverageProbeRecord<Backend>& probe) {
    auto& workspace = device.Workspace();
    auto* mask      = workspace.Images().Find(effective_output);
    if (mask == nullptr || mask->Empty()) {
      throw std::runtime_error("Mask coverage probe: Mask " +
                               std::string{probe.probe.mask_id.Value()} +
                               " has no bound coverage image");
    }
    auto& target = workspace.AcquireMaskCoverageDisplayTarget(plan.geometry.render_extent,
                                                              device.CommandContext());
    RecordMaskValueDisplay(device, mask->Texture(), target.texture);
    probe.target = &target;
  }

  /// Display write of the probed candidate of a new AI Mask (#604): its raster MaskEvaluate with
  /// the probe ranges on the Grade input @p scene, straight into a coverage display target of the
  /// render extent. No R8 image is bound, so no result, key, or photo pass changes.
  template <class Device>
  static void RecordProbedCandidate(Device& device, const ExecutionPlan& plan,
                                    const MaskCoverageProbeCandidate& candidate,
                                    const FrameSceneBinding&          scene,
                                    MaskCoverageProbeRecord<Backend>& probe) {
    auto&      workspace = device.Workspace();
    const auto coverage  = workspace.AcquireAiMaskCandidateCoverage(
        candidate.selection.pixels, candidate.selection.analysis_extent, candidate.selection.edge,
        device.CommandContext());
    auto& target = workspace.AcquireMaskCoverageDisplayTarget(plan.geometry.render_extent,
                                                              device.CommandContext());
    RecordMaskCandidateRangeDisplay(device, plan, *coverage, ProbeCandidateMaskModel(candidate),
                                    scene, target.texture);
    probe.target = &target;
  }

  template <class Device>
  static void Record(Device& device, RuntimeInvalidationState& invalidation, const GraphValueId& id,
                     ImageExtent extent, TextureFormat format = kResultFormat) {
    const auto required = invalidation.RequiredRevision(id);
    const auto needed   = invalidation.MakeImageRepresentation(id, extent, format);
    device.Workspace().Images().RecordUnpublished(id, required, needed,
                                                  device.CommandContext().SubmissionId());
  }
};

}  // namespace alcedo

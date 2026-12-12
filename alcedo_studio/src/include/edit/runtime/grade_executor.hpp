//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/input/prepared_raw_input.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/runtime/curve_input_histogram.hpp"
#include "edit/runtime/execution_plan.hpp"
#include "edit/runtime/frame_scene_binding.hpp"
#include "edit/runtime/gpu_work_sample.hpp"
#include "edit/runtime/grade_schedule.hpp"
#include "edit/runtime/neighbor_executor.hpp"
#include "edit/runtime/parameter_arena.hpp"
#include "edit/runtime/pipeline_point_sample.hpp"
#include "utils/diagnostics/preview_performance.hpp"

namespace alcedo {

/**
 * @brief Shared Grade encode outcome used by CUDA, OpenCL, and Metal wrappers.
 *
 * Backend result structs copy these fields. Dispatch counts are optional and stay 0
 * when a backend does not track them. @ref output_binding is the physical scene
 * location after this Grade; @ref output remains the compiled logical GraphValueId.
 */
struct GradeExecutionResult {
  GraphValueId         output{NodeId{""}, PortId{"image"}};
  FrameSceneBinding    output_binding{};
  std::uint64_t        lut_resource_id                        = 0;
  std::uint64_t        local_tone_reference_resource_id       = 0;
  bool                 local_tone_rebuilt_reference           = false;
  bool                 local_tone_sampled_canonical_reference = false;
  std::uint32_t        pointwise_dispatch_count               = 0;
  std::uint32_t        detail_pass_count                      = 0;
  std::uint32_t        local_tone_pass_count                  = 0;
  std::uint32_t        local_tone_transient_bytes             = 0;
  std::uint32_t        command_upload_bytes                   = 0;
  GradeDecisionTrace   trace;
};

/**
 * @brief Backend operations whose curve input histogram kernel also writes the curve input map
 *        (color probe, #1388): Vulkan and Metal. Their DispatchCurveInputHistogram takes the map
 *        buffer after the counts. The CUDA and OpenCL backends are deprecated and write no map.
 */
template <class Ops>
concept RecordsCurveInputMap = requires { requires Ops::kRecordsCurveInputMap; };

/**
 * @brief Common Color Grade Point, Neighborhood, mix, and Local Laplacian order.
 *
 * @tparam Ops Backend operations: fused-command upload, dispatch, and native error
 *         reporting. Shared code owns compiler-stage order, the two scene-work
 *         members, Neighbor scratch lifetime, and Mix fusion into the last write.
 *         Ops::DispatchCurveInputHistogram adds the bins of the curve input (issue #888)
 *         and, with RecordsCurveInputMap, writes the curve input map (#1388).
 *         Ops::RecordPointSample records the pipeline point sample (issue #1457).
 *
 * @pre Ops::Device exposes Workspace() with IsRendering, Parameters, Values, and SceneWork.
 */
template <class Ops>
class GradeExecutor {
 public:
  using Device = typename Ops::Device;

  /**
   * @brief Encode one compiled Color Grade with shared host decisions.
   *
   * Disabled or zero-mix Grades return @p scene without a pixel copy. A failed
   * dispatch throws after Ops::CheckAfterEncode; unpublished canonical LLF writes
   * stay unpublished. Grade scene_output is never acquired or published.
   *
   * @param histogram When not null, also record the curve input histogram of this Grade
   *        (RecordCurveInputHistogram), also for a zero-mix Grade. Null records nothing.
   *        When the Local Laplacian stage runs, the histogram reads its output before the
   *        mix; otherwise, when the Detail stage (Grade Clarity, Grade Sharpen) runs, it evaluates
   *        the Basic Tone adjustments on the Detail output before the mix; otherwise on the Grade
   *        input.
   *        A zero-mix Grade runs neither stage, so its histogram leaves out the Detail stage,
   *        Shadows, and Highlights.
   * @param point_sample When not null, also record the pipeline point sample of this Grade
   *        (Ops::RecordPointSample, issue #1457), also for an aliased Grade. The caller passes
   *        it only to the Grade that it names. GradeInput reads @p scene with no adjustment.
   *        GradeHlsInput reads the HLS input from the image that the histogram reads: the
   *        Basic Tone and Curve adjustments on @p scene or on the Detail output, or the Curve
   *        adjustment on the Local Laplacian output.
   */
  static auto Execute(Device& device, const ExecutionPlan& plan, const PreparedRawInput& prepared,
                      const PipelineDocument& document, const CompiledGradeNode& compiled_grade,
                      const FrameSceneBinding&   scene,
                      CurveInputHistogramRecord* histogram    = nullptr,
                      PipelinePointSampleRecord* point_sample = nullptr) -> GradeExecutionResult {
    (void)prepared;
    auto& workspace = device.Workspace();
    if (!workspace.IsRendering()) {
      throw std::runtime_error(std::string{Ops::kErrorPrefix} + ": BeginRender has not been called");
    }
    const auto* grade =
        dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(compiled_grade.node_id));
    if (grade == nullptr) {
      throw std::runtime_error(std::string{Ops::kErrorPrefix} + ": compiled Color Grade is missing");
    }

    GradeExecutionResult result;
    result.output          = compiled_grade.scene_output;
    result.output_binding  = scene;
    auto& arena            = workspace.Parameters();
    std::size_t slot_bytes = 0;
    for (const auto& compiled_node : plan.grade_nodes) {
      for (const auto& compiled : compiled_node.adjustments) {
        const auto behavior = TryResolveAdjustmentBehavior(compiled.type);
        slot_bytes +=
            (behavior.has_value() ? GradeRuntimeParamBytes(*behavior) : kGradeRuntimeParamBytes) +
            ParameterArena<typename Ops::Backend>::kSlotAlignment;
      }
    }
    arena.Reserve(slot_bytes);

    auto schedule =
        BindAndScheduleGrade(arena, *grade, compiled_grade, plan.geometry, Ops::kErrorPrefix);
    result.trace = MakeGradeDecisionTrace(schedule);
    if (schedule.alias_to_input && histogram == nullptr && point_sample == nullptr) {
      diag::PreviewPerformance::SetPassState(diag::PreviewExecutionState::Aliased);
      return result;
    }

    auto& context = device.CommandContext();
    arena.UploadDirty(context);
    // The Curve reads the output of the Local Laplacian stage when that stage runs
    // (ColorGradeCompileOrder), so the histogram and the HLS input sample then read that output
    // before the mix.
    const bool local_tone_feeds_curve     = !schedule.alias_to_input && schedule.local_tone_active;
    const bool histogram_after_local_tone = histogram != nullptr && local_tone_feeds_curve;
    const bool hls_sample =
        point_sample != nullptr && point_sample->stage == PipelineSampleStage::GradeHlsInput;
    const bool sample_after_local_tone = hls_sample && local_tone_feeds_curve;
    const bool reads_local_tone_output_before_mix =
        histogram_after_local_tone || sample_after_local_tone;
    // The Detail stage (Grade Clarity, #1493, then Grade Sharpen, #1492) runs first and feeds Basic
    // Tone, so without the Local Laplacian stage the histogram and the HLS input sample read its
    // output before the mix.
    const std::size_t detail_op_count =
        schedule.alias_to_input ? 0 : LeadingDetailOpCount(schedule);
    const bool detail_feeds_curve             = detail_op_count > 0 && !local_tone_feeds_curve;
    const bool histogram_after_detail         = histogram != nullptr && detail_feeds_curve;
    const bool sample_after_detail            = hls_sample && detail_feeds_curve;
    const bool reads_detail_output_before_mix = histogram_after_detail || sample_after_detail;
    if (histogram != nullptr && !histogram_after_local_tone && !histogram_after_detail) {
      RecordCurveInputHistogram(device, *grade, scene,
                                BasicToneCommandOffsets(arena, *grade, compiled_grade), *histogram);
    }
    if (point_sample != nullptr && point_sample->stage == PipelineSampleStage::GradeInput) {
      Ops::RecordPointSample(device, scene, {}, *point_sample);
    }
    if (hls_sample && !sample_after_local_tone && !sample_after_detail) {
      Ops::RecordPointSample(device, scene, HlsInputCommandOffsets(arena, *grade, compiled_grade),
                             *point_sample);
    }
    if (schedule.alias_to_input) {
      diag::PreviewPerformance::SetPassState(diag::PreviewExecutionState::Aliased);
      return result;
    }

    std::vector<std::uint32_t> fused_offsets;
    std::vector<std::uint32_t> fused_starts;
    fused_starts.reserve(schedule.ops.size());
    for (const auto& op : schedule.ops) {
      fused_starts.push_back(static_cast<std::uint32_t>(fused_offsets.size()));
      fused_offsets.insert(fused_offsets.end(), op.fused_offsets.begin(), op.fused_offsets.end());
    }
    result.command_upload_bytes = Ops::UploadFusedCommands(device, grade->Id(), fused_offsets);
    auto lut                    = Ops::LoadLut(device, *grade);
    result.lut_resource_id      = Ops::LutResourceId(lut);

    const auto width  = Ops::BindingWidth(device, scene);
    const auto height = Ops::BindingHeight(device, scene);
    const auto dest   = DestinationWorkMember(scene);
    const auto dest_binding = FrameSceneBinding::WorkImage(dest);
    // Only visible Color Grades compile (GraphCompiler skips hidden ones).
    const float mix = grade->Mix();
    const bool  needs_mix = !schedule.skip_final_mix;
    const GraphValueId* mask_id =
        compiled_grade.mask_stack.has_value() ? &compiled_grade.mask_output : nullptr;

    bool wrote_dest = false;
    for (std::size_t index = 0; index < schedule.ops.size(); ++index) {
      const auto& op   = schedule.ops[index];
      const bool  last = index + 1 == schedule.ops.size();
      const auto  src  = wrote_dest ? dest_binding : scene;
      if (op.kind == CompiledGradeStageKind::Neighborhood) {
        diag::PreviewSubStageInterval neighborhood(diag::PreviewSubStageKind::Neighborhood);
        GpuWorkSample<Device> gpu(device);
        NeighborWork work;
        work.params        = op.neighbor;
        work.owner         = grade->Id();
        work.fused_offset  = op.fused_offsets.empty() ? 0 : op.fused_offsets.front();
        work.command_index = fused_starts[index];
        // The histogram and the HLS input sample read the output of the last Detail op before the
        // mix. When that op is the last write and mixes, it writes the unmixed output, and a pass
        // without commands mixes.
        const bool last_detail = index + 1 == detail_op_count;
        const bool separate_mix =
            reads_detail_output_before_mix && last_detail && last && needs_mix;
        const float         stage_mix  = last && !separate_mix ? mix : 1.0f;
        const GraphValueId* stage_mask = last && needs_mix && !separate_mix ? mask_id : nullptr;
        NeighborExecutor<Ops>::Execute(device, src, dest_binding, scene, lut, work, stage_mix,
                                       stage_mask, width, height);
        ++result.detail_pass_count;
        wrote_dest = true;
        if (last_detail && histogram_after_detail) {
          RecordCurveInputHistogram(device, *grade, dest_binding,
                                    BasicToneCommandOffsets(arena, *grade, compiled_grade),
                                    *histogram);
        }
        if (last_detail && sample_after_detail) {
          Ops::RecordPointSample(device, dest_binding,
                                 HlsInputCommandOffsets(arena, *grade, compiled_grade),
                                 *point_sample);
        }
        if (separate_mix) {
          diag::PreviewSubStageInterval pointwise(diag::PreviewSubStageKind::Pointwise);
          GpuWorkSample<Device>         mix_gpu(device);
          Ops::DispatchPointwiseWithMix(device, dest_binding, dest_binding, scene, lut, grade->Id(),
                                        0U, 0U, mix, mask_id, width, height);
          ++result.pointwise_dispatch_count;
        }
      } else if (op.kind == CompiledGradeStageKind::LocalLaplacian) {
        // The histogram and the HLS input sample read the stage output before the mix. When this
        // stage is the last write and mixes, it writes the unmixed output, and a pass without
        // commands mixes.
        const bool          separate_mix = reads_local_tone_output_before_mix && last && needs_mix;
        const float         stage_mix    = last && !separate_mix ? mix : 1.0f;
        const GraphValueId* stage_mask   = last && needs_mix && !separate_mix ? mask_id : nullptr;
        const auto tone =
            Ops::ExecuteLocalTone(device, src, dest_binding, scene, grade->Id(),
                                  schedule.shadows_slider, schedule.highlights_slider,
                                  plan.geometry, stage_mix, stage_mask);
        result.local_tone_reference_resource_id       = tone.reference_resource_id;
        result.local_tone_rebuilt_reference           = tone.rebuilt_reference;
        result.local_tone_sampled_canonical_reference = tone.sampled_canonical_reference;
        result.local_tone_transient_bytes             = tone.transient_bytes;
        ++result.local_tone_pass_count;
        wrote_dest = true;
        if (histogram_after_local_tone) {
          RecordCurveInputHistogram(device, *grade, dest_binding, {}, *histogram);
        }
        if (sample_after_local_tone) {
          std::vector<std::uint32_t> offsets;
          if (const auto curve = CurveCommandOffset(arena, *grade, compiled_grade);
              curve.has_value()) {
            offsets.push_back(*curve);
          }
          Ops::RecordPointSample(device, dest_binding, offsets, *point_sample);
        }
        if (separate_mix) {
          diag::PreviewSubStageInterval pointwise(diag::PreviewSubStageKind::Pointwise);
          GpuWorkSample<Device>         gpu(device);
          Ops::DispatchPointwiseWithMix(device, dest_binding, dest_binding, scene, lut, grade->Id(),
                                        0U, 0U, mix, mask_id, width, height);
          ++result.pointwise_dispatch_count;
        }
      } else {
        diag::PreviewSubStageInterval pointwise(diag::PreviewSubStageKind::Pointwise);
        GpuWorkSample<Device> gpu(device);
        if (last && needs_mix) {
          Ops::DispatchPointwiseWithMix(device, src, dest_binding, scene, lut, grade->Id(),
                                        fused_starts[index],
                                        static_cast<std::uint32_t>(op.fused_offsets.size()), mix,
                                        mask_id, width, height);
        } else {
          Ops::DispatchPointwise(device, src, dest_binding, lut, grade->Id(), fused_starts[index],
                                 static_cast<std::uint32_t>(op.fused_offsets.size()), width,
                                 height);
        }
        ++result.pointwise_dispatch_count;
        wrote_dest = true;
      }
    }

    Ops::CheckAfterEncode(device);
    result.output_binding = dest_binding;
    return result;
  }

 private:
  /// Number of neighborhood ops at the front of @p schedule: the Detail stage (Grade Clarity and
  /// Grade Sharpen), which compiles before Basic Tone (ColorGradeCompileOrder).
  static auto LeadingDetailOpCount(const GradeSchedule& schedule) -> std::size_t {
    std::size_t count = 0;
    while (count < schedule.ops.size() &&
           schedule.ops[count].kind == CompiledGradeStageKind::Neighborhood) {
      ++count;
    }
    return count;
  }

  /// The commands of the HLS input on an image before Basic Tone: the Basic Tone commands, then
  /// the Curve.
  static auto HlsInputCommandOffsets(const ParameterArena<typename Ops::Backend>& arena,
                                     const ColorGradeNodeModel&                   grade,
                                     const CompiledGradeNode&                     compiled_grade)
      -> std::vector<std::uint32_t> {
    auto offsets = BasicToneCommandOffsets(arena, grade, compiled_grade);
    if (const auto curve = CurveCommandOffset(arena, grade, compiled_grade); curve.has_value()) {
      offsets.push_back(*curve);
    }
    return offsets;
  }

  /// Byte offset of the GPU slot of each compiled Basic Tone adjustment, in compile order.
  /// The compiled list is in ColorGradeCompileOrder, so these are White Balance, Exposure,
  /// Contrast, Whites, and Blacks, as far as the Grade has them. All of them are pointwise.
  /// They are the whole curve input when the Local Laplacian stage does not run.
  static auto BasicToneCommandOffsets(const ParameterArena<typename Ops::Backend>& arena,
                                      const ColorGradeNodeModel&                   grade,
                                      const CompiledGradeNode&                     compiled_grade)
      -> std::vector<std::uint32_t> {
    std::vector<std::uint32_t> offsets;
    for (const auto& compiled : compiled_grade.adjustments) {
      const auto group = ColorGradeCompileGroupOf(compiled.type);
      if (group == ColorGradeCompileGroup::Detail) {
        continue;
      }
      if (group != ColorGradeCompileGroup::BasicTone) {
        break;
      }
      if (compiled.algorithm != CompiledAdjustmentAlgorithm::Pointwise) {
        throw std::runtime_error(std::string{Ops::kErrorPrefix} +
                                 ": a Basic Tone adjustment is not pointwise");
      }
      offsets.push_back(arena.Binding(ParameterSlotKey{grade.Id(), compiled.instance_id}).offset);
    }
    return offsets;
  }

  /// Byte offset of the GPU slot of the compiled Curve adjustment, or nullopt when the Grade has
  /// none. The Curve is pointwise and runs after the Local Laplacian stage, before the HLS
  /// adjustment (ColorGradeCompileOrder).
  static auto CurveCommandOffset(const ParameterArena<typename Ops::Backend>& arena,
                                 const ColorGradeNodeModel&                   grade,
                                 const CompiledGradeNode&                     compiled_grade)
      -> std::optional<std::uint32_t> {
    for (const auto& compiled : compiled_grade.adjustments) {
      if (compiled.type != type_ids::Curve()) {
        continue;
      }
      if (compiled.algorithm != CompiledAdjustmentAlgorithm::Pointwise) {
        throw std::runtime_error(std::string{Ops::kErrorPrefix} + ": the Curve is not pointwise");
      }
      return arena.Binding(ParameterSlotKey{grade.Id(), compiled.instance_id}).offset;
    }
    return std::nullopt;
  }

  static auto EnsureValueBuffer(Device& device, const GraphValueId& id, std::size_t bytes) ->
      typename Ops::Backend::Buffer& {
    auto& values   = device.Workspace().Values();
    auto* existing = values.Find(id);
    if (existing != nullptr && existing->Bytes() >= bytes) {
      return *existing;
    }
    values.Store(id, device.Workspace().Device().CreateBuffer(bytes));
    auto* stored = values.Find(id);
    if (stored == nullptr) {
      throw std::runtime_error(std::string{Ops::kErrorPrefix} +
                               ": curve input histogram buffer store failed");
    }
    return *stored;
  }

  /**
   * @brief Record the histogram of the curve input of @p grade from the image @p scene.
   *
   * Uploads @p offsets and zero counts, then Ops::DispatchCurveInputHistogram evaluates the
   * adjustments of those slots on the pixels of the sample grid (CurveInputHistogramSampleStep)
   * and adds the bins. With RecordsCurveInputMap it also writes the values of the samples to the
   * workspace value CurveInputMapId and sets @p histogram.map. @p scene is the Grade input with
   * the Basic Tone offsets, or the output of the Local Laplacian stage with no offsets. The Grade
   * parameters must be uploaded. Changes no image and no result.
   */
  static void RecordCurveInputHistogram(Device& device, const ColorGradeNodeModel& grade,
                                        const FrameSceneBinding&          scene,
                                        const std::vector<std::uint32_t>& offsets,
                                        CurveInputHistogramRecord&        histogram) {
    auto& workspace = device.Workspace();
    auto& backend   = workspace.Device();
    auto& context   = device.CommandContext();
    auto& order =
        EnsureValueBuffer(device, CurveInputHistogramOrderId(grade.Id()),
                          std::max<std::size_t>(offsets.size(), 1U) * sizeof(std::uint32_t));
    if (!offsets.empty()) {
      backend.UploadBufferRange(order, 0, std::as_bytes(std::span(offsets)), context);
    }
    auto& counts = EnsureValueBuffer(device, CurveInputHistogramCountsId(grade.Id()),
                                     kCurveInputHistogramValueCount * sizeof(std::uint32_t));
    const std::array<std::uint32_t, kCurveInputHistogramValueCount> zeros{};
    backend.UploadBufferRange(counts, 0, std::as_bytes(std::span(zeros)), context);

    const auto width  = Ops::BindingWidth(device, scene);
    const auto height = Ops::BindingHeight(device, scene);
    const auto step   = CurveInputHistogramSampleStep(width, height);
    if constexpr (RecordsCurveInputMap<Ops>) {
      const auto shape = CurveInputMapShapeOf(width, height);
      auto&      map   = EnsureValueBuffer(
          device, CurveInputMapId(grade.Id()),
          std::max<std::size_t>(CurveInputMapBytes(shape), sizeof(std::uint32_t)));
      Ops::DispatchCurveInputHistogram(device, scene, order,
                                       static_cast<std::uint32_t>(offsets.size()), counts, map,
                                       width, height, step);
      histogram.map = shape;
    } else {
      Ops::DispatchCurveInputHistogram(device, scene, order,
                                       static_cast<std::uint32_t>(offsets.size()), counts, width,
                                       height, step);
    }
    histogram.recorded     = true;
    histogram.sample_count = CurveInputHistogramSampleCount(width, height);
    ++device.PassStats().curve_input_histogram_execute;
  }
};

}  // namespace alcedo

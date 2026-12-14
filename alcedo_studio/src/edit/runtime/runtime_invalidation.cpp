//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/runtime/runtime_invalidation.hpp"

#include <algorithm>
#include <cstdint>
#include <set>

#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/operators/models/dirty_field_mask.hpp"
#include "edit/runtime/dehaze_analysis_plan.hpp"
#include "edit/runtime/diffusion_filter_plan.hpp"
#include "edit/runtime/film_print_plan.hpp"
#include "edit/runtime/grade_lut.hpp"
#include "edit/runtime/result_content_key.hpp"

namespace alcedo {
namespace {

auto SensorFieldMask() -> DirtyFieldMask {
  return DirtyFieldMask{static_cast<std::uint64_t>(DevelopDirty::Demosaic) |
                        static_cast<std::uint64_t>(DevelopDirty::Highlights) |
                        static_cast<std::uint64_t>(DevelopDirty::Lens) |
                        static_cast<std::uint64_t>(DevelopDirty::Input) |
                        static_cast<std::uint64_t>(DevelopDirty::Denoise)};
}

/**
 * @brief First value that a changed adjustment @p id of @p compiled invalidates.
 *
 * Compiled order is Basic Tone, the Local Laplacian stage, then Color
 * (ColorGradeCompileOrder). A Basic Tone adjustment changes the canonical LLF
 * source, a Shadows or Highlights adjustment the LLF result, and a Color adjustment
 * (Curve through LMT) only the Grade output, so the LLF maps stay valid. An instance
 * missing from the compiled list conservatively invalidates the LLF source chain.
 */
auto AdjustmentChangeOrigin(const CompiledGradeNode& compiled, const AdjustmentInstanceId& id)
    -> GraphValueId {
  for (const auto& adjustment : compiled.adjustments) {
    if (adjustment.instance_id != id) {
      continue;
    }
    if (adjustment.algorithm == CompiledAdjustmentAlgorithm::LocalLaplacian) {
      return LocalToneResultId(compiled.node_id);
    }
    if (ColorGradeCompileGroupOf(adjustment.type) == ColorGradeCompileGroup::Color) {
      return compiled.scene_output;
    }
    return LocalToneSourceId(compiled.node_id);
  }
  return LocalToneSourceId(compiled.node_id);
}

auto IsLocalTonePort(const GraphValueId& id) -> bool {
  const auto port = id.output_port.Value();
  return port == "local_tone.source.0" || port == "local_tone.result.0";
}

}  // namespace

void RuntimeInvalidationState::AddEdge(const GraphValueId& from, const GraphValueId& to) {
  if (from == to) {
    return;
  }
  auto& dests = outgoing_[from];
  if (std::find(dests.begin(), dests.end(), to) == dests.end()) {
    dests.push_back(to);
  }
}

auto RuntimeInvalidationState::Ensure(const GraphValueId& id) -> Record& { return records_[id]; }

void RuntimeInvalidationState::BindCompiledPlan(const ExecutionPlan& plan) {
  if (bound_plan_ == plan.static_key && !outgoing_.empty()) {
    sensor_output_   = plan.sensor_linear_output;
    geometry_output_ = plan.geometry_output;
    develop_output_  = plan.develop_output;
    display_output_  = plan.display_output;
    return;
  }
  outgoing_.clear();
  bound_plan_      = plan.static_key;
  sensor_output_   = plan.sensor_linear_output;
  geometry_output_ = plan.geometry_output;
  develop_output_  = plan.develop_output;
  display_output_  = plan.display_output;

  for (const auto& pass : plan.passes) {
    for (const auto& input : pass.inputs) {
      for (const auto& output : pass.outputs) {
        AddEdge(input.source, output.value);
      }
    }
  }

  for (const auto& grade : plan.grade_nodes) {
    const auto llf_source = LocalToneSourceId(grade.node_id);
    const auto llf_result = LocalToneResultId(grade.node_id);
    AddEdge(grade.scene_input, llf_source);
    AddEdge(llf_source, llf_result);
    AddEdge(llf_result, grade.scene_output);
    Ensure(llf_source);
    Ensure(llf_result);
    Ensure(grade.scene_output);
    if (!grade.mask_stack.has_value()) {
      continue;
    }
    for (const auto& source : grade.mask_stack->sources) {
      AddEdge(plan.geometry_output, source.effective_output);
      AddEdge(grade.scene_input, source.effective_output);
      AddEdge(source.effective_output, grade.mask_output);
      Ensure(source.effective_output);
    }
    AddEdge(grade.mask_output, grade.scene_output);
    Ensure(grade.mask_output);
  }
  // The canonical scatter image reads the DRT scene input and feeds the display result.
  const auto scatter = DiffusionScatterId(plan.drt.node_id);
  AddEdge(plan.SceneInputForDrt(), scatter);
  AddEdge(scatter, plan.display_output);
  Ensure(scatter);
  // The canonical film print results read the scene after the diffusion filter.
  for (const auto& result :
       {FilmHalationResultId(plan.drt.node_id), FilmFlareResultId(plan.drt.node_id),
        FilmLoupeFlareResultId(plan.drt.node_id), FilmScanPrescanResultId(plan.drt.node_id)}) {
    AddEdge(plan.SceneInputForDrt(), result);
    AddEdge(scatter, result);
    AddEdge(result, plan.display_output);
    Ensure(result);
  }
  Ensure(plan.sensor_linear_output);
  Ensure(plan.geometry_output);
  Ensure(plan.develop_output);
  Ensure(plan.display_output);
}

void RuntimeInvalidationState::InvalidateFrom(const GraphValueId& id) {
  std::vector<GraphValueId> stack{id};
  while (!stack.empty()) {
    const auto current = stack.back();
    stack.pop_back();
    auto& record = Ensure(current);
    if (record.required == change_version_) {
      continue;
    }
    record.required = change_version_;
    const auto it   = outgoing_.find(current);
    if (it == outgoing_.end()) {
      continue;
    }
    for (const auto& dest : it->second) {
      stack.push_back(dest);
    }
  }
}

void RuntimeInvalidationState::CollectDevelopChanges(const ExecutionPlan& plan,
                                                     const PipelineDocument& document,
                                                     std::vector<GraphValueId>& origins) {
  const auto* develop = document.Develop();
  if (develop == nullptr) {
    return;
  }
  const auto sensor_revision = develop->Params().FieldsRevision(SensorFieldMask());
  const auto white_balance_revision =
      develop->Params().FieldsRevision(DirtyFieldMask{DevelopDirty::WhiteBalance});
  if (sensor_revision != last_sensor_revision_) {
    origins.push_back(plan.sensor_linear_output);
    last_sensor_revision_ = sensor_revision;
  }
  if (white_balance_revision != last_white_balance_revision_) {
    origins.push_back(plan.develop_output);
    last_white_balance_revision_ = white_balance_revision;
  }
}

void RuntimeInvalidationState::CollectGradeChanges(
    const ExecutionPlan& plan, const PipelineDocument& document,
    const LutResourceResolver&                  lut_resources,
    std::map<AdjustmentKey, ParameterRevision>& seen_adjustments,
    std::vector<GraphValueId>&                  origins) {
  std::map<NodeId, ParameterRevision> seen_mix;
  std::map<NodeId, std::uint64_t>     seen_lut;
  for (const auto& compiled : plan.grade_nodes) {
    const auto* grade =
        dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(compiled.node_id));
    if (grade == nullptr) {
      continue;
    }
    if (ObserveRevision(last_mix_revision_, seen_mix, compiled.node_id, grade->MixRevision())) {
      origins.push_back(compiled.scene_output);
    }
    // The LMT is a Color adjustment after the Local Laplacian stage, so a changed LUT
    // resource invalidates the Grade output and keeps the LLF maps.
    const auto lut_identity    = GradeLutResourceIdentity(*grade, lut_resources);
    seen_lut[compiled.node_id] = lut_identity;
    if (const auto it = last_lut_identity_.find(compiled.node_id);
        it != last_lut_identity_.end() && it->second != lut_identity) {
      origins.push_back(compiled.scene_output);
    }
    for (std::size_t index = 0; index < grade->AdjustmentCount(); ++index) {
      const AdjustmentKey key{compiled.node_id, grade->AdjustmentIdAt(index)};
      if (!ObserveRevision(last_adjustment_revision_, seen_adjustments, key,
                           grade->AdjustmentAt(index).Revision())) {
        continue;
      }
      origins.push_back(AdjustmentChangeOrigin(compiled, key.instance));
    }
    if (!compiled.mask_stack.has_value()) {
      continue;
    }
    for (const auto& source : compiled.mask_stack->sources) {
      MaskKey key{compiled.node_id, source.mask_id};
      const auto revision = grade->MaskContentRevision(source.mask_id);
      auto& last          = last_mask_revision_[key];
      if (revision != last) {
        origins.push_back(source.effective_output);
        last = revision;
      }
    }
  }
  last_mix_revision_ = std::move(seen_mix);
  last_lut_identity_ = std::move(seen_lut);
}

void RuntimeInvalidationState::CollectDrtChanges(
    const ExecutionPlan& plan, const PipelineDocument& document,
    std::map<AdjustmentKey, ParameterRevision>& seen_adjustments,
    std::vector<GraphValueId>&                  origins) {
  const auto* drt = document.Drt();
  if (drt == nullptr) {
    return;
  }
  bool       changed  = false;
  const auto revision = drt->Params().Revision();
  if (revision != last_drt_revision_) {
    changed            = true;
    last_drt_revision_ = revision;
  }
  const auto diffusion_revision =
      drt->Params().FieldsRevision(DirtyFieldMask{DrtDirty::Diffusion});
  if (diffusion_revision != last_diffusion_revision_) {
    origins.push_back(DiffusionScatterId(plan.drt.node_id));
    last_diffusion_revision_ = diffusion_revision;
  }
  // The Halation result is the blurred exposure. The flare result is the blurred transmittance of
  // the amounts after Halation, and the loupe flare result of a reversal film is the blurred
  // display light of these amounts. Each strength scales its result later, at the mix and in the
  // display stage, so a change of the flare slider changes no result. The prescan of Negative Scan
  // is the scan density of the amounts after Halation, so it reads the scanner and no rendering
  // setting.
  const auto film_exposure_revision =
      drt->Params().FieldsRevision(DirtyFieldMask{DrtDirty::FilmExposure});
  if (film_exposure_revision != last_film_exposure_revision_) {
    origins.push_back(FilmHalationResultId(plan.drt.node_id));
    origins.push_back(FilmFlareResultId(plan.drt.node_id));
    origins.push_back(FilmLoupeFlareResultId(plan.drt.node_id));
    origins.push_back(FilmScanPrescanResultId(plan.drt.node_id));
    last_film_exposure_revision_ = film_exposure_revision;
  }
  const auto film_halation_revision =
      drt->Params().FieldsRevision(DirtyFieldMask{DrtDirty::FilmHalation});
  if (film_halation_revision != last_film_halation_revision_) {
    origins.push_back(FilmFlareResultId(plan.drt.node_id));
    origins.push_back(FilmLoupeFlareResultId(plan.drt.node_id));
    origins.push_back(FilmScanPrescanResultId(plan.drt.node_id));
    last_film_halation_revision_ = film_halation_revision;
  }
  const auto film_scanner_revision =
      drt->Params().FieldsRevision(DirtyFieldMask{DrtDirty::FilmScanner});
  if (film_scanner_revision != last_film_scanner_revision_) {
    origins.push_back(FilmScanPrescanResultId(plan.drt.node_id));
    last_film_scanner_revision_ = film_scanner_revision;
  }
  for (std::size_t index = 0; index < drt->AdjustmentCount(); ++index) {
    const AdjustmentKey key{drt->Id(), drt->AdjustmentIdAt(index)};
    changed = ObserveRevision(last_adjustment_revision_, seen_adjustments, key,
                              drt->AdjustmentAt(index).Revision()) ||
              changed;
  }
  if (changed) {
    origins.push_back(plan.display_output);
  }
}

void RuntimeInvalidationState::CollectStructureChanges(const ExecutionPlan& plan,
                                                       std::vector<GraphValueId>& origins) {
  // New workspaces have required==0. Assign a revision so the first bind can
  // miss and publish even when no parameter revision changed since the last frame.
  auto collect_if_unassigned = [&](const GraphValueId& id) {
    if (Ensure(id).required == 0) {
      origins.push_back(id);
    }
  };
  collect_if_unassigned(plan.sensor_linear_output);
  collect_if_unassigned(plan.geometry_output);
  collect_if_unassigned(plan.develop_output);
  collect_if_unassigned(plan.display_output);
  collect_if_unassigned(DiffusionScatterId(plan.drt.node_id));
  collect_if_unassigned(FilmHalationResultId(plan.drt.node_id));
  collect_if_unassigned(FilmFlareResultId(plan.drt.node_id));
  collect_if_unassigned(FilmLoupeFlareResultId(plan.drt.node_id));
  collect_if_unassigned(FilmScanPrescanResultId(plan.drt.node_id));

  std::set<NodeId> current_grades;
  for (const auto& grade : plan.grade_nodes) {
    current_grades.insert(grade.node_id);
    collect_if_unassigned(LocalToneSourceId(grade.node_id));
    collect_if_unassigned(LocalToneResultId(grade.node_id));
    collect_if_unassigned(grade.scene_output);
    GradeBindState current;
    current.scene_input = grade.scene_input;
    if (grade.mask_stack.has_value()) {
      current.mask_ids.reserve(grade.mask_stack->sources.size());
      for (const auto& source : grade.mask_stack->sources) {
        current.mask_ids.push_back(source.mask_id);
        collect_if_unassigned(source.effective_output);
      }
      collect_if_unassigned(grade.mask_output);
    }
    const auto it = last_grade_bind_.find(grade.node_id);
    if (it == last_grade_bind_.end()) {
      last_grade_bind_.emplace(grade.node_id, std::move(current));
      continue;
    }
    const bool input_changed = it->second.scene_input != current.scene_input;
    const bool masks_changed = it->second.mask_ids != current.mask_ids;
    it->second               = std::move(current);
    if (input_changed) {
      origins.push_back(LocalToneSourceId(grade.node_id));
    }
    if (masks_changed) {
      if (grade.mask_stack.has_value()) {
        for (const auto& source : grade.mask_stack->sources) {
          origins.push_back(source.effective_output);
        }
        origins.push_back(grade.mask_output);
      }
      origins.push_back(grade.scene_output);
    }
  }
  for (auto it = last_grade_bind_.begin(); it != last_grade_bind_.end();) {
    if (current_grades.contains(it->first)) {
      ++it;
    } else {
      it = last_grade_bind_.erase(it);
    }
  }
  const auto drt_input = plan.SceneInputForDrt();
  if (last_drt_input_ != drt_input) {
    origins.push_back(DiffusionScatterId(plan.drt.node_id));
    origins.push_back(FilmHalationResultId(plan.drt.node_id));
    origins.push_back(FilmFlareResultId(plan.drt.node_id));
    origins.push_back(FilmLoupeFlareResultId(plan.drt.node_id));
    origins.push_back(FilmScanPrescanResultId(plan.drt.node_id));
    origins.push_back(plan.display_output);
    last_drt_input_ = drt_input;
  }
}

void RuntimeInvalidationState::CollectAndPropagate(const ExecutionPlan&       plan,
                                                   const PipelineDocument&    document,
                                                   const PreparedRawInput&    input,
                                                   const LutResourceResolver& lut_resources) {
  BindCompiledPlan(plan);
  CaptureFrameRepresentations(plan, input);

  std::vector<GraphValueId>                  origins;
  std::map<AdjustmentKey, ParameterRevision> seen_adjustments;
  CollectStructureChanges(plan, origins);
  CollectDevelopChanges(plan, document, origins);
  CollectGradeChanges(plan, document, lut_resources, seen_adjustments, origins);
  CollectDrtChanges(plan, document, seen_adjustments, origins);
  const float dehaze_strength = plan.dehaze ? plan.dehaze->strength : 0.0F;
  if (dehaze_strength != last_dehaze_strength_) {
    origins.push_back(DiffusionScatterId(plan.drt.node_id));
    last_dehaze_strength_ = dehaze_strength;
  }
  if (plan.dehaze) {
    const auto identity = HashDehazeAnalysisInput(plan, input, document, last_lut_identity_).hash;
    if (identity != dehaze_analysis_identity_) {
      origins.push_back(DehazeTransmissionId(plan.drt.node_id));
      origins.push_back(DehazeAtmosphereId(plan.drt.node_id));
      origins.push_back(DiffusionScatterId(plan.drt.node_id));
      dehaze_analysis_identity_ = identity;
    }
  }
  // Keep only instances present this frame, so a removed and re-added ID counts as changed.
  last_adjustment_revision_ = std::move(seen_adjustments);

  if (origins.empty()) {
    return;
  }
  ++change_version_;
  std::set<GraphValueId> unique(origins.begin(), origins.end());
  for (const auto& origin : unique) {
    InvalidateFrom(origin);
  }
}

void RuntimeInvalidationState::CaptureFrameRepresentations(const ExecutionPlan& plan,
                                                           const PreparedRawInput& input) {
  sensor_identity_    = HashSensorSourceIdentity(input).hash;
  canonical_identity_ = HashCanonicalReferenceIdentity(plan, input).hash;
  frame_identity_     = HashFrameImageIdentity(plan, input, document_epoch_).hash;
}

void RuntimeInvalidationState::AdvanceDocumentEpoch() {
  ++document_epoch_;
  ++change_version_;
  for (auto& [id, record] : records_) {
    (void)id;
    record.required = change_version_;
  }
  ClearLastSeenRevisions();
}

void RuntimeInvalidationState::ClearLastSeenRevisions() {
  last_mask_revision_.clear();
  last_adjustment_revision_.clear();
  last_mix_revision_.clear();
  last_lut_identity_.clear();
  last_sensor_revision_        = kNoParameterRevision;
  last_white_balance_revision_ = kNoParameterRevision;
  last_drt_revision_           = kNoParameterRevision;
  last_diffusion_revision_     = kNoParameterRevision;
  last_film_exposure_revision_ = kNoParameterRevision;
  last_film_halation_revision_ = kNoParameterRevision;
  last_dehaze_strength_        = 0.0F;
  dehaze_analysis_identity_    = 0;
}

void RuntimeInvalidationState::Clear() {
  outgoing_.clear();
  records_.clear();
  ClearLastSeenRevisions();
  last_grade_bind_.clear();
  last_drt_input_     = {};
  bound_plan_         = {};
  document_epoch_     = 1;
  change_version_     = 0;
  sensor_identity_    = 0;
  frame_identity_     = 0;
  canonical_identity_ = 0;
}

auto RuntimeInvalidationState::RequiredRevision(const GraphValueId& id) const -> RuntimeRevision {
  const auto it = records_.find(id);
  return it == records_.end() ? 0 : it->second.required;
}

auto RuntimeInvalidationState::CompletedRevision(const GraphValueId& id) const -> RuntimeRevision {
  const auto it = records_.find(id);
  return it == records_.end() ? 0 : it->second.completed;
}

auto RuntimeInvalidationState::PublishedRepresentation(const GraphValueId& id) const
    -> ResultRepresentation {
  const auto it = records_.find(id);
  return it == records_.end() ? ResultRepresentation{} : it->second.published;
}

auto RuntimeInvalidationState::IsSatisfied(const GraphValueId& id,
                                           const ResultRepresentation& needed) const -> bool {
  const auto it = records_.find(id);
  if (it == records_.end()) {
    return false;
  }
  const auto& record = it->second;
  return record.completed != 0 && record.completed == record.required &&
         RepresentationSatisfies(record.published, needed);
}

auto RuntimeInvalidationState::HasCurrentRevision(const GraphValueId& id,
                                                  RuntimeRevision published_revision) const
    -> bool {
  return published_revision != 0 && RequiredRevision(id) == published_revision;
}

auto RuntimeInvalidationState::MakeImageRepresentation(const GraphValueId& id, ImageExtent extent,
                                                       TextureFormat format,
                                                       std::uint32_t source_detail) const
    -> ResultRepresentation {
  ResultRepresentation repr;
  repr.document_epoch = document_epoch_;
  repr.extent         = extent;
  repr.format         = format;
  repr.source_detail  = source_detail;
  if (id == sensor_output_) {
    repr.identity = sensor_identity_;
  } else if (IsDehazeAnalysisPort(id)) {
    repr.identity = dehaze_analysis_identity_;
  } else if (IsLocalTonePort(id) || IsDiffusionScatterPort(id) || IsFilmPrintResultPort(id)) {
    repr.identity = canonical_identity_;
  } else {
    repr.identity = frame_identity_;
  }
  return repr;
}

void RuntimeInvalidationState::MarkCompleted(const GraphValueId& id,
                                             const ResultRepresentation& representation) {
  auto& record     = Ensure(id);
  record.completed = record.required;
  record.published = representation;
}

auto RuntimeInvalidationState::Downstream(const GraphValueId& id) const
    -> std::vector<GraphValueId> {
  const auto it = outgoing_.find(id);
  return it == outgoing_.end() ? std::vector<GraphValueId>{} : it->second;
}

}  // namespace alcedo

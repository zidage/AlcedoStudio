//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/runtime/result_content_key.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "edit/graph/adjustment_ownership.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#ifdef ALCEDO_ENABLE_BRUSH_MASK
#include "edit/mask/brush_stroke.hpp"
#endif
#include "edit/mask/mask_model.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/runtime/compiled_mask_stack.hpp"

namespace alcedo {
namespace {

auto MixExtent(ContentHash& hash, Extent2D extent) -> void {
  hash.MixU32(extent.width);
  hash.MixU32(extent.height);
}

auto MixRect(ContentHash& hash, RectI rect) -> void {
  hash.MixI32(rect.x);
  hash.MixI32(rect.y);
  hash.MixI32(rect.width);
  hash.MixI32(rect.height);
}

auto MixMatrix(ContentHash& hash, const Matrix3x3& matrix) -> void {
  for (float value : matrix.m) {
    hash.MixF32(value);
  }
}

auto MixPreparedSource(ContentHash& hash, const PreparedSourceKey& key) -> void {
  hash.MixU64(key.encoded_content_hash);
  hash.MixU64(key.encoded_byte_count);
  hash.MixU32(static_cast<std::uint32_t>(key.input_kind));
  hash.MixU64(key.cfa_hash);
  hash.MixU64(key.dng_warp_hash);
  hash.MixU32(key.downsample_passes);
  MixRect(hash, key.sensor_active_area);
  hash.MixI32(key.orientation_flip);
  hash.MixU32(key.preparation_version);
  // Only an AI Denoise input has a model hash, so the keys of every other input stay as before.
  if (key.denoise_hash != 0) {
    hash.MixU64(key.denoise_hash);
  }
}

auto MixLinearization(ContentHash& hash, const RawLinearizationParams& linearization) -> void {
  for (float value : linearization.black_level) {
    hash.MixF32(value);
  }
  for (float value : linearization.white_level) {
    hash.MixF32(value);
  }
  for (float value : linearization.cam_mul) {
    hash.MixF32(value);
  }
  hash.MixI32(linearization.apply_as_shot_wb);
  hash.MixI32(linearization.black_tile_width);
  hash.MixI32(linearization.black_tile_height);
  for (float value : linearization.pattern_black) {
    hash.MixF32(value);
  }
}

auto MixSensorDevelopParams(ContentHash& hash, const DevelopPayload& params) -> void {
  hash.MixText(params.demosaic_method);
  hash.MixBool(params.highlights_reconstruct);
  hash.MixBool(params.lens_enabled);
  hash.MixBool(params.apply_vignetting);
  hash.MixBool(params.apply_distortion);
  hash.MixBool(params.apply_tca);
  hash.MixBool(params.apply_crop);
  hash.MixBool(params.auto_scale);
  hash.MixBool(params.use_user_scale);
  hash.MixF32(params.user_scale);
  hash.MixBool(params.projection_enabled);
  hash.MixText(params.target_projection);
  hash.MixText(params.lens_profile_db_path);
  hash.MixText(params.lens_maker);
  hash.MixText(params.lens_model);
  // The switch only: the render uses the installed model, whose version is in the prepared source
  // (D10). Nothing is mixed while it is off, so the keys of those documents stay as before.
  if (params.ai_denoise.has_value()) {
    hash.MixText("ai_denoise");
  }
}

auto MixCameraColorParams(ContentHash& hash, const DevelopPayload& params) -> void {
  hash.MixBool(params.use_camera_wb);
  hash.MixF32(params.user_wb);
  hash.MixText(params.wb_mode);
  hash.MixF32(params.custom_cct);
  hash.MixF32(params.custom_tint);
  hash.MixF32(params.as_shot_cct);
  hash.MixF32(params.as_shot_tint);
  const auto& profile = params.camera_profile;
  hash.MixU64(profile.dng_profile.Fingerprint().value_or(0));
  hash.MixBool(profile.color_matrices_valid);
  hash.MixBool(profile.forward_matrices_valid);
  hash.MixBool(profile.as_shot_neutral_valid);
  hash.MixBool(profile.calibration_illuminants_valid);
  for (double value : profile.color_matrix_1) {
    hash.MixF64(value);
  }
  for (double value : profile.color_matrix_2) {
    hash.MixF64(value);
  }
  for (double value : profile.forward_matrix_1) {
    hash.MixF64(value);
  }
  for (double value : profile.forward_matrix_2) {
    hash.MixF64(value);
  }
  for (double value : profile.as_shot_neutral) {
    hash.MixF64(value);
  }
  for (float value : profile.cam_mul) {
    hash.MixF32(value);
  }
  hash.MixF64(profile.color_matrix_1_cct);
  hash.MixF64(profile.color_matrix_2_cct);
  // The fingerprint covers the complete DCP content. Without a reference nothing is mixed, so the
  // keys of a document without a DCP selection stay as before.
  if (params.camera_profile_file.has_value()) {
    hash.MixText("camera_profile_file");
    hash.MixU64(params.camera_profile_file->fingerprint);
    // The merged tables of a DNG source also hold its calibration, which the DNG fingerprint
    // does not cover.
    if (const auto& tables = params.camera_profile_file->source_tables; tables) {
      hash.MixText("source_tables");
      hash.MixU64(tables->fingerprint);
    }
  }
}

/**
 * @brief Adjustment indices of @p grade in the compiled execution order.
 *
 * Content keys hash parameters in the order they execute, so a stored document
 * reorder that does not change execution keeps the same derived-image identity.
 */
auto GradeCompileIndices(const ColorGradeNodeModel& grade) -> std::vector<std::size_t> {
  std::vector<OperatorTypeId> types;
  types.reserve(grade.AdjustmentCount());
  for (std::size_t index = 0; index < grade.AdjustmentCount(); ++index) {
    types.push_back(grade.AdjustmentAt(index).Type());
  }
  return ColorGradeCompileIndexOrder(types);
}

auto MixGrade(ContentHash& hash, const ColorGradeNodeModel& grade) -> void {
  hash.MixBool(grade.Enabled());
  hash.MixF32(grade.Mix());
  hash.MixU64(grade.AdjustmentCount());
  for (const auto index : GradeCompileIndices(grade)) {
    hash.MixText(grade.AdjustmentIdAt(index).Value());
    hash.MixText(grade.AdjustmentAt(index).Type().Text());
    hash.MixText(grade.AdjustmentAt(index).ToJson().dump());
  }
}

auto MixDrtPost(ContentHash& hash, const DrtNodeModel& drt) -> void {
  hash.MixU64(drt.AdjustmentCount());
  for (std::size_t index = 0; index < drt.AdjustmentCount(); ++index) {
    hash.MixText(drt.AdjustmentIdAt(index).Value());
    hash.MixText(drt.AdjustmentAt(index).Type().Text());
    hash.MixText(drt.AdjustmentAt(index).ToJson().dump());
  }
}

auto FilmUvTableKey(const FilmPrintParams& film) -> ContentKey {
  ContentHash hash;
  hash.MixText("film_print.uv_table");
  hash.MixText(film.negative);
  hash.MixText(film.scene_light);
  hash.MixU32(kFilmPrintImplementationVersion);
  return hash.Key();
}

auto FilmPrintTableKey(const FilmPrintParams& film) -> ContentKey {
  ContentHash hash;
  hash.MixText("film_print.print_table");
  hash.MixText(film.negative);
  hash.MixText(film.print_material);
  hash.MixText(film.scene_light);
  hash.MixU32(kFilmPrintImplementationVersion);
  return hash.Key();
}

/**
 * @brief Mix the adjustments of @p grade that the LLF stage of this Grade reads.
 *
 * The LLF stage runs after Basic Tone and before Color (ColorGradeCompileOrder), so
 * the Color adjustments (Curve through LMT) are left out. @p include_local_tone_values
 * false also leaves out the Shadows and Highlights values (the LLF source key).
 */
auto MixGradeThroughLocalTone(ContentHash& hash, const ColorGradeNodeModel& grade,
                              bool include_local_tone_values) -> void {
  hash.MixBool(grade.Enabled());
  hash.MixF32(grade.Mix());
  for (const auto index : GradeCompileIndices(grade)) {
    const auto& type  = grade.AdjustmentAt(index).Type();
    const auto  group = ColorGradeCompileGroupOf(type);
    if (group == ColorGradeCompileGroup::Color) {
      break;
    }
    hash.MixText(grade.AdjustmentIdAt(index).Value());
    hash.MixText(type.Text());
    if (group == ColorGradeCompileGroup::LocalTone && !include_local_tone_values) {
      continue;
    }
    hash.MixText(grade.AdjustmentAt(index).ToJson().dump());
  }
}

auto MixNormalizedRect(ContentHash& hash, NormalizedRect rect) -> void {
  hash.MixF32(rect.x);
  hash.MixF32(rect.y);
  hash.MixF32(rect.w);
  hash.MixF32(rect.h);
}

auto MixMaskSourceModel(ContentHash& hash, const MaskModel& model,
                        const NodeId& owner_id) -> void {
  hash.MixText(owner_id.Value());
  hash.MixText(model.id.Value());
  hash.MixBool(model.enabled);
  hash.MixF32(model.opacity);
  hash.MixBool(model.invert);
  hash.MixU32(static_cast<std::uint32_t>(GetMaskSourceKind(model.source)));
  hash.MixBool(model.color_range.has_value());
  if (model.color_range.has_value()) {
    hash.MixF32(model.color_range->hue_start);
    hash.MixF32(model.color_range->hue_end);
    hash.MixF32(model.color_range->softness);
    hash.MixF32(model.color_range->min_chroma);
  }
  hash.MixBool(model.luminance_range.has_value());
  if (model.luminance_range.has_value()) {
    hash.MixF32(model.luminance_range->low);
    hash.MixF32(model.luminance_range->high);
    hash.MixF32(model.luminance_range->softness);
  }
#ifdef ALCEDO_ENABLE_BRUSH_MASK
  if (const auto* brush = std::get_if<BrushMaskSource>(&model.source)) {
    if (brush->asset_key.has_value()) {
      hash.MixText(brush->asset_key->Value());
    }
    hash.MixU32(brush->descriptor.extent.width);
    hash.MixU32(brush->descriptor.extent.height);
    MixNormalizedRect(hash, brush->descriptor.reference_bounds);
    hash.MixF32(brush->feather_radius);
    hash.MixU32(brush->source_format_version);
    hash.MixU32(brush->raster_algorithm_version);
    hash.MixF32(brush->placement_translation.x);
    hash.MixF32(brush->placement_translation.y);
    hash.MixU32(static_cast<std::uint32_t>(brush->strokes.size()));
    for (const auto& stroke : brush->strokes) {
      hash.MixText(stroke.id.Value());
      hash.MixU32(static_cast<std::uint32_t>(stroke.mode));
      const auto samples = BrushStrokeSamples(stroke);
      hash.MixU32(static_cast<std::uint32_t>(samples.size()));
      for (const auto& sample : samples) {
        hash.MixF32(sample.local_x);
        hash.MixF32(sample.local_y);
        hash.MixF32(sample.radius);
        hash.MixF32(sample.strength);
        hash.MixF32(sample.hardness);
      }
    }
    return;
  }
#endif
  if (const auto* radial = std::get_if<RadialMaskSource>(&model.source)) {
    hash.MixF32(radial->center_x);
    hash.MixF32(radial->center_y);
    hash.MixF32(radial->major_radius);
    hash.MixF32(radial->minor_radius);
    hash.MixF32(radial->rotation);
    hash.MixF32(radial->inner_feather);
    hash.MixF32(radial->outer_feather);
    return;
  }
  if (const auto* gradient = std::get_if<LinearGradientMaskSource>(&model.source)) {
    hash.MixF32(gradient->origin_x);
    hash.MixF32(gradient->origin_y);
    hash.MixF32(gradient->normal_x);
    hash.MixF32(gradient->normal_y);
    hash.MixF32(gradient->transition_distance);
    hash.MixF32(gradient->start_value);
    hash.MixF32(gradient->end_value);
    return;
  }
  if (const auto* ai = std::get_if<AiSegmentationMaskSource>(&model.source)) {
    // The stored coverage and the edge change set the pixels; the recipe, the model set, and the
    // fingerprint only describe how the coverage was made.
    hash.MixText(ai->asset_key.Value());
    hash.MixU32(ai->descriptor.extent.width);
    hash.MixU32(ai->descriptor.extent.height);
    MixNormalizedRect(hash, ai->descriptor.reference_bounds);
    hash.MixF32(ai->edge.feather_px);
    hash.MixI32(ai->edge.expand_px);
    return;
  }
  throw std::runtime_error("MixMaskSourceModel: Mask source kind " +
                           std::string{MaskSourceKindText(GetMaskSourceKind(model.source))} +
                           " has no content key");
}

auto MixCompiledMaskStack(ContentHash& hash, const PipelineDocument& document,
                          const CompiledMaskStack& stack) -> void {
  const auto* grade =
      dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(stack.owner_node_id));
  if (grade == nullptr) {
    return;
  }
  hash.MixText(stack.owner_node_id.Value());
  hash.MixU64(stack.sources.size());
  for (const auto& source : stack.sources) {
    const auto* model = grade->FindMask(source.mask_id);
    if (model == nullptr) {
      continue;
    }
    MixMaskSourceModel(hash, *model, stack.owner_node_id);
  }
}

auto MixLlfSharedIdentity(ContentHash& hash, const ExecutionPlan& plan,
                          const PreparedRawInput& input, const PipelineDocument& document) -> void {
  MixPreparedSource(hash, input.source_key);
  MixExtent(hash, plan.geometry.full_reference_extent);
  MixExtent(hash, plan.geometry.edit_extent);
  MixMatrix(hash, plan.geometry.reference_to_edit);
  MixExtent(hash, plan.source.host_extent);
  MixExtent(hash, plan.source.develop_output_extent);
  MixExtent(hash, plan.source.full_reference_extent);
  hash.MixU32(static_cast<std::uint32_t>(plan.source.kind));
  hash.MixU32(plan.source.downsample_passes);
  MixRect(hash, plan.source.sensor_active_area);
  const auto* develop = document.Develop();
  MixCameraColorParams(hash, develop == nullptr ? DevelopPayload{} : develop->Params().Params());
}

auto RequireCompiledGrade(const ExecutionPlan& plan, const PipelineDocument& document,
                          const NodeId& grade_id) -> const ColorGradeNodeModel& {
  if (plan.FindGrade(grade_id) == nullptr) {
    throw std::runtime_error("HashLlf: compiled Color Grade '" + std::string{grade_id.Value()} +
                             "' is missing");
  }
  const auto* grade =
      dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(grade_id));
  if (grade == nullptr) {
    throw std::runtime_error("HashLlf: Color Grade '" + std::string{grade_id.Value()} +
                             "' is missing from the document");
  }
  return *grade;
}

auto MixLlfGradeChain(ContentHash& hash, const ExecutionPlan& plan,
                      const PipelineDocument& document, const NodeId& grade_id,
                      bool include_local_tone_values) -> void {
  RequireCompiledGrade(plan, document, grade_id);
  for (const auto& compiled : plan.grade_nodes) {
    const auto* grade =
        dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(compiled.node_id));
    if (grade == nullptr) {
      throw std::runtime_error("HashLlf: Color Grade '" + std::string{compiled.node_id.Value()} +
                               "' is missing from the document");
    }
    hash.MixText(compiled.node_id.Value());
    if (compiled.mask_stack.has_value()) {
      MixCompiledMaskStack(hash, document, *compiled.mask_stack);
    }
    const bool target = compiled.node_id == grade_id;
    if (target) {
      MixGradeThroughLocalTone(hash, *grade, include_local_tone_values);
    } else {
      MixGrade(hash, *grade);
    }
    if (target) {
      return;
    }
  }
}

}  // namespace

auto AllDisabledMaskUnionKey() -> ContentKey {
  ContentHash hash;
  hash.MixText("mask.union.all_disabled");
  hash.MixU32(kMaskImplementationVersion);
  return hash.Key();
}

auto HashPreparedSourceKey(const PreparedSourceKey& key) -> ContentKey {
  ContentHash hash;
  MixPreparedSource(hash, key);
  return hash.Key();
}

auto HashLinearizationParams(const RawLinearizationParams& linearization) -> ContentKey {
  ContentHash hash;
  MixLinearization(hash, linearization);
  return hash.Key();
}

auto HashSensorSourceIdentity(const PreparedRawInput& input) -> ContentKey {
  ContentHash hash;
  MixPreparedSource(hash, input.source_key);
  MixLinearization(hash, input.linearization);
  hash.MixU32(static_cast<std::uint32_t>(input.input_kind));
  hash.MixU32(kSensorDevelopImplementationVersion);
  return hash.Key();
}

auto HashCanonicalReferenceIdentity(const ExecutionPlan& plan, const PreparedRawInput& input)
    -> ContentKey {
  ContentHash hash;
  hash.MixKey(HashSensorSourceIdentity(input));
  MixExtent(hash, plan.geometry.full_reference_extent);
  MixExtent(hash, plan.geometry.edit_extent);
  MixExtent(hash, plan.geometry.decoded_extent);
  MixMatrix(hash, plan.geometry.decoded_to_reference);
  MixMatrix(hash, plan.geometry.reference_to_edit);
  MixExtent(hash, plan.source.host_extent);
  MixExtent(hash, plan.source.develop_output_extent);
  MixExtent(hash, plan.source.full_reference_extent);
  hash.MixU32(static_cast<std::uint32_t>(plan.source.kind));
  hash.MixU32(plan.source.downsample_passes);
  MixRect(hash, plan.source.sensor_active_area);
  hash.MixU32(kLlfReferenceImplementationVersion);
  hash.MixU32(kGeometryImplementationVersion);
  return hash.Key();
}

auto HashFrameImageIdentity(const ExecutionPlan& plan, const PreparedRawInput& input,
                            RuntimeRevision document_epoch) -> ContentKey {
  ContentHash hash;
  hash.MixKey(HashSensorSourceIdentity(input));
  hash.MixKey(HashResolvedRenderGeometry(plan.geometry));
  hash.MixU64(document_epoch);
  hash.MixU32(plan.static_key.backend_capability_version);
  hash.MixU32(kCameraColorImplementationVersion);
  hash.MixU32(kPrimaryGradeImplementationVersion);
  hash.MixU32(kDrtImplementationVersion);
  hash.MixU32(kMaskImplementationVersion);
  return hash.Key();
}

auto HashLlfReferenceKey(const ExecutionPlan& plan, const PreparedRawInput& input,
                         const PipelineDocument& document, const NodeId& grade_id) -> ContentKey {
  ContentHash hash;
  MixLlfSharedIdentity(hash, plan, input, document);
  MixLlfGradeChain(hash, plan, document, grade_id, /*include_local_tone_values=*/true);
  hash.MixU32(kLlfReferenceImplementationVersion);
  return hash.Key();
}

auto HashLlfReferenceKey(const ExecutionPlan& plan, const PreparedRawInput& input,
                         const PipelineDocument& document) -> ContentKey {
  if (plan.FirstGrade() == nullptr) {
    ContentHash hash;
    MixLlfSharedIdentity(hash, plan, input, document);
    hash.MixU32(kLlfReferenceImplementationVersion);
    return hash.Key();
  }
  return HashLlfReferenceKey(plan, input, document, plan.FirstGrade()->node_id);
}

auto HashLlfSourceKey(const ExecutionPlan& plan, const PreparedRawInput& input,
                      const PipelineDocument& document, const NodeId& grade_id) -> ContentKey {
  ContentHash hash;
  MixLlfSharedIdentity(hash, plan, input, document);
  MixLlfGradeChain(hash, plan, document, grade_id, /*include_local_tone_values=*/false);
  hash.MixU32(kLlfReferenceImplementationVersion);
  return hash.Key();
}

auto HashLlfSourceKey(const ExecutionPlan& plan, const PreparedRawInput& input,
                      const PipelineDocument& document) -> ContentKey {
  if (plan.FirstGrade() == nullptr) {
    ContentHash hash;
    MixLlfSharedIdentity(hash, plan, input, document);
    hash.MixU32(kLlfReferenceImplementationVersion);
    return hash.Key();
  }
  return HashLlfSourceKey(plan, input, document, plan.FirstGrade()->node_id);
}

auto HashBoundInputs(std::span<const CompiledPassInput>        inputs,
                     const std::map<GraphValueId, ContentKey>& produced) -> ContentKey {
  std::vector<CompiledPassInput> ordered(inputs.begin(), inputs.end());
  std::sort(ordered.begin(), ordered.end(),
            [](const CompiledPassInput& lhs, const CompiledPassInput& rhs) {
              return lhs.port < rhs.port;
            });
  ContentHash hash;
  hash.MixU64(ordered.size());
  for (const auto& input : ordered) {
    hash.MixText(input.port.Value());
    const auto it = produced.find(input.source);
    if (it == produced.end()) {
      throw std::runtime_error("HashBoundInputs: missing producer key for " +
                               std::string{input.source.producer.Value()} + "." +
                               std::string{input.source.output_port.Value()});
    }
    hash.MixKey(it->second);
  }
  return hash.Key();
}

auto HashResolvedRenderGeometry(const ResolvedRenderGeometry& geometry) -> ContentKey {
  ContentHash hash;
  MixExtent(hash, geometry.decoded_extent);
  MixExtent(hash, geometry.full_reference_extent);
  MixExtent(hash, geometry.edit_extent);
  MixExtent(hash, geometry.render_extent);
  MixMatrix(hash, geometry.decoded_to_reference);
  MixMatrix(hash, geometry.reference_to_edit);
  MixMatrix(hash, geometry.edit_to_render);
  MixMatrix(hash, geometry.reference_to_render);
  MixMatrix(hash, geometry.render_to_reference);
  MixMatrix(hash, geometry.render_to_decoded);
  MixRect(hash, geometry.required_decoded_region);
  MixRect(hash, geometry.required_reference_region);
  hash.MixU32(static_cast<std::uint32_t>(geometry.filter));
  hash.MixU32(geometry.gpu_data.decoded_width);
  hash.MixU32(geometry.gpu_data.decoded_height);
  hash.MixU32(geometry.gpu_data.render_width);
  hash.MixU32(geometry.gpu_data.render_height);
  hash.MixU32(geometry.gpu_data.filter);
  for (float value : geometry.gpu_data.render_to_decoded) {
    hash.MixF32(value);
  }
  for (float value : geometry.gpu_data.border_rgba) {
    hash.MixF32(value);
  }
  hash.MixU32(kGeometryImplementationVersion);
  return hash.Key();
}

namespace {

/// Build input and grade keys up to the display endpoint, using the requested scene geometry.
auto BuildSceneResultContentKeys(const ExecutionPlan& plan, const ResolvedRenderGeometry& geometry,
                                 const PreparedRawInput& input, const PipelineDocument& document,
                                 FrameResultContentKeys& keys) -> ContentKey {
  keys.sensor_extent = ImageExtent{plan.source.develop_output_extent.width,
                                   plan.source.develop_output_extent.height};
  keys.geometry_extent = ImageExtent{geometry.render_extent.width, geometry.render_extent.height};

  const auto* develop = document.Develop();
  const auto  params  = develop == nullptr ? DevelopPayload{} : develop->Params().Params();

  ContentHash sensor;
  MixPreparedSource(sensor, input.source_key);
  MixLinearization(sensor, input.linearization);
  MixSensorDevelopParams(sensor, params);
  sensor.MixU32(static_cast<std::uint32_t>(input.input_kind));
  sensor.MixU32(kSensorDevelopImplementationVersion);
  keys.sensor_linear = sensor.Key();

  ContentHash resampled;
  resampled.MixKey(keys.sensor_linear);
  resampled.MixKey(HashResolvedRenderGeometry(geometry));
  keys.geometry_scene_source = resampled.Key();

  ContentHash camera;
  camera.MixKey(keys.geometry_scene_source);
  MixCameraColorParams(camera, params);
  camera.MixU32(kCameraColorImplementationVersion);
  keys.develop_image = camera.Key();
  keys.values[plan.sensor_linear_output] = keys.sensor_linear;
  keys.values[plan.geometry_output]      = keys.geometry_scene_source;
  keys.values[plan.develop_output]       = keys.develop_image;

  ContentKey scene = keys.develop_image;
  for (const auto& compiled : plan.grade_nodes) {
    ContentKey mask_key{};
    if (compiled.mask_stack.has_value()) {
      const auto* grade_model =
          dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(compiled.node_id));
      if (grade_model == nullptr) {
        throw std::runtime_error("BuildFrameResultContentKeys: Color Grade '" +
                                 std::string{compiled.node_id.Value()} +
                                 "' is missing from the document");
      }
      std::vector<std::pair<MaskId, ContentKey>> enabled_source_keys;
      for (const auto& source : compiled.mask_stack->sources) {
        const auto* model = grade_model->FindMask(source.mask_id);
        if (model == nullptr) {
          throw std::runtime_error("BuildFrameResultContentKeys: MaskId '" +
                                   std::string{source.mask_id.Value()} +
                                   "' is missing from the Color Grade");
        }
        ContentHash source_hash;
        source_hash.MixKey(keys.geometry_scene_source);
        source_hash.MixKey(scene);
        MixMaskSourceModel(source_hash, *model, compiled.node_id);
        source_hash.MixU32(kMaskImplementationVersion);
        const auto source_key = source_hash.Key();
        keys.values[source.effective_output] = source_key;
        if (model->enabled) {
          enabled_source_keys.emplace_back(source.mask_id, source_key);
        }
      }
      if (enabled_source_keys.empty()) {
        mask_key = AllDisabledMaskUnionKey();
      } else {
        std::sort(enabled_source_keys.begin(), enabled_source_keys.end(),
                  [](const std::pair<MaskId, ContentKey>& lhs,
                     const std::pair<MaskId, ContentKey>& rhs) { return lhs.first < rhs.first; });
        ContentHash union_hash;
        union_hash.MixKey(keys.geometry_scene_source);
        union_hash.MixU64(enabled_source_keys.size());
        for (const auto& [mask_id, source_key] : enabled_source_keys) {
          union_hash.MixText(mask_id.Value());
          union_hash.MixKey(source_key);
        }
        union_hash.MixU32(kMaskImplementationVersion);
        mask_key = union_hash.Key();
      }
      keys.values[compiled.mask_output] = mask_key;
      if (keys.mask.Empty()) {
        keys.mask = mask_key;
      }
    }
    const auto* grade =
        dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(compiled.node_id));
    if (grade == nullptr) {
      throw std::runtime_error("BuildFrameResultContentKeys: Color Grade '" +
                               std::string{compiled.node_id.Value()} +
                               "' is missing from the document");
    }
    ContentHash grade_hash;
    grade_hash.MixKey(scene);
    MixGrade(grade_hash, *grade);
    grade_hash.MixKey(mask_key);
    grade_hash.MixU32(kPrimaryGradeImplementationVersion);
    scene = grade_hash.Key();
    keys.values[compiled.scene_output] = scene;
    if (keys.primary_grade.Empty()) {
      keys.primary_grade = scene;
    }
  }
  if (keys.primary_grade.Empty()) {
    ContentHash grade;
    grade.MixKey(keys.develop_image);
    grade.MixKey(keys.mask);
    grade.MixU32(kPrimaryGradeImplementationVersion);
    keys.primary_grade = grade.Key();
  }

  return scene;
}

}  // namespace

auto HashDehazeAnalysisInput(const ExecutionPlan& plan, const PreparedRawInput& input,
                             const PipelineDocument&                document,
                             const std::map<NodeId, std::uint64_t>& lut_identities) -> ContentKey {
  FrameResultContentKeys keys;
  ContentHash            hash;
  hash.MixKey(BuildSceneResultContentKeys(plan, plan.dehaze.value().analysis_geometry, input,
                                          document, keys));
  for (const auto& [grade, identity] : lut_identities) {
    hash.MixText(grade.Value());
    hash.MixU64(identity);
  }
  return hash.Key();
}

auto BuildFrameResultContentKeys(const ExecutionPlan& plan, const PreparedRawInput& input,
                                 const PipelineDocument& document) -> FrameResultContentKeys {
  FrameResultContentKeys keys;
  const auto  scene = BuildSceneResultContentKeys(plan, plan.geometry, input, document, keys);

  ContentHash drt;
  drt.MixKey(scene);
  if (plan.dehaze) {
    drt.MixKey(HashDehazeAnalysisInput(plan, input, document, {}));
    drt.MixF32(plan.dehaze->strength);
  }
  if (document.Drt() != nullptr) {
    drt.MixText(document.Drt()->Params().ToJson().dump());
    MixDrtPost(drt, *document.Drt());
    // Other methods keep their keys: only a film print mixes its table keys and version.
    if (document.Drt()->Params().Method() == DrtMethod::FilmPrint) {
      const auto film       = document.Drt()->Params().FilmPrint();
      keys.film_uv_table    = FilmUvTableKey(film);
      keys.film_print_table = FilmPrintTableKey(film);
      drt.MixKey(keys.film_uv_table);
      drt.MixKey(keys.film_print_table);
      drt.MixU32(kFilmPrintImplementationVersion);
    }
  }
  if (plan.output_color_override.has_value()) {
    drt.MixU32(static_cast<std::uint32_t>(plan.output_color_override->encoding_space));
    drt.MixU32(static_cast<std::uint32_t>(plan.output_color_override->encoding_eotf));
    drt.MixF32(plan.output_color_override->peak_luminance);
  } else {
    drt.MixU32(0);
  }
  drt.MixU32(kDrtImplementationVersion);
  keys.drt_display = drt.Key();
  keys.values[plan.display_output] = keys.drt_display;
  return keys;
}

}  // namespace alcedo

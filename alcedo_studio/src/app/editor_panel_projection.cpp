//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/editor_panel_projection.hpp"

#include <algorithm>
#include <utility>

#include "app/editor_aldrt_fields.hpp"
#include "app/editor_detail_fields.hpp"
#include "app/editor_pipeline_command_service.hpp"
#include "edit/graph/aldrt_params.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_color_transform.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/film_format.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/operators/models/cat02_white_balance_model.hpp"
#include "edit/operators/models/clarity_model.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"
#include "image/dcp_camera_profile.hpp"

namespace alcedo {
namespace {

auto SetError(std::string* error, std::string message) -> bool {
  if (error != nullptr) {
    *error = std::move(message);
  }
  return false;
}

auto FinishField(const EditorParameterTarget& target, EditorPanelFieldValue value,
                 EditorPanelFieldPresentation* out) -> bool {
  out->field_key = target.field_key;
  out->source    = target;
  out->value     = std::move(value);
  return true;
}

auto ColorGradeModel(const PipelineDocument& document, const EditorParameterTarget& target,
                     std::string* error) -> const IOperatorModel* {
  const auto* grade =
      dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(target.node_id));
  if (grade == nullptr) {
    SetError(error, "Color Grade node is missing: " + std::string(target.node_id.Value()));
    return nullptr;
  }
  const auto* model = grade->FindAdjustment(target.adjustment_instance_id);
  if (model == nullptr) {
    SetError(error, "Adjustment instance is missing: " +
                        std::string(target.adjustment_instance_id.Value()));
    return nullptr;
  }
  return model;
}

auto DrtAdjustment(const PipelineDocument& document, const EditorParameterTarget& target,
                   std::string* error) -> const IOperatorModel* {
  if (target.owner_kind != EditorParameterOwnerKind::DrtPost) {
    SetError(error, "DRT/Post panel field requires a DRT target");
    return nullptr;
  }
  const auto* drt = document.Drt();
  if (drt == nullptr || drt->Id() != target.node_id) {
    SetError(error, "DRT node is missing: " + std::string(target.node_id.Value()));
    return nullptr;
  }
  const auto* model = drt->FindAdjustment(target.adjustment_instance_id);
  if (model == nullptr) {
    SetError(error, "Adjustment instance is missing: " +
                        std::string(target.adjustment_instance_id.Value()));
    return nullptr;
  }
  return model;
}

auto DevelopParams(const PipelineDocument& document, const EditorParameterTarget& target,
                   std::string* error) -> const DevelopParamsModel* {
  if (target.owner_kind != EditorParameterOwnerKind::Develop) {
    SetError(error, "Develop panel field requires a Develop target");
    return nullptr;
  }
  const auto* develop = document.Develop();
  if (develop == nullptr || develop->Id() != target.node_id) {
    SetError(error, "Develop node is missing: " + std::string(target.node_id.Value()));
    return nullptr;
  }
  return &develop->Params();
}

template <class Model>
auto ReadGradeScalar(const PipelineDocument& document, const EditorParameterTarget& target,
                     std::string_view display_key, EditorPanelFieldPresentation* out,
                     std::string* error) -> bool {
  const auto* model = ColorGradeModel(document, target, error);
  if (model == nullptr) {
    return false;
  }
  const auto* typed = dynamic_cast<const Model*>(model);
  if (typed == nullptr) {
    return SetError(error, "Adjustment Model type does not match field " + target.field_key);
  }
  return FinishField(target, EditorPanelScalarValue{std::string{display_key}, typed->Value()}, out);
}

template <class Model>
auto ReadDrtNestedScalar(const PipelineDocument& document, const EditorParameterTarget& target,
                         std::string_view object_key, std::string_view value_key,
                         EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* model = DrtAdjustment(document, target, error);
  if (model == nullptr) {
    return false;
  }
  const auto* typed = dynamic_cast<const Model*>(model);
  if (typed == nullptr) {
    return SetError(error, "Adjustment Model type does not match field " + target.field_key);
  }
  EditorPanelNestedScalarValue nested;
  nested.object_key = std::string{object_key};
  nested.value_key  = std::string{value_key};
  nested.value      = typed->Value();
  return FinishField(target, std::move(nested), out);
}

auto DrtMethodText(DrtMethod method) -> const char* {
  switch (method) {
    case DrtMethod::Aces20:
      return "aces_2_0";
    case DrtMethod::FilmPrint:
      return "film_print";
    case DrtMethod::Aldrt:
    default:
      return "aldrt";
  }
}

auto DrtSpaceText(DrtColorSpace space) -> const char* {
  switch (space) {
    case DrtColorSpace::Rec2020:
      return "rec2020";
    case DrtColorSpace::P3D65:
      return "p3_d65";
    case DrtColorSpace::Rec709:
    default:
      return "rec709";
  }
}

auto DrtEotfText(DrtEotf eotf) -> const char* {
  switch (eotf) {
    case DrtEotf::Linear:
      return "linear";
    case DrtEotf::St2084:
      return "st2084";
    case DrtEotf::Hlg:
      return "hlg";
    case DrtEotf::Gamma26:
      return "gamma_2_6";
    case DrtEotf::Bt1886:
      return "bt1886";
    case DrtEotf::Gamma18:
      return "gamma_1_8";
    case DrtEotf::SrgbPiecewise:
      return "srgb_piecewise";
    case DrtEotf::Gamma22:
    default:
      return "gamma_2_2";
  }
}

auto ReadExposure(const PipelineDocument& document, const EditorParameterTarget& target,
                  EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadGradeScalar<ExposureModel>(document, target, "exposure", out, error);
}

auto ReadContrast(const PipelineDocument& document, const EditorParameterTarget& target,
                  EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadGradeScalar<ContrastModel>(document, target, "contrast", out, error);
}

auto ReadWhite(const PipelineDocument& document, const EditorParameterTarget& target,
               EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadGradeScalar<WhiteModel>(document, target, "white", out, error);
}

auto ReadBlack(const PipelineDocument& document, const EditorParameterTarget& target,
               EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadGradeScalar<BlackModel>(document, target, "black", out, error);
}

auto ReadShadows(const PipelineDocument& document, const EditorParameterTarget& target,
                 EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadGradeScalar<ShadowsModel>(document, target, "shadows", out, error);
}

auto ReadHighlights(const PipelineDocument& document, const EditorParameterTarget& target,
                    EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadGradeScalar<HighlightsModel>(document, target, "highlights", out, error);
}

auto ReadSaturation(const PipelineDocument& document, const EditorParameterTarget& target,
                    EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadGradeScalar<SaturationModel>(document, target, "saturation", out, error);
}

auto ReadVibrance(const PipelineDocument& document, const EditorParameterTarget& target,
                  EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadGradeScalar<VibranceModel>(document, target, "vibrance", out, error);
}

auto ReadCurve(const PipelineDocument& document, const EditorParameterTarget& target,
               EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* model = ColorGradeModel(document, target, error);
  if (model == nullptr) {
    return false;
  }
  const auto* typed = dynamic_cast<const CurveModel*>(model);
  if (typed == nullptr) {
    return SetError(error, "Adjustment Model type does not match field curve");
  }
  return FinishField(target,
                     typed->Read([](const CurvePayload& payload) {
                       return EditorPanelCurveValue{payload.points, payload.red, payload.green,
                                                    payload.blue};
                     }),
                     out);
}

auto ReadLut(const PipelineDocument& document, const EditorParameterTarget& target,
             EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* model = ColorGradeModel(document, target, error);
  if (model == nullptr) {
    return false;
  }
  const auto* typed = dynamic_cast<const LmtModel*>(model);
  if (typed == nullptr) {
    return SetError(error, "Adjustment Model type does not match field lut");
  }
  return FinishField(
      target,
      EditorPanelLutValue{typed->Reference(), typed->DisplayName(), typed->Strength(),
                          typed->InputEncoding(), typed->OutputEncoding()},
      out);
}

auto ReadHls(const PipelineDocument& document, const EditorParameterTarget& target,
             EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* model = ColorGradeModel(document, target, error);
  if (model == nullptr) {
    return false;
  }
  const auto* typed = dynamic_cast<const HlsModel*>(model);
  if (typed == nullptr) {
    return SetError(error, "Adjustment Model type does not match field hls");
  }
  EditorPanelHlsValue value;
  value.hls_adj_table = typed->AdjustmentTable();
  value.bands         = typed->PanelBands();
  value.target_hls    = typed->TargetHls();
  return FinishField(target, std::move(value), out);
}

auto ReadColorWheel(const PipelineDocument& document, const EditorParameterTarget& target,
                    EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* model = ColorGradeModel(document, target, error);
  if (model == nullptr) {
    return false;
  }
  const auto* typed = dynamic_cast<const ColorWheelModel*>(model);
  if (typed == nullptr) {
    return SetError(error, "Adjustment Model type does not match field color_wheel");
  }
  EditorPanelColorWheelValue value;
  value.lift   = typed->Lift();
  value.gamma  = typed->Gamma();
  value.gain   = typed->Gain();
  value.offset = typed->Offset();
  return FinishField(target, std::move(value), out);
}

auto ReadGradeWhiteBalance(const PipelineDocument& document, const EditorParameterTarget& target,
                           EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* model = ColorGradeModel(document, target, error);
  if (model == nullptr) {
    return false;
  }
  const auto* typed = dynamic_cast<const Cat02WhiteBalanceModel*>(model);
  if (typed == nullptr) {
    return SetError(error, "Adjustment Model type does not match field grade_white_balance");
  }
  return FinishField(target, EditorPanelGradeWhiteBalanceValue{typed->Temperature(), typed->Tint()},
                     out);
}

/// One Clarity or Sharpen value, `{"<Model key>": value}`, read from the Model of the target owner:
/// the DRT/Post finish for `clarity`, `sharpen` and their values, the target Color Grade for the
/// `grade_` fields. A target of the other owner or a Model of another type is an error.
auto ReadDetailValue(const PipelineDocument& document, const EditorParameterTarget& target,
                     EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* field = FindEditorDetailField(target.field_key);
  if (field == nullptr) {
    return SetError(error, "Not a Clarity or Sharpen panel field: " + target.field_key);
  }
  const IOperatorModel* model = nullptr;
  if (field->scope == EditorDetailScope::Grade) {
    if (target.owner_kind != EditorParameterOwnerKind::ColorGrade) {
      return SetError(error, "Panel field " + target.field_key + " requires a Color Grade target");
    }
    model = ColorGradeModel(document, target, error);
  } else {
    model = DrtAdjustment(document, target, error);
  }
  if (model == nullptr) {
    return false;
  }
  if (model->Type() != EditorDetailOperatorType(*field)) {
    return SetError(error, "Adjustment Model type does not match field " + target.field_key);
  }
  float value = 0.0f;
  if (field->detail == EditorDetailAdjustment::Clarity) {
    value = EditorDetailValueOf(*ReadClarityPayload(*model), field->property);
  } else {
    value = EditorDetailValueOf(*ReadSharpenPayload(*model), field->property);
  }
  return FinishField(
      target,
      EditorPanelScalarValue{std::string{EditorDetailPropertySpecOf(*field).model_key}, value},
      out);
}

auto ReadHalation(const PipelineDocument& document, const EditorParameterTarget& target,
                  EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadDrtNestedScalar<HalationModel>(document, target, "halation", "strength", out, error);
}

auto ReadDiffusion(const PipelineDocument& document, const EditorParameterTarget& target,
                   EditorPanelFieldPresentation* out, std::string* error) -> bool {
  if (target.owner_kind != EditorParameterOwnerKind::DrtPost) {
    return SetError(error, "Diffusion panel field requires a DRT target");
  }
  const auto* drt = document.Drt();
  if (drt == nullptr || drt->Id() != target.node_id) {
    return SetError(error, "DRT node is missing: " + std::string(target.node_id.Value()));
  }
  EditorPanelNestedScalarValue nested;
  nested.object_key = "diffusion";
  nested.value_key  = "strength";
  nested.value      = drt->Params().DiffusionStrength();
  return FinishField(target, std::move(nested), out);
}

/// One ALDRT value of the document DRT: `{"<key of params.aldrt>": value}` under its field key.
auto ReadAldrtValue(const PipelineDocument& document, const EditorParameterTarget& target,
                    EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* aldrt = FindEditorAldrtField(target.field_key);
  if (aldrt == nullptr) {
    return SetError(error, "Not an ALDRT panel field: " + target.field_key);
  }
  if (target.owner_kind != EditorParameterOwnerKind::DrtPost) {
    return SetError(error, "ALDRT panel field requires a DRT target");
  }
  const auto* drt = document.Drt();
  if (drt == nullptr || drt->Id() != target.node_id) {
    return SetError(error, "DRT node is missing: " + std::string(target.node_id.Value()));
  }
  EditorPanelScalarValue value;
  value.display_key = std::string{EditorAldrtModelKey(*aldrt)};
  value.value       = AldrtFieldValue(drt->Params().Aldrt(), aldrt->aldrt_field);
  return FinishField(target, std::move(value), out);
}

auto ReadFilmFormat(const PipelineDocument& document, const EditorParameterTarget& target,
                    EditorPanelFieldPresentation* out, std::string* error) -> bool {
  if (target.owner_kind != EditorParameterOwnerKind::DrtPost) {
    return SetError(error, "Film format panel field requires a DRT target");
  }
  const auto* drt = document.Drt();
  if (drt == nullptr || drt->Id() != target.node_id) {
    return SetError(error, "DRT node is missing: " + std::string(target.node_id.Value()));
  }
  EditorPanelFilmFormatValue value;
  value.film_format = std::string{FilmFormatId(drt->Params().FilmFormat())};
  return FinishField(target, std::move(value), out);
}

auto ReadFilmGrain(const PipelineDocument& document, const EditorParameterTarget& target,
                   EditorPanelFieldPresentation* out, std::string* error) -> bool {
  return ReadDrtNestedScalar<FilmGrainModel>(document, target, "film_grain", "strength", out, error);
}

auto ReadOdt(const PipelineDocument& document, const EditorParameterTarget& target,
             EditorPanelFieldPresentation* out, std::string* error) -> bool {
  if (target.owner_kind != EditorParameterOwnerKind::DrtPost) {
    return SetError(error, "ODT panel field requires a DRT target");
  }
  const auto* drt = document.Drt();
  if (drt == nullptr || drt->Id() != target.node_id) {
    return SetError(error, "DRT node is missing: " + std::string(target.node_id.Value()));
  }
  const auto& params = drt->Params();
  EditorPanelOdtValue value;
  value.method         = DrtMethodText(params.Method());
  value.encoding_space = DrtSpaceText(params.EncodingSpace());
  value.encoding_eotf  = DrtEotfText(params.EncodingEotf());
  value.limiting_space = DrtSpaceText(params.LimitingSpace());
  value.peak_luminance = params.PeakLuminance();
  value.film_print     = params.FilmPrint();
  const auto* develop  = document.Develop();
  value.film_as_shot_available =
      develop != nullptr && RawWhiteBalanceCct(develop->Params().Params()).has_value();
  return FinishField(target, std::move(value), out);
}

auto ReadRawDecode(const PipelineDocument& document, const EditorParameterTarget& target,
                   EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* params = DevelopParams(document, target, error);
  if (params == nullptr) {
    return false;
  }
  EditorPanelRawDecodeValue value;
  value.method                 = params->DemosaicMethod();
  value.highlights_reconstruct = params->HighlightsReconstruct();
  value.ai_denoise             = params->AiDenoise().has_value();
  return FinishField(target, std::move(value), out);
}

auto ReadColorTemp(const PipelineDocument& document, const EditorParameterTarget& target,
                   EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* params = DevelopParams(document, target, error);
  if (params == nullptr) {
    return false;
  }
  EditorPanelColorTempValue value;
  value.mode         = params->WhiteBalanceMode();
  value.custom_cct   = params->CustomCct();
  value.custom_tint  = params->CustomTint();
  value.as_shot_cct  = params->AsShotCct();
  value.as_shot_tint = params->AsShotTint();
  return FinishField(target, std::move(value), out);
}

auto ReadLens(const PipelineDocument& document, const EditorParameterTarget& target,
              EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* params = DevelopParams(document, target, error);
  if (params == nullptr) {
    return false;
  }
  EditorPanelLensValue value;
  value.enabled    = params->LensEnabled();
  value.lens_maker = params->LensMaker();
  value.lens_model = params->LensModel();
  return FinishField(target, std::move(value), out);
}

auto ReadInputProfile(const PipelineDocument& document, const EditorParameterTarget& target,
                      EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* params = DevelopParams(document, target, error);
  if (params == nullptr) {
    return false;
  }
  EditorPanelInputProfileValue value;
  if (const auto input = params->RasterInput(); input.has_value()) {
    const auto description    = RasterColorDescriptionToJson(input->source_color_);
    value.raster              = true;
    value.profile_override    = input->profile_override_;
    value.profile_description = input->source_color_.profile_description_;
    value.origin              = description.at("origin").get<std::string>();
    value.referral            = description.at("referral").get<std::string>();
  }
  return FinishField(target, std::move(value), out);
}

auto ReadCameraProfileFile(const PipelineDocument& document, const EditorParameterTarget& target,
                           EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto* params = DevelopParams(document, target, error);
  if (params == nullptr) {
    return false;
  }
  EditorPanelCameraProfileFileValue value;
  value.raster           = params->RasterInput().has_value();
  value.embedded_default = params->DngProfile().IsReferenced();
  if (const auto reference = params->CameraProfileFile(); reference.has_value()) {
    value.selected     = true;
    value.resolved     = reference->IsBound();
    value.has_tone_curve = value.resolved && reference->profile->profile_tone_curve != nullptr;
    value.profile_tone   = reference->profile_tone;
    value.camera_model = reference->camera_model;
    value.profile_name = reference->profile_name;
  }
  return FinishField(target, std::move(value), out);
}

auto ReadGeometry(const PipelineDocument& document, const EditorParameterTarget& target,
                  EditorPanelFieldPresentation* out, std::string* error) -> bool {
  if (target.owner_kind != EditorParameterOwnerKind::Document) {
    return SetError(error, "Geometry panel field requires a document target");
  }
  const auto& geometry = document.Geometry();
  EditorPanelGeometryValue value;
  value.document_format_version = document.FormatVersion();
  value.crop_rect         = geometry.CropRect();
  value.rotation_degrees  = geometry.RotationDegrees();
  value.aspect_preset     = geometry.AspectPreset();
  value.aspect_ratio      = geometry.AspectRatio();
  value.orientation       = geometry.Orientation();
  value.use_projective_crop = geometry.HasManualTransformSettings();
  return FinishField(target, std::move(value), out);
}

/// Project the owning geometry's manual fields for read-only panel and automation consumers.
auto ReadGeometryTransform(const PipelineDocument& document, const EditorParameterTarget& target,
                           EditorPanelFieldPresentation* out, std::string* error) -> bool {
  if (target.owner_kind != EditorParameterOwnerKind::Document) {
    return SetError(error, "Geometry transform requires a document target");
  }
  return FinishField(target, ImageGeometryParams{document.Geometry().RenderParams()}, out);
}

auto ReadThroughTable(const PipelineDocument& document, const EditorParameterTarget& target,
                      const EditorPanelAdapterTable& table, EditorPanelFieldPresentation* out,
                      std::string* error) -> bool {
  if (out == nullptr) {
    return SetError(error, "Panel field output is null");
  }
  const auto target_error = DescribeEditorParameterTargetError(target, target.field_key);
  if (!target_error.empty()) {
    return SetError(error, target_error);
  }
  const auto* adapter = table.Find(target.field_key);
  if (adapter == nullptr || adapter->read == nullptr) {
    return SetError(error, "No panel adapter for field: " + target.field_key);
  }
  EditorPanelFieldPresentation local;
  if (!adapter->read(document, target, &local, error)) {
    return false;
  }
  *out = std::move(local);
  return true;
}

auto ProjectThroughTable(const PipelineDocument& document,
                         std::span<const EditorParameterTarget> targets,
                         std::uint64_t session_generation, const EditorPanelAdapterTable& table,
                         EditorPanelProjection* out, std::string* error) -> bool {
  if (out == nullptr) {
    return SetError(error, "Panel projection output is null");
  }
  EditorPanelProjection local;
  local.session_generation = session_generation;
  local.fields.reserve(targets.size());
  for (const auto& target : targets) {
    EditorPanelFieldPresentation field;
    if (!ReadThroughTable(document, target, table, &field, error)) {
      return false;
    }
    local.fields.push_back(std::move(field));
  }
  *out = std::move(local);
  return true;
}

}  // namespace

auto EditorPanelAdapterTable::Production() -> EditorPanelAdapterTable {
  static const auto kProduction = [] {
    EditorPanelAdapterTable table;
    table.Add({"exposure", "tone", &ReadExposure, true});
    table.Add({"contrast", "tone", &ReadContrast, true});
    table.Add({"white", "tone", &ReadWhite, true});
    table.Add({"black", "tone", &ReadBlack, true});
    table.Add({"shadows", "tone", &ReadShadows, true});
    table.Add({"highlights", "tone", &ReadHighlights, true});
    table.Add({"curve", "tone", &ReadCurve, true});
    table.Add({"saturation", "look", &ReadSaturation, true});
    table.Add({"vibrance", "look", &ReadVibrance, true});
    table.Add({"grade_white_balance", "look", &ReadGradeWhiteBalance, true});
    table.Add({"hls", "look", &ReadHls, true});
    table.Add({"color_wheel", "look", &ReadColorWheel, true});
    table.Add({"lut", "lut", &ReadLut, true});
    // The Clarity and Sharpen values of the DRT/Post finish, then those of the Color Grade.
    for (const auto& detail : kEditorDetailFields) {
      if (detail.scope == EditorDetailScope::Post) {
        table.Add({detail.field_key, "look", &ReadDetailValue});
      }
    }
    for (const auto& detail : kEditorDetailFields) {
      if (detail.scope == EditorDetailScope::Grade) {
        table.Add({detail.field_key, "detail", &ReadDetailValue, true});
      }
    }
    table.Add({"film_grain", "look", &ReadFilmGrain});
    table.Add({"halation", "look", &ReadHalation});
    table.Add({"diffusion", "look", &ReadDiffusion});
    table.Add({"film_format", "look", &ReadFilmFormat});
    table.Add({"odt", "display", &ReadOdt});
    for (const auto& aldrt : kAldrtFields) {
      table.Add({aldrt.field_key, "display", &ReadAldrtValue});
    }
    table.Add({"raw_decode", "raw", &ReadRawDecode});
    table.Add({"color_temp", "look", &ReadColorTemp});
    table.Add({"lens_calib", "raw", &ReadLens});
    table.Add({"input_profile", "raw", &ReadInputProfile});
    table.Add({"camera_profile_file", "raw", &ReadCameraProfileFile});
    table.Add({"crop_rotate", "geometry", &ReadGeometry});
    table.Add({"geometry_transform", "geometry", &ReadGeometryTransform});
    return table;
  }();
  return kProduction;
}

void EditorPanelAdapterTable::Add(EditorPanelAdapter adapter) { adapters_.push_back(adapter); }

auto EditorPanelAdapterTable::Find(std::string_view field_key) const -> const EditorPanelAdapter* {
  const auto found = std::find_if(adapters_.begin(), adapters_.end(),
                                  [field_key](const EditorPanelAdapter& adapter) {
                                    return adapter.field_key == field_key;
                                  });
  if (found == adapters_.end()) {
    return nullptr;
  }
  return &*found;
}

auto EditorPanelAdapterTable::Adapters() const -> std::span<const EditorPanelAdapter> {
  return adapters_;
}

auto EditorPanelProjectionIsCurrent(const EditorPanelProjection& projection,
                                    std::uint64_t session_generation) -> bool {
  return projection.session_generation == session_generation;
}

void UpsertEditorPanelField(EditorPanelProjection* projection, EditorPanelFieldPresentation field) {
  if (projection == nullptr) {
    return;
  }
  auto existing = std::find_if(projection->fields.begin(), projection->fields.end(),
                               [&](const EditorPanelFieldPresentation& current) {
                                 return current.field_key == field.field_key;
                               });
  if (existing == projection->fields.end()) {
    projection->fields.push_back(std::move(field));
    return;
  }
  *existing = std::move(field);
}

auto ReadEditorPanelField(const PipelineDocument& document, const EditorParameterTarget& target,
                          EditorPanelFieldPresentation* out, std::string* error) -> bool {
  const auto table = EditorPanelAdapterTable::Production();
  return ReadThroughTable(document, target, table, out, error);
}

auto ReadEditorPanelField(const PipelineDocument& document, const EditorParameterTarget& target,
                          const EditorPanelAdapterTable& table, EditorPanelFieldPresentation* out,
                          std::string* error) -> bool {
  return ReadThroughTable(document, target, table, out, error);
}

auto CurrentPanelProjectionTargets(const PipelineDocument& document, std::string* error)
    -> std::optional<std::vector<EditorParameterTarget>> {
  std::vector<EditorParameterTarget> targets;
  const auto                         table     = EditorPanelAdapterTable::Production();
  const bool                         has_grade = document.PrimaryGrade() != nullptr;
  targets.reserve(table.Adapters().size());
  for (const auto& adapter : table.Adapters()) {
    if (adapter.requires_color_grade && !has_grade) {
      continue;
    }
    std::string field_error;
    auto        target =
        CompleteCurrentPanelParameterTarget(document, std::string{adapter.field_key}, &field_error);
    if (!target.has_value()) {
      SetError(error, field_error);
      return std::nullopt;
    }
    targets.push_back(*target);
  }
  return targets;
}

auto ProjectEditorPanelFields(const PipelineDocument& document,
                              std::span<const EditorParameterTarget> targets,
                              std::uint64_t session_generation, EditorPanelProjection* out,
                              std::string* error) -> bool {
  const auto table = EditorPanelAdapterTable::Production();
  return ProjectThroughTable(document, targets, session_generation, table, out, error);
}

auto ProjectEditorPanelFields(const PipelineDocument& document,
                              std::span<const EditorParameterTarget> targets,
                              std::uint64_t session_generation, const EditorPanelAdapterTable& table,
                              EditorPanelProjection* out, std::string* error) -> bool {
  return ProjectThroughTable(document, targets, session_generation, table, out, error);
}

auto ProjectCurrentPanelFields(const PipelineDocument& document, std::uint64_t session_generation,
                               EditorPanelProjection* out, std::string* error) -> bool {
  const auto targets = CurrentPanelProjectionTargets(document, error);
  if (!targets.has_value()) {
    return false;
  }
  return ProjectEditorPanelFields(document, *targets, session_generation, out, error);
}

}  // namespace alcedo

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/editor_pipeline_command_service.hpp"

#include <algorithm>
#include <exception>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/dcp_camera_profile_binding.hpp"
#include "app/editor_aldrt_fields.hpp"
#include "app/editor_detail_fields.hpp"
#include "app/editor_parameter_write.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/film_format.hpp"
#include "edit/graph/graph_validation.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/runtime/profile_tone_curve_import.hpp"
#include "image/dcp_camera_profile.hpp"

namespace alcedo {
namespace {

auto SetError(std::string* error, std::string message) -> bool {
  if (error != nullptr) {
    *error = std::move(message);
  }
  return false;
}

auto JoinValidation(const std::vector<GraphValidationError>& errors) -> std::string {
  std::string text;
  for (const auto& item : errors) {
    if (!text.empty()) {
      text += "; ";
    }
    text += item.message;
  }
  return text;
}

auto ColorGradeOf(const PipelineDocument& document, const NodeId& id, std::string* error)
    -> const ColorGradeNodeModel* {
  const auto* grade = dynamic_cast<const ColorGradeNodeModel*>(document.Graph().FindNode(id));
  if (grade == nullptr) {
    SetError(error, "Color Grade node is missing: " + std::string(id.Value()));
    return nullptr;
  }
  return grade;
}

auto IsDrtPostAdjustmentField(std::string_view field) -> bool {
  return IsEditorPostDetailField(field) || field == "halation" || field == "film_grain";
}

auto OperatorTypeForCurrentPanelField(std::string_view field) -> const OperatorTypeId* {
  if (field == "exposure") return &type_ids::Exposure();
  if (field == "contrast") return &type_ids::Contrast();
  if (field == "white" || field == "whites") return &type_ids::White();
  if (field == "black" || field == "blacks") return &type_ids::Black();
  if (field == "shadows") return &type_ids::Shadows();
  if (field == "highlights") return &type_ids::Highlights();
  if (field == "curve") return &type_ids::Curve();
  if (field == "saturation") return &type_ids::Saturation();
  if (field == "vibrance") return &type_ids::Vibrance();
  if (field == "grade_white_balance") return &type_ids::Cat02WhiteBalance();
  if (field == "hls" || field == "HLS") return &type_ids::Hls();
  if (field == "color_wheel") return &type_ids::ColorWheel();
  if (field == "lut" || field == "ocio_lmt") return &type_ids::Lmt();
  if (const auto* detail = FindEditorDetailField(field); detail != nullptr) {
    return &EditorDetailOperatorType(*detail);
  }
  if (field == "halation") return &type_ids::Halation();
  if (field == "film_grain") return &type_ids::FilmGrain();
  return nullptr;
}

auto CurrentPanelColorGrade(const PipelineDocument& document) -> const ColorGradeNodeModel* {
  if (const auto* primary = document.PrimaryGrade(); primary != nullptr) {
    return primary;
  }
  const auto grades = ColorGradesOnImageBackbone(document);
  return grades.empty() ? nullptr : grades.front();
}

auto DrtPostModel(const DrtNodeModel& drt, const AdjustmentInstanceId& id, std::string* error)
    -> const IOperatorModel* {
  const auto* model = drt.FindAdjustment(id);
  if (model == nullptr) {
    SetError(error, "Adjustment instance is missing: " + std::string(id.Value()));
  }
  return model;
}

}  // namespace

auto ApplyEditorParameterPatch(PipelineDocument& document, const EditorParameterTarget& target,
                               const nlohmann::json& params, std::string* error,
                               Extent2D source_extent) -> bool {
  auto write = ParseEditorParameterWrite(target.field_key, params, error);
  if (!write.has_value()) {
    return false;
  }
  return ApplyEditorParameterWrite(document, target, *write, error, source_extent);
}

auto ApplyEditorParameterValue(PipelineDocument& document, const EditorParameterTarget& target,
                               const nlohmann::json& value, std::string* error) -> bool {
  auto write = ParseEditorParameterValue(target.field_key, value, error);
  if (!write.has_value()) {
    return false;
  }
  if (target.owner_kind == EditorParameterOwnerKind::Document) {
    const auto target_error = DescribeEditorParameterTargetError(target, target.field_key);
    if (!target_error.empty()) {
      return SetError(error, target_error);
    }
    try {
      document.ApplyGeometryUpdate(std::get<ImageGeometryUpdate>(*write));
      return true;
    } catch (const std::exception& ex) {
      return SetError(error, ex.what());
    }
  }
  return ApplyEditorParameterWrite(document, target, *write, error);
}

auto ReadEditorParameterJson(const PipelineDocument& document, const EditorParameterTarget& target,
                             nlohmann::json* json, std::string* error) -> bool {
  if (json == nullptr) {
    return SetError(error, "Editor parameter JSON storage is required");
  }
  const auto target_error = DescribeEditorParameterTargetError(target, target.field_key);
  if (!target_error.empty()) {
    return SetError(error, target_error);
  }
  try {
    switch (target.owner_kind) {
      case EditorParameterOwnerKind::ColorGrade: {
        const auto* grade = ColorGradeOf(document, target.node_id, error);
        if (grade == nullptr) {
          return false;
        }
        const auto* model = grade->FindAdjustment(target.adjustment_instance_id);
        if (model == nullptr) {
          return SetError(error, "Adjustment instance is missing: " +
                                     std::string(target.adjustment_instance_id.Value()));
        }
        *json = model->ToJson();
        return true;
      }
      case EditorParameterOwnerKind::Document:
        *json = document.Geometry().ToJson(true, target.field_key == "geometry_transform");
        (*json)["document_format_version"] = document.FormatVersion();
        return true;
      case EditorParameterOwnerKind::Develop: {
        const auto* develop = document.Develop();
        if (develop == nullptr || develop->Id() != target.node_id) {
          return SetError(error, "Develop node is missing: " + std::string(target.node_id.Value()));
        }
        *json = develop->Params().ToJson();
        return true;
      }
      case EditorParameterOwnerKind::DrtPost: {
        const auto* drt = document.Drt();
        if (drt == nullptr || drt->Id() != target.node_id) {
          return SetError(error, "DRT node is missing: " + std::string(target.node_id.Value()));
        }
        if (IsDrtPostAdjustmentField(target.field_key)) {
          const auto* model = DrtPostModel(*drt, target.adjustment_instance_id, error);
          if (model == nullptr) {
            return false;
          }
          *json = model->ToJson();
          return true;
        }
        if (target.field_key == "diffusion") {
          *json = {{"strength", drt->Params().DiffusionStrength()}};
          return true;
        }
        if (target.field_key == "film_format") {
          *json = {{"film_format", std::string{FilmFormatId(drt->Params().FilmFormat())}}};
          return true;
        }
        if (const auto* aldrt = FindEditorAldrtField(target.field_key); aldrt != nullptr) {
          *json = {{std::string{EditorAldrtModelKey(*aldrt)},
                    AldrtFieldValue(drt->Params().Aldrt(), aldrt->aldrt_field)}};
          return true;
        }
        *json = drt->Params().OutputTransformJson();
        return true;
      }
      default:
        return SetError(error, "Editor parameter target owner_kind is not supported");
    }
  } catch (const std::exception& ex) {
    return SetError(error, ex.what());
  }
}

namespace {

auto SaturationOf(const ColorGradeNodeModel& grade) -> std::optional<float> {
  const auto* saturation =
      dynamic_cast<const SaturationModel*>(grade.FindAdjustmentByType(type_ids::Saturation()));
  if (saturation == nullptr) return std::nullopt;
  return saturation->Value();
}

auto RgbCurveOf(const ColorGradeNodeModel& grade) -> std::optional<std::vector<CurvePoint>> {
  const auto* curve =
      dynamic_cast<const CurveModel*>(grade.FindAdjustmentByType(type_ids::Curve()));
  if (curve == nullptr) return std::nullopt;
  return curve->Points();
}

/// The Color Grade 1 of the history root: the RAW import look of the image.
auto ImportLookGrade(const PipelineDocument& root_document) -> const ColorGradeNodeModel* {
  return root_document.PrimaryGrade();
}

/// True when @p grade still has the saturation of the import look and that saturation is not
/// @p reset_value, so a reset to @p reset_value changes it.
auto HasImportLookSaturation(const ColorGradeNodeModel& grade,
                             const PipelineDocument& root_document, float reset_value) -> bool {
  const auto* look = ImportLookGrade(root_document);
  if (look == nullptr) return false;
  const auto look_saturation = SaturationOf(*look);
  return look_saturation.has_value() && *look_saturation != reset_value &&
         SaturationOf(grade) == look_saturation;
}

/// True when the RGB curve of @p grade still has the points of the import look and those points
/// are not the identity, so a reset to the identity changes it.
auto HasImportLookCurve(const ColorGradeNodeModel& grade, const PipelineDocument& root_document)
    -> bool {
  const auto* look = ImportLookGrade(root_document);
  if (look == nullptr) return false;
  const auto look_curve = RgbCurveOf(*look);
  return look_curve.has_value() && *look_curve != IdentityCurvePoints() &&
         RgbCurveOf(grade) == look_curve;
}

}  // namespace

auto FilmPrintEntrySaturationTarget(const PipelineDocument& document,
                                    const PipelineDocument& root_document,
                                    const nlohmann::json&   odt_before,
                                    const nlohmann::json&   odt_after)
    -> std::optional<EditorParameterTarget> {
  const auto is_film_print = [](const nlohmann::json& odt) {
    return odt.value("method", std::string{}) == "film_print";
  };
  if (is_film_print(odt_before) || !is_film_print(odt_after)) {
    return std::nullopt;
  }
  const auto* grade = CurrentPanelColorGrade(document);
  if (grade == nullptr ||
      !HasImportLookSaturation(*grade, root_document, kFilmPrintEntrySaturation)) {
    return std::nullopt;
  }
  std::string ignored;
  return CompleteCurrentPanelParameterTarget(document, "saturation", &ignored);
}

namespace {

/// The curve write of an entry reset: the RGB curve gets @p points, the channel curves stay.
auto RgbCurvePatch(std::span<const CurvePoint> points) -> nlohmann::json {
  nlohmann::json list = nlohmann::json::array();
  for (const auto& point : points) {
    list.push_back({{"x", point.x}, {"y", point.y}});
  }
  return {{"curve", {{"points", std::move(list)}}}};
}

auto IdentityRgbCurvePatch() -> nlohmann::json { return RgbCurvePatch(IdentityCurvePoints()); }

}  // namespace

auto FilmPrintEntryCurveTarget(const PipelineDocument& document,
                               const PipelineDocument& root_document,
                               const nlohmann::json& odt_before, const nlohmann::json& odt_after)
    -> std::optional<EditorParameterTarget> {
  const auto is_film_print = [](const nlohmann::json& odt) {
    return odt.value("method", std::string{}) == "film_print";
  };
  if (is_film_print(odt_before) || !is_film_print(odt_after)) {
    return std::nullopt;
  }
  const auto* grade = CurrentPanelColorGrade(document);
  if (grade == nullptr || !HasImportLookCurve(*grade, root_document)) {
    return std::nullopt;
  }
  std::string ignored;
  return CompleteCurrentPanelParameterTarget(document, "curve", &ignored);
}

namespace {

/// The DRT method of a DRT Model JSON (`odt`), as the Model reads it: `open_drt`, a missing
/// method, and an unknown method read as ALDRT (ALDRT plan, section 2.3).
auto MethodOfOdtJson(const nlohmann::json& odt) -> DrtMethod {
  const auto method = odt.value("method", std::string{});
  if (method == "aces_2_0") return DrtMethod::Aces20;
  if (method == "film_print") return DrtMethod::FilmPrint;
  return DrtMethod::Aldrt;
}

/// The fitted profile curve that the RGB curve follows for @p reference on the DRT @p method, or
/// null when it follows none: no reference, the switch off, an unbound reference, a profile
/// without `ProfileToneCurve`, or Film Print, whose negative and print give the tone.
auto FollowedProfileCurve(const std::optional<DevelopCameraProfileFile>& reference,
                          DrtMethod method) -> std::shared_ptr<const ProfileToneCurveFit> {
  if (!reference.has_value() || !reference->profile_tone || !reference->IsBound() ||
      reference->profile->profile_tone_curve == nullptr || method == DrtMethod::FilmPrint) {
    return nullptr;
  }
  return ProfileToneCurvePoints(reference->profile->profile_tone_curve, method);
}

/// The reference of a Develop Model JSON, bound through DcpProfileLibrary::Shared(); an identity
/// that the library does not hold stays unbound.
auto StoredReference(const nlohmann::json& develop) -> std::optional<DevelopCameraProfileFile> {
  const auto found = develop.find("camera_profile_file");
  if (found == develop.end() || found->is_null()) return std::nullopt;
  return ResolveStoredDcpCameraProfileFile(DevelopCameraProfileFileFromJson(*found));
}

}  // namespace

auto ProfileToneCurveWrites(const PipelineDocument&                        document,
                            const PipelineDocument&                        root_document,
                            const std::optional<DevelopCameraProfileFile>& reference_before,
                            DrtMethod method_before) -> std::vector<EditorEntryResetWrite> {
  const auto* develop = document.Develop();
  const auto* drt     = document.Drt();
  if (develop == nullptr || drt == nullptr) return {};
  const auto method_after = drt->Params().Method();
  const auto before       = FollowedProfileCurve(reference_before, method_before);
  const auto after = FollowedProfileCurve(develop->Params().CameraProfileFile(), method_after);
  if (before == after || (before && after && before->points == after->points)) return {};
  const auto* grade = document.PrimaryGrade();
  if (grade == nullptr) return {};
  const auto* curve =
      dynamic_cast<const CurveModel*>(grade->FindAdjustmentByType(type_ids::Curve()));
  if (curve == nullptr) return {};
  const auto                         current = curve->Points();

  std::vector<EditorEntryResetWrite> writes;
  const auto                         add_curve = [&](std::span<const CurvePoint> points) {
    std::string ignored;
    auto        target = CompleteCurrentPanelParameterTarget(document, "curve", &ignored);
    if (target.has_value()) {
      writes.push_back({std::move(*target), RgbCurvePatch(points)});
    }
  };
  if (after && !before) {
    // Entry: the profile curve and LookTable carry the camera's contrast and color, so the RAW
    // import look stays out of them. The RGB curve takes the profile curve whatever it held.
    const auto add = [&](const char* field, float value) {
      std::string ignored;
      auto        target = CompleteCurrentPanelParameterTarget(document, field, &ignored);
      if (target.has_value()) {
        writes.push_back({std::move(*target), {{field, value}}});
      }
    };
    const auto* contrast =
        dynamic_cast<const ContrastModel*>(grade->FindAdjustmentByType(type_ids::Contrast()));
    if (contrast != nullptr && contrast->Value() == kImportLookContrastBeforeFilmLike) {
      add("contrast", kProfileToneEntryContrast);
    }
    if (HasImportLookSaturation(*grade, root_document, kProfileToneEntrySaturation)) {
      add("saturation", kProfileToneEntrySaturation);
    }
    add_curve(after->points);
    return writes;
  }
  // A change or an exit: only an RGB curve that still has the points of the curve before follows.
  if (!before || current != before->points) return writes;
  if (after) {
    add_curve(after->points);
  } else if (method_after == DrtMethod::FilmPrint) {
    add_curve(IdentityCurvePoints());
  } else if (const auto* look = ImportLookGrade(root_document); look != nullptr) {
    // The RGB curve goes back to the import look of the image.
    if (const auto look_curve = RgbCurveOf(*look)) add_curve(*look_curve);
  }
  return writes;
}

auto EntryResetWrites(const PipelineDocument& document, const PipelineDocument& root_document,
                      std::string_view field_key, const nlohmann::json& before,
                      const nlohmann::json& after) -> std::vector<EditorEntryResetWrite> {
  if (field_key == "odt") {
    std::vector<EditorEntryResetWrite> writes;
    if (auto target = FilmPrintEntrySaturationTarget(document, root_document, before, after)) {
      writes.push_back({std::move(*target), {{"saturation", kFilmPrintEntrySaturation}}});
    }
    if (auto target = FilmPrintEntryCurveTarget(document, root_document, before, after)) {
      writes.push_back({std::move(*target), IdentityRgbCurvePatch()});
    }
    // The RGB curve follows the profile curve of the new method. The Film Print curve rule reads
    // the curve of the import look only, and a followed profile curve is another curve, so the two
    // rules never write the curve together.
    const auto* develop = document.Develop();
    if (develop != nullptr) {
      auto profile = ProfileToneCurveWrites(document, root_document,
                                            develop->Params().CameraProfileFile(),
                                            MethodOfOdtJson(before));
      std::ranges::move(profile, std::back_inserter(writes));
    }
    return writes;
  }
  if (field_key == "camera_profile_file") {
    const auto* drt = document.Drt();
    if (drt == nullptr) return {};
    return ProfileToneCurveWrites(document, root_document, StoredReference(before),
                                  drt->Params().Method());
  }
  return {};
}

auto CanonicalPipelineDocumentJson(const PipelineDocument& document) -> std::string {
  return document.ToJson().dump();
}

auto PipelineDocumentPassesValidation(const PipelineDocument& document, std::string* error)
    -> bool {
  auto       errors   = document.Graph().Validate();
  const auto backbone = document.Graph().ValidateImageBackbone();
  errors.insert(errors.end(), backbone.begin(), backbone.end());
  if (errors.empty()) {
    return true;
  }
  return SetError(error, JoinValidation(errors));
}

auto CompleteCurrentPanelParameterTarget(const PipelineDocument& document, std::string field_key,
                                         std::string* error)
    -> std::optional<EditorParameterTarget> {
  EditorParameterTarget target;
  target.field_key = std::move(field_key);
  if (target.field_key == "crop_rotate" || target.field_key == "geometry_transform") {
    target.owner_kind = EditorParameterOwnerKind::Document;
    return target;
  }
  if (target.field_key == "raw_decode" || target.field_key == "lens_calib" ||
      target.field_key == "color_temp" || target.field_key == "input_profile" ||
      target.field_key == "camera_profile_file") {
    const auto* develop = document.Develop();
    if (develop == nullptr) {
      SetError(error, "Develop node is missing");
      return std::nullopt;
    }
    target.owner_kind = EditorParameterOwnerKind::Develop;
    target.node_id    = develop->Id();
    return target;
  }
  if (target.field_key == "odt" || target.field_key == "diffusion" ||
      target.field_key == "film_format" || FindEditorAldrtField(target.field_key) != nullptr) {
    const auto* drt = document.Drt();
    if (drt == nullptr) {
      SetError(error, "DRT node is missing");
      return std::nullopt;
    }
    target.owner_kind = EditorParameterOwnerKind::DrtPost;
    target.node_id    = drt->Id();
    return target;
  }
  const auto* type = OperatorTypeForCurrentPanelField(target.field_key);
  if (type == nullptr) {
    SetError(error, "Unknown editor adjustment field: " + target.field_key);
    return std::nullopt;
  }
  if (IsDrtPostAdjustmentField(target.field_key)) {
    const auto* drt = document.Drt();
    if (drt == nullptr) {
      SetError(error, "DRT node is missing");
      return std::nullopt;
    }
    const auto* instance = drt->FindAdjustmentIdByType(*type);
    if (instance == nullptr) {
      SetError(error, "DRT/Post adjustment is missing: " + std::string{type->Text()});
      return std::nullopt;
    }
    target.owner_kind             = EditorParameterOwnerKind::DrtPost;
    target.node_id                = drt->Id();
    target.adjustment_instance_id = *instance;
    return target;
  }
  const auto* grade = CurrentPanelColorGrade(document);
  if (grade == nullptr) {
    SetError(error, "Color Grade node is missing");
    return std::nullopt;
  }
  const auto* instance = grade->FindAdjustmentIdByType(*type);
  if (instance == nullptr) {
    SetError(error, "Color Grade adjustment is missing: " + std::string{type->Text()});
    return std::nullopt;
  }
  target.owner_kind             = EditorParameterOwnerKind::ColorGrade;
  target.node_id                = grade->Id();
  target.adjustment_instance_id = *instance;
  return target;
}

}  // namespace alcedo

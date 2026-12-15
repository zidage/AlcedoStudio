//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/editor_parameter_write.hpp"

#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "app/dcp_camera_profile_binding.hpp"
#include "app/editor_adjustment_types.hpp"
#include "app/editor_aldrt_fields.hpp"
#include "app/editor_crop_aspect.hpp"
#include "app/editor_detail_fields.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/image_geometry_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "edit/operators/models/cat02_white_balance_model.hpp"
#include "edit/operators/models/clarity_model.hpp"
#include "edit/operators/models/color_wheel_model.hpp"
#include "edit/operators/models/curve_model.hpp"
#include "edit/operators/models/hls_model.hpp"
#include "edit/operators/models/lmt_model.hpp"
#include "edit/operators/models/scalar_operator_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"

namespace alcedo {
namespace {

auto SetError(std::string* error, std::string message) -> bool {
  if (error != nullptr) {
    *error = std::move(message);
  }
  return false;
}

auto ColorGradeOf(PipelineDocument& document, const NodeId& id, std::string* error)
    -> ColorGradeNodeModel* {
  auto* grade = dynamic_cast<ColorGradeNodeModel*>(document.Graph().FindNode(id));
  if (grade == nullptr) {
    SetError(error, "Color Grade node is missing: " + std::string(id.Value()));
    return nullptr;
  }
  return grade;
}

auto IsDrtPostAdjustmentField(std::string_view field) -> bool {
  return IsEditorPostDetailField(field) || field == "halation" || field == "film_grain";
}

auto DrtPostModel(DrtNodeModel& drt, const AdjustmentInstanceId& id, std::string* error)
    -> IOperatorModel* {
  auto* model = drt.FindAdjustment(id);
  if (model == nullptr) {
    SetError(error, "Adjustment instance is missing: " + std::string(id.Value()));
  }
  return model;
}

template <typename Alternative>
auto RequireWrite(const EditorParameterWrite& write, std::string_view field) -> const Alternative& {
  const auto* value = std::get_if<Alternative>(&write);
  if (value == nullptr) {
    throw std::invalid_argument("Field " + std::string{field} +
                                " received an incompatible write payload");
  }
  return *value;
}

template <typename Model>
void ApplyScalarValue(IOperatorModel& base, std::string_view field, float value) {
  auto* model = dynamic_cast<Model*>(&base);
  if (model == nullptr) {
    throw std::invalid_argument("Adjustment Model type does not match field " + std::string{field});
  }
  model->SetValue(value);
}

/// The Model of @p field in @p base: Clarity or Sharpen of its owner, or an error that names the
/// field. A DRT/Post field never writes a Grade Model, and a Grade field never a DRT/Post Model.
template <typename PostModel, typename GradeModel, typename Update>
void ApplyDetailUpdate(IOperatorModel& base, const EditorDetailField& field, Update update) {
  if (field.scope == EditorDetailScope::Grade) {
    if (auto* grade = dynamic_cast<GradeModel*>(&base); grade != nullptr) {
      grade->ApplyUpdate(std::move(update));
      return;
    }
  } else if (auto* post = dynamic_cast<PostModel*>(&base); post != nullptr) {
    post->ApplyUpdate(std::move(update));
    return;
  }
  throw std::invalid_argument("Adjustment Model type does not match field " +
                              std::string{field.field_key});
}

/**
 * @brief Write one Clarity or Sharpen field to its Model.
 *
 * The write is the update of the adjustment (ClarityUpdate or SharpenUpdate), which can set any of
 * its values, or a scalar, which sets the value that @p field names (the slider of the field). The
 * Model keeps the values that the write does not give.
 */
void ApplyDetailWrite(IOperatorModel& model, const EditorDetailField& field,
                      const EditorParameterWrite& write) {
  const auto* scalar = std::get_if<EditorScalarWrite>(&write);
  if (field.detail == EditorDetailAdjustment::Clarity) {
    ClarityUpdate update;
    if (scalar != nullptr) {
      switch (field.property) {
        case EditorDetailProperty::Amount:
          update.amount = scalar->value;
          break;
        case EditorDetailProperty::Scale:
          update.scale = scalar->value;
          break;
        case EditorDetailProperty::MidtoneEmphasis:
          update.midtone_emphasis = scalar->value;
          break;
        default:
          update.edge_protection = scalar->value;
          break;
      }
    } else {
      update = RequireWrite<ClarityUpdate>(write, field.field_key);
    }
    ApplyDetailUpdate<ClarityModel, GradeClarityModel>(model, field, std::move(update));
    return;
  }
  SharpenUpdate update;
  if (scalar != nullptr) {
    switch (field.property) {
      case EditorDetailProperty::Amount:
        update.amount = scalar->value;
        break;
      case EditorDetailProperty::Radius:
        update.radius = scalar->value;
        break;
      case EditorDetailProperty::Threshold:
        update.threshold = scalar->value;
        break;
      case EditorDetailProperty::Detail:
        update.detail = scalar->value;
        break;
      default:
        update.edge_masking = scalar->value;
        break;
    }
  } else {
    update = RequireWrite<SharpenUpdate>(write, field.field_key);
  }
  ApplyDetailUpdate<SharpenModel, GradeSharpenModel>(model, field, std::move(update));
}

void ApplyColorGradeWrite(IOperatorModel& model, std::string_view field,
                          const EditorParameterWrite& write) {
  if (field == "exposure") {
    ApplyScalarValue<ExposureModel>(model, field, RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "contrast") {
    ApplyScalarValue<ContrastModel>(model, field, RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "white" || field == "whites") {
    ApplyScalarValue<WhiteModel>(model, field, RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "black" || field == "blacks") {
    ApplyScalarValue<BlackModel>(model, field, RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "shadows") {
    ApplyScalarValue<ShadowsModel>(model, field, RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "highlights") {
    ApplyScalarValue<HighlightsModel>(model, field,
                                      RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "saturation") {
    ApplyScalarValue<SaturationModel>(model, field,
                                      RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "vibrance") {
    ApplyScalarValue<VibranceModel>(model, field, RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "curve") {
    auto* typed = dynamic_cast<CurveModel*>(&model);
    if (typed == nullptr) {
      throw std::invalid_argument("Adjustment Model type does not match field curve");
    }
    typed->ApplyUpdate(RequireWrite<EditorCurveWrite>(write, field));
    return;
  }
  if (field == "grade_white_balance") {
    auto* typed = dynamic_cast<Cat02WhiteBalanceModel*>(&model);
    if (typed == nullptr) {
      throw std::invalid_argument(
          "Adjustment Model type does not match field grade_white_balance");
    }
    typed->ApplyUpdate(RequireWrite<Cat02WhiteBalanceUpdate>(write, field));
    return;
  }
  if (field == "hls" || field == "HLS") {
    auto* typed = dynamic_cast<HlsModel*>(&model);
    if (typed == nullptr) {
      throw std::invalid_argument("Adjustment Model type does not match field HLS");
    }
    typed->ApplyUpdate(RequireWrite<HlsUpdate>(write, field));
    return;
  }
  if (field == "color_wheel") {
    auto* typed = dynamic_cast<ColorWheelModel*>(&model);
    if (typed == nullptr) {
      throw std::invalid_argument("Adjustment Model type does not match field color_wheel");
    }
    typed->ApplyUpdate(RequireWrite<ColorWheelUpdate>(write, field));
    return;
  }
  if (field == "lut" || field == "ocio_lmt") {
    auto* typed = dynamic_cast<LmtModel*>(&model);
    if (typed == nullptr) {
      throw std::invalid_argument("Adjustment Model type does not match field lut");
    }
    typed->ApplyUpdate(RequireWrite<EditorLutWrite>(write, field));
    return;
  }
  if (const auto* detail = FindEditorDetailField(field);
      detail != nullptr && detail->scope == EditorDetailScope::Grade) {
    ApplyDetailWrite(model, *detail, write);
    return;
  }
  throw std::invalid_argument("Unsupported Color Grade parameter field: " + std::string{field});
}

void ApplyDrtPostWrite(IOperatorModel& model, std::string_view field,
                       const EditorParameterWrite& write) {
  if (const auto* detail = FindEditorDetailField(field);
      detail != nullptr && detail->scope == EditorDetailScope::Post) {
    ApplyDetailWrite(model, *detail, write);
    return;
  }
  if (field == "halation") {
    ApplyScalarValue<HalationModel>(model, field, RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  if (field == "film_grain") {
    ApplyScalarValue<FilmGrainModel>(model, field,
                                     RequireWrite<EditorScalarWrite>(write, field).value);
    return;
  }
  throw std::invalid_argument("Unsupported DRT/Post parameter field: " + std::string{field});
}

}  // namespace

auto ApplyEditorParameterWrite(PipelineDocument& document, const EditorParameterTarget& target,
                               const EditorParameterWrite& write, std::string* error,
                               Extent2D                      source_extent,
                               std::optional<NormalizedRect> requested_transform_crop) -> bool {
  const auto target_error = DescribeEditorParameterTargetError(target, target.field_key);
  if (!target_error.empty()) {
    return SetError(error, target_error);
  }
  try {
    switch (target.owner_kind) {
      case EditorParameterOwnerKind::ColorGrade: {
        auto* grade = ColorGradeOf(document, target.node_id, error);
        if (grade == nullptr) {
          return false;
        }
        auto* model = grade->FindAdjustment(target.adjustment_instance_id);
        if (model == nullptr) {
          return SetError(error, "Adjustment instance is missing: " +
                                     std::string(target.adjustment_instance_id.Value()));
        }
        ApplyColorGradeWrite(*model, target.field_key, write);
        return true;
      }
      case EditorParameterOwnerKind::Document: {
        auto& geometry = document.Geometry();
        if (target.field_key == "geometry_transform") {
          if (const auto* reset = std::get_if<GeometryResetScope>(&write)) {
            geometry.Reset(*reset, source_extent);
            return true;
          }
        }
        if (const auto* turn = std::get_if<EditorRotateImageWrite>(&write)) {
          geometry.RotateImageQuarterTurn(turn->direction, turn->source);
        } else if (const auto* flip = std::get_if<EditorFlipImageWrite>(&write)) {
          geometry.FlipImage(flip->axis, flip->source);
        } else if (const auto* swap = std::get_if<EditorSwapCropAspectWrite>(&write)) {
          if (auto update = SwapCropAspect(geometry, swap->source,
                                                                   document.FormatVersion())) {
            document.ApplyGeometryUpdate(std::move(*update), swap->source);
          }
        } else if (const auto* lock = std::get_if<EditorSetCropAspectLockWrite>(&write)) {
          if (auto update = SetCropAspectLocked(geometry, lock->source,
                                                                        lock->locked)) {
            document.ApplyGeometryUpdate(std::move(*update), lock->source);
          }
        } else if (const auto* original = std::get_if<EditorResetOriginalCropWrite>(&write)) {
          // The projective owner fits the requested full frame to transformed coverage.
          const auto rotation = geometry.HasManualTransformSettings() ? 0.0f
                                                                       : geometry.RotationDegrees();
          document.ApplyGeometryUpdate(ResetOriginalCrop(rotation, original->source),
                                       original->source);
        } else if (std::holds_alternative<EditorResetCropRotateWrite>(write)) {
          geometry.ResetCropRotate();
        } else {
          const auto& update = RequireWrite<ImageGeometryUpdate>(write, target.field_key);
          if (target.field_key == "crop_rotate") {
            if (update.horizontal || update.vertical || update.aspect || update.scale ||
                update.offset_x || update.offset_y || update.constrain_crop) {
              return SetError(error, "Manual transform fields require geometry_transform");
            }
          } else if (target.field_key == "geometry_transform") {
            if (update.crop_rect || update.rotation_degrees || update.aspect_preset ||
                update.aspect_ratio || update.orientation) {
              return SetError(error, "Crop and straightening fields require crop_rotate");
            }
          } else {
            return SetError(error, "Unsupported document geometry field: " + target.field_key);
          }
          document.ApplyGeometryUpdate(update, source_extent, requested_transform_crop);
        }
        return true;
      }
      case EditorParameterOwnerKind::Develop: {
        auto* develop = document.Develop();
        if (develop == nullptr || develop->Id() != target.node_id) {
          return SetError(error, "Develop node is missing: " + std::string(target.node_id.Value()));
        }
        if (target.field_key == "raw_decode") {
          develop->Params().ApplyRawDecodeUpdate(
              RequireWrite<DevelopRawDecodeUpdate>(write, target.field_key));
        } else if (target.field_key == "color_temp") {
          develop->Params().ApplyColorTemperatureUpdate(
              RequireWrite<DevelopColorTemperatureUpdate>(write, target.field_key));
        } else if (target.field_key == "lens_calib") {
          develop->Params().ApplyLensCalibrationUpdate(
              RequireWrite<DevelopLensCalibrationUpdate>(write, target.field_key));
        } else if (target.field_key == "input_profile") {
          develop->Params().ApplyInputProfileUpdate(
              RequireWrite<DevelopInputProfileUpdate>(write, target.field_key));
        } else if (target.field_key == "camera_profile_file") {
          auto update = RequireWrite<DevelopCameraProfileFileUpdate>(write, target.field_key);
          // A DNG source keeps its own calibration with the DCP tables (plan phase C6).
          AddDcpSourceTables(update, develop->Params().DngProfile());
          develop->Params().ApplyCameraProfileFileUpdate(std::move(update));
        } else {
          return SetError(error, "Unsupported Develop parameter field: " + target.field_key);
        }
        return true;
      }
      case EditorParameterOwnerKind::DrtPost: {
        auto* drt = document.Drt();
        if (drt == nullptr || drt->Id() != target.node_id) {
          return SetError(error, "DRT node is missing: " + std::string(target.node_id.Value()));
        }
        if (IsDrtPostAdjustmentField(target.field_key)) {
          auto* model = DrtPostModel(*drt, target.adjustment_instance_id, error);
          if (model == nullptr) {
            return false;
          }
          ApplyDrtPostWrite(*model, target.field_key, write);
          return true;
        }
        if (target.field_key == "diffusion") {
          drt->Params().ApplyDiffusionStrength(
              RequireWrite<EditorScalarWrite>(write, target.field_key).value);
          return true;
        }
        if (const auto* aldrt = FindEditorAldrtField(target.field_key); aldrt != nullptr) {
          drt->Params().ApplyAldrtValue(
              aldrt->aldrt_field, RequireWrite<EditorScalarWrite>(write, target.field_key).value);
          return true;
        }
        if (target.field_key == "film_format") {
          drt->Params().ApplyFilmFormat(
              RequireWrite<DrtFilmFormatUpdate>(write, target.field_key).format);
          return true;
        }
        if (target.field_key != "odt") {
          return SetError(error, "Unsupported DRT parameter field: " + target.field_key);
        }
        drt->Params().ApplyUpdate(RequireWrite<DrtParameterUpdate>(write, target.field_key));
        return true;
      }
      default:
        return SetError(error, "Editor parameter target owner_kind is not supported");
    }
  } catch (const std::exception& ex) {
    return SetError(error, ex.what());
  }
}

}  // namespace alcedo

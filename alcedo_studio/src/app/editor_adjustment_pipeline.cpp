//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/editor_adjustment_pipeline.hpp"

#include <array>
#include <json.hpp>
#include <optional>
#include <string_view>
#include <utility>

namespace alcedo {
namespace {

// Every accepted field key, including the aliases that panels and older history rows use.
constexpr std::array<std::pair<std::string_view, EditorAdjustmentField>, 54> kFieldKeys = {{
    {"exposure", EditorAdjustmentField::Exposure},
    {"contrast", EditorAdjustmentField::Contrast},
    {"white", EditorAdjustmentField::Whites},
    {"whites", EditorAdjustmentField::Whites},
    {"black", EditorAdjustmentField::Blacks},
    {"blacks", EditorAdjustmentField::Blacks},
    {"shadows", EditorAdjustmentField::Shadows},
    {"highlights", EditorAdjustmentField::Highlights},
    {"curve", EditorAdjustmentField::Curve},
    {"saturation", EditorAdjustmentField::Saturation},
    {"vibrance", EditorAdjustmentField::Vibrance},
    {"grade_white_balance", EditorAdjustmentField::GradeWhiteBalance},
    {"hls", EditorAdjustmentField::Hls},
    {"HLS", EditorAdjustmentField::Hls},
    {"color_wheel", EditorAdjustmentField::ColorWheel},
    {"lut", EditorAdjustmentField::Lut},
    {"ocio_lmt", EditorAdjustmentField::Lut},
    {"clarity", EditorAdjustmentField::Clarity},
    {"sharpen", EditorAdjustmentField::Sharpen},
    {"odt", EditorAdjustmentField::Drt},
    {"film_grain", EditorAdjustmentField::FilmGrain},
    {"halation", EditorAdjustmentField::Halation},
    {"crop_rotate", EditorAdjustmentField::CropRotate},
    {"geometry_transform", EditorAdjustmentField::GeometryTransform},
    {"raw_decode", EditorAdjustmentField::RawDecode},
    {"lens_calib", EditorAdjustmentField::LensCalibration},
    {"color_temp", EditorAdjustmentField::ColorTemperature},
    {"input_profile", EditorAdjustmentField::InputProfile},
    {"camera_profile_file", EditorAdjustmentField::CameraProfileFile},
    {"diffusion", EditorAdjustmentField::Diffusion},
    {"film_format", EditorAdjustmentField::FilmFormat},
    {"aldrt_contrast", EditorAdjustmentField::AldrtContrast},
    {"aldrt_mid_grey", EditorAdjustmentField::AldrtMidGrey},
    {"aldrt_purity", EditorAdjustmentField::AldrtPurity},
    {"aldrt_rolloff", EditorAdjustmentField::AldrtRolloff},
    {"aldrt_coupling", EditorAdjustmentField::AldrtCoupling},
    {"aldrt_hue_flow", EditorAdjustmentField::AldrtHueFlow},
    {"aldrt_gamut_hue_flow", EditorAdjustmentField::AldrtGamutHueFlow},
    {"clarity_scale", EditorAdjustmentField::ClarityScale},
    {"clarity_midtone_emphasis", EditorAdjustmentField::ClarityMidtoneEmphasis},
    {"clarity_edge_protection", EditorAdjustmentField::ClarityEdgeProtection},
    {"sharpen_radius", EditorAdjustmentField::SharpenRadius},
    {"sharpen_threshold", EditorAdjustmentField::SharpenThreshold},
    {"sharpen_detail", EditorAdjustmentField::SharpenDetail},
    {"sharpen_edge_masking", EditorAdjustmentField::SharpenEdgeMasking},
    {"grade_clarity", EditorAdjustmentField::GradeClarity},
    {"grade_clarity_scale", EditorAdjustmentField::GradeClarityScale},
    {"grade_clarity_midtone_emphasis", EditorAdjustmentField::GradeClarityMidtoneEmphasis},
    {"grade_clarity_edge_protection", EditorAdjustmentField::GradeClarityEdgeProtection},
    {"grade_sharpen", EditorAdjustmentField::GradeSharpen},
    {"grade_sharpen_radius", EditorAdjustmentField::GradeSharpenRadius},
    {"grade_sharpen_threshold", EditorAdjustmentField::GradeSharpenThreshold},
    {"grade_sharpen_detail", EditorAdjustmentField::GradeSharpenDetail},
    {"grade_sharpen_edge_masking", EditorAdjustmentField::GradeSharpenEdgeMasking},
}};

void RenameJsonKeyIfAbsent(nlohmann::json& params, const char* from, const char* to) {
  if (params.contains(from) && !params.contains(to)) {
    params[to] = params.at(from);
    params.erase(from);
  }
}

}  // namespace

auto EditorAdjustmentFieldKeys()
    -> std::span<const std::pair<std::string_view, EditorAdjustmentField>> {
  return kFieldKeys;
}

auto ResolveEditorAdjustmentField(const std::string& field_key)
    -> std::optional<EditorAdjustmentField> {
  for (const auto& [key, field] : kFieldKeys) {
    if (key == field_key) {
      return field;
    }
  }
  return std::nullopt;
}

auto EditorAdjustmentDocumentParamsFromWrite(const std::string& field_key, nlohmann::json params)
    -> nlohmann::json {
  if (field_key == "exposure") {
    RenameJsonKeyIfAbsent(params, "exposure", "exposure_ev");
    RenameJsonKeyIfAbsent(params, "value", "exposure_ev");
  }
  if (field_key == "lut") {
    RenameJsonKeyIfAbsent(params, "ocio_lmt", "cube_path");
  }
  return params;
}

}  // namespace alcedo

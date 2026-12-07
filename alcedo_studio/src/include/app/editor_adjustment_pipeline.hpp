//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "app/editor_adjustment_types.hpp"

namespace alcedo {

/// Editor adjustment that a stable QML field key names. Aliases resolve to the same value.
enum class EditorAdjustmentField {
  Exposure,
  Contrast,
  Whites,
  Blacks,
  Shadows,
  Highlights,
  Curve,
  Saturation,
  Vibrance,
  GradeWhiteBalance,
  Hls,
  ColorWheel,
  Lut,
  Clarity,
  Sharpen,
  Drt,
  FilmGrain,
  Halation,
  CropRotate,
  RawDecode,
  LensCalibration,
  ColorTemperature,
  Diffusion,
  /// Raster input profile override (Develop `input.profile_override`).
  InputProfile,
  /// The film format of the DRT node (`film_format`: 16mm, 35mm, or 70mm).
  FilmFormat,
  /// DCP camera profile reference of the Develop node (`camera_profile_file`).
  CameraProfileFile,
  /// The 7 values of ALDRT (`aldrt_contrast` to `aldrt_gamut_hue_flow`): one field each. The
  /// table kAldrtFields of app/editor_aldrt_fields.hpp maps them to AldrtField.
  AldrtContrast,
  AldrtMidGrey,
  AldrtPurity,
  AldrtRolloff,
  AldrtCoupling,
  AldrtHueFlow,
  AldrtGamutHueFlow,
};

/// Every accepted field key with the adjustment it controls, including the aliases that panels
/// and older history rows use.
auto EditorAdjustmentFieldKeys()
    -> std::span<const std::pair<std::string_view, EditorAdjustmentField>>;

/// Resolve a stable QML field key (or one of its aliases) to the adjustment it controls.
auto ResolveEditorAdjustmentField(const std::string& field_key)
    -> std::optional<EditorAdjustmentField>;

/**
 * @brief Map a field write payload onto PipelineDocument Model JSON keys.
 *
 * Panel writes use field keys (`exposure`) or a scalar `value`. Document Models
 * use `exposure_ev` / `cube_path`. Unknown keys are left unchanged.
 */
auto EditorAdjustmentDocumentParamsFromWrite(const std::string& field_key, nlohmann::json params)
    -> nlohmann::json;

}  // namespace alcedo

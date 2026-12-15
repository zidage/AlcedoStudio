//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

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
  GeometryTransform,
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
  /// The other values of the DRT/Post Clarity and Sharpen, and the Clarity and Sharpen of a Color
  /// Grade (`clarity_scale` to `grade_sharpen_edge_masking`): one field each. The table
  /// kEditorDetailFields of app/editor_detail_fields.hpp maps them to their Model values.
  ClarityScale,
  ClarityMidtoneEmphasis,
  ClarityEdgeProtection,
  SharpenRadius,
  SharpenThreshold,
  SharpenDetail,
  SharpenEdgeMasking,
  GradeClarity,
  GradeClarityScale,
  GradeClarityMidtoneEmphasis,
  GradeClarityEdgeProtection,
  GradeSharpen,
  GradeSharpenRadius,
  GradeSharpenThreshold,
  GradeSharpenDetail,
  GradeSharpenEdgeMasking,
};

}  // namespace alcedo

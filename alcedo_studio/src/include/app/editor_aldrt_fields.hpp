//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <array>
#include <string_view>

#include "app/editor_adjustment_pipeline.hpp"
#include "edit/graph/aldrt_params.hpp"

// The 7 editor fields of ALDRT, one for each value of AldrtParams (aldrt_display_transform_plan.md,
// sections 2.2 and 2.5). Each field is its own adjustment item with its own history row. The table
// below is the single source of their field keys, adjustments, labels, and slider steps for the
// catalog, the parse, the apply, the read-back, the panel projection, the transfer, and the history
// labels. The JSON key, the default, and the range of each value are those of kAldrtFieldSpecs.

namespace alcedo {

/// One ALDRT editor field.
struct EditorAldrtField {
  /// Editor field key, for example `aldrt_contrast`.
  std::string_view      field_key;
  EditorAdjustmentField adjustment;
  AldrtField            aldrt_field;
  /// English label of the slider and of the history row.
  std::string_view      label;
  /// Slider step and the decimal places that the panel shows.
  double                step;
  int                   decimals;
};

/// The 7 ALDRT editor fields in the order of @ref AldrtField and of the panel section "ALDRT".
inline constexpr std::array<EditorAldrtField, 7> kAldrtFields = {{
    {"aldrt_contrast", EditorAdjustmentField::AldrtContrast, AldrtField::Contrast, "Contrast", 0.01,
     2},
    {"aldrt_mid_grey", EditorAdjustmentField::AldrtMidGrey, AldrtField::MidGrey, "Mid Grey", 0.001,
     3},
    {"aldrt_purity", EditorAdjustmentField::AldrtPurity, AldrtField::Purity, "Purity", 0.01, 2},
    {"aldrt_rolloff", EditorAdjustmentField::AldrtRolloff, AldrtField::Rolloff,
     "Highlight Roll-off", 0.01, 2},
    {"aldrt_coupling", EditorAdjustmentField::AldrtCoupling, AldrtField::Coupling, "Dye Coupling",
     0.01, 2},
    {"aldrt_hue_flow", EditorAdjustmentField::AldrtHueFlow, AldrtField::HueFlow, "Hue Flow", 0.01,
     2},
    {"aldrt_gamut_hue_flow", EditorAdjustmentField::AldrtGamutHueFlow, AldrtField::GamutHueFlow,
     "Gamut Hue Flow", 0.01, 2},
}};

/// The ALDRT field of the editor field key @p field_key, or nullptr for another key.
[[nodiscard]] constexpr auto                     FindEditorAldrtField(std::string_view field_key)
    -> const EditorAldrtField* {
  for (const auto& field : kAldrtFields) {
    if (field.field_key == field_key) {
      return &field;
    }
  }
  return nullptr;
}

/// The ALDRT field of @p adjustment, or nullptr for another adjustment.
[[nodiscard]] constexpr auto FindEditorAldrtField(EditorAdjustmentField adjustment)
    -> const EditorAldrtField* {
  for (const auto& field : kAldrtFields) {
    if (field.adjustment == adjustment) {
      return &field;
    }
  }
  return nullptr;
}

/// The key of the value of @p field in its Model JSON: the key of `params.aldrt`, for example
/// `mid_grey_out`. The read-back and the history value of the field are `{<key>: <value>}`.
[[nodiscard]] inline auto EditorAldrtModelKey(const EditorAldrtField& field) -> std::string_view {
  return AldrtFieldSpecOf(field.aldrt_field).key;
}

}  // namespace alcedo

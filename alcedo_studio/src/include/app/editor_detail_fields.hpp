//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "app/editor_adjustment_field.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/clarity_model.hpp"
#include "edit/operators/models/sharpen_model.hpp"

// The editor fields of Clarity and Sharpen (node_detail_and_inspection_plan.md, section 5): one
// scalar field for each value of the two Models, for the DRT/Post finish and for each Color Grade.
// Each field is its own adjustment item with its own history row, like the ALDRT values. The table
// below is the single source of their field keys, owners, Model keys, ranges, and labels for the
// catalog, the parse, the apply, the read-back, the panel projection, and the history labels.
//
// `clarity` and `sharpen` are the amounts of the DRT/Post finish that the editor had before the
// other values; their keys stay. A write of any field may give any value of its adjustment, so a
// partial write keeps the values that it does not name.

namespace alcedo {

/// The adjustment that an editor detail field controls.
enum class EditorDetailAdjustment : std::uint8_t { Clarity, Sharpen };

/// The owner of an editor detail field.
enum class EditorDetailScope : std::uint8_t {
  /// The DRT/Post finish of the document: one for the whole image.
  Post,
  /// The selected Color Grade: one for each grade, applied under its mask and mix.
  Grade,
};

/// One value of a Clarity or a Sharpen Model.
enum class EditorDetailProperty : std::uint8_t {
  Amount,
  Radius,
  Threshold,
  Detail,
  EdgeMasking,
  Scale,
  MidtoneEmphasis,
  EdgeProtection,
};

/// Model key, range, default, slider step, and history label of one value. The UI value is the
/// Model value (no unit conversion).
struct EditorDetailPropertySpec {
  /// Key of the value in the Model JSON, for example `radius`. The Clarity amount is `clarity`.
  std::string_view model_key;
  /// English label of the history row.
  std::string_view label;
  double           minimum       = 0.0;
  double           maximum       = 0.0;
  double           default_value = 0.0;
  double           step          = 1.0;
  int              decimals      = 0;
};

/// One editor detail field.
struct EditorDetailField {
  /// Editor field key, for example `grade_sharpen_radius`.
  std::string_view       field_key;
  EditorAdjustmentField  adjustment;
  EditorDetailScope      scope;
  EditorDetailAdjustment detail;
  EditorDetailProperty   property;
};

/// The values of Clarity in panel order.
inline constexpr std::array<EditorDetailProperty, 4> kClarityDetailProperties = {
    EditorDetailProperty::Amount, EditorDetailProperty::Scale,
    EditorDetailProperty::MidtoneEmphasis, EditorDetailProperty::EdgeProtection};

/// The values of Sharpen in panel order.
inline constexpr std::array<EditorDetailProperty, 5> kSharpenDetailProperties = {
    EditorDetailProperty::Amount, EditorDetailProperty::Radius, EditorDetailProperty::Threshold,
    EditorDetailProperty::Detail, EditorDetailProperty::EdgeMasking};

/**
 * @brief Model key, range, default, step, and label of @p property of @p detail.
 *
 * The ranges are those that the Models clamp to (sharpen_model.hpp, clarity_model.hpp). Only the
 * Sharpen amount depends on the owner: 0 to 100 for the DRT/Post finish, -100 to 100 for a Color
 * Grade. A property that @p detail does not have gives an empty model key.
 */
[[nodiscard]] constexpr auto EditorDetailPropertySpecOf(EditorDetailAdjustment detail,
                                                        EditorDetailScope      scope,
                                                        EditorDetailProperty   property)
    -> EditorDetailPropertySpec {
  if (detail == EditorDetailAdjustment::Clarity) {
    switch (property) {
      case EditorDetailProperty::Amount:
        return {"clarity", "Clarity", -100.0, 100.0, 0.0, 1.0, 0};
      case EditorDetailProperty::Scale:
        return {kClarityScaleKey,
                "Clarity Scale",
                kClarityMinScale,
                kClarityMaxScale,
                kClarityDefaultScale,
                1.0,
                0};
      case EditorDetailProperty::MidtoneEmphasis:
        return {"midtone_emphasis",
                "Clarity Midtone Emphasis",
                0.0,
                100.0,
                kClarityDefaultMidtoneEmphasis,
                1.0,
                0};
      case EditorDetailProperty::EdgeProtection:
        return {kClarityEdgeProtectionKey,
                "Clarity Edge Protection",
                0.0,
                100.0,
                kClarityDefaultEdgeProtection,
                1.0,
                0};
      default:
        return {};
    }
  }
  switch (property) {
    case EditorDetailProperty::Amount:
      return {"amount",
              "Sharpen",
              scope == EditorDetailScope::Grade ? GradeSharpenTraits::kMinAmount
                                                : PostSharpenTraits::kMinAmount,
              kSharpenMaxAmount,
              0.0,
              1.0,
              0};
    case EditorDetailProperty::Radius:
      // 0.1 as a double: the float limit 0.1f is slightly above it, and the catalog compares in
      // doubles. The parse compares in floats, where both are 0.1f.
      return {"radius", "Sharpen Radius", 0.1, kSharpenMaxRadius, kSharpenDefaultRadius, 0.1, 1};
    case EditorDetailProperty::Threshold:
      return {"threshold", "Sharpen Threshold", 0.0, kSharpenMaxThreshold, 0.0, 0.01, 2};
    case EditorDetailProperty::Detail:
      return {"detail", "Sharpen Detail", 0.0, 100.0, kSharpenDefaultDetail, 1.0, 0};
    case EditorDetailProperty::EdgeMasking:
      return {
          "edge_masking", "Sharpen Edge Masking", 0.0, 100.0, kSharpenDefaultEdgeMasking, 1.0, 0};
    default:
      return {};
  }
}

/// The 18 editor detail fields: the DRT/Post finish, then the Color Grade, each Clarity then
/// Sharpen (the order of the Detail stage of a grade).
inline constexpr std::array<EditorDetailField, 18> kEditorDetailFields = {{
    {"clarity", EditorAdjustmentField::Clarity, EditorDetailScope::Post,
     EditorDetailAdjustment::Clarity, EditorDetailProperty::Amount},
    {"clarity_scale", EditorAdjustmentField::ClarityScale, EditorDetailScope::Post,
     EditorDetailAdjustment::Clarity, EditorDetailProperty::Scale},
    {"clarity_midtone_emphasis", EditorAdjustmentField::ClarityMidtoneEmphasis,
     EditorDetailScope::Post, EditorDetailAdjustment::Clarity,
     EditorDetailProperty::MidtoneEmphasis},
    {"clarity_edge_protection", EditorAdjustmentField::ClarityEdgeProtection,
     EditorDetailScope::Post, EditorDetailAdjustment::Clarity,
     EditorDetailProperty::EdgeProtection},
    {"sharpen", EditorAdjustmentField::Sharpen, EditorDetailScope::Post,
     EditorDetailAdjustment::Sharpen, EditorDetailProperty::Amount},
    {"sharpen_radius", EditorAdjustmentField::SharpenRadius, EditorDetailScope::Post,
     EditorDetailAdjustment::Sharpen, EditorDetailProperty::Radius},
    {"sharpen_threshold", EditorAdjustmentField::SharpenThreshold, EditorDetailScope::Post,
     EditorDetailAdjustment::Sharpen, EditorDetailProperty::Threshold},
    {"sharpen_detail", EditorAdjustmentField::SharpenDetail, EditorDetailScope::Post,
     EditorDetailAdjustment::Sharpen, EditorDetailProperty::Detail},
    {"sharpen_edge_masking", EditorAdjustmentField::SharpenEdgeMasking, EditorDetailScope::Post,
     EditorDetailAdjustment::Sharpen, EditorDetailProperty::EdgeMasking},
    {"grade_clarity", EditorAdjustmentField::GradeClarity, EditorDetailScope::Grade,
     EditorDetailAdjustment::Clarity, EditorDetailProperty::Amount},
    {"grade_clarity_scale", EditorAdjustmentField::GradeClarityScale, EditorDetailScope::Grade,
     EditorDetailAdjustment::Clarity, EditorDetailProperty::Scale},
    {"grade_clarity_midtone_emphasis", EditorAdjustmentField::GradeClarityMidtoneEmphasis,
     EditorDetailScope::Grade, EditorDetailAdjustment::Clarity,
     EditorDetailProperty::MidtoneEmphasis},
    {"grade_clarity_edge_protection", EditorAdjustmentField::GradeClarityEdgeProtection,
     EditorDetailScope::Grade, EditorDetailAdjustment::Clarity,
     EditorDetailProperty::EdgeProtection},
    {"grade_sharpen", EditorAdjustmentField::GradeSharpen, EditorDetailScope::Grade,
     EditorDetailAdjustment::Sharpen, EditorDetailProperty::Amount},
    {"grade_sharpen_radius", EditorAdjustmentField::GradeSharpenRadius, EditorDetailScope::Grade,
     EditorDetailAdjustment::Sharpen, EditorDetailProperty::Radius},
    {"grade_sharpen_threshold", EditorAdjustmentField::GradeSharpenThreshold,
     EditorDetailScope::Grade, EditorDetailAdjustment::Sharpen, EditorDetailProperty::Threshold},
    {"grade_sharpen_detail", EditorAdjustmentField::GradeSharpenDetail, EditorDetailScope::Grade,
     EditorDetailAdjustment::Sharpen, EditorDetailProperty::Detail},
    {"grade_sharpen_edge_masking", EditorAdjustmentField::GradeSharpenEdgeMasking,
     EditorDetailScope::Grade, EditorDetailAdjustment::Sharpen, EditorDetailProperty::EdgeMasking},
}};

/// The detail field of the editor field key @p field_key, or nullptr for another key.
[[nodiscard]] constexpr auto                       FindEditorDetailField(std::string_view field_key)
    -> const EditorDetailField* {
  for (const auto& field : kEditorDetailFields) {
    if (field.field_key == field_key) {
      return &field;
    }
  }
  return nullptr;
}

/// The detail field of @p adjustment, or nullptr for another adjustment.
[[nodiscard]] constexpr auto FindEditorDetailField(EditorAdjustmentField adjustment)
    -> const EditorDetailField* {
  for (const auto& field : kEditorDetailFields) {
    if (field.adjustment == adjustment) {
      return &field;
    }
  }
  return nullptr;
}

/// Model key, range, default, step, and label of the value that @p field controls.
[[nodiscard]] constexpr auto EditorDetailPropertySpecOf(const EditorDetailField& field)
    -> EditorDetailPropertySpec {
  return EditorDetailPropertySpecOf(field.detail, field.scope, field.property);
}

/// True when @p field_key is a detail field of the DRT/Post finish.
[[nodiscard]] constexpr auto IsEditorPostDetailField(std::string_view field_key) -> bool {
  const auto* field = FindEditorDetailField(field_key);
  return field != nullptr && field->scope == EditorDetailScope::Post;
}

/// True when @p field_key is a detail field of a Color Grade.
[[nodiscard]] constexpr auto IsEditorGradeDetailField(std::string_view field_key) -> bool {
  const auto* field = FindEditorDetailField(field_key);
  return field != nullptr && field->scope == EditorDetailScope::Grade;
}

/// The value of @p property in a Clarity payload; the amount for a property that Clarity lacks.
[[nodiscard]] constexpr auto EditorDetailValueOf(const ClarityPayload& payload,
                                                 EditorDetailProperty  property) -> float {
  switch (property) {
    case EditorDetailProperty::Scale:
      return payload.scale;
    case EditorDetailProperty::MidtoneEmphasis:
      return payload.midtone_emphasis;
    case EditorDetailProperty::EdgeProtection:
      return payload.edge_protection;
    default:
      return payload.amount;
  }
}

/// The value of @p property in a Sharpen payload; the amount for a property that Sharpen lacks.
[[nodiscard]] constexpr auto EditorDetailValueOf(const SharpenPayload& payload,
                                                 EditorDetailProperty  property) -> float {
  switch (property) {
    case EditorDetailProperty::Radius:
      return payload.radius;
    case EditorDetailProperty::Threshold:
      return payload.threshold;
    case EditorDetailProperty::Detail:
      return payload.detail;
    case EditorDetailProperty::EdgeMasking:
      return payload.edge_masking;
    default:
      return payload.amount;
  }
}

/// The operator type of the Model that @p field writes: Clarity or Sharpen of the DRT/Post finish,
/// or Grade Clarity or Grade Sharpen of a Color Grade.
[[nodiscard]] inline auto EditorDetailOperatorType(const EditorDetailField& field)
    -> const OperatorTypeId& {
  if (field.detail == EditorDetailAdjustment::Clarity) {
    return field.scope == EditorDetailScope::Grade ? type_ids::GradeClarity() : type_ids::Clarity();
  }
  return field.scope == EditorDetailScope::Grade ? type_ids::GradeSharpen() : type_ids::Sharpen();
}

}  // namespace alcedo

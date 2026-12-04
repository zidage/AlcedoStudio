//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <array>
#include <string>
#include <string_view>

#include "json.hpp"

// The 7 values of ALDRT, the Alcedo display transform, and their stored form: the object
// `params.aldrt` of the DRT node (aldrt_display_transform_plan.md, section 2.2). `DrtParamsModel`
// owns the values; this module holds the value object, the single table of keys, defaults, and
// ranges, and the JSON codec.

namespace alcedo {

/**
 * @brief The 7 values of ALDRT.
 *
 * The member defaults are the values of a new DRT: those of the ALDRT lab at the revision of
 * aldrt_constants.hpp, except the roll-off, 1.28 in place of 1.90, so that the highlights keep
 * their purity longer (review of 2026-12-03). A stored document reads a missing key as its stored
 * default (@ref AldrtFieldSpec::stored_default), which does not change: history stores the value
 * before each edit in full, and the replay compares it with the value that the root reads.
 */
struct AldrtParams {
  float contrast       = 1.20f;
  float mid_grey_out   = 0.100f;
  float purity         = 1.28f;
  float rolloff        = 1.28f;
  float coupling       = 1.00f;
  float hue_flow       = 0.80f;
  float hue_flow_gamut = 0.70f;

  [[nodiscard]] auto operator==(const AldrtParams&) const -> bool = default;
};

/// One value of @ref AldrtParams.
enum class AldrtField : int {
  Contrast     = 0,
  MidGrey      = 1,
  Purity       = 2,
  Rolloff      = 3,
  Coupling     = 4,
  HueFlow      = 5,
  GamutHueFlow = 6,
};

/// The JSON key, the defaults, and the range of one ALDRT value.
struct AldrtFieldSpec {
  AldrtField       field;
  std::string_view key;
  /// The value of a new DRT and of a reset: the member default of @ref AldrtParams.
  float            default_value;
  /// The value of a missing key in stored JSON. Part of the stored format: it never changes, and
  /// @ref AldrtParamsToJson writes each value that differs from it.
  float            stored_default;
  float            minimum;
  float            maximum;
};

/// The 7 ALDRT values in the order of @ref AldrtField (plan section 2.2). The single source of the
/// keys, the defaults, and the ranges.
inline constexpr std::array<AldrtFieldSpec, 7> kAldrtFieldSpecs = {{
    {AldrtField::Contrast, "contrast", 1.20f, 1.20f, 0.80f, 1.80f},
    {AldrtField::MidGrey, "mid_grey_out", 0.100f, 0.100f, 0.060f, 0.180f},
    {AldrtField::Purity, "purity", 1.28f, 1.28f, 0.50f, 2.00f},
    // A new DRT has roll-off 1.28 since 2026-12-03; documents stored before have 1.90 as a missing
    // key, and their history starts each roll-off edit at 1.90.
    {AldrtField::Rolloff, "rolloff", 1.28f, 1.90f, 0.50f, 3.00f},
    // Below 0.80 the luminance of a pale colour falls with the exposure near the peak (with
    // roll-off 0.5 below 0.80, alone below 0.55): range proof of phase AL1.
    {AldrtField::Coupling, "coupling", 1.00f, 1.00f, 0.80f, 1.00f},
    {AldrtField::HueFlow, "hue_flow", 0.80f, 0.80f, 0.00f, 2.00f},
    {AldrtField::GamutHueFlow, "hue_flow_gamut", 0.70f, 0.70f, 0.00f, 2.00f},
}};

/// The values of stored JSON with no ALDRT key: each @ref AldrtFieldSpec::stored_default.
[[nodiscard]] auto AldrtStoredDefaults() -> AldrtParams;

/// The spec of @p field. @throws std::invalid_argument for a value outside the enum.
[[nodiscard]] auto AldrtFieldSpecOf(AldrtField field) -> const AldrtFieldSpec&;

/// The value of @p field in @p params. @throws std::invalid_argument for a value outside the enum.
[[nodiscard]] auto AldrtFieldValue(const AldrtParams& params, AldrtField field) -> float;

/**
 * @brief The range check of @ref SetAldrtFieldValue without a change: the parse of an editor
 *        write rejects a value before any model changes.
 * @throws std::invalid_argument `aldrt.<key> is <value>, outside [<min>, <max>]` for a non-finite
 *         value or a value outside the range, or for a field outside the enum.
 */
void               CheckAldrtFieldValue(AldrtField field, double value);

/**
 * @brief Set @p field of @p params to @p value after the range check.
 * @return Whether the stored value changed. An equal value changes nothing.
 * @throws std::invalid_argument `aldrt.<key> is <value>, outside [<min>, <max>]` for a non-finite
 *         value or a value outside the range, or for a field outside the enum. @p params does not
 *         change.
 */
auto SetAldrtFieldValue(AldrtParams& params, AldrtField field, float value) -> bool;

/**
 * @brief The ALDRT values of the DRT params JSON @p drt_params: its object `aldrt`. A missing
 *        object or key reads as its stored default (@ref AldrtStoredDefaults).
 * @throws std::runtime_error `DRT params: ...` that names the key for an object that is not an
 *         object, an unknown key, a value that is not a number, and a value outside its range
 *         (with the value and the range). The range check is in single precision, so a value
 *         written from a float range end reads back.
 */
[[nodiscard]] auto ReadAldrtParams(const nlohmann::json& drt_params) -> AldrtParams;

/// The object `aldrt`: each value that differs from its stored default. Empty when each is its
/// stored default.
[[nodiscard]] auto AldrtParamsToJson(const AldrtParams& params) -> nlohmann::json;

}  // namespace alcedo

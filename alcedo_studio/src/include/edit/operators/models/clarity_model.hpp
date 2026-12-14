//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/operator_model_base.hpp"

namespace alcedo {

/// Default of @ref ClarityPayload::scale: the band from 1/64 to 1/8 of the long edge (#1530).
inline constexpr float kClarityDefaultScale           = 50.0f;
/// Range of @ref ClarityPayload::scale: 25 is one octave of the band.
inline constexpr float kClarityMinScale               = 0.0f;
inline constexpr float kClarityMaxScale               = 100.0f;
/// Default of @ref ClarityPayload::midtone_emphasis: the full weight bell around middle gray.
inline constexpr float kClarityDefaultMidtoneEmphasis = 100.0f;
/// Default of @ref ClarityPayload::edge_protection.
inline constexpr float kClarityDefaultEdgeProtection  = 60.0f;

/// The JSON keys of Scale and Edge Protection (#1530). The Clarity of #1493 and #1522 (released in
/// v0.3.8-hotfix) wrote `scale` in source pixels and `edge_protection` as the width of a local
/// Laplacian remap. Those keys do not carry over: a load reads them as the defaults.
inline constexpr std::string_view kClarityScaleKey                = "band_scale";
inline constexpr std::string_view kClarityEdgeProtectionKey       = "edge_limit";
inline constexpr std::string_view kClarityLegacyScaleKey          = "scale";
inline constexpr std::string_view kClarityLegacyEdgeProtectionKey = "edge_protection";

struct ClarityPayload {
  /// -100 to 100: the signed gain of the light-and-shadow band. Negative values soften it.
  float                         amount           = 0.0f;
  /// 0 to 100: the size of the light-and-shadow structure that the band holds, relative to the
  /// long edge of the frame; 25 is one octave (#1530).
  float                         scale            = kClarityDefaultScale;
  /// 0 to 100: how much the change concentrates around middle gray (#1493).
  float                         midtone_emphasis = kClarityDefaultMidtoneEmphasis;
  /// 0 to 100: how low the bound of the change at strong boundaries is (#1530).
  float                         edge_protection  = kClarityDefaultEdgeProtection;
  /// The loaded JSON of a record with a legacy key, written back unchanged until a value changes,
  /// so the root id and the history of a project saved by v0.3.8-hotfix stay the same.
  std::optional<nlohmann::json> legacy_json;
};

/// Whether @p json has a key of the Clarity of v0.3.8-hotfix that this Clarity reads as default.
[[nodiscard]] auto IsLegacyClarityJson(const nlohmann::json& json) -> bool;

/**
 * @brief The values of the Clarity JSON @p json: a key that it omits, or a legacy key, reads as
 *        the default; the values are clamped to their ranges. `legacy_json` stays empty.
 */
[[nodiscard]] auto ClarityValuesFromJson(const nlohmann::json& json) -> ClarityPayload;

/// The four values of @p payload under their keys, defaults included: the form in which two
/// Clarity records compare (an undo of a legacy key compares equal and changes nothing).
[[nodiscard]] auto ClarityValuesJson(const ClarityPayload& payload) -> nlohmann::json;

enum class ClarityDirty : std::uint32_t {
  None            = 0,
  Amount          = 1U << 0,
  Scale           = 1U << 1,
  MidtoneEmphasis = 1U << 2,
  EdgeProtection  = 1U << 3,
  All             = Amount | Scale | MidtoneEmphasis | EdgeProtection,
};

/// Focused Clarity update. Omitted fields retain current values.
struct ClarityUpdate {
  std::optional<float> amount;
  std::optional<float> scale;
  std::optional<float> midtone_emphasis;
  std::optional<float> edge_protection;
};

/// The Clarity of the DRT/Post finish.
struct PostClarityTraits {
  static auto TypeId() -> const OperatorTypeId& { return type_ids::Clarity(); }
  static constexpr std::string_view kInstanceSuffix = "clarity";
};

/// The Clarity of one Color Grade (#1493).
struct GradeClarityTraits {
  static auto TypeId() -> const OperatorTypeId& { return type_ids::GradeClarity(); }
  static constexpr std::string_view kInstanceSuffix = "grade_clarity";
};

/**
 * @brief Clarity parameters. Amount 0 is identity.
 *
 * The DRT/Post finish (@ref ClarityModel) and each Color Grade (@ref GradeClarityModel) share
 * these fields and the kernel; only the type differs. Amount is clamped to -100 to 100, scale,
 * midtone emphasis, and edge protection to 0 to 100.
 *
 * The JSON holds the amount under `clarity` always, and `band_scale`, `midtone_emphasis`, and
 * `edge_limit` only when they differ from their defaults, so a Clarity record written before
 * #1493 keeps its bytes (the root id hashes them and history replay compares them).
 *
 * A record of v0.3.8-hotfix with `scale` or `edge_protection` (IsLegacyClarityJson) loads with
 * those values at their defaults and the other values as written. The Model writes that record
 * back unchanged until a value changes, and it is not default while it holds the record, so a
 * Color Grade keeps it on save.
 */
template <class Traits>
class BasicClarityModel final
    : public OperatorModelBase<BasicClarityModel<Traits>, ClarityPayload, ClarityDirty> {
 public:
  static auto                       TypeId() -> const OperatorTypeId& { return Traits::TypeId(); }
  static constexpr std::string_view kInstanceSuffix = Traits::kInstanceSuffix;
  static constexpr std::string_view kJsonKey        = "clarity";

  [[nodiscard]] auto                IsDefault() const -> bool override;

  /// Apply validated Clarity fields atomically and avoid dirtying equal values.
  void                              ApplyUpdate(ClarityUpdate update);

  /// The amount: the single value of the editor field `clarity`.
  void                              SetValue(float amount);
  void                              SetScale(float scale);
  void                              SetMidtoneEmphasis(float midtone_emphasis);
  void                              SetEdgeProtection(float edge_protection);

  /// The amount.
  [[nodiscard]] auto                Value() const -> float;
  [[nodiscard]] auto                Scale() const -> float;
  [[nodiscard]] auto                MidtoneEmphasis() const -> float;
  [[nodiscard]] auto                EdgeProtection() const -> float;

  [[nodiscard]] auto                ToJson() const -> nlohmann::json override;
  void                              LoadJson(const nlohmann::json& json) override;
};

extern template class BasicClarityModel<PostClarityTraits>;
extern template class BasicClarityModel<GradeClarityTraits>;

using ClarityModel      = BasicClarityModel<PostClarityTraits>;
using GradeClarityModel = BasicClarityModel<GradeClarityTraits>;

/**
 * @brief Read the fields of a DRT/Post or Color Grade Clarity Model under its lock.
 * @return nullopt when @p model is neither.
 */
[[nodiscard]] auto ReadClarityPayload(const IOperatorModel& model) -> std::optional<ClarityPayload>;

}  // namespace alcedo

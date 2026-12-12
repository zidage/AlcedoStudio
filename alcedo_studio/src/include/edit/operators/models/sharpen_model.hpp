//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/operator_model_base.hpp"

namespace alcedo {

/// Upper limit of @ref SharpenPayload::amount for both owners.
inline constexpr float kSharpenMaxAmount          = 100.0f;
/// Range and default of @ref SharpenPayload::radius in source pixels.
inline constexpr float kSharpenMinRadius          = 0.1f;
inline constexpr float kSharpenMaxRadius          = 64.0f;
inline constexpr float kSharpenDefaultRadius      = 3.0f;
/// Upper limit of @ref SharpenPayload::threshold (the lower limit is 0).
inline constexpr float kSharpenMaxThreshold       = 1.0f;
/// Default of @ref SharpenPayload::detail: equal weight for both detail bands.
inline constexpr float kSharpenDefaultDetail      = 50.0f;
/// Default of @ref SharpenPayload::edge_masking: no edge masking.
inline constexpr float kSharpenDefaultEdgeMasking = 0.0f;

struct SharpenPayload {
  float amount       = 0.0f;
  float radius       = kSharpenDefaultRadius;
  float threshold    = 0.0f;
  /// 0 to 100: the weight of the finer detail band against the coarser band (#1492).
  float detail       = kSharpenDefaultDetail;
  /// 0 to 100: how much the change is confined to coherent edges (#1492).
  float edge_masking = kSharpenDefaultEdgeMasking;
};

enum class SharpenDirty : std::uint32_t {
  None        = 0,
  Amount      = 1U << 0,
  Radius      = 1U << 1,
  Threshold   = 1U << 2,
  Detail      = 1U << 3,
  EdgeMasking = 1U << 4,
  All         = Amount | Radius | Threshold | Detail | EdgeMasking,
};

/**
 * @brief Focused Sharpen update. Omitted fields retain current values.
 */
struct SharpenUpdate {
  std::optional<float> amount;
  std::optional<float> radius;
  std::optional<float> threshold;
  std::optional<float> detail;
  std::optional<float> edge_masking;
};

/// The Sharpen of the DRT/Post finish: amount 0 to 100.
struct PostSharpenTraits {
  static auto TypeId() -> const OperatorTypeId& { return type_ids::Sharpen(); }
  static constexpr std::string_view kInstanceSuffix = "sharpen";
  static constexpr float            kMinAmount      = 0.0f;
};

/// The Sharpen of one Color Grade (#1492): amount -100 to 100. A negative amount removes detail.
struct GradeSharpenTraits {
  static auto TypeId() -> const OperatorTypeId& { return type_ids::GradeSharpen(); }
  static constexpr std::string_view kInstanceSuffix = "grade_sharpen";
  static constexpr float            kMinAmount      = -100.0f;
};

/**
 * @brief Sharpen parameters. Amount 0 is identity; radius defaults to 3 source pixels.
 *
 * The DRT/Post finish (@ref SharpenModel) and each Color Grade (@ref GradeSharpenModel) share
 * these fields and the kernel; only the type and the amount range differ. Amount is clamped to
 * Traits::kMinAmount to 100, radius to 0.1 to 64, threshold to 0 to 1, detail and edge masking to
 * 0 to 100.
 *
 * The JSON holds amount, radius, and threshold always, and detail and edge_masking only when they
 * differ from their defaults, so a record written before #1492 keeps its bytes.
 */
template <class Traits>
class BasicSharpenModel final
    : public OperatorModelBase<BasicSharpenModel<Traits>, SharpenPayload, SharpenDirty> {
 public:
  static auto                       TypeId() -> const OperatorTypeId& { return Traits::TypeId(); }
  static constexpr std::string_view kInstanceSuffix = Traits::kInstanceSuffix;
  static constexpr float            kMinAmount      = Traits::kMinAmount;

  [[nodiscard]] auto                IsDefault() const -> bool override;

  /**
   * @brief Apply validated sharpen fields atomically and avoid dirtying equal values.
   */
  void                              ApplyUpdate(SharpenUpdate update);

  void                              SetAmount(float amount);
  void                              SetRadius(float radius);
  void                              SetThreshold(float threshold);
  void                              SetDetail(float detail);
  void                              SetEdgeMasking(float edge_masking);

  [[nodiscard]] auto                Amount() const -> float;
  [[nodiscard]] auto                Radius() const -> float;
  [[nodiscard]] auto                Threshold() const -> float;
  [[nodiscard]] auto                Detail() const -> float;
  [[nodiscard]] auto                EdgeMasking() const -> float;

  [[nodiscard]] auto                ToJson() const -> nlohmann::json override;
  void                              LoadJson(const nlohmann::json& json) override;
};

extern template class BasicSharpenModel<PostSharpenTraits>;
extern template class BasicSharpenModel<GradeSharpenTraits>;

using SharpenModel      = BasicSharpenModel<PostSharpenTraits>;
using GradeSharpenModel = BasicSharpenModel<GradeSharpenTraits>;

/**
 * @brief Read the fields of a DRT/Post or Color Grade Sharpen Model under its lock.
 * @return nullopt when @p model is neither.
 */
[[nodiscard]] auto ReadSharpenPayload(const IOperatorModel& model) -> std::optional<SharpenPayload>;

}  // namespace alcedo

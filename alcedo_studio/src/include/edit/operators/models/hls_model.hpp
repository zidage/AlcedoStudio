//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "edit/operators/models/builtin_type_ids.hpp"
#include "edit/operators/models/operator_model_base.hpp"

namespace alcedo {

inline constexpr int kHlsHueBinCount = 8;

using HlsBandValues                                  = std::array<float, kHlsHueBinCount>;

/// Band centers of an HLS of the versions before EY4 (#1460): 45 degrees apart on the kernel hue.
inline constexpr HlsBandValues kHlsUniformBandHues   = {0.0f,   45.0f,  90.0f,  135.0f,
                                                        180.0f, 225.0f, 270.0f, 315.0f};
/// Band width of an HLS of the versions before EY4.
inline constexpr float         kHlsUniformBandWidth  = 45.0f;
inline constexpr HlsBandValues kHlsUniformBandWidths = {45.0f, 45.0f, 45.0f, 45.0f,
                                                        45.0f, 45.0f, 45.0f, 45.0f};
/// Centers of the named bands Red, Orange, Yellow, Green, Aqua, Blue, Purple, and Magenta on the
/// kernel hue (ACEScc AP1): the kernel hues of the Rec.709 display hues 0, 30, 60, 120, 180, 240,
/// 270, and 300 (eyedroppers_and_hsl_named_bands_plan.md, section 2.4).
inline constexpr HlsBandValues kHlsNamedBandHues     = {10.0f,  40.0f,  61.0f,  95.0f,
                                                        184.0f, 246.0f, 268.0f, 290.0f};
/// Default widths of the named bands: the larger distance to a neighbor band. With the
/// @ref HlsBandFormula::Reach formula each band then reaches the centers of both neighbor bands.
inline constexpr HlsBandValues kHlsNamedBandWidths   = {80.0f, 30.0f, 34.0f, 89.0f,
                                                        89.0f, 62.0f, 22.0f, 80.0f};

/// How the HLS kernel mixes the adjustments of the bands at one hue (#1465).
enum class HlsBandFormula : int {
  /// The formula of the versions before #1465, kept for the HLS that they stored: the Gaussian
  /// weight exp2(-d^2 / width^2) of every band and the weighted mean of the adjustments of all
  /// eight bands. A band applies about half of its value at its own center.
  WeightedMean = 1,
  /// Each band reaches `width` degrees on each side, but not past the center of the next band on
  /// that side (@ref HlsBandReaches). Its weight falls from 1 at its center to 0 at its reach
  /// (1 - smoothstep). The adjustment is sum(adj_i * w_i) / max(1, sum(w_i)): a band applies its
  /// full value at its center, and two neighbor bands that reach each other share every hue
  /// between their centers with a sum of 1.
  Reach = 2,
};

/// The formula of a stored HLS JSON without the key `band_formula`.
inline constexpr HlsBandFormula kHlsStoredBandFormula = HlsBandFormula::WeightedMean;

/// The band layout that the Selective Color panel shows for one HLS.
enum class HlsBandLayout {
  /// The named bands (@ref kHlsNamedBandHues). The panel shows the band names.
  Named,
  /// The stored centers of an HLS of an older version. The panel shows the centers in degrees.
  Uniform,
};

/// The bands that the panel shows and writes for one HLS.
struct HlsPanelBands {
  HlsBandLayout layout = HlsBandLayout::Named;
  HlsBandValues centers{kHlsNamedBandHues};
  HlsBandValues widths{kHlsNamedBandWidths};
  /// The formula that the panel shows and writes.
  HlsBandFormula formula = HlsBandFormula::Reach;
};

struct HlsVec3 {
  float h = 0.0f;
  float l = 0.0f;
  float s = 0.0f;
};

inline auto operator==(const HlsVec3& lhs, const HlsVec3& rhs) -> bool {
  return lhs.h == rhs.h && lhs.l == rhs.l && lhs.s == rhs.s;
}

struct HlsPayload {
  // A new HLS has the named bands. A stored HLS keeps the centers and widths that it stores.
  std::array<float, kHlsHueBinCount>   hue_bins{kHlsNamedBandHues};
  std::array<HlsVec3, kHlsHueBinCount> hls_adj_table{};
  std::array<float, kHlsHueBinCount>   h_range_table{kHlsNamedBandWidths};
  // target_hls, h_range, l_range, and s_range are the values that the HLS panel writes for an edit
  // of its first band, so writing the default panel value back does not change the Model.
  HlsVec3                              target_hls{kHlsNamedBandHues[0], 0.5f, 0.5f};
  HlsVec3                              hls_adj{};
  float                                h_range = kHlsNamedBandWidths[0];
  float                                l_range = 1.0f;
  float                                s_range = 1.0f;
  // A new HLS has the Reach formula; a stored JSON without `band_formula` loads
  // kHlsStoredBandFormula.
  HlsBandFormula                       band_formula = HlsBandFormula::Reach;
};

/**
 * @brief The bands that the panel shows for @p payload.
 *
 * - Stored centers equal to @ref kHlsNamedBandHues: Named, with the stored widths and formula.
 * - An unchanged HLS of the older layout (centers @ref kHlsUniformBandHues, every adjustment zero,
 *   every width 45): Named, with @ref kHlsNamedBandWidths and the Reach formula. Its first panel
 *   write stores the named layout and the formula; its stored bytes do not change before that
 *   write.
 * - Otherwise: Uniform, with the stored centers, widths, and formula.
 */
[[nodiscard]] auto HlsPanelBandsOf(const HlsPayload& payload) -> HlsPanelBands;

/// The reach in degrees of each band toward lower hues and toward higher hues
/// (@ref HlsBandFormula::Reach).
struct HlsBandReach {
  HlsBandValues lower{};
  HlsBandValues upper{};
};

/**
 * @brief The reaches of the bands of @p centers and @p widths: on each side, the width (at least
 * 1) limited to the distance to the next center on that side (at least 1). A center that equals
 * the center of the band is not a next center.
 */
[[nodiscard]] auto HlsBandReaches(const HlsBandValues& centers, const HlsBandValues& widths)
    -> HlsBandReach;

/**
 * @brief Hue in degrees [0, 360) of one color with the hexcone formula of the HLS kernel
 * (`ApplyHls`, `primary_grade.slang`), or nullopt when the chroma is at or below 1e-6.
 */
[[nodiscard]] auto HlsHueDegrees(float r, float g, float b) -> std::optional<float>;

/**
 * @brief The share of each band in the adjustment at the kernel hue @p hue: the formula of the
 * kernel (`ApplyHls`, `primary_grade.slang`). The adjustment at @p hue is sum(adj_i * share_i).
 *
 * WeightedMean: w_i / sum(w), w_i = exp2(-d^2 / max(width, 1)^2), d the circular hue distance.
 * Reach: w_i / max(1, sum(w)), w_i = 1 - smoothstep(d / reach), reach of the side of @p hue.
 */
[[nodiscard]] auto HlsBandShares(float hue, const HlsBandValues& centers,
                                 const HlsBandValues& widths, HlsBandFormula formula)
    -> HlsBandValues;

/**
 * @brief Index of the band with the largest share at @p hue; the lower index on a tie. Where no
 * band has a share (a hue that no band reaches), the band with the nearest center.
 */
[[nodiscard]] auto HlsDominantBandIndex(float hue, const HlsBandValues& centers,
                                        const HlsBandValues& widths, HlsBandFormula formula)
    -> int;

enum class HlsDirty : std::uint32_t {
  None  = 0,
  Table = 1U << 0,
  All   = Table,
};

/**
 * @brief Focused HLS table update. Omitted fields retain their current values.
 */
struct HlsUpdate {
  std::optional<std::array<float, kHlsHueBinCount>>   hue_bins;
  std::optional<std::array<HlsVec3, kHlsHueBinCount>> hls_adj_table;
  std::optional<std::array<float, kHlsHueBinCount>>   h_range_table;
  std::optional<HlsVec3>                              target_hls;
  std::optional<HlsVec3>                              hls_adj;
  std::optional<float>                                h_range;
  std::optional<float>                                l_range;
  std::optional<float>                                s_range;
  std::optional<HlsBandFormula>                       band_formula;
};

/**
 * @brief Eight-bin HLS adjustment tables. Default tables are zero (identity).
 */
class HlsModel final : public OperatorModelBase<HlsModel, HlsPayload, HlsDirty> {
 public:
  static auto                       TypeId() -> const OperatorTypeId& { return type_ids::Hls(); }
  static constexpr std::string_view kInstanceSuffix = "hls";

  [[nodiscard]] auto                IsDefault() const -> bool override;

  /**
   * @brief Read individual HLS fields through the owning Model lock.
   */
  [[nodiscard]] auto                HueBins() const -> std::array<float, kHlsHueBinCount>;
  [[nodiscard]] auto                AdjustmentTable() const -> std::array<HlsVec3, kHlsHueBinCount>;
  [[nodiscard]] auto                HueRangeTable() const -> std::array<float, kHlsHueBinCount>;
  [[nodiscard]] auto                TargetHls() const -> HlsVec3;
  [[nodiscard]] auto                Adjustment() const -> HlsVec3;
  [[nodiscard]] auto                HueRange() const -> float;
  [[nodiscard]] auto                LightnessRange() const -> float;
  [[nodiscard]] auto                SaturationRange() const -> float;
  [[nodiscard]] auto                BandFormula() const -> HlsBandFormula;
  /// The bands that the panel shows (@ref HlsPanelBandsOf), read under the Model lock.
  [[nodiscard]] auto                PanelBands() const -> HlsPanelBands;

  /**
   * @brief Apply validated HLS fields atomically and mark dirty only when a field changes.
   */
  void                              ApplyUpdate(HlsUpdate update);

  [[nodiscard]] auto                ToJson() const -> nlohmann::json override;
  void                              LoadJson(const nlohmann::json& json) override;
};

}  // namespace alcedo

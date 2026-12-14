//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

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
/// Default widths of the named bands: the smaller distance to a neighbor band, at most 45.
inline constexpr HlsBandValues kHlsNamedBandWidths   = {30.0f, 21.0f, 21.0f, 34.0f,
                                                        45.0f, 22.0f, 22.0f, 22.0f};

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
};

/**
 * @brief The bands that the panel shows for @p payload.
 *
 * - Stored centers equal to @ref kHlsNamedBandHues: Named, with the stored widths.
 * - An unchanged HLS of the older layout (centers @ref kHlsUniformBandHues, every adjustment zero,
 *   every width 45): Named, with @ref kHlsNamedBandWidths. Its first panel write stores the named
 *   layout; its stored bytes do not change before that write.
 * - Otherwise: Uniform, with the stored centers and widths.
 */
[[nodiscard]] auto HlsPanelBandsOf(const HlsPayload& payload) -> HlsPanelBands;

/**
 * @brief Hue in degrees [0, 360) of one color with the hexcone formula of the HLS kernel
 * (`ApplyHls`, `primary_grade.slang`), or nullopt when the chroma is at or below 1e-6.
 */
[[nodiscard]] auto HlsHueDegrees(float r, float g, float b) -> std::optional<float>;

/**
 * @brief Weight of the band with @p center and @p width at the kernel hue @p hue:
 * exp2(-d^2 / max(width, 1)^2), d the circular hue distance (the formula of the kernel).
 */
[[nodiscard]] auto HlsBandWeight(float hue, float center, float width) -> float;

/**
 * @brief Index of the band with the largest kernel weight at @p hue; the lower index on a tie.
 */
[[nodiscard]] auto HlsDominantBandIndex(float hue, std::span<const float, kHlsHueBinCount> centers,
                                        std::span<const float, kHlsHueBinCount> widths) -> int;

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

//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/operators/models/hls_model.hpp"

#include <algorithm>
#include <cmath>

#include "edit/operators/models/json_read.hpp"

namespace alcedo {

namespace {

auto EveryAdjustmentIsZero(const HlsPayload& payload) -> bool {
  return std::all_of(
      payload.hls_adj_table.begin(), payload.hls_adj_table.end(),
      [](const HlsVec3& adj) { return adj.h == 0.0f && adj.l == 0.0f && adj.s == 0.0f; });
}

auto TablesAreIdentity(const HlsPayload& payload) -> bool {
  for (const auto& adj : payload.hls_adj_table) {
    if (adj.h != 0.0f || adj.l != 0.0f || adj.s != 0.0f) {
      return false;
    }
  }
  return payload.hls_adj.h == 0.0f && payload.hls_adj.l == 0.0f && payload.hls_adj.s == 0.0f;
}

auto VecToJson(const HlsVec3& vec) -> nlohmann::json {
  return nlohmann::json::array({vec.h, vec.l, vec.s});
}

auto VecFromJson(const nlohmann::json& json, HlsVec3 fallback) -> HlsVec3 {
  if (!json.is_array() || json.size() < 3) {
    return fallback;
  }
  HlsVec3 vec;
  vec.h = json[0].is_number() ? json_util::ToFloat(json[0], "h") : fallback.h;
  vec.l = json[1].is_number() ? json_util::ToFloat(json[1], "l") : fallback.l;
  vec.s = json[2].is_number() ? json_util::ToFloat(json[2], "s") : fallback.s;
  return vec;
}

auto WrapDegrees(float hue) -> float {
  hue = std::fmod(hue, 360.0f);
  return hue < 0.0f ? hue + 360.0f : hue;
}

/// @p hue minus @p center in [-180, 180): the formula of the kernel.
auto SignedHueDifference(float hue, float center) -> float {
  const float difference = hue - center;
  return difference - 360.0f * std::floor((difference + 180.0f) / 360.0f);
}

/// 1 - smoothstep(@p u) for @p u in [0, 1), 0 from 1 on.
auto ReachWeight(float u) -> float { return u < 1.0f ? 1.0f - u * u * (3.0f - 2.0f * u) : 0.0f; }

auto FormulaFromJson(const nlohmann::json& value) -> HlsBandFormula {
  if (value.is_number_integer() && value.get<int>() == static_cast<int>(HlsBandFormula::Reach)) {
    return HlsBandFormula::Reach;
  }
  return HlsBandFormula::WeightedMean;
}

}  // namespace

auto HlsPanelBandsOf(const HlsPayload& payload) -> HlsPanelBands {
  if (payload.hue_bins == kHlsNamedBandHues) {
    return {HlsBandLayout::Named, kHlsNamedBandHues, payload.h_range_table, payload.band_formula};
  }
  if (payload.hue_bins == kHlsUniformBandHues && payload.h_range_table == kHlsUniformBandWidths &&
      EveryAdjustmentIsZero(payload)) {
    return {HlsBandLayout::Named, kHlsNamedBandHues, kHlsNamedBandWidths, HlsBandFormula::Reach};
  }
  return {HlsBandLayout::Uniform, payload.hue_bins, payload.h_range_table, payload.band_formula};
}

auto HlsBandReaches(const HlsBandValues& centers, const HlsBandValues& widths) -> HlsBandReach {
  HlsBandReach reach;
  for (std::size_t i = 0; i < centers.size(); ++i) {
    float lower = 360.0f;
    float upper = 360.0f;
    for (std::size_t j = 0; j < centers.size(); ++j) {
      const float up   = WrapDegrees(centers[j] - centers[i]);
      const float down = WrapDegrees(centers[i] - centers[j]);
      if (up > 0.0f) {
        upper = std::min(upper, up);
      }
      if (down > 0.0f) {
        lower = std::min(lower, down);
      }
    }
    const float width = std::max(widths[i], 1.0f);
    reach.lower[i]    = std::max(std::min(width, lower), 1.0f);
    reach.upper[i]    = std::max(std::min(width, upper), 1.0f);
  }
  return reach;
}

auto HlsHueDegrees(float r, float g, float b) -> std::optional<float> {
  const float maximum = std::max({r, g, b});
  const float minimum = std::min({r, g, b});
  const float chroma  = maximum - minimum;
  if (chroma <= 1.0e-6f) {
    return std::nullopt;
  }
  float hue = 0.0f;
  if (maximum == r) {
    hue = 60.0f * std::fmod((g - b) / chroma, 6.0f);
  } else if (maximum == g) {
    hue = 60.0f * ((b - r) / chroma + 2.0f);
  } else {
    hue = 60.0f * ((r - g) / chroma + 4.0f);
  }
  return hue < 0.0f ? hue + 360.0f : hue;
}

auto HlsBandShares(float hue, const HlsBandValues& centers, const HlsBandValues& widths,
                   HlsBandFormula formula) -> HlsBandValues {
  HlsBandValues weights{};
  float         sum = 0.0f;
  if (formula == HlsBandFormula::Reach) {
    const auto reach = HlsBandReaches(centers, widths);
    for (std::size_t i = 0; i < centers.size(); ++i) {
      const float signed_distance = SignedHueDifference(hue, centers[i]);
      const float side = signed_distance >= 0.0f ? reach.upper[i] : reach.lower[i];
      weights[i]       = ReachWeight(std::abs(signed_distance) / side);
      sum += weights[i];
    }
    sum = std::max(sum, 1.0f);
  } else {
    for (std::size_t i = 0; i < centers.size(); ++i) {
      const float difference = std::abs(hue - centers[i]);
      const float distance   = std::min(difference, 360.0f - difference);
      const float width      = std::max(widths[i], 1.0f);
      weights[i]             = std::exp2(-distance * distance / (width * width));
      sum += weights[i];
    }
    if (sum <= 1.0e-6f) {
      return {};
    }
  }
  for (auto& weight : weights) {
    weight /= sum;
  }
  return weights;
}

auto HlsDominantBandIndex(float hue, const HlsBandValues& centers, const HlsBandValues& widths,
                          HlsBandFormula formula) -> int {
  const auto shares     = HlsBandShares(hue, centers, widths, formula);
  int        best       = 0;
  float      best_share = 0.0f;
  for (std::size_t i = 0; i < shares.size(); ++i) {
    if (shares[i] > best_share) {
      best_share = shares[i];
      best       = static_cast<int>(i);
    }
  }
  if (best_share > 0.0f) {
    return best;
  }
  float nearest = 360.0f;
  for (std::size_t i = 0; i < centers.size(); ++i) {
    const float distance = std::abs(SignedHueDifference(hue, centers[i]));
    if (distance < nearest) {
      nearest = distance;
      best    = static_cast<int>(i);
    }
  }
  return best;
}

auto HlsModel::IsDefault() const -> bool {
  return Read([](const HlsPayload& payload) { return TablesAreIdentity(payload); });
}

auto HlsModel::HueBins() const -> std::array<float, kHlsHueBinCount> {
  return Read([](const HlsPayload& payload) { return payload.hue_bins; });
}

auto HlsModel::AdjustmentTable() const -> std::array<HlsVec3, kHlsHueBinCount> {
  return Read([](const HlsPayload& payload) { return payload.hls_adj_table; });
}

auto HlsModel::HueRangeTable() const -> std::array<float, kHlsHueBinCount> {
  return Read([](const HlsPayload& payload) { return payload.h_range_table; });
}

auto HlsModel::TargetHls() const -> HlsVec3 {
  return Read([](const HlsPayload& payload) { return payload.target_hls; });
}

auto HlsModel::Adjustment() const -> HlsVec3 {
  return Read([](const HlsPayload& payload) { return payload.hls_adj; });
}

auto HlsModel::HueRange() const -> float {
  return Read([](const HlsPayload& payload) { return payload.h_range; });
}

auto HlsModel::LightnessRange() const -> float {
  return Read([](const HlsPayload& payload) { return payload.l_range; });
}

auto HlsModel::SaturationRange() const -> float {
  return Read([](const HlsPayload& payload) { return payload.s_range; });
}

auto HlsModel::BandFormula() const -> HlsBandFormula {
  return Read([](const HlsPayload& payload) { return payload.band_formula; });
}

auto HlsModel::PanelBands() const -> HlsPanelBands {
  return Read([](const HlsPayload& payload) { return HlsPanelBandsOf(payload); });
}

void HlsModel::ApplyUpdate(HlsUpdate update) {
  MutateWithDirtyFields([update = std::move(update)](HlsPayload& payload) mutable {
    bool changed = false;
    if (update.hue_bins.has_value() && payload.hue_bins != *update.hue_bins) {
      payload.hue_bins = *update.hue_bins;
      changed          = true;
    }
    if (update.hls_adj_table.has_value() && payload.hls_adj_table != *update.hls_adj_table) {
      payload.hls_adj_table = *update.hls_adj_table;
      changed               = true;
    }
    if (update.h_range_table.has_value() && payload.h_range_table != *update.h_range_table) {
      payload.h_range_table = *update.h_range_table;
      changed               = true;
    }
    if (update.target_hls.has_value() && payload.target_hls != *update.target_hls) {
      payload.target_hls = *update.target_hls;
      changed            = true;
    }
    if (update.hls_adj.has_value() && payload.hls_adj != *update.hls_adj) {
      payload.hls_adj = *update.hls_adj;
      changed         = true;
    }
    if (update.h_range.has_value() && payload.h_range != *update.h_range) {
      payload.h_range = *update.h_range;
      changed         = true;
    }
    if (update.l_range.has_value() && payload.l_range != *update.l_range) {
      payload.l_range = *update.l_range;
      changed         = true;
    }
    if (update.s_range.has_value() && payload.s_range != *update.s_range) {
      payload.s_range = *update.s_range;
      changed         = true;
    }
    if (update.band_formula.has_value() && payload.band_formula != *update.band_formula) {
      payload.band_formula = *update.band_formula;
      changed              = true;
    }
    return changed ? DirtyFieldMask{HlsDirty::Table} : DirtyFieldMask{};
  });
}

auto HlsModel::ToJson() const -> nlohmann::json {
  const auto     payload     = PayloadCopy();
  nlohmann::json hue_bins    = nlohmann::json::array();
  nlohmann::json adj_table   = nlohmann::json::array();
  nlohmann::json range_table = nlohmann::json::array();
  for (int i = 0; i < kHlsHueBinCount; ++i) {
    hue_bins.push_back(payload.hue_bins[static_cast<std::size_t>(i)]);
    adj_table.push_back(VecToJson(payload.hls_adj_table[static_cast<std::size_t>(i)]));
    range_table.push_back(payload.h_range_table[static_cast<std::size_t>(i)]);
  }
  nlohmann::json json = {{"hue_bins", std::move(hue_bins)},
                         {"hls_adj_table", std::move(adj_table)},
                         {"h_range_table", std::move(range_table)},
                         {"target_hls", VecToJson(payload.target_hls)},
                         {"hls_adj", VecToJson(payload.hls_adj)},
                         {"h_range", payload.h_range},
                         {"l_range", payload.l_range},
                         {"s_range", payload.s_range}};
  // A stored HLS without the key keeps its bytes: the key is written only for the Reach formula.
  if (payload.band_formula != kHlsStoredBandFormula) {
    json["band_formula"] = static_cast<int>(payload.band_formula);
  }
  return json;
}

void HlsModel::LoadJson(const nlohmann::json& json) {
  Mutate(HlsDirty::Table, [&json](HlsPayload& payload) {
    if (json.contains("hue_bins") && json["hue_bins"].is_array()) {
      const auto& bins = json["hue_bins"];
      for (int i = 0; i < kHlsHueBinCount && i < static_cast<int>(bins.size()); ++i) {
        if (bins[i].is_number()) {
          payload.hue_bins[static_cast<std::size_t>(i)] = json_util::ToFloat(bins[i], "hue_bins");
        }
      }
    }
    if (json.contains("hls_adj_table") && json["hls_adj_table"].is_array()) {
      const auto& table = json["hls_adj_table"];
      for (int i = 0; i < kHlsHueBinCount && i < static_cast<int>(table.size()); ++i) {
        payload.hls_adj_table[static_cast<std::size_t>(i)] =
            VecFromJson(table[i], payload.hls_adj_table[static_cast<std::size_t>(i)]);
      }
    }
    if (json.contains("h_range_table") && json["h_range_table"].is_array()) {
      const auto& table = json["h_range_table"];
      for (int i = 0; i < kHlsHueBinCount && i < static_cast<int>(table.size()); ++i) {
        if (table[i].is_number()) {
          payload.h_range_table[static_cast<std::size_t>(i)] =
              json_util::ToFloat(table[i], "h_range_table");
        }
      }
    }
    if (json.contains("target_hls")) {
      payload.target_hls = VecFromJson(json["target_hls"], payload.target_hls);
    }
    if (json.contains("hls_adj")) {
      payload.hls_adj = VecFromJson(json["hls_adj"], payload.hls_adj);
    }
    payload.h_range = json_util::ReadFloat(json, "h_range", payload.h_range);
    payload.l_range = json_util::ReadFloat(json, "l_range", payload.l_range);
    payload.s_range = json_util::ReadFloat(json, "s_range", payload.s_range);
    // A JSON without the key is an HLS of the versions before #1465.
    payload.band_formula = json.contains("band_formula") ? FormulaFromJson(json["band_formula"])
                                                         : kHlsStoredBandFormula;
  });
}

}  // namespace alcedo

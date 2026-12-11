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

}  // namespace

auto HlsPanelBandsOf(const HlsPayload& payload) -> HlsPanelBands {
  if (payload.hue_bins == kHlsNamedBandHues) {
    return {HlsBandLayout::Named, kHlsNamedBandHues, payload.h_range_table};
  }
  if (payload.hue_bins == kHlsUniformBandHues && payload.h_range_table == kHlsUniformBandWidths &&
      EveryAdjustmentIsZero(payload)) {
    return {HlsBandLayout::Named, kHlsNamedBandHues, kHlsNamedBandWidths};
  }
  return {HlsBandLayout::Uniform, payload.hue_bins, payload.h_range_table};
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

auto HlsBandWeight(float hue, float center, float width) -> float {
  const float difference = std::abs(hue - center);
  const float distance   = std::min(difference, 360.0f - difference);
  const float limited    = std::max(width, 1.0f);
  return std::exp2(-distance * distance / (limited * limited));
}

auto HlsDominantBandIndex(float hue, std::span<const float, kHlsHueBinCount> centers,
                          std::span<const float, kHlsHueBinCount> widths) -> int {
  int   best        = 0;
  float best_weight = -1.0f;
  for (std::size_t i = 0; i < centers.size(); ++i) {
    const float weight = HlsBandWeight(hue, centers[i], widths[i]);
    if (weight > best_weight) {
      best_weight = weight;
      best        = static_cast<int>(i);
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
  return {{"hue_bins", std::move(hue_bins)},
          {"hls_adj_table", std::move(adj_table)},
          {"h_range_table", std::move(range_table)},
          {"target_hls", VecToJson(payload.target_hls)},
          {"hls_adj", VecToJson(payload.hls_adj)},
          {"h_range", payload.h_range},
          {"l_range", payload.l_range},
          {"s_range", payload.s_range}};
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
  });
}

}  // namespace alcedo

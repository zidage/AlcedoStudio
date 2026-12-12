//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/operators/models/sharpen_model.hpp"

#include <algorithm>
#include <utility>

#include "edit/operators/models/json_read.hpp"

namespace alcedo {
namespace {

constexpr float kMaxAmount     = 100.0f;
constexpr float kMinRadius     = 0.1f;
constexpr float kMaxRadius     = 64.0f;
constexpr float kDefaultRadius = 3.0f;

auto            ClampPercent(float value) -> float { return std::clamp(value, 0.0f, 100.0f); }

}  // namespace

template <class Traits>
auto BasicSharpenModel<Traits>::IsDefault() const -> bool {
  return this->Read([](const SharpenPayload& payload) {
    return payload.amount == 0.0f && payload.radius == kDefaultRadius &&
           payload.threshold == 0.0f && payload.detail == kSharpenDefaultDetail &&
           payload.edge_masking == kSharpenDefaultEdgeMasking;
  });
}

template <class Traits>
void BasicSharpenModel<Traits>::SetAmount(float amount) {
  SharpenUpdate update;
  update.amount = amount;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicSharpenModel<Traits>::SetRadius(float radius) {
  SharpenUpdate update;
  update.radius = radius;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicSharpenModel<Traits>::SetThreshold(float threshold) {
  SharpenUpdate update;
  update.threshold = threshold;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicSharpenModel<Traits>::SetDetail(float detail) {
  SharpenUpdate update;
  update.detail = detail;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicSharpenModel<Traits>::SetEdgeMasking(float edge_masking) {
  SharpenUpdate update;
  update.edge_masking = edge_masking;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicSharpenModel<Traits>::ApplyUpdate(SharpenUpdate update) {
  if (update.amount.has_value()) {
    update.amount = std::clamp(*update.amount, Traits::kMinAmount, kMaxAmount);
  }
  if (update.radius.has_value()) {
    update.radius = std::clamp(*update.radius, kMinRadius, kMaxRadius);
  }
  if (update.threshold.has_value()) {
    update.threshold = std::clamp(*update.threshold, 0.0f, 1.0f);
  }
  if (update.detail.has_value()) {
    update.detail = ClampPercent(*update.detail);
  }
  if (update.edge_masking.has_value()) {
    update.edge_masking = ClampPercent(*update.edge_masking);
  }
  this->MutateWithDirtyFields([update = std::move(update)](SharpenPayload& payload) {
    DirtyFieldMask changed;
    const auto     assign = [&changed](float& field, const std::optional<float>& value,
                                   SharpenDirty bit) {
      if (value.has_value() && field != *value) {
        field = *value;
        changed |= DirtyFieldMask{bit};
      }
    };
    assign(payload.amount, update.amount, SharpenDirty::Amount);
    assign(payload.radius, update.radius, SharpenDirty::Radius);
    assign(payload.threshold, update.threshold, SharpenDirty::Threshold);
    assign(payload.detail, update.detail, SharpenDirty::Detail);
    assign(payload.edge_masking, update.edge_masking, SharpenDirty::EdgeMasking);
    return changed;
  });
}

template <class Traits>
auto BasicSharpenModel<Traits>::Amount() const -> float {
  return this->Read([](const SharpenPayload& payload) { return payload.amount; });
}

template <class Traits>
auto BasicSharpenModel<Traits>::Radius() const -> float {
  return this->Read([](const SharpenPayload& payload) { return payload.radius; });
}

template <class Traits>
auto BasicSharpenModel<Traits>::Threshold() const -> float {
  return this->Read([](const SharpenPayload& payload) { return payload.threshold; });
}

template <class Traits>
auto BasicSharpenModel<Traits>::Detail() const -> float {
  return this->Read([](const SharpenPayload& payload) { return payload.detail; });
}

template <class Traits>
auto BasicSharpenModel<Traits>::EdgeMasking() const -> float {
  return this->Read([](const SharpenPayload& payload) { return payload.edge_masking; });
}

template <class Traits>
auto BasicSharpenModel<Traits>::ToJson() const -> nlohmann::json {
  const auto     payload = this->PayloadCopy();
  nlohmann::json json{
      {"amount", payload.amount}, {"radius", payload.radius}, {"threshold", payload.threshold}};
  // Written only away from the default, so a record from before #1492 keeps its bytes (the root
  // id hashes them and history replay compares them).
  if (payload.detail != kSharpenDefaultDetail) {
    json["detail"] = payload.detail;
  }
  if (payload.edge_masking != kSharpenDefaultEdgeMasking) {
    json["edge_masking"] = payload.edge_masking;
  }
  return json;
}

template <class Traits>
void BasicSharpenModel<Traits>::LoadJson(const nlohmann::json& json) {
  ApplyUpdate(SharpenUpdate{
      .amount       = json_util::ReadFloat(json, "amount", 0.0f),
      .radius       = json_util::ReadFloat(json, "radius", kDefaultRadius),
      .threshold    = json_util::ReadFloat(json, "threshold", 0.0f),
      .detail       = json_util::ReadFloat(json, "detail", kSharpenDefaultDetail),
      .edge_masking = json_util::ReadFloat(json, "edge_masking", kSharpenDefaultEdgeMasking)});
}

template class BasicSharpenModel<PostSharpenTraits>;
template class BasicSharpenModel<GradeSharpenTraits>;

auto ReadSharpenPayload(const IOperatorModel& model) -> std::optional<SharpenPayload> {
  const auto copy = [](const SharpenPayload& payload) { return payload; };
  if (const auto* post = dynamic_cast<const SharpenModel*>(&model); post != nullptr) {
    return post->Read(copy);
  }
  if (const auto* grade = dynamic_cast<const GradeSharpenModel*>(&model); grade != nullptr) {
    return grade->Read(copy);
  }
  return std::nullopt;
}

}  // namespace alcedo

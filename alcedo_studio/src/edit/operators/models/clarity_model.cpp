//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/operators/models/clarity_model.hpp"

#include <algorithm>
#include <string>
#include <utility>

#include "edit/operators/models/json_read.hpp"

namespace alcedo {
namespace {

auto ClampPercent(float value) -> float { return std::clamp(value, 0.0f, 100.0f); }

}  // namespace

template <class Traits>
auto BasicClarityModel<Traits>::IsDefault() const -> bool {
  return this->Read([](const ClarityPayload& payload) {
    return payload.amount == 0.0f && payload.scale == kClarityDefaultScale &&
           payload.midtone_emphasis == kClarityDefaultMidtoneEmphasis &&
           payload.edge_protection == kClarityDefaultEdgeProtection;
  });
}

template <class Traits>
void BasicClarityModel<Traits>::SetValue(float amount) {
  ClarityUpdate update;
  update.amount = amount;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicClarityModel<Traits>::SetScale(float scale) {
  ClarityUpdate update;
  update.scale = scale;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicClarityModel<Traits>::SetMidtoneEmphasis(float midtone_emphasis) {
  ClarityUpdate update;
  update.midtone_emphasis = midtone_emphasis;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicClarityModel<Traits>::SetEdgeProtection(float edge_protection) {
  ClarityUpdate update;
  update.edge_protection = edge_protection;
  ApplyUpdate(std::move(update));
}

template <class Traits>
void BasicClarityModel<Traits>::ApplyUpdate(ClarityUpdate update) {
  if (update.amount.has_value()) {
    update.amount = std::clamp(*update.amount, -100.0f, 100.0f);
  }
  if (update.scale.has_value()) {
    update.scale = std::clamp(*update.scale, kClarityMinScale, kClarityMaxScale);
  }
  if (update.midtone_emphasis.has_value()) {
    update.midtone_emphasis = ClampPercent(*update.midtone_emphasis);
  }
  if (update.edge_protection.has_value()) {
    update.edge_protection = ClampPercent(*update.edge_protection);
  }
  this->MutateWithDirtyFields([update = std::move(update)](ClarityPayload& payload) {
    DirtyFieldMask changed;
    const auto     assign = [&changed](float& field, const std::optional<float>& value,
                                   ClarityDirty bit) {
      if (value.has_value() && field != *value) {
        field = *value;
        changed |= DirtyFieldMask{bit};
      }
    };
    assign(payload.amount, update.amount, ClarityDirty::Amount);
    assign(payload.scale, update.scale, ClarityDirty::Scale);
    assign(payload.midtone_emphasis, update.midtone_emphasis, ClarityDirty::MidtoneEmphasis);
    assign(payload.edge_protection, update.edge_protection, ClarityDirty::EdgeProtection);
    return changed;
  });
}

template <class Traits>
auto BasicClarityModel<Traits>::Value() const -> float {
  return this->Read([](const ClarityPayload& payload) { return payload.amount; });
}

template <class Traits>
auto BasicClarityModel<Traits>::Scale() const -> float {
  return this->Read([](const ClarityPayload& payload) { return payload.scale; });
}

template <class Traits>
auto BasicClarityModel<Traits>::MidtoneEmphasis() const -> float {
  return this->Read([](const ClarityPayload& payload) { return payload.midtone_emphasis; });
}

template <class Traits>
auto BasicClarityModel<Traits>::EdgeProtection() const -> float {
  return this->Read([](const ClarityPayload& payload) { return payload.edge_protection; });
}

template <class Traits>
auto BasicClarityModel<Traits>::ToJson() const -> nlohmann::json {
  const auto     payload = this->PayloadCopy();
  nlohmann::json json;
  json[std::string{kJsonKey}] = payload.amount;
  // Written only away from the default, so a record from before #1493 keeps its bytes.
  if (payload.scale != kClarityDefaultScale) {
    json["scale"] = payload.scale;
  }
  if (payload.midtone_emphasis != kClarityDefaultMidtoneEmphasis) {
    json["midtone_emphasis"] = payload.midtone_emphasis;
  }
  if (payload.edge_protection != kClarityDefaultEdgeProtection) {
    json["edge_protection"] = payload.edge_protection;
  }
  return json;
}

template <class Traits>
void BasicClarityModel<Traits>::LoadJson(const nlohmann::json& json) {
  ApplyUpdate(ClarityUpdate{.amount = json_util::ReadFloat(json, kJsonKey.data(), 0.0f),
                            .scale  = json_util::ReadFloat(json, "scale", kClarityDefaultScale),
                            .midtone_emphasis = json_util::ReadFloat(
                                json, "midtone_emphasis", kClarityDefaultMidtoneEmphasis),
                            .edge_protection = json_util::ReadFloat(
                                json, "edge_protection", kClarityDefaultEdgeProtection)});
}

template class BasicClarityModel<PostClarityTraits>;
template class BasicClarityModel<GradeClarityTraits>;

auto ReadClarityPayload(const IOperatorModel& model) -> std::optional<ClarityPayload> {
  const auto copy = [](const ClarityPayload& payload) { return payload; };
  if (const auto* post = dynamic_cast<const ClarityModel*>(&model); post != nullptr) {
    return post->Read(copy);
  }
  if (const auto* grade = dynamic_cast<const GradeClarityModel*>(&model); grade != nullptr) {
    return grade->Read(copy);
  }
  return std::nullopt;
}

}  // namespace alcedo

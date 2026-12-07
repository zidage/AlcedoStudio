//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "edit/graph/aldrt_params.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace alcedo {
namespace {

auto MutableAldrtValue(AldrtParams& params, AldrtField field) -> float& {
  switch (field) {
    case AldrtField::Contrast:
      return params.contrast;
    case AldrtField::MidGrey:
      return params.mid_grey_out;
    case AldrtField::Purity:
      return params.purity;
    case AldrtField::Rolloff:
      return params.rolloff;
    case AldrtField::Coupling:
      return params.coupling;
    case AldrtField::HueFlow:
      return params.hue_flow;
    case AldrtField::GamutHueFlow:
      return params.hue_flow_gamut;
  }
  throw std::invalid_argument("aldrt: unknown field " + std::to_string(static_cast<int>(field)));
}

auto FormatNumber(double value) -> std::string {
  std::array<char, 32> text{};
  std::snprintf(text.data(), text.size(), "%.6g", value);
  return text.data();
}

/// The key, the value, and the range of a value outside its range.
auto RangeMessage(const AldrtFieldSpec& spec, double value) -> std::string {
  return "aldrt." + std::string{spec.key} + " is " + FormatNumber(value) + ", outside [" +
         FormatNumber(spec.minimum) + ", " + FormatNumber(spec.maximum) + "]";
}

/// The range check in single precision: a value written from a float range end reads back.
auto InRange(const AldrtFieldSpec& spec, double value) -> bool {
  if (!std::isfinite(value)) {
    return false;
  }
  const auto rounded = static_cast<float>(value);
  return rounded >= spec.minimum && rounded <= spec.maximum;
}

}  // namespace

auto AldrtFieldSpecOf(AldrtField field) -> const AldrtFieldSpec& {
  const auto index = static_cast<std::size_t>(field);
  if (index >= kAldrtFieldSpecs.size()) {
    throw std::invalid_argument("aldrt: unknown field " + std::to_string(static_cast<int>(field)));
  }
  return kAldrtFieldSpecs[index];
}

auto AldrtFieldValue(const AldrtParams& params, AldrtField field) -> float {
  auto copy = params;
  return MutableAldrtValue(copy, field);
}

void CheckAldrtFieldValue(AldrtField field, double value) {
  const auto& spec = AldrtFieldSpecOf(field);
  if (!InRange(spec, value)) {
    throw std::invalid_argument(RangeMessage(spec, value));
  }
}

auto SetAldrtFieldValue(AldrtParams& params, AldrtField field, float value) -> bool {
  CheckAldrtFieldValue(field, value);
  float& stored = MutableAldrtValue(params, field);
  if (stored == value) {
    return false;
  }
  stored = value;
  return true;
}

auto AldrtStoredDefaults() -> AldrtParams {
  AldrtParams params;
  for (const auto& spec : kAldrtFieldSpecs) {
    MutableAldrtValue(params, spec.field) = spec.stored_default;
  }
  return params;
}

auto ReadAldrtParams(const nlohmann::json& drt_params) -> AldrtParams {
  auto params = AldrtStoredDefaults();
  if (!drt_params.contains("aldrt")) {
    return params;
  }
  const auto& object = drt_params.at("aldrt");
  if (!object.is_object()) {
    throw std::runtime_error("DRT params: aldrt must be an object");
  }
  for (const auto& [key, value] : object.items()) {
    const auto spec = std::find_if(kAldrtFieldSpecs.begin(), kAldrtFieldSpecs.end(),
                                   [&key](const AldrtFieldSpec& item) { return item.key == key; });
    if (spec == kAldrtFieldSpecs.end()) {
      throw std::runtime_error("DRT params: aldrt has the unknown key '" + key + "'");
    }
    if (!value.is_number()) {
      throw std::runtime_error("DRT params: aldrt." + key + " must be a number");
    }
    const auto number = value.get<double>();
    if (!InRange(*spec, number)) {
      throw std::runtime_error("DRT params: " + RangeMessage(*spec, number));
    }
    MutableAldrtValue(params, spec->field) = static_cast<float>(number);
  }
  return params;
}

auto AldrtParamsToJson(const AldrtParams& params) -> nlohmann::json {
  nlohmann::json json = nlohmann::json::object();
  for (const auto& spec : kAldrtFieldSpecs) {
    const float value = AldrtFieldValue(params, spec.field);
    if (value != spec.stored_default) {
      json[std::string{spec.key}] = value;
    }
  }
  return json;
}

}  // namespace alcedo

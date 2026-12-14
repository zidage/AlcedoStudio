//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "edit/graph/adjustment_ownership.hpp"

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>

#include "edit/graph/copy_on_write.hpp"
#include "edit/operators/models/builtin_type_ids.hpp"

namespace alcedo {
namespace {

auto OwnerName(AdjustmentParameterOwner owner) -> const char* {
  switch (owner) {
    case AdjustmentParameterOwner::ColorGrade:
      return "Color Grade";
    case AdjustmentParameterOwner::DrtPost:
      return "DRT/Post";
    case AdjustmentParameterOwner::Unsupported:
      return "an unsupported owner";
  }
  return "an unsupported owner";
}

}  // namespace

auto MutableAdjustmentModel(AdjustmentModelEntry& entry) -> IOperatorModel& {
  return UnshareForWrite(entry.model, [](const IOperatorModel& model) {
    return std::shared_ptr<IOperatorModel>(model.Clone());
  });
}

auto ColorGradeAdjustmentTypes() -> std::array<OperatorTypeId, kColorGradeAdjustmentTypeCount> {
  return {type_ids::Cat02WhiteBalance(),
          type_ids::Exposure(),
          type_ids::Contrast(),
          type_ids::White(),
          type_ids::Black(),
          type_ids::Shadows(),
          type_ids::Highlights(),
          type_ids::Curve(),
          type_ids::Hls(),
          type_ids::Saturation(),
          type_ids::Vibrance(),
          type_ids::ColorWheel(),
          type_ids::Lmt(),
          type_ids::GradeSharpen(),
          type_ids::GradeClarity()};
}

auto ColorGradeSuppliedAdjustmentTypes() -> std::array<OperatorTypeId, 2> {
  return {type_ids::GradeSharpen(), type_ids::GradeClarity()};
}

auto IsColorGradeSuppliedAdjustmentType(const OperatorTypeId& type) -> bool {
  const auto supplied = ColorGradeSuppliedAdjustmentTypes();
  return std::find(supplied.begin(), supplied.end(), type) != supplied.end();
}

auto DrtPostAdjustmentTypes() -> std::array<OperatorTypeId, 4> {
  return {type_ids::Clarity(), type_ids::Sharpen(), type_ids::Halation(), type_ids::FilmGrain()};
}

auto ColorGradeCompileOrder() -> std::array<OperatorTypeId, kColorGradeAdjustmentTypeCount> {
  return {type_ids::GradeClarity(), type_ids::GradeSharpen(), type_ids::Cat02WhiteBalance(),
          type_ids::Exposure(),     type_ids::Contrast(),     type_ids::White(),
          type_ids::Black(),        type_ids::Shadows(),      type_ids::Highlights(),
          type_ids::Curve(),        type_ids::Hls(),          type_ids::Saturation(),
          type_ids::Vibrance(),     type_ids::ColorWheel(),   type_ids::Lmt()};
}

auto ColorGradeCompileRank(const OperatorTypeId& type) -> std::uint32_t {
  const auto order = ColorGradeCompileOrder();
  for (std::uint32_t index = 0; index < order.size(); ++index) {
    if (type == order[index]) {
      return index;
    }
  }
  return static_cast<std::uint32_t>(order.size());
}

auto ColorGradeCompileGroupOf(const OperatorTypeId& type) -> ColorGradeCompileGroup {
  const auto rank = ColorGradeCompileRank(type);
  if (rank < ColorGradeCompileRank(type_ids::Cat02WhiteBalance())) {
    return ColorGradeCompileGroup::Detail;
  }
  if (rank < ColorGradeCompileRank(type_ids::Shadows())) {
    return ColorGradeCompileGroup::BasicTone;
  }
  if (rank < ColorGradeCompileRank(type_ids::Curve())) {
    return ColorGradeCompileGroup::LocalTone;
  }
  return ColorGradeCompileGroup::Color;
}

auto ColorGradeCompileIndexOrder(std::span<const OperatorTypeId> types)
    -> std::vector<std::size_t> {
  std::vector<std::size_t> order(types.size());
  for (std::size_t index = 0; index < order.size(); ++index) {
    order[index] = index;
  }
  std::stable_sort(order.begin(), order.end(), [&types](std::size_t lhs, std::size_t rhs) {
    return ColorGradeCompileRank(types[lhs]) < ColorGradeCompileRank(types[rhs]);
  });
  return order;
}

auto OwnerOfAdjustment(const OperatorTypeId& type) -> AdjustmentParameterOwner {
  for (const auto& owned : ColorGradeAdjustmentTypes()) {
    if (type == owned) {
      return AdjustmentParameterOwner::ColorGrade;
    }
  }
  for (const auto& owned : DrtPostAdjustmentTypes()) {
    if (type == owned) {
      return AdjustmentParameterOwner::DrtPost;
    }
  }
  return AdjustmentParameterOwner::Unsupported;
}

auto AdjustmentInstanceSuffix(const OperatorTypeId& type) -> std::string {
  if (type == type_ids::Cat02WhiteBalance()) {
    return "cat02_wb";
  }
  if (type == type_ids::Hls()) {
    return "hls";
  }
  const std::string text{type.Text()};
  const auto        pos = text.rfind('.');
  if (pos == std::string::npos || pos + 1 >= text.size()) {
    return text;
  }
  return text.substr(pos + 1);
}

auto MakeAdjustmentInstanceId(const NodeId& node_id, const OperatorTypeId& type)
    -> AdjustmentInstanceId {
  return AdjustmentInstanceId{std::string{node_id.Value()} + "." + AdjustmentInstanceSuffix(type)};
}

void RequireAdjustmentOwner(const OperatorTypeId& type, AdjustmentParameterOwner expected,
                            std::string_view context) {
  const auto actual = OwnerOfAdjustment(type);
  if (actual == expected) {
    return;
  }
  throw std::runtime_error(std::string{context} + ": " + std::string{type.Text()} +
                           " belongs to " + OwnerName(actual) + ", not " + OwnerName(expected));
}

void RequireCompleteDrtPostTypes(std::span<const OperatorTypeId> present,
                                 std::string_view                context) {
  const auto required = DrtPostAdjustmentTypes();
  if (present.size() != required.size()) {
    throw std::runtime_error(std::string{context} +
                             ": DRT/Post must contain Clarity, Sharpen, Halation, and Film Grain");
  }
  bool seen[4] = {};
  for (const auto& type : present) {
    RequireAdjustmentOwner(type, AdjustmentParameterOwner::DrtPost, context);
    bool matched = false;
    for (std::size_t index = 0; index < required.size(); ++index) {
      if (type != required[index]) {
        continue;
      }
      if (seen[index]) {
        throw std::runtime_error(std::string{context} + ": duplicate DRT/Post adjustment " +
                                 std::string{type.Text()});
      }
      seen[index] = true;
      matched     = true;
      break;
    }
    if (!matched) {
      throw std::runtime_error(std::string{context} + ": unexpected DRT/Post adjustment " +
                               std::string{type.Text()});
    }
  }
  for (std::size_t index = 0; index < required.size(); ++index) {
    if (!seen[index]) {
      throw std::runtime_error(std::string{context} + ": missing DRT/Post adjustment " +
                               std::string{required[index].Text()});
    }
  }
}

}  // namespace alcedo

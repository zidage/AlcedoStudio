//  Copyright 2025-2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "sleeve/sleeve_filter/filter_combo.hpp"

#include <chrono>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace alcedo {

auto ParseStatsBucketDay(std::string_view text) -> std::chrono::year_month_day {
  int                year = 0, month = 0, day = 0;
  char               separator_1 = 0, separator_2 = 0;
  std::istringstream stream{std::string(text)};
  stream >> year >> separator_1 >> month >> separator_2 >> day;
  const std::chrono::year_month_day date{std::chrono::year{year},
                                         std::chrono::month{static_cast<unsigned>(month)},
                                         std::chrono::day{static_cast<unsigned>(day)}};
  if (text.size() != 10 || stream.fail() || !stream.eof() || separator_1 != '-' ||
      separator_2 != '-' || !date.ok()) {
    throw std::invalid_argument("Stats bucket: the day is not a valid YYYY-MM-DD day");
  }
  return date;
}

auto ParseStatsDateRange(std::string_view label) -> StatsDateRange {
  using namespace std::chrono;
  for (size_t i = 0; i < label.size(); ++i) {
    if ((i == 4 || i == 7) ? label[i] != '-' : (label[i] < '0' || label[i] > '9')) {
      throw std::invalid_argument("Stats bucket: invalid calendar label");
    }
  }
  if (label.size() == 4 || label.size() == 7) {
    const bool year_only = label.size() == 4;
    const auto first = ParseStatsBucketDay(std::string(label) + (year_only ? "-01-01" : "-01"));
    return {first, first + months{year_only ? 12 : 1}};
  }
  const auto first = ParseStatsBucketDay(label);
  return {first, year_month_day{sys_days{first} + days{1}}};
}

auto MergeFilterNodes(const std::optional<FilterNode>& left, const std::optional<FilterNode>& right)
    -> std::optional<FilterNode> {
  if (!left.has_value()) {
    return right;
  }
  if (!right.has_value()) {
    return left;
  }
  return FilterNode{
      FilterNode::Type::Logical, FilterOp::AND, {*left, *right}, std::nullopt, std::nullopt};
}

}  // namespace alcedo

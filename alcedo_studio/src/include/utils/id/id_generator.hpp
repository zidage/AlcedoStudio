//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <concepts>
#include <cstdint>
namespace alcedo {
namespace IncrID {
template <typename IDType>
concept Incrementable = requires(IDType t) {
  { ++t } -> std::same_as<IDType&>;
};
template <Incrementable T>
class IDGenerator {
 private:
  T counter_;

 public:
  IDGenerator(T start_id) : counter_(start_id) {}
  auto GenerateID() -> T { return ++counter_; }
  auto GetCurrentID() const -> T { return counter_; }
  void SetStartID(T start_id) { counter_ = start_id; }
};
};  // namespace IncrID
};  // namespace alcedo
//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "vulkan/vulkan_test_fault.hpp"

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string>

#include "utils/logging/log.hpp"

namespace alcedo::vulkan {
namespace {

constexpr int kNoFault = -1;

struct FaultState {
  std::atomic<int>           category{kNoFault};
  std::atomic<std::uint32_t> remaining{0};
  std::once_flag             environment_read;
};

auto State() -> FaultState& {
  static FaultState state;
  return state;
}

auto ReadEnvironmentFault() -> std::string {
#if defined(_WIN32)
  char*       value  = nullptr;
  std::size_t length = 0;
  if (_dupenv_s(&value, &length, "ALCEDO_VULKAN_TEST_FAULT") != 0 || value == nullptr) {
    return {};
  }
  std::string result(value);
  std::free(value);
  return result;
#else
  const char* value = std::getenv("ALCEDO_VULKAN_TEST_FAULT");
  return value == nullptr ? std::string{} : std::string(value);
#endif
}

void Arm(FaultState& state, ErrorCategory category, std::uint32_t count) {
  state.remaining.store(count, std::memory_order_relaxed);
  state.category.store(static_cast<int>(category), std::memory_order_release);
}

// The environment variable sets the fault of the process one time, before the first query or set.
void ReadEnvironmentOnce(FaultState& state) {
  std::call_once(state.environment_read, [&state] {
    const std::string token = ReadEnvironmentFault();
    if (token.empty()) {
      return;
    }
    const auto category = ErrorCategoryFromToken(token);
    if (!category.has_value() || (*category != ErrorCategory::PipelineCompileFailed &&
                                  *category != ErrorCategory::DeviceCreateFailed &&
                                  *category != ErrorCategory::DeviceLost &&
                                  *category != ErrorCategory::OutOfDeviceMemory)) {
      ALCEDO_LOG_WARN(Gpu) << "Vulkan: ALCEDO_VULKAN_TEST_FAULT=" << token
                           << " is not a test fault; the switch is off";
      return;
    }
    ALCEDO_LOG_WARN(Gpu) << "Vulkan: test fault " << token << " is on (ALCEDO_VULKAN_TEST_FAULT)";
    Arm(state, *category, kVulkanTestFaultEveryCall);
  });
}

}  // namespace

void SetVulkanTestFault(ErrorCategory category, std::uint32_t count) {
  auto& state = State();
  ReadEnvironmentOnce(state);
  Arm(state, category, count);
}

void ClearVulkanTestFault() {
  auto& state = State();
  ReadEnvironmentOnce(state);
  state.category.store(kNoFault, std::memory_order_release);
  state.remaining.store(0, std::memory_order_relaxed);
}

auto ActiveVulkanTestFault() -> std::optional<ErrorCategory> {
  auto& state = State();
  ReadEnvironmentOnce(state);
  const int category = state.category.load(std::memory_order_acquire);
  if (category == kNoFault) {
    return std::nullopt;
  }
  return static_cast<ErrorCategory>(category);
}

auto ConsumeVulkanTestFault(ErrorCategory category) -> bool {
  auto& state = State();
  ReadEnvironmentOnce(state);
  if (state.category.load(std::memory_order_acquire) != static_cast<int>(category)) {
    return false;
  }
  std::uint32_t remaining = state.remaining.load(std::memory_order_relaxed);
  while (true) {
    if (remaining == 0) {
      return false;
    }
    if (remaining == kVulkanTestFaultEveryCall) {
      return true;
    }
    if (state.remaining.compare_exchange_weak(remaining, remaining - 1,
                                              std::memory_order_relaxed)) {
      return true;
    }
  }
}

}  // namespace alcedo::vulkan

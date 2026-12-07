//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>
#include <limits>
#include <optional>

#include "utils/diagnostics/error_record.hpp"

namespace alcedo::vulkan {

/// The count of a test fault that fails every call.
inline constexpr std::uint32_t kVulkanTestFaultEveryCall = std::numeric_limits<std::uint32_t>::max();

/**
 * @brief The test switch of the Vulkan fatal conditions (#1301).
 *
 * A fault makes the Vulkan call of its category fail with the error of the real condition, so a
 * test or a manual check finds the error record of that category:
 *
 * | Category | Call that fails | Error |
 * | --- | --- | --- |
 * | `pipeline_compile_failed` | `vkCreateComputePipelines` of the compute pipeline cache | `VK_ERROR_INITIALIZATION_FAILED` |
 * | `device_create_failed` | `QVulkanInstance::create` of the editor start, after the context check | the start error text |
 * | `device_lost` | `vkQueueSubmit2` of `VulkanContext::SubmitToPipelineQueue`, before the submission | `VK_ERROR_DEVICE_LOST` |
 * | `out_of_device_memory` | each buffer and image allocation of `VulkanBackend` | `VK_ERROR_OUT_OF_DEVICE_MEMORY` |
 *
 * The environment variable `ALCEDO_VULKAN_TEST_FAULT=<category token>` sets a fault for every
 * call of the process; it is read at the first query. Tests set it with @ref SetVulkanTestFault.
 * A missing kernel needs no switch: a kernel folder without one module gives `kernel_missing`.
 *
 * Thread safety: all functions are thread safe.
 */
void SetVulkanTestFault(ErrorCategory category, std::uint32_t count = kVulkanTestFaultEveryCall);

/// Removes the fault of @ref SetVulkanTestFault and of the environment variable.
void ClearVulkanTestFault();

/// The category of the set fault, or std::nullopt.
[[nodiscard]] auto ActiveVulkanTestFault() -> std::optional<ErrorCategory>;

/// True when the fault of @p category is set and has a call left; takes one call of its count.
/// The call site then fails with the error of the condition.
[[nodiscard]] auto ConsumeVulkanTestFault(ErrorCategory category) -> bool;

}  // namespace alcedo::vulkan

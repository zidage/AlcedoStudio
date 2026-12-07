//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The conversion of VulkanError to the error record (#1299); no GPU.

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

#include "utils/diagnostics/error_record.hpp"
#include "vulkan/vulkan_result.hpp"
#include "vulkan/vulkan_test_fault.hpp"

namespace alcedo::vulkan {
namespace {

TEST(VulkanErrorRecordTest, DeviceLostGivesBackendRecordWithWhatTextAsDetail) {
  const VulkanError error("vkQueueSubmit (pipeline queue)", VK_ERROR_DEVICE_LOST);
  const ErrorRecord record = ToErrorRecord(error);
  EXPECT_EQ(record.category, ErrorCategory::DeviceLost);
  EXPECT_EQ(record.scope, ErrorScope::Backend);
  EXPECT_FALSE(record.retry_possible);
  EXPECT_EQ(record.actions, (std::vector{ErrorAction::UseOtherBackend, ErrorAction::CopyDetails}));
  EXPECT_EQ(record.detail, std::string(error.what()));
}

TEST(VulkanErrorRecordTest, OutOfDeviceMemoryAllowsRetry) {
  const ErrorRecord record =
      ToErrorRecord(VulkanError("vmaCreateImage", VK_ERROR_OUT_OF_DEVICE_MEMORY));
  EXPECT_EQ(record.category, ErrorCategory::OutOfDeviceMemory);
  EXPECT_EQ(record.scope, ErrorScope::Function);
  EXPECT_TRUE(record.retry_possible);
}

TEST(VulkanErrorRecordTest, DeviceAndPipelineCreationUseTheOperation) {
  EXPECT_EQ(ToErrorRecord(VulkanError("vkCreateDevice (NVIDIA GeForce RTX 3080)",
                                      VK_ERROR_INITIALIZATION_FAILED))
                .category,
            ErrorCategory::DeviceCreateFailed);
  EXPECT_EQ(ToErrorRecord(VulkanError("vkCreateComputePipelines (lmmse_interpolate)",
                                      VK_ERROR_INITIALIZATION_FAILED))
                .category,
            ErrorCategory::PipelineCompileFailed);
  EXPECT_EQ(ToErrorRecord(VulkanError("vkResetFences", VK_ERROR_UNKNOWN)).category,
            ErrorCategory::GpuCallFailed);
}

TEST(VulkanErrorRecordTest, TypedAndTextConversionGiveTheSameRecord) {
  // The scheduler passes the error on as its what() text; both conversions agree.
  for (const auto& [operation, result] : std::vector<std::pair<const char*, VkResult>>{
           {"vkQueueSubmit", VK_ERROR_DEVICE_LOST},
           {"vmaCreateBuffer", VK_ERROR_OUT_OF_DEVICE_MEMORY},
           {"vkCreateDevice (display device, Intel(R) Iris(R) Xe Graphics)",
            VK_ERROR_EXTENSION_NOT_PRESENT},
           {"vkCreateShaderModule (C:/bin/vulkan/lmmse.spv)", VK_ERROR_INVALID_SHADER_NV},
           {"vkEndCommandBuffer", VK_ERROR_OUT_OF_HOST_MEMORY},
       }) {
    const VulkanError error(operation, result);
    EXPECT_EQ(ToErrorRecord(error), ErrorRecordFromMessage(error.what())) << error.what();
    EXPECT_EQ(ErrorRecordFromMessage(std::string("Render failed: ") + error.what()).category,
              ToErrorRecord(error).category)
        << "prefixed: " << error.what();
  }
}

// The test switch of the Vulkan fatal conditions (#1301): a fault fires for its category only,
// for the given number of calls.
TEST(VulkanTestFaultTest, FaultFiresForItsCategoryAndCount) {
  ClearVulkanTestFault();
  EXPECT_FALSE(ActiveVulkanTestFault().has_value());
  EXPECT_FALSE(ConsumeVulkanTestFault(ErrorCategory::DeviceLost));

  SetVulkanTestFault(ErrorCategory::DeviceLost, 2);
  EXPECT_EQ(ActiveVulkanTestFault(), ErrorCategory::DeviceLost);
  EXPECT_FALSE(ConsumeVulkanTestFault(ErrorCategory::OutOfDeviceMemory));
  EXPECT_TRUE(ConsumeVulkanTestFault(ErrorCategory::DeviceLost));
  EXPECT_TRUE(ConsumeVulkanTestFault(ErrorCategory::DeviceLost));
  EXPECT_FALSE(ConsumeVulkanTestFault(ErrorCategory::DeviceLost));

  SetVulkanTestFault(ErrorCategory::OutOfDeviceMemory);
  for (int call = 0; call < 5; ++call) {
    EXPECT_TRUE(ConsumeVulkanTestFault(ErrorCategory::OutOfDeviceMemory));
  }
  ClearVulkanTestFault();
  EXPECT_FALSE(ConsumeVulkanTestFault(ErrorCategory::OutOfDeviceMemory));
}

}  // namespace
}  // namespace alcedo::vulkan

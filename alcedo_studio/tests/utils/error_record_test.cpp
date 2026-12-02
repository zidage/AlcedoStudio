//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// The error record of a backend error and the rule that selects its display position (#1299).

#include "utils/diagnostics/error_record.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <vector>

namespace alcedo {
namespace {

TEST(ErrorRecordTest, VulkanDeviceLostTextGivesBackendRecordWithoutRetry) {
  const std::string message = "vkQueueSubmit (pipeline queue) failed: VK_ERROR_DEVICE_LOST (-4)";
  const ErrorRecord record  = ErrorRecordFromMessage(message);
  EXPECT_EQ(record.category, ErrorCategory::DeviceLost);
  EXPECT_EQ(record.scope, ErrorScope::Backend);
  EXPECT_FALSE(record.retry_possible);
  EXPECT_EQ(record.actions, (std::vector{ErrorAction::UseOtherBackend, ErrorAction::CopyDetails}));
  EXPECT_EQ(record.detail, message);
}

TEST(ErrorRecordTest, VulkanTextAfterCallerPrefixKeepsItsCategory) {
  // The thumbnail service and the scheduler put text before the exception text.
  const ErrorRecord record = ErrorRecordFromMessage(
      "Thumbnail render failed: vkCreateComputePipelines (lmmse_demosaic) failed: "
      "VK_ERROR_INITIALIZATION_FAILED (-3)");
  EXPECT_EQ(record.category, ErrorCategory::PipelineCompileFailed);
  EXPECT_EQ(record.scope, ErrorScope::Backend);
}

TEST(ErrorRecordTest, VulkanOutOfDeviceMemoryIsFunctionRecordWithRetry) {
  const ErrorRecord record =
      ErrorRecordFromMessage("vmaCreateImage failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (-2)");
  EXPECT_EQ(record.category, ErrorCategory::OutOfDeviceMemory);
  EXPECT_EQ(record.scope, ErrorScope::Function);
  EXPECT_TRUE(record.retry_possible);
  EXPECT_EQ(record.actions, (std::vector{ErrorAction::Retry, ErrorAction::CopyDetails}));
}

TEST(ErrorRecordTest, VulkanResultMappingUsesTheOperation) {
  EXPECT_EQ(ErrorCategoryForVulkanResult("vkCreateDevice (Intel(R) Iris(R) Xe Graphics)",
                                         "VK_ERROR_INITIALIZATION_FAILED"),
            ErrorCategory::DeviceCreateFailed);
  EXPECT_EQ(ErrorCategoryForVulkanResult("vkCreateInstance", "VK_ERROR_INCOMPATIBLE_DRIVER"),
            ErrorCategory::DeviceCreateFailed);
  EXPECT_EQ(ErrorCategoryForVulkanResult("vkCreateShaderModule (lmmse.spv)",
                                         "VK_ERROR_INVALID_SHADER_NV"),
            ErrorCategory::PipelineCompileFailed);
  EXPECT_EQ(ErrorCategoryForVulkanResult("vkCreateDevice (display device)", "VK_ERROR_DEVICE_LOST"),
            ErrorCategory::DeviceLost);
  EXPECT_EQ(ErrorCategoryForVulkanResult("vkCreateImageView", "VK_ERROR_OUT_OF_HOST_MEMORY"),
            ErrorCategory::OutOfHostMemory);
  EXPECT_EQ(ErrorCategoryForVulkanResult("vkResetFences", "VK_ERROR_UNKNOWN"),
            ErrorCategory::GpuCallFailed);
}

TEST(ErrorRecordTest, KernelModuleAndInventoryTextsGiveKernelMissing) {
  for (const std::string& message : {
           std::string("Vulkan: cannot read the kernel module C:/bin/vulkan/lmmse.spv"),
           std::string("Render failed: Vulkan: the kernel lmmse_interpolate is not in the kernel "
                       "inventory. Kernel folder: C:/bin/vulkan. Searched folders: C:/bin/vulkan."),
           std::string("Vulkan: cannot read the kernel inventory C:/bin/vulkan/lmmse.inventory"),
           std::string("Vulkan: the kernel name lmmse_interpolate is in lmmse.inventory and in "
                       "demosaic.inventory of C:/bin/vulkan; a kernel name must be unique."),
           std::string("Vulkan: the file is not a SPIR-V module (no SPIR-V magic number). "
                       "Module: C:/bin/vulkan/lmmse.spv"),
           std::string("Vulkan: the SPIR-V module has an instruction with a wrong word count at "
                       "word 5. Module: C:/bin/vulkan/lmmse.spv"),
       }) {
    const ErrorRecord record = ErrorRecordFromMessage(message);
    EXPECT_EQ(record.category, ErrorCategory::KernelMissing) << message;
    EXPECT_EQ(record.scope, ErrorScope::Backend) << message;
    EXPECT_FALSE(record.retry_possible) << message;
  }
}

TEST(ErrorRecordTest, AiDenoiseTextGivesItsKindCategory) {
  const ErrorRecord missing =
      ErrorRecordFromMessage("AI Denoise error (model_not_installed): the graph file is absent");
  EXPECT_EQ(missing.category, ErrorCategory::AiDenoiseModelNotInstalled);
  EXPECT_EQ(missing.scope, ErrorScope::Function);
  const ErrorRecord sensor =
      ErrorRecordFromMessage("AI Denoise error (sensor_not_supported): X-Trans");
  EXPECT_EQ(sensor.category, ErrorCategory::AiDenoiseSensorNotSupported);
  EXPECT_EQ(sensor.scope, ErrorScope::Photo);
}

TEST(ErrorRecordTest, ColorTransformTextGivesPhotoRecord) {
  const ErrorRecord record = ErrorRecordFromMessage(
      "ExecuteVulkanCameraColor: Develop color transform failed (singular_camera_matrix): "
      "singular camera matrix");
  EXPECT_EQ(record.category, ErrorCategory::ColorTransformFailed);
  EXPECT_EQ(record.scope, ErrorScope::Photo);
}

TEST(ErrorRecordTest, UnknownTextTakesTheScopeOfTheReportingPath) {
  const ErrorRecord function_record = ErrorRecordFromMessage("LibRaw: unsupported file format");
  EXPECT_EQ(function_record.category, ErrorCategory::Unclassified);
  EXPECT_EQ(function_record.scope, ErrorScope::Function);
  EXPECT_EQ(function_record.actions, (std::vector{ErrorAction::CopyDetails}));

  const ErrorRecord photo_record =
      ErrorRecordFromMessage("LibRaw: unsupported file format", ErrorScope::Photo);
  EXPECT_EQ(photo_record.category, ErrorCategory::Unclassified);
  EXPECT_EQ(photo_record.scope, ErrorScope::Photo);
}

TEST(ErrorRecordTest, ExceptionConversionReadsWhatText) {
  const std::runtime_error error("vkWaitForFences failed: VK_ERROR_DEVICE_LOST (-4)");
  EXPECT_EQ(ErrorRecordFromException(error), ErrorRecordFromMessage(error.what()));
}

TEST(ErrorRecordTest, DisplayPositionFollowsTheScope) {
  EXPECT_EQ(ErrorDisplayPositionForScope(ErrorScope::Photo), ErrorDisplayPosition::OnPhoto);
  EXPECT_EQ(ErrorDisplayPositionForScope(ErrorScope::Function),
            ErrorDisplayPosition::TaskOrServiceMessage);
  EXPECT_EQ(ErrorDisplayPositionForScope(ErrorScope::Backend), ErrorDisplayPosition::BackendDialog);
}

TEST(ErrorRecordTest, CategoryTokensAreStableAndRoundTrip) {
  EXPECT_EQ(ErrorCategoryToken(ErrorCategory::KernelMissing), "kernel_missing");
  EXPECT_EQ(ErrorCategoryToken(ErrorCategory::OutOfDeviceMemory), "out_of_device_memory");
  EXPECT_EQ(ErrorCategoryToken(ErrorCategory::DeviceLost), "device_lost");
  EXPECT_EQ(ErrorCategoryToken(ErrorCategory::DeviceCreateFailed), "device_create_failed");
  EXPECT_EQ(ErrorCategoryToken(ErrorCategory::PreviousSessionCrashed), "previous_session_crashed");
  for (const auto category :
       {ErrorCategory::Unclassified, ErrorCategory::KernelMissing,
        ErrorCategory::PipelineCompileFailed, ErrorCategory::DeviceCreateFailed,
        ErrorCategory::DeviceLost, ErrorCategory::OutOfDeviceMemory, ErrorCategory::OutOfHostMemory,
        ErrorCategory::GpuCallFailed, ErrorCategory::PreviousSessionCrashed,
        ErrorCategory::StartCheckFailed, ErrorCategory::AiDenoiseModelNotInstalled,
        ErrorCategory::AiDenoiseDeviceTooSlow, ErrorCategory::AiDenoiseRunFailed,
        ErrorCategory::AiDenoiseSensorNotSupported, ErrorCategory::ColorTransformFailed}) {
    EXPECT_EQ(ErrorCategoryFromToken(ErrorCategoryToken(category)), category);
  }
  EXPECT_FALSE(ErrorCategoryFromToken("no_such_category").has_value());
}

TEST(ErrorRecordTest, LogLineStartsWithTheCategoryKey) {
  const ErrorRecord record = MakeErrorRecord(ErrorCategory::DeviceLost, "lost");
  EXPECT_EQ(ErrorRecordLogLine(record),
            "error_record category=device_lost scope=backend retry=no detail=lost");
}

}  // namespace
}  // namespace alcedo

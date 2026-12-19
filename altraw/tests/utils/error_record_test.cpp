//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// The error record of a backend error and the rule that selects its display position (#1299).

#include "utils/diagnostics/error_record.hpp"

#include <gtest/gtest.h>

#include <stdexcept>
#include <string>
#include <vector>

namespace altraw {
namespace {

TEST(ErrorRecordTest, VulkanDeviceLostTextGivesBackendRecordWithoutRetry) {
  const std::string message = "vkQueueSubmit (pipeline queue) failed: VK_ERROR_DEVICE_LOST (-4)";
  const ErrorRecord record  = ErrorRecordFromMessage(message);
  EXPECT_EQ(record.category, ErrorCategory::DeviceLost);
  EXPECT_EQ(record.scope, ErrorScope::Backend);
  EXPECT_FALSE(record.retry_possible);
  EXPECT_EQ(record.actions, (std::vector{ErrorAction::Quit, ErrorAction::CopyDetails}));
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

// #1615: the limit of the transient arena is device memory, so its error has the retry of #1301.
TEST(ErrorRecordTest, TransientBudgetTextIsOutOfDeviceMemory) {
  const ErrorRecord record = ErrorRecordFromMessage(
      "Render failed: TransientBufferArena: allocation would exceed transient budget: "
      "requested=732954624 used=3221225472 capacity=3221225472 slabs=5");
  EXPECT_EQ(record.category, ErrorCategory::OutOfDeviceMemory);
  EXPECT_EQ(record.scope, ErrorScope::Function);
  EXPECT_TRUE(record.retry_possible);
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
  // The category of the Vulkan session marker is gone (#1410): its token reads as no category.
  EXPECT_FALSE(ErrorCategoryFromToken("previous_session_crashed").has_value());
  for (const auto category : {ErrorCategory::Unclassified,
                              ErrorCategory::KernelMissing,
                              ErrorCategory::PipelineCompileFailed,
                              ErrorCategory::DeviceCreateFailed,
                              ErrorCategory::DeviceLost,
                              ErrorCategory::OutOfDeviceMemory,
                              ErrorCategory::OutOfHostMemory,
                              ErrorCategory::GpuCallFailed,
                              ErrorCategory::StartCheckFailed,
                              ErrorCategory::AiDenoiseModelNotInstalled,
                              ErrorCategory::AiDenoiseDeviceTooSlow,
                              ErrorCategory::AiDenoiseRunFailed,
                              ErrorCategory::AiDenoiseSensorNotSupported,
                              ErrorCategory::ColorTransformFailed,
                              ErrorCategory::SourceFileMissing,
                              ErrorCategory::ExportFailed,
                              ErrorCategory::FileWriteFailed,
                              ErrorCategory::ImportFailed,
                              ErrorCategory::ImportFilesFailed,
                              ErrorCategory::ProjectSaveFailed,
                              ErrorCategory::AiRuntimeUnavailable,
                              ErrorCategory::AiMaskFailed,
                              ErrorCategory::SemanticLabelsFailed,
                              ErrorCategory::PackageCheckFailed,
                              ErrorCategory::PackageInstallFailed,
                              ErrorCategory::PackageRemoveFailed,
                              ErrorCategory::MountFolderUnreachable,
                              ErrorCategory::MountOperationRefused,
                              ErrorCategory::StorageFailed,
                              ErrorCategory::ProjectFileUnreadable,
                              ErrorCategory::ProjectRowsSkipped}) {
    EXPECT_EQ(ErrorCategoryFromToken(ErrorCategoryToken(category)), category);
  }
  EXPECT_FALSE(ErrorCategoryFromToken("no_such_category").has_value());
}

// #1301: the renderer runs an out of device memory render one more time after the cache release.
// A full-size render that fails again keeps the function scope and its Retry; the smallest preview
// size gives the backend scope.
TEST(ErrorRecordTest, SmallestRenderOutOfDeviceMemoryHasTheBackendScope) {
  const std::string memory_limit =
      "VulkanBackend::CreateTexture2D failed: VK_ERROR_OUT_OF_DEVICE_MEMORY (memory limit): "
      "715000000 bytes are above the memory limit";
  const ErrorRecord full_size = ErrorRecordFromMessage("Render failed: " + memory_limit);
  EXPECT_EQ(full_size.category, ErrorCategory::OutOfDeviceMemory);
  EXPECT_EQ(full_size.scope, ErrorScope::Function);
  EXPECT_TRUE(full_size.retry_possible);
  EXPECT_EQ(full_size.actions, (std::vector{ErrorAction::Retry, ErrorAction::CopyDetails}));

  const std::string smallest = memory_limit + std::string(kSmallestRenderOutOfDeviceMemoryText);
  const ErrorRecord record   = ErrorRecordFromMessage(smallest, ErrorScope::Photo);
  EXPECT_EQ(record.category, ErrorCategory::OutOfDeviceMemory);
  EXPECT_EQ(record.scope, ErrorScope::Backend);
  EXPECT_FALSE(record.retry_possible);
  EXPECT_EQ(record.actions, (std::vector{ErrorAction::Quit, ErrorAction::CopyDetails}));
  EXPECT_EQ(record.detail, smallest);
}

// #1301: a backend that cannot start gives a backend record; a start text without a VkResult is
// device_create_failed, a missing kernel stays kernel_missing.
TEST(ErrorRecordTest, BackendStartFailureIsADeviceCreationFailure) {
  for (const std::string& error :
       {std::string("no Vulkan device matches ALCEDO_VULKAN_DEVICE=no-such-device"),
        std::string("QVulkanInstance::create failed for the Vulkan instance of AltRaw"),
        std::string("CUDA adapter discovery failed"),
        std::string("vkCreateDevice (display device, Intel(R) Iris(R) Xe Graphics) failed: "
                    "VK_ERROR_EXTENSION_NOT_PRESENT (-7)"),
        std::string("vkQueueSubmit2 failed: VK_ERROR_DEVICE_LOST (-4)")}) {
    const ErrorRecord record = ErrorRecordForBackendStartFailure(error);
    EXPECT_EQ(record.category, ErrorCategory::DeviceCreateFailed) << error;
    EXPECT_EQ(record.scope, ErrorScope::Backend) << error;
    EXPECT_EQ(record.detail, error);
  }
  EXPECT_EQ(ErrorRecordForBackendStartFailure(
                "Vulkan: cannot read the kernel inventory C:/bin/vulkan/a.kernels")
                .category,
            ErrorCategory::KernelMissing);
  EXPECT_EQ(ErrorRecordForBackendStartFailure(
                "vkCreateComputePipelines (lmmse_interpolate) failed: "
                "VK_ERROR_INITIALIZATION_FAILED (-3)")
                .category,
            ErrorCategory::PipelineCompileFailed);
}

// #1304: a path with its own category keeps a known text in its category (a backend error opens
// the dialog from every path) and gives its own category to another text.
TEST(ErrorRecordTest, FromMessageOrUsesTheFallbackForAnUnknownTextOnly) {
  const ErrorRecord lost = ErrorRecordFromMessageOr(
      "AI Mask: vkQueueSubmit2 failed: VK_ERROR_DEVICE_LOST (-4)", ErrorCategory::AiMaskFailed);
  EXPECT_EQ(lost.category, ErrorCategory::DeviceLost);
  EXPECT_EQ(lost.scope, ErrorScope::Backend);

  const ErrorRecord other = ErrorRecordFromMessageOr("The segmentation sidecar is not running",
                                                     ErrorCategory::AiMaskFailed);
  EXPECT_EQ(other.category, ErrorCategory::AiMaskFailed);
  EXPECT_EQ(other.scope, ErrorScope::Function);
  EXPECT_TRUE(other.retry_possible);
  EXPECT_EQ(other.detail, "The segmentation sidecar is not running");
}

TEST(ErrorRecordTest, LogLineStartsWithTheCategoryKey) {
  const ErrorRecord record = MakeErrorRecord(ErrorCategory::DeviceLost, "lost");
  EXPECT_EQ(ErrorRecordLogLine(record),
            "error_record category=device_lost scope=backend retry=no detail=lost");
}

}  // namespace
}  // namespace altraw

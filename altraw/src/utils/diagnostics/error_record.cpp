//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "utils/diagnostics/error_record.hpp"

#include <array>
#include <initializer_list>
#include <utility>

namespace altraw {
namespace {

struct CategoryRow {
  ErrorCategory    category;
  std::string_view token;
  ErrorScope       scope;
  bool             retry_possible;
};

// The one table of the token, the scope, and the retry of each category (MakeErrorRecord).
constexpr std::array kCategoryRows{
    CategoryRow{ErrorCategory::Unclassified, "unclassified", ErrorScope::Function, false},
    CategoryRow{ErrorCategory::KernelMissing, "kernel_missing", ErrorScope::Backend, false},
    CategoryRow{ErrorCategory::PipelineCompileFailed, "pipeline_compile_failed",
                ErrorScope::Backend, false},
    CategoryRow{ErrorCategory::DeviceCreateFailed, "device_create_failed", ErrorScope::Backend,
                false},
    CategoryRow{ErrorCategory::DeviceLost, "device_lost", ErrorScope::Backend, false},
    CategoryRow{ErrorCategory::OutOfDeviceMemory, "out_of_device_memory", ErrorScope::Function,
                true},
    CategoryRow{ErrorCategory::OutOfHostMemory, "out_of_host_memory", ErrorScope::Function, true},
    CategoryRow{ErrorCategory::GpuCallFailed, "gpu_call_failed", ErrorScope::Function, false},
    CategoryRow{ErrorCategory::StartCheckFailed, "start_check_failed", ErrorScope::Backend, false},
    CategoryRow{ErrorCategory::AiDenoiseModelNotInstalled, "ai_denoise_model_not_installed",
                ErrorScope::Function, false},
    CategoryRow{ErrorCategory::AiDenoiseDeviceTooSlow, "ai_denoise_device_too_slow",
                ErrorScope::Function, false},
    CategoryRow{ErrorCategory::AiDenoiseRunFailed, "ai_denoise_run_failed", ErrorScope::Function,
                false},
    CategoryRow{ErrorCategory::AiDenoiseSensorNotSupported, "ai_denoise_sensor_not_supported",
                ErrorScope::Photo, false},
    CategoryRow{ErrorCategory::ColorTransformFailed, "color_transform_failed", ErrorScope::Photo,
                false},
    CategoryRow{ErrorCategory::SourceFileMissing, "source_file_missing", ErrorScope::Photo, false},
    CategoryRow{ErrorCategory::ExportFailed, "export_failed", ErrorScope::Function, true},
    CategoryRow{ErrorCategory::FileWriteFailed, "file_write_failed", ErrorScope::Function, true},
    CategoryRow{ErrorCategory::ImportFailed, "import_failed", ErrorScope::Function, true},
    CategoryRow{ErrorCategory::ImportFilesFailed, "import_files_failed", ErrorScope::Function,
                false},
    CategoryRow{ErrorCategory::ProjectSaveFailed, "project_save_failed", ErrorScope::Function,
                true},
    CategoryRow{ErrorCategory::AiRuntimeUnavailable, "ai_runtime_unavailable", ErrorScope::Function,
                true},
    CategoryRow{ErrorCategory::AiMaskFailed, "ai_mask_failed", ErrorScope::Function, true},
    CategoryRow{ErrorCategory::SemanticLabelsFailed, "semantic_labels_failed", ErrorScope::Function,
                true},
    CategoryRow{ErrorCategory::PackageCheckFailed, "package_check_failed", ErrorScope::Function,
                true},
    CategoryRow{ErrorCategory::PackageInstallFailed, "package_install_failed", ErrorScope::Function,
                true},
    CategoryRow{ErrorCategory::PackageRemoveFailed, "package_remove_failed", ErrorScope::Function,
                true},
    CategoryRow{ErrorCategory::MountFolderUnreachable, "mount_folder_unreachable",
                ErrorScope::Function, true},
    CategoryRow{ErrorCategory::MountOperationRefused, "mount_operation_refused",
                ErrorScope::Function, false},
    CategoryRow{ErrorCategory::StorageFailed, "storage_failed", ErrorScope::Function, true},
    CategoryRow{ErrorCategory::ProjectFileUnreadable, "project_file_unreadable",
                ErrorScope::Function, false},
    CategoryRow{ErrorCategory::ProjectRowsSkipped, "project_rows_skipped", ErrorScope::Function,
                false},
};

/// The text of `TransientBufferArena::AppendSlab` for a slab above the limit of the arena.
constexpr std::string_view kTransientBudgetText = "allocation would exceed transient budget";

auto RowOf(ErrorCategory category) -> const CategoryRow& {
  for (const auto& row : kCategoryRows) {
    if (row.category == category) {
      return row;
    }
  }
  return kCategoryRows.front();
}

auto StartsWith(std::string_view text, std::string_view prefix) -> bool {
  return text.substr(0, prefix.size()) == prefix;
}

auto Contains(std::string_view text, std::string_view part) -> bool {
  return text.find(part) != std::string_view::npos;
}

// `VulkanError::what()` is `<operation> failed: <VkResult name> (<value>)`; an unlisted value
// has the name `VkResult (unlisted value)`. Finds the last ` failed: Vk` or ` failed: VK` in
// @p message and returns the operation and the result name; the operation starts after the last
// `: ` before it, so a caller prefix such as `Render failed: ` is not part of it.
struct VulkanErrorText {
  std::string_view operation;
  std::string_view result_name;
};

auto FindVulkanErrorText(std::string_view message) -> std::optional<VulkanErrorText> {
  constexpr std::string_view kFailed = " failed: ";
  std::size_t                failed  = std::string_view::npos;
  for (const std::string_view marker : {" failed: VK_", " failed: VkResult"}) {
    const auto position = message.rfind(marker);
    if (position != std::string_view::npos &&
        (failed == std::string_view::npos || position > failed)) {
      failed = position;
    }
  }
  if (failed == std::string_view::npos) {
    return std::nullopt;
  }
  const auto name_start = failed + kFailed.size();
  auto       name_end   = name_start;
  while (name_end < message.size() &&
         (message[name_end] == '_' || (message[name_end] >= 'A' && message[name_end] <= 'Z') ||
          (message[name_end] >= 'a' && message[name_end] <= 'z') ||
          (message[name_end] >= '0' && message[name_end] <= '9'))) {
    ++name_end;
  }
  const auto head      = message.substr(0, failed);
  const auto separator = head.rfind(": ");
  const auto operation = separator == std::string_view::npos ? head : head.substr(separator + 2);
  return VulkanErrorText{operation, message.substr(name_start, name_end - name_start)};
}

// The texts of the kernel module and kernel inventory errors of the Vulkan shader module
// registry and the kernel inventory (vulkan/vulkan_shader_module_registry.cpp,
// vulkan/vulkan_kernel_inventory.cpp).
constexpr std::array<std::string_view, 10> kKernelMissingTexts{
    "Vulkan: cannot read the kernel module ",
    "Vulkan: malformed kernel inventory line ",
    "Vulkan: the kernel name ",
    "Vulkan: the file is not a SPIR-V module",
    "Vulkan: a SPIR-V entry point name has no end",
    "Vulkan: the SPIR-V module has an instruction with a wrong word count",
    "Vulkan: the kernel module ",
    " is not in the kernel inventory.",
    "Vulkan: cannot read the kernel inventory ",
    "Vulkan: cannot list the kernel folder ",
};

// `AiDenoiseError::what()` (edit/input/ai_denoise_error.hpp). The tokens are those of
// AiDenoiseErrorKindToken; this library does not link the editor input library.
constexpr std::string_view kAiDenoiseMarker = "AI Denoise error (";

auto AiDenoiseCategory(std::string_view message) -> std::optional<ErrorCategory> {
  const auto marker = message.find(kAiDenoiseMarker);
  if (marker == std::string_view::npos) {
    return std::nullopt;
  }
  const auto token_start = marker + kAiDenoiseMarker.size();
  const auto token_end   = message.find("): ", token_start);
  if (token_end == std::string_view::npos) {
    return std::nullopt;
  }
  const auto token = message.substr(token_start, token_end - token_start);
  if (token == "model_not_installed") return ErrorCategory::AiDenoiseModelNotInstalled;
  if (token == "device_too_slow") return ErrorCategory::AiDenoiseDeviceTooSlow;
  if (token == "run_failed") return ErrorCategory::AiDenoiseRunFailed;
  if (token == "sensor_not_supported") return ErrorCategory::AiDenoiseSensorNotSupported;
  return std::nullopt;
}

// `ColorTransformFailureMessage` (edit/graph/develop_color_transform.hpp).
constexpr std::string_view kColorTransformMarker = "Develop color transform failed (";

}  // namespace

auto operator==(const ErrorRecord& a, const ErrorRecord& b) -> bool {
  return a.category == b.category && a.scope == b.scope && a.retry_possible == b.retry_possible &&
         a.actions == b.actions && a.detail == b.detail;
}

auto ErrorCategoryToken(ErrorCategory category) -> std::string_view {
  return RowOf(category).token;
}

auto ErrorCategoryFromToken(std::string_view token) -> std::optional<ErrorCategory> {
  for (const auto& row : kCategoryRows) {
    if (row.token == token) {
      return row.category;
    }
  }
  return std::nullopt;
}

auto ErrorScopeToken(ErrorScope scope) -> std::string_view {
  switch (scope) {
    case ErrorScope::Photo:
      return "photo";
    case ErrorScope::Function:
      return "function";
    case ErrorScope::Backend:
      return "backend";
  }
  return "function";
}

auto ErrorActionToken(ErrorAction action) -> std::string_view {
  switch (action) {
    case ErrorAction::Retry:
      return "retry";
    case ErrorAction::Quit:
      return "quit";
    case ErrorAction::CopyDetails:
      return "copy_details";
  }
  return "copy_details";
}

auto MakeErrorRecord(ErrorCategory category, std::string detail) -> ErrorRecord {
  const auto& row = RowOf(category);
  ErrorRecord record;
  record.category       = category;
  record.scope          = row.scope;
  record.retry_possible = row.retry_possible;
  record.detail         = std::move(detail);
  if (row.retry_possible) {
    record.actions.push_back(ErrorAction::Retry);
  }
  if (row.scope == ErrorScope::Backend) {
    record.actions.push_back(ErrorAction::Quit);
  }
  record.actions.push_back(ErrorAction::CopyDetails);
  return record;
}

auto ErrorCategoryForVulkanResult(std::string_view operation, std::string_view result_name)
    -> ErrorCategory {
  if (result_name == "VK_ERROR_DEVICE_LOST") {
    return ErrorCategory::DeviceLost;
  }
  if (result_name == "VK_ERROR_OUT_OF_DEVICE_MEMORY") {
    return ErrorCategory::OutOfDeviceMemory;
  }
  if (result_name == "VK_ERROR_OUT_OF_HOST_MEMORY") {
    return ErrorCategory::OutOfHostMemory;
  }
  if (StartsWith(operation, "vkCreateDevice") || StartsWith(operation, "vkCreateInstance") ||
      StartsWith(operation, "volkInitialize")) {
    return ErrorCategory::DeviceCreateFailed;
  }
  if (StartsWith(operation, "vkCreateComputePipelines") ||
      StartsWith(operation, "vkCreateShaderModule")) {
    return ErrorCategory::PipelineCompileFailed;
  }
  return ErrorCategory::GpuCallFailed;
}

auto ErrorRecordFromMessage(std::string_view message, ErrorScope unclassified_scope)
    -> ErrorRecord {
  std::string detail(message);
  if (const auto ai_denoise = AiDenoiseCategory(message)) {
    return MakeErrorRecord(*ai_denoise, std::move(detail));
  }
  if (const auto vulkan = FindVulkanErrorText(message)) {
    auto record = MakeErrorRecord(
        ErrorCategoryForVulkanResult(vulkan->operation, vulkan->result_name), std::move(detail));
    if (record.category == ErrorCategory::OutOfDeviceMemory &&
        Contains(message, kSmallestRenderOutOfDeviceMemoryText)) {
      // The smallest render failed after the cache release: the backend renders no photo (#1301).
      record.scope          = ErrorScope::Backend;
      record.retry_possible = false;
      record.actions        = {ErrorAction::Quit, ErrorAction::CopyDetails};
    }
    return record;
  }
  if (Contains(message, kTransientBudgetText)) {
    // The transient arena refused a slab above its limit (#1615): device memory, as the limit of
    // the backend.
    return MakeErrorRecord(ErrorCategory::OutOfDeviceMemory, std::move(detail));
  }
  for (const auto text : kKernelMissingTexts) {
    if (Contains(message, text)) {
      return MakeErrorRecord(ErrorCategory::KernelMissing, std::move(detail));
    }
  }
  if (Contains(message, kColorTransformMarker)) {
    return MakeErrorRecord(ErrorCategory::ColorTransformFailed, std::move(detail));
  }
  auto record  = MakeErrorRecord(ErrorCategory::Unclassified, std::move(detail));
  record.scope = unclassified_scope;
  return record;
}

auto ErrorRecordFromMessageOr(std::string_view message, ErrorCategory fallback) -> ErrorRecord {
  ErrorRecord record = ErrorRecordFromMessage(message);
  if (record.category != ErrorCategory::Unclassified) {
    return record;
  }
  return MakeErrorRecord(fallback, std::string(message));
}

auto ErrorRecordFromException(const std::exception& error, ErrorScope unclassified_scope)
    -> ErrorRecord {
  return ErrorRecordFromMessage(error.what(), unclassified_scope);
}

auto ErrorRecordForBackendStartFailure(std::string_view error) -> ErrorRecord {
  auto category = ErrorRecordFromMessage(error).category;
  if (category != ErrorCategory::KernelMissing &&
      category != ErrorCategory::PipelineCompileFailed) {
    category = ErrorCategory::DeviceCreateFailed;
  }
  return MakeErrorRecord(category, std::string(error));
}

auto ErrorDisplayPositionForScope(ErrorScope scope) -> ErrorDisplayPosition {
  switch (scope) {
    case ErrorScope::Photo:
      return ErrorDisplayPosition::OnPhoto;
    case ErrorScope::Function:
      return ErrorDisplayPosition::TaskOrServiceMessage;
    case ErrorScope::Backend:
      return ErrorDisplayPosition::BackendDialog;
  }
  return ErrorDisplayPosition::TaskOrServiceMessage;
}

auto ErrorRecordLogLine(const ErrorRecord& record) -> std::string {
  std::string line = "error_record category=";
  line += ErrorCategoryToken(record.category);
  line += " scope=";
  line += ErrorScopeToken(record.scope);
  line += " retry=";
  line += record.retry_possible ? "yes" : "no";
  line += " detail=";
  line += record.detail;
  return line;
}

}  // namespace altraw

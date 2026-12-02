//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace alcedo {

/**
 * @brief The stable code of an error record (#1299). The token of each value (@ref
 *        ErrorCategoryToken) is the key of the log line, of the `data.category` member of an
 *        automation error answer, and of the once-per-session rule of the backend error dialog.
 *
 * Append new values; a token never changes once it is in a release.
 */
enum class ErrorCategory : std::uint8_t {
  /// An error text that no conversion recognizes.
  Unclassified,
  /// A Vulkan kernel module or its inventory entry is absent or cannot be loaded.
  KernelMissing,
  /// The driver cannot create a compute pipeline or a shader module.
  PipelineCompileFailed,
  /// The Vulkan loader, instance, or device cannot be created.
  DeviceCreateFailed,
  /// `VK_ERROR_DEVICE_LOST` during a session.
  DeviceLost,
  /// `VK_ERROR_OUT_OF_DEVICE_MEMORY`.
  OutOfDeviceMemory,
  /// `VK_ERROR_OUT_OF_HOST_MEMORY`.
  OutOfHostMemory,
  /// Another failed Vulkan call.
  GpuCallFailed,
  /// The last Vulkan session ended without a clean exit (#1303).
  PreviousSessionCrashed,
  /// The Vulkan start check in a child process failed (#1302).
  StartCheckFailed,
  /// AI Denoise: the model is not in the model folder.
  AiDenoiseModelNotInstalled,
  /// AI Denoise: the projected time of a photo is above the limit of the device.
  AiDenoiseDeviceTooSlow,
  /// AI Denoise: the runtime failed.
  AiDenoiseRunFailed,
  /// AI Denoise: the photo is not a Bayer RAW file.
  AiDenoiseSensorNotSupported,
  /// The Develop color transform of a photo cannot be resolved (`ColorTransformError`).
  ColorTransformFailed,
  /// The photo is not in the project, or its source file does not exist (#1304).
  SourceFileMissing,
  /// Export: a photo cannot be exported for a reason that no other category names (#1304).
  ExportFailed,
  /// An output file cannot be prepared, encoded, checked, or moved to its place (#1304).
  FileWriteFailed,
  /// Import: the import cannot start or cannot finish (#1304).
  ImportFailed,
  /// Import: files of an import cannot be read; the detail lists them (#1304).
  ImportFilesFailed,
  /// The project state or the project package cannot be saved (#1304).
  ProjectSaveFailed,
  /// The AI sidecar runtime cannot start, or its models cannot be loaded (#1304).
  AiRuntimeUnavailable,
  /// AI Mask: a step, the analysis image, the preview, or the commit failed (#1304).
  AiMaskFailed,
  /// Semantic labels: the generation or the model activation failed (#1304).
  SemanticLabelsFailed,
  /// LUT and AI model packages: the signed feed cannot be fetched or verified (#1304).
  PackageCheckFailed,
  /// LUT and AI model packages: a download or an installation failed (#1304).
  PackageInstallFailed,
  /// LUT and AI model packages: a removal failed (#1304).
  PackageRemoveFailed,
  /// Mounted folders: the folder of a mount command cannot be reached (#1304).
  MountFolderUnreachable,
  /// Mounted folders: a mount command is refused, for example a nested mount (#1304).
  MountOperationRefused,
  /// The project storage cannot store a change, for example of a mount scan (#1304).
  StorageFailed,
  /// The project file of the Welcome preview is missing or damaged (#1304).
  ProjectFileUnreadable,
};

/// The part of the application that an error stops. The scope selects the display position.
enum class ErrorScope : std::uint8_t {
  /// One photo: the thumbnail icon or the editor viewport alert.
  Photo,
  /// One function or one task: the task list entry or the service message.
  Function,
  /// The GPU backend: the backend error dialog, one time for each category in a session.
  Backend,
};

/// A control that the UI can show for a record, in the order of the record.
enum class ErrorAction : std::uint8_t {
  /// Run the failed work again.
  Retry,
  /// Start the application again on another backend (#1300).
  UseOtherBackend,
  /// Copy the detail text to the clipboard.
  CopyDetails,
};

/**
 * @brief One error of the backend on its way to the UI (#1299).
 *
 * The record holds facts only: what failed, what part it stops, and what the user can do. It does
 * not name a UI element; @ref ErrorDisplayPositionForScope selects the display position from the
 * scope. The existing exception classes stay; each one has a conversion to this record at the
 * boundary to the UI.
 */
struct ErrorRecord {
  ErrorCategory            category       = ErrorCategory::Unclassified;
  ErrorScope               scope          = ErrorScope::Function;
  /// A second try of the same work can succeed.
  bool                     retry_possible = false;
  std::vector<ErrorAction> actions;
  /// The original error text, for the log and for Copy Details.
  std::string              detail;
};

auto               operator==(const ErrorRecord& a, const ErrorRecord& b) -> bool;

/// The token of @p category, for example `device_lost`.
[[nodiscard]] auto ErrorCategoryToken(ErrorCategory category) -> std::string_view;
/// The category of @p token, or std::nullopt for an unknown token.
[[nodiscard]] auto ErrorCategoryFromToken(std::string_view token) -> std::optional<ErrorCategory>;
/// The token of @p scope: `photo`, `function`, or `backend`.
[[nodiscard]] auto ErrorScopeToken(ErrorScope scope) -> std::string_view;
/// The token of @p action: `retry`, `use_other_backend`, or `copy_details`.
[[nodiscard]] auto ErrorActionToken(ErrorAction action) -> std::string_view;

/**
 * @brief The record of @p category with its scope, retry, and actions, and @p detail.
 *
 * This is the one table of the scope and the retry of each category:
 *
 * - backend, no retry: `kernel_missing`, `pipeline_compile_failed`, `device_create_failed`,
 *   `device_lost`, `previous_session_crashed`, `start_check_failed`;
 * - function, retry: `out_of_device_memory`, `out_of_host_memory`, `export_failed`,
 *   `file_write_failed`;
 * - function, no retry: `gpu_call_failed`, `ai_denoise_*` (except the sensor), `unclassified`;
 * - photo, no retry: `ai_denoise_sensor_not_supported`, `color_transform_failed`,
 *   `source_file_missing`.
 *
 * A backend record has the actions UseOtherBackend and CopyDetails; a record with a possible retry
 * starts with Retry; each record has CopyDetails.
 */
[[nodiscard]] auto MakeErrorRecord(ErrorCategory category, std::string detail) -> ErrorRecord;

/**
 * @brief True for a category that a start reports after it chose the fallback backend instead of
 *        Vulkan: `start_check_failed` (#1302) and `previous_session_crashed` (#1303).
 *
 * The session of such a record runs on the fallback backend, so the backend error dialog offers
 * Continue and Try Vulkan Again instead of Quit and Use <backend> and Restart.
 */
[[nodiscard]] auto IsStartFallbackCategory(ErrorCategory category) -> bool;

/**
 * @brief The category of a failed Vulkan call from its operation and the name of its `VkResult`.
 *
 * The one mapping of Vulkan results; `vulkan::ToErrorRecord` (vulkan/vulkan_result.hpp) and
 * @ref ErrorRecordFromMessage use it. @p operation is the first argument of `VulkanError`, for
 * example `vkCreateDevice (NVIDIA GeForce RTX 3080)`; @p result_name is for example
 * `VK_ERROR_DEVICE_LOST`.
 */
[[nodiscard]] auto ErrorCategoryForVulkanResult(std::string_view operation,
                                                std::string_view result_name) -> ErrorCategory;

/**
 * @brief The text that the renderer appends to an out of device memory error of a render at the
 *        smallest preview size after its second try (#1301).
 *
 * The renderer of a backend with a device memory limit releases its GPU caches after an out of
 * device memory error and runs the render one more time. When the second try of a render at the
 * smallest preview size (`DecodeRes::EIGHTH`, the 256 px thumbnail) fails so too, the backend
 * cannot render a photo: @ref ErrorRecordFromMessage gives the record of this text the backend
 * scope. A full-size render keeps the function scope and its Retry.
 */
inline constexpr std::string_view kSmallestRenderOutOfDeviceMemoryText =
    " (out of device memory at the smallest preview size after a release of the GPU caches)";

/**
 * @brief The record of an error that reaches the UI as text.
 *
 * The render scheduler, the render coordinator, the thumbnail service, and the export pass an
 * exception on as its `what()` text, sometimes after a prefix of their own. This conversion
 * reads the text of the exception classes that it knows anywhere in @p message:
 *
 * - `VulkanError`: `<operation> failed: <VkResult name> (<value>)`;
 * - the kernel module and kernel inventory errors of the Vulkan shader module registry;
 * - `AiDenoiseError`: `AI Denoise error (<kind token>): <text>`;
 * - the Develop color transform error: `Develop color transform failed (<token>)`.
 *
 * An `out_of_device_memory` record whose text has @ref kSmallestRenderOutOfDeviceMemoryText has
 * the backend scope, no retry, and the actions of a backend record.
 *
 * Other text gives an `unclassified` record with @p unclassified_scope: the reporting path knows
 * the part that its unknown errors stop (the thumbnail path and the editor render: the photo).
 * The detail is @p message.
 */
[[nodiscard]] auto ErrorRecordFromMessage(std::string_view message,
                                          ErrorScope unclassified_scope = ErrorScope::Function)
    -> ErrorRecord;

/**
 * @brief The record of an error text of a path that has its own category (#1304):
 *        @ref ErrorRecordFromMessage of @p message, and the record of @p fallback with
 *        @p message as its detail when no conversion knows the text.
 *
 * A Vulkan text keeps its category, so a backend error of any path opens the backend error
 * dialog.
 */
[[nodiscard]] auto ErrorRecordFromMessageOr(std::string_view message, ErrorCategory fallback)
    -> ErrorRecord;

/// The record of @p error: @ref ErrorRecordFromMessage of its `what()` text. A `VulkanError`
/// keeps its `VkResult` in the text, so the conversion at the UI boundary does not need the
/// exception type.
[[nodiscard]] auto ErrorRecordFromException(const std::exception& error,
                                            ErrorScope unclassified_scope = ErrorScope::Function)
    -> ErrorRecord;

/**
 * @brief The record of a backend that cannot start (#1301): the start of the editor backend, or
 *        a start failure that the next start reads.
 *
 * @ref ErrorRecordFromMessage of @p error, with the category `device_create_failed` for every
 * category other than `kernel_missing` and `pipeline_compile_failed`: the text of a failed start
 * (no Vulkan device, `QVulkanInstance::create`, CUDA adapter discovery) names no `VkResult`. The
 * scope is always the backend.
 */
[[nodiscard]] auto ErrorRecordForBackendStartFailure(std::string_view error) -> ErrorRecord;

/// The display position of a record (#1299): the one rule that maps a scope to a position.
enum class ErrorDisplayPosition : std::uint8_t {
  /// The photo that failed: the thumbnail icon or the editor viewport alert of the path.
  OnPhoto,
  /// The task list entry of the path, or the service message when the path has no task entry.
  TaskOrServiceMessage,
  /// The backend error dialog.
  BackendDialog,
};

[[nodiscard]] auto ErrorDisplayPositionForScope(ErrorScope scope) -> ErrorDisplayPosition;

/// The log line of @p record: `error_record category=<token> scope=<token> retry=<yes|no>
/// detail=<detail>`. The category is the stable key of the line.
[[nodiscard]] auto ErrorRecordLogLine(const ErrorRecord& record) -> std::string;

}  // namespace alcedo

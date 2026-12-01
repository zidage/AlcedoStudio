//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QString>
#include <optional>
#include <string>
#include <string_view>

class QSettings;

namespace alcedo::editor_rhi {

// Startup-only graphics/pipeline pair. No hot-switch after the first QQuickWindow.
enum class EditorBackend {
  Cuda,    // Windows: CUDA pipeline + Qt Quick Direct3D 11
  OpenCl,  // Windows/Linux: OpenCL pipeline + Qt Quick OpenGL
  Metal,   // macOS: Metal pipeline + Qt Quick Metal
  Vulkan,  // Windows (#1036): Vulkan pipeline + Qt Quick Vulkan; the Windows default from VK19
};

// Where the editor backend of a start came from.
enum class EditorBackendSource {
  CommandLine,  // --editor-backend
  Settings,     // QSettings gpu/acceleratorBackend
  Default,      // DefaultEditorBackendForPlatform
};

struct EditorBackendParseResult {
  std::optional<EditorBackend> backend;
  std::string                  error;
  bool                         present = false;  // true when --editor-backend was provided
};

// Accepts "cuda", "opencl", "metal", and "vulkan" (case-insensitive). Empty string is invalid.
[[nodiscard]] auto ParseEditorBackendToken(std::string_view token)
    -> std::optional<EditorBackend>;

// Scans argv for --editor-backend=VALUE or --editor-backend VALUE.
[[nodiscard]] auto ParseEditorBackendArgs(int argc, char** argv) -> EditorBackendParseResult;

[[nodiscard]] auto ToString(EditorBackend backend) -> const char*;
[[nodiscard]] auto QtGraphicsApiName(EditorBackend backend) -> const char*;
[[nodiscard]] auto IsBackendSupportedOnThisPlatform(EditorBackend backend) -> bool;
[[nodiscard]] auto IsBackendAvailableInThisBuild(EditorBackend backend) -> bool;

// Default when no flag and no saved choice exist. Windows: Vulkan when built, then OpenCL, then
// CUDA (#1036, VK19). macOS: Metal. Linux: OpenCL. No GPU backend means no default.
[[nodiscard]] auto DefaultEditorBackendForPlatform() -> std::optional<EditorBackend>;

// The backend that a start uses when Vulkan cannot start: OpenCL on Windows (Metal on macOS) when
// this build has it and the Vulkan choice came from the saved setting or the default. A
// --editor-backend=vulkan start has no fallback and reports the Vulkan error. On Windows the
// fallback is a rule of this release only (user decision 2026-11-29, #1036 VK19); the archive of
// OpenCL (VK22) removes it. On macOS Metal is the default and Vulkan an option (VK24).
[[nodiscard]] auto VulkanFallbackBackend(EditorBackendSource source)
    -> std::optional<EditorBackend>;

// The Vulkan error of a start that used VulkanFallbackBackend; empty when no fallback happened.
// The Settings page shows it once.
void RecordVulkanFallback(std::string reason);
[[nodiscard]] auto VulkanFallbackReason() -> std::string;

// The settings key that records that the saved backend was moved to the Vulkan default.
inline constexpr const char* kVulkanDefaultAppliedSettingsKey = "gpu/vulkanDefaultApplied";

// The saved backend value after the Vulkan default of VK19, applied once for each settings file
// (kVulkanDefaultAppliedSettingsKey). Releases before VK19 wrote "opencl" as the first-start
// default, so "opencl" becomes "vulkan" in builds with Vulkan on Windows. Every other value,
// "cuda" included, and every value on other platforms stays. Returns @p stored when nothing
// changes.
[[nodiscard]] auto StoredBackendAfterVulkanDefault(std::string_view stored) -> std::string;

// Reads @p key of @p settings and applies StoredBackendAfterVulkanDefault once: a changed value
// is written back, and kVulkanDefaultAppliedSettingsKey is set. Returns the value after the move.
[[nodiscard]] auto ReadSavedBackendWithVulkanDefault(QSettings& settings, const char* key)
    -> QString;

// Process-wide backend selected by ApplyEditorBackendBeforeWindow / production
// main. EditorViewportItem and DirectPresentQueue must use this value so
// the lease pool matches the active QRhi and pipeline backend.
void SetActiveEditorBackend(EditorBackend backend);
[[nodiscard]] auto ActiveEditorBackend() -> EditorBackend;
[[nodiscard]] auto HasActiveEditorBackend() -> bool;

}  // namespace alcedo::editor_rhi

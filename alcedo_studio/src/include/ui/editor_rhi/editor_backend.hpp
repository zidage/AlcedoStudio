//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <optional>
#include <string>
#include <string_view>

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
  Default,      // DefaultEditorBackendForPlatform, or the Vulkan start of every session (#1284)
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

// True when every start without --editor-backend uses Vulkan and the saved Settings choice is only
// the backend of a failed Vulkan start (#1284): Windows builds with Vulkan. macOS keeps Metal as
// its default and Vulkan as an option (VK24); Linux has OpenCL only.
[[nodiscard]] auto VulkanStartsEverySession() -> bool;

// The backend that a start uses when Vulkan cannot start, for the saved Settings choice @p saved
// (nullopt: no saved value, or a value this build cannot host).
// - Windows: the saved CUDA or OpenCL choice when this build has it (#1284); otherwise OpenCL,
//   then CUDA, when this build has one of them.
// - macOS: Metal when this build has it (VK24).
// A --editor-backend=vulkan start has no fallback (see ChooseEditorBackendForStart).
[[nodiscard]] auto VulkanFallbackBackend(std::optional<EditorBackend> saved)
    -> std::optional<EditorBackend>;

// The backend choice of one start.
struct EditorBackendStartChoice {
  EditorBackend                backend;
  EditorBackendSource          source;
  // The backend of the start when @ref backend is Vulkan and Vulkan cannot start; nullopt for a
  // command line choice and for a non-Vulkan start.
  std::optional<EditorBackend> vulkan_fallback;
};

// The start rule shared by the GUI start, the headless host, and alcedo-cli sessions.
// 1) @p command_line (--editor-backend) is used as given, with no fallback.
// 2) VulkanStartsEverySession(): Vulkan, falling back to VulkanFallbackBackend(@p saved). The saved
//    value is not rewritten (#1284).
// 3) Otherwise @p saved, then DefaultEditorBackendForPlatform(); a Vulkan choice falls back to
//    VulkanFallbackBackend(@p saved).
// @p saved is the parsed saved choice that this build can host. Returns nullopt when this build has
// no backend at all.
[[nodiscard]] auto ChooseEditorBackendForStart(std::optional<EditorBackend> command_line,
                                               std::optional<EditorBackend> saved)
    -> std::optional<EditorBackendStartChoice>;

// The Vulkan error of a start that used the Vulkan fallback; empty when no fallback happened.
// The Settings page shows it once.
void RecordVulkanFallback(std::string reason);
[[nodiscard]] auto VulkanFallbackReason() -> std::string;

// Process-wide backend selected by ApplyEditorBackendBeforeWindow / production
// main. EditorViewportItem and DirectPresentQueue must use this value so
// the lease pool matches the active QRhi and pipeline backend.
void SetActiveEditorBackend(EditorBackend backend);
[[nodiscard]] auto ActiveEditorBackend() -> EditorBackend;
[[nodiscard]] auto HasActiveEditorBackend() -> bool;

}  // namespace alcedo::editor_rhi

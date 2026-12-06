//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace alcedo::editor_rhi {

// Startup-only graphics/pipeline pair. No hot-switch after the first QQuickWindow.
enum class EditorBackend {
  Cuda,    // Windows: CUDA pipeline + Qt Quick Direct3D 11; deprecated
  OpenCl,  // Windows/Linux: OpenCL pipeline + Qt Quick OpenGL; deprecated
  Metal,   // macOS: Metal pipeline + Qt Quick Metal; deprecated
  Vulkan,  // Vulkan pipeline (#1036): the backend of each start in a build with Vulkan (#1409)
};

// Where the editor backend of a start came from.
enum class EditorBackendSource {
  CommandLine,  // --editor-backend
  Settings,     // QSettings gpu/acceleratorBackend, in a build without Vulkan
  Default,      // Vulkan in a build with Vulkan, else DefaultEditorBackendForPlatform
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
// CUDA (#1036, VK19). macOS: Vulkan when built, then Metal (ALDRT plan, decision D1). Linux: Vulkan
// when built, then OpenCL. No GPU backend means no default.
[[nodiscard]] auto DefaultEditorBackendForPlatform() -> std::optional<EditorBackend>;

// True when each start without --editor-backend uses Vulkan: each build with Vulkan (#1284,
// #1409). The saved Settings choice then selects nothing.
[[nodiscard]] auto VulkanStartsEverySession() -> bool;

// The backend choice of one start.
struct EditorBackendStartChoice {
  EditorBackend       backend;
  EditorBackendSource source;
};

// The start rule shared by the GUI start, the headless host, and alcedo-cli sessions (#1409):
// 1) @p command_line (--editor-backend) is used as given;
// 2) VulkanStartsEverySession(): Vulkan;
// 3) otherwise @p saved, then DefaultEditorBackendForPlatform().
// A start uses its one backend. A start that fails reports the error of that backend and ends; no
// start tries a second backend.
// @p saved is the parsed saved choice that this build can host. Returns nullopt when this build has
// no backend at all.
[[nodiscard]] auto ChooseEditorBackendForStart(std::optional<EditorBackend> command_line,
                                               std::optional<EditorBackend> saved)
    -> std::optional<EditorBackendStartChoice>;

// The display events of the editor in this process, for the Vulkan session marker (#1303). The
// editor viewport reports them on the GUI thread; the GUI start installs the handler of the first
// frame. The headless host installs none.
// - NoteEditorPhotoOpened: a photo session starts in an editor viewport.
// - NoteEditorFrameShown: a composed editor frame reached the window (frameSwapped). The first call
//   after SetEditorFrameShownHandler runs the handler; later calls do nothing.
void               NoteEditorPhotoOpened();
[[nodiscard]] auto EditorPhotoOpened() -> bool;
void               NoteEditorFrameShown();
void               SetEditorFrameShownHandler(std::function<void()> handler);

// Process-wide backend selected by ApplyEditorBackendBeforeWindow / production
// main. EditorViewportItem and DirectPresentQueue must use this value so
// the lease pool matches the active QRhi and pipeline backend.
void SetActiveEditorBackend(EditorBackend backend);
[[nodiscard]] auto ActiveEditorBackend() -> EditorBackend;
[[nodiscard]] auto HasActiveEditorBackend() -> bool;

}  // namespace alcedo::editor_rhi

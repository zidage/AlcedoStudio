//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace alcedo::editor_rhi {

// Startup-only graphics/pipeline pair. No hot-switch after the first QQuickWindow.
enum class EditorBackend {
  Cuda,    // Windows: CUDA pipeline + Qt Quick Direct3D 11
  OpenCl,  // Windows/Linux: OpenCL pipeline + Qt Quick OpenGL
  Metal,   // macOS: Metal pipeline + Qt Quick Metal; deprecated, the start fallback of Vulkan
  Vulkan,  // Vulkan pipeline (#1036): the Windows default from VK19, the macOS default from AL4
};

// Where the editor backend of a start came from.
enum class EditorBackendSource {
  CommandLine,  // --editor-backend
  Settings,     // QSettings gpu/acceleratorBackend
  Default,      // DefaultEditorBackendForPlatform, or the Vulkan start of every session (#1284)
  StartOverride,  // the Vulkan start override of "Use <backend> and Restart" (#1300)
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

// True when every start without --editor-backend uses Vulkan and the saved Settings choice is only
// the backend of a failed Vulkan start (#1284): each build with Vulkan. On macOS the saved choice
// is Metal, the start fallback (ALDRT plan, decision D1).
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
// 1) @p command_line (--editor-backend) is used as given, with no fallback, also with an active
//    Vulkan start override.
// 2) VulkanStartsEverySession(): Vulkan, falling back to VulkanFallbackBackend(@p saved). The saved
//    value is not rewritten (#1284).
// 3) Otherwise @p saved, then DefaultEditorBackendForPlatform(); a Vulkan choice falls back to
//    VulkanFallbackBackend(@p saved).
// 4) @p vulkan_start_override (an active override of "Use <backend> and Restart", #1300): a Vulkan
//    choice of 2) or 3) starts on VulkanFallbackBackend(@p saved) instead, with the source
//    StartOverride. Without a fallback backend in this build the choice stays Vulkan.
// @p saved is the parsed saved choice that this build can host. Returns nullopt when this build has
// no backend at all.
[[nodiscard]] auto ChooseEditorBackendForStart(std::optional<EditorBackend> command_line,
                                               std::optional<EditorBackend> saved,
                                               bool vulkan_start_override)
    -> std::optional<EditorBackendStartChoice>;

// The other fallback backend of the build for the fallback backend @p fallback (#1301): on Windows
// and Linux OpenCL for CUDA and CUDA for OpenCL, when this build has it. nullopt for Vulkan and
// Metal, and on macOS.
[[nodiscard]] auto OtherFallbackBackend(EditorBackend fallback) -> std::optional<EditorBackend>;

// The backends that a start tries, in order (#1301):
// - a Vulkan choice with a fallback: Vulkan, its fallback, then OtherFallbackBackend(fallback);
// - a StartOverride choice: its backend, then OtherFallbackBackend(backend);
// - a command line choice and every other choice: its backend only, so --editor-backend and a
//   saved non-Vulkan backend report their own error.
[[nodiscard]] auto EditorBackendStartCandidates(const EditorBackendStartChoice& choice)
    -> std::vector<EditorBackend>;

// One backend that did not start, with the error of its start.
struct EditorBackendStartFailure {
  EditorBackend backend;
  std::string   error;

  friend auto operator==(const EditorBackendStartFailure&, const EditorBackendStartFailure&)
      -> bool = default;
};

struct EditorBackendStartResult {
  // The first candidate whose start succeeded; nullopt when each one failed.
  std::optional<EditorBackend>           backend;
  // The candidates before it, in order.
  std::vector<EditorBackendStartFailure> failures;
};

// Calls @p try_start for each of @p candidates in order until one returns an empty error.
[[nodiscard]] auto StartFirstEditorBackend(
    const std::vector<EditorBackend>&                 candidates,
    const std::function<std::string(EditorBackend)>& try_start) -> EditorBackendStartResult;

// The environment variable that carries the start failures of a GUI start to the process that it
// starts again on the next backend (#1301): a failure after QApplication, when the next backend
// needs a setting before QApplication (OpenCL: Qt::AA_ShareOpenGLContexts), and a failure of the
// Qt Quick device of the window (QQuickWindow::sceneGraphError). The start reads it and removes it
// from its environment.
inline constexpr const char* kEditorBackendStartFailuresVariable =
    "ALCEDO_EDITOR_BACKEND_START_FAILURES";

// One line for each failure: `<backend token>\t<error>`; tabs and line ends in the error become
// spaces.
[[nodiscard]] auto EncodeEditorBackendStartFailures(
    const std::vector<EditorBackendStartFailure>& failures) -> std::string;
// The failures of @p text; a line without a known backend token is skipped.
[[nodiscard]] auto DecodeEditorBackendStartFailures(std::string_view text)
    -> std::vector<EditorBackendStartFailure>;
// @p candidates without the backends of @p failures, in order.
[[nodiscard]] auto WithoutFailedEditorBackends(std::vector<EditorBackend>                    candidates,
                                               const std::vector<EditorBackendStartFailure>& failures)
    -> std::vector<EditorBackend>;

// The backend that "Use <backend> and Restart" of the backend error dialog names (#1300): for a
// session on Vulkan, VulkanFallbackBackend(@p saved); nullopt for a session on another backend.
[[nodiscard]] auto OtherBackendForSession(EditorBackend                active,
                                          std::optional<EditorBackend> saved)
    -> std::optional<EditorBackend>;

// The Vulkan start override (#1300). "Use <backend> and Restart" writes it; while it is active,
// starts without --editor-backend use the fallback backend instead of Vulkan. It ends when the GPU
// driver identity or the application version differs from the values it was written with, and
// when the user selects "Try Vulkan Again" in Settings > Acceleration.
struct VulkanStartOverride {
  // The error category token of the record that wrote it, for example "device_lost".
  std::string category;
  // The original error text of that record.
  std::string detail;
  // CurrentGpuDriverIdentity() and the application version when it was written.
  std::string driver_identity;
  std::string app_version;
};

enum class VulkanStartOverrideState {
  None,                // no override is stored
  Active,              // the next start uses the fallback backend
  EndedByDriver,       // the GPU driver identity changed: the override is removed
  EndedByAppVersion,   // the application version changed: the override is removed
};

// The state of the stored @p stored override for the current driver identity and application
// version. A driver change is checked first.
[[nodiscard]] auto EvaluateVulkanStartOverride(const std::optional<VulkanStartOverride>& stored,
                                               std::string_view current_driver_identity,
                                               std::string_view current_app_version)
    -> VulkanStartOverrideState;

[[nodiscard]] auto ToString(VulkanStartOverrideState state) -> const char*;

// The Vulkan error of a start that used the Vulkan fallback; empty when no fallback happened.
// The Settings page shows it once.
void RecordVulkanFallback(std::string reason);
[[nodiscard]] auto VulkanFallbackReason() -> std::string;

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

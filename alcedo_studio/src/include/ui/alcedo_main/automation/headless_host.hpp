//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QString>
#include <QStringList>
#include <optional>

#include "edit/pipeline/pipeline_accelerator.hpp"
#include "ui/alcedo_main/album_backend/mount_scan_coordinator.hpp"
#include "ui/editor_rhi/editor_backend.hpp"

namespace alcedo::automation {

/// Exit codes of `alcedo_main --headless`.
enum class HeadlessHostExitCode : int {
  Success              = 0,
  UsageError           = 2,
  /// The editor backend cannot start. No other backend is tried.
  BackendError         = 3,
  /// The project cannot be opened or created.
  ProjectLoadError     = 4,
  /// The automation server or the session file cannot start.
  SessionError         = 5,
  /// The Exiv2 XMP toolkit cannot be initialized.
  MetadataLibraryError = 6,
};

/// Options of `alcedo_main --headless`.
struct HeadlessHostOptions {
  /// `--project <path>`: an existing packed project.
  QString                                  project_path;
  /// `--create <folder> <name>`: a new project in a folder.
  QString                                  create_folder;
  QString                                  create_name;
  /// `--session <name>`.
  QString                                  session_name = QStringLiteral("default");
  /// `--session-dir <dir>`. Empty selects `DefaultAutomationSessionDir()`.
  QString                                  session_dir;
  /// `--editor-backend vulkan|opencl|cuda|metal`, used as given. Empty selects
  /// editor_rhi::ChooseEditorBackendForStart: on Windows Vulkan, falling back to the saved CUDA or
  /// OpenCL choice (OpenCL without one) when Vulkan cannot start (#1284).
  std::optional<editor_rhi::EditorBackend> editor_backend;
  /// `--batch-backend vulkan`: export and thumbnails on Vulkan in a development build (#1036,
  /// phase VK17). Empty selects the saved setting, then the editor backend.
  std::optional<AcceleratorBackendPreference> batch_backend;
  /// `--viewport WxH`: the presentation size of the editor session.
  int                                      viewport_width  = 1920;
  int                                      viewport_height = 1080;
  /// `--settings-dir <dir>`: INI settings in this directory instead of the user settings.
  QString                                  settings_dir;
  /// `--log-file <path>`: the application log file.
  QString                                  log_file;
  /// `--mount-watcher on|off`, a test entry point of the file management fuzz (#1191). With
  /// `off` a change notification of a mount directory starts no scan; the scans of the project
  /// open, `library.sync`, and the volume events stay (MountWatcherMode).
  ui::MountWatcherMode                     mount_watcher = ui::MountWatcherMode::kOn;
};

/// The pipeline accelerator preference that matches @p backend.
auto HeadlessAcceleratorPreference(editor_rhi::EditorBackend backend)
    -> AcceleratorBackendPreference;

/// Resolves and starts @p backend without a window and makes it the active editor backend.
/// Metal also needs a Metal device. Returns the error text on failure and an empty string on
/// success. No other backend is tried.
auto StartHeadlessEditorBackend(editor_rhi::EditorBackend backend) -> QString;

/// True when the command line has `--headless`.
auto IsHeadlessHostRequested(int argc, char** argv) -> bool;

/// Parses the arguments after the program name. `--headless` is accepted and ignored. Exactly
/// one of `--project` and `--create` is required.
auto ParseHeadlessHostOptions(const QStringList& arguments, HeadlessHostOptions* options,
                              QString* error) -> bool;

/// Sends every default-constructed `QSettings` to INI files in @p settings_dir. Call before the
/// first `QSettings` construction.
void ApplyHeadlessSettingsDirectory(const QString& settings_dir);

/// Runs the headless host: `QCoreApplication`, the editor backend, `ApplicationModuleHost`
/// with a headless presentation sink, the project, the automation server, and the session file.
/// Returns when `session.shutdown` ends the session. Call before any application object exists.
auto RunHeadlessHost(int argc, char** argv) -> int;

}  // namespace alcedo::automation

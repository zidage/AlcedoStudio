//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <optional>
#include <string_view>

#include "ui/editor_rhi/editor_backend.hpp"

namespace alcedo::ui {

class ErrorRecordService;

/// `--test-error-record=<category token>`: the GUI start reports a record of that category after
/// the window shows (#1300), for example `device_lost`. RestartArguments leaves it out.
inline constexpr std::string_view kTestErrorRecordArgument = "--test-error-record";

/**
 * @brief "Use <backend> and Restart" of the backend error dialog and "Try Vulkan Again" of
 *        Settings > Acceleration (#1300).
 *
 * - @ref useOtherBackend writes the Vulkan start override (editor_rhi::VulkanStartOverride) for
 *   the record of the shown backend error dialog. The next starts without `--editor-backend` use
 *   the fallback backend of Settings until the GPU driver or the application version changes, or
 *   until @ref tryVulkanAgain.
 * - @ref requestRestart marks the process for a restart: main() starts the application again after
 *   the window has closed and the modules have shut down.
 * - @ref tryVulkanAgain removes the override.
 *
 * Settings: QSettings{} (the headless `--settings-dir` redirects it). Thread: the GUI thread.
 */
class BackendStartService final : public QObject {
  Q_OBJECT
  /// The backend that "Use <backend> and Restart" names; empty when the session has none (a
  /// session that is not on Vulkan, or a build without a fallback backend).
  Q_PROPERTY(QString otherBackendName READ other_backend_name NOTIFY OtherBackendChanged)
  /// A Vulkan start override is stored: starts use the fallback backend.
  Q_PROPERTY(bool overrideActive READ override_active NOTIFY OverrideChanged)
  /// The translated title of the error category that wrote the override.
  Q_PROPERTY(QString overrideReason READ override_reason NOTIFY OverrideChanged)
  /// "Try Vulkan Again" removed the override while the session runs on another backend.
  Q_PROPERTY(bool restartNeeded READ restart_needed NOTIFY OverrideChanged)

 public:
  /// @p error_records holds the record of the shown backend dialog; it can be null (tests).
  explicit BackendStartService(ErrorRecordService* error_records, QObject* parent = nullptr);

  /// Writes the override for the record of the shown backend dialog. False when the session has no
  /// other backend, when no backend dialog shows, or when the settings cannot be written.
  Q_INVOKABLE bool useOtherBackend();
  /// The main window has accepted its close after "Use <backend> and Restart".
  Q_INVOKABLE void requestRestart();
  /// Removes the override: the next start uses Vulkan again.
  Q_INVOKABLE void tryVulkanAgain();

  [[nodiscard]] auto other_backend() const -> std::optional<editor_rhi::EditorBackend>;
  [[nodiscard]] auto other_backend_name() const -> QString;
  [[nodiscard]] auto override_active() const -> bool { return override_category_.has_value(); }
  [[nodiscard]] auto override_reason() const -> QString;
  [[nodiscard]] auto restart_needed() const -> bool { return restart_needed_; }
  [[nodiscard]] auto restart_requested() const -> bool { return restart_requested_; }

  /// The arguments of the restarted process: @p arguments without the program (the first entry),
  /// `--editor-backend` (a given backend would bypass the override), and
  /// @ref kTestErrorRecordArgument, each in the `--name value` and the `--name=value` form.
  [[nodiscard]] static auto RestartArguments(const QStringList& arguments) -> QStringList;

  /// The display name of @p backend, for example "OpenCL".
  [[nodiscard]] static auto BackendDisplayName(editor_rhi::EditorBackend backend) -> QString;

 signals:
  void OtherBackendChanged();
  void OverrideChanged();

 private:
  void                   ReloadOverride();

  ErrorRecordService*    error_records_ = nullptr;
  std::optional<QString> override_category_;
  QString                override_detail_;
  bool                   restart_needed_    = false;
  bool                   restart_requested_ = false;
};

}  // namespace alcedo::ui

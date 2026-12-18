//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <cstdint>
#include <functional>

#include "ui/alcedo_main/album_backend/editor_session_controller.hpp"
#include "ui/alcedo_main/album_backend/mount_scan_coordinator.hpp"
#include "ui/alcedo_main/album_backend/project_module.hpp"
#include "ui/alcedo_main/album_backend/workspace_router.hpp"

namespace altraw::ui {

/// Owns the close decision of the application window and the editor finalize sequence that a
/// close runs before the window or the project closes. GUI thread only.
///
/// A close runs one editor finalize and waits for its terminal state on the editor session
/// change notification (EditorSessionController::StateChanged):
/// - It waits while the session is Saving or Switching, or a close or a persist is in flight.
/// - It aborts on a pending recovery, RetainedImageFailure, or Failed, with the session error.
/// - It proceeds to the project save after the requested editor finalize reaches NoImage or
///   ShuttingDown.
/// A project close then stops the scans of the mounted folders (MountScanCoordinator::BeginStop)
/// and waits on MountScanCoordinator::StoppedWorkerEnded until the scan worker has ended, so the
/// project is saved with each scan batch stored in full and the UI thread does not wait.
/// One close runs at a time.
class ApplicationCloseCoordinator final : public QObject {
  Q_OBJECT
  /// True while a close waits for the editor session.
  Q_PROPERTY(bool waiting READ waiting NOTIFY WaitingChanged)

 public:
  ApplicationCloseCoordinator(EditorSessionController* editor_session,
                              WorkspaceRouter* workspace_router, ProjectModule* project,
                              QObject* parent = nullptr);

  /// The scans that a project close stops before it saves the project. Optional.
  void               BindMountScans(MountScanCoordinator* mount_scans);

  [[nodiscard]] auto waiting() const -> bool { return mode_ != Mode::kIdle; }
  /// Application-owned project work: cancel scan on close, then await the worker/apply before
  /// closing any project owners. Callbacks run on the UI thread and must outlive the close.
  void SetProjectWorkCallbacks(std::function<void()> begin, std::function<bool()> busy) {
    begin_project_close_ = std::move(begin);
    project_work_busy_   = std::move(busy);
  }

  /// True when the application must ask the user before it quits: a close already waits, the
  /// editor session persists or closes an image, or the Editor workspace shows an image.
  Q_INVOKABLE bool   CloseNeedsConfirmation() const;
  /// True while the editor session is Saving or Switching or runs a close or a persist.
  Q_INVOKABLE bool   EditorPersistBusy() const;

  /// Application quit with Save: finalizes the editor image with its changes, shows the
  /// Library, and emits ApplicationCloseFinished or ApplicationCloseAborted.
  Q_INVOKABLE void   BeginSave();
  /// Automation uses the same exit sequence and receives its own result on the UI thread.
  /// Returns false when another close is in progress.
  bool               RequestSessionShutdown(ProjectModule::SaveCompletion completion);
  /// Application quit with Discard: clears failed editor navigation and finalizes the image
  /// without its changes. The project still saves.
  Q_INVOKABLE void   BeginDiscard();
  /// Application quit outside the Editor while a persist runs: waits before sealing the image.
  Q_INVOKABLE void   BeginPersistWait();
  /// Stops waiting. The editor finalize that already started continues. The scans that a
  /// project close stopped start again.
  Q_INVOKABLE void   Cancel();

  /// Closes the loaded project: finalizes the editor image (with its changes when @p persist)
  /// and then requests the project close. Returns the reason when the close
  /// cannot start (another close waits, or ProjectModule::ProjectCloseBlockReason is not
  /// empty); nothing changes then. Returns an empty string when the close started; then
  /// ProjectCloseFinished reports the result.
  auto               BeginProjectClose(bool persist) -> QString;

 signals:
  void WaitingChanged();
  void ApplicationCloseFinished();
  /// @p message is the editor session error; it can be empty.
  void ApplicationCloseAborted(const QString& message);
  /// @p closed is false when the editor finalize or the project close failed; @p message then
  /// holds the reason.
  void ProjectCloseFinished(bool closed, const QString& message);
  // QML Connections maps a handler onFoo to the signal foo, so a signal that starts with an
  // uppercase letter needs a lowercase twin for QML.
  void applicationCloseFinished();
  void applicationCloseAborted(const QString& message);

 private:
  enum class Mode : std::uint8_t { kIdle, kApplicationExit, kProjectClose };

  void                              Start(Mode mode, bool awaiting_seal);
  void                              SealEditorWhenReady(bool persist);
  void                              ScheduleEvaluation();
  void                              EvaluateEditorClose();
  void                              Finish();
  void                              CompleteClose();
  void                              Abort(const QString& message);

  QPointer<EditorSessionController> editor_session_;
  QPointer<WorkspaceRouter>         workspace_router_;
  QPointer<ProjectModule>           project_;
  QPointer<MountScanCoordinator>    mount_scans_;
  Mode                              mode_                  = Mode::kIdle;
  // False when the close only waits for a running persist (no editor finalize started).
  bool                              awaiting_seal_         = false;
  bool                              project_close_persist_ = true;
  bool                              seal_after_persist_ = false;
  bool                              persist_editor_ = true;
  bool                              final_save_pending_ = false;
  ProjectModule::SaveCompletion     session_shutdown_completion_;
  bool                              application_save_      = true;
  std::function<void()>             begin_project_close_;
  std::function<bool()>             project_work_busy_;
};

}  // namespace altraw::ui

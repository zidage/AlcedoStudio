//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "ui/alcedo_main/album_backend/application_close_coordinator.hpp"

#include <QMetaObject>
#include <QTimer>
#include <utility>

#include "app/editor_session_types.hpp"

namespace alcedo::ui {
namespace {

auto IsPersistBusy(const EditorSessionController& session) -> bool {
  const auto state = session.session_state();
  return session.close_in_flight() || session.persist_in_flight() ||
         state == alcedo::EditorSessionState::Saving ||
         state == alcedo::EditorSessionState::Switching;
}

}  // namespace

ApplicationCloseCoordinator::ApplicationCloseCoordinator(EditorSessionController* editor_session,
                                                         WorkspaceRouter*         workspace_router,
                                                         ProjectModule* project, QObject* parent)
    : QObject(parent),
      editor_session_(editor_session),
      workspace_router_(workspace_router),
      project_(project) {
  connect(this, &ApplicationCloseCoordinator::ApplicationCloseFinished, this,
          &ApplicationCloseCoordinator::applicationCloseFinished);
  connect(this, &ApplicationCloseCoordinator::ApplicationCloseAborted, this,
          &ApplicationCloseCoordinator::applicationCloseAborted);
  if (editor_session_ != nullptr) {
    // Queued: the evaluation reads the session after the change that emitted the signal, and a
    // finalize that changes state synchronously does not finish the close inside the Begin call.
    connect(editor_session_, &EditorSessionController::StateChanged, this,
            &ApplicationCloseCoordinator::EvaluateEditorClose, Qt::QueuedConnection);
  }
}

void ApplicationCloseCoordinator::BindMountScans(MountScanCoordinator* mount_scans) {
  if (mount_scans_ != nullptr) {
    disconnect(mount_scans_, nullptr, this, nullptr);
  }
  mount_scans_ = mount_scans;
  if (mount_scans_ != nullptr) {
    connect(mount_scans_, &MountScanCoordinator::StoppedWorkerEnded, this,
            &ApplicationCloseCoordinator::EvaluateEditorClose, Qt::QueuedConnection);
  }
}

bool ApplicationCloseCoordinator::CloseNeedsConfirmation() const {
  if ((project_ && (project_->HasUnsavedStackChanges() || project_->StackCommandBusy())) ||
      waiting()) {
    return true;
  }
  if (editor_session_ == nullptr) {
    return false;
  }
  const bool persist_busy = IsPersistBusy(*editor_session_);
  if (workspace_router_ == nullptr || workspace_router_->workspace() != QStringLiteral("editor")) {
    return persist_busy;
  }
  return persist_busy || editor_session_->has_image();
}

bool ApplicationCloseCoordinator::EditorPersistBusy() const {
  return editor_session_ != nullptr && IsPersistBusy(*editor_session_);
}

void ApplicationCloseCoordinator::BeginSave() {
  if (waiting()) {
    return;
  }
  if (project_ && project_->StackCommandBusy()) {
    const auto reason = tr("A photo stack command is running.");
    if (session_shutdown_completion_) {
      auto complete = std::exchange(session_shutdown_completion_, {});
      complete(false, reason);
    } else {
      emit ApplicationCloseAborted(reason);
    }
    return;
  }
  application_save_ = true;
  // Application exit seals the editor session. Ordinary workspace routing keeps it alive.
  Start(Mode::kApplicationExit, /*awaiting_seal=*/true);
  SealEditorWhenReady(true);
  if (workspace_router_ != nullptr) {
    workspace_router_->OpenLibrary();
  }
  ScheduleEvaluation();
}

bool ApplicationCloseCoordinator::RequestSessionShutdown(ProjectModule::SaveCompletion completion) {
  if (waiting()) {
    return false;
  }
  session_shutdown_completion_ = std::move(completion);
  BeginSave();
  return true;
}

void ApplicationCloseCoordinator::BeginDiscard() {
  if (waiting()) {
    return;
  }
  if (project_ && project_->StackCommandBusy()) {
    emit ApplicationCloseAborted(tr("A photo stack command is running."));
    return;
  }
  application_save_ = false;
  if (editor_session_ == nullptr) {
    Start(Mode::kApplicationExit, /*awaiting_seal=*/false);
    EvaluateEditorClose();
    return;
  }
  Start(Mode::kApplicationExit, /*awaiting_seal=*/true);
  SealEditorWhenReady(false);
  if (workspace_router_ != nullptr) {
    workspace_router_->OpenLibrary();
  }
  ScheduleEvaluation();
}

void ApplicationCloseCoordinator::BeginPersistWait() { BeginSave(); }

void ApplicationCloseCoordinator::Cancel() {
  if (!waiting() || final_save_pending_) {
    return;
  }
  const Mode mode = mode_;
  mode_           = Mode::kIdle;
  awaiting_seal_  = false;
  emit WaitingChanged();
  if (project_ != nullptr) {
    project_->ResumeMountScans();
  }
  if (mode == Mode::kApplicationExit && session_shutdown_completion_) {
    auto complete = std::exchange(session_shutdown_completion_, {});
    complete(false, tr("Application close was canceled."));
  }
}

auto ApplicationCloseCoordinator::BeginProjectClose(bool persist) -> QString {
  if (waiting()) {
    return tr("Another close is in progress.");
  }
  if (project_ == nullptr) {
    return tr("No project is loaded yet.");
  }
  if (begin_project_close_) begin_project_close_();
  // The editor image is finalized below, so only the project rules decide here.
  if (const QString reason = project_->ProjectCloseBlockReason(); !reason.isEmpty()) {
    return reason;
  }
  project_close_persist_ = persist;
  const bool finalize_editor =
      editor_session_ != nullptr && (editor_session_->active() || editor_session_->has_image());
  Start(Mode::kProjectClose, /*awaiting_seal=*/finalize_editor);
  if (finalize_editor) {
    SealEditorWhenReady(persist);
  }
  ScheduleEvaluation();
  return {};
}

void ApplicationCloseCoordinator::Start(Mode mode, bool awaiting_seal) {
  mode_          = mode;
  awaiting_seal_ = awaiting_seal;
  seal_after_persist_ = false;
  if (mode == Mode::kApplicationExit && begin_project_close_) {
    begin_project_close_();
  }
  emit WaitingChanged();
}

void ApplicationCloseCoordinator::SealEditorWhenReady(bool persist) {
  if (editor_session_ == nullptr) {
    return;
  }
  if (IsPersistBusy(*editor_session_)) {
    seal_after_persist_ = true;
    persist_editor_ = persist;
    return;
  }
  if (!persist && editor_session_->has_pending_recovery()) {
    // Both commands run in the editor's owner queue. Clear the failed navigation first so the
    // final discard can close the retained image without running that earlier navigation.
    editor_session_->CancelPendingNavigation();
  }
  editor_session_->Finalize(persist);
}

void ApplicationCloseCoordinator::ScheduleEvaluation() {
  QMetaObject::invokeMethod(this, &ApplicationCloseCoordinator::EvaluateEditorClose,
                            Qt::QueuedConnection);
}

void ApplicationCloseCoordinator::EvaluateEditorClose() {
  if (!waiting() || final_save_pending_) {
    return;
  }
  if ((project_work_busy_ && project_work_busy_()) ||
      (project_ != nullptr && (project_->project_save_pending() || project_->ProjectLoading()))) {
    QTimer::singleShot(25, this, &ApplicationCloseCoordinator::EvaluateEditorClose);
    return;
  }
  if (editor_session_ == nullptr) {
    Finish();
    return;
  }
  const auto state = editor_session_->session_state();
  // A queued owner-thread close or persist still reports Interactive until the reducer runs, so
  // the in-flight flags count as well as Saving and Switching.
  if (IsPersistBusy(*editor_session_)) {
    return;
  }
  if (seal_after_persist_ && !persist_editor_ && editor_session_->has_pending_recovery()) {
    seal_after_persist_ = false;
    SealEditorWhenReady(false);
    ScheduleEvaluation();
    return;
  }
  if (editor_session_->has_pending_recovery() ||
      state == alcedo::EditorSessionState::RetainedImageFailure ||
      state == alcedo::EditorSessionState::Failed) {
    Abort(editor_session_->last_error());
    return;
  }
  if (std::exchange(seal_after_persist_, false) && editor_session_->has_image()) {
    SealEditorWhenReady(persist_editor_);
    ScheduleEvaluation();
    return;
  }
  if (!awaiting_seal_ || state == alcedo::EditorSessionState::NoImage ||
      state == alcedo::EditorSessionState::ShuttingDown) {
    Finish();
    return;
  }
  // The seal was rejected and the image is still open: finishing would drop unsaved work.
  Abort(editor_session_->last_error());
}

void ApplicationCloseCoordinator::Finish() {
  if (mount_scans_ != nullptr) {
    (void)mount_scans_->BeginStop();
    if (mount_scans_->HasStoppedWorker()) {
      return;
    }
  }
  if (project_ == nullptr || !project_->handler().project()) {
    CompleteClose();
    return;
  }
  final_save_pending_ = true;
  QPointer<ApplicationCloseCoordinator> self(this);
  // Discarding a pending stack save keeps the last published package.
  const bool persist = mode_ == Mode::kApplicationExit
                           ? application_save_ || !project_->HasUnsavedStackChanges()
                           : project_close_persist_;
  project_->RequestCloseProject(persist, [self](bool closed, const QString& error) {
    if (!self) {
      return;
    }
    self->final_save_pending_ = false;
    if (closed) {
      self->CompleteClose();
    } else {
      self->Abort(error);
    }
  });
}

void ApplicationCloseCoordinator::CompleteClose() {
  const Mode mode = mode_;
  mode_           = Mode::kIdle;
  awaiting_seal_  = false;
  emit WaitingChanged();
  if (mode == Mode::kApplicationExit) {
    if (session_shutdown_completion_) {
      auto complete = std::exchange(session_shutdown_completion_, {});
      complete(true, {});
    } else {
      emit ApplicationCloseFinished();
    }
    return;
  }
  emit ProjectCloseFinished(true, {});
}

void ApplicationCloseCoordinator::Abort(const QString& message) {
  const Mode mode = mode_;
  mode_           = Mode::kIdle;
  awaiting_seal_  = false;
  emit WaitingChanged();
  // An abort after the scans stopped keeps the project open: its scans start again.
  if (project_ != nullptr) {
    project_->ResumeMountScans();
  }
  if (mode == Mode::kApplicationExit) {
    if (session_shutdown_completion_) {
      auto complete = std::exchange(session_shutdown_completion_, {});
      complete(false, message);
    } else {
      emit ApplicationCloseAborted(message);
    }
    return;
  }
  emit ProjectCloseFinished(false,
                            message.isEmpty() ? tr("The editor image cannot be saved.") : message);
}

}  // namespace alcedo::ui

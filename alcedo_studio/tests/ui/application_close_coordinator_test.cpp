//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// ApplicationCloseCoordinator tests. The editor session is a real EditorSessionController over a
// recording backend whose close completes when the test says so. The project close tests use a
// real project of ApplicationModuleHost.

#include "ui/alcedo_main/album_backend/application_close_coordinator.hpp"

#include <gtest/gtest.h>

#include <QFile>
#include <QLockFile>
#include <QScopeGuard>
#include <QSignalSpy>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "app/editor_session_service.hpp"
#include "app/editor_session_types.hpp"
#include "app/project_package_backend.hpp"
#include "app/project_service.hpp"
#include "app/sleeve_service.hpp"
#include "storage/store/sleeve/element_store.hpp"
#include "ui/album_backend_test_fixture.hpp"
#include "ui/alcedo_main/album_backend/background_task_controller.hpp"
#include "ui/alcedo_main/album_backend/editor_session_controller.hpp"
#include "ui/alcedo_main/album_backend/mount_directory_watcher.hpp"
#include "ui/alcedo_main/album_backend/mount_scan_coordinator.hpp"
#include "ui/alcedo_main/album_backend/workspace_router.hpp"

namespace altraw::ui::test {
namespace {

using altraw::EditorSessionIdentity;
using altraw::EditorSessionResult;
using altraw::EditorSessionResultKind;
using altraw::EditorSessionState;

/// Editor session backend whose Close queues until CompleteClose or FailClose runs, like the
/// owner-thread close of EditorSessionService.
class DeferredCloseBackend final : public altraw::IEditorSessionBackend {
 public:
  [[nodiscard]] auto state() const -> EditorSessionState override { return state_; }
  [[nodiscard]] auto identity() const -> EditorSessionIdentity override { return identity_; }
  [[nodiscard]] auto active() const -> bool override {
    return state_ != EditorSessionState::NoImage && state_ != EditorSessionState::ShuttingDown;
  }
  [[nodiscard]] auto has_image() const -> bool override {
    return identity_.element_id > 0 && identity_.image_id > 0 &&
           altraw::EditorSessionHasImage(state_);
  }
  [[nodiscard]] auto last_error() const -> std::string override { return last_error_; }
  [[nodiscard]] auto has_pending_recovery() const -> bool override {
    return state_ == EditorSessionState::RetainedImageFailure;
  }
  auto CancelPendingNavigation() -> EditorSessionResult override {
    state_ = EditorSessionState::Interactive;
    last_error_.clear();
    NotifyChange();
    return Result(EditorSessionResultKind::StateChanged);
  }
  void               SetPresentationSinkId(altraw::PresentationSinkId) override {}
  void               SetPresentationSize(int, int) override {}

  auto Open(sl_element_id_t element_id, image_id_t image_id) -> EditorSessionResult override {
    identity_.element_id = element_id;
    identity_.image_id   = image_id;
    state_               = EditorSessionState::Interactive;
    NotifyChange();
    return Result(EditorSessionResultKind::StateChanged);
  }
  auto Switch(sl_element_id_t element_id, image_id_t image_id) -> EditorSessionResult override {
    return Open(element_id, image_id);
  }
  auto Close(bool persist_changes) -> EditorSessionResult override {
    ++close_count_;
    last_close_persist_ = persist_changes;
    // The owner thread runs the close later; the image stays open until then.
    return Result(EditorSessionResultKind::Accepted);
  }
  auto Shutdown() -> EditorSessionResult override {
    state_    = EditorSessionState::ShuttingDown;
    identity_ = {};
    NotifyChange();
    return Result(EditorSessionResultKind::StateChanged);
  }
  auto Discard() -> EditorSessionResult override {
    return Result(EditorSessionResultKind::Accepted);
  }
  auto Undo() -> EditorSessionResult override { return Discard(); }
  auto Redo() -> EditorSessionResult override { return Discard(); }

  void CompleteClose() {
    state_    = EditorSessionState::NoImage;
    identity_ = {};
    NotifyChange();
  }
  /// The save of the close fails and the session keeps the image, as the checkpoint failure of
  /// EditorSessionService does.
  void FailClose(const std::string& message) {
    last_error_ = message;
    state_      = EditorSessionState::RetainedImageFailure;
    NotifyChange();
  }

  int  close_count_        = 0;
  bool last_close_persist_ = false;

 private:
  auto Result(EditorSessionResultKind kind) const -> EditorSessionResult {
    EditorSessionResult result;
    result.kind     = kind;
    result.state    = state_;
    result.identity = identity_;
    return result;
  }

  EditorSessionState    state_ = EditorSessionState::NoImage;
  EditorSessionIdentity identity_{};
  std::string           last_error_;
};

/// A scan port with one mount whose scan is in a batch: the stop request does not end the
/// scan, Release does.
class ScanInBatchPort final : public MountScanPort {
 public:
  auto ListMounts() -> std::vector<MountSummary> override {
    MountSummary summary;
    summary.record.id             = 1;
    summary.record.root_folder_id = 101;
    summary.record.root_path      = "mounted";
    return {summary};
  }

  auto ScanMount(mount_id_t, const std::atomic<bool>& stop_requested,
                 const std::function<void(const MountScanProgress&)>&, bool)
      -> MountScanResult override {
    std::unique_lock lock(mutex_);
    in_batch_ = true;
    changed_.wait(lock, [this] { return released_; });
    saw_stop_request_ = stop_requested.load();
    MountScanResult result;
    result.status = MountScanStatus::kCanceled;
    return result;
  }
  // The canceled scan stored no change, so the coordinator never calls it.
  auto SaveProject() -> bool override { return true; }

  void Release() {
    {
      std::lock_guard lock(mutex_);
      released_ = true;
    }
    changed_.notify_all();
  }
  auto InBatch() -> bool {
    std::lock_guard lock(mutex_);
    return in_batch_;
  }
  auto SawStopRequest() -> bool {
    std::lock_guard lock(mutex_);
    return saw_stop_request_;
  }

 private:
  std::mutex              mutex_;
  std::condition_variable changed_;
  bool                    in_batch_         = false;
  bool                    released_         = false;
  bool                    saw_stop_request_ = false;
};

/// A watcher that registers nothing.
class IdleWatcher final : public MountDirectoryWatcher {
 public:
  void SetChangeCallback(ChangeCallback) override {}
  void SetVolumeCallbacks(VolumeRemovedCallback, VolumeArrivedCallback,
                          MountPointArrivedCallback, MountPointRemovedCallback) override {}
  auto Watch(mount_id_t, const std::filesystem::path&, std::span<const std::wstring>)
      -> bool override {
    return false;
  }
  void Unwatch(mount_id_t) override {}
  void UnwatchAll() override {}
};

class ApplicationCloseCoordinatorTest : public ApplicationModuleHostTestFixture {};

TEST_F(ApplicationCloseCoordinatorTest,
       ApplicationCloseWaitsForProjectPackageSaveAfterEditorFinalize) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  host.project()->SetStackSaveState(true, QStringLiteral("Previous package failure"));
  auto blocked = host.project()->handler().package_path();
  blocked += ".tmp";
  std::filesystem::create_directory(blocked);
  DeferredCloseBackend    backend;
  EditorSessionController editor(&backend);
  editor.Open(4, 7);
  ApplicationCloseCoordinator close(&editor, nullptr, host.project());
  QSignalSpy finished(&close, &ApplicationCloseCoordinator::ApplicationCloseFinished);
  QSignalSpy aborted(&close, &ApplicationCloseCoordinator::ApplicationCloseAborted);
  close.BeginSave();
  ProcessEvents(50);
  EXPECT_TRUE(close.waiting());
  EXPECT_EQ(aborted.count(), 0);
  EXPECT_EQ(finished.count(), 0);
  backend.CompleteClose();
  ASSERT_TRUE(WaitForSignal(aborted));
  EXPECT_EQ(finished.count(), 0);
  EXPECT_TRUE(host.project()->HasUnsavedStackChanges());
  std::filesystem::remove(blocked);
  close.BeginSave();
  backend.CompleteClose();
  ASSERT_TRUE(WaitForSignal(finished));
  EXPECT_FALSE(host.project()->HasUnsavedStackChanges());
}

TEST_F(ApplicationCloseCoordinatorTest, CloseWaitsForSaveAndFinishesOnNoImage) {
  DeferredCloseBackend    backend;
  EditorSessionController editor(&backend);
  WorkspaceRouter         router(&editor);
  editor.Open(4, 7);
  router.OpenEditor(4, 7);
  ApplicationCloseCoordinator close(&editor, &router, nullptr);
  ASSERT_TRUE(close.CloseNeedsConfirmation());

  QSignalSpy finished(&close, &ApplicationCloseCoordinator::ApplicationCloseFinished);
  QSignalSpy aborted(&close, &ApplicationCloseCoordinator::ApplicationCloseAborted);
  close.BeginSave();
  ProcessEvents(100);

  EXPECT_EQ(backend.close_count_, 1);
  EXPECT_TRUE(backend.last_close_persist_);
  EXPECT_TRUE(editor.close_in_flight());
  EXPECT_TRUE(close.waiting());
  EXPECT_TRUE(close.CloseNeedsConfirmation());
  EXPECT_EQ(router.workspace(), QStringLiteral("library"));
  EXPECT_EQ(finished.count(), 0);

  backend.CompleteClose();
  ProcessEvents(100);

  EXPECT_EQ(finished.count(), 1);
  EXPECT_EQ(aborted.count(), 0);
  EXPECT_FALSE(close.waiting());
}

TEST_F(ApplicationCloseCoordinatorTest, SaveFailureAbortsApplicationCloseWithSessionError) {
  DeferredCloseBackend    backend;
  EditorSessionController editor(&backend);
  editor.Open(4, 7);
  ApplicationCloseCoordinator close(&editor, nullptr, nullptr);

  QSignalSpy finished(&close, &ApplicationCloseCoordinator::ApplicationCloseFinished);
  QSignalSpy aborted(&close, &ApplicationCloseCoordinator::ApplicationCloseAborted);
  close.BeginSave();
  ProcessEvents(100);
  backend.FailClose("The disk is full.");
  ProcessEvents(100);

  EXPECT_EQ(finished.count(), 0);
  ASSERT_EQ(aborted.count(), 1);
  EXPECT_EQ(aborted.front().front().toString(), QStringLiteral("The disk is full."));
  EXPECT_FALSE(close.waiting());
}

TEST_F(ApplicationCloseCoordinatorTest, DiscardClosesTheRetainedImageBeforeQuitting) {
  DeferredCloseBackend backend;
  EditorSessionController editor(&backend);
  editor.Open(4, 7);
  backend.FailClose("The editor checkpoint failed.");
  ASSERT_TRUE(editor.has_pending_recovery());
  ApplicationCloseCoordinator close(&editor, nullptr, nullptr);
  QSignalSpy finished(&close, &ApplicationCloseCoordinator::ApplicationCloseFinished);

  close.BeginDiscard();
  ProcessEvents(100);
  EXPECT_FALSE(editor.has_pending_recovery());
  EXPECT_TRUE(close.waiting());
  EXPECT_EQ(backend.close_count_, 1);
  EXPECT_FALSE(backend.last_close_persist_);
  EXPECT_EQ(finished.count(), 0);

  backend.CompleteClose();
  ASSERT_TRUE(WaitForSignal(finished));
  EXPECT_FALSE(close.waiting());
}

TEST_F(ApplicationCloseCoordinatorTest, SaveFailureAbortsClose) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  const auto              package_path = host.project()->handler().package_path();

  DeferredCloseBackend    backend;
  EditorSessionController editor(&backend);
  editor.Open(4, 7);
  ApplicationCloseCoordinator close(&editor, nullptr, host.project());

  QSignalSpy                  finished(&close, &ApplicationCloseCoordinator::ProjectCloseFinished);
  ASSERT_TRUE(close.BeginProjectClose(/*persist=*/true).isEmpty());
  ProcessEvents(100);
  EXPECT_EQ(backend.close_count_, 1);
  EXPECT_TRUE(backend.last_close_persist_);
  backend.FailClose("The disk is full.");
  ProcessEvents(100);

  ASSERT_EQ(finished.count(), 1);
  EXPECT_FALSE(finished.front().at(0).toBool());
  EXPECT_EQ(finished.front().at(1).toString(), QStringLiteral("The disk is full."));
  // The project stays open and the editor keeps the retained image.
  EXPECT_TRUE(host.project()->ServiceReady());
  EXPECT_TRUE(host.project()->ProjectEntered());
  EXPECT_EQ(host.project()->handler().package_path(), package_path);
  EXPECT_EQ(editor.session_state(), EditorSessionState::RetainedImageFailure);
}

TEST_F(ApplicationCloseCoordinatorTest, ProjectCloseFinalizesEditorThenClosesProject) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));

  DeferredCloseBackend    backend;
  EditorSessionController editor(&backend);
  editor.Open(4, 7);
  ApplicationCloseCoordinator close(&editor, nullptr, host.project());

  QSignalSpy                  finished(&close, &ApplicationCloseCoordinator::ProjectCloseFinished);
  ASSERT_TRUE(close.BeginProjectClose(/*persist=*/false).isEmpty());
  ProcessEvents(100);
  EXPECT_FALSE(backend.last_close_persist_);
  EXPECT_TRUE(host.project()->ServiceReady());
  backend.CompleteClose();
  ProcessEvents(100);

  ASSERT_EQ(finished.count(), 1);
  EXPECT_TRUE(finished.front().at(0).toBool());
  EXPECT_FALSE(host.project()->ServiceReady());
  EXPECT_FALSE(host.project()->ProjectEntered());
  EXPECT_FALSE(host.project()->handler().project());
}

TEST_F(ApplicationCloseCoordinatorTest, ProjectCloseWaitsForTheStoppedScanWorker) {
  // #1014: the project close joined the scan worker on the UI thread. The scan here is in a
  // batch; the close waits for its worker in the event loop and then saves and closes.
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));

  BackgroundTaskController         tasks;
  MountScanCoordinatorDependencies dependencies;
  dependencies.tasks   = &tasks;
  dependencies.clock   = CreateSteadyMountScanClock();
  dependencies.watcher = std::make_unique<IdleWatcher>();
  MountScanCoordinator scans(std::move(dependencies));
  auto                 port = std::make_shared<ScanInBatchPort>();
  scans.Start(port);
  for (int step = 0; step < 200 && !port->InBatch(); ++step) {
    ProcessEvents(10);
  }
  ASSERT_TRUE(port->InBatch());

  ApplicationCloseCoordinator close(nullptr, nullptr, host.project());
  close.BindMountScans(&scans);
  QSignalSpy finished(&close, &ApplicationCloseCoordinator::ProjectCloseFinished);
  ASSERT_TRUE(close.BeginProjectClose(/*persist=*/true).isEmpty());
  ProcessEvents(100);

  // The worker is in its batch: the project is open and the close waits.
  EXPECT_FALSE(scans.IsStarted());
  EXPECT_TRUE(scans.HasStoppedWorker());
  EXPECT_TRUE(close.waiting());
  EXPECT_EQ(finished.count(), 0);
  EXPECT_TRUE(host.project()->ServiceReady());
  EXPECT_TRUE(host.project()->handler().project());

  port->Release();
  for (int step = 0; step < 200 && finished.count() == 0; ++step) {
    ProcessEvents(10);
  }

  ASSERT_EQ(finished.count(), 1);
  EXPECT_TRUE(finished.front().at(0).toBool()) << finished.front().at(1).toString().toStdString();
  EXPECT_TRUE(port->SawStopRequest());
  EXPECT_FALSE(scans.HasStoppedWorker());
  EXPECT_FALSE(close.waiting());
  EXPECT_FALSE(host.project()->handler().project());
}

TEST_F(ApplicationCloseCoordinatorTest, SaveWaitsForThePendingEditorCheckpoint) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  auto* project = host.project();
  const auto package = project->handler().package_path();
  ASSERT_FALSE(std::filesystem::exists(package));

  DeferredCloseBackend backend;
  EditorSessionController editor(&backend);
  editor.Open(4, 7);
  const auto reset_hooks = qScopeGuard([project] { project->SetLifecycleHooks({}); });
  ProjectLifecycleHooks hooks;
  hooks.finalize_editor_session = [&] { editor.Finalize(true); };
  hooks.editor_work_pending = [&] { return editor.close_in_flight(); };
  project->SetLifecycleHooks(std::move(hooks));
  QObject::connect(&editor, &EditorSessionController::StateChanged, project,
                   &ProjectModule::EvaluateEditorCheckpoint, Qt::QueuedConnection);

  QSignalSpy finished(project, &ProjectModule::projectSaveFinished);
  ASSERT_TRUE(project->SaveProject());
  EXPECT_EQ(backend.close_count_, 1);
  ProcessEvents(100);
  EXPECT_TRUE(project->project_save_pending());
  EXPECT_EQ(finished.count(), 0);
  EXPECT_FALSE(std::filesystem::exists(package));

  backend.CompleteClose();
  ASSERT_TRUE(WaitForSignal(finished, 15000));
  EXPECT_TRUE(finished.first().first().toBool()) << project->ServiceMessage().toStdString();
  EXPECT_TRUE(std::filesystem::exists(package));
  EXPECT_FALSE(project->project_save_pending());
}

TEST_F(ApplicationCloseCoordinatorTest, SaveWaitsForAnAcceptedLibraryWrite) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  auto* project = host.project();
  const auto package = project->handler().package_path();
  auto* tasks = host.background_tasks();
  BackgroundTaskSnapshot task;
  task.kind_ = BackgroundTaskKind::RatingUpdate;
  task.state_ = BackgroundTaskState::Running;
  const auto id = tasks->RegisterTask(task);

  QSignalSpy finished(project, &ProjectModule::projectSaveFinished);
  ASSERT_TRUE(project->SaveProject());
  ProcessEvents(100);
  EXPECT_EQ(finished.count(), 0);
  EXPECT_FALSE(std::filesystem::exists(package));

  tasks->FinishTask(id, BackgroundTaskState::Succeeded);
  ASSERT_TRUE(WaitForSignal(finished, 15000));
  EXPECT_TRUE(finished.first().first().toBool());
  EXPECT_TRUE(std::filesystem::exists(package));
}

TEST_F(ApplicationCloseCoordinatorTest, FailedFinalSaveKeepsProjectAvailableForRetry) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  auto* project = host.project();
  ASSERT_TRUE(SaveProjectAndWait(*project));
  const auto package = project->handler().package_path();
  QFile published(PathToQString(package));
  ASSERT_TRUE(published.open(QIODevice::ReadOnly));
  const auto bytes = published.readAll();
  published.close();
  ASSERT_FALSE(bytes.isEmpty());

  auto [folder, sync] =
      project->handler().project()->GetSleeveService()->CreateFolder(L"/", L"Pending close");
  ASSERT_TRUE(sync.success_);
  ASSERT_TRUE(folder);
  const auto folder_id = folder->element_id_;

  QString error;
  auto lock = project_pack::LockPackedProjectWrite(package, &error);
  ASSERT_TRUE(lock) << error.toStdString();
  auto* close = host.application_close();
  QSignalSpy finished(close, &ApplicationCloseCoordinator::ProjectCloseFinished);
  ASSERT_TRUE(close->BeginProjectClose(true).isEmpty());
  EXPECT_TRUE(close->waiting());
  EXPECT_TRUE(project->ProjectEntered());
  ASSERT_TRUE(WaitForSignal(finished, 15000));
  EXPECT_FALSE(finished.first().first().toBool());
  EXPECT_FALSE(finished.first().at(1).toString().isEmpty());
  EXPECT_TRUE(project->ProjectEntered());
  EXPECT_EQ(project->handler().package_path(), package);
  EXPECT_TRUE(project->handler().project()->GetStorage()->GetElementStore().GetElementById(
      folder_id));
  ASSERT_TRUE(published.open(QIODevice::ReadOnly));
  EXPECT_EQ(published.readAll(), bytes);
  published.close();

  lock.reset();
  finished.clear();
  ASSERT_TRUE(close->BeginProjectClose(true).isEmpty());
  ASSERT_TRUE(WaitForSignal(finished, 15000));
  EXPECT_TRUE(finished.first().first().toBool());
  EXPECT_FALSE(project->ServiceReady());

  QSignalSpy reopened(project, &ProjectModule::ProjectChanged);
  ASSERT_TRUE(project->LoadProject(PathToQString(package)));
  ASSERT_TRUE(WaitForSignal(reopened, 15000));
  ASSERT_TRUE(project->ProjectEntered());
  EXPECT_TRUE(project->handler().project()->GetStorage()->GetElementStore().GetElementById(
      folder_id));
}

TEST_F(ApplicationCloseCoordinatorTest, ProjectCloseIsRejectedWithoutLoadedProject) {
  ApplicationModuleHost       host;
  ApplicationCloseCoordinator close(host.editor_session(), host.workspace_router(), host.project());
  EXPECT_FALSE(close.BeginProjectClose(true).isEmpty());
  EXPECT_FALSE(close.waiting());
}

}  // namespace
}  // namespace altraw::ui::test

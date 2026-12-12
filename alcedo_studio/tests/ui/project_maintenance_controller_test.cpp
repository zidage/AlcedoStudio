// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: Apache-2.0
#include <QFile>
#include <QSignalSpy>
#include <QTest>
#include <QUrl>
#include <chrono>
#include <fstream>
#include <future>

#include "../automation/automation_in_process_session.hpp"
#include "../support/project_maintenance_fixture.hpp"
#include "app/mount_service.hpp"
#include "app/project_package_service.hpp"
#include "sleeve/storage.hpp"
#include "storage/mapper/sleeve/element/file_mapper.hpp"
#include "support/storage_test_access.hpp"
#include "ui/album_backend_test_fixture.hpp"
#include "ui/alcedo_main/album_backend/application_module_host.hpp"
#include "ui/alcedo_main/album_backend/folder_controller.hpp"
#include "ui/alcedo_main/album_backend/mount_scan_coordinator.hpp"
#include "ui/alcedo_main/album_backend/path_utils.hpp"
#include "ui/alcedo_main/automation/automation_project_commands.hpp"

namespace alcedo::ui {
namespace {
class ProjectMaintenanceControllerTest : public ::testing::Test {
 protected:
  void Open(ApplicationModuleHost& host) {
    QSignalSpy loaded(host.project(), &ProjectModule::ProjectChanged);
    ASSERT_TRUE(host.project()->CreateProjectInFolderNamed(directory_.path(),
                                                           QStringLiteral("Maintenance")));
    ASSERT_TRUE(loaded.wait(15000));
    ASSERT_TRUE(host.project()->ServiceReady());
    EXPECT_EQ(host.maintenance()->ProjectPath(),
              QString::fromStdWString(host.project()->handler().package_path().wstring()));
  }
  void ImportDuplicates(ApplicationModuleHost& host) {
    const auto source = std::filesystem::path(directory_.path().toStdWString()) / "photo.jpg";
    const auto resources = std::filesystem::path(TEST_IMG_PATH).parent_path();
    std::filesystem::copy_file(resources / "raster/adobe_rgb_exif_r03_no_icc.jpg", source);
    ASSERT_NO_FATAL_FAILURE(ImportPhotos(host, {source, source}));
  }
  void ImportPhotos(ApplicationModuleHost& host, const std::vector<image_path_t>& sources) {
    auto completion   = std::make_shared<std::promise<ImportResult>>();
    auto future       = completion->get_future();
    auto job          = std::make_shared<ImportJob>();
    job->on_finished_ = [completion](const auto& result) { completion->set_value(result); };
    ImportOptions options;
    options.skip_duplicates = false;
    host.project()->handler().import_service()->ImportToFolder(sources, {}, options, job);
    ASSERT_EQ(future.wait_for(std::chrono::seconds(90)), std::future_status::ready);
    ASSERT_EQ(future.get().imported_, sources.size());
    host.project()->handler().import_service()->SyncImports(job->import_log_->Snapshot(), L"");
    ASSERT_TRUE(job->IsCancelationAcked());
  }
  auto ScanAndSelect(ApplicationModuleHost& host) -> uint {
    return ScanAndSelect(*host.maintenance());
  }
  auto ScanAndSelect(ProjectMaintenanceController& controller) -> uint {
    QSignalSpy scanned(&controller, &ProjectMaintenanceController::ScanFinished);
    if (!controller.Scan() || !scanned.wait(15000)) return 0;
    for (const auto& value : controller.Model()->ReadPage()) {
      const auto row = value.toMap();
      if (row.value("removable").toBool()) return row.value("entryId").toUInt();
    }
    return 0;
  }
  QTemporaryDir directory_{alcedo::test::MaintenanceTestDirectory()};
};
TEST_F(ProjectMaintenanceControllerTest, NoLoadedProjectDisablesScanAndApply) {
  ApplicationModuleHost host;
  EXPECT_FALSE(host.maintenance()->Available());
  EXPECT_TRUE(host.maintenance()->ProjectPath().isEmpty());
  EXPECT_FALSE(host.maintenance()->Scan());
  EXPECT_FALSE(host.maintenance()->ApplyIds({1}));
}
TEST_F(ProjectMaintenanceControllerTest, EnabledScanPackagesMarksAndReviewOnlyKeepsThem) {
  ApplicationModuleHost host;
  Open(host);
  ImportDuplicates(host);
  const auto directory = std::filesystem::path(directory_.path().toStdWString());
  const auto source    = directory / "photo.jpg";
  const auto original  = directory / "original.jpg";
  std::filesystem::copy_file(source, original);
  std::ofstream(source, std::ios::binary) << "replacement source";
  auto*      maintenance = host.maintenance();
  QSignalSpy scanned(maintenance, &ProjectMaintenanceController::ScanFinished);
  ASSERT_TRUE(maintenance->Scan(true));
  ASSERT_TRUE(scanned.wait(15000));
  ASSERT_TRUE(scanned.takeFirst().front().toBool()) << maintenance->Error().toStdString();
  EXPECT_EQ(maintenance->SourceChangedEntries().size(), 2);
  EXPECT_EQ(maintenance->Model()->MatchingCount(), 2);
  EXPECT_FALSE(maintenance->Model()->CanSelectDuplicates());
  EXPECT_FALSE(maintenance->Model()->CanSelectMissing());
  EXPECT_TRUE(maintenance->Message().contains(QStringLiteral("No entries can be removed.")));

  ProjectPackageService packages;
  std::filesystem::path db, meta;
  QString               error;
  ASSERT_TRUE(packages.UnpackProjectToWorkspace(host.project()->handler().package_path(), directory,
                                                QStringLiteral("marked"), &db, &meta, &error))
      << error.toStdString();
  Storage saved(db);
  EXPECT_EQ(saved.GetSourceFileStore().ReadChangedEntryIds().size(), 2);

  std::filesystem::copy_file(original, source, std::filesystem::copy_options::overwrite_existing);
  ASSERT_TRUE(maintenance->Scan(false));
  ASSERT_TRUE(scanned.wait(15000));
  ASSERT_TRUE(scanned.takeFirst().front().toBool()) << maintenance->Error().toStdString();
  EXPECT_EQ(maintenance->SourceChangedEntries().size(), 2);
  ASSERT_TRUE(maintenance->Scan(true));
  ASSERT_TRUE(scanned.wait(15000));
  ASSERT_TRUE(scanned.takeFirst().front().toBool()) << maintenance->Error().toStdString();
  EXPECT_TRUE(maintenance->SourceChangedEntries().isEmpty());
}
TEST_F(ProjectMaintenanceControllerTest, DialogReopenShowsCurrentScan) {
  ApplicationModuleHost host;
  Open(host);
  auto*      maintenance = host.maintenance();
  QSignalSpy scanned(maintenance, &ProjectMaintenanceController::ScanFinished);
  ASSERT_TRUE(maintenance->Scan());
  EXPECT_TRUE(maintenance->Scanning());
  EXPECT_EQ(host.background_tasks()->RunningCount(), 1);
  ASSERT_TRUE(scanned.wait(15000));
  EXPECT_TRUE(scanned.front().front().toBool());
  EXPECT_EQ(maintenance->State(), QStringLiteral("review"));
  EXPECT_EQ(maintenance->Model()->rowCount(), 0);
  // Opening a view reads this same host-owned controller; no view owns the scan lifetime.
  EXPECT_EQ(host.maintenance(), maintenance);
  EXPECT_FALSE(maintenance->Busy());
}
TEST_F(ProjectMaintenanceControllerTest, ConflictingMarkSaveRequiresConfirmationToReloadNewerSave) {
  ApplicationModuleHost earlier;
  ASSERT_NO_FATAL_FAILURE(Open(earlier));
  ASSERT_NO_FATAL_FAILURE(ImportDuplicates(earlier));
  ASSERT_TRUE(test::SaveProjectAndWait(*earlier.project()));
  auto& maintenance = *earlier.maintenance();
  EXPECT_FALSE(maintenance.ReopenAfterConflict(true));
  const auto            package    = earlier.project()->handler().package_path();
  const auto            earlier_db = earlier.project()->handler().db_path();

  ApplicationModuleHost later;
  QSignalSpy            newer_loaded(later.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(later.project()->LoadProject(maintenance.ProjectPath()));
  ASSERT_TRUE(newer_loaded.wait(15000));
  const auto directory   = std::filesystem::path(directory_.path().toStdWString());
  const auto newer_photo = directory / "newer-photo.jpg";
  std::filesystem::copy_file(directory / "photo.jpg", newer_photo);
  ASSERT_NO_FATAL_FAILURE(ImportPhotos(later, {newer_photo}));
  ASSERT_TRUE(test::SaveProjectAndWait(*later.project()));
  const auto newer_digest = ProjectMaintenancePackage::Digest(package);

  // An enabled source-change scan is also a Maintenance writer and cannot replace the package.
  std::ofstream(directory / "photo.jpg", std::ios::binary) << "replacement source";
  QSignalSpy scanned(&maintenance, &ProjectMaintenanceController::ScanFinished);
  ASSERT_TRUE(maintenance.Scan(true));
  ASSERT_TRUE(scanned.wait(15000));
  EXPECT_FALSE(scanned.front().front().toBool());
  EXPECT_TRUE(maintenance.HasPackageConflict());
  EXPECT_FALSE(earlier.mount_scans()->IsStarted());
  EXPECT_FALSE(maintenance.ReopenAfterConflict(false));
  EXPECT_EQ(earlier.project()->handler().db_path(), earlier_db);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(package), newer_digest);

  // A failed verified reopen keeps the old workspace and allows a retry.
  const auto saved_copy = directory / "newer.alcd";
  std::filesystem::copy_file(package, saved_copy);
  QFile damaged(maintenance.ProjectPath());
  ASSERT_TRUE(damaged.open(QIODevice::ReadWrite));
  const auto offset = damaged.size() - 1;
  ASSERT_TRUE(damaged.seek(offset));
  char byte = 0;
  ASSERT_EQ(damaged.read(&byte, 1), 1);
  byte ^= 1;
  ASSERT_TRUE(damaged.seek(offset));
  ASSERT_EQ(damaged.write(&byte, 1), 1);
  damaged.close();
  QSignalSpy reload_state(earlier.project(), &ProjectModule::ProjectLoadStateChanged);
  ASSERT_TRUE(maintenance.ReopenAfterConflict(true));
  ASSERT_TRUE(reload_state.wait(15000));
  EXPECT_TRUE(maintenance.HasPackageConflict());
  EXPECT_FALSE(earlier.mount_scans()->IsStarted());
  EXPECT_EQ(earlier.project()->handler().db_path(), earlier_db);
  std::filesystem::copy_file(saved_copy, package,
                             std::filesystem::copy_options::overwrite_existing);

  QSignalSpy reloaded(earlier.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(maintenance.ReopenAfterConflict(true));
  ASSERT_TRUE(reloaded.wait(15000));
  EXPECT_FALSE(maintenance.HasPackageConflict());
  EXPECT_NE(earlier.project()->handler().db_path(), earlier_db);
  const auto reopened_storage = earlier.project()->handler().project()->GetStorage();
  EXPECT_EQ(reopened_storage->GetElementStore().CountFilesInFolder(0), 3);
  EXPECT_EQ(reopened_storage->GetProjectMaintenanceStore().Inspect(3).source_path, newer_photo);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(package), newer_digest);
}
TEST_F(ProjectMaintenanceControllerTest, ScanCancelLeavesApplyDisabled) {
  ApplicationModuleHost host;
  Open(host);
  auto*      maintenance = host.maintenance();
  QSignalSpy scanned(maintenance, &ProjectMaintenanceController::ScanFinished);
  {
    auto guard = StorageTestAccess::GetDatabase(*host.project()->handler().project()->GetStorage())
                     .GetConnectionGuard();
    auto lock = guard.Lock();
    ASSERT_TRUE(maintenance->Scan());
    maintenance->CancelScan();
  }
  ASSERT_TRUE(scanned.wait(15000));
  EXPECT_FALSE(scanned.front().front().toBool());
  EXPECT_FALSE(maintenance->ApplyIds({1}));
  EXPECT_EQ(maintenance->Model()->SelectedCount(), 0);
}
TEST_F(ProjectMaintenanceControllerTest, ProjectChangeReleasesOldResultsAfterScanCancellation) {
  ApplicationModuleHost host;
  Open(host);
  ASSERT_TRUE(host.maintenance()->Scan());
  QSignalSpy closed(host.application_close(), &ApplicationCloseCoordinator::ProjectCloseFinished);
  ASSERT_TRUE(host.application_close()->BeginProjectClose(false).isEmpty());
  ASSERT_TRUE(closed.wait(15000));
  EXPECT_TRUE(closed.front().front().toBool());
  EXPECT_FALSE(host.maintenance()->Available());
  EXPECT_EQ(host.maintenance()->Model()->rowCount(), 0);
  EXPECT_FALSE(host.maintenance()->Busy());
}
TEST_F(ProjectMaintenanceControllerTest, RemoveSelectedCommandRequiresExplicitIds) {
  ApplicationModuleHost                 host;
  automation::AutomationCommandRegistry registry;
  QString                               error;
  ASSERT_TRUE(automation::RegisterAutomationProjectCommands(registry, &host, &error))
      << error.toStdString();
  EXPECT_TRUE(registry.Contains(QStringLiteral("project.maintenance.scan")));
  EXPECT_TRUE(registry.Contains(QStringLiteral("project.maintenance.remove_selected")));
  const auto commands = registry.Describe();
  for (const auto& command : commands)
    if (command.toObject().value("method") ==
        QStringLiteral("project.maintenance.remove_selected")) {
      const auto schema = command.toObject().value("params_schema").toObject();
      // Dispatch validation is also covered by the shared automation schema suite.
      EXPECT_TRUE(schema.value("required").toArray().contains(QStringLiteral("element_ids")));
    }
}
TEST_F(ProjectMaintenanceControllerTest, FirstPackagePublicationReopensAndReportsActualCounts) {
  ApplicationModuleHost host;
  Open(host);
  ImportDuplicates(host);
  const auto id = ScanAndSelect(host);
  ASSERT_NE(id, 0);
  const auto path          = host.project()->handler().package_path();
  ASSERT_FALSE(std::filesystem::exists(path));
  bool       progress_seen = false;
  QObject::connect(host.maintenance(), &ProjectMaintenanceController::Changed, &host, [&] {
    if (host.maintenance()->ProgressDeterminate()) {
      progress_seen = true;
      EXPECT_EQ(host.maintenance()->RemovedCount(), 0);
      EXPECT_EQ(host.maintenance()->TotalEntries(), 1);
      EXPECT_LE(host.maintenance()->ProcessedEntries(), 1);
    }
  });
  QSignalSpy finished(host.maintenance(), &ProjectMaintenanceController::Finished);
  ASSERT_TRUE(host.maintenance()->ApplyIds({id}));
  automation::AutomationCommandRegistry registry;
  QString                               error;
  ASSERT_TRUE(automation::RegisterAutomationProjectCommands(registry, &host, &error));
  EXPECT_TRUE(registry.AdmitStateChange().has_value());
  EXPECT_FALSE(host.images()
                   ->SetImageDescription(id, QStringLiteral("Must be rejected"))
                   .value("success")
                   .toBool());
  ASSERT_TRUE(finished.wait(30000));
  ASSERT_TRUE(finished.front().front().toBool()) << host.maintenance()->Error().toStdString();
  EXPECT_TRUE(progress_seen);
  EXPECT_EQ(host.maintenance()->ProcessedEntries(), 1);
  EXPECT_FALSE(host.maintenance()->ProgressDeterminate());
  EXPECT_EQ(host.maintenance()->RemovedCount(), 1);
  EXPECT_EQ(host.maintenance()->RetainedCount(), 1);
  EXPECT_TRUE(std::filesystem::exists(path));
  EXPECT_EQ(host.project()->handler().package_path(), path);
  EXPECT_EQ(
      host.project()->handler().project()->GetStorage()->GetElementStore().CountFilesInFolder(0),
      1);
  EXPECT_TRUE(host.maintenance()->BackupVerified());
  EXPECT_FALSE(registry.AdmitStateChange().has_value());
  QSignalSpy scanned(host.maintenance(), &ProjectMaintenanceController::ScanFinished);
  ASSERT_TRUE(host.maintenance()->Scan());
  ASSERT_TRUE(scanned.wait(15000));
  EXPECT_EQ(host.maintenance()->Model()->MatchingCount(), 0);
}
TEST_F(ProjectMaintenanceControllerTest, ApplyWaitsForMountWorkerAndRestartsScansAfterReopen) {
  ApplicationModuleHost host;
  Open(host);
  ImportDuplicates(host);
  const auto id = ScanAndSelect(host);
  ASSERT_NE(id, 0);
  auto& scans = *host.mount_scans();
  ASSERT_TRUE(scans.IsStarted());

  QSignalSpy finished(host.maintenance(), &ProjectMaintenanceController::Finished);
  bool       package_started = false;
  QObject::connect(host.maintenance(), &ProjectMaintenanceController::Changed, &host, [&] {
    const auto state = host.maintenance()->State();
    if (state == QStringLiteral("applying") || state == QStringLiteral("reopening")) {
      package_started = true;
      EXPECT_FALSE(scans.IsStarted());
    }
  });

  std::promise<void> finish_mount_operation;
  const auto         can_finish = finish_mount_operation.get_future().share();
  const bool mount_started      = scans.RunMountOperation([can_finish] { can_finish.wait(); }, {});
  EXPECT_TRUE(mount_started);
  const bool apply_started = host.maintenance()->ApplyIds({id});
  QTest::qWait(100);
  EXPECT_FALSE(package_started);
  EXPECT_FALSE(scans.RunMountOperation([] {}, {}));
  finish_mount_operation.set_value();

  ASSERT_TRUE(apply_started);
  ASSERT_TRUE(finished.wait(30000));
  EXPECT_TRUE(finished.front().front().toBool()) << host.maintenance()->Error().toStdString();
  EXPECT_TRUE(package_started);
  EXPECT_TRUE(scans.IsStarted());
}

TEST_F(ProjectMaintenanceControllerTest, MountsStayPausedAfterConflictUntilTheNewerSaveLoads) {
  // A directory notification cannot run the pending scan before Maintenance reaches its
  // stop/restart boundary. The actual mount coordinator still scans on project open.
  ApplicationModuleHost earlier(nullptr, {}, {}, MountWatcherMode::kOff);
  ASSERT_NO_FATAL_FAILURE(Open(earlier));
  ASSERT_NO_FATAL_FAILURE(ImportDuplicates(earlier));
  const auto directory         = std::filesystem::path(directory_.path().toStdWString());
  const auto mounted_directory = directory / "mounted";
  std::filesystem::create_directory(mounted_directory);
  earlier.folders()->MountFolder(QUrl::fromLocalFile(album_util::PathToQString(mounted_directory)));
  auto* earlier_mounts = earlier.project()->handler().project()->GetMountService().get();
  ASSERT_TRUE(QTest::qWaitFor(
      [&] { return earlier_mounts->ListMounts().size() == 1 && earlier.IsIdle(); }, 15000));
  const auto mount_folder_id = earlier_mounts->ListMounts().front().record.root_folder_id;
  ASSERT_TRUE(test::SaveProjectAndWait(*earlier.project()));
  const auto selected = ScanAndSelect(earlier);
  ASSERT_NE(selected, 0);
  auto&                 maintenance = *earlier.maintenance();
  const auto            package     = earlier.project()->handler().package_path();

  ApplicationModuleHost later(nullptr, {}, {}, MountWatcherMode::kOff);
  QSignalSpy            later_loaded(later.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(later.project()->LoadProject(maintenance.ProjectPath()));
  ASSERT_TRUE(later_loaded.wait(15000));
  ASSERT_TRUE(QTest::qWaitFor([&] { return later.IsIdle(); }, 15000));
  const auto newer_photo = directory / "saved-by-later-session.jpg";
  std::filesystem::copy_file(directory / "photo.jpg", newer_photo);
  ASSERT_NO_FATAL_FAILURE(ImportPhotos(later, {newer_photo}));
  ASSERT_TRUE(test::SaveProjectAndWait(*later.project()));
  const auto newer_digest = ProjectMaintenancePackage::Digest(package);
  auto&      later_store =
      later.project()->handler().project()->GetStorage()->GetProjectMaintenanceStore();
  const auto ordinary_ids = later_store.ListEntryIds(0);
  ASSERT_EQ(ordinary_ids.size(), 3);
  const auto newer_id = ordinary_ids.back();
  ASSERT_EQ(later_store.Inspect(newer_id).source_path, newer_photo);

  std::filesystem::copy_file(directory / "photo.jpg", mounted_directory / "pending.jpg");
  ASSERT_TRUE(earlier.mount_scans()->IsStarted());
  ASSERT_TRUE(earlier.IsIdle());
  ASSERT_EQ(earlier_mounts->ListMounts().front().present_count, 0);
  ASSERT_EQ(ProjectMaintenancePackage::Digest(package), newer_digest);

  QSignalSpy finished(&maintenance, &ProjectMaintenanceController::Finished);
  ASSERT_TRUE(maintenance.ApplyIds({selected}));
  ASSERT_TRUE(finished.wait(30000));
  ASSERT_FALSE(finished.front().front().toBool());
  ASSERT_TRUE(maintenance.HasPackageConflict());
  EXPECT_FALSE(maintenance.Scan());
  ASSERT_TRUE(QTest::qWaitFor([&] { return earlier.IsIdle(); }, 15000));
  EXPECT_FALSE(earlier.mount_scans()->IsStarted());
  EXPECT_EQ(earlier_mounts->ListMounts().front().present_count, 0);
  ASSERT_EQ(ProjectMaintenancePackage::Digest(package), newer_digest);

  QSignalSpy reloaded(earlier.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(maintenance.ReopenAfterConflict(true));
  ASSERT_TRUE(reloaded.wait(15000));
  ASSERT_TRUE(QTest::qWaitFor(
      [&] { return earlier.mount_scans()->IsStarted() && earlier.IsIdle(); }, 15000));

  ProjectPackageService packages;
  std::filesystem::path readback_db, readback_meta;
  QString               error;
  ASSERT_TRUE(packages.UnpackProjectToWorkspace(package, directory, QStringLiteral("readback"),
                                                &readback_db, &readback_meta, &error))
      << error.toStdString();
  Storage readback(readback_db);
  EXPECT_EQ(readback.GetProjectMaintenanceStore().Inspect(newer_id).source_path, newer_photo);
  EXPECT_EQ(readback.GetElementStore().CountFilesInFolder(mount_folder_id), 1);
}

TEST_F(ProjectMaintenanceControllerTest, InvalidNumericIdsCannotStartBackupOrRemoval) {
  ApplicationModuleHost host;
  Open(host);
  ImportDuplicates(host);
  const auto id = ScanAndSelect(host);
  ASSERT_NE(id, 0);
  const std::vector<QVariantList> invalid{
      {static_cast<double>(id) + 0.25}, {QString::number(id)}, {true}, {0}, {-1}, {4294967296.0}};
  for (const auto& values : invalid) {
    EXPECT_FALSE(host.maintenance()->ApplyIds(values));
    EXPECT_FALSE(host.maintenance()->Busy());
    EXPECT_TRUE(host.maintenance()->BackupPath().isEmpty());
  }
  EXPECT_EQ(
      host.project()->handler().project()->GetStorage()->GetElementStore().CountFilesInFolder(0),
      2);
}
TEST_F(ProjectMaintenanceControllerTest, AlreadyAdmittedRatingFinishesBeforeCapture) {
  ApplicationModuleHost host;
  Open(host);
  ImportDuplicates(host);
  const auto id = ScanAndSelect(host);
  ASSERT_NE(id, 0);
  QSignalSpy finished(host.maintenance(), &ProjectMaintenanceController::Finished);
  {
    auto guard = StorageTestAccess::GetDatabase(*host.project()->handler().project()->GetStorage())
                     .GetConnectionGuard();
    auto               lock     = guard.Lock();
    const auto         image_id = FileMapper(guard.conn_).GetBoundImageById(id);
    const QVariantList targets{QVariantMap{{"elementId", id}, {"imageId", image_id}}};
    ASSERT_TRUE(host.images()->StartSetImageRatings(targets, 4).value("started").toBool());
    ASSERT_TRUE(host.maintenance()->ApplyIds({id}));
    EXPECT_TRUE(host.maintenance()->BackupPath().isEmpty());
  }
  ASSERT_TRUE(finished.wait(30000));
  EXPECT_FALSE(finished.front().front().toBool());
  EXPECT_EQ(host.maintenance()->RemovedCount(), 0);
  EXPECT_EQ(
      host.project()->handler().project()->GetStorage()->GetElementStore().CountFilesInFolder(0),
      2);
  EXPECT_EQ(host.images()->GetImageRating(id, 0).value("rating").toInt(), 4);
}
TEST_F(ProjectMaintenanceControllerTest, ActivationFailureRestoresVerifiedBackupAndReopens) {
  ApplicationModuleHost host;
  Open(host);
  ImportDuplicates(host);
  ProjectMaintenanceService service;
  int                       attempts = 0;
  MaintenanceOperationHooks hooks;
  hooks.reopen_project = [&](const QString& path) {
    return ++attempts == 1 ? false : host.project_launch()->BeginOpen(path);
  };
  ProjectMaintenanceController controller(service, *host.project(), *host.project_launch(),
                                          *host.editor_session(), *host.background_tasks(),
                                          *host.interaction_policy(), nullptr, std::move(hooks));
  const auto                   id = ScanAndSelect(controller);
  ASSERT_NE(id, 0);
  QSignalSpy finished(&controller, &ProjectMaintenanceController::Finished);
  ASSERT_TRUE(controller.ApplyIds({id}));
  ASSERT_TRUE(finished.wait(30000));
  EXPECT_FALSE(finished.front().front().toBool());
  EXPECT_EQ(attempts, 2);
  EXPECT_FALSE(controller.Busy());
  EXPECT_EQ(controller.RemovedCount(), 0);
  EXPECT_EQ(
      host.project()->handler().project()->GetStorage()->GetElementStore().CountFilesInFolder(0),
      2);
  EXPECT_TRUE(controller.Error().contains(QStringLiteral("restored and reopened")));
}
TEST_F(ProjectMaintenanceControllerTest, RestoreFailureReportsBothErrorsAndKeepsWritesDisabled) {
  ApplicationModuleHost host;
  Open(host);
  ImportDuplicates(host);
  ProjectMaintenanceService service;
  MaintenanceOperationHooks hooks;
  hooks.reopen_project = [](const QString&) { return false; };
  hooks.create_package = [] {
    return std::make_shared<ProjectMaintenancePackage>([](auto stage) {
      if (stage == MaintenancePackageStage::Restoration)
        throw std::runtime_error("Injected restoration failure");
    });
  };
  ProjectMaintenanceController controller(service, *host.project(), *host.project_launch(),
                                          *host.editor_session(), *host.background_tasks(),
                                          *host.interaction_policy(), nullptr, std::move(hooks));
  const auto                   id = ScanAndSelect(controller);
  ASSERT_NE(id, 0);
  QSignalSpy finished(&controller, &ProjectMaintenanceController::Finished);
  ASSERT_TRUE(controller.ApplyIds({id}));
  ASSERT_TRUE(finished.wait(30000));
  EXPECT_FALSE(finished.front().front().toBool());
  EXPECT_TRUE(controller.Busy()) << controller.Error().toStdString();
  EXPECT_EQ(controller.State(), QStringLiteral("recovery"));
  EXPECT_TRUE(controller.Error().contains(QStringLiteral("reopening could not start")));
  EXPECT_TRUE(controller.Error().contains(QStringLiteral("Injected restoration failure")));
  EXPECT_FALSE(host.interaction_policy()->CanChangeStateAsUser());
  EXPECT_TRUE(
      std::filesystem::exists(std::filesystem::path(controller.BackupPath().toStdWString())));
  EXPECT_EQ(controller.RemovedCount(), 0);
  // The process exits after this assertion; release its test task without resuming any writer.
  for (const auto& task : host.background_tasks()->Tasks()) {
    const auto row = task.toMap();
    if (row.value("kind") == QStringLiteral("maintenanceApply"))
      host.background_tasks()->FinishTask(row.value("id").toString(), BackgroundTaskState::Failed);
  }
}
TEST_F(ProjectMaintenanceControllerTest,
       CommandsPreserveProtectedRowsAndReportActualRemovalAfterReopen) {
  automation::test::InProcessAutomationSession session;
  session.CallResult(QStringLiteral("project.create"),
                     {{"folder", directory_.path()}, {"name", "commands"}});
  auto& host = session.host();
  ImportDuplicates(host);
  QJsonObject scan;
  {
    ProjectMaintenanceStore store(
        StorageTestAccess::GetDatabase(*host.project()->handler().project()->GetStorage()));
    const auto              before = store.RetainedRowDigests({}, {}, false);
    scan                           = session.CallResult(QStringLiteral("project.maintenance.scan"));
    EXPECT_EQ(store.RetainedRowDigests({}, {}, false), before);
  }
  uint removable = 0, retained = 0;
  for (const auto& value : scan.value("findings").toArray()) {
    const auto row = value.toObject();
    if (row.value("removable").toBool())
      removable = row.value("entryId").toInt();
    else
      retained = row.value("entryId").toInt();
  }
  ASSERT_NE(removable, 0);
  ASSERT_NE(retained, 0);
  auto refused = session.Call(QStringLiteral("project.maintenance.remove_selected"), {});
  ASSERT_TRUE(refused);
  EXPECT_TRUE(refused->error.has_value());
  refused = session.Call(QStringLiteral("project.maintenance.remove_selected"),
                         {{"element_ids", QJsonArray{static_cast<int>(retained)}}});
  ASSERT_TRUE(refused);
  EXPECT_TRUE(refused->error.has_value());
  const auto result =
      session.CallResult(QStringLiteral("project.maintenance.remove_selected"),
                         {{"element_ids", QJsonArray{static_cast<int>(removable)}}});
  EXPECT_EQ(result.value("removed_count").toInt(), 1);
  EXPECT_EQ(result.value("retained_count").toInt(), 1);
  EXPECT_FALSE(result.value("backup_path").toString().isEmpty());
  session.CallResult(QStringLiteral("project.save"));
  const auto second = session.CallResult(QStringLiteral("project.maintenance.scan"));
  EXPECT_EQ(second.value("matching_count").toInt(), 0);
}
TEST_F(ProjectMaintenanceControllerTest, ExternalPackageChangeDuringActivationKeepsCurrentFile) {
  ApplicationModuleHost host;
  Open(host);
  ImportDuplicates(host);
  ProjectMaintenanceService                  service;
  std::shared_ptr<ProjectMaintenancePackage> operation;
  std::filesystem::path                      original;
  std::string                                external_digest;
  MaintenanceOperationHooks                  hooks;
  hooks.create_package = [&] {
    operation = std::make_shared<ProjectMaintenancePackage>();
    return operation;
  };
  hooks.reopen_project = [&](const QString& path) {
    original = std::filesystem::path(path.toStdWString());
    std::filesystem::copy_file(operation->BackupPath(), original,
                               std::filesystem::copy_options::overwrite_existing);
    external_digest = ProjectMaintenancePackage::Digest(original);
    return host.project_launch()->BeginOpen(path);
  };
  ProjectMaintenanceController controller(service, *host.project(), *host.project_launch(),
                                          *host.editor_session(), *host.background_tasks(),
                                          *host.interaction_policy(), nullptr, std::move(hooks));
  const auto                   id = ScanAndSelect(controller);
  ASSERT_NE(id, 0);
  QSignalSpy finished(&controller, &ProjectMaintenanceController::Finished);
  ASSERT_TRUE(controller.ApplyIds({id}));
  ASSERT_TRUE(finished.wait(30000));
  EXPECT_FALSE(finished.front().front().toBool());
  EXPECT_TRUE(controller.Busy());
  EXPECT_EQ(controller.RemovedCount(), 0);
  ASSERT_FALSE(original.empty()) << controller.Error().toStdString();
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original), external_digest);
  EXPECT_FALSE(host.interaction_policy()->CanChangeStateAsUser());
  for (const auto& task : host.background_tasks()->Tasks()) {
    const auto row = task.toMap();
    if (row.value("kind") == QStringLiteral("maintenanceApply"))
      host.background_tasks()->FinishTask(row.value("id").toString(), BackgroundTaskState::Failed);
  }
}
}  // namespace
}  // namespace alcedo::ui

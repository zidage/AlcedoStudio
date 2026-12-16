// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <QTemporaryDir>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#include "app/import_service.hpp"
#include "app/photo_stack_service.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_maintenance_package.hpp"
#include "app/project_maintenance_service.hpp"
#include "app/project_package_writer.hpp"
#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_orm.hpp"
#include "support/storage_test_access.hpp"

namespace alcedo {
namespace {

using namespace std::chrono_literals;
constexpr auto kWorkerTimeout   = 15s;
constexpr auto kPublicationWait = 250ms;

auto PackageTestDirectory() -> QString {
  const auto root =
      std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() /
      "build/tmp/project_maintenance/packages";
  std::filesystem::create_directories(root);
  return QString::fromStdWString((root / "case-XXXXXX").wstring());
}
class ProjectMaintenanceApplyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(directory_.isValid());
    root_    = std::filesystem::path(directory_.path().toStdWString());
    project_ = std::make_shared<ProjectService>(root_ / "project.db", root_ / "project.json");
    source_  = root_ / "photo.jpg";
    std::filesystem::copy_file(
        std::filesystem::path(ALCEDO_RASTER_FIXTURE_DIR) / "adobe_rgb_exif_r03_no_icc.jpg",
        source_);
    ASSERT_NO_FATAL_FAILURE(ImportPhotos(project_, {source_, source_}));
    ASSERT_TRUE(service_.Scan(project_->GetStorage()->GetProjectMaintenanceStore()));
    for (const auto& finding : service_.Findings())
      if (finding.removable) ids_.push_back(finding.evidence.entry_id);
    ASSERT_EQ(ids_.size(), 1);
    removals_ = service_.Selection(ids_);
    original_ = root_ / "Test.alcd";
    ASSERT_NO_FATAL_FAILURE(SavePackage(project_, root_ / "baseline.db"));
  }

  /// Import and persist photo rows through the same owners for either live project session.
  void ImportPhotos(const std::shared_ptr<ProjectService>& project,
                    const std::vector<image_path_t>&       paths) {
    ImportServiceImpl importer(project->GetSleeveService(), project->GetImagePoolService(),
                               std::make_shared<PipelineMgmtService>(project->GetStorage()));
    auto              job        = std::make_shared<ImportJob>();
    auto              completion = std::make_shared<std::promise<ImportResult>>();
    auto              future     = completion->get_future();
    job->on_finished_ = [completion](const auto& result) { completion->set_value(result); };
    ImportOptions options;
    options.skip_duplicates = false;
    importer.ImportToFolder(paths, {}, options, job);
    ASSERT_EQ(future.wait_for(std::chrono::seconds(90)), std::future_status::ready);
    ASSERT_EQ(future.get().imported_, paths.size());
    importer.SyncImports(job->import_log_->Snapshot(), L"");
  }

  /// Save a live session with its expected package checksum through the package owner.
  void SavePackage(const std::shared_ptr<ProjectService>& project, const image_path_t& database) {
    project->SaveProject(project->GetMetaPath());
    QString error;
    const auto package_owner = project->GetProjectPackageService();
    ASSERT_TRUE(package_owner->CreateLiveDbSnapshot(project, database, &error))
        << error.toStdString();
    ASSERT_TRUE(
        package_owner->SaveProjectPackage(original_, project->GetMetaPath(), database, &error))
        << error.toStdString();
  }
  auto Count(Database& database, const std::string& table) -> int64_t {
    auto guard = database.GetConnectionGuard();
    auto lock  = guard.Lock();
    return duckorm::select_int64(guard.conn_, duckorm::expr::raw("SELECT count(*) FROM " + table))
        .value();
  }
  auto LiveCount() -> int64_t {
    return Count(StorageTestAccess::GetDatabase(*project_->GetStorage()), "Image");
  }
  /// Read the encoding used for the pipeline documents in an unpacked project database.
  auto HasCompressedPipelineDocuments(Storage& storage) -> bool {
    auto guard = StorageTestAccess::GetDatabase(storage).GetConnectionGuard();
    auto lock  = guard.Lock();
    return duckorm::scalar<bool>(guard.conn_, duckorm::expr::raw(R"sql(
      SELECT EXISTS (SELECT 1 FROM pragma_storage_info('PipelineParam')
                     WHERE column_name = 'param_json' AND persistent AND compression = 'ZSTD');
    )sql"))
        .value();
  }
  QTemporaryDir                   directory_{PackageTestDirectory()};
  image_path_t                    root_, source_, original_;
  std::shared_ptr<ProjectService> project_;
  ProjectPackageService           packages_;
  ProjectMaintenanceService       service_;
  std::vector<sl_element_id_t>    ids_;
  std::vector<MaintenanceRemoval> removals_;
};
TEST_F(ProjectMaintenanceApplyTest, SuccessfulMaintenancePreservesCompleteHistoryAndReopens) {
  {
    auto guard = StorageTestAccess::GetDatabase(*project_->GetStorage()).GetConnectionGuard();
    auto lock  = guard.Lock();
    duckorm::execute(
        guard.conn_,
        duckorm::expr::raw(std::format(
            "UPDATE Image SET color_labels=5,delete_mark=true WHERE id=(SELECT image_id FROM "
            "FileImage WHERE file_id={})",
            *removals_.front().retained_id)));
  }
  std::vector<size_t>       processed;
  ProjectMaintenancePackage operation({}, [&](size_t completed, size_t total) {
    EXPECT_TRUE(operation.BackupVerified());
    EXPECT_FALSE(operation.Installed());
    EXPECT_EQ(total, 1);
    EXPECT_EQ(LiveCount(), 2);
    processed.push_back(completed);
  });
  operation.Apply(project_, original_, removals_, {});
  EXPECT_EQ(processed, (std::vector<size_t>{0, 1}));
  EXPECT_TRUE(operation.Installed());
  EXPECT_EQ(operation.RemovedIds(), ids_);
  EXPECT_TRUE(std::filesystem::exists(operation.BackupPath()));
  EXPECT_TRUE(std::filesystem::exists(source_));
  EXPECT_EQ(LiveCount(), 2);  // Live owners are replaced only by the UI lifecycle controller.
  std::filesystem::create_directory(root_ / "reopen");
  image_path_t db, meta;
  QString      error;
  ASSERT_TRUE(packages_.UnpackProjectToWorkspace(original_, root_ / "reopen",
                                                 QStringLiteral("result"), &db, &meta, &error))
      << error.toStdString();
  Storage reopened(db);
  EXPECT_TRUE(HasCompressedPipelineDocuments(reopened));
  EXPECT_EQ(Count(StorageTestAccess::GetDatabase(reopened), "Image"), 1);
  EXPECT_EQ(Count(StorageTestAccess::GetDatabase(reopened), "PipelineRoot"), 1);
  EXPECT_EQ(
      Count(StorageTestAccess::GetDatabase(reopened), "Image WHERE color_labels=5 AND delete_mark"),
      1);
  ProjectMaintenanceService repeat;
  ASSERT_TRUE(repeat.Scan(reopened.GetProjectMaintenanceStore()));
  EXPECT_TRUE(repeat.Findings().empty());
  ASSERT_TRUE(packages_.UnpackProjectToWorkspace(operation.BackupPath(), root_ / "reopen",
                                                 QStringLiteral("backup"), &db, &meta, &error))
      << error.toStdString();
  Storage backup(db);
  EXPECT_TRUE(HasCompressedPipelineDocuments(backup));
  EXPECT_EQ(Count(StorageTestAccess::GetDatabase(backup), "Image"), 2);
  operation.Finish();
}
TEST_F(ProjectMaintenanceApplyTest, RemovingDuplicateCoverRepairsStackInInstalledPackage) {
  ASSERT_TRUE(removals_.front().retained_id.has_value());
  const auto removed_id  = ids_.front();
  const auto retained_id = *removals_.front().retained_id;
  const auto third_photo = root_ / "third.jpg";
  std::filesystem::copy_file(
      std::filesystem::path(ALCEDO_RASTER_FIXTURE_DIR) / "display_p3_icc_8bit.jpg", third_photo);
  ASSERT_NO_FATAL_FAILURE(ImportPhotos(project_, {third_photo}));
  auto&      store   = project_->GetStorage()->GetProjectMaintenanceStore();
  const auto entries = store.ListEntryIds(0);
  ASSERT_EQ(entries.size(), 3);
  const auto next = std::find_if(entries.begin(), entries.end(),
                                 [&](auto id) { return id != removed_id && id != retained_id; });
  ASSERT_NE(next, entries.end());
  const auto next_id = *next;
  ASSERT_EQ(store.Inspect(next_id).source_path, third_photo);

  const std::vector members{removed_id, next_id, retained_id};
  const auto        stack = project_->GetPhotoStackService()->CreateStack(members, removed_id);
  ASSERT_TRUE(stack.Changed());
  ASSERT_NO_FATAL_FAILURE(SavePackage(project_, root_ / "stacked-baseline.db"));

  ProjectMaintenancePackage operation;
  operation.Apply(project_, original_, removals_, {});
  ASSERT_TRUE(operation.Installed());
  EXPECT_EQ(operation.RemovedIds(), ids_);

  const auto unpack_and_open = [&](const image_path_t& package, const QString& name) {
    image_path_t db, meta;
    QString      error;
    if (!packages_.UnpackProjectToWorkspace(package, root_ / name.toStdWString(), name, &db, &meta,
                                            &error)) {
      ADD_FAILURE() << error.toStdString();
      return std::unique_ptr<ProjectService>{};
    }
    return std::make_unique<ProjectService>(db, meta, ProjectOpenMode::kLoadExisting);
  };

  auto installed = unpack_and_open(original_, QStringLiteral("installed"));
  ASSERT_NE(installed, nullptr);
  EXPECT_EQ(installed->GetPhotoStackService()->ReadMemberIds(stack.stack_id),
            (std::vector{next_id, retained_id}));
  auto& installed_db = StorageTestAccess::GetDatabase(*installed->GetStorage());
  EXPECT_EQ(Count(installed_db, std::format("PhotoStack WHERE cover_file_id={}", next_id)), 1);
  EXPECT_EQ(Count(installed_db, std::format("Element WHERE id={}", removed_id)), 0);

  auto backup = unpack_and_open(operation.BackupPath(), QStringLiteral("backup"));
  ASSERT_NE(backup, nullptr);
  EXPECT_EQ(backup->GetPhotoStackService()->ReadMemberIds(stack.stack_id), members);
  auto& backup_db = StorageTestAccess::GetDatabase(*backup->GetStorage());
  EXPECT_EQ(Count(backup_db, std::format("PhotoStack WHERE cover_file_id={}", removed_id)), 1);
  EXPECT_EQ(project_->GetPhotoStackService()->ReadMemberIds(stack.stack_id), members);
  operation.Finish();
}

TEST_F(ProjectMaintenanceApplyTest, RemovingDuplicateDissolvesTwoMemberStack) {
  ASSERT_TRUE(removals_.front().retained_id.has_value());
  const std::vector members{*removals_.front().retained_id, ids_.front()};
  const auto        stack = project_->GetPhotoStackService()->CreateStack(members, members[0]);
  ASSERT_TRUE(stack.Changed());
  ASSERT_NO_FATAL_FAILURE(SavePackage(project_, root_ / "stacked-baseline.db"));

  ProjectMaintenancePackage operation;
  operation.Apply(project_, original_, removals_, {});
  ASSERT_TRUE(operation.Installed());

  image_path_t db, meta;
  QString      error;
  ASSERT_TRUE(packages_.UnpackProjectToWorkspace(original_, root_ / "dissolved",
                                                 QStringLiteral("result"), &db, &meta, &error))
      << error.toStdString();
  ProjectService reopened(db, meta, ProjectOpenMode::kLoadExisting);
  auto&          database = StorageTestAccess::GetDatabase(*reopened.GetStorage());
  EXPECT_EQ(Count(database, "PhotoStack"), 0);
  EXPECT_EQ(Count(database, "PhotoStackMember"), 0);
  EXPECT_EQ(Count(database, std::format("Element WHERE id={}", members[0])), 1);
  EXPECT_EQ(project_->GetPhotoStackService()->ReadMemberIds(stack.stack_id), members);
  operation.Finish();
}

TEST_F(ProjectMaintenanceApplyTest, BackupFailurePerformsNoRemoval) {
  const auto                before = ProjectMaintenancePackage::Digest(original_);
  ProjectMaintenancePackage operation([](auto stage) {
    if (stage == MaintenancePackageStage::Backup) {
      throw std::runtime_error("Injected backup failure");
    }
  });
  EXPECT_THROW(operation.Apply(project_, original_, removals_, {}), std::runtime_error);
  EXPECT_FALSE(operation.Installed());
  EXPECT_EQ(LiveCount(), 2);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original_), before);
}
TEST_F(ProjectMaintenanceApplyTest, StagedWriteFailureLeavesOriginalPackageIntact) {
  const auto                before = ProjectMaintenancePackage::Digest(original_);
  bool                      reached_result_write = false;
  ProjectMaintenancePackage operation([&](auto stage) {
    if (stage == MaintenancePackageStage::ResultWrite) {
      reached_result_write = true;
      throw std::runtime_error("Injected package write failure");
    }
  });
  EXPECT_THROW(operation.Apply(project_, original_, removals_, {}), std::runtime_error);
  EXPECT_TRUE(reached_result_write);
  EXPECT_FALSE(operation.Installed());
  EXPECT_EQ(LiveCount(), 2);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original_), before);
  EXPECT_TRUE(operation.BackupVerified());
  EXPECT_TRUE(std::filesystem::exists(operation.BackupPath()));
}

TEST_F(ProjectMaintenanceApplyTest, StaleSessionCannotRemoveEntriesAfterAnotherSessionSaves) {
  const auto second_workspace = root_ / "second-session";
  std::filesystem::create_directory(second_workspace);
  image_path_t second_db, second_meta;
  uint64_t     opened_checksum = 0;
  QString      error;
  ASSERT_TRUE(packages_.UnpackProjectToWorkspace(original_, second_workspace,
                                                 QStringLiteral("second"), &second_db, &second_meta,
                                                 &error, &opened_checksum))
      << error.toStdString();
  auto second = std::make_shared<ProjectService>(second_db, second_meta);
  second->GetProjectPackageService()->SetOpenedPackageChecksum(opened_checksum);
  const auto new_source = root_ / "newer-session-import.jpg";
  std::filesystem::copy_file(source_, new_source);
  ASSERT_NO_FATAL_FAILURE(ImportPhotos(second, {new_source}));
  ASSERT_NO_FATAL_FAILURE(SavePackage(second, root_ / "second-save.db"));
  const auto                newer_save = ProjectMaintenancePackage::Digest(original_);

  // Both live sessions use the package owner. The stale one still has its two original rows.
  ProjectMaintenancePackage operation;
  EXPECT_THROW(operation.Apply(project_, original_, removals_, {}),
               project_pack::PackedProjectChanged);
  EXPECT_TRUE(operation.BackupPath().empty());
  EXPECT_FALSE(operation.Installed());
  EXPECT_EQ(LiveCount(), 2);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original_), newer_save);
  EXPECT_THROW(project_->GetProjectPackageService()->SaveMaintenanceMarks(
                   original_, project_->GetMetaPath(), root_ / "baseline.db", &error),
               project_pack::PackedProjectChanged);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original_), newer_save);

  const auto   readback = root_ / "readback";
  image_path_t saved_db, saved_meta;
  std::filesystem::create_directory(readback);
  ASSERT_TRUE(packages_.UnpackProjectToWorkspace(original_, readback, QStringLiteral("saved"),
                                                 &saved_db, &saved_meta, &error))
      << error.toStdString();
  Storage reopened(saved_db);
  EXPECT_EQ(Count(StorageTestAccess::GetDatabase(reopened), "Image"), 3);
  EXPECT_EQ(reopened.GetProjectMaintenanceStore().Inspect(3).source_path, new_source);
}
TEST_F(ProjectMaintenanceApplyTest, ExistingBackupIsNeverOverwritten) {
  std::filesystem::path first;
  {
    ProjectMaintenancePackage operation([](auto stage) {
      if (stage == MaintenancePackageStage::Removal)
        throw std::runtime_error("Stop after verified backup");
    });
    EXPECT_THROW(operation.Apply(project_, original_, removals_, {}), std::runtime_error);
    first = operation.BackupPath();
  }
  const auto                digest = ProjectMaintenancePackage::Digest(first);
  ProjectMaintenancePackage second([](auto stage) {
    if (stage == MaintenancePackageStage::Removal)
      throw std::runtime_error("Stop after verified backup");
  });
  EXPECT_THROW(second.Apply(project_, original_, removals_, {}), std::runtime_error);
  EXPECT_NE(first, second.BackupPath());
  EXPECT_EQ(ProjectMaintenancePackage::Digest(first), digest);
}
TEST_F(ProjectMaintenanceApplyTest, ChangedBaselineNeverTriggersBackupRestore) {
  std::string               changed;
  ProjectMaintenancePackage operation([&](auto stage) {
    if (stage != MaintenancePackageStage::Publication) return;
    std::ifstream input(root_ / "project.json");
    auto          metadata = nlohmann::json::parse(input);
    input.close();
    metadata["project_uuid"] = "external-writer";
    std::ofstream(root_ / "external.json") << metadata.dump();
    QString error;
    // A separate process uses the file lock without sharing the service's in-process lock.
    if (!project_pack::WritePackedProject(original_, root_ / "external.json", root_ / "baseline.db",
                                          &error))
      throw std::runtime_error(error.toStdString());
    changed = ProjectMaintenancePackage::Digest(original_);
  });
  EXPECT_THROW(operation.Apply(project_, original_, removals_, {}), std::runtime_error);
  ASSERT_FALSE(changed.empty());
  EXPECT_FALSE(operation.Installed());
  EXPECT_THROW(operation.Restore(), std::runtime_error);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original_), changed);
}
TEST_F(ProjectMaintenanceApplyTest, SaveWaitsForMaintenanceApplyAndChecksTheInstalledPackage) {
  std::promise<void>        backup_started;
  auto                      backed_up = backup_started.get_future();
  std::promise<void>        release_apply;
  auto                      allow_apply = release_apply.get_future();
  ProjectMaintenancePackage operation([&](auto stage) {
    if (stage == MaintenancePackageStage::Backup) {
      backup_started.set_value();
      if (allow_apply.wait_for(kWorkerTimeout) != std::future_status::ready) {
        throw std::runtime_error("Timed out waiting to finish maintenance apply.");
      }
    }
  });
  auto                      apply =
      std::async(std::launch::async, [&] { operation.Apply(project_, original_, removals_, {}); });
  ASSERT_EQ(backed_up.wait_for(kWorkerTimeout), std::future_status::ready);

  std::promise<void>              save_started;
  auto                            preparing = save_started.get_future();
  std::promise<ProjectSaveResult> save_finished;
  auto                            saved = save_finished.get_future();
  ProjectPackageWriter            writer(project_, project_->GetMetaPath(), original_);
  writer.RequestSave(
      ProjectPackageWriter::Publication::kRequireCurrent, [&] { save_started.set_value(); },
      [&](ProjectSaveResult result) { save_finished.set_value(std::move(result)); });

  EXPECT_EQ(preparing.wait_for(kPublicationWait), std::future_status::timeout);
  release_apply.set_value();
  ASSERT_NO_THROW(apply.get());
  writer.Stop();
  ASSERT_EQ(saved.wait_for(0s), std::future_status::ready);
  EXPECT_TRUE(saved.get().package_conflict);
  EXPECT_TRUE(operation.Installed());
  EXPECT_NE(ProjectMaintenancePackage::Digest(original_),
            ProjectMaintenancePackage::Digest(operation.BackupPath()));
  operation.Finish();
}

TEST_F(ProjectMaintenanceApplyTest, RestoreWaitsForSaveToSamePackageAndKeepsTheNewSave) {
  std::promise<void>        restore_started;
  auto                      restoring = restore_started.get_future();
  ProjectMaintenancePackage operation([&](auto stage) {
    if (stage == MaintenancePackageStage::Restoration) {
      restore_started.set_value();
    }
  });
  operation.Apply(project_, original_, removals_, {});
  const auto           installed = ProjectMaintenancePackage::Digest(original_);

  std::promise<void>   save_started;
  auto                 preparing = save_started.get_future();
  std::promise<void>   release_save;
  auto                 allow_save = release_save.get_future();
  ProjectPackageWriter writer(project_, project_->GetMetaPath(),
                              root_ / "." / original_.filename());
  auto                 save = std::async(std::launch::async, [&] {
    return writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace, [&] {
      save_started.set_value();
      if (allow_save.wait_for(kWorkerTimeout) != std::future_status::ready) {
        throw std::runtime_error("Timed out waiting to finish the project save.");
      }
    });
  });
  ASSERT_EQ(preparing.wait_for(kWorkerTimeout), std::future_status::ready);

  std::promise<void> restore_requested;
  auto               requested = restore_requested.get_future();
  auto               restore   = std::async(std::launch::async, [&] {
    restore_requested.set_value();
    operation.Restore();
  });
  EXPECT_EQ(requested.wait_for(kWorkerTimeout), std::future_status::ready);
  EXPECT_EQ(restoring.wait_for(kPublicationWait), std::future_status::timeout);
  release_save.set_value();

  const auto result = save.get();
  EXPECT_TRUE(result.succeeded()) << result.error.toStdString();
  EXPECT_THROW(restore.get(), std::runtime_error);
  EXPECT_TRUE(operation.Installed());
  EXPECT_TRUE(std::filesystem::exists(operation.BackupPath()));
  EXPECT_NE(ProjectMaintenancePackage::Digest(original_), installed);
}

TEST_F(ProjectMaintenanceApplyTest, ActivationFailureRestoresVerifiedBackup) {
  ProjectMaintenancePackage operation;
  operation.Apply(project_, original_, removals_, {});
  const auto before = ProjectMaintenancePackage::Digest(operation.BackupPath());
  ASSERT_NE(ProjectMaintenancePackage::Digest(original_), before);
  operation.Restore();
  EXPECT_FALSE(operation.Installed());
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original_), before);
  operation.Finish();
}
TEST_F(ProjectMaintenanceApplyTest,
       ExternallyChangedPublishedPackageIsNotOverwrittenDuringRecovery) {
  ProjectMaintenancePackage operation;
  operation.Apply(project_, original_, removals_, {});
  QString error;
  ASSERT_TRUE(packages_.WritePackedProject(original_, root_ / "project.json", root_ / "baseline.db",
                                           &error));
  const auto external = ProjectMaintenancePackage::Digest(original_);
  EXPECT_THROW(operation.Restore(), std::runtime_error);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original_), external);
  EXPECT_TRUE(std::filesystem::exists(operation.BackupPath()));
}
TEST_F(ProjectMaintenanceApplyTest, ReviewThenRatingPreventsSelectedRemoval) {
  auto guard = StorageTestAccess::GetDatabase(*project_->GetStorage()).GetConnectionGuard();
  {
    auto lock = guard.Lock();
    duckorm::execute(
        guard.conn_,
        duckorm::expr::raw(std::format(
            "UPDATE Image SET rating=3,metadata=json_merge_patch(metadata,'{{\"Rating\":3}}') "
            "WHERE id=(SELECT image_id FROM FileImage WHERE file_id={})",
            ids_.front())));
  }
  ProjectMaintenancePackage operation;
  EXPECT_THROW(operation.Apply(project_, original_, removals_, {}), std::exception);
  EXPECT_FALSE(operation.Installed());
  EXPECT_EQ(LiveCount(), 2);
}
TEST_F(ProjectMaintenanceApplyTest, ReviewThenColorLabelPreventsSelectedRemoval) {
  auto guard = StorageTestAccess::GetDatabase(*project_->GetStorage()).GetConnectionGuard();
  {
    auto lock = guard.Lock();
    duckorm::execute(guard.conn_, duckorm::expr::raw(std::format(
                                      "UPDATE Image SET color_labels=2 WHERE id=(SELECT image_id "
                                      "FROM FileImage WHERE file_id={})",
                                      ids_.front())));
  }
  ProjectMaintenancePackage operation;
  EXPECT_THROW(operation.Apply(project_, original_, removals_, {}), std::exception);
  EXPECT_FALSE(operation.Installed());
  EXPECT_EQ(LiveCount(), 2);
}
TEST_F(ProjectMaintenanceApplyTest, ReviewThenDeletionMarkPreventsSelectedRemoval) {
  auto guard = StorageTestAccess::GetDatabase(*project_->GetStorage()).GetConnectionGuard();
  {
    auto lock = guard.Lock();
    duckorm::execute(guard.conn_, duckorm::expr::raw(std::format(
                                      "UPDATE Image SET delete_mark=true WHERE id=(SELECT image_id "
                                      "FROM FileImage WHERE file_id={})",
                                      ids_.front())));
  }
  ProjectMaintenancePackage operation;
  EXPECT_THROW(operation.Apply(project_, original_, removals_, {}), std::exception);
  EXPECT_FALSE(operation.Installed());
  EXPECT_EQ(LiveCount(), 2);
}

TEST_F(ProjectMaintenanceApplyTest, JournalCreatedAfterReviewPreventsSelectedRemoval) {
  const auto journal_directory = root_ / "active-editor-journals";
  std::filesystem::create_directory(journal_directory);
  std::ofstream(journal_directory / ("image-" + std::to_string(ids_.front()) + ".mini-git.wal"))
      << "pending editor work";

  ProjectMaintenancePackage operation;
  EXPECT_THROW(operation.Apply(project_, original_, removals_, journal_directory),
               std::invalid_argument);
  EXPECT_FALSE(operation.Installed());
  EXPECT_EQ(LiveCount(), 2);
  operation.Finish();
}
#ifdef _WIN32
TEST_F(ProjectMaintenanceApplyTest, AtomicReplaceFailureRetainsOriginal) {
  HANDLE                    file = INVALID_HANDLE_VALUE;
  std::string               baseline;
  ProjectMaintenancePackage operation([&](auto stage) {
    if (stage == MaintenancePackageStage::Backup)
      baseline = ProjectMaintenancePackage::Digest(original_);
    if (stage == MaintenancePackageStage::Publication) {
      file = CreateFileW(original_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Cannot hold the package against replacement");
    }
  });
  EXPECT_THROW(operation.Apply(project_, original_, removals_, {}), std::exception);
  ASSERT_NE(file, INVALID_HANDLE_VALUE);
  CloseHandle(file);
  EXPECT_FALSE(operation.Installed());
  EXPECT_FALSE(operation.RecoveryRequired());
  EXPECT_EQ(ProjectMaintenancePackage::Digest(original_), baseline);
  EXPECT_EQ(LiveCount(), 2);
}
#endif
}  // namespace
}  // namespace alcedo

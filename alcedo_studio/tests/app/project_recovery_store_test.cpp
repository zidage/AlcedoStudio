//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_recovery_store.hpp"

#include <gtest/gtest.h>

#include <QDir>
#include <QElapsedTimer>
#include <QProcess>
#include <QTemporaryDir>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "app/project_package_writer.hpp"
#include "app/project_recovery_open.hpp"
#include "app/project_service.hpp"
#include "app/sleeve_service.hpp"
#include "support/test_temp_directory.hpp"

namespace alcedo {
namespace {

class ProjectRecoveryStoreTest : public ::testing::Test {
 protected:
  test::TestTempDirectory     temp_;
  const std::filesystem::path root_ = temp_.Path();
};

auto ReadAll(const std::filesystem::path& path) -> std::string {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

auto RecoveryFixture(const std::filesystem::path& root) -> std::shared_ptr<ProjectService> {
  auto  project = std::make_shared<ProjectService>(root / "live.db", root / "live.json",
                                                   ProjectOpenMode::kCreateNew);
  auto& images  = project->GetStorage()->GetImageStore();
  images.AddImage(std::make_shared<Image>(1, root / "one.jpg", L"one.jpg", ImageType::JPEG));
  images.AddImage(std::make_shared<Image>(2, root / "two.jpg", L"two.jpg", ImageType::JPEG));
  // ProjectService removes image rows without a Library file when it opens the package.
  const auto files = project->GetSleeveService()->Write<void>([](FileSystem& library) {
    library.CreateFileInLibrary(L"one.jpg")->image_id_ = 1;
    library.CreateFileInLibrary(L"two.jpg")->image_id_ = 2;
  });
  if (!files.success_) {
    throw std::runtime_error("Cannot persist the Library files for the recovery fixture");
  }
  return project;
}

void TerminateRecoveryProcess(const std::filesystem::path& root,
                              const std::filesystem::path& package, const QString& mode) {
  QProcess process;
  process.start(
      QStringLiteral(ALCEDO_PROJECT_RECOVERY_PROCESS_PATH),
      {QString::fromStdWString(root.wstring()), QString::fromStdWString(package.wstring()), mode});
  ASSERT_TRUE(process.waitForStarted(15000)) << process.errorString().toStdString();
  // A newline confirms the real filesystem operation finished. Kill bypasses stack unwinding.
  QByteArray    ready;
  QElapsedTimer elapsed;
  elapsed.start();
  while (!ready.contains("ready\n") && !ready.contains("ready\r\n") && elapsed.elapsed() < 15000 &&
         process.waitForReadyRead(15000 - elapsed.elapsed())) {
    ready += process.readAllStandardOutput();
  }
  const bool reached     = ready.contains("ready\n") || ready.contains("ready\r\n");
  const auto child_error = process.readAllStandardError().toStdString();
  if (process.state() != QProcess::NotRunning) {
    process.kill();
    if (process.state() != QProcess::NotRunning) {
      ASSERT_TRUE(process.waitForFinished(15000)) << process.errorString().toStdString();
    }
  }
  ASSERT_TRUE(reached) << child_error;
}

TEST_F(ProjectRecoveryStoreTest, InterruptedAppendLeavesEarlierEditsRecoverable) {
  QTemporaryDir recovery_directory(QDir::tempPath() + QStringLiteral("/rec-XXXXXX"));
  ASSERT_TRUE(recovery_directory.isValid());
  const auto           root    = std::filesystem::path(recovery_directory.path().toStdWString());
  const auto           package = root_ / "project.alcd";
  const auto           live    = RecoveryFixture(root_);
  ProjectPackageWriter writer(live, live->GetMetaPath(), package, std::make_shared<std::mutex>());
  ASSERT_TRUE(writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace).succeeded());

  ASSERT_NO_FATAL_FAILURE(TerminateRecoveryProcess(root, package, QStringLiteral("append")));

  const auto workspace = root_ / "reopened";
  std::filesystem::create_directory(workspace);
  const auto opened = OpenProjectWithRecovery(root, package, workspace, QStringLiteral("reopened"));
  ASSERT_TRUE(opened.project);
  auto& images = opened.project->GetStorage()->GetImageStore();
  EXPECT_EQ(images.GetImageById(1)->exif_display_.rating_, 3);
  EXPECT_EQ(images.GetImageById(2)->exif_display_.rating_, 0);
  const auto&                              recovery = opened.project->GetRecoveryStore();
  std::vector<ProjectRatingRecoveryRecord> records;
  recovery->Replay(0, [&](ProjectRatingRecoveryRecord record) { records.push_back(record); });
  ASSERT_EQ(records.size(), 1u);
  EXPECT_EQ(records.front().image_id, 1u);
}

TEST_F(ProjectRecoveryStoreTest, JournalFlushFailureStopsCaptureUntilRetry) {
  QTemporaryDir recovery_directory(QDir::tempPath() + QStringLiteral("/rec-XXXXXX"));
  ASSERT_TRUE(recovery_directory.isValid());
  const auto root     = std::filesystem::path(recovery_directory.path().toStdWString());
  const auto package  = root_ / "project.alcd";
  const auto live     = RecoveryFixture(root_);
  auto       recovery = ProjectRecoveryStore::Create(root, package, live->GetProjectUUID());
  live->SetRecoveryStore(recovery);
  EXPECT_TRUE(recovery->SelectInput(std::nullopt).package.empty());
  EXPECT_FALSE(recovery->SelectInput(std::nullopt).conflicts);
  const auto journal = recovery->journal_path();
  const auto backup  = journal.parent_path() / "saved.journal";
  std::filesystem::rename(journal, backup);
  std::filesystem::create_directory(journal);

  EXPECT_THROW(recovery->CommitRating({1, 4}, [&] { live->ReplayRecoveryRating({1, 4}); }),
               std::runtime_error);
  EXPECT_EQ(live->GetStorage()->GetImageStore().GetImageById(1)->exif_display_.rating_, 4);
  bool later_ran = false;
  EXPECT_THROW(recovery->CommitRating({2, 5}, [&] { later_ran = true; }), std::runtime_error);
  EXPECT_FALSE(later_ran);
  ProjectPackageWriter writer(live, live->GetMetaPath(), package, std::make_shared<std::mutex>());
  const auto           failed = writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace);
  EXPECT_EQ(failed.step, ProjectSaveStep::kCapture);
  EXPECT_FALSE(std::filesystem::exists(package));

  ASSERT_TRUE(std::filesystem::remove(journal));
  std::filesystem::rename(backup, journal);
  recovery->RetryAppend();
  std::vector<ProjectRatingRecoveryRecord> records;
  recovery->Replay(0, [&](ProjectRatingRecoveryRecord record) { records.push_back(record); });
  ASSERT_EQ(records.size(), 1u);
  EXPECT_EQ(records.front().rating, 4);
  ASSERT_TRUE(writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace).succeeded());
  EXPECT_TRUE(std::filesystem::is_regular_file(package));
}

TEST_F(ProjectRecoveryStoreTest, CrashAfterReplacementReplaysOnlyUnpublishedRecords) {
  QTemporaryDir recovery_directory(QDir::tempPath() + QStringLiteral("/rec-XXXXXX"));
  ASSERT_TRUE(recovery_directory.isValid());
  const auto           root    = std::filesystem::path(recovery_directory.path().toStdWString());
  const auto           package = root_ / "project.alcd";
  const auto           live    = RecoveryFixture(root_);
  ProjectPackageWriter writer(live, live->GetMetaPath(), package, std::make_shared<std::mutex>());
  ASSERT_TRUE(writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace).succeeded());

  ASSERT_NO_FATAL_FAILURE(TerminateRecoveryProcess(root, package, QStringLiteral("replace")));

  const auto entries = ProjectRecoveryStore::Discover(root, package);
  ASSERT_EQ(entries.size(), 1u);
  ASSERT_TRUE(entries.front().prepared);
  ASSERT_TRUE(entries.front().published);
  EXPECT_NE(entries.front().prepared->checksum, entries.front().published->checksum);
  auto     source   = ProjectRecoveryStore::Open(root, entries.front());
  uint64_t verified = 0;
  ASSERT_TRUE(project_pack::VerifyPackedProject(package, &verified, nullptr));
  const auto input = source->SelectInput(verified);
  EXPECT_FALSE(input.conflicts);
  ASSERT_EQ(input.offset, entries.front().prepared->offset);
  std::vector<ProjectRatingRecoveryRecord> suffix;
  source->Replay(input.offset,
                 [&](ProjectRatingRecoveryRecord record) { suffix.push_back(record); });
  ASSERT_EQ(suffix.size(), 1u);
  EXPECT_EQ(suffix.front().image_id, 2u);
  EXPECT_EQ(suffix.front().rating, 5);
  source.reset();

  QProcess reopen;
  reopen.start(QStringLiteral(ALCEDO_PROJECT_RECOVERY_PROCESS_PATH),
               {QString::fromStdWString(root.wstring()), QString::fromStdWString(package.wstring()),
                QStringLiteral("reopen")});
  ASSERT_TRUE(reopen.waitForFinished(15000)) << reopen.errorString().toStdString();
  EXPECT_EQ(reopen.exitStatus(), QProcess::NormalExit);
  EXPECT_EQ(reopen.exitCode(), 0) << reopen.readAllStandardError().toStdString();
}

TEST_F(ProjectRecoveryStoreTest, PreparedPackageBeforeReplaceKeepsPublishedOffset) {
  QTemporaryDir recovery_directory(QDir::tempPath() + QStringLiteral("/rec-XXXXXX"));
  ASSERT_TRUE(recovery_directory.isValid());
  const auto           root    = std::filesystem::path(recovery_directory.path().toStdWString());
  const auto           package = root_ / "project.alcd";
  const auto           live    = RecoveryFixture(root_);
  ProjectPackageWriter writer(live, live->GetMetaPath(), package, std::make_shared<std::mutex>());
  ASSERT_TRUE(writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace).succeeded());
  const auto before = ReadAll(package);

  ASSERT_NO_FATAL_FAILURE(TerminateRecoveryProcess(root, package, QStringLiteral("prepare")));
  EXPECT_EQ(ReadAll(package), before);
  const auto entries = ProjectRecoveryStore::Discover(root, package);
  ASSERT_EQ(entries.size(), 1u);
  ASSERT_TRUE(entries.front().prepared);
  ASSERT_TRUE(entries.front().published);
  auto       source = ProjectRecoveryStore::Open(root, entries.front());
  const auto input  = source->SelectInput(entries.front().published->checksum);
  EXPECT_EQ(input.offset, 0u);
  std::vector<ProjectRatingRecoveryRecord> records;
  source->Replay(input.offset,
                 [&](ProjectRatingRecoveryRecord record) { records.push_back(record); });
  ASSERT_EQ(records.size(), 2u);
  EXPECT_EQ(records[0].rating, 3);
  EXPECT_EQ(records[1].rating, 5);
  source.reset();

  const auto workspace = root_ / "reopened";
  std::filesystem::create_directory(workspace);
  const auto opened = OpenProjectWithRecovery(root, package, workspace, QStringLiteral("reopened"));
  ASSERT_TRUE(opened.project);
  auto& images = opened.project->GetStorage()->GetImageStore();
  EXPECT_EQ(images.GetImageById(1)->exif_display_.rating_, 3);
  EXPECT_EQ(images.GetImageById(2)->exif_display_.rating_, 5);
}

TEST_F(ProjectRecoveryStoreTest, DamagedJournalOffersSavedPackageAndPreservesLocalFiles) {
  QTemporaryDir recovery_directory(QDir::tempPath() + QStringLiteral("/rec-XXXXXX"));
  ASSERT_TRUE(recovery_directory.isValid());
  const auto           root    = std::filesystem::path(recovery_directory.path().toStdWString());
  const auto           package = root_ / "project.alcd";
  const auto           live    = RecoveryFixture(root_);
  ProjectPackageWriter writer(live, live->GetMetaPath(), package, std::make_shared<std::mutex>());
  ASSERT_TRUE(writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace).succeeded());
  const auto            saved_bytes = ReadAll(package);
  std::filesystem::path journal;
  {
    const auto session = root_ / "session";
    std::filesystem::create_directory(session);
    const auto opened = OpenProjectWithRecovery(root, package, session, QStringLiteral("session"));
    ASSERT_TRUE(opened.project);
    const auto& recovery = opened.project->GetRecoveryStore();
    recovery->CommitRating({1, 2}, [&] { opened.project->ReplayRecoveryRating({1, 2}); });
    recovery->CommitRating({2, 3}, [&] { opened.project->ReplayRecoveryRating({2, 3}); });
    journal = recovery->journal_path();
  }
  {
    std::fstream file(journal, std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(file);
    file.seekp(-1, std::ios::end);
    file.put('\x04');
    ASSERT_TRUE(file);
  }
  const auto before  = ReadAll(journal);
  const auto entries = ProjectRecoveryStore::Discover(root, package);
  ASSERT_EQ(entries.size(), 1u);
  EXPECT_THROW((void)ProjectRecoveryStore::Open(root, entries.front()), std::runtime_error);

  const auto automatic = root_ / "automatic";
  std::filesystem::create_directory(automatic);
  const auto choice =
      OpenProjectWithRecovery(root, package, automatic, QStringLiteral("automatic"));
  EXPECT_FALSE(choice.project);
  EXPECT_FALSE(choice.recovery_error.isEmpty());
  ASSERT_EQ(choice.choices.size(), 1u);

  const auto saved = root_ / "saved";
  std::filesystem::create_directory(saved);
  const auto opened = OpenProjectWithRecovery(root, package, saved, QStringLiteral("saved"),
                                              {ProjectRecoveryOpenMode::kOpenSaved});
  ASSERT_TRUE(opened.project);
  const auto image = opened.project->GetStorage()->GetImageStore().GetImageById(1);
  ASSERT_TRUE(image);
  EXPECT_EQ(image->exif_display_.rating_, 0);
  EXPECT_EQ(ReadAll(package), saved_bytes);
  EXPECT_EQ(ReadAll(journal), before);
  EXPECT_TRUE(std::filesystem::exists(entries.front().directory / "session.json"));
}

TEST_F(ProjectRecoveryStoreTest, ActiveOwnerIsNotOfferedForRecovery) {
  const auto root     = root_ / "recovery";
  const auto package  = root_ / "project.alcd";
  const auto live     = RecoveryFixture(root_);
  auto       recovery = ProjectRecoveryStore::Create(root, package, live->GetProjectUUID());
  recovery->CommitRating({1, 3}, [&] { live->ReplayRecoveryRating({1, 3}); });

  EXPECT_TRUE(ProjectRecoveryStore::Discover(root, package).empty());
  recovery.reset();

  const auto entries = ProjectRecoveryStore::Discover(root, package);
  ASSERT_EQ(entries.size(), 1u);
  recovery = ProjectRecoveryStore::Open(root, entries.front());
  EXPECT_THROW((void)ProjectRecoveryStore::Open(root, entries.front()), std::runtime_error);
}

TEST_F(ProjectRecoveryStoreTest, AbandonedEmptyEntriesKeepTheBaseOnlyWhileItIsReferenced) {
  const auto           root    = root_ / "recovery";
  const auto           package = root_ / "project.alcd";
  const auto           live    = RecoveryFixture(root_);
  ProjectPackageWriter writer(live, live->GetMetaPath(), package, std::make_shared<std::mutex>());
  const auto           saved = writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace);
  ASSERT_TRUE(saved.succeeded());
  ASSERT_TRUE(saved.published_checksum);
  const auto base =
      root / "bases" / (project_pack::FormatChecksum(*saved.published_checksum) + ".alcd");
  const auto open = [&](const QString& name) {
    const auto dir = root_ / name.toStdWString();
    std::filesystem::create_directory(dir);
    return OpenProjectWithRecovery(root, package, dir, name).project;
  };
  auto active = open(QStringLiteral("active"));
  ASSERT_TRUE(active);
  ASSERT_TRUE(open(QStringLiteral("abandoned")));
  EXPECT_TRUE(ProjectRecoveryStore::Discover(root, package).empty());
  EXPECT_EQ(ReadAll(base), ReadAll(package));
  active.reset();
  EXPECT_TRUE(ProjectRecoveryStore::Discover(root, package).empty());
  EXPECT_FALSE(std::filesystem::exists(base));
}

}  // namespace
}  // namespace alcedo

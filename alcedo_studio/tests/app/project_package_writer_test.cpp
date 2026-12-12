//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/project_package_writer.hpp"

#include <gtest/gtest.h>

#include <QLockFile>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

#include "app/project_package_backend.hpp"
#include "app/project_service.hpp"
#include "app/sleeve_service.hpp"
#include "storage/store/sleeve/element_store.hpp"
#include "support/test_temp_directory.hpp"

namespace alcedo {
namespace {

using namespace std::chrono_literals;
using Publication           = ProjectPackageWriter::Publication;
constexpr auto kSaveTimeout = 15s;

auto           PackageBytes(const std::filesystem::path& path) -> std::string {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

class ProjectPackageWriterTest : public ::testing::Test {
 protected:
  void SetUp() override {
    project_ = std::make_shared<ProjectService>(dir_ / "working.db", metadata_,
                                                ProjectOpenMode::kCreateNew);
    writer_  = std::make_unique<ProjectPackageWriter>(project_, metadata_, package_,
                                                      std::make_shared<std::mutex>());
  }

  /// Commit a folder directly to the working project without requesting publication.
  auto AddFolder(const wchar_t* name) -> sl_element_id_t {
    auto [folder, sync] = project_->GetSleeveService()->CreateFolder(L"/", name);
    if (!folder || !sync.success_) {
      throw std::runtime_error("The test could not write a folder to the working database.");
    }
    return folder->element_id_;
  }

  /// Open a new copy of the portable package to read its published contents.
  auto ReopenPackage(const std::filesystem::path& destination) -> std::unique_ptr<ProjectService> {
    std::filesystem::create_directory(destination);
    std::filesystem::path database;
    std::filesystem::path metadata;
    QString               error;
    if (!project_pack::UnpackProjectToWorkspace(package_, destination, QStringLiteral("reopened"),
                                                &database, &metadata, &error)) {
      ADD_FAILURE() << error.toStdString();
      return nullptr;
    }
    return std::make_unique<ProjectService>(database, metadata, ProjectOpenMode::kLoadExisting);
  }

  test::TestTempDirectory               dir_;
  const std::filesystem::path           metadata_ = dir_ / "working.json";
  const std::filesystem::path           package_  = dir_ / "project.alcd";
  std::shared_ptr<ProjectService>       project_;
  std::unique_ptr<ProjectPackageWriter> writer_;
};

TEST_F(ProjectPackageWriterTest, ConcurrentSaveRequestsPublishInSubmissionOrder) {
  const auto                      first_folder = AddFolder(L"First");

  std::promise<void>              first_preparing;
  auto                            first_started = first_preparing.get_future();
  std::promise<void>              release_first;
  auto                            allow_first = release_first.get_future();
  std::promise<void>              second_preparing;
  auto                            second_started = second_preparing.get_future();
  std::promise<void>              release_second;
  auto                            allow_second = release_second.get_future();
  std::promise<ProjectSaveResult> first_completion;
  auto                            first = first_completion.get_future();
  std::promise<ProjectSaveResult> second_completion;
  auto                            second = second_completion.get_future();

  writer_->RequestSave(
      Publication::kReplace,
      [&] {
        first_preparing.set_value();
        if (allow_first.wait_for(kSaveTimeout) != std::future_status::ready) {
          throw std::runtime_error("Timed out waiting to start the first capture.");
        }
      },
      [&](ProjectSaveResult result) { first_completion.set_value(std::move(result)); });
  if (first_started.wait_for(kSaveTimeout) != std::future_status::ready) {
    release_first.set_value();
    writer_->Stop();
    FAIL() << "The first request never reached the worker.";
  }
  sl_element_id_t second_folder = 0;
  writer_->RequestSave(
      Publication::kReplace,
      [&] {
        second_preparing.set_value();
        if (allow_second.wait_for(kSaveTimeout) != std::future_status::ready) {
          throw std::runtime_error("Timed out waiting to start the second capture.");
        }
        second_folder = AddFolder(L"Second");
      },
      [&](ProjectSaveResult result) { second_completion.set_value(std::move(result)); });

  EXPECT_EQ(second_started.wait_for(0s), std::future_status::timeout);
  EXPECT_FALSE(std::filesystem::exists(package_));
  release_first.set_value();
  if (second_started.wait_for(kSaveTimeout) != std::future_status::ready) {
    release_second.set_value();
    writer_->Stop();
    FAIL() << "The second request never reached the worker.";
  }
  EXPECT_EQ(first.wait_for(0s), std::future_status::ready);
  EXPECT_EQ(second.wait_for(0s), std::future_status::timeout);
  const auto first_bytes = PackageBytes(package_);
  EXPECT_FALSE(first_bytes.empty());
  release_second.set_value();

  // Drain work before any assertion can release the objects captured by the worker.
  writer_->Stop();
  ASSERT_EQ(first.wait_for(0s), std::future_status::ready);
  ASSERT_EQ(second.wait_for(0s), std::future_status::ready);
  const auto first_result  = first.get();
  const auto second_result = second.get();
  EXPECT_TRUE(first_result.succeeded()) << first_result.error.toStdString();
  EXPECT_TRUE(second_result.succeeded()) << second_result.error.toStdString();
  EXPECT_NE(PackageBytes(package_), first_bytes);

  auto reopened = ReopenPackage(dir_ / "reopen");
  ASSERT_TRUE(reopened);
  EXPECT_EQ(reopened->GetProjectUUID(), project_->GetProjectUUID());
  auto& elements = reopened->GetStorage()->GetElementStore();
  EXPECT_TRUE(elements.GetElementById(first_folder));
  ASSERT_NE(second_folder, 0u);
  EXPECT_TRUE(elements.GetElementById(second_folder));
}

TEST_F(ProjectPackageWriterTest, FailedPublicationPreservesPackageAndAllowsRetry) {
  ASSERT_TRUE(writer_->SaveAndWait(Publication::kReplace).succeeded());
  const auto original = PackageBytes(package_);
  ASSERT_FALSE(original.empty());
  const auto folder = AddFolder(L"Unsaved");
  QString    error;
  auto       lock = project_pack::LockPackedProjectWrite(package_, &error);
  ASSERT_TRUE(lock) << error.toStdString();

  const auto failed = writer_->SaveAndWait(Publication::kReplace);
  EXPECT_EQ(failed.step, ProjectSaveStep::kPublish);
  EXPECT_FALSE(failed.error.isEmpty());
  EXPECT_EQ(PackageBytes(package_), original);
  EXPECT_TRUE(project_->GetStorage()->GetElementStore().GetElementById(folder));

  lock.reset();
  const auto retry = writer_->SaveAndWait(Publication::kReplace);
  ASSERT_TRUE(retry.succeeded()) << retry.error.toStdString();
  auto reopened = ReopenPackage(dir_ / "reopen");
  ASSERT_TRUE(reopened);
  EXPECT_TRUE(reopened->GetStorage()->GetElementStore().GetElementById(folder));
}

}  // namespace
}  // namespace alcedo

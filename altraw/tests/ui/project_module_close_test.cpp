//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Project lifecycle tests: a closed project persists (or discards) its changes, and a
// reopened project lists the same library items.

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <thread>
#include <vector>

#include "ui/album_backend_test_fixture.hpp"

namespace altraw::ui::test {
namespace {

class ProjectModuleTest : public ApplicationModuleHostTestFixture {};

auto CollectCiRawFiles(size_t max_count) -> std::vector<std::filesystem::path> {
  const std::filesystem::path        root{std::string(TEST_IMG_PATH) + "/ci_rawfiles"};
  std::vector<std::filesystem::path> paths;
  if (std::filesystem::exists(root)) {
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
      if (entry.is_regular_file() && is_supported_file(entry.path())) {
        paths.push_back(entry.path());
      }
    }
  }
  std::sort(paths.begin(), paths.end());
  if (paths.size() > max_count) {
    paths.resize(max_count);
  }
  return paths;
}

template <class Predicate>
auto WaitUntil(Predicate&& predicate, std::chrono::milliseconds timeout) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!predicate() && std::chrono::steady_clock::now() < deadline) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return predicate();
}

auto ImportAndWait(ApplicationModuleHost& host, const std::vector<std::filesystem::path>& files)
    -> bool {
  host.import_export()->StartImport(PathsToQStringList(files));
  return WaitUntil([&] { return host.IsIdle(); }, std::chrono::minutes(2));
}

auto LibraryElementIds(ApplicationModuleHost& host) -> std::vector<sl_element_id_t> {
  std::vector<sl_element_id_t> ids;
  for (const auto& item : host.library()->model().items()) {
    ids.push_back(item.element_id);
  }
  std::sort(ids.begin(), ids.end());
  return ids;
}

auto ReopenProject(ApplicationModuleHost& host, const std::filesystem::path& package) -> bool {
  QSignalSpy changed(host.project(), &ProjectModule::ProjectChanged);
  if (!host.project()->LoadProject(PathToQString(package))) {
    return false;
  }
  WaitForSignal(changed, 15000);
  ProcessEvents(500);
  return host.project()->ServiceReady() && host.project()->ProjectEntered();
}

auto CloseProjectAndWait(ApplicationModuleHost& host, bool persist) -> bool {
  auto* close = host.application_close();
  QSignalSpy finished(close, &ApplicationCloseCoordinator::ProjectCloseFinished);
  return close->BeginProjectClose(persist).isEmpty() && WaitForSignal(finished, 15000) &&
         finished.first().first().toBool();
}

TEST_F(ProjectModuleTest, CloseProjectPersistsAndReopenShowsSameItems) {
  const auto raw_files = CollectCiRawFiles(2);
  ASSERT_FALSE(raw_files.empty()) << "the CI RAW files are missing under " << TEST_IMG_PATH;
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  ASSERT_TRUE(ImportAndWait(host, raw_files));
  ProcessEvents(500);
  const auto imported_ids = LibraryElementIds(host);
  ASSERT_EQ(imported_ids.size(), raw_files.size());
  const auto package = host.project()->handler().package_path();

  QSignalSpy changed(host.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(CloseProjectAndWait(host, true))
      << host.project()->ServiceMessage().toStdString();
  EXPECT_EQ(changed.count(), 1);
  EXPECT_FALSE(host.project()->ServiceReady());
  EXPECT_FALSE(host.project()->ProjectEntered());
  EXPECT_FALSE(host.project()->handler().project());
  EXPECT_TRUE(LibraryElementIds(host).empty());
  EXPECT_FALSE(host.application_close()->BeginProjectClose(true).isEmpty());

  ASSERT_TRUE(ReopenProject(host, package)) << host.project()->ServiceMessage().toStdString();
  EXPECT_EQ(LibraryElementIds(host), imported_ids);
}

TEST_F(ProjectModuleTest, CloseProjectWithoutPersistWritesNoPackage) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  // A new project has no package file until its first save.
  const auto package = host.project()->handler().package_path();
  ASSERT_FALSE(package.empty());
  ASSERT_FALSE(std::filesystem::exists(package));

  ASSERT_TRUE(CloseProjectAndWait(host, false));
  EXPECT_FALSE(host.project()->ServiceReady());
  EXPECT_FALSE(std::filesystem::exists(package));
}

TEST_F(ProjectModuleTest, CloseProjectWithPersistWritesPackage) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  const auto package = host.project()->handler().package_path();
  ASSERT_FALSE(std::filesystem::exists(package));

  ASSERT_TRUE(CloseProjectAndWait(host, true));
  EXPECT_TRUE(std::filesystem::exists(package));
}

TEST_F(ProjectModuleTest, FailedFinalSaveKeepsRecoveryWorkspaceAndCanRetry) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  const auto package   = host.project()->handler().package_path();
  const auto workspace = host.project()->handler().workspace_dir();
  ASSERT_FALSE(package.empty());
  ASSERT_FALSE(workspace.empty());
  // Occupy the target with a directory so the real writer cannot publish the package.
  ASSERT_TRUE(std::filesystem::create_directory(package));
  EXPECT_FALSE(CloseProjectAndWait(host, true));
  EXPECT_TRUE(host.project()->ProjectEntered());
  EXPECT_EQ(host.project()->handler().workspace_dir(), workspace);
  ASSERT_TRUE(host.project()->handler().project());
  EXPECT_TRUE(host.project()->handler().project()->GetRecoveryStore());
  EXPECT_TRUE(std::filesystem::is_regular_file(host.project()->handler().project()->GetDBPath()));

  ASSERT_TRUE(std::filesystem::remove(package));
  ASSERT_TRUE(CloseProjectAndWait(host, true)) << host.project()->ServiceMessage().toStdString();
  EXPECT_TRUE(std::filesystem::is_regular_file(package));
  EXPECT_TRUE(
      WaitUntil([&] { return !std::filesystem::exists(workspace); }, std::chrono::seconds(5)));
}

TEST_F(ProjectModuleTest, CloseProjectIsRejectedWhileImportRuns) {
  const auto raw_files = CollectCiRawFiles(2);
  ASSERT_FALSE(raw_files.empty()) << "the CI RAW files are missing under " << TEST_IMG_PATH;
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  host.import_export()->StartImport(PathsToQStringList(raw_files));
  ASSERT_TRUE(host.import_export()->ImportRunning());

  EXPECT_FALSE(host.project()->ProjectCloseBlockReason().isEmpty());
  EXPECT_FALSE(host.application_close()->BeginProjectClose(true).isEmpty());
  EXPECT_TRUE(host.project()->ServiceReady());
  ASSERT_TRUE(WaitUntil([&] { return host.IsIdle(); }, std::chrono::minutes(2)));
}

}  // namespace
}  // namespace altraw::ui::test

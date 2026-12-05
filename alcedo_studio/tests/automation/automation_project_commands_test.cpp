//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

// project.* command tests in an in-process headless session.

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <thread>
#include <vector>

#include "app/project_maintenance_package.hpp"
#include "automation/automation_protocol.hpp"
#include "automation_in_process_session.hpp"
#include "ui/album_backend_test_fixture.hpp"

namespace alcedo::automation {
namespace {

using test::InProcessAutomationSession;

class AutomationProjectCommandsTest : public ui::test::ApplicationModuleHostTestFixture {
 protected:
  auto Folder() const -> QString { return ui::test::PathToQString(temp_dir_); }
};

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

TEST_F(AutomationProjectCommandsTest, OpenSecondProjectClosesFirstWithPersist) {
  const auto raw_files = CollectCiRawFiles(2);
  ASSERT_FALSE(raw_files.empty()) << "the CI RAW files are missing under " << TEST_IMG_PATH;
  InProcessAutomationSession session;
  ui::ApplicationModuleHost& host = session.host();

  const QJsonObject          first =
      session.CallResult(QStringLiteral("project.create"),
                         QJsonObject{{"folder", Folder()}, {"name", "first_project"}});
  const QString first_path = first.value("path").toString();
  ASSERT_TRUE(first_path.endsWith(QStringLiteral(".alcd"))) << first_path.toStdString();
  EXPECT_EQ(first.value("entered"), QJsonValue(true));
  EXPECT_EQ(first.value("photo_count").toInt(), 0);

  // The last change of the first project: an import that the switch must persist.
  host.import_export()->StartImport(ui::test::PathsToQStringList(raw_files));
  ASSERT_TRUE(WaitUntil([&] { return host.IsIdle(); }, std::chrono::minutes(2)));
  ASSERT_EQ(host.import_export()->ImportFailed(), 0);

  const QJsonObject second =
      session.CallResult(QStringLiteral("project.create"),
                         QJsonObject{{"folder", Folder()}, {"name", "second_project"}});
  const QString second_path = second.value("path").toString();
  ASSERT_FALSE(second_path.isEmpty());
  EXPECT_NE(second_path, first_path);
  // The switch closed the first project with persist, which wrote its package.
  EXPECT_TRUE(QFileInfo(first_path).isFile()) << first_path.toStdString();

  const QJsonObject state = session.CallResult(QStringLiteral("state.get"));
  EXPECT_EQ(state.value("project").toObject().value("path").toString(), second_path);
  EXPECT_EQ(state.value("project").toObject().value("entered"), QJsonValue(true));

  const QJsonObject reopened =
      session.CallResult(QStringLiteral("project.open"), QJsonObject{{"path", first_path}});
  EXPECT_EQ(reopened.value("path").toString(), first_path);
  EXPECT_EQ(reopened.value("photo_count").toInt(), static_cast<int>(raw_files.size()));
  EXPECT_EQ(session.CallResult(QStringLiteral("state.get"))
                .value("project")
                .toObject()
                .value("path")
                .toString(),
            first_path);
}

TEST_F(AutomationProjectCommandsTest, OpenMissingFileIsRejectedAndKeepsProjectOpen) {
  InProcessAutomationSession session;
  const QString              path = session
                           .CallResult(QStringLiteral("project.create"),
                                       QJsonObject{{"folder", Folder()}, {"name", "kept_project"}})
                           .value("path")
                           .toString();
  ASSERT_FALSE(path.isEmpty());

  const auto response =
      session.Call(QStringLiteral("project.open"),
                   QJsonObject{{"path", QDir(Folder()).filePath(QStringLiteral("missing.alcd"))}});
  ASSERT_TRUE(response.has_value());
  ASSERT_TRUE(response->error.has_value());
  EXPECT_EQ(response->error->code, AutomationErrorCode::InvalidParams);
  EXPECT_EQ(response->error->data.toObject().value("pointer").toString(), QStringLiteral("/path"));
  EXPECT_TRUE(session.host().project()->ServiceReady());
  EXPECT_EQ(session.CallResult(QStringLiteral("state.get"))
                .value("project")
                .toObject()
                .value("path")
                .toString(),
            path);
}

TEST_F(AutomationProjectCommandsTest, ConfirmedReopenLoadsAnotherSessionsSave) {
  const auto raw_files = CollectCiRawFiles(1);
  ASSERT_FALSE(raw_files.empty());
  const auto local_photo = temp_dir_ / ("older-session" + raw_files.front().extension().string());
  std::filesystem::copy_file(raw_files.front(), local_photo);

  InProcessAutomationSession earlier;
  const QString path = earlier
                           .CallResult(QStringLiteral("project.create"),
                                       {{"folder", Folder()}, {"name", "shared_project"}})
                           .value("path")
                           .toString();
  ASSERT_FALSE(path.isEmpty());
  ASSERT_EQ(earlier.CallResult(QStringLiteral("project.save")).value("path").toString(), path);

  InProcessAutomationSession later;
  const QJsonObject          open_params{{"path", path}};
  ASSERT_TRUE(
      later.CallResult(QStringLiteral("project.open"), open_params).value("entered").toBool());
  later.host().import_export()->StartImport(ui::test::PathsToQStringList(raw_files));
  ASSERT_TRUE(WaitUntil([&] { return later.host().IsIdle(); }, std::chrono::minutes(2)));
  ASSERT_EQ(later.host().import_export()->ImportFailed(), 0);
  ASSERT_EQ(later.CallResult(QStringLiteral("project.save")).value("path").toString(), path);
  const auto& saved_package = later.host().project()->handler().package_path();
  const auto  newer_digest  = ProjectMaintenancePackage::Digest(saved_package);
  const auto  newer_items =
      later.CallResult(QStringLiteral("library.list")).value("items").toArray();
  ASSERT_EQ(newer_items.size(), 1);

  earlier.host().import_export()->StartImport(ui::test::PathsToQStringList({local_photo}));
  ASSERT_TRUE(WaitUntil([&] { return earlier.host().IsIdle(); }, std::chrono::minutes(2)));
  ASSERT_EQ(earlier.host().import_export()->ImportFailed(), 0);
  const auto local_items =
      earlier.CallResult(QStringLiteral("library.list")).value("items").toArray();
  ASSERT_EQ(local_items.size(), 1);
  EXPECT_NE(local_items.at(0).toObject().value("file_name"),
            newer_items.at(0).toObject().value("file_name"));

  const auto conflict = earlier.Call(QStringLiteral("project.open"), open_params);
  ASSERT_TRUE(conflict && conflict->error);
  EXPECT_TRUE(conflict->error->message.contains(QStringLiteral("project.reopen")));
  const auto unconfirmed = earlier.Call(QStringLiteral("project.reopen"));
  ASSERT_TRUE(unconfirmed && unconfirmed->error);
  EXPECT_EQ(unconfirmed->error->code, AutomationErrorCode::InvalidParams);
  const auto refused =
      earlier.Call(QStringLiteral("project.reopen"), {{"discard_unsaved_changes", false}});
  ASSERT_TRUE(refused && refused->error);
  EXPECT_EQ(refused->error->code, AutomationErrorCode::InvalidParams);
  EXPECT_EQ(earlier.CallResult(QStringLiteral("library.list")).value("items").toArray(),
            local_items);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(saved_package), newer_digest);

  const auto reopened =
      earlier.CallResult(QStringLiteral("project.reopen"), {{"discard_unsaved_changes", true}});
  EXPECT_EQ(reopened.value("path").toString(), path);
  EXPECT_TRUE(reopened.value("entered").toBool());
  EXPECT_EQ(earlier.CallResult(QStringLiteral("library.list")).value("items").toArray(),
            newer_items);
  EXPECT_EQ(ProjectMaintenancePackage::Digest(saved_package), newer_digest);
}

TEST_F(AutomationProjectCommandsTest, ConfirmedReopenKeepsWorkspaceWhenPackageIsCorrupt) {
  InProcessAutomationSession session;
  const QString path = session
                           .CallResult(QStringLiteral("project.create"),
                                       {{"folder", Folder()}, {"name", "retained_workspace"}})
                           .value("path")
                           .toString();
  ASSERT_EQ(session.CallResult(QStringLiteral("project.save")).value("path").toString(), path);
  const auto current_db = session.host().project()->handler().db_path();
  ASSERT_FALSE(current_db.empty());

  // Change the payload while leaving the header valid so the background load verifies it.
  QFile package(path);
  ASSERT_TRUE(package.open(QIODevice::ReadWrite));
  const auto offset = package.size() - 1;
  ASSERT_TRUE(package.seek(offset));
  char byte = 0;
  ASSERT_EQ(package.read(&byte, 1), 1);
  byte ^= 1;
  ASSERT_TRUE(package.seek(offset));
  ASSERT_EQ(package.write(&byte, 1), 1);
  package.close();

  const auto rejected =
      session.Call(QStringLiteral("project.reopen"), {{"discard_unsaved_changes", true}});
  ASSERT_TRUE(rejected && rejected->error);
  EXPECT_EQ(rejected->error->code, AutomationErrorCode::Failed);
  EXPECT_EQ(session.host().project()->handler().db_path(), current_db);
  EXPECT_TRUE(session.host().project()->ProjectEntered());
}

TEST_F(AutomationProjectCommandsTest, SaveAndCloseReportProjectStateErrors) {
  InProcessAutomationSession session;

  const auto                 save_without_project = session.Call(QStringLiteral("project.save"));
  ASSERT_TRUE(save_without_project.has_value() && save_without_project->error.has_value());
  EXPECT_EQ(save_without_project->error->code, AutomationErrorCode::NotReady);
  const auto close_without_project = session.Call(QStringLiteral("project.close"));
  ASSERT_TRUE(close_without_project.has_value() && close_without_project->error.has_value());
  EXPECT_EQ(close_without_project->error->code, AutomationErrorCode::NotReady);

  const QString path = session
                           .CallResult(QStringLiteral("project.create"),
                                       QJsonObject{{"folder", Folder()}, {"name", "saved_project"}})
                           .value("path")
                           .toString();
  EXPECT_EQ(session.CallResult(QStringLiteral("project.save")).value("path").toString(), path);
  EXPECT_EQ(session.CallResult(QStringLiteral("project.close"), QJsonObject{{"persist", false}})
                .value("closed"),
            QJsonValue(true));
  const QJsonObject project =
      session.CallResult(QStringLiteral("state.get")).value("project").toObject();
  EXPECT_EQ(project.value("loaded"), QJsonValue(false));
  EXPECT_EQ(project.value("path").toString(), QString());
}

TEST_F(AutomationProjectCommandsTest, LoadedProjectThatIsNotEnteredNamesProjectOpenWithItsPath) {
  InProcessAutomationSession session;
  ui::ApplicationModuleHost& host = session.host();
  const QString              path =
      session
          .CallResult(QStringLiteral("project.create"),
                      QJsonObject{{"folder", Folder()}, {"name", "not_entered_project"}})
          .value("path")
          .toString();
  ASSERT_FALSE(path.isEmpty());
  ASSERT_EQ(session.CallResult(QStringLiteral("project.close"), QJsonObject{{"persist", true}})
                .value("closed"),
            QJsonValue(true));

  // The GUI start state: the last project is loaded, and the window shows the start screen.
  ASSERT_TRUE(host.project()->PreviewProject(path));
  ASSERT_TRUE(WaitUntil([&] { return !host.project()->ProjectLoading(); }, std::chrono::minutes(1)));
  const QJsonObject project =
      session.CallResult(QStringLiteral("state.get")).value("project").toObject();
  ASSERT_EQ(project.value("loaded"), QJsonValue(true));
  ASSERT_EQ(project.value("entered"), QJsonValue(false));
  ASSERT_EQ(project.value("path").toString(), path);

  const auto response =
      session.Call(QStringLiteral("editor.open"), QJsonObject{{"element_id", 1}});
  ASSERT_TRUE(response.has_value() && response->error.has_value());
  EXPECT_EQ(response->error->code, AutomationErrorCode::NotReady);
  EXPECT_EQ(response->error->message,
            QStringLiteral(
                "The project is loaded but not open in the window; call project.open with its path."));
  EXPECT_EQ(response->error->data.toObject().value("path").toString(), path);
  EXPECT_EQ(response->error->data.toObject().value("reason").toString(), response->error->message);

  // project.open with that path enters the project.
  EXPECT_EQ(session.CallResult(QStringLiteral("project.open"), QJsonObject{{"path", path}})
                .value("entered"),
            QJsonValue(true));
}

TEST_F(AutomationProjectCommandsTest, NoProjectErrorNamesProjectOpenAndHasNoPath) {
  InProcessAutomationSession session;
  const auto response =
      session.Call(QStringLiteral("editor.open"), QJsonObject{{"element_id", 1}});
  ASSERT_TRUE(response.has_value() && response->error.has_value());
  EXPECT_EQ(response->error->code, AutomationErrorCode::NotReady);
  EXPECT_EQ(response->error->message,
            QStringLiteral("No project is open; call project.open or project.create."));
  EXPECT_FALSE(response->error->data.toObject().contains("path"));
}

TEST_F(AutomationProjectCommandsTest, CreateInMissingFolderIsRejected) {
  InProcessAutomationSession session;
  const auto                 response = session.Call(
      QStringLiteral("project.create"),
      QJsonObject{{"folder", QDir(Folder()).filePath(QStringLiteral("no_such_folder"))},
                                  {"name", "p"}});
  ASSERT_TRUE(response.has_value() && response->error.has_value());
  EXPECT_EQ(response->error->code, AutomationErrorCode::InvalidParams);
  EXPECT_EQ(response->error->data.toObject().value("pointer").toString(),
            QStringLiteral("/folder"));
  EXPECT_FALSE(session.host().project()->ServiceReady());
}

}  // namespace
}  // namespace alcedo::automation

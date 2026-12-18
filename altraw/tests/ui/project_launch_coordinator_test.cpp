//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// ProjectLaunchCoordinator tests over the real ProjectModule of ApplicationModuleHost.

#include "ui/alcedo_main/album_backend/project_launch_coordinator.hpp"

#include <gtest/gtest.h>

#include <QSignalSpy>
#include <fstream>
#include <iterator>

#include "app/project_package_writer.hpp"
#include "app/project_recovery_open.hpp"
#include "app/sleeve_service.hpp"
#include "ui/album_backend_test_fixture.hpp"

namespace altraw::ui::test {
namespace {

class ProjectLaunchCoordinatorTest : public ApplicationModuleHostTestFixture {};

TEST_F(ProjectLaunchCoordinatorTest, FailedLaunchRestoresPreviousState) {
  ApplicationModuleHost host;
  ASSERT_TRUE(CreateTestProject(host));
  ProjectLaunchCoordinator* launch       = host.project_launch();
  const auto                package_path = host.project()->handler().package_path();

  QSignalSpy                finished(launch, &ProjectLaunchCoordinator::LaunchRequestFinished);
  ASSERT_TRUE(launch->BeginOpen(PathToQString(temp_dir_ / "missing.alcd")));
  EXPECT_TRUE(launch->launch_pending());
  EXPECT_TRUE(launch->loading_overlay_visible());
  EXPECT_TRUE(launch->launch_busy());
  // A second request while one is queued is refused.
  EXPECT_FALSE(launch->BeginOpen(PathToQString(temp_dir_ / "other.alcd")));

  ASSERT_TRUE(WaitForSignal(finished));
  EXPECT_FALSE(finished.front().front().toBool());
  EXPECT_FALSE(launch->launch_pending());
  EXPECT_FALSE(launch->loading_overlay_visible());
  EXPECT_FALSE(launch->launch_busy());
  // The previous project stays entered.
  EXPECT_TRUE(host.project()->ServiceReady());
  EXPECT_TRUE(host.project()->ProjectEntered());
  EXPECT_EQ(host.project()->handler().package_path(), package_path);
}

TEST_F(ProjectLaunchCoordinatorTest, FailedLaunchFromWelcomeShowsWelcomeAgain) {
  ApplicationModuleHost     host;
  ProjectLaunchCoordinator* launch = host.project_launch();

  QSignalSpy                finished(launch, &ProjectLaunchCoordinator::LaunchRequestFinished);
  ASSERT_TRUE(launch->BeginOpen(PathToQString(temp_dir_ / "missing.alcd")));
  EXPECT_TRUE(launch->welcome_dismissed_for_launch());

  ASSERT_TRUE(WaitForSignal(finished));
  EXPECT_FALSE(finished.front().front().toBool());
  EXPECT_FALSE(launch->launch_pending());
  EXPECT_FALSE(launch->welcome_dismissed_for_launch());
  EXPECT_FALSE(host.project()->ServiceReady());
}

TEST_F(ProjectLaunchCoordinatorTest, CreateLaunchEntersProjectAndClearsLaunchState) {
  ApplicationModuleHost     host;
  ProjectLaunchCoordinator* launch = host.project_launch();

  QSignalSpy                finished(launch, &ProjectLaunchCoordinator::LaunchRequestFinished);
  QSignalSpy                changed(host.project(), &ProjectModule::ProjectChanged);
  ASSERT_TRUE(launch->BeginCreate(PathToQString(temp_dir_), QStringLiteral("launch_project")));
  ASSERT_TRUE(WaitForSignal(finished));
  EXPECT_TRUE(finished.front().front().toBool());
  // The enter-mode load keeps the overlay and the dismissed welcome surface until it ends.
  EXPECT_FALSE(launch->launch_pending());
  EXPECT_TRUE(launch->loading_overlay_visible());
  EXPECT_TRUE(launch->welcome_dismissed_for_launch());

  ASSERT_TRUE(WaitForSignal(changed, 15000));
  ProcessEvents(200);
  EXPECT_TRUE(host.project()->ServiceReady());
  EXPECT_TRUE(host.project()->ProjectEntered());
  EXPECT_FALSE(launch->loading_overlay_visible());
  EXPECT_FALSE(launch->welcome_dismissed_for_launch());
  EXPECT_FALSE(launch->launch_busy());
}

auto ReadPackageBytes(const std::filesystem::path& path) -> std::string {
  std::ifstream input(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

TEST_F(ProjectLaunchCoordinatorTest, RecoveryConflictKeepsExternalAndLocalWorkAvailable) {
  const auto package = temp_dir_ / "photos.alcd";
  const auto copy = temp_dir_ / "recovered.alcd";
  const auto root = ProjectRecoveryStore::DefaultRoot();
  constexpr image_id_t image_id = 1;
  {
    auto project = std::make_shared<ProjectService>(db_path_, meta_path_, ProjectOpenMode::kCreateNew);
    project->GetStorage()->GetImageStore().AddImage(
        std::make_shared<Image>(image_id, temp_dir_ / "photo.jpg", L"photo.jpg", ImageType::JPEG));
    const auto file = project->GetSleeveService()->Write<void>([](FileSystem& library) {
      library.CreateFileInLibrary(L"photo.jpg")->image_id_ = image_id;
    });
    ASSERT_TRUE(file.success_);
    ProjectPackageWriter writer(project, meta_path_, package);
    ASSERT_TRUE(writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace).succeeded());

    std::filesystem::path              local;
    project_pack::ProjectWorkspaceLock owner;
    QString                            error;
    ASSERT_TRUE(ProjectRecoveryStore::CreateWorkspace(root, package, QStringLiteral("local"),
                                                      &local, &owner, &error))
        << error.toStdString();
    auto opened = OpenProjectWithRecovery(root, package, local, QStringLiteral("local"));
    ASSERT_TRUE(opened.project);
    RegisterProjectRecovery(*opened.project, package);
    const auto rate = [image_id](ProjectService& service, int rating) {
      auto& store = service.GetStorage()->GetImageStore();
      auto  image = store.GetImageById(image_id);
      ASSERT_TRUE(image);
      image->exif_display_.rating_ = rating;
      store.UpdateImage(image);
    };
    rate(*opened.project, 5);
    rate(*project, 2);
    ASSERT_TRUE(writer.SaveAndWait(ProjectPackageWriter::Publication::kReplace).succeeded());
  }
  const auto saved_bytes = ReadPackageBytes(package);
  ASSERT_FALSE(saved_bytes.empty());

  ApplicationModuleHost host;
  auto* project = host.project();
  QSignalSpy choices(project, &ProjectModule::projectRecoveryRequested);
  ASSERT_TRUE(host.project_launch()->BeginOpen(PathToQString(package)));
  ASSERT_TRUE(WaitForSignal(choices, 15000));
  EXPECT_FALSE(project->ServiceReady());
  EXPECT_TRUE(project->RecoveryCanOpenSaved());
  ASSERT_EQ(project->RecoveryChoices().size(), 1);
  EXPECT_EQ(ReadPackageBytes(package), saved_bytes);

  // Reject a newly occupied destination and keep the recovery decision available.
  ASSERT_TRUE(std::filesystem::copy_file(package, copy));
  EXPECT_FALSE(project->RecoverProjectAsCopyTo(0, PathToQString(copy)));
  EXPECT_FALSE(project->RecoveryError().isEmpty());
  ASSERT_EQ(project->RecoveryChoices().size(), 1);
  EXPECT_EQ(ReadPackageBytes(copy), saved_bytes);
  ASSERT_TRUE(std::filesystem::remove(copy));

  QSignalSpy changed(project, &ProjectModule::ProjectChanged);
  ASSERT_TRUE(project->OpenSavedProject());
  ASSERT_TRUE(WaitForSignal(changed, 15000));
  ASSERT_EQ(project->handler().package_path(), package);
  const auto saved_image = project->handler().project()->GetStorage()->GetImageStore().GetImageById(image_id);
  ASSERT_TRUE(saved_image);
  EXPECT_EQ(saved_image->exif_display_.rating_, 2);
  EXPECT_EQ(ReadPackageBytes(package), saved_bytes);
  ASSERT_TRUE(project->CloseProjectWithoutSaving());

  choices.clear();
  ASSERT_TRUE(host.project_launch()->BeginOpen(PathToQString(package)));
  ASSERT_TRUE(WaitForSignal(choices, 15000));
  ASSERT_EQ(project->RecoveryChoices().size(), 1);
  changed.clear();
  ASSERT_TRUE(project->RecoverProjectAsCopyTo(0, PathToQString(copy)));
  ASSERT_TRUE(WaitForSignal(changed, 15000));
  EXPECT_EQ(project->handler().package_path(), copy);
  const auto recovered_image = project->handler().project()->GetStorage()->GetImageStore().GetImageById(image_id);
  ASSERT_TRUE(recovered_image);
  EXPECT_EQ(recovered_image->exif_display_.rating_, 5);
  EXPECT_EQ(ReadPackageBytes(package), saved_bytes);

  const auto verify = temp_dir_ / "verify";
  ASSERT_TRUE(std::filesystem::create_directory(verify));
  std::filesystem::path db, meta;
  QString error;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(copy, verify, QStringLiteral("verify"),
                                                    &db, &meta, &error)) << error.toStdString();
  ProjectService reopened(db, meta, ProjectOpenMode::kLoadExisting);
  const auto published_image = reopened.GetStorage()->GetImageStore().GetImageById(image_id);
  ASSERT_TRUE(published_image);
  EXPECT_EQ(published_image->exif_display_.rating_, 5);
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(package, verify, QStringLiteral("original"),
                                                     &db, &meta, &error))
      << error.toStdString();
  ProjectService original(db, meta, ProjectOpenMode::kLoadExisting);
  const auto     original_image = original.GetStorage()->GetImageStore().GetImageById(image_id);
  ASSERT_TRUE(original_image);
  EXPECT_EQ(original_image->exif_display_.rating_, 2);
}

}  // namespace
}  // namespace altraw::ui::test

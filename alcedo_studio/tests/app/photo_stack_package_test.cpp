//  Copyright 2026 Alcedo Studio contributors
//  SPDX-License-Identifier: Apache-2.0

#include <gtest/gtest.h>

#include <QString>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "app/import_service.hpp"
#include "app/mount_tree.hpp"
#include "app/project_package_backend.hpp"
#include "app/sleeve_service.hpp"
#include "edit/history/pipeline_history_format.hpp"
#include "image/color_label.hpp"
#include "image/image.hpp"
#include "json.hpp"
#include "sleeve/sleeve_element/sleeve_folder.hpp"
#include "storage/store/mount/mount_store.hpp"
#include "support/non_raw_import_files.hpp"
#include "support/photo_stack_test_library.hpp"
#include "support/storage_invariants.hpp"
#include "type/mount_records.hpp"
#include "type/source_file_record.hpp"
#include "type/type.hpp"

namespace alcedo {
namespace {
class PhotoStackPackageTest : public test::PhotoStackProjectTest {
 protected:
  void ReopenWithPreStackSchema(std::string_view version) {
    project->SaveProject(meta_path);
    Execute("DROP INDEX idx_photo_stack_member_stack");
    Execute("DROP TABLE PhotoStackMember");
    Execute("DROP TABLE PhotoStack");
    auto metadata = nlohmann::json::parse(std::ifstream(meta_path, std::ios::binary));
    metadata["project_file_version"] = std::string(version);
    metadata["project_file_max_supported_version"] = std::string(version);
    metadata["data_summary"]["tables"].erase("PhotoStack");
    metadata["data_summary"]["tables"].erase("PhotoStackMember");
    {
      std::ofstream out(meta_path, std::ios::binary | std::ios::trunc);
      out << metadata.dump(2);
    }
    OpenSavedProject();
  }

  void OpenSavedProject() {
    project.reset();
    project = std::make_shared<ProjectService>(db_path, meta_path, ProjectOpenMode::kLoadExisting);
  }

  /// #1535: damage the first of two saved stacks, then open the saved project. @p damage
  /// changes the rows of the given stack and returns its stored stack ID. The open reports
  /// only that stack with @p cause and changes no row; every photo shows, the members of the
  /// damaged stack as ordinary photos; the other stack stays usable; the photos of the
  /// damaged stack can be grouped and deleted; a command on the damaged stack reports an error.
  void ExpectOpenIsolatesDamagedStack(
      const std::function<std::string(const std::string&)>& damage, const std::string& cause) {
    const auto stack      = Create({0, 1, 2}, 0);
    const auto other      = Create({3, 4}, 3);
    const auto damaged_id = damage(stack);
    project->SaveProject(meta_path);
    const auto before = StackRows();
    ASSERT_NO_THROW(OpenSavedProject());
    EXPECT_EQ(project->DamagedPhotoStacksAtOpen(),
              (std::vector<DamagedPhotoStack>{{damaged_id, cause}}));
    EXPECT_EQ(StackRows(), before);
    EXPECT_EQ(Stacks().ReadMemberIds(other), Files({3, 4}));
    EXPECT_ANY_THROW(Stacks().UngroupStack(damaged_id));

    const auto page = project->GetAlbumBrowseService()->ReadAlbumQuery(
        0, {}, {}, "stack-package-model", {.limit_ = 1000, .mode = AlbumReadMode::kDisplay});
    std::vector<sl_element_id_t> shown;
    for (const auto& row : page.display_rows) {
      shown.push_back(row.file_id);
      EXPECT_EQ(row.identity.kind, row.file_id == files[3] ? AlbumDisplayKind::kStackRepresentative
                                                           : AlbumDisplayKind::kPhoto);
    }
    std::sort(shown.begin(), shown.end());
    EXPECT_EQ(shown, Files({0, 1, 2, 3, 5}));

    EXPECT_TRUE(Stacks().CreateStack(Files({2, 5}), files[5]).Changed());
    const auto removed = project->GetSleeveService()->DeleteFileEverywhere(files[1]);
    EXPECT_TRUE(removed.success_) << removed.message_;
    EXPECT_EQ(Stacks().ReadMemberIds(other), Files({3, 4}));
  }
};

TEST_F(PhotoStackPackageTest, Version011ProjectGainsEmptyStackTablesAndKeepsRootIds) {
  const auto roots = TextRows("SELECT root_id FROM PipelineRoot ORDER BY element_id");
  const auto image_id =
      project->GetAlbumBrowseService()->ReadAlbumFileRows(Files({0})).at(0).image_id_;
  project->GetImagePoolService()->Write_NoSync<void>(image_id, [](std::shared_ptr<Image> image) {
    image->SetColorLabel(ColorLabel::kGreen, true);
    image->SetDeleteMark(true);
  });
  ASSERT_TRUE(project->GetImagePoolService()->SyncWithStorage().failed_images_.empty());
  ReopenWithPreStackSchema("0.11.0");
  EXPECT_TRUE(StackRows().empty());
  EXPECT_EQ(TextRows("SELECT root_id FROM PipelineRoot ORDER BY element_id"), roots);
  const auto rows = project->GetAlbumBrowseService()->ReadAlbumFileRows(files);
  ASSERT_EQ(rows.size(), files.size());
  EXPECT_EQ(rows[0].color_labels_, ColorLabelBit(ColorLabel::kGreen));
  EXPECT_TRUE(rows[0].delete_mark_);
  project->SaveProject(meta_path);
  EXPECT_EQ(
      nlohmann::json::parse(std::ifstream(meta_path, std::ios::binary))
          .at("project_file_version")
          .get<std::string>(),
      kProjectFileVersion);
  Reopen();
  EXPECT_TRUE(StackRows().empty());
  test::ExpectStorageInvariants(*project->GetStorage());
}

TEST_F(PhotoStackPackageTest, Version012ProjectGainsEmptyStackTablesAndKeepsMountedFiles) {
  constexpr mount_id_t mount_id = 1;
  const auto [root, root_sync] =
      project->GetSleeveService()->CreateMountRootFolder(L"Mounted", mount_id);
  ASSERT_TRUE(root_sync.success_) << root_sync.message_;
  MountTreeChanges changes;
  changes.mount_id = mount_id;
  changes.root_folder_id = root->element_id_;
  changes.placements.push_back({files[0], L"", L"stack0.jpg"});
  const auto sync = project->GetSleeveService()->ApplyMountTreeChanges(changes);
  ASSERT_TRUE(sync.success_) << sync.message_;
  const MountRootRecord mount{.id = mount_id, .root_folder_id = changes.root_folder_id,
                              .root_path = temp / "Mounted"};
  const SourceFileRecord source{.element_id = files[0], .byte_size = 42,
                                 .fingerprint_version = 1};
  project->GetStorage()->GetMountStore().InsertMountRoot(mount);
  project->GetStorage()->GetMountStore().UpsertSourceFiles(std::span(&source, 1));

  ReopenWithPreStackSchema("0.12.0");

  EXPECT_TRUE(StackRows().empty());
  EXPECT_EQ(project->GetStorage()->GetMountStore().ReadMountRoots(),
            std::vector<MountRootRecord>{mount});
  EXPECT_EQ(project->GetStorage()->GetMountStore().ReadSourceFile(files[0]), source);
  project->GetSleeveService()->Read<void>([&](FileSystem& fs) {
    EXPECT_EQ(fs.Get(files[0])->mount_id_, mount_id);
    EXPECT_EQ(fs.ListFileIds(root->element_id_), Files({0}));
  });
  test::ExpectStorageInvariants(*project->GetStorage());
}

TEST_F(PhotoStackPackageTest, Version013ProjectKeepsStackMembershipOnSave) {
  Create({2, 0, 1}, 0);
  const auto before = StackRows();
  project->SaveProject(meta_path);
  auto metadata = nlohmann::json::parse(std::ifstream(meta_path, std::ios::binary));
  metadata["project_file_version"] = "0.13.0";
  metadata["project_file_max_supported_version"] = "0.13.0";
  {
    std::ofstream out(meta_path, std::ios::binary | std::ios::trunc);
    out << metadata.dump(2);
  }
  OpenSavedProject();
  EXPECT_EQ(StackRows(), before);
  project->SaveProject(meta_path);
  EXPECT_EQ(
      nlohmann::json::parse(std::ifstream(meta_path, std::ios::binary))
          .at("project_file_version")
          .get<std::string>(),
      kProjectFileVersion);
}

TEST_F(PhotoStackPackageTest, Version015ProjectKeepsDuplicateFileNamesAndGainsStackTables) {
  const auto [same_name, result] = project->GetSleeveService()->CreateFileInLibrary(L"stack0.jpg");
  ASSERT_TRUE(result.success_) << result.message_;
  const auto same_name_id = same_name->element_id_;
  ReopenWithPreStackSchema("0.15.0");
  EXPECT_TRUE(StackRows().empty());
  project->GetSleeveService()->Read<void>([&](FileSystem& fs) {
    EXPECT_EQ(fs.Get(files[0])->element_name_, L"stack0.jpg");
    EXPECT_EQ(fs.Get(same_name_id)->element_name_, L"stack0.jpg");
    const auto ids = fs.ListFileIds(kLibraryRootFolderId);
    EXPECT_NE(std::find(ids.begin(), ids.end(), files[0]), ids.end());
    EXPECT_NE(std::find(ids.begin(), ids.end(), same_name_id), ids.end());
  });
}

TEST_F(PhotoStackPackageTest, PackagedProjectReopensWithExactStackMembershipAndCover) {
  const auto first  = Create({2, 0, 1, 3}, 0);
  const auto second = Create({4, 5}, 5);
  ASSERT_TRUE(Stacks().RemoveMembers(Files({1})).Changed());
  ASSERT_TRUE(Stacks().MoveMember(files[3], PhotoStackMove::kEarlier).Changed());
  ASSERT_TRUE(Stacks().SetCover(first, files[3]).Changed());
  const auto before = StackRows();
  const auto roots  = TextRows("SELECT root_id FROM PipelineRoot ORDER BY element_id");
  project->SaveProject(meta_path);
  const auto snapshot = temp / "package-copy.db";
  const auto packed   = temp / "stacked.alcd";
  QString    error;
  ASSERT_TRUE(project_pack::CreateLiveDbSnapshot(project, snapshot, &error)) << error.toStdString();
  ASSERT_TRUE(project_pack::WritePackedProject(packed, meta_path, snapshot, &error))
      << error.toStdString();
  std::filesystem::path reopened_db;
  std::filesystem::path reopened_meta;
  ASSERT_TRUE(project_pack::UnpackProjectToWorkspace(
      packed, temp / "unpacked", QStringLiteral("Stacks"), &reopened_db, &reopened_meta, &error))
      << error.toStdString();
  project =
      std::make_shared<ProjectService>(reopened_db, reopened_meta, ProjectOpenMode::kLoadExisting);
  EXPECT_EQ(StackRows(), before);
  EXPECT_EQ(Stacks().ReadMemberIds(first), Files({3, 0, 2}));
  EXPECT_EQ(Cover(first), files[3]);
  EXPECT_EQ(Stacks().ReadMemberIds(second), Files({5, 4}));
  EXPECT_EQ(Cover(second), files[5]);
  EXPECT_EQ(TextRows("SELECT root_id FROM PipelineRoot ORDER BY element_id"), roots);
  test::ExpectStorageInvariants(*project->GetStorage());
}

TEST_F(PhotoStackPackageTest, PackageDatabaseCopyPreservesStackRowsAndFailureKeepsSource) {
  const auto stack       = Create({2, 0, 1}, 0);
  const auto before      = StackRows();
  auto&      maintenance = project->GetStorage()->Maintenance();
  const auto copied      = temp / "copy.db";
  maintenance.WriteSnapshot(copied);
  {
    auto              storage = std::make_shared<Storage>(copied);
    PhotoStackService stacks(storage);
    EXPECT_EQ(stacks.ReadMemberIds(stack), Files({0, 2, 1}));
    EXPECT_FALSE(stacks.SetCover(stack, files[0]).Changed());
  }
  const auto failed_path = temp / "failed-copy.db";
  auto       failed_wal  = failed_path;
  failed_wal += ".wal";
  std::filesystem::create_directories(failed_wal);
  std::ofstream(failed_wal / "keep", std::ios::binary) << "prevent WAL creation";
  EXPECT_THROW(maintenance.WriteSnapshot(failed_path), std::runtime_error);
  EXPECT_EQ(StackRows(), before);
  EXPECT_EQ(Number(duckorm::expr::raw(
                "SELECT COUNT(*) FROM duckdb_databases() WHERE database_name = 'pack_snapshot'")),
            0);
  const auto recovered_path = temp / "recovered-copy.db";
  EXPECT_NO_THROW(maintenance.WriteSnapshot(recovered_path));
  EXPECT_TRUE(std::filesystem::is_regular_file(recovered_path));
  EXPECT_EQ(StackRows(), before);
}

TEST_F(PhotoStackPackageTest, PackageWriteFailureReportsErrorAndKeepsWorkingStackRows) {
  Create({0, 1, 2}, 0);
  const auto before = StackRows();
  project->SaveProject(meta_path);
  const auto snapshot    = temp / "write-source.db";
  const auto destination = temp / "blocked.alcd";
  std::filesystem::create_directory(destination);
  std::ofstream(destination / "keep", std::ios::binary) << "prevent replacing the destination";
  QString error;
  ASSERT_TRUE(project_pack::CreateLiveDbSnapshot(project, snapshot, &error)) << error.toStdString();
  EXPECT_FALSE(project_pack::WritePackedProject(destination, meta_path, snapshot, &error));
  EXPECT_FALSE(error.isEmpty());
  EXPECT_TRUE(std::filesystem::is_regular_file(destination / "keep"));
  EXPECT_EQ(StackRows(), before);
  Reopen();
  EXPECT_EQ(StackRows(), before);
}

TEST_F(PhotoStackPackageTest, ImportAndMetadataWritesPreserveExistingStackMembership) {
  Create({0, 1, 2}, 0);
  const auto before = StackRows();
  const auto image =
      project->GetAlbumBrowseService()->ReadAlbumFileRows(Files({0})).at(0).image_id_;
  project->GetImagePoolService()->Write_NoSync<void>(image, [](std::shared_ptr<Image> value) {
    value->SetColorLabel(ColorLabel::kBlue, true);
    value->SetDeleteMark(true);
  });
  ASSERT_TRUE(project->GetImagePoolService()->SyncWithStorage().failed_images_.empty());
  const auto input = temp / "new-photo.jpg";
  test_support::WriteRgbRaster(input, ".jpg");
  {
    ImportServiceImpl importer(project->GetSleeveService(), project->GetImagePoolService(),
                               std::make_shared<PipelineMgmtService>(project->GetStorage()));
    auto              job = std::make_shared<ImportJob>();
    std::promise<ImportResult> finished;
    auto                       result = finished.get_future();
    job->on_finished_ = [&](const ImportResult& value) { finished.set_value(value); };
    importer.ImportToFolder({input.wstring()}, L"", {}, job);
    ASSERT_EQ(result.wait_for(std::chrono::seconds(60)), std::future_status::ready);
    const auto imported = result.get();
    EXPECT_EQ(imported.imported_, 1);
    EXPECT_EQ(imported.failed_, 0);
    ASSERT_NE(job->import_log_, nullptr);
    importer.SyncImports(job->import_log_->Snapshot(), L"");
  }
  EXPECT_EQ(StackRows(), before);
  Reopen();
  EXPECT_EQ(StackRows(), before);
  test::ExpectStorageInvariants(*project->GetStorage());
}

TEST_F(PhotoStackPackageTest, OpenIsolatesAStackWithAnInvalidSavedCover) {
  ExpectOpenIsolatesDamagedStack(
      [&](const std::string& stack) {
        Execute(std::format("UPDATE PhotoStack SET cover_file_id = {} WHERE stack_id = '{}'",
                            files[5], stack));
        return stack;
      },
      "the cover is not a member");
}

TEST_F(PhotoStackPackageTest, OpenIsolatesMembershipsWithoutASavedStack) {
  ExpectOpenIsolatesDamagedStack(
      [&](const std::string& stack) {
        Execute(std::format("DELETE FROM PhotoStack WHERE stack_id = '{}'", stack));
        return stack;
      },
      "the membership has no saved stack");
}

TEST_F(PhotoStackPackageTest, OpenIsolatesASavedStackWithOneMember) {
  ExpectOpenIsolatesDamagedStack(
      [&](const std::string& stack) {
        Execute(std::format("DELETE FROM PhotoStackMember WHERE stack_id = '{}' AND file_id <> {}",
                            stack, files[0]));
        return stack;
      },
      "the stack has fewer than two members");
}

TEST_F(PhotoStackPackageTest, OpenIsolatesAnEmptySavedStack) {
  ExpectOpenIsolatesDamagedStack(
      [&](const std::string& stack) {
        Execute(std::format("DELETE FROM PhotoStackMember WHERE stack_id = '{}'", stack));
        return stack;
      },
      "the stack has fewer than two members");
}

TEST_F(PhotoStackPackageTest, OpenIsolatesAStackWithAMalformedSavedId) {
  ExpectOpenIsolatesDamagedStack(
      [&](const std::string& stack) {
        Execute(std::format("UPDATE PhotoStack SET stack_id = 'invalid' WHERE stack_id = '{}'",
                            stack));
        Execute(std::format(
            "UPDATE PhotoStackMember SET stack_id = 'invalid' WHERE stack_id = '{}'", stack));
        return std::string("invalid");
      },
      "the stack ID is not a canonical UUID");
}

TEST_F(PhotoStackPackageTest, OpenIsolatesAStackWithAMemberThatIsNotAFile) {
  ExpectOpenIsolatesDamagedStack(
      [&](const std::string& stack) {
        // Element 0 is the library root folder.
        Execute(std::format("INSERT INTO PhotoStackMember VALUES (0, '{}', 3)", stack));
        return stack;
      },
      "a member is not a live File with one image binding");
}

}  // namespace
}  // namespace alcedo

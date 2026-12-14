//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// StorageSession: the session holds the database lock for its whole lifetime, the image root
// write stores the history root and the element pipeline JSON together or not at all, and the
// library sync stores file rows and their Image rows together or not at all (#1528).

#include "storage/store/storage_session.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <future>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "../support/storage_test_access.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "image/image.hpp"
#include "sleeve/sleeve_element/sleeve_file.hpp"
#include "sleeve/storage.hpp"
#include "storage/mapper/duckorm/duckdb_expr.hpp"
#include "storage/mapper/duckorm/duckdb_orm.hpp"
#include "support/test_temp_directory.hpp"

namespace alcedo {
namespace {

class StorageSessionTest : public ::testing::Test {
 protected:
  test::TestTempDirectory temp_dir_;
  void SetUp() override {
    db_path_ = temp_dir_ / "project.db";
    storage_ = std::make_unique<Storage>(db_path_);
  }

  void TearDown() override {
    storage_.reset();
  }

  /// True when a thread other than the caller can take the database lock now.
  auto OtherThreadCanTakeDatabaseLock() -> bool {
    auto guard = StorageTestAccess::GetDatabase(*storage_).GetConnectionGuard();
    return std::async(std::launch::async,
                      [&guard]() {
                        std::unique_lock lock(*guard.db_lock_, std::try_to_lock);
                        return lock.owns_lock();
                      })
        .get();
  }

  static auto EncodeRoots(std::initializer_list<sl_element_id_t> ids)
      -> std::vector<EncodedRootPipeline> {
    std::vector<EncodedRootPipeline> roots;
    for (const auto id : ids) {
      roots.push_back(
          CommitGraphStore::EncodeRootPipeline(id, CreateDefaultPipelineDocument(), std::nullopt));
    }
    return roots;
  }

  std::filesystem::path    db_path_;
  std::unique_ptr<Storage> storage_;
};

TEST_F(StorageSessionTest, SessionHoldsDatabaseLockForItsLifetime) {
  ASSERT_TRUE(OtherThreadCanTakeDatabaseLock());
  {
    auto session = storage_->OpenSession();
    EXPECT_FALSE(OtherThreadCanTakeDatabaseLock());
    // The lock is recursive: the thread of the session can still use the other stores.
    EXPECT_FALSE(storage_->GetElementStore().GetPipelineJsonByElementId(1).has_value());
    EXPECT_FALSE(OtherThreadCanTakeDatabaseLock());
  }
  EXPECT_TRUE(OtherThreadCanTakeDatabaseLock());
}

TEST_F(StorageSessionTest, ImageRootWriteStoresRootAndElementPipelineJson) {
  const auto roots = EncodeRoots({41, 42});
  {
    auto session = storage_->OpenSession();
    session.InsertImageRoots(roots, {R"({"image":41})", R"({"image":42})"});
  }

  auto session = storage_->OpenSession();
  for (const auto& root : roots) {
    const auto graph = session.CommitGraph().LoadGraph(root.element_id);
    ASSERT_TRUE(graph.has_value()) << root.element_id;
    EXPECT_EQ(graph->GetRootId(), root.root_id);
    EXPECT_TRUE(session.CommitGraph()
                    .GetRootSerializedPipelineState(root.element_id, root.root_id)
                    .has_value());
  }
  const auto json_41 = storage_->GetElementStore().GetPipelineJsonByElementId(41);
  ASSERT_TRUE(json_41.has_value());
  EXPECT_EQ(json_41->at("image").get<int>(), 41);
  const auto json_42 = storage_->GetElementStore().GetPipelineJsonByElementId(42);
  ASSERT_TRUE(json_42.has_value());
  EXPECT_EQ(json_42->at("image").get<int>(), 42);
}

TEST_F(StorageSessionTest, ImageRootWriteOfAStoredRootWritesNoPipelineJson) {
  {
    auto session = storage_->OpenSession();
    session.InsertImageRoots(EncodeRoots({51}), {R"({"image":51})"});
  }

  auto session = storage_->OpenSession();
  EXPECT_THROW(session.InsertImageRoots(EncodeRoots({52, 51}), {R"({"image":52})", R"({})"}),
               std::runtime_error);
  EXPECT_FALSE(session.CommitGraph().GetImageEditState(52).has_value());
  EXPECT_FALSE(storage_->GetElementStore().GetPipelineJsonByElementId(52).has_value());
  const auto json_51 = storage_->GetElementStore().GetPipelineJsonByElementId(51);
  ASSERT_TRUE(json_51.has_value());
  EXPECT_EQ(json_51->at("image").get<int>(), 51);
}

TEST_F(StorageSessionTest, ImageRootWriteRejectsAPipelineJsonCountThatDiffersFromTheRoots) {
  auto session = storage_->OpenSession();
  EXPECT_THROW(session.InsertImageRoots(EncodeRoots({61, 62}), {R"({"image":61})"}),
               std::invalid_argument);
  EXPECT_FALSE(session.CommitGraph().GetImageEditState(61).has_value());
  EXPECT_FALSE(storage_->GetElementStore().GetPipelineJsonByElementId(61).has_value());
}

class LibrarySyncTest : public StorageSessionTest {
 protected:
  /// The value of the one-cell query @p sql.
  auto Count(const std::string& sql) -> int64_t {
    auto guard = StorageTestAccess::GetDatabase(*storage_).GetConnectionGuard();
    auto lock  = guard.Lock();
    return duckorm::select_int64(guard.conn_, duckorm::expr::raw(sql)).value();
  }

  auto ImageRows(image_id_t id) -> int64_t {
    return Count(std::format("SELECT count(*) FROM Image WHERE id={}", id));
  }

  auto FileRows(sl_element_id_t id) -> int64_t {
    return Count(std::format("SELECT count(*) FROM Element WHERE id={}", id)) +
           Count(std::format("SELECT count(*) FROM FileImage WHERE file_id={}", id));
  }

  static auto NewImage(image_id_t id) -> std::shared_ptr<Image> {
    return std::make_shared<Image>(id, std::format("C:/photos/{}.ARW", id), ImageType::ARW);
  }

  static auto NewFile(sl_element_id_t id, image_id_t image_id) -> std::shared_ptr<SleeveElement> {
    auto file       = std::make_shared<SleeveFile>(id, std::format(L"{}.ARW", id));
    file->image_id_ = image_id;
    return file;
  }

  /// Writes @p files and @p images in one library sync.
  void Store(std::vector<std::shared_ptr<SleeveElement>> files,
             std::vector<std::shared_ptr<Image>>         images) {
    storage_->OpenSession().WriteLibrarySync(images, files, {}, {});
  }
};

// #1528: a file row and the Image row that it binds commit together or not at all.
TEST_F(LibrarySyncTest, WritesTheFileRowsAndTheImageRowsOfOneSync) {
  Store({NewFile(5, 7)}, {NewImage(7)});
  EXPECT_EQ(FileRows(5), 2);
  EXPECT_EQ(ImageRows(7), 1);
}

TEST_F(LibrarySyncTest, FailedImageRowWritesNoFileRow) {
  Store({}, {NewImage(7)});
  // The second Image row with id 7 violates the primary key.
  EXPECT_THROW(Store({NewFile(5, 7), NewFile(6, 8)}, {NewImage(8), NewImage(7)}),
               std::runtime_error);
  EXPECT_EQ(FileRows(5), 0);
  EXPECT_EQ(FileRows(6), 0);
  EXPECT_EQ(ImageRows(8), 0);
}

TEST_F(LibrarySyncTest, FailedElementRowWritesNoImageRow) {
  Store({NewFile(5, 7)}, {NewImage(7)});
  // The second Element row with id 5 violates the primary key.
  EXPECT_THROW(Store({NewFile(5, 8)}, {NewImage(8)}), std::runtime_error);
  EXPECT_EQ(ImageRows(8), 0);
  EXPECT_EQ(Count("SELECT count(*) FROM FileImage WHERE file_id=5 AND image_id=7"), 1);
}

// #1528: a removed file takes the Image that only it binds, in the same transaction.
TEST_F(LibrarySyncTest, RemovedFilesTakeOnlyTheImagesThatNoOtherFileBinds) {
  Store({NewFile(5, 7), NewFile(6, 8), NewFile(9, 7)}, {NewImage(7), NewImage(8)});
  const std::vector<std::shared_ptr<SleeveElement>> removed{NewFile(5, 7), NewFile(6, 8)};
  storage_->OpenSession().WriteLibrarySync({}, {}, {}, removed);
  EXPECT_EQ(FileRows(5), 0);
  EXPECT_EQ(FileRows(6), 0);
  EXPECT_EQ(ImageRows(8), 0);
  EXPECT_EQ(ImageRows(7), 1);

  // The last file of Image 7 goes: its Image goes with it.
  const std::vector<std::shared_ptr<SleeveElement>> last{NewFile(9, 7)};
  storage_->OpenSession().WriteLibrarySync({}, {}, {}, last);
  EXPECT_EQ(ImageRows(7), 0);
}

// #1528: an Image removal by id keeps the row of an Image that a file binds.
TEST_F(LibrarySyncTest, ImageRemovalKeepsAnImageThatAFileBinds) {
  Store({NewFile(5, 7)}, {NewImage(7), NewImage(8)});
  const std::vector<image_id_t> ids{7, 8};
  storage_->GetImageStore().RemoveImagesByIds(ids);
  EXPECT_EQ(ImageRows(7), 1);
  EXPECT_EQ(ImageRows(8), 0);
}

}  // namespace
}  // namespace alcedo

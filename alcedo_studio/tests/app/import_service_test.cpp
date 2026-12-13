//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include "app/import_service.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <unordered_set>
#include <vector>

#include "app/pipeline_service.hpp"
#include "app/project_service.hpp"
#include "app/raw_import_look_source.hpp"
#include "app/sleeve_error.hpp"
#include "edit/graph/color_grade_node_model.hpp"
#include "edit/graph/develop_node_model.hpp"
#include "edit/graph/drt_node_model.hpp"
#include "edit/graph/pipeline_document.hpp"
#include "import_test_fixation.hpp"
#include "storage/store/mount/mount_store.hpp"
#include "type/mount_records.hpp"
#include "type/type.hpp"

namespace alcedo {
namespace {
/// The dirty elements of the node cache whose flag is @p flag.
auto DirtyElementsWithFlag(const FileSystem& fs, SyncFlag flag)
    -> std::vector<std::shared_ptr<SleeveElement>> {
  auto elements = fs.DirtyElements();
  std::erase_if(elements, [flag](const auto& element) { return element->SyncState() != flag; });
  return elements;
}
}  // namespace

// #1304: the files of an import that cannot be read give one import_files_failed record; an
// unsupported, not selected, canceled, or Nikon HE file is not an error. The detail names each
// file with its error, at most kImportFilesFailedDetailLimit, and counts the rest.
TEST(ImportFilesFailedRecordTest, ErrorsOnlyAreListedUpToTheLimit) {
  const auto entry = [](ImportErrorCode code, const char* path, const char* message) {
    ImportLogEntry log_entry;
    log_entry.error_code_    = code;
    log_entry.source_path_   = path;
    log_entry.error_message_ = message;
    return log_entry;
  };
  ImportLogSnapshot snapshot;
  snapshot.metadata_failed_ = {
      entry(ImportErrorCode::UNSUPPORTED_FORMAT, "a.txt", "unsupported"),
      entry(ImportErrorCode::EXCLUDED_TYPE, "b.jpg", "not selected"),
      entry(ImportErrorCode::CANCELED, "c.arw", "canceled"),
      entry(ImportErrorCode::UNSUPPORTED_NIKON_HE_RAW, "d.nef", "Nikon HE"),
  };
  EXPECT_FALSE(ImportFilesFailedRecord(snapshot).has_value());

  snapshot.metadata_failed_.push_back(
      entry(ImportErrorCode::METADATA_EXTRACTION_FAILED, "e.arw", "LibRaw: file is truncated"));
  auto record = ImportFilesFailedRecord(snapshot);
  ASSERT_TRUE(record.has_value());
  EXPECT_EQ(record->category, ErrorCategory::ImportFilesFailed);
  EXPECT_EQ(record->scope, ErrorScope::Function);
  EXPECT_FALSE(record->retry_possible);
  EXPECT_EQ(record->detail, "1 file(s) cannot be imported:\ne.arw: LibRaw: file is truncated");

  for (std::size_t index = 0; index < kImportFilesFailedDetailLimit + 4; ++index) {
    snapshot.metadata_failed_.push_back(entry(ImportErrorCode::READ_FAILED, "f.arw", ""));
  }
  record = ImportFilesFailedRecord(snapshot);
  ASSERT_TRUE(record.has_value());
  EXPECT_EQ(
      record->detail.rfind(
          std::to_string(kImportFilesFailedDetailLimit + 5) + " file(s) cannot be imported:", 0),
      0u);
  EXPECT_NE(record->detail.find("\n... and 5 more"), std::string::npos) << record->detail;
}

TEST_F(ImportServiceTests, InitTest) {
  {
    ProjectService project(db_path_, meta_path_);
    auto           fs_service = project.GetSleeveService();
    auto           img_pool   = project.GetImagePoolService();

    EXPECT_NO_THROW(
        std::unique_ptr<ImportService> import_service = std::make_unique<ImportServiceImpl>(
            fs_service, img_pool, std::make_shared<PipelineMgmtService>(project.GetStorage())));
  }
}

TEST_F(ImportServiceTests, ImportEmptyTest) {
  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service       = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();

  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  std::vector<image_path_t>  empty_paths;

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();

  ImportResult               final_result;
  bool                       job_finished = false;

  import_job->on_finished_ = [&final_result, &job_finished](const ImportResult& result) {
    final_result = result;
    job_finished = true;
  };

  import_job = import_service->ImportToFolder(empty_paths, L"", {}, import_job);

  ASSERT_NE(import_job, nullptr);

  // Wait for the job to finish
  while (!job_finished) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_EQ(final_result.requested_, 0);
  EXPECT_EQ(final_result.imported_, 0);
  EXPECT_EQ(final_result.failed_, 0);
}

TEST_F(ImportServiceTests, ImportSingleFileTest) {
  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service       = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();

  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  std::vector<image_path_t> paths;
  paths.push_back(TEST_IMG_PATH "/raw/airplane/_DSC1704.NEF");

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();

  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();

  import_job->on_progress_                       = [](const ImportProgress& progress) {
    // Can log progress here if needed
    std::cout << "Progress: " << progress.metadata_done_ << "/" << progress.total_ << "\n";
  };

  import_job->on_finished_ = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service->ImportToFolder(paths, L"", {}, import_job);

  ASSERT_NE(import_job, nullptr);

  // Wait for the job to finish
  final_result_future.wait();

  ImportResult final_result_value = final_result_future.get();

  EXPECT_EQ(final_result_value.requested_, 1);
  EXPECT_EQ(final_result_value.imported_, 1);
  EXPECT_EQ(final_result_value.failed_, 0);

  ASSERT_NE(import_job->import_log_, nullptr);
  auto snapshot = import_job->import_log_->Snapshot();
  EXPECT_EQ(snapshot.created_.size(), 1u);
  EXPECT_EQ(snapshot.metadata_ok_.size(), 1u);
  EXPECT_EQ(snapshot.metadata_failed_.size(), 0u);

  import_service->SyncImports(snapshot, L"");
}

// Sleeve Node Cache Plan SN7: the new file element refers to its Image by id only, so the node
// cache can drop the element without freeing the Image of the pool.
TEST_F(ImportServiceTests, ImportedFileElementHoldsItsImageIdAndNoImage) {
  sl_element_id_t element_id = 0;
  image_id_t      image_id   = 0;
  {
    ProjectService                 project(db_path_, meta_path_);
    auto                           fs_service       = project.GetSleeveService();
    auto                           img_pool_service = project.GetImagePoolService();
    std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
        fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

    std::vector<image_path_t>  paths{TEST_IMG_PATH "/raw/airplane/_DSC1704.NEF"};
    auto                       import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      final_result.set_value(result);
    };
    import_job = import_service->ImportToFolder(paths, L"", {}, import_job);
    ASSERT_NE(import_job, nullptr);
    final_result_future.wait();
    ASSERT_EQ(final_result_future.get().imported_, 1u);

    const auto snapshot = import_job->import_log_->Snapshot();
    ASSERT_EQ(snapshot.created_.size(), 1u);
    element_id = snapshot.created_.front().element_id_;
    image_id   = snapshot.created_.front().image_id_;
    ASSERT_NE(element_id, 0u);
    ASSERT_NE(image_id, 0u);

    const auto file = fs_service->Read<std::shared_ptr<SleeveFile>>([element_id](FileSystem& fs) {
      return std::dynamic_pointer_cast<SleeveFile>(fs.Get(element_id));
    });
    ASSERT_NE(file, nullptr);
    EXPECT_EQ(file->image_id_, image_id);
    EXPECT_EQ(file->GetImage(), nullptr) << "the element links no Image";
    EXPECT_TRUE(img_pool_service->Contains(image_id)) << "the image pool owns the Image";

    import_service->SyncImports(snapshot, L"");
    project.SaveProject(meta_path_);
  }

  // The stored element keeps the image id, and the image row exists.
  ProjectService project(db_path_, meta_path_);
  const auto     stored_image_id =
      project.GetSleeveService()->Read<image_id_t>([element_id](FileSystem& fs) {
        return std::static_pointer_cast<SleeveFile>(fs.Get(element_id))->image_id_;
      });
  EXPECT_EQ(stored_image_id, image_id);
  EXPECT_NE(project.GetStorage()->GetImageStore().GetImageById(image_id), nullptr);
}

TEST_F(ImportServiceTests, ImportInvalidFileTest) {
  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service       = project.GetSleeveService();

  auto                           img_pool_service = project.GetImagePoolService();
  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  std::vector<image_path_t> paths;
  paths.push_back(TEST_IMG_PATH "/raw/airplane/invalid_file.txt");

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();

  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();

  import_job->on_progress_                       = [](const ImportProgress& progress) {
    // Can log progress here if needed
    std::cout << "Progress: " << progress.metadata_done_ << "/" << progress.total_ << "\n";
  };

  import_job->on_finished_ = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service->ImportToFolder(paths, L"", {}, import_job);

  ASSERT_NE(import_job, nullptr);

  // Wait for the job to finish
  final_result_future.wait();

  ImportResult final_result_value = final_result_future.get();

  EXPECT_EQ(final_result_value.requested_, 1);
  EXPECT_EQ(final_result_value.imported_, 0);
  EXPECT_EQ(final_result_value.failed_, 1);

  ASSERT_NE(import_job->import_log_, nullptr);
  auto snapshot = import_job->import_log_->Snapshot();
  EXPECT_EQ(snapshot.created_.size(), 0u);
  EXPECT_EQ(snapshot.metadata_ok_.size(), 0u);
  EXPECT_EQ(snapshot.metadata_failed_.size(), 0u);

  EXPECT_NO_THROW(import_service->SyncImports(snapshot, L""));
}

static auto on_progress_logger = [](const ImportProgress& progress) {
  const uint32_t     total     = progress.total_ ? progress.total_ : 1;  // avoid div by zero
  const uint32_t     done      = progress.metadata_done_;
  const uint32_t     pct       = static_cast<uint32_t>((done * 100) / total);
  constexpr uint32_t bar_width = 24;
  const uint32_t     filled    = (pct * bar_width) / 100;
  std::string        bar(bar_width, ' ');
  for (uint32_t i = 0; i < filled; ++i) {
    bar[i] = '#';
  }

  // Clear line, show green progress bar with percentage
  std::cout << "\r\033[2K[" << bar << "] " << pct << "%"
            << " | " << done << "/" << total << std::flush;
};

TEST_F(ImportServiceTests, ImportWithNonExistentFiles) {

  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();
  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  std::vector<image_path_t> paths;
  paths.push_back(TEST_IMG_PATH "/raw/airplane/non_existent_file.NEF");

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();

  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();

  import_job->on_progress_                       = [](const ImportProgress& progress) {
    // Can log progress here if needed
    std::cout << "Progress: " << progress.metadata_done_ << "/" << progress.total_ << "\n";
  };

  import_job->on_finished_ = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service->ImportToFolder(paths, L"", {}, import_job);

  ASSERT_NE(import_job, nullptr);

  // Wait for the job to finish
  final_result_future.wait();

  ImportResult final_result_value = final_result_future.get();

  EXPECT_EQ(final_result_value.requested_, 1);
  EXPECT_EQ(final_result_value.imported_, 0);
  EXPECT_EQ(final_result_value.failed_, 1);

  auto snapshot = import_job->import_log_->Snapshot();

  EXPECT_NO_THROW(import_service->SyncImports(snapshot, L""));
}

TEST_F(ImportServiceTests, BatchReadTest) {
  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();
  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));
  std::vector<image_path_t> paths;

  image_path_t              img_dir = TEST_IMG_PATH "/raw/batch_import";
  for (const auto& entry : std::filesystem::directory_iterator(img_dir)) {
    paths.push_back(entry.path());
  }

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_progress_                       = on_progress_logger;

  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    std::cout << std::endl;
    final_result.set_value(result);
  };
  import_job = import_service->ImportToFolder(paths, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  // Wait for the job to finish
  final_result_future.wait();
  ImportResult final_result_value = final_result_future.get();
  EXPECT_EQ(final_result_value.requested_, static_cast<uint32_t>(paths.size()));
  EXPECT_EQ(final_result_value.imported_, static_cast<uint32_t>(paths.size()));
  EXPECT_EQ(final_result_value.failed_, 0);

  auto snapshot = import_job->import_log_->Snapshot();
  EXPECT_NO_THROW(import_service->SyncImports(snapshot, L""));
}

TEST_F(ImportServiceTests, BatchCancelTest) {

  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();
  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  std::vector<image_path_t> paths;

  image_path_t              img_dir = TEST_IMG_PATH "/raw/batch_import";
  for (const auto& entry : std::filesystem::directory_iterator(img_dir)) {
    paths.push_back(entry.path());
  }

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_progress_                       = on_progress_logger;
  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    std::cout << std::endl;
    final_result.set_value(result);
  };
  import_job = import_service->ImportToFolder(paths, L"", {}, import_job);

  // Sleep for a short while and then cancel
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  import_job->canceled_.store(true);

  ASSERT_NE(import_job, nullptr);
  // Wait for the job to finish
  final_result_future.wait();
  ImportResult final_result_value = final_result_future.get();
  EXPECT_EQ(final_result_value.requested_, static_cast<uint32_t>(paths.size()));
  EXPECT_LT(final_result_value.imported_, static_cast<uint32_t>(paths.size()));
  // ImportToFolder returns before its placeholder loop ends, so the cancel can stop files that
  // were not submitted yet; those count as failed. Every requested file is accounted for.
  EXPECT_EQ(final_result_value.imported_ + final_result_value.failed_,
            static_cast<uint32_t>(paths.size()));
  // Files the canceled loop did not reach count in the RAW subset too.
  EXPECT_EQ(final_result_value.raw_imported_ + final_result_value.raw_failed_,
            final_result_value.raw_requested_);
  std::cout << "This test may fail occasionally in Release mode due to fast imports." << std::endl;

  auto snapshot = import_job->import_log_->Snapshot();
  EXPECT_NO_THROW(import_service->SyncImports(snapshot, L""));
}

TEST_F(ImportServiceTests, CancelAfterAllFilesQueuedSkipsQueuedMetadataTasks) {
  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service       = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();
  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  std::vector<image_path_t> paths;
  image_path_t              img_dir = TEST_IMG_PATH "/raw/batch_import";
  for (const auto& entry : std::filesystem::directory_iterator(img_dir)) {
    paths.push_back(entry.path());
  }
  ASSERT_GT(paths.size(), 64u);
  const auto                 total      = static_cast<uint32_t>(paths.size());

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  // The placeholder loop reports once more after it has queued every file. Cancel there: this is
  // the "reading" phase of the import dialog, where the loop no longer checks the job and only
  // the queued metadata tasks can honor the cancel.
  ImportJob*                 job_ptr             = import_job.get();
  import_job->on_progress_ = [job_ptr, total](const ImportProgress& progress) {
    if (progress.placeholders_created_.load() == total) {
      job_ptr->canceled_.store(true);
    }
  };
  import_job->on_finished_ = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };
  import_job = import_service->ImportToFolder(paths, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);

  ASSERT_EQ(final_result_future.wait_for(std::chrono::seconds(120)), std::future_status::ready);
  const ImportResult result = final_result_future.get();
  EXPECT_EQ(result.requested_, total);
  // Every file was queued before the cancel, so none counts as unreached; the queued tasks that
  // had not started skip their file. Only tasks already reading may still import.
  EXPECT_GT(result.canceled_, 0u);
  EXPECT_LT(result.imported_, total);
  EXPECT_EQ(result.imported_ + result.failed_, total);
  EXPECT_LE(result.canceled_, result.failed_);
  // The RAW subset is counted on the same paths as the totals, including the canceled files.
  EXPECT_LE(result.raw_imported_, result.imported_);
  EXPECT_LE(result.raw_failed_, result.failed_);
  EXPECT_EQ(result.raw_imported_ + result.raw_failed_, result.raw_requested_);

  auto                                snapshot        = import_job->import_log_->Snapshot();
  uint32_t                            canceled_in_log = 0;
  std::unordered_set<sl_element_id_t> canceled_element_ids;
  for (const auto& entry : snapshot.metadata_failed_) {
    if (entry.error_code_ == ImportErrorCode::CANCELED) {
      ++canceled_in_log;
      canceled_element_ids.insert(entry.element_id_);
    }
  }
  EXPECT_EQ(canceled_in_log, result.canceled_);
  EXPECT_EQ(snapshot.metadata_ok_.size(), result.imported_);

  // The placeholders of the skipped files leave the library; the imported files stay.
  ASSERT_NO_THROW(import_service->SyncImports(snapshot, L""));
  uint32_t files_in_root = 0;
  for (const auto& entry : fs_service->ListFolderEntries(L"/")) {
    ASSERT_NE(entry, nullptr);
    if (entry->type_ != ElementType::FILE) {
      continue;
    }
    ++files_in_root;
    EXPECT_FALSE(canceled_element_ids.contains(entry->element_id_))
        << "Canceled file " << entry->element_id_ << " is still in the library";
  }
  EXPECT_EQ(files_in_root, result.imported_);
}

TEST_F(ImportServiceTests, ImportWithInvalidFilesTest) {
  // Create several text files to the test directory
  image_path_t  img_dir           = TEST_IMG_PATH "/raw/batch_import";
  constexpr int num_invalid_files = 5;

  for (int i = 0; i < num_invalid_files; ++i) {
    std::ofstream ofs(img_dir.string() + "/invalid_file_" + std::to_string(i) + ".txt");
    ofs << "This is an invalid image file." << std::endl;
    ofs.close();
  }

  try {

    std::vector<image_path_t>      paths;
    ProjectService                 project(db_path_, meta_path_);
    auto                           fs_service = project.GetSleeveService();
    auto image_pool_service = project.GetImagePoolService();
    std::unique_ptr<ImportService> import_service     = std::make_unique<ImportServiceImpl>(
        fs_service, image_pool_service,
        std::make_shared<PipelineMgmtService>(project.GetStorage()));
    for (const auto& entry : std::filesystem::directory_iterator(img_dir)) {
      paths.push_back(entry.path());
    }
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_progress_                       = on_progress_logger;

    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      std::cout << std::endl;
      final_result.set_value(result);
    };
    import_job = import_service->ImportToFolder(paths, L"", {}, import_job);

    ASSERT_NE(import_job, nullptr);
    // Wait for the job to finish
    final_result_future.wait();
    ImportResult final_result_value = final_result_future.get();
    EXPECT_EQ(final_result_value.requested_, static_cast<uint32_t>(paths.size()));
    EXPECT_EQ(final_result_value.imported_,
              static_cast<uint32_t>(paths.size()) - num_invalid_files);
    EXPECT_EQ(final_result_value.failed_, num_invalid_files);

    ASSERT_NE(import_job->import_log_, nullptr);
    auto snapshot = import_job->import_log_->Snapshot();
    EXPECT_NO_THROW(import_service->SyncImports(snapshot, L""));
  } catch (const std::exception& e) {
    FAIL() << "Failed to create SleeveManager: " << e.what();
  }

  // Clean up the created text files
  for (int i = 0; i < num_invalid_files; ++i) {
    std::filesystem::remove(img_dir.string() + "/invalid_file_" + std::to_string(i) + ".txt");
  }
}

TEST_F(ImportServiceTests, ImportPartialSuccessWithMockRawFiles) {
  image_path_t  img_dir                = TEST_IMG_PATH "/raw/batch_import";
  constexpr int num_mock_invalid_files = 3;

  for (int i = 0; i < num_mock_invalid_files; ++i) {
    std::ofstream ofs(img_dir.string() + "/mock_invalid_" + std::to_string(i) + ".NEF");
    ofs << "Mock RAW file with invalid content." << std::endl;
    ofs.close();
  }

  try {

    std::vector<image_path_t>      paths;
    ProjectService                 project(db_path_, meta_path_);
    auto                           fs_service = project.GetSleeveService();
    auto                           image_pool_service = project.GetImagePoolService();
    std::unique_ptr<ImportService> import_service     = std::make_unique<ImportServiceImpl>(
        fs_service, image_pool_service,
        std::make_shared<PipelineMgmtService>(project.GetStorage()));
    for (const auto& entry : std::filesystem::directory_iterator(img_dir)) {
      paths.push_back(entry.path());
    }
    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_progress_                       = on_progress_logger;

    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      std::cout << std::endl;
      final_result.set_value(result);
    };
    import_job = import_service->ImportToFolder(paths, L"", {}, import_job);

    ASSERT_NE(import_job, nullptr);
    final_result_future.wait();
    ImportResult final_result_value = final_result_future.get();

    EXPECT_EQ(final_result_value.requested_, static_cast<uint32_t>(paths.size()));
    EXPECT_EQ(final_result_value.imported_,
              static_cast<uint32_t>(paths.size()) - num_mock_invalid_files);
    EXPECT_EQ(final_result_value.failed_, num_mock_invalid_files);

    ASSERT_NE(import_job->import_log_, nullptr);
    auto snapshot = import_job->import_log_->Snapshot();
    EXPECT_EQ(snapshot.created_.size(), static_cast<uint32_t>(paths.size()));
    EXPECT_EQ(snapshot.metadata_ok_.size(),
              static_cast<uint32_t>(paths.size()) - num_mock_invalid_files);
    EXPECT_EQ(snapshot.metadata_failed_.size(), num_mock_invalid_files);
    EXPECT_NO_THROW(import_service->SyncImports(snapshot, L""));
  } catch (const std::exception& e) {
    FAIL() << "Failed to create SleeveManager: " << e.what();
  }

  for (int i = 0; i < num_mock_invalid_files; ++i) {
    std::filesystem::remove(img_dir.string() + "/mock_invalid_" + std::to_string(i) + ".NEF");
  }
}

TEST_F(ImportServiceTests, ImportWithDirectories) {
  // Create several directories
  image_path_t  img_dir  = TEST_IMG_PATH "/raw/batch_import";
  constexpr int num_dirs = 3;
  for (int i = 0; i < num_dirs; ++i) {
    std::filesystem::create_directory(img_dir.string() + "/test_dir_" + std::to_string(i));
  }

  try {

    std::vector<image_path_t>      paths;
    ProjectService                 project(db_path_, meta_path_);
    auto                           fs_service = project.GetSleeveService();
    auto                           image_pool_service = project.GetImagePoolService();
    std::unique_ptr<ImportService> import_service     = std::make_unique<ImportServiceImpl>(
        fs_service, image_pool_service,
        std::make_shared<PipelineMgmtService>(project.GetStorage()));
    for (const auto& entry : std::filesystem::directory_iterator(img_dir)) {
      paths.push_back(entry.path());
    }

    std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
    std::promise<ImportResult> final_result;
    auto                       final_result_future = final_result.get_future();
    import_job->on_progress_                       = on_progress_logger;

    import_job->on_finished_                       = [&final_result](const ImportResult& result) {
      std::cout << std::endl;
      final_result.set_value(result);
    };
    import_job = import_service->ImportToFolder(paths, L"", {}, import_job);

    ASSERT_NE(import_job, nullptr);
    // Wait for the job to finish
    final_result_future.wait();
    ImportResult final_result_value = final_result_future.get();
    EXPECT_EQ(final_result_value.requested_, static_cast<uint32_t>(paths.size()));
    EXPECT_EQ(final_result_value.imported_, static_cast<uint32_t>(paths.size()) - num_dirs);
    EXPECT_EQ(final_result_value.failed_, num_dirs);

    auto snapshot = import_job->import_log_->Snapshot();
    EXPECT_NO_THROW(import_service->SyncImports(snapshot, L""));
  } catch (const std::exception& e) {
    FAIL() << "Failed to create SleeveManager: " << e.what();
  }

  // Clean up the created directories
  for (int i = 0; i < num_dirs; ++i) {
    std::filesystem::remove(img_dir.string() + "/test_dir_" + std::to_string(i));
  }
}

TEST_F(ImportServiceTests, ImportToNonExistentDestination) {

  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service = project.GetSleeveService();
  auto                           image_pool_service = project.GetImagePoolService();
  std::unique_ptr<ImportService> import_service     = std::make_unique<ImportServiceImpl>(
      fs_service, image_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  std::vector<image_path_t> paths;
  paths.push_back(TEST_IMG_PATH "/raw/airplane/_DSC1704.NEF");

  image_path_t               non_existent_dest = TEST_IMG_PATH "/raw/non_existent_folder";

  std::shared_ptr<ImportJob> import_job        = std::make_shared<ImportJob>();

  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();

  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service->ImportToFolder(paths, non_existent_dest, {}, import_job);

  ASSERT_NE(import_job, nullptr);

  // Wait for the job to finish
  final_result_future.wait();

  ImportResult final_result_value = final_result_future.get();

  EXPECT_EQ(final_result_value.requested_, 1);
  EXPECT_EQ(final_result_value.imported_, 0);
  EXPECT_EQ(final_result_value.failed_, 1);

  auto snapshot = import_job->import_log_->Snapshot();
  EXPECT_NO_THROW(import_service->SyncImports(snapshot, non_existent_dest));
  EXPECT_TRUE(fs_service->ListFolderEntries(L"/").empty());
}

// A mounted folder takes its files only from its directory (mounted_folder_plan.md, D7 and MF5).
TEST_F(ImportServiceTests, ImportIntoAMountedFolderIsRefusedBeforeAnySourceRead) {
  ProjectService project(db_path_, meta_path_);
  auto           fs_service     = project.GetSleeveService();
  auto           import_service = std::make_unique<ImportServiceImpl>(
      fs_service, project.GetImagePoolService(),
      std::make_shared<PipelineMgmtService>(project.GetStorage()));
  auto [mount_root, sync] = fs_service->CreateMountRootFolder(L"Trip", 1);
  ASSERT_TRUE(sync.success_) << sync.message_;
  MountRootRecord mount;
  mount.id             = 1;
  mount.root_folder_id = mount_root->element_id_;
  mount.root_path      = temp_dir_ / "Trip";
  project.GetStorage()->GetMountStore().InsertMountRoot(mount);

  // An existing RAW file: an import that read it would create an element and an image.
  const std::vector<image_path_t> paths{std::filesystem::path(TEST_IMG_PATH) / "raw" / "airplane" /
                                        "_DSC1704.NEF"};
  auto                            job = std::make_shared<ImportJob>();
  try {
    (void)import_service->ImportToFolder(paths, L"/Trip", {}, job);
    ADD_FAILURE() << "the import into a mounted folder started";
  } catch (const SleeveOperationError& error) {
    EXPECT_EQ(error.Code(), SleeveError::kMountedFolderStructureIsReadOnly) << error.what();
  }

  // No job started: it has no log and no progress, and the project holds no new element.
  EXPECT_EQ(job->import_log_, nullptr);
  EXPECT_EQ(job->progress_, nullptr);
  EXPECT_TRUE(fs_service->ListFolderEntries(L"/Trip").empty());
  const auto root_entries = fs_service->ListFolderEntries(L"/");
  ASSERT_EQ(root_entries.size(), 1U);
  EXPECT_EQ(root_entries[0]->element_id_, mount_root->element_id_);
  EXPECT_TRUE(project.GetStorage()->GetImageStore().GetImageByPath(paths[0]).empty());
}

// Verify that after import, element names and image names match the original
// file names exactly (not "Element#*" or similar placeholders).
TEST_F(ImportServiceTests, ImportedElementNameMatchesFileName) {
  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service       = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();

  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  // Use the tracked RAW fixture so this test does not require a private photo collection.
  const std::filesystem::path test_image_path =
      std::filesystem::path(TEST_IMG_PATH) / "ci_rawfiles" / "credit @ryanbreitkreutz _DSC0027.ARW";
  ASSERT_TRUE(std::filesystem::is_regular_file(test_image_path));
  const std::wstring expected_name = test_image_path.filename().wstring();

  std::vector<image_path_t>  paths;
  paths.push_back(test_image_path);

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();

  import_job->on_finished_ = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service->ImportToFolder(paths, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);

  final_result_future.wait();
  ImportResult result = final_result_future.get();
  ASSERT_EQ(result.imported_, 1);

  // Verify the import log entry has the correct file name
  auto snapshot = import_job->import_log_->Snapshot();
  ASSERT_EQ(snapshot.created_.size(), 1u);
  EXPECT_EQ(snapshot.created_[0].file_name_, expected_name)
      << "Import log file_name_ should match the original image filename";

  import_service->SyncImports(snapshot, L"");

  // Verify the element stored in SleeveService has the correct name
  const auto element_id = snapshot.created_[0].element_id_;
  auto       element    = fs_service->Read<std::shared_ptr<SleeveElement>>(
      [element_id](FileSystem& fs) { return fs.Get(element_id); });
  ASSERT_NE(element, nullptr);
  EXPECT_EQ(element->element_name_, expected_name)
      << "Element name should match the original image filename, not a "
         "placeholder like Element#*";

  // Verify the image stored in ImagePoolService has the correct name
  const auto image_id = snapshot.created_[0].image_id_;
  auto       img_name = img_pool_service->Read<std::wstring>(
      image_id,
      [](std::shared_ptr<Image> img) -> std::wstring { return img->image_name_; });
  EXPECT_EQ(img_name, expected_name)
      << "Image name should match the original image filename";
}

TEST_F(ImportServiceTests, ImportToSubfolder_KeepsUnsyncedAndModifiedSetsDisjoint) {
  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service       = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();
  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));

  const std::wstring subfolder = L"Imports";
  const auto         created   = fs_service->CreateFolder(L"/", subfolder);
  ASSERT_NE(created.first, nullptr);
  ASSERT_TRUE(created.second.success_);

  std::vector<image_path_t> paths;
  const auto                test_image_path =
      std::filesystem::path(TEST_IMG_PATH) / "ci_rawfiles" / "credit @ryanbreitkreutz _DSC0027.ARW";
  ASSERT_TRUE(std::filesystem::is_regular_file(test_image_path));
  paths.push_back(test_image_path);

  std::shared_ptr<ImportJob> import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };

  import_job = import_service->ImportToFolder(paths, L"/Imports", {}, import_job);
  ASSERT_NE(import_job, nullptr);

  final_result_future.wait();
  const ImportResult result = final_result_future.get();
  ASSERT_EQ(result.imported_, 1u);
  ASSERT_NE(import_job->import_log_, nullptr);
  const auto imported_name = std::filesystem::path(paths.front()).filename().wstring();

  const auto root_entries_before_sync = fs_service->ListFolderEntries(L"/");
  const auto album_entries_before_sync = fs_service->ListFolderEntries(L"/Imports");
  sl_element_id_t root_file_id = 0;
  sl_element_id_t album_file_id = 0;
  for (const auto& entry : root_entries_before_sync) {
    ASSERT_NE(entry, nullptr);
    if (entry->type_ == ElementType::FILE && entry->element_name_ == imported_name) {
      root_file_id = entry->element_id_;
    }
  }
  for (const auto& entry : album_entries_before_sync) {
    ASSERT_NE(entry, nullptr);
    if (entry->type_ == ElementType::FILE && entry->element_name_ == imported_name) {
      album_file_id = entry->element_id_;
    }
  }
  ASSERT_NE(root_file_id, 0u);
  ASSERT_EQ(album_file_id, root_file_id);

  const auto unsynced_before_sync = fs_service->Read<std::vector<std::shared_ptr<SleeveElement>>>(
      [](FileSystem& fs) { return DirtyElementsWithFlag(fs, SyncFlag::UNSYNC); });
  const auto modified_before_sync = fs_service->Read<std::vector<std::shared_ptr<SleeveElement>>>(
      [](FileSystem& fs) { return DirtyElementsWithFlag(fs, SyncFlag::MODIFIED); });

  std::unordered_set<sl_element_id_t> unsynced_ids;
  for (const auto& element : unsynced_before_sync) {
    ASSERT_NE(element, nullptr);
    unsynced_ids.insert(element->element_id_);
  }

  for (const auto& element : modified_before_sync) {
    ASSERT_NE(element, nullptr);
    EXPECT_FALSE(unsynced_ids.contains(element->element_id_))
        << "Element id " << element->element_id_
        << " must not appear in both unsynced and modified sets";
  }

  bool found_unsynced_file  = false;
  bool found_modified_folder = false;
  for (const auto& element : unsynced_before_sync) {
    if (element->type_ == ElementType::FILE &&
        element->element_name_ == std::filesystem::path(paths.front()).filename().wstring()) {
      found_unsynced_file = true;
    }
  }
  for (const auto& element : modified_before_sync) {
    if (element->type_ == ElementType::FOLDER && element->element_name_ == subfolder) {
      found_modified_folder = true;
    }
  }
  EXPECT_TRUE(found_unsynced_file);
  EXPECT_TRUE(found_modified_folder);

  const auto snapshot = import_job->import_log_->Snapshot();
  import_service->SyncImports(snapshot, L"/Imports");

  const auto root_entries_after_sync = fs_service->ListFolderEntries(L"/");
  const auto album_entries_after_sync = fs_service->ListFolderEntries(L"/Imports");
  bool found_root_membership = false;
  bool found_album_membership = false;
  for (const auto& entry : root_entries_after_sync) {
    ASSERT_NE(entry, nullptr);
    if (entry->element_id_ == root_file_id) {
      found_root_membership = true;
    }
  }
  for (const auto& entry : album_entries_after_sync) {
    ASSERT_NE(entry, nullptr);
    if (entry->element_id_ == root_file_id) {
      found_album_membership = true;
    }
  }
  EXPECT_TRUE(found_root_membership);
  EXPECT_TRUE(found_album_membership);

  const auto unsynced_after_sync = fs_service->Read<std::vector<std::shared_ptr<SleeveElement>>>(
      [](FileSystem& fs) { return DirtyElementsWithFlag(fs, SyncFlag::UNSYNC); });
  const auto modified_after_sync = fs_service->Read<std::vector<std::shared_ptr<SleeveElement>>>(
      [](FileSystem& fs) { return DirtyElementsWithFlag(fs, SyncFlag::MODIFIED); });

  EXPECT_TRUE(unsynced_after_sync.empty());
  EXPECT_TRUE(modified_after_sync.empty());
}

// Sleeve Node Cache Plan SN5: the placement of an imported file reads memory only, so an import
// into a library with 10,000 stored files loads none of them, and its sync writes the new file
// and the two folders that link it.
TEST_F(ImportServiceTests, ImportIntoALibraryWithTenThousandFilesLoadsNoStoredFileElement) {
  constexpr int   kStoredFileCount = 10'000;
  sl_element_id_t album_id         = 0;
  // The stored files are sleeve elements with no Image row: the test measures the node cache,
  // so the image binding rule of the stored project does not apply.
  check_storage_invariants_        = false;
  {
    ProjectService project(db_path_, meta_path_);
    auto           service = project.GetSleeveService();
    album_id               = service->CreateFolder(L"/", L"Imports").first->element_id_;
    const auto created     = service->Write<void>([&](FileSystem& fs) {
      for (int i = 0; i < kStoredFileCount; ++i) {
        const auto file = fs.CreateFileInLibrary(L"IMG_" + std::to_wstring(i) + L".NEF");
        fs.LinkFileToFolder(file->element_id_, album_id);
      }
    });
    ASSERT_TRUE(created.success_) << created.message_;
    project.SaveProject(meta_path_);
  }

  ProjectService                 project(db_path_, meta_path_);
  auto                           fs_service       = project.GetSleeveService();
  auto                           img_pool_service = project.GetImagePoolService();
  std::unique_ptr<ImportService> import_service   = std::make_unique<ImportServiceImpl>(
      fs_service, img_pool_service, std::make_shared<PipelineMgmtService>(project.GetStorage()));
  const auto cached_count = [&fs_service] {
    return fs_service->Read<std::size_t>([](FileSystem& fs) { return fs.Nodes().Size(); });
  };
  // The library root and the album.
  ASSERT_EQ(cached_count(), 2u);

  std::vector<image_path_t>  paths{TEST_IMG_PATH "/raw/airplane/_DSC1704.NEF"};
  auto                       import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_finished_                       = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };
  import_job = import_service->ImportToFolder(paths, L"/Imports", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  final_result_future.wait();
  ASSERT_EQ(final_result_future.get().imported_, 1u);

  EXPECT_EQ(cached_count(), 3u);
  const auto dirty = fs_service->Read<std::vector<std::shared_ptr<SleeveElement>>>(
      [](FileSystem& fs) { return fs.DirtyElements(); });
  std::unordered_set<sl_element_id_t> dirty_ids;
  for (const auto& element : dirty) {
    dirty_ids.insert(element->element_id_);
  }
  const auto  snapshot = import_job->import_log_->Snapshot();
  const auto& created  = snapshot.created_;
  ASSERT_EQ(created.size(), 1u);
  EXPECT_EQ(dirty_ids,
            (std::unordered_set<sl_element_id_t>{0, album_id, created.front().element_id_}));

  import_service->SyncImports(snapshot, L"/Imports");
  EXPECT_EQ(cached_count(), 3u);
  EXPECT_EQ(fs_service->Read<std::size_t>(
                [album_id](FileSystem& fs) { return fs.ListFileIds(album_id).size(); }),
            static_cast<std::size_t>(kStoredFileCount + 1));
}

namespace {

/// A RAW import look that differs from the product Default in every value (#918).
class CustomRawImportLookSource final : public RawImportLookSource {
 public:
  [[nodiscard]] auto Read() const -> RawImportLook override {
    ++reads_;
    RawImportLook look;
    look.exposure_ev          = 0.25f;
    look.saturation           = 1.15f;
    look.tone_curve_preset_id = "medium_contrast";
    look.drt_method           = DrtMethod::Aces20;
    look.lens_correction      = true;
    return look;
  }
  mutable std::atomic<int> reads_{0};
};

}  // namespace

TEST_F(ImportServiceTests, RawImportRootTakesTheLookOfTheSourceReadOncePerImport) {
  ProjectService project(db_path_, meta_path_);
  auto           pipeline = std::make_shared<PipelineMgmtService>(project.GetStorage());
  auto           source   = std::make_shared<CustomRawImportLookSource>();
  std::unique_ptr<ImportService> import_service = std::make_unique<ImportServiceImpl>(
      project.GetSleeveService(), project.GetImagePoolService(), pipeline, source);

  std::vector<image_path_t> paths;
  paths.push_back(TEST_IMG_PATH "/raw/airplane/_DSC1704.NEF");
  auto                       import_job = std::make_shared<ImportJob>();
  std::promise<ImportResult> final_result;
  auto                       final_result_future = final_result.get_future();
  import_job->on_finished_ = [&final_result](const ImportResult& result) {
    final_result.set_value(result);
  };
  import_job = import_service->ImportToFolder(paths, L"", {}, import_job);
  ASSERT_NE(import_job, nullptr);
  ASSERT_EQ(final_result_future.get().imported_, 1u);
  EXPECT_EQ(source->reads_.load(), 1);

  const auto snapshot = import_job->import_log_->Snapshot();
  import_service->SyncImports(snapshot, L"");
  ASSERT_EQ(snapshot.created_.size(), 1u);

  const auto history = pipeline->LoadHistorySnapshot(snapshot.created_.front().element_id_);
  ASSERT_NE(history.root_, nullptr);
  const auto expected = CreateDefaultPipelineDocument(source->Read());
  // Develop of the stored root also holds the RAW color context of the file; the grade and the
  // DRT hold only the look.
  EXPECT_EQ(history.root_->document.PrimaryGrade()->ToJson(), expected.PrimaryGrade()->ToJson());
  EXPECT_EQ(history.root_->document.Drt()->ToJson(), expected.Drt()->ToJson());
  EXPECT_TRUE(history.root_->document.Develop()->Params().LensEnabled());
}

};  // namespace alcedo

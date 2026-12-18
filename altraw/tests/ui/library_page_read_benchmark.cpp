//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Library photo page read benchmark over a real packed project (#1580).
//
// Input: ALCEDO_LIBRARY_PAGE_BENCH_FILE holds the path of one .alcd file with at least two
// pages of photos. The test is skipped when the variable is not set.
// ALCEDO_LIBRARY_PAGE_BENCH_RUNS sets the number of rounds (default 3).
//
// Each round reads every photo page of All Photos after the first one, as LibraryModule::SubmitPage
// does: one RunLibraryQuery of 1000 photos (kAlbumMetadataPageSize) with the flat presentation, in
// the photo mode and in the display mode. The test reports the time of each read and of its store
// part (AlbumBrowseService::ReadAlbumQuery), first alone and then while four threads run the
// storage work of the thumbnail lookups (ThumbnailService lookup stage: the label query of a
// batch of 8 photos, then the committed snapshots of the batch). A pause of 200 ms comes before
// each read, so the lookups also run between the reads. Each page read must stay within 200 ms.
//
// Before the timed reads, the test compares the card values of the second page with the values
// of the image pool, the source the worker read before #1580.
//
// Run a Release build: Debug timings say nothing about the page read time.

#include <gtest/gtest.h>

#include <QString>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "app/album_browse_service.hpp"
#include "app/image_pool_service.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_package_backend.hpp"
#include "app/project_package_service.hpp"
#include "app/project_service.hpp"
#include "image/image.hpp"
#include "storage/store/semantic/semantic_model_registry.hpp"
#include "type/type.hpp"
#include "ui/alcedo_main/album_backend/library_module.hpp"

namespace altraw::ui::test {
namespace {

using BenchClock = std::chrono::steady_clock;

/// The photos of one Library page (LibraryModule, kAlbumMetadataPageSize).
constexpr int64_t kPageSize        = 1000;
/// The longest page read that #1580 allows.
constexpr double  kPageReadLimitMs = 200.0;
/// The lookup workers and their batch size (ThumbnailService, #1552).
constexpr int     kLookupWorkers   = 4;
constexpr size_t  kLookupBatchSize = 8;
/// The pause before each timed page read.
constexpr auto    kPageReadInterval = std::chrono::milliseconds(200);

auto ElapsedMs(BenchClock::time_point start) -> double {
  return std::chrono::duration<double, std::milli>(BenchClock::now() - start).count();
}

auto ReadPathVariable(const char* name) -> std::filesystem::path {
#if defined(_WIN32)
  const std::wstring wide_name(name, name + std::char_traits<char>::length(name));
  const wchar_t*     raw = _wgetenv(wide_name.c_str());
  return raw == nullptr ? std::filesystem::path{} : std::filesystem::path(raw);
#else
  const char* raw = std::getenv(name);
  return raw == nullptr ? std::filesystem::path{} : std::filesystem::path(raw);
#endif
}

auto ReadRunCount() -> int {
  const char* raw = std::getenv("ALCEDO_LIBRARY_PAGE_BENCH_RUNS");
  if (raw == nullptr) {
    return 3;
  }
  const int runs = std::atoi(raw);
  return runs > 0 ? runs : 3;
}

/// Runs the storage work of the thumbnail lookups on kLookupWorkers threads until destroyed.
class LookupLoad {
 public:
  LookupLoad(std::shared_ptr<PipelineMgmtService> pipeline, std::vector<sl_element_id_t> file_ids)
      : pipeline_(std::move(pipeline)), file_ids_(std::move(file_ids)) {
    for (int worker = 0; worker < kLookupWorkers; ++worker) {
      threads_.emplace_back([this, worker] { Run(worker); });
    }
  }
  ~LookupLoad() {
    stop_.store(true);
    for (auto& thread : threads_) {
      thread.join();
    }
  }
  LookupLoad(const LookupLoad&)                    = delete;
  auto operator=(const LookupLoad&) -> LookupLoad& = delete;

  [[nodiscard]] auto Batches() const -> int64_t { return batches_.load(); }

 private:
  void Run(int worker) {
    size_t next = static_cast<size_t>(worker) * kLookupBatchSize;
    while (!stop_.load()) {
      if (next >= file_ids_.size()) {
        next = 0;
      }
      const auto count = std::min(kLookupBatchSize, file_ids_.size() - next);
      const std::span<const sl_element_id_t> batch(file_ids_.data() + next, count);
      try {
        (void)pipeline_->ListCommittedLabels(batch);
        (void)pipeline_->AcquireCommittedSnapshots(batch);
      } catch (...) {
      }
      batches_.fetch_add(1);
      next += kLookupWorkers * kLookupBatchSize;
    }
  }

  std::shared_ptr<PipelineMgmtService> pipeline_;
  std::vector<sl_element_id_t>         file_ids_;
  std::atomic<bool>                    stop_{false};
  std::atomic<int64_t>                 batches_{0};
  std::vector<std::thread>             threads_;
};

struct PageTiming {
  double store_ms = 0.0;
  double read_ms  = 0.0;
};

auto ModeName(AlbumReadMode mode) -> const char* {
  return mode == AlbumReadMode::kDisplay ? "display" : "photos";
}

/// Compare the card values of @p output with the EXIF values that @p pool holds for each row.
void ExpectPoolValues(const LibraryQueryOutput& output, ImagePoolService& pool) {
  const auto& rows = output.result_.display_rows;
  ASSERT_EQ(output.row_display_.size(), rows.size());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& display = output.row_display_[i];
    pool.Read<void>(rows[i].photo.photo_.image_id_, [&](std::shared_ptr<Image> image) {
      const auto& exif = image->exif_display_;
      EXPECT_EQ(display.iso, static_cast<int>(exif.iso_)) << i;
      EXPECT_EQ(display.aperture, static_cast<double>(exif.aperture_)) << i;
      EXPECT_EQ(display.focal_length, static_cast<double>(exif.focal_)) << i;
      EXPECT_EQ(display.is_hdr, exif.is_hdr_) << i;
      if (exif.width_ > 0 && exif.height_ > 0) {
        EXPECT_EQ(display.aspect_ratio,
                  static_cast<double>(exif.width_) / static_cast<double>(exif.height_))
            << i;
      }
    });
  }
}

TEST(LibraryPageReadBenchmark, ReadsEachPhotoPageWithinTheLimit) {
  const auto project_file = ReadPathVariable("ALCEDO_LIBRARY_PAGE_BENCH_FILE");
  if (project_file.empty()) {
    GTEST_SKIP() << "ALCEDO_LIBRARY_PAGE_BENCH_FILE is not set.";
  }
  ASSERT_TRUE(std::filesystem::is_regular_file(project_file)) << project_file.string();

  ProjectPackageService              package_service;
  std::filesystem::path              workspace_dir;
  project_pack::ProjectWorkspaceLock workspace_lock;
  std::filesystem::path              db_path;
  std::filesystem::path              meta_path;
  {
    QString error;
    ASSERT_TRUE(package_service.CreateProjectWorkspace(QStringLiteral("library_page_benchmark"),
                                                       &workspace_dir, &workspace_lock, &error))
        << error.toStdString();
    ASSERT_TRUE(package_service.UnpackProjectToWorkspace(project_file, workspace_dir,
                                                         QStringLiteral("library_page_benchmark"),
                                                         &db_path, &meta_path, &error))
        << error.toStdString();
  }

  auto project =
      std::make_shared<ProjectService>(db_path, meta_path, ProjectOpenMode::kLoadExisting);
  auto pipeline = std::make_shared<PipelineMgmtService>(project->GetStorage());

  LibraryQueryInput query;
  query.folder_id_                    = kLibraryRootFolderId;
  query.options_.local_day_time_zone_ = CurrentLocalDayTimeZone();
  query.active_model_key_ = project->GetStorage()->GetSemanticModelRegistry().ActiveModelKey();
  query.page_size_        = kPageSize;
  query.browse_           = project->GetAlbumBrowseService();
  query.filter_service_   = project->GetSleeveFilterService();
  ASSERT_NE(query.browse_, nullptr);

  // The refresh read of LibraryModule::SubmitPendingRefresh: the count and every file id.
  auto first  = query;
  first.read_ = AlbumQueryRead{.offset_              = 0,
                               .limit_               = kPageSize,
                               .read_groups_         = true,
                               .read_statistics_     = true,
                               .read_match_file_ids_ = true};
  const auto start        = BenchClock::now();
  const auto first_output = RunLibraryQuery(first);
  std::cout << "[library-page] refresh_read_ms=" << ElapsedMs(start) << "\n";
  ASSERT_TRUE(first_output.error_.isEmpty()) << first_output.error_.toStdString();
  const auto total = first_output.result_.display_count;
  ASSERT_GE(total, 2 * kPageSize) << "The project needs at least two pages of photos.";
  const auto& file_ids = first_output.result_.match_file_ids_;
  ASSERT_EQ(static_cast<int64_t>(file_ids.size()), total);
  std::cout << "[library-page] photos=" << total << " model_key=" << query.active_model_key_
            << "\n";

  const auto page_input = [&](AlbumReadMode mode, int64_t offset) {
    auto input  = query;
    input.read_ = AlbumQueryRead{.offset_ = offset, .limit_ = std::min(kPageSize, total - offset)};
    input.read_.mode = mode;
    if (mode == AlbumReadMode::kDisplay) {
      // LibraryModule::AcceptedReadInput.
      input.read_.display_offset = input.read_.offset_;
      input.read_.offset_        = 0;
    }
    return input;
  };

  {
    const auto output = RunLibraryQuery(page_input(AlbumReadMode::kPhotos, kPageSize));
    ASSERT_TRUE(output.error_.isEmpty()) << output.error_.toStdString();
    ExpectPoolValues(output, *project->GetImagePoolService());
  }

  const auto read_page = [&](AlbumReadMode mode, int64_t offset) -> PageTiming {
    const auto input = page_input(mode, offset);
    PageTiming timing;
    const auto store_start = BenchClock::now();
    const auto stored      = input.browse_->ReadAlbumQuery(
        input.Scope(), std::nullopt, input.options_, input.active_model_key_, input.read_,
        std::nullopt);
    timing.store_ms        = ElapsedMs(store_start);
    const auto read_start  = BenchClock::now();
    const auto output      = RunLibraryQuery(input);
    timing.read_ms         = ElapsedMs(read_start);
    EXPECT_TRUE(output.error_.isEmpty()) << output.error_.toStdString();
    EXPECT_EQ(output.result_.display_rows.size(),
              stored.display_rows.size() + stored.rows_.size());
    return timing;
  };

  const auto run_rounds = [&](const char* condition) -> double {
    double longest = 0.0;
    for (int round = 0; round < ReadRunCount(); ++round) {
      for (const auto mode : {AlbumReadMode::kPhotos, AlbumReadMode::kDisplay}) {
        for (int64_t offset = kPageSize; offset < total; offset += kPageSize) {
          // The grid asks for a page about once a second; the lookups run between the reads.
          std::this_thread::sleep_for(kPageReadInterval);
          const auto timing = read_page(mode, offset);
          longest           = std::max(longest, timing.read_ms);
          std::cout << "[library-page] condition=" << condition << " round=" << round
                    << " mode=" << ModeName(mode) << " offset=" << offset
                    << " store_ms=" << timing.store_ms << " read_ms=" << timing.read_ms << "\n";
        }
      }
    }
    return longest;
  };

  const double idle_longest   = run_rounds("idle");
  double       lookup_longest = 0.0;
  {
    LookupLoad load(pipeline, file_ids);
    lookup_longest = run_rounds("lookups");
    std::cout << "[library-page] lookup_batches=" << load.Batches() << "\n";
  }
  std::cout << "[library-page] longest_idle_ms=" << idle_longest
            << " longest_lookups_ms=" << lookup_longest << "\n";
  EXPECT_LE(idle_longest, kPageReadLimitMs);
  EXPECT_LE(lookup_longest, kPageReadLimitMs);

  pipeline.reset();
  query = {};
  project.reset();
  std::error_code ec;
  workspace_lock.Release();
  std::filesystem::remove_all(workspace_dir, ec);
}

}  // namespace
}  // namespace altraw::ui::test

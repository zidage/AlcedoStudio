//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

// Storage reads of the library sort, group, and import-time feature
// (album_sort_group_and_import_time_plan.md, Phase 1). Every case runs against a persisted
// project with typed metadata, written through the image pool and Sleeve services.

#include "sleeve/album_query.hpp"

#include <duckdb.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <functional>
#include <future>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "app/import_service.hpp"
#include "app/pipeline_service.hpp"
#include "app/project_service.hpp"
#include "library_search_test_support.hpp"
#include "sleeve/sleeve_element/sleeve_file.hpp"
#include "sleeve/sleeve_element/sleeve_folder.hpp"
#include "sleeve/sleeve_filter/filter_combo.hpp"
#include "sleeve/sleeve_filter/filter_factory.hpp"
#include "storage/mapper/sleeve/element/element_mapper.hpp"
#include "storage/query/filter_compiler.hpp"
#include "storage/store/semantic/semantic_embedding_store.hpp"
#include "storage/store/semantic/semantic_model_registry.hpp"
#include "storage/store/semantic/semantic_records.hpp"
#include "storage/store/semantic/semantic_vector_search.hpp"
#include "storage/store/sleeve/element_store.hpp"
#include "type/album_scope.hpp"
#include "support/non_raw_import_files.hpp"
#include "support/test_temp_directory.hpp"
#include "utils/clock/time_provider.hpp"
#include "utils/import/import_log.hpp"
#include "../support/storage_test_access.hpp"

namespace alcedo {
namespace {

using library_search_test::SyntheticImageSpec;
using library_search_test::SyntheticLibraryBuilder;

constexpr const char* kActiveModel   = "model-active";
constexpr const char* kInactiveModel = "model-inactive";
constexpr const char* kNewYork       = "America/New_York";

/// Unix seconds of a UTC wall time.
auto Utc(int year, unsigned month, unsigned day, int hour = 0, int minute = 0, int second = 0)
    -> std::time_t {
  using namespace std::chrono;
  const auto time_point = sys_days{std::chrono::year{year} / month / day} + hours{hour} +
                          minutes{minute} + seconds{second};
  return static_cast<std::time_t>(time_point.time_since_epoch().count());
}

void RunStatement(ProjectService& project, const std::string& sql) {
  auto          guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
  auto          lock  = guard.Lock();
  duckdb_result result;
  ASSERT_EQ(duckdb_query(guard.conn_, sql.c_str(), &result), DuckDBSuccess)
      << sql << ": " << duckdb_result_error(&result);
  duckdb_destroy_result(&result);
}

auto QueryText(ProjectService& project, const std::string& sql) -> std::string {
  auto          guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
  auto          lock  = guard.Lock();
  duckdb_result result;
  if (duckdb_query(guard.conn_, sql.c_str(), &result) != DuckDBSuccess) {
    ADD_FAILURE() << sql << ": " << duckdb_result_error(&result);
    duckdb_destroy_result(&result);
    return {};
  }
  std::string text = "<null>";
  if (duckdb_row_count(&result) > 0 && !duckdb_value_is_null(&result, 0, 0)) {
    char* value = duckdb_value_varchar(&result, 0, 0);
    text        = value;
    duckdb_free(value);
  }
  duckdb_destroy_result(&result);
  return text;
}

auto CompileFilter(const FilterNode& node) -> std::optional<duckorm::SqlFragment> {
  return CompileFilterPredicate(node);
}

auto RowIds(const AlbumQueryResult& result) -> std::vector<sl_element_id_t> {
  std::vector<sl_element_id_t> ids;
  for (const auto& row : result.rows_) {
    ids.push_back(row.photo_.file_id_);
  }
  return ids;
}

auto KeyText(const AlbumGroupKey& key) -> std::string {
  if (std::holds_alternative<std::monostate>(key)) {
    return "<unknown>";
  }
  if (const auto* number = std::get_if<int64_t>(&key)) {
    return std::to_string(*number);
  }
  return std::get<std::string>(key);
}

/// One fixture photo with the values the expected orders are computed from.
struct FixturePhoto {
  SyntheticImageSpec spec_;
  std::string        capture_at_;  ///< `YYYY-MM-DD HH:MM:SS`; empty when unknown.
};

/// One fixture photo: camera, lens, and capture time empty when unknown.
auto MakeFixturePhoto(const wchar_t* name, const std::string& camera, const std::string& lens,
                      const std::string& capture, int rating, std::time_t added) -> FixturePhoto {
  return FixturePhoto{.spec_       = SyntheticImageSpec{.file_name_  = name,
                                                        .image_path_ = std::wstring(L"D:/photos/") + name,
                                                        .make_       = "Maker",
                                                        .model_      = camera,
                                                        .lens_       = lens,
                                                        .date_time_  = capture,
                                                        .rating_     = rating,
                                                        .is_raw_file_ = false,
                                                        .added_time_  = added},
                      .capture_at_ = capture};
}

/// Eight photos with repeated timestamps, unknown fields, uneven groups, and equal ratings.
auto FixturePhotos() -> std::vector<FixturePhoto> {
  const auto& photo = MakeFixturePhoto;
  return {
      photo(L"a.ARW", "Canon R5", "RF 50", "2026-06-07 09:00:00", 3, Utc(2026, 9, 1, 10)),
      photo(L"b.ARW", "Canon R5", "", "2026-06-07 18:00:00", 5, Utc(2026, 9, 1, 10)),
      photo(L"c.ARW", "Nikon Z8", "Z 24-70", "2026-06-07 18:00:00", 3, Utc(2026, 9, 2, 3)),
      photo(L"d.ARW", "", "", "", 0, Utc(2026, 9, 2, 3)),
      photo(L"e.ARW", "Nikon Z8", "Z 24-70", "2026-06-06 23:30:00", 5, Utc(2026, 9, 2, 15)),
      photo(L"f.ARW", "Sony A7", "FE 35", "2026-06-05 12:00:00", 1, Utc(2026, 8, 30, 8)),
      photo(L"g.ARW", "Canon R5", "RF 50", "2026-06-06 08:00:00", 3, Utc(2026, 8, 30, 8)),
      photo(L"h.ARW", "", "FE 35", "", 3, Utc(2026, 9, 1, 23, 59, 59)),
  };
}

class AlbumQueryTest : public ::testing::Test {
 protected:
  test::TestTempDirectory temp_dir_;
  void SetUp() override {
    TimeProvider::Refresh();
    db_path_     = temp_dir_ / "project.db";
    meta_path_   = temp_dir_ / "project.json";
    scratch_dir_ = temp_dir_ / "scratch";
    std::filesystem::create_directories(scratch_dir_);
  }

  /// Remove the project files, so the next ProjectService creates a new project.
  void RemoveProjectFiles() {
    std::error_code ec;
    std::filesystem::remove(db_path_, ec);
    std::filesystem::remove(db_path_.string() + ".wal", ec);
    std::filesystem::remove(meta_path_, ec);
  }

  /// Build the eight fixture photos and @p extra_photos after them, and remember their file
  /// ids in that order.
  void BuildFixture(ProjectService& project, const std::vector<FixturePhoto>& extra_photos = {}) {
    photos_ = FixturePhotos();
    photos_.insert(photos_.end(), extra_photos.begin(), extra_photos.end());
    std::vector<SyntheticImageSpec> specs;
    for (const auto& photo : photos_) {
      specs.push_back(photo.spec_);
    }
    SyntheticLibraryBuilder builder(project);
    ids_ = builder.AddFiles(specs);
    ASSERT_EQ(ids_.size(), photos_.size());
    for (size_t index = 0; index < ids_.size(); ++index) {
      index_of_[ids_[index]] = index;
    }
  }

  auto Store(ProjectService& project) -> ElementStore& {
    return project.GetStorage()->GetElementStore();
  }

  auto ReadAll(ProjectService& project, const AlbumQueryOptions& options,
               const std::optional<duckorm::SqlFragment>& filter = std::nullopt,
               const AlbumScope& scope = AlbumScope{}, const std::string& model = kActiveModel)
      -> AlbumQueryResult {
    return Store(project).ReadAlbumQuery(
        scope, filter, options, model,
        AlbumQueryRead{
            .offset_ = 0, .limit_ = 1000, .read_groups_ = true, .read_statistics_ = true});
  }

  /// Read the whole stream in pages of @p page_size and concatenate the ids.
  auto ReadInPages(ProjectService& project, const AlbumQueryOptions& options, int64_t page_size)
      -> std::vector<sl_element_id_t> {
    std::vector<sl_element_id_t> ids;
    for (int64_t offset = 0;; offset += page_size) {
      const auto page =
          Store(project).ReadAlbumQuery(0, std::nullopt, options, kActiveModel,
                                        AlbumQueryRead{.offset_ = offset, .limit_ = page_size});
      EXPECT_EQ(page.first_occurrence_, offset);
      if (page.rows_.empty()) {
        break;
      }
      for (const auto& row : page.rows_) {
        ids.push_back(row.photo_.file_id_);
      }
    }
    return ids;
  }

  auto Photo(sl_element_id_t id) const -> const FixturePhoto& { return photos_[index_of_.at(id)]; }

  std::filesystem::path             db_path_;
  std::filesystem::path             meta_path_;
  std::filesystem::path             scratch_dir_;
  std::vector<FixturePhoto>         photos_;
  std::vector<sl_element_id_t>      ids_;
  std::map<sl_element_id_t, size_t> index_of_;
};

/// The sort value of one fixture photo as an optional comparable text (NULL when missing).
auto SortValue(const FixturePhoto& photo, AlbumSortField field) -> std::optional<std::string> {
  const auto non_empty = [](const std::string& value) -> std::optional<std::string> {
    return value.empty() ? std::nullopt : std::optional<std::string>(value);
  };
  switch (field) {
    case AlbumSortField::kCaptureTime:
      return non_empty(photo.capture_at_);
    case AlbumSortField::kImportTime: {
      char buffer[32];
      std::snprintf(buffer, sizeof(buffer), "%020lld",
                    static_cast<long long>(*photo.spec_.added_time_));
      return std::string(buffer);
    }
    case AlbumSortField::kCameraModel:
      return non_empty(photo.spec_.model_);
    case AlbumSortField::kLens:
      return non_empty(photo.spec_.lens_);
    case AlbumSortField::kRating:
      return std::to_string(photo.spec_.rating_);
    default:
      return std::nullopt;
  }
}

/// Expected flat order: the sort value in @p direction with NULLs last, then the file id.
auto ExpectedFlatOrder(const std::vector<sl_element_id_t>&                        ids,
                       const std::function<const FixturePhoto&(sl_element_id_t)>& photo,
                       AlbumSortField field, SortDirection direction)
    -> std::vector<sl_element_id_t> {
  auto expected = ids;
  std::sort(expected.begin(), expected.end(), [&](sl_element_id_t left, sl_element_id_t right) {
    const auto left_value  = SortValue(photo(left), field);
    const auto right_value = SortValue(photo(right), field);
    if (left_value.has_value() != right_value.has_value()) {
      return left_value.has_value();
    }
    if (left_value.has_value() && *left_value != *right_value) {
      return direction == SortDirection::kAscending ? *left_value < *right_value
                                                    : *left_value > *right_value;
    }
    return left < right;
  });
  return expected;
}

TEST_F(AlbumQueryTest, SortedPagesCoverAllMatchingFilesWithoutDuplicates) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto photo = [this](sl_element_id_t id) -> const FixturePhoto& { return Photo(id); };

  for (const auto field :
       {AlbumSortField::kCaptureTime, AlbumSortField::kImportTime, AlbumSortField::kCameraModel,
        AlbumSortField::kLens, AlbumSortField::kRating}) {
    for (const auto direction : {SortDirection::kAscending, SortDirection::kDescending}) {
      const AlbumQueryOptions options{.sort_field_ = field, .sort_direction_ = direction};
      const auto              expected = ExpectedFlatOrder(ids_, photo, field, direction);
      EXPECT_EQ(RowIds(ReadAll(project, options)), expected)
          << "field " << static_cast<int>(field) << " direction " << static_cast<int>(direction);
      // Pages of 3 split groups of equal values; the stream stays the same.
      const auto paged = ReadInPages(project, options, 3);
      EXPECT_EQ(paged, expected);
      EXPECT_EQ(std::set<sl_element_id_t>(paged.begin(), paged.end()).size(), ids_.size());
    }
  }
}

TEST_F(AlbumQueryTest, NoExplicitGroupOrSortKeepsFileIdOrder) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto result = ReadAll(project, AlbumQueryOptions{});
  auto       sorted = ids_;
  std::sort(sorted.begin(), sorted.end());
  EXPECT_EQ(RowIds(result), sorted);
  EXPECT_TRUE(result.groups_.empty());
  EXPECT_EQ(result.unique_file_count_, 8);
  EXPECT_EQ(result.occurrence_count_, 8);
  for (const auto& row : result.rows_) {
    EXPECT_TRUE(std::holds_alternative<std::monostate>(row.group_key_));
  }
}

TEST_F(AlbumQueryTest, ScalarGroupsCountEveryFilteredFileOnce) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  // Rating 3 or above: every photo except d (0) and f (1).
  FilterNode rating_filter{
      FilterNode::Type::Condition,
      {},
      {},
      FieldCondition{
          .field_ = FilterField::Rating, .op_ = CompareOp::GREATER_EQUAL, .value_ = int64_t{3}},
      std::nullopt};
  const auto filter = CompileFilter(rating_filter);

  const std::map<AlbumGroupField, std::vector<std::pair<std::string, int64_t>>> expected{
      {AlbumGroupField::kCameraModel, {{"Canon R5", 3}, {"Nikon Z8", 2}, {"<unknown>", 1}}},
      {AlbumGroupField::kLens, {{"FE 35", 1}, {"RF 50", 2}, {"Z 24-70", 2}, {"<unknown>", 1}}},
      {AlbumGroupField::kRating, {{"5", 2}, {"3", 4}}},
      {AlbumGroupField::kCaptureDay, {{"2026-06-07", 3}, {"2026-06-06", 2}, {"<unknown>", 1}}},
  };
  for (const auto& [field, groups] : expected) {
    const auto result = ReadAll(project, AlbumQueryOptions{.group_field_ = field}, filter);
    EXPECT_EQ(result.unique_file_count_, 6);
    EXPECT_EQ(result.occurrence_count_, 6);
    std::vector<std::pair<std::string, int64_t>> actual;
    int64_t                                      expected_first = 0;
    for (const auto& group : result.groups_) {
      actual.emplace_back(KeyText(group.key_), group.photo_count_);
      EXPECT_EQ(group.first_occurrence_, expected_first);
      expected_first += group.photo_count_;
    }
    EXPECT_EQ(actual, groups) << "group field " << static_cast<int>(field);
    EXPECT_EQ(expected_first, result.unique_file_count_);
    // Every row carries the key of the group whose range holds it.
    size_t group_index = 0;
    for (size_t row = 0; row < result.rows_.size(); ++row) {
      while (static_cast<int64_t>(row) >= result.groups_[group_index].first_occurrence_ +
                                              result.groups_[group_index].photo_count_) {
        ++group_index;
      }
      EXPECT_EQ(KeyText(result.rows_[row].group_key_), KeyText(result.groups_[group_index].key_));
    }
  }
}

/// Four photos after the eight fixture photos (12 files): a new camera, an unknown camera and
/// capture time, and ratings 4, 0, 2, and 5.
auto TwelvePhotoExtras() -> std::vector<FixturePhoto> {
  return {
      MakeFixturePhoto(L"i.ARW", "Sony A7", "FE 35", "2026-06-08 07:00:00", 4, Utc(2026, 9, 3)),
      MakeFixturePhoto(L"j.ARW", "Leica Q3", "", "", 0, Utc(2026, 9, 3)),
      MakeFixturePhoto(L"k.ARW", "Canon R5", "RF 50", "2026-06-05 06:00:00", 2, Utc(2026, 9, 4)),
      MakeFixturePhoto(L"l.ARW", "", "", "2026-06-07 10:00:00", 5, Utc(2026, 9, 4)),
  };
}

/// SQL that sets the library marks of the Image row bound to @p file_id.
auto SetMarksSql(sl_element_id_t file_id, int color_labels, bool delete_mark) -> std::string {
  return std::format(
      "UPDATE Image SET color_labels = {}, delete_mark = {} "
      "WHERE id = (SELECT image_id FROM FileImage WHERE file_id = {})",
      color_labels, delete_mark ? "TRUE" : "FALSE", file_id);
}

auto BucketPairs(const std::vector<StorageStatsBucket>& buckets)
    -> std::vector<std::pair<std::string, int>> {
  std::vector<std::pair<std::string, int>> pairs;
  for (const auto& bucket : buckets) {
    pairs.emplace_back(bucket.label_, bucket.count_);
  }
  return pairs;
}

auto BucketSum(const std::vector<StorageStatsBucket>& buckets) -> int {
  int sum = 0;
  for (const auto& bucket : buckets) {
    sum += bucket.count_;
  }
  return sum;
}

TEST_F(AlbumQueryTest, StatsBucketsMatchPageTotalAfterTypedRead) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project, TwelvePhotoExtras());
  ASSERT_EQ(ids_.size(), 12u);
  // a: red + yellow; c: yellow; i: gray; k: orange with the reserved bit 7; b and l: Delete.
  RunStatement(project, SetMarksSql(ids_[0], 0b101, false));
  RunStatement(project, SetMarksSql(ids_[1], 0, true));
  RunStatement(project, SetMarksSql(ids_[2], 0b100, false));
  RunStatement(project, SetMarksSql(ids_[8], 0b1000000, false));
  RunStatement(project, SetMarksSql(ids_[10], 0b10000010, false));
  RunStatement(project, SetMarksSql(ids_[11], 0, true));

  const auto result = Store(project).ReadAlbumQuery(
      0, std::nullopt, AlbumQueryOptions{.local_day_time_zone_ = "UTC"}, kActiveModel,
      AlbumQueryRead{.offset_ = 0, .limit_ = 5, .read_statistics_ = true});
  ASSERT_TRUE(result.statistics_.has_value());
  const auto& stats = *result.statistics_;
  EXPECT_EQ(result.rows_.size(), 5u);
  EXPECT_EQ(result.unique_file_count_, 12);
  EXPECT_EQ(stats.total_photo_count_, 12);

  // Every bucket kind partitions the 12 files, in the documented order.
  EXPECT_EQ(BucketSum(stats.camera_stats_), 12);
  EXPECT_EQ(
      BucketPairs(stats.camera_stats_),
      (std::vector<std::pair<std::string, int>>{
          {"Canon R5", 4}, {"(unknown)", 3}, {"Nikon Z8", 2}, {"Sony A7", 2}, {"Leica Q3", 1}}));
  EXPECT_EQ(
      BucketPairs(stats.date_stats_),
      (std::vector<std::pair<std::string, int>>{
          {"2026-06-08", 1}, {"2026-06-07", 4}, {"2026-06-06", 2}, {"2026-06-05", 2}, {"", 3}}));
  EXPECT_EQ(BucketPairs(stats.rating_stats_),
            (std::vector<std::pair<std::string, int>>{
                {"5", 3}, {"4", 1}, {"3", 4}, {"2", 1}, {"1", 1}, {"0", 2}}));
  EXPECT_EQ(BucketSum(stats.lens_stats_), 12);
  EXPECT_EQ(BucketSum(stats.import_date_stats_), 12);
  EXPECT_EQ(BucketPairs(stats.import_date_stats_),
            (std::vector<std::pair<std::string, int>>{{"2026-09-04", 2},
                                                      {"2026-09-03", 2},
                                                      {"2026-09-02", 3},
                                                      {"2026-09-01", 3},
                                                      {"2026-08-30", 2}}));

  // Photos for each color label code; bit 7 is no code.
  EXPECT_EQ(stats.color_label_counts_, (std::array<int, kColorLabelCount>{1, 1, 2, 0, 0, 0, 1}));
  EXPECT_EQ(stats.delete_mark_count_, 2);

  // The page read with stats and the stats-only read give the same total from their match set.
  const auto page =
      Store(project).ListSearchResultPageWithStats(0, 0, 5, std::nullopt, kActiveModel);
  EXPECT_EQ(page.page_.total_, 12u);
  EXPECT_EQ(page.page_.rows_.size(), 5u);
  EXPECT_EQ(page.stats_.total_photo_count_, 12);
  EXPECT_EQ(BucketSum(page.stats_.camera_stats_), 12);
  EXPECT_EQ(Store(project).BuildFolderStats(0).color_label_counts_, stats.color_label_counts_);
}

TEST_F(AlbumQueryTest, TypedListingReadsDecodeEveryColumn) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project, TwelvePhotoExtras());
  RunStatement(project, SetMarksSql(ids_[0], 0b101, false));
  RunStatement(project, SetMarksSql(ids_[1], 0, true));
  RunStatement(project, SetMarksSql(ids_[10], 0b10000010, false));
  // Image.file_name has no NOT NULL constraint; a NULL name reads as the empty text.
  RunStatement(project, std::format("UPDATE Image SET file_name = NULL WHERE id = (SELECT "
                                    "image_id FROM FileImage WHERE file_id = {})",
                                    ids_[3]));

  const auto rows = Store(project).ListSearchResultRows(std::vector{ids_[10], ids_[0], ids_[3]});
  ASSERT_EQ(rows.size(), 3u);
  EXPECT_EQ(rows[0].file_id_, ids_[10]);
  EXPECT_EQ(rows[0].color_labels_, 0b10);  // the reserved bit 7 is masked off
  EXPECT_EQ(rows[0].capture_date_, "2026-06-05");
  EXPECT_EQ(rows[0].rating_, 2);
  EXPECT_EQ(rows[1].file_name_, "a.ARW");
  EXPECT_EQ(rows[1].camera_model_, "Canon R5");
  EXPECT_EQ(rows[1].lens_, "RF 50");
  EXPECT_EQ(rows[1].capture_date_, "2026-06-07");
  EXPECT_EQ(rows[1].rating_, 3);
  EXPECT_EQ(rows[1].added_time_, static_cast<int64_t>(Utc(2026, 9, 1, 10)));
  EXPECT_EQ(rows[1].color_labels_, 0b101);
  EXPECT_FALSE(rows[1].delete_mark_);
  EXPECT_NE(rows[1].image_id_, 0u);
  EXPECT_EQ(rows[2].file_name_, "");
  EXPECT_EQ(rows[2].camera_model_, "");
  EXPECT_EQ(rows[2].capture_date_, "");

  // Window total on a page, and the COUNT(*) read for a page past the end.
  auto sorted_ids = ids_;
  std::sort(sorted_ids.begin(), sorted_ids.end());
  const auto second_page = Store(project).ListSearchResultPage(0, 5, 5);
  EXPECT_EQ(second_page.total_, 12u);
  ASSERT_EQ(second_page.rows_.size(), 5u);
  EXPECT_EQ(second_page.rows_[0].file_id_, sorted_ids[5]);
  const auto past_end = Store(project).ListSearchResultPage(0, 100, 5);
  EXPECT_TRUE(past_end.rows_.empty());
  EXPECT_EQ(past_end.total_, 12u);

  // The album page row carries the rating group key as a number and the Delete mark.
  const auto album = Store(project).ReadAlbumQuery(
      0, std::nullopt, AlbumQueryOptions{.group_field_ = AlbumGroupField::kRating}, kActiveModel,
      AlbumQueryRead{.offset_ = 0, .limit_ = 12, .read_groups_ = true});
  ASSERT_EQ(album.rows_.size(), 12u);
  ASSERT_FALSE(album.groups_.empty());
  EXPECT_TRUE(std::holds_alternative<int64_t>(album.groups_.front().key_));
  EXPECT_EQ(KeyText(album.groups_.front().key_), "5");
  for (const auto& row : album.rows_) {
    EXPECT_TRUE(std::holds_alternative<int64_t>(row.group_key_));
    EXPECT_EQ(KeyText(row.group_key_), std::to_string(row.photo_.rating_));
    EXPECT_EQ(row.photo_.delete_mark_, row.photo_.file_id_ == ids_[1]);
    EXPECT_FALSE(row.edited_at_ns_.has_value());
  }
  const auto position = Store(project).ReadAlbumFilePosition(
      0, std::nullopt, AlbumQueryOptions{.group_field_ = AlbumGroupField::kRating}, kActiveModel,
      ids_[0], std::nullopt);
  ASSERT_TRUE(position.has_value());
  EXPECT_TRUE(std::holds_alternative<int64_t>(position->group_key_));
  EXPECT_EQ(KeyText(position->group_key_), "3");
  // Ratings 5 (b, e, l) and 4 (i) come before the four rating 3 photos (a, c, g, h).
  EXPECT_GE(position->occurrence_index_, 4);
  EXPECT_LT(position->occurrence_index_, 8);

  const auto files = Store(project).ListFilesInFolderPage(0, 0, 3);
  ASSERT_EQ(files.size(), 3u);
  for (size_t index = 0; index < files.size(); ++index) {
    EXPECT_EQ(files[index].file_id_, sorted_ids[index]);
    EXPECT_TRUE(files[index].file_name_.ends_with(".ARW")) << files[index].file_name_;
  }
  EXPECT_EQ(Store(project).CountFilesInFolder(0), 12u);

  const auto overview = Store(project).ReadProjectOverview();
  EXPECT_EQ(overview.photo_count_, 12u);
  EXPECT_EQ(overview.edited_photo_count_, 0u);
  EXPECT_EQ(overview.earliest_capture_date_, "2026-06-05");
  EXPECT_EQ(overview.latest_capture_date_, "2026-06-08");
  EXPECT_FALSE(Store(project).ReadLastEditedFile().has_value());
}

TEST_F(AlbumQueryTest, LabelGroupsUseAllCanonicalAssignmentsFromActiveModel) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto insert_label = [&project](sl_element_id_t file_id, const char* model,
                                       const std::string& label) {
    RunStatement(project,
                 "INSERT INTO SemanticImageLabel (file_id, model_key, label, score, confident) "
                 "VALUES (" +
                     std::to_string(file_id) + ", '" + model + "', '" + label + "', 0.9, TRUE)");
  };
  // a and b hold alias-equivalent labels; c holds a label of the active model and one of
  // another model; d holds only a label of the other model. b and c are rows as older versions
  // stored them (prompt-language text, case, and spaces).
  insert_label(ids_[0], kActiveModel, "portrait");
  insert_label(ids_[1], kActiveModel, " \xE4\xBA\xBA\xE5\x83\x8F ");  // "人像" with spaces
  insert_label(ids_[2], kActiveModel, "Landscape");
  insert_label(ids_[2], kInactiveModel, "street");
  insert_label(ids_[3], kInactiveModel, "portrait");
  // Opening a project rewrites those rows to canonical keys; the label SQL compares keys only.
  std::string label_error;
  ASSERT_TRUE(project.GetStorage()
                  ->GetSemanticLabelStore()
                  .CanonicalizeImageLabels(&label_error)
                  .has_value())
      << label_error;

  const auto result = ReadAll(project, AlbumQueryOptions{.group_field_ = AlbumGroupField::kLabels});
  std::vector<std::pair<std::string, int64_t>> groups;
  for (const auto& group : result.groups_) {
    groups.emplace_back(KeyText(group.key_), group.photo_count_);
  }
  const std::vector<std::pair<std::string, int64_t>> expected_groups{
      {"landscape", 1}, {"portrait", 2}, {"<unknown>", 5}};
  EXPECT_EQ(groups, expected_groups);
  EXPECT_EQ(result.unique_file_count_, 8);
  EXPECT_EQ(result.occurrence_count_, 8);

  std::map<std::string, std::set<sl_element_id_t>> members;
  for (const auto& row : result.rows_) {
    members[KeyText(row.group_key_)].insert(row.photo_.file_id_);
  }
  EXPECT_EQ(members["portrait"], (std::set<sl_element_id_t>{ids_[0], ids_[1]}));
  EXPECT_EQ(members["landscape"], (std::set<sl_element_id_t>{ids_[2]}));
  // d has a label only in the inactive model, so it stays in the unlabelled group.
  EXPECT_TRUE(members["<unknown>"].contains(ids_[3]));

  // The Inspector label buckets read the same canonical relation.
  ASSERT_TRUE(result.statistics_.has_value());
  std::map<std::string, int> label_buckets;
  for (const auto& bucket : result.statistics_->label_stats_) {
    label_buckets[bucket.label_] = bucket.count_;
  }
  EXPECT_EQ(label_buckets, (std::map<std::string, int>{{"landscape", 1}, {"portrait", 2}}));

  // The label sort uses each file's minimum canonical key, unlabelled files last.
  const auto sorted = ReadAll(project, AlbumQueryOptions{.sort_field_ = AlbumSortField::kLabels});
  const auto ids    = RowIds(sorted);
  ASSERT_EQ(ids.size(), 8u);
  EXPECT_EQ(ids[0], ids_[2]);
  EXPECT_EQ(std::set<sl_element_id_t>(ids.begin() + 1, ids.begin() + 3),
            (std::set<sl_element_id_t>{ids_[0], ids_[1]}));
}

// Issue #609: the file id of every occurrence, read in the transaction of the counts and the
// groups, is the order of the page rows, also when the page read reads no row.
TEST_F(AlbumQueryTest, OccurrenceFileIdsFollowThePageOrderWithOneEntryPerOccurrence) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  for (const auto& [file_id, label] : std::vector<std::pair<sl_element_id_t, std::string>>{
           {ids_[0], "portrait"}, {ids_[1], "landscape"}, {ids_[2], "portrait"}}) {
    RunStatement(project,
                 "INSERT INTO SemanticImageLabel (file_id, model_key, label, score, confident) "
                 "VALUES (" +
                     std::to_string(file_id) + ", '" + kActiveModel + "', '" + label +
                     "', 0.9, TRUE)");
  }
  for (const auto& options : {AlbumQueryOptions{.group_field_ = AlbumGroupField::kLabels},
                              AlbumQueryOptions{.sort_field_     = AlbumSortField::kCaptureTime,
                                                .sort_direction_ = SortDirection::kDescending,
                                                .group_field_ = AlbumGroupField::kCameraModel}}) {
    const auto result = Store(project).ReadAlbumQuery(
        0, std::nullopt, options, kActiveModel,
        AlbumQueryRead{
            .offset_ = 0, .limit_ = 1000, .read_groups_ = true, .read_occurrence_file_ids_ = true});
    EXPECT_EQ(result.occurrence_file_ids_, RowIds(result));
    EXPECT_EQ(static_cast<int64_t>(result.occurrence_file_ids_.size()), result.occurrence_count_);
  }
  const auto options = AlbumQueryOptions{.group_field_ = AlbumGroupField::kLabels};
  const auto labels =
      Store(project).ReadAlbumQuery(0, std::nullopt, options, kActiveModel,
                                    AlbumQueryRead{.limit_ = 0, .read_occurrence_file_ids_ = true});
  EXPECT_TRUE(labels.rows_.empty());
  EXPECT_EQ(labels.occurrence_file_ids_, RowIds(ReadAll(project, options)));
  // The labelled files come first: landscape, then portrait in file id order.
  ASSERT_GE(labels.occurrence_file_ids_.size(), 3u);
  EXPECT_EQ(std::vector<sl_element_id_t>(labels.occurrence_file_ids_.begin(),
                                         labels.occurrence_file_ids_.begin() + 3),
            (std::vector<sl_element_id_t>{ids_[1], ids_[0], ids_[2]}));
  // Without the option the result has no occurrence ids.
  EXPECT_TRUE(ReadAll(project, AlbumQueryOptions{}).occurrence_file_ids_.empty());
}

// Issue #958: the match ids are the unique files of the result in ascending id order, whatever
// the sort and the groups, so the Library can test whether a selected photo is in the result
// with a binary search.
TEST_F(AlbumQueryTest, MatchFileIdsAreTheUniqueResultFilesInIdOrder) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto options = AlbumQueryOptions{.sort_field_     = AlbumSortField::kCaptureTime,
                                         .sort_direction_ = SortDirection::kDescending,
                                         .group_field_    = AlbumGroupField::kCameraModel};
  const auto result  = Store(project).ReadAlbumQuery(
      0, std::nullopt, options, kActiveModel,
      AlbumQueryRead{.limit_ = 0, .read_occurrence_file_ids_ = true, .read_match_file_ids_ = true});
  std::vector<sl_element_id_t> expected = result.occurrence_file_ids_;
  std::sort(expected.begin(), expected.end());
  expected.erase(std::unique(expected.begin(), expected.end()), expected.end());
  // The shown order is not the id order, and the match ids still are.
  EXPECT_NE(result.occurrence_file_ids_, expected);
  EXPECT_EQ(result.match_file_ids_, expected);
  EXPECT_EQ(static_cast<int64_t>(result.match_file_ids_.size()), result.unique_file_count_);
  // Without the option the result has no match ids.
  EXPECT_TRUE(ReadAll(project, AlbumQueryOptions{}).match_file_ids_.empty());
}

TEST_F(AlbumQueryTest, ImportDayFilterUsesLocalMidnightBoundaries) {
  ProjectService                                            project(db_path_, meta_path_);
  // America/New_York: 2026-06-10 is an ordinary EDT day (UTC-4, starts 04:00 UTC); 2026-03-08
  // is the spring-forward day (starts 05:00 UTC, 23 hours long, next midnight 04:00 UTC).
  const std::vector<std::pair<const wchar_t*, std::time_t>> times{
      {L"before_june.ARW", Utc(2026, 6, 10, 3, 59, 59)},
      {L"june_start.ARW", Utc(2026, 6, 10, 4, 0, 0)},
      {L"june_end.ARW", Utc(2026, 6, 11, 3, 59, 59)},
      {L"after_june.ARW", Utc(2026, 6, 11, 4, 0, 0)},
      {L"before_dst.ARW", Utc(2026, 3, 8, 4, 59, 59)},
      {L"dst_start.ARW", Utc(2026, 3, 8, 5, 0, 0)},
      {L"dst_end.ARW", Utc(2026, 3, 9, 3, 59, 59)},
      {L"after_dst.ARW", Utc(2026, 3, 9, 4, 0, 0)},
  };
  std::vector<SyntheticImageSpec> specs;
  for (const auto& [name, added] : times) {
    specs.push_back(SyntheticImageSpec{.file_name_   = name,
                                       .image_path_  = std::wstring(L"D:/") + name,
                                       .is_raw_file_ = false,
                                       .added_time_  = added});
  }
  SyntheticLibraryBuilder builder(project);
  const auto              ids = builder.AddFiles(specs);
  ASSERT_EQ(ids.size(), times.size());

  const auto names_on_day = [&](const wchar_t* day) {
    const auto result =
        ReadAll(project, AlbumQueryOptions{.local_day_time_zone_ = kNewYork},
                CompileFilter(sleeve_filter::BuildImportDateBucketFilter(day, kNewYork)));
    std::set<std::string> names;
    for (const auto& row : result.rows_) {
      names.insert(row.photo_.file_name_);
    }
    return names;
  };
  EXPECT_EQ(names_on_day(L"2026-06-10"), (std::set<std::string>{"june_start.ARW", "june_end.ARW"}));
  EXPECT_EQ(names_on_day(L"2026-03-08"), (std::set<std::string>{"dst_start.ARW", "dst_end.ARW"}));

  // Groups, statistics, and the filter agree on the same local day.
  const auto grouped =
      ReadAll(project, AlbumQueryOptions{.group_field_         = AlbumGroupField::kImportDay,
                                         .local_day_time_zone_ = kNewYork});
  std::map<std::string, std::string> day_of;
  for (const auto& row : grouped.rows_) {
    day_of[row.photo_.file_name_] = KeyText(row.group_key_);
  }
  EXPECT_EQ(day_of["before_june.ARW"], "2026-06-09");
  EXPECT_EQ(day_of["june_start.ARW"], "2026-06-10");
  EXPECT_EQ(day_of["june_end.ARW"], "2026-06-10");
  EXPECT_EQ(day_of["after_june.ARW"], "2026-06-11");
  EXPECT_EQ(day_of["before_dst.ARW"], "2026-03-07");
  EXPECT_EQ(day_of["dst_start.ARW"], "2026-03-08");
  EXPECT_EQ(day_of["dst_end.ARW"], "2026-03-08");
  EXPECT_EQ(day_of["after_dst.ARW"], "2026-03-09");
  ASSERT_TRUE(grouped.statistics_.has_value());
  std::map<std::string, int> buckets;
  for (const auto& bucket : grouped.statistics_->import_date_stats_) {
    buckets[bucket.label_] = bucket.count_;
  }
  EXPECT_EQ(buckets["2026-06-10"], 2);
  EXPECT_EQ(buckets["2026-03-08"], 2);
}

TEST_F(AlbumQueryTest, ImportDayFilterRejectsInvalidDaysAndEmptyZones) {
  EXPECT_THROW((void)sleeve_filter::BuildImportDateBucketFilter(L"2026-02-30", kNewYork),
               std::invalid_argument);
  EXPECT_THROW((void)sleeve_filter::BuildImportDateBucketFilter(L"2026-6-1", kNewYork),
               std::invalid_argument);
  EXPECT_THROW((void)sleeve_filter::BuildImportDateBucketFilter(L"not a day", kNewYork),
               std::invalid_argument);
  EXPECT_THROW((void)sleeve_filter::BuildImportDateBucketFilter(L"2026-06-01", ""),
               std::invalid_argument);
  EXPECT_NO_THROW((void)sleeve_filter::BuildImportDateBucketFilter(L"2024-02-29", kNewYork));
}

TEST_F(AlbumQueryTest, UnknownImportTimeFormsTheLastImportDayGroup) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  RunStatement(project,
               "UPDATE Element SET added_time = NULL WHERE id = " + std::to_string(ids_[3]));

  const auto grouped =
      ReadAll(project, AlbumQueryOptions{.group_field_         = AlbumGroupField::kImportDay,
                                         .local_day_time_zone_ = "UTC"});
  ASSERT_FALSE(grouped.groups_.empty());
  EXPECT_EQ(KeyText(grouped.groups_.back().key_), "<unknown>");
  EXPECT_EQ(grouped.groups_.back().photo_count_, 1);
  EXPECT_EQ(grouped.rows_.back().photo_.file_id_, ids_[3]);
  EXPECT_FALSE(grouped.rows_.back().photo_.added_time_.has_value());

  const auto unknown = ReadAll(project, AlbumQueryOptions{},
                               CompileFilter(sleeve_filter::BuildImportDateUnknownFilter()));
  EXPECT_EQ(RowIds(unknown), std::vector<sl_element_id_t>{ids_[3]});
}

TEST_F(AlbumQueryTest, DateGroupsAndPhotosFollowTheSameTimeSortDirection) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto id   = [this](size_t index) { return ids_[index]; };
  const auto days = [](const AlbumQueryResult& result) {
    std::vector<std::string> keys;
    for (const auto& group : result.groups_) {
      keys.push_back(KeyText(group.key_));
    }
    return keys;
  };
  // The capture-time sort orders the capture days and the photos inside a day in the same
  // direction (full capture time, then the file id); unknown days stay last.
  {
    const auto ascending =
        ReadAll(project, AlbumQueryOptions{.sort_field_     = AlbumSortField::kCaptureTime,
                                           .sort_direction_ = SortDirection::kAscending,
                                           .group_field_    = AlbumGroupField::kCaptureDay});
    EXPECT_EQ(RowIds(ascending), (std::vector<sl_element_id_t>{id(5), id(6), id(4), id(0), id(1),
                                                               id(2), id(3), id(7)}));
    EXPECT_EQ(days(ascending),
              (std::vector<std::string>{"2026-06-05", "2026-06-06", "2026-06-07", "<unknown>"}));
    const auto descending =
        ReadAll(project, AlbumQueryOptions{.sort_field_     = AlbumSortField::kCaptureTime,
                                           .sort_direction_ = SortDirection::kDescending,
                                           .group_field_    = AlbumGroupField::kCaptureDay});
    EXPECT_EQ(RowIds(descending), (std::vector<sl_element_id_t>{id(1), id(2), id(0), id(4), id(6),
                                                                id(5), id(3), id(7)}));
  }
  // Import days in UTC: 09-02 {c, d, e}, 09-01 {a, b, h}, 08-30 {f, g}.
  {
    const auto ascending =
        ReadAll(project, AlbumQueryOptions{.sort_field_          = AlbumSortField::kImportTime,
                                           .sort_direction_      = SortDirection::kAscending,
                                           .group_field_         = AlbumGroupField::kImportDay,
                                           .local_day_time_zone_ = "UTC"});
    EXPECT_EQ(RowIds(ascending), (std::vector<sl_element_id_t>{id(5), id(6), id(0), id(1), id(7),
                                                               id(2), id(3), id(4)}));
    EXPECT_EQ(days(ascending),
              (std::vector<std::string>{"2026-08-30", "2026-09-01", "2026-09-02"}));
    const auto descending =
        ReadAll(project, AlbumQueryOptions{.sort_field_          = AlbumSortField::kImportTime,
                                           .sort_direction_      = SortDirection::kDescending,
                                           .group_field_         = AlbumGroupField::kImportDay,
                                           .local_day_time_zone_ = "UTC"});
    EXPECT_EQ(RowIds(descending), (std::vector<sl_element_id_t>{id(4), id(2), id(3), id(7), id(0),
                                                                id(1), id(5), id(6)}));
    EXPECT_EQ(days(descending),
              (std::vector<std::string>{"2026-09-02", "2026-09-01", "2026-08-30"}));
  }
}

TEST_F(AlbumQueryTest, DateGroupTimestampResolvesEqualPhotoSortValues) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto              id = [this](size_t index) { return ids_[index]; };
  // Capture day 2026-06-07 holds a (3, 09:00), b (5, 18:00), c (3, 18:00): rating DESC, then
  // capture time newest first, then the file id.
  const AlbumQueryOptions capture_options{.sort_field_     = AlbumSortField::kRating,
                                          .sort_direction_ = SortDirection::kDescending,
                                          .group_field_    = AlbumGroupField::kCaptureDay};
  const auto              capture = ReadAll(project, capture_options);
  EXPECT_EQ(RowIds(capture),
            (std::vector<sl_element_id_t>{id(1), id(2), id(0), id(4), id(6), id(5), id(7), id(3)}));
  // Import day 2026-09-01 (UTC) holds a (3, 10:00), b (5, 10:00), h (3, 23:59:59).
  const AlbumQueryOptions import_options{.sort_field_          = AlbumSortField::kRating,
                                         .sort_direction_      = SortDirection::kDescending,
                                         .group_field_         = AlbumGroupField::kImportDay,
                                         .local_day_time_zone_ = "UTC"};
  const auto              imported = ReadAll(project, import_options);
  EXPECT_EQ(RowIds(imported),
            (std::vector<sl_element_id_t>{id(4), id(2), id(3), id(1), id(7), id(0), id(6), id(5)}));

  // Position reads agree with the page order for every photo, with ties and NULL fields.
  for (const auto& [options, result] :
       {std::pair{capture_options, capture}, std::pair{import_options, imported}}) {
    for (size_t index = 0; index < result.rows_.size(); ++index) {
      const auto position =
          Store(project).ReadAlbumFilePosition(0, std::nullopt, options, kActiveModel,
                                               result.rows_[index].photo_.file_id_, std::nullopt);
      ASSERT_TRUE(position.has_value());
      EXPECT_EQ(position->occurrence_index_, static_cast<int64_t>(index));
      EXPECT_EQ(KeyText(position->group_key_), KeyText(result.rows_[index].group_key_));
    }
    EXPECT_EQ(Store(project).ReadAlbumFileIds(0, std::nullopt, options, kActiveModel, 0, 8),
              RowIds(result));
    EXPECT_EQ(Store(project).ReadAlbumFileIds(0, std::nullopt, options, kActiveModel, 2, 5),
              (std::vector<sl_element_id_t>{result.rows_[2].photo_.file_id_,
                                            result.rows_[3].photo_.file_id_,
                                            result.rows_[4].photo_.file_id_}));
  }
}

TEST_F(AlbumQueryTest, DateGroupWithoutExplicitSortUsesFullTimestamp) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto id = [this](size_t index) { return ids_[index]; };
  const auto grouped =
      ReadAll(project, AlbumQueryOptions{.group_field_ = AlbumGroupField::kCaptureDay});
  EXPECT_EQ(RowIds(grouped),
            (std::vector<sl_element_id_t>{id(1), id(2), id(0), id(4), id(6), id(5), id(3), id(7)}));
  auto sorted = ids_;
  std::sort(sorted.begin(), sorted.end());
  EXPECT_EQ(RowIds(ReadAll(project, AlbumQueryOptions{})), sorted);
}

// A sort of the group's own field orders the groups in its direction; the photos of a group
// share one value, so they follow the file id. The unknown group stays last.
TEST_F(AlbumQueryTest, SameFieldGroupAndSortShareTheDirectionAndUseFileIdForTies) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto id   = [this](size_t index) { return ids_[index]; };
  const auto read = [this, &project](AlbumSortField sort, AlbumGroupField group,
                                     SortDirection direction) {
    return RowIds(ReadAll(
        project, AlbumQueryOptions{
                     .sort_field_ = sort, .sort_direction_ = direction, .group_field_ = group}));
  };
  using enum SortDirection;
  EXPECT_EQ(read(AlbumSortField::kCameraModel, AlbumGroupField::kCameraModel, kAscending),
            (std::vector<sl_element_id_t>{id(0), id(1), id(6), id(2), id(4), id(5), id(3), id(7)}));
  EXPECT_EQ(read(AlbumSortField::kCameraModel, AlbumGroupField::kCameraModel, kDescending),
            (std::vector<sl_element_id_t>{id(5), id(2), id(4), id(0), id(1), id(6), id(3), id(7)}));
  EXPECT_EQ(read(AlbumSortField::kRating, AlbumGroupField::kRating, kAscending),
            (std::vector<sl_element_id_t>{id(3), id(5), id(0), id(2), id(6), id(7), id(1), id(4)}));
  EXPECT_EQ(read(AlbumSortField::kRating, AlbumGroupField::kRating, kDescending),
            (std::vector<sl_element_id_t>{id(1), id(4), id(0), id(2), id(6), id(7), id(5), id(3)}));
  EXPECT_EQ(read(AlbumSortField::kLens, AlbumGroupField::kLens, kAscending),
            (std::vector<sl_element_id_t>{id(5), id(7), id(0), id(6), id(2), id(4), id(1), id(3)}));
  EXPECT_EQ(read(AlbumSortField::kLens, AlbumGroupField::kLens, kDescending),
            (std::vector<sl_element_id_t>{id(2), id(4), id(0), id(6), id(5), id(7), id(1), id(3)}));

  // A sort of another field keeps the group field's fixed order (cameras ascending) in both
  // directions.
  for (const auto direction : {kAscending, kDescending}) {
    const auto by_rating =
        ReadAll(project, AlbumQueryOptions{.sort_field_     = AlbumSortField::kRating,
                                           .sort_direction_ = direction,
                                           .group_field_    = AlbumGroupField::kCameraModel});
    std::vector<std::string> cameras;
    for (const auto& group : by_rating.groups_) {
      cameras.push_back(KeyText(group.key_));
    }
    EXPECT_EQ(cameras, (std::vector<std::string>{"Canon R5", "Nikon Z8", "Sony A7", "<unknown>"}));
  }
}

TEST_F(AlbumQueryTest, AlbumScopeAndEmptyScopeUseTheSameQuery) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  auto       sleeve = project.GetSleeveService();
  const auto album  = sleeve->CreateFolder(L"/", L"Picks");
  ASSERT_TRUE(album.second.success_);
  const auto album_id = album.first->element_id_;
  ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[4], album_id).success_);
  ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[1], album_id).success_);

  const auto result = ReadAll(project,
                              AlbumQueryOptions{.sort_field_     = AlbumSortField::kRating,
                                                .sort_direction_ = SortDirection::kDescending,
                                                .group_field_    = AlbumGroupField::kCameraModel},
                              std::nullopt, album_id);
  EXPECT_EQ(RowIds(result), (std::vector<sl_element_id_t>{ids_[1], ids_[4]}));
  EXPECT_EQ(result.unique_file_count_, 2);
  ASSERT_TRUE(result.statistics_.has_value());
  EXPECT_EQ(result.statistics_->total_photo_count_, 2);

  const auto empty_album = sleeve->CreateFolder(L"/", L"Empty");
  ASSERT_TRUE(empty_album.second.success_);
  const auto empty = ReadAll(project, AlbumQueryOptions{.group_field_ = AlbumGroupField::kLabels},
                             std::nullopt, empty_album.first->element_id_);
  EXPECT_EQ(empty.unique_file_count_, 0);
  EXPECT_EQ(empty.occurrence_count_, 0);
  EXPECT_TRUE(empty.groups_.empty());
  EXPECT_TRUE(empty.rows_.empty());
}

// Issue #733: one read gives the Collections tree the photo count of every folder; an empty
// folder has no entry. A leaf folder counts the total of its library view.
TEST_F(AlbumQueryTest, FolderImageCountsMatchEveryFolderScope) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  auto       sleeve = project.GetSleeveService();
  const auto trip   = sleeve->CreateFolder(L"/", L"Trip");
  const auto empty  = sleeve->CreateFolder(L"/", L"Empty");
  ASSERT_TRUE(trip.second.success_);
  ASSERT_TRUE(empty.second.success_);
  const auto day = sleeve->CreateFolder(L"/Trip", L"Day 1");
  ASSERT_TRUE(day.second.success_);
  const auto trip_id  = trip.first->element_id_;
  const auto empty_id = empty.first->element_id_;
  const auto day_id   = day.first->element_id_;
  for (const auto index : {0, 3, 5}) {
    ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[index], trip_id).success_);
  }
  // A photo in two folders counts once in each.
  ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[3], day_id).success_);

  auto&      store  = Store(project);
  const auto counts = store.ReadFolderImageCounts();
  EXPECT_EQ(counts.project_photo_count_, ids_.size());
  EXPECT_EQ(counts.project_photo_count_, store.CountFilesInFolder(0));
  ASSERT_TRUE(counts.folder_photo_counts_.contains(trip_id));
  ASSERT_TRUE(counts.folder_photo_counts_.contains(day_id));
  EXPECT_EQ(counts.folder_photo_counts_.at(trip_id), 3u);
  EXPECT_EQ(counts.folder_photo_counts_.at(day_id), 1u);
  EXPECT_FALSE(counts.folder_photo_counts_.contains(empty_id));
  EXPECT_EQ(store.CountFilesInFolder(empty_id), 0u);
  EXPECT_EQ(counts.folder_photo_counts_.at(day_id), store.CountFilesInFolder(day_id));

  // Removing a photo from a folder is seen by the next read.
  ASSERT_TRUE(sleeve->DeleteFileFromFolder(ids_[0], trip_id).success_);
  EXPECT_EQ(store.ReadFolderImageCounts().folder_photo_counts_.at(trip_id), 2u);
}

// Issue #1007: the count of a folder is the number of distinct photos in its subtree. A parent
// with photos only in its children counts them, and a photo linked into two children counts
// once.
TEST_F(AlbumQueryTest, FolderImageCountsCoverTheSubtree) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  auto       sleeve = project.GetSleeveService();
  const auto a      = sleeve->CreateFolder(L"/", L"A");
  ASSERT_TRUE(a.second.success_);
  const auto b = sleeve->CreateFolder(L"/A", L"B");
  const auto c = sleeve->CreateFolder(L"/A", L"C");
  ASSERT_TRUE(b.second.success_);
  ASSERT_TRUE(c.second.success_);
  const auto d = sleeve->CreateFolder(L"/A/C", L"D");
  ASSERT_TRUE(d.second.success_);
  const auto a_id = a.first->element_id_;
  const auto b_id = b.first->element_id_;
  const auto c_id = c.first->element_id_;
  const auto d_id = d.first->element_id_;
  for (const auto index : {0, 1, 2}) {
    ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[index], b_id).success_);
  }
  for (const auto index : {2, 3}) {
    ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[index], c_id).success_);
  }
  // A grandchild photo counts in C and in A; ids_[0] is in B already.
  for (const auto index : {0, 4}) {
    ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[index], d_id).success_);
  }

  auto&      store  = Store(project);
  const auto counts = store.ReadFolderImageCounts();
  EXPECT_EQ(counts.project_photo_count_, ids_.size());
  EXPECT_EQ(store.CountFilesInFolder(a_id), 0u);
  ASSERT_TRUE(counts.folder_photo_counts_.contains(a_id));
  EXPECT_EQ(counts.folder_photo_counts_.at(a_id), 5u);  // ids 0..4
  EXPECT_EQ(counts.folder_photo_counts_.at(b_id), 3u);
  EXPECT_EQ(counts.folder_photo_counts_.at(c_id), 4u);  // ids 0, 2, 3, 4
  EXPECT_EQ(counts.folder_photo_counts_.at(d_id), 2u);
  // The root row has its own count (#1076); the folder map has no entry for it.
  EXPECT_FALSE(counts.folder_photo_counts_.contains(0));
  EXPECT_EQ(counts.library_root_photo_count_, ids_.size());
}

namespace {

constexpr mount_id_t kCountMount = 7;

/// A mount tree `/Card` with the child folder `/Card/Day 1`, without a MountRoot row. The photos
/// of @p in_root and @p in_day get their home link there and the mount id, as a scan places
/// them. Returns the ids of the two folders.
auto AddMountTree(SleeveServiceImpl& sleeve, const std::vector<sl_element_id_t>& in_root,
                  const std::vector<sl_element_id_t>& in_day)
    -> std::pair<sl_element_id_t, sl_element_id_t> {
  auto [card, card_sync] = sleeve.CreateMountRootFolder(L"Card", kCountMount);
  EXPECT_TRUE(card_sync.success_) << card_sync.message_;
  const auto card_id  = card->element_id_;
  auto [day_id, sync] = sleeve.Write<sl_element_id_t>([&](FileSystem& fs) {
    auto day       = fs.CreateFolderIn(card_id, L"Day 1");
    day->mount_id_ = kCountMount;
    const auto place = [&fs](sl_element_id_t file_id, sl_element_id_t folder_id) {
      auto file       = fs.Get(file_id);
      file->mount_id_ = kCountMount;
      file->MarkModified();
      fs.LinkFileToFolder(file_id, folder_id);
    };
    for (const auto file_id : in_root) {
      place(file_id, card_id);
    }
    for (const auto file_id : in_day) {
      place(file_id, day->element_id_);
    }
    return day->element_id_;
  });
  EXPECT_TRUE(sync.success_) << sync.message_;
  return {card_id, day_id};
}

}  // namespace

// #1076: the library root row counts the photos that no other folder holds and the photos of
// the ordinary collections. A mounted photo counts only when an ordinary collection holds it.
// All Photos counts every photo.
TEST_F(AlbumQueryTest, LibraryRootCountLeavesOutTheMountTrees) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  ASSERT_GE(ids_.size(), 5u);
  auto       sleeve = project.GetSleeveService();
  const auto trip   = sleeve->CreateFolder(L"/", L"Trip");
  ASSERT_TRUE(trip.second.success_);
  const auto trip_id = trip.first->element_id_;
  // ids_[1] and ids_[2] are mounted in the root of the mount, ids_[3] in its child folder.
  const auto [card_id, day_id] = AddMountTree(*sleeve, {ids_[1], ids_[2]}, {ids_[3]});
  ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[0], trip_id).success_);
  // Add to: the mounted ids_[2] is also in the ordinary collection.
  ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[2], trip_id).success_);

  const auto counts = Store(project).ReadFolderImageCounts();
  EXPECT_EQ(counts.project_photo_count_, ids_.size());
  EXPECT_EQ(counts.library_root_photo_count_, ids_.size() - 2);  // without ids_[1], ids_[3]
  EXPECT_EQ(counts.folder_photo_counts_.at(trip_id), 2u);
  EXPECT_EQ(counts.folder_photo_counts_.at(card_id), 3u);
  EXPECT_EQ(counts.folder_photo_counts_.at(day_id), 1u);
}

// #1076: the library root scope lists only the photos that no folder other than the root holds:
// not the photos of a collection, and not the mounted photos. Every read of the album query
// takes the scope.
TEST_F(AlbumQueryTest, LibraryRootScopeListsOnlyThePhotosThatNoOtherFolderHolds) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  ASSERT_GE(ids_.size(), 5u);
  auto       sleeve = project.GetSleeveService();
  const auto trip   = sleeve->CreateFolder(L"/", L"Trip");
  ASSERT_TRUE(trip.second.success_);
  ASSERT_TRUE(sleeve->LinkFileToFolder(ids_[0], trip.first->element_id_).success_);
  (void)AddMountTree(*sleeve, {ids_[1]}, {ids_[2]});

  std::vector<sl_element_id_t> expected(ids_.begin() + 3, ids_.end());
  std::sort(expected.begin(), expected.end());
  const AlbumQueryOptions options{};
  auto root_ids = RowIds(ReadAll(project, options, std::nullopt, AlbumScope::LibraryRoot()));
  std::sort(root_ids.begin(), root_ids.end());
  EXPECT_EQ(root_ids, expected);

  // All Photos keeps every photo.
  EXPECT_EQ(ReadAll(project, options).unique_file_count_, static_cast<int64_t>(ids_.size()));

  auto& store = Store(project);
  EXPECT_FALSE(store
                   .ReadAlbumFilePosition(AlbumScope::LibraryRoot(), std::nullopt, options,
                                          kActiveModel, ids_[0], std::nullopt)
                   .has_value());
  EXPECT_TRUE(store
                  .ReadAlbumFilePosition(AlbumScope::LibraryRoot(), std::nullopt, options,
                                         kActiveModel, ids_[3], std::nullopt)
                  .has_value());
  auto file_ids = store.ReadAlbumFileIds(AlbumScope::LibraryRoot(), std::nullopt, options,
                                         kActiveModel, 0, 1000);
  std::sort(file_ids.begin(), file_ids.end());
  EXPECT_EQ(file_ids, expected);

  // A photo removed from its collection is in the root scope again.
  ASSERT_TRUE(sleeve->DeleteFileFromFolder(ids_[0], trip.first->element_id_).success_);
  EXPECT_TRUE(store
                  .ReadAlbumFilePosition(AlbumScope::LibraryRoot(), std::nullopt, options,
                                         kActiveModel, ids_[0], std::nullopt)
                  .has_value());
}

TEST_F(AlbumQueryTest, InvalidOptionsAndPageBoundsAreRejectedBeforeSql) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  auto&      store = Store(project);
  const auto read  = [&store](const AlbumQueryOptions& options, AlbumQueryRead page) {
    return store.ReadAlbumQuery(0, std::nullopt, options, kActiveModel, page);
  };
  const AlbumQueryRead page{.offset_ = 0, .limit_ = 10};
  EXPECT_THROW(read(AlbumQueryOptions{.sort_field_ = static_cast<AlbumSortField>(99)}, page),
               std::invalid_argument);
  EXPECT_THROW(read(AlbumQueryOptions{.sort_direction_ = static_cast<SortDirection>(7)}, page),
               std::invalid_argument);
  EXPECT_THROW(read(AlbumQueryOptions{.group_field_ = static_cast<AlbumGroupField>(42)}, page),
               std::invalid_argument);
  EXPECT_THROW(read(AlbumQueryOptions{.group_field_ = AlbumGroupField::kImportDay}, page),
               std::invalid_argument);
  EXPECT_THROW(read(AlbumQueryOptions{.group_field_ = AlbumGroupField::kEditDay}, page),
               std::invalid_argument);
  EXPECT_THROW(read(AlbumQueryOptions{}, AlbumQueryRead{.offset_ = 0, .limit_ = 1001}),
               std::invalid_argument);
  EXPECT_THROW(read(AlbumQueryOptions{}, AlbumQueryRead{.offset_ = -1, .limit_ = 10}),
               std::invalid_argument);
  EXPECT_THROW(store.ReadAlbumFileIds(0, std::nullopt, AlbumQueryOptions{}, kActiveModel, 5, 2),
               std::invalid_argument);
}

TEST_F(AlbumQueryTest, AlbumQueryFailureReportsDuckDbError) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  auto&                      store = Store(project);
  // A predicate on a missing column fails when DuckDB prepares the match set statement.
  const duckorm::SqlFragment broken{"no_such_column = 1", {}};
  EXPECT_THROW(store.ReadAlbumQuery(0, broken, AlbumQueryOptions{}, kActiveModel,
                                    AlbumQueryRead{.offset_ = 0, .limit_ = 10}),
               std::runtime_error);
  // An unknown zone fails when DuckDB executes the import-day conversion.
  EXPECT_THROW(store.ReadAlbumQuery(0, std::nullopt,
                                    AlbumQueryOptions{.group_field_ = AlbumGroupField::kImportDay,
                                                      .local_day_time_zone_ = "Not/AZone"},
                                    kActiveModel, AlbumQueryRead{.offset_ = 0, .limit_ = 10}),
               std::runtime_error);
  EXPECT_THROW(store.ReadAlbumFilePosition(0, broken, AlbumQueryOptions{}, kActiveModel, ids_[0],
                                           std::nullopt),
               std::runtime_error);
  EXPECT_THROW(store.ListFilteredFileIds(0, broken), std::runtime_error);
  EXPECT_THROW(store.CountFilesInFolder(0, broken), std::runtime_error);
  // A read that fails after the match set exists: the label group reads SemanticImageLabel,
  // which the match set statement does not. The unwind runs ~MatchSetTable (its DROP fails in
  // the aborted transaction, without a throw) and the ROLLBACK removes the match set.
  RunStatement(project, "DROP INDEX idx_semantic_label_model_label; DROP TABLE SemanticImageLabel");
  try {
    (void)store.ReadAlbumQuery(0, std::nullopt,
                               AlbumQueryOptions{.group_field_ = AlbumGroupField::kLabels},
                               kActiveModel, AlbumQueryRead{.offset_ = 0, .limit_ = 10});
    ADD_FAILURE() << "the label group read succeeded without SemanticImageLabel";
  } catch (const std::runtime_error& error) {
    EXPECT_NE(std::string(error.what()).find("SemanticImageLabel"), std::string::npos)
        << error.what();
  }

  // The failed reads released the database lock and the match set: another thread reads. It
  // names no model, because the page rows read the labels of the read's model (#1580).
  auto other_thread = std::async(std::launch::async, [&store] {
    return store.ReadAlbumQuery(0, std::nullopt, AlbumQueryOptions{}, std::string{},
                                AlbumQueryRead{.offset_ = 0, .limit_ = 10, .read_groups_ = true});
  });
  ASSERT_EQ(other_thread.wait_for(std::chrono::seconds(30)), std::future_status::ready);
  EXPECT_EQ(other_thread.get().unique_file_count_, 8);
}

/// Set the process time zone for the C library (mktime, localtime) and restore it at exit.
class ScopedProcessTimeZone {
 public:
  explicit ScopedProcessTimeZone(const char* zone) {
    if (const char* previous = std::getenv("TZ")) {
      previous_ = previous;
    }
    Set(zone);
  }
  ~ScopedProcessTimeZone() { Set(previous_.has_value() ? previous_->c_str() : ""); }

 private:
  static void Set(const char* zone) {
#ifdef _WIN32
    _putenv_s("TZ", zone);
    _tzset();
#else
    if (zone[0] == '\0') {
      unsetenv("TZ");
    } else {
      setenv("TZ", zone, 1);
    }
    tzset();
#endif
  }
  std::optional<std::string> previous_;
};

TEST_F(AlbumQueryTest, ElementTimesRoundTripAsUtcAcrossLocalTimeZones) {
  const auto added = Utc(2026, 9, 1, 10, 30, 15);
  for (const char* zone : {"JST-9", "EST5EDT", "UTC0"}) {
    RemoveProjectFiles();
    ScopedProcessTimeZone   process_zone(zone);
    ProjectService          project(db_path_, meta_path_);
    SyntheticLibraryBuilder builder(project);
    const auto              ids = builder.AddFiles({SyntheticImageSpec{.file_name_   = L"x.ARW",
                                                                       .image_path_  = L"D:/x.ARW",
                                                                       .is_raw_file_ = false,
                                                                       .added_time_  = added}});
    ASSERT_EQ(ids.size(), 1u);
    auto& store = Store(project);
    // The column holds the UTC wall time.
    EXPECT_EQ(QueryText(project, "SELECT CAST(added_time AS VARCHAR) FROM Element WHERE id = " +
                                     std::to_string(ids[0])),
              "2026-09-01 10:30:15")
        << zone;
    // A mapper read and a mapper update keep the same instant.
    auto element = store.GetElementById(ids[0]);
    EXPECT_EQ(element->added_time_, added) << zone;
    {
      auto guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
      auto lock  = guard.Lock();
      ElementMapper(guard.conn_).Update(element, element->element_id_);
    }
    EXPECT_EQ(store.GetElementById(ids[0])->added_time_, added) << zone;
    EXPECT_EQ(QueryText(project, "SELECT CAST(added_time AS VARCHAR) FROM Element WHERE id = " +
                                     std::to_string(ids[0])),
              "2026-09-01 10:30:15")
        << zone;
  }
}

TEST_F(AlbumQueryTest, LinkingFileToAlbumKeepsImportTime) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  auto       sleeve = project.GetSleeveService();
  const auto album  = sleeve->CreateFolder(L"/", L"Trip");
  ASSERT_TRUE(album.second.success_);
  const auto album_id = album.first->element_id_;
  const auto file_id  = ids_[2];
  const auto expected = *photos_[2].spec_.added_time_;

  ASSERT_TRUE(sleeve->LinkFileToFolder(file_id, album_id).success_);
  const auto in_album = ReadAll(project, AlbumQueryOptions{}, std::nullopt, album_id);
  ASSERT_EQ(in_album.rows_.size(), 1u);
  EXPECT_EQ(in_album.rows_[0].photo_.added_time_, expected);

  ASSERT_TRUE(sleeve->DeleteFileFromFolder(file_id, album_id).success_);
  EXPECT_TRUE(ReadAll(project, AlbumQueryOptions{}, std::nullopt, album_id).rows_.empty());
  EXPECT_EQ(Store(project).GetElementById(file_id)->added_time_, expected);
  const auto root = ReadAll(project, AlbumQueryOptions{});
  for (const auto& row : root.rows_) {
    EXPECT_EQ(row.photo_.added_time_, *Photo(row.photo_.file_id_).spec_.added_time_);
  }
}

TEST_F(AlbumQueryTest, ImportTimePersistsThroughImportAndProjectReopen) {
  const auto raw_fixture = std::filesystem::path(std::string(TEST_IMG_PATH)) / "ci_rawfiles" /
                           "Tag @ryanbreitkreutz - Free files from @signatureeditscoDSC00830.ARW";
  if (!std::filesystem::exists(raw_fixture)) {
    GTEST_SKIP() << "RAW fixture is not available: " << raw_fixture.string();
  }
  const auto raw_copy = scratch_dir_ / "imported.ARW";
  std::filesystem::copy_file(raw_fixture, raw_copy);
  // A file that import rejects by content: the failed file must not appear in the result.
  const auto rejected = scratch_dir_ / "rejected.dat";
  test_support::WriteUnknownBinary(rejected);

  const auto before = std::chrono::system_clock::to_time_t(
      std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
  std::optional<int64_t> imported_time;
  {
    TimeProvider::Refresh();
    ProjectService    project(db_path_, meta_path_);
    ImportServiceImpl import_service(project.GetSleeveService(), project.GetImagePoolService(),
                                     std::make_shared<PipelineMgmtService>(project.GetStorage()));
    auto              job = std::make_shared<ImportJob>();
    std::promise<ImportResult> finished;
    auto                       finished_future = finished.get_future();
    job->on_finished_ = [&finished](const ImportResult& result) { finished.set_value(result); };
    job               = import_service.ImportToFolder({raw_copy, rejected}, L"", {}, job);
    const auto result = finished_future.get();
    import_service.SyncImports(job->import_log_->Snapshot(), L"");
    EXPECT_EQ(result.imported_, 1u);
    EXPECT_EQ(result.failed_, 1u);

    const auto query =
        ReadAll(project, AlbumQueryOptions{.sort_field_ = AlbumSortField::kImportTime});
    ASSERT_EQ(query.rows_.size(), 1u);
    EXPECT_EQ(query.rows_[0].photo_.file_name_, "imported.ARW");
    imported_time = query.rows_[0].photo_.added_time_;
    ASSERT_TRUE(imported_time.has_value());
    project.SaveProject(meta_path_);
  }
  const auto after = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  EXPECT_GE(*imported_time, static_cast<int64_t>(before) - 1);
  EXPECT_LE(*imported_time, static_cast<int64_t>(after) + 1);

  ProjectService reopened(db_path_, meta_path_, ProjectOpenMode::kLoadExisting);
  const auto     query = ReadAll(reopened, AlbumQueryOptions{});
  ASSERT_EQ(query.rows_.size(), 1u);
  EXPECT_EQ(query.rows_[0].photo_.added_time_, imported_time);
  EXPECT_EQ(static_cast<int64_t>(
                Store(reopened).GetElementById(query.rows_[0].photo_.file_id_)->added_time_),
            *imported_time);
}

TEST_F(AlbumQueryTest, LinkedDuckDbConvertsIanaTimeZonesWithoutTheSessionSetting) {
  ProjectService project(db_path_, meta_path_);
  std::cout << "Linked DuckDB: " << QueryText(project, "SELECT version()") << "\n";
  // The session TimeZone does not change the conversion of the import-day expression.
  RunStatement(project, "SET TimeZone = 'Asia/Tokyo'");
  EXPECT_EQ(QueryText(project,
                      "SELECT CAST(CAST(timezone('America/New_York', timezone('UTC', "
                      "TIMESTAMP '2026-03-08 05:00:00')) AS DATE) AS VARCHAR)"),
            "2026-03-08");
  EXPECT_EQ(QueryText(project,
                      "SELECT CAST(timezone('UTC', timezone('America/New_York', "
                      "TIMESTAMP '2026-03-09 00:00:00')) AS VARCHAR)"),
            "2026-03-09 04:00:00");
}

/// Epoch nanoseconds of a UTC wall time, the unit of EditCommit.created_at_ns.
auto UtcNs(int year, unsigned month, unsigned day, int hour = 0, int minute = 0) -> uint64_t {
  return static_cast<uint64_t>(Utc(year, month, day, hour, minute)) * 1'000'000'000ULL;
}

/// Edit history rows of one file as import writes them (root, an empty Version head, and the
/// edit state), plus one commit per entry of @p commit_times_ns. @p head_index selects the
/// commit at the Version head; std::nullopt keeps the head at the root (every edit undone).
void WriteEditHistory(ProjectService& project, sl_element_id_t file_id,
                      const std::vector<uint64_t>& commit_times_ns,
                      std::optional<size_t>        head_index) {
  const auto  id     = std::to_string(file_id);
  std::string parent = "NULL";
  for (size_t index = 0; index < commit_times_ns.size(); ++index) {
    const auto hash = "'commit-" + id + "-" + std::to_string(index) + "'";
    RunStatement(project, "INSERT INTO EditCommit VALUES (" + hash + ", 'root-" + id + "', " +
                              parent + ", NULL, " + std::to_string(commit_times_ns[index]) +
                              ", 0, '{}')");
    parent = hash;
  }
  const auto head =
      head_index.has_value() ? "commit-" + id + "-" + std::to_string(*head_index) : std::string{};
  RunStatement(project, "INSERT INTO VersionRef VALUES ('version-" + id + "', " + id +
                            ", 'Default', '" + head + "', 0, 0)");
  RunStatement(project, "INSERT INTO ImageEditState VALUES (" + id + ", 'root-" + id +
                            "', 'version-" + id + "', NULL, '', NULL, 1)");
}

/// Fixture edits: a and c on 2026-09-03 (UTC), e on 2026-09-01; d has only the import rows;
/// f has a commit but its head is back at the root; b, g, and h have no edit history rows.
void WriteFixtureEdits(ProjectService& project, const std::vector<sl_element_id_t>& ids) {
  WriteEditHistory(project, ids[0], {UtcNs(2026, 9, 2, 9), UtcNs(2026, 9, 3, 10)}, 1);
  WriteEditHistory(project, ids[2], {UtcNs(2026, 9, 3, 8)}, 0);
  WriteEditHistory(project, ids[4], {UtcNs(2026, 9, 1, 12), UtcNs(2026, 9, 4, 12)}, 0);
  WriteEditHistory(project, ids[3], {}, std::nullopt);
  WriteEditHistory(project, ids[5], {UtcNs(2026, 9, 5, 12)}, std::nullopt);
}

TEST_F(AlbumQueryTest, EditDayGroupsUseTheActiveHeadAndPutUneditedPhotosLast) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  WriteFixtureEdits(project, ids_);

  const auto result = ReadAll(project, AlbumQueryOptions{.group_field_ = AlbumGroupField::kEditDay,
                                                         .local_day_time_zone_ = "UTC"});
  std::vector<std::pair<std::string, int64_t>> groups;
  for (const auto& group : result.groups_) {
    groups.emplace_back(KeyText(group.key_), group.photo_count_);
  }
  // e's head is its first commit (2026-09-01); its later commit is not the head. f's commit was
  // undone, so f is unedited.
  const std::vector<std::pair<std::string, int64_t>> expected_groups{
      {"2026-09-03", 2}, {"2026-09-01", 1}, {"<unknown>", 5}};
  EXPECT_EQ(groups, expected_groups);
  // Inside a day the edit time orders newest first; unedited photos follow file id order.
  EXPECT_EQ(RowIds(result), (std::vector<sl_element_id_t>{ids_[0], ids_[2], ids_[4], ids_[1],
                                                          ids_[3], ids_[5], ids_[6], ids_[7]}));
  EXPECT_EQ(KeyText(result.rows_[0].group_key_), "2026-09-03");
  EXPECT_EQ(KeyText(result.rows_[3].group_key_), "<unknown>");
}

TEST_F(AlbumQueryTest, EditDayUsesTheLocalTimeZone) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  // 02:00 UTC on 2026-09-03 is 22:00 on 2026-09-02 in New York (EDT).
  WriteEditHistory(project, ids_[0], {UtcNs(2026, 9, 3, 2)}, 0);

  const auto utc = ReadAll(project, AlbumQueryOptions{.group_field_ = AlbumGroupField::kEditDay,
                                                      .local_day_time_zone_ = "UTC"});
  const auto new_york =
      ReadAll(project, AlbumQueryOptions{.group_field_         = AlbumGroupField::kEditDay,
                                         .local_day_time_zone_ = kNewYork});
  ASSERT_FALSE(utc.groups_.empty());
  ASSERT_FALSE(new_york.groups_.empty());
  EXPECT_EQ(KeyText(utc.groups_.front().key_), "2026-09-03");
  EXPECT_EQ(KeyText(new_york.groups_.front().key_), "2026-09-02");
}

TEST_F(AlbumQueryTest, EditTimeSortPutsUneditedPhotosLastInBothDirections) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  WriteFixtureEdits(project, ids_);
  const std::vector<sl_element_id_t> unedited{ids_[1], ids_[3], ids_[5], ids_[6], ids_[7]};

  const AlbumQueryOptions            newest{.sort_field_     = AlbumSortField::kEditTime,
                                            .sort_direction_ = SortDirection::kDescending};
  auto expected = std::vector<sl_element_id_t>{ids_[0], ids_[2], ids_[4]};
  expected.insert(expected.end(), unedited.begin(), unedited.end());
  EXPECT_EQ(RowIds(ReadAll(project, newest)), expected);
  EXPECT_EQ(ReadInPages(project, newest, 3), expected);

  const AlbumQueryOptions oldest{.sort_field_     = AlbumSortField::kEditTime,
                                 .sort_direction_ = SortDirection::kAscending};
  expected = std::vector<sl_element_id_t>{ids_[4], ids_[2], ids_[0]};
  expected.insert(expected.end(), unedited.begin(), unedited.end());
  EXPECT_EQ(RowIds(ReadAll(project, oldest)), expected);

  // The position and id reads use the same order.
  auto&      store = Store(project);
  const auto position =
      store.ReadAlbumFilePosition(0, std::nullopt, newest, kActiveModel, ids_[4], std::nullopt);
  ASSERT_TRUE(position.has_value());
  EXPECT_EQ(position->occurrence_index_, 2);
  EXPECT_EQ(store.ReadAlbumFileIds(0, std::nullopt, newest, kActiveModel, 0, 3),
            (std::vector<sl_element_id_t>{ids_[0], ids_[2], ids_[4]}));
}

TEST_F(AlbumQueryTest, EditDayGroupsCombineWithTheLabelSort) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  WriteFixtureEdits(project, ids_);
  // a and c share an edit day; the label sort puts c ("landscape") before a ("portrait").
  RunStatement(project,
               "INSERT INTO SemanticImageLabel (file_id, model_key, label, score, confident) "
               "VALUES (" +
                   std::to_string(ids_[0]) + ", 'model-active', 'portrait', 0.9, TRUE), (" +
                   std::to_string(ids_[2]) + ", 'model-active', 'landscape', 0.9, TRUE)");

  // Both relations (labels, then edit state) and their binds (model key, then time zone) are
  // in one WITH list.
  const auto result = ReadAll(project, AlbumQueryOptions{.sort_field_  = AlbumSortField::kLabels,
                                                         .group_field_ = AlbumGroupField::kEditDay,
                                                         .local_day_time_zone_ = "UTC"});
  const auto ids    = RowIds(result);
  ASSERT_EQ(ids.size(), 8u);
  EXPECT_EQ(ids[0], ids_[2]);
  EXPECT_EQ(ids[1], ids_[0]);
  EXPECT_EQ(ids[2], ids_[4]);
}

TEST_F(AlbumQueryTest, LastEditedFileAndEditedCountUseTheActiveHead) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  auto& store = Store(project);
  EXPECT_FALSE(store.ReadLastEditedFile().has_value());
  EXPECT_EQ(store.ReadProjectOverview().edited_photo_count_, 0u);

  WriteFixtureEdits(project, ids_);
  // f's undone commit (2026-09-05) and e's commit after its head (2026-09-04) are newer than
  // a's head (2026-09-03 10:00), but neither is an active head.
  const auto last = store.ReadLastEditedFile();
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->file_id_, ids_[0]);
  const auto rows = store.ListSearchResultRows(std::vector<sl_element_id_t>{ids_[0]});
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(last->image_id_, rows.front().image_id_);
  EXPECT_EQ(store.ReadProjectOverview().edited_photo_count_, 3u);
}

// Issue #589: every page row carries the edit state of its photo (head commit time and name of
// the active Version) in every presentation, not only when the edit-time sort or the edit-day
// group reads the relation. A photo undone to the image root and a photo whose active Version
// is at the root are unedited; a Version switch reads the head of the new active Version.
TEST_F(AlbumQueryTest, PageRowsCarryTheActiveHeadEditStateInEveryPresentation) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  WriteFixtureEdits(project, ids_);
  // c switches to a second Version whose head is a newer commit.
  const auto c = std::to_string(ids_[2]);
  RunStatement(project, "INSERT INTO EditCommit VALUES ('commit-" + c + "-warm', 'root-" + c +
                            "', NULL, NULL, " + std::to_string(UtcNs(2026, 9, 6, 12)) +
                            ", 0, '{}')");
  RunStatement(project, "INSERT INTO VersionRef VALUES ('warm-" + c + "', " + c +
                            ", 'Warm', "
                            "'commit-" +
                            c + "-warm', 0, 0)");
  RunStatement(project, "UPDATE ImageEditState SET active_version_id = 'warm-" + c +
                            "' WHERE element_id = " + c);
  // a switches to a second Version at the image root.
  const auto a = std::to_string(ids_[0]);
  RunStatement(project,
               "INSERT INTO VersionRef VALUES ('plain-" + a + "', " + a + ", 'Plain', '', 0, 0)");
  RunStatement(project, "UPDATE ImageEditState SET active_version_id = 'plain-" + a +
                            "' WHERE element_id = " + a);

  struct ExpectedEditState {
    std::optional<int64_t> edited_at_ns_;
    std::string            version_name_;
  };
  // e keeps its first commit as head; d has no commit; f was undone to the root; b, g, and h
  // have no edit history rows.
  std::map<sl_element_id_t, ExpectedEditState> expected;
  for (const auto id : ids_) {
    expected[id] = {};
  }
  expected[ids_[2]] = {static_cast<int64_t>(UtcNs(2026, 9, 6, 12)), "Warm"};
  expected[ids_[4]] = {static_cast<int64_t>(UtcNs(2026, 9, 1, 12)), "Default"};

  const std::vector<AlbumQueryOptions> presentations{
      AlbumQueryOptions{},
      AlbumQueryOptions{.group_field_ = AlbumGroupField::kCameraModel},
      AlbumQueryOptions{.sort_field_     = AlbumSortField::kEditTime,
                        .sort_direction_ = SortDirection::kDescending},
      AlbumQueryOptions{.group_field_ = AlbumGroupField::kEditDay, .local_day_time_zone_ = "UTC"},
      AlbumQueryOptions{.group_field_ = AlbumGroupField::kLabels},
  };
  for (const auto& options : presentations) {
    const auto result = ReadAll(project, options);
    ASSERT_EQ(result.rows_.size(), ids_.size());
    for (const auto& row : result.rows_) {
      const auto& want = expected.at(row.photo_.file_id_);
      EXPECT_EQ(row.edited_at_ns_, want.edited_at_ns_)
          << Photo(row.photo_.file_id_).capture_at_ << " group "
          << static_cast<int>(options.group_field_);
      EXPECT_EQ(row.edit_version_name_, want.version_name_);
    }
  }

  // A later page reads the same values.
  const auto page =
      Store(project).ReadAlbumQuery(0, std::nullopt, AlbumQueryOptions{}, kActiveModel,
                                    AlbumQueryRead{.offset_ = 2, .limit_ = 3});
  ASSERT_EQ(page.rows_.size(), 3u);
  for (const auto& row : page.rows_) {
    EXPECT_EQ(row.edited_at_ns_, expected.at(row.photo_.file_id_).edited_at_ns_);
  }
}

/// Run @p setup, then @p sql on the same connection, and return column @p column of every row
/// joined by newlines (EXPLAIN output).
auto QueryColumnText(ProjectService& project, const std::string& setup, const std::string& sql,
                     idx_t column) -> std::string {
  auto          guard = StorageTestAccess::GetDatabase(*project.GetStorage()).GetConnectionGuard();
  auto          lock  = guard.Lock();
  duckdb_result result;
  if (duckdb_query(guard.conn_, setup.c_str(), &result) != DuckDBSuccess) {
    ADD_FAILURE() << setup << ": " << duckdb_result_error(&result);
    duckdb_destroy_result(&result);
    return {};
  }
  duckdb_destroy_result(&result);
  if (duckdb_query(guard.conn_, sql.c_str(), &result) != DuckDBSuccess) {
    ADD_FAILURE() << sql << ": " << duckdb_result_error(&result);
    duckdb_destroy_result(&result);
    return {};
  }
  std::string text;
  for (idx_t row = 0; row < duckdb_row_count(&result); ++row) {
    char* value = duckdb_value_varchar(&result, column, row);
    text += value;
    text += "\n";
    duckdb_free(value);
  }
  duckdb_destroy_result(&result);
  return text;
}

auto Percentile(std::vector<double> values, double fraction) -> double {
  std::sort(values.begin(), values.end());
  const auto index = static_cast<size_t>(fraction * static_cast<double>(values.size() - 1) + 0.5);
  return values[std::min(index, values.size() - 1)];
}

// Opt-in measurement (ALCEDO_ALBUM_QUERY_PROFILE=<file count>, 1 means 10,000): a library with
// repeated timestamps, unknown fields, one large and many small camera groups, and one active
// model label per file. Records the warm read timings and the physical plan of the deep page,
// and checks that every page stays bounded and that the stream holds every file once.
TEST_F(AlbumQueryTest, UnstackedLibraryReadsStayWithinTheMeasuredQueryCostTarget) {
  const char* profile = std::getenv("ALCEDO_ALBUM_QUERY_PROFILE");
  if (profile == nullptr) {
    GTEST_SKIP() << "Set ALCEDO_ALBUM_QUERY_PROFILE=<file count> to record album query timings";
  }
  const int                       requested = std::atoi(profile);
  const int                       kFiles    = requested >= 1000 ? requested : 10000;
  std::vector<SyntheticImageSpec> specs;
  specs.reserve(static_cast<size_t>(kFiles));
  for (int index = 0; index < kFiles; ++index) {
    const bool        large_group = index % 2 == 0;
    const std::string camera =
        large_group ? "Canon R5" : (index % 7 == 0 ? "" : "Model " + std::to_string(index % 400));
    char capture[32];
    std::snprintf(capture, sizeof(capture), "2026-%02d-%02d %02d:00:00", 1 + index % 12,
                  1 + index % 28, index % 24);
    specs.push_back(
        SyntheticImageSpec{.file_name_  = L"p" + std::to_wstring(index) + L".ARW",
                           .image_path_ = L"D:/scale/p" + std::to_wstring(index) + L".ARW",
                           .model_      = camera,
                           .lens_      = index % 5 == 0 ? "" : "Lens " + std::to_string(index % 30),
                           .date_time_ = index % 11 == 0 ? "" : capture,
                           .rating_    = index % 6,
                           .is_raw_file_ = false,
                           .added_time_  = Utc(2026, 9, 1 + index % 20, index % 3)});
  }
  ProjectService          project(db_path_, meta_path_);
  SyntheticLibraryBuilder builder(project);
  ASSERT_EQ(builder.AddFiles(specs).size(), static_cast<size_t>(kFiles));
  // One label of the active model per file (the SemanticImageLabel key allows one), taken from
  // twelve canonical taxonomy keys; every 9th file has none.
  RunStatement(project,
               "INSERT INTO SemanticImageLabel (file_id, model_key, label, score, confident) "
               "SELECT e.id, 'model-active', (['portrait', 'landscape', 'street', 'sports', "
               "'wedding', 'forest', 'mountain', 'interior', 'family', 'event', 'concert', "
               "'desert'])[1 + e.id % 12], 0.9, TRUE FROM Element e "
               "WHERE e.type = 0 AND e.id % 9 <> 0");
  // Edit history rows for every file as import writes them; two of three files have a head
  // commit (ten minutes apart), and every fifth file also has a commit that is not the head.
  RunStatement(project,
               "INSERT INTO EditCommit SELECT 'commit-' || e.id, 'root-' || e.id, NULL, NULL, "
               "1756000000000000000 + e.id * 600000000000, 0, '{}' FROM Element e "
               "WHERE e.type = 0 AND e.id % 3 <> 0");
  RunStatement(project,
               "INSERT INTO EditCommit SELECT 'undone-' || e.id, 'root-' || e.id, NULL, NULL, "
               "1800000000000000000 + e.id, 0, '{}' FROM Element e "
               "WHERE e.type = 0 AND e.id % 5 = 0");
  RunStatement(project,
               "INSERT INTO VersionRef SELECT 'version-' || e.id, e.id, 'Default', "
               "CASE WHEN e.id % 3 <> 0 THEN 'commit-' || e.id ELSE '' END, 0, 0 "
               "FROM Element e WHERE e.type = 0");
  RunStatement(project,
               "INSERT INTO ImageEditState SELECT e.id, 'root-' || e.id, 'version-' || e.id, "
               "NULL, '', NULL, 1 FROM Element e WHERE e.type = 0");
  auto&      store   = Store(project);

  const auto time_ms = [](const std::function<void()>& run) {
    const auto start = std::chrono::steady_clock::now();
    run();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
        .count();
  };
  const AlbumQueryOptions scalar{.sort_field_     = AlbumSortField::kRating,
                                 .sort_direction_ = SortDirection::kDescending,
                                 .group_field_    = AlbumGroupField::kCameraModel};
  const AlbumQueryOptions labels{.sort_field_     = AlbumSortField::kCaptureTime,
                                 .sort_direction_ = SortDirection::kDescending,
                                 .group_field_    = AlbumGroupField::kLabels};
  const AlbumQueryOptions edits{.sort_field_          = AlbumSortField::kEditTime,
                                .sort_direction_      = SortDirection::kDescending,
                                .group_field_         = AlbumGroupField::kEditDay,
                                .local_day_time_zone_ = "UTC"};
  const AlbumQueryRead    initial_read{
         .offset_ = 0, .limit_ = 1000, .read_groups_ = true, .read_statistics_ = true};
  std::map<std::string, std::vector<double>> samples;
  AlbumQueryResult                           first;
  AlbumQueryResult                           first_labels;
  for (int run = 0; run < 11; ++run) {
    const bool warm   = run > 0;  // the first run is the cold read
    const auto record = [&](const std::string& name, double value) {
      if (warm) {
        samples[name].push_back(value);
      } else {
        std::cout << "cold " << name << " ms: " << value << "\n";
      }
    };
    for (const auto& [name, options] :
         {std::pair{"scalar", scalar}, std::pair{"label", labels}, std::pair{"edit-day", edits}}) {
      record(std::string("display ") + name + " initial", time_ms([&] {
               auto read         = initial_read;
               read.mode         = AlbumReadMode::kDisplay;
               const auto result = store.ReadAlbumQuery(0, {}, options, kActiveModel, read);
               EXPECT_EQ(result.display_count, kFiles);
               EXPECT_EQ(result.display_rows.size(), 1000);
               EXPECT_TRUE(result.rows_.empty());
             }));
      record(
          std::string("display ") + name + " deep", time_ms([&] {
            const auto result = store.ReadAlbumQuery(
                0, {}, options, kActiveModel,
                {.limit_ = 1000, .mode = AlbumReadMode::kDisplay, .display_offset = kFiles - 1000});
            EXPECT_EQ(result.display_rows.size(), 1000);
          }));
    }
    record("scalar initial (groups+stats+page)", time_ms([&] {
             first = store.ReadAlbumQuery(0, std::nullopt, scalar, kActiveModel, initial_read);
           }));
    for (const auto& [name, offset] : {std::pair{"scalar shallow page", int64_t{1000}},
                                       std::pair{"scalar middle page", int64_t{kFiles / 2}},
                                       std::pair{"scalar deep page", int64_t{kFiles - 1000}}}) {
      record(name, time_ms([&] {
               EXPECT_EQ(store
                             .ReadAlbumQuery(0, std::nullopt, scalar, kActiveModel,
                                             AlbumQueryRead{.offset_ = offset, .limit_ = 1000})
                             .rows_.size(),
                         1000u);
             }));
    }
    record(
        "scalar focus position", time_ms([&] {
          EXPECT_TRUE(store
                          .ReadAlbumFilePosition(0, std::nullopt, scalar, kActiveModel,
                                                 first.rows_.back().photo_.file_id_, std::nullopt)
                          .has_value());
        }));
    record("label initial (groups+stats+page)", time_ms([&] {
             first_labels =
                 store.ReadAlbumQuery(0, std::nullopt, labels, kActiveModel, initial_read);
           }));
    record(
        "edit-day initial (groups+stats+page)", time_ms([&] {
          EXPECT_EQ(
              store.ReadAlbumQuery(0, std::nullopt, edits, kActiveModel, initial_read).rows_.size(),
              1000u);
        }));
    record("edit-day deep page", time_ms([&] {
             EXPECT_EQ(store
                           .ReadAlbumQuery(0, std::nullopt, edits, kActiveModel,
                                           AlbumQueryRead{.offset_ = kFiles - 1000, .limit_ = 1000})
                           .rows_.size(),
                       1000u);
           }));
    record(
        "edit-day focus position", time_ms([&] {
          EXPECT_TRUE(store
                          .ReadAlbumFilePosition(0, std::nullopt, edits, kActiveModel,
                                                 first.rows_.back().photo_.file_id_, std::nullopt)
                          .has_value());
        }));
    record("last edited file", time_ms([&] { EXPECT_TRUE(store.ReadLastEditedFile()); }));
    record("project overview", time_ms([&] { (void)store.ReadProjectOverview(); }));
    record("label deep page", time_ms([&] {
             EXPECT_EQ(store
                           .ReadAlbumQuery(0, std::nullopt, labels, kActiveModel,
                                           AlbumQueryRead{.offset_ = kFiles - 1000, .limit_ = 1000})
                           .rows_.size(),
                       1000u);
           }));
  }
  EXPECT_EQ(first.unique_file_count_, kFiles);
  EXPECT_EQ(first.rows_.size(), 1000u);
  int64_t counted = 0;
  for (const auto& group : first.groups_) {
    counted += group.photo_count_;
  }
  EXPECT_EQ(counted, kFiles);
  EXPECT_EQ(first_labels.occurrence_count_, kFiles);
  const auto all_ids = store.ReadAlbumFileIds(0, std::nullopt, scalar, kActiveModel, 0, kFiles);
  EXPECT_EQ(std::set<sl_element_id_t>(all_ids.begin(), all_ids.end()).size(),
            static_cast<size_t>(kFiles));

  std::cout << "files: " << kFiles << ", camera groups: " << first.groups_.size()
            << ", label groups: " << first_labels.groups_.size() << "\n";
  for (const auto& [name, values] : samples) {
    std::cout << name << " ms p50 " << Percentile(values, 0.5) << " p95 "
              << Percentile(values, 0.95) << "\n";
  }
  for (const auto& [display, photo] :
       {std::pair{"display scalar initial", "scalar initial (groups+stats+page)"},
        std::pair{"display scalar deep", "scalar deep page"},
        std::pair{"display label initial", "label initial (groups+stats+page)"},
        std::pair{"display label deep", "label deep page"},
        std::pair{"display edit-day initial", "edit-day initial (groups+stats+page)"},
        std::pair{"display edit-day deep", "edit-day deep page"}}) {
    EXPECT_LE(Percentile(samples[display], 0.5), Percentile(samples[photo], 0.5) * 1.25)
        << display << " exceeds the same-fixture photo read median by more than 25%";
  }
  // The physical plan of the deep page statement on the same match set columns.
  std::cout << QueryColumnText(project,
                               "CREATE TEMP TABLE SearchMatchSet AS SELECT e.id AS file_id, "
                               "fi.image_id, i.file_name, i.camera_model, i.lens, i.capture_date, "
                               "i.capture_at, i.rating, e.added_time, CAST(NULL AS DATE) AS "
                               "import_day FROM Element e JOIN FileImage fi ON fi.file_id = e.id "
                               "JOIN Image i ON i.id = fi.image_id WHERE e.type = 0",
                               "EXPLAIN ANALYZE SELECT s.file_id, s.image_id, s.file_name, "
                               "CAST(NULLIF(s.camera_model, '') AS VARCHAR) FROM SearchMatchSet s "
                               "ORDER BY NULLIF(s.camera_model, '') ASC NULLS LAST, s.rating DESC "
                               "NULLS LAST, s.file_id ASC NULLS LAST LIMIT 1000 OFFSET " +
                                   std::to_string(kFiles - 1000),
                               1);
}

// Natural-language search in the library reads (global_search_redesign_plan.md, Phase GS2):
// the store builds the relevance select of the query embeddings and joins it to the match set
// of each read.

constexpr const char*          kRelevanceModel = "relevance-test-model";

/// Query similarity of each fixture photo (a to h). The neutral similarity is 0, so the
/// relevance equals it. The scope has fewer than 30 files: a file is kept when its similarity is
/// at least SemanticVectorSearch::kMinQuerySimilarity, so d and g are not kept.
constexpr std::array<float, 8> kFixtureQuerySimilarity{0.30F, 0.50F, 0.25F, 0.05F,
                                                       0.40F, 0.60F, 0.02F, 0.45F};

/// Unit vector with cosine similarity @p similarity to axis 0. Axis 1 + @p index holds the rest,
/// so no file vector has a part on the neutral axis.
auto FileEmbeddingWithQuerySimilarity(size_t index, float similarity) -> std::vector<float> {
  std::vector<float> embedding(kSemanticEmbeddingDim, 0.0F);
  embedding.at(0)         = similarity;
  embedding.at(1 + index) = std::sqrt(1.0F - (similarity * similarity));
  return embedding;
}

auto AxisVector(size_t axis) -> std::vector<float> {
  std::vector<float> vector(kSemanticEmbeddingDim, 0.0F);
  vector.at(axis) = 1.0F;
  return vector;
}

class AlbumQueryRelevanceTest : public AlbumQueryTest {
 protected:
  /// Register the model, store one embedding per fixture photo, and return the query
  /// embeddings of the query on axis 0 (neutral text on the last axis).
  auto StoreFixtureEmbeddings(ProjectService& project) -> SemanticQueryEmbedding {
    auto&       storage = *project.GetStorage();
    std::string error;
    EXPECT_TRUE(storage.GetSemanticModelRegistry().UpsertModel(
        SemanticModelRecord{.model_key_     = kRelevanceModel,
                            .model_id_      = kRelevanceModel,
                            .revision_      = "test-rev",
                            .embedding_dim_ = kSemanticEmbeddingDim},
        &error))
        << error;
    for (const auto& row : Store(project).ListFilesInFolder(0)) {
      const auto index = index_of_.at(row.file_id_);
      EXPECT_TRUE(storage.GetSemanticEmbeddingStore().UpsertImageEmbedding(
          SemanticImageEmbeddingRecord{.file_id_   = row.file_id_,
                                       .image_id_  = row.image_id_,
                                       .model_key_ = kRelevanceModel,
                                       .embedding_ = FileEmbeddingWithQuerySimilarity(
                                           index, kFixtureQuerySimilarity.at(index))},
          &error))
          << error;
    }
    return SemanticQueryEmbedding{.model_key_ = kRelevanceModel,
                                  .dimension_ = kSemanticEmbeddingDim,
                                  .query_     = AxisVector(0),
                                  .neutral_   = AxisVector(kSemanticEmbeddingDim - 1)};
  }

  /// Fixture ids of photos named by their fixture index (a = 0 ... h = 7).
  auto IdsOf(std::initializer_list<size_t> indices) const -> std::vector<sl_element_id_t> {
    std::vector<sl_element_id_t> ids;
    for (const auto index : indices) {
      ids.push_back(ids_.at(index));
    }
    return ids;
  }

  auto ReadAllWithRelevance(ProjectService& project, const AlbumQueryOptions& options,
                            const SemanticQueryEmbedding&              relevance,
                            const std::optional<duckorm::SqlFragment>& filter = std::nullopt)
      -> AlbumQueryResult {
    return Store(project).ReadAlbumQuery(
        0, filter, options, kActiveModel,
        AlbumQueryRead{
            .offset_ = 0, .limit_ = 1000, .read_groups_ = true, .read_statistics_ = true},
        relevance);
  }
};

auto GroupCounts(const AlbumQueryResult& result) -> std::vector<std::pair<std::string, int64_t>> {
  std::vector<std::pair<std::string, int64_t>> counts;
  for (const auto& group : result.groups_) {
    counts.emplace_back(KeyText(group.key_), group.photo_count_);
  }
  return counts;
}

auto BucketCounts(const std::vector<StorageStatsBucket>& buckets)
    -> std::vector<std::pair<std::string, int>> {
  std::vector<std::pair<std::string, int>> counts;
  for (const auto& bucket : buckets) {
    counts.emplace_back(bucket.label_, bucket.count_);
  }
  return counts;
}

TEST_F(AlbumQueryRelevanceTest, SemanticResultShowsKeptFilesInRelevanceOrderOnEveryPage) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto relevance = StoreFixtureEmbeddings(project);

  // f 0.60, b 0.50, h 0.45, e 0.40, a 0.30, c 0.25; d and g are below the similarity limit.
  const auto expected  = IdsOf({5, 1, 7, 4, 0, 2});
  const auto result    = ReadAllWithRelevance(project, AlbumQueryOptions{}, relevance);
  EXPECT_EQ(RowIds(result), expected);
  EXPECT_EQ(result.unique_file_count_, 6);
  EXPECT_EQ(result.occurrence_count_, 6);

  // Pages of 4 read the same order, with no repeated and no missing file.
  std::vector<sl_element_id_t> paged;
  for (int64_t offset = 0; offset < 8; offset += 4) {
    const auto page =
        Store(project).ReadAlbumQuery(0, std::nullopt, AlbumQueryOptions{}, kActiveModel,
                                      AlbumQueryRead{.offset_ = offset, .limit_ = 4}, relevance);
    EXPECT_EQ(page.unique_file_count_, 6);
    for (const auto& row : page.rows_) {
      paged.push_back(row.photo_.file_id_);
    }
  }
  EXPECT_EQ(paged, expected);

  // Without the relevance select the same read has every file in file id order.
  auto all_ids = ids_;
  std::sort(all_ids.begin(), all_ids.end());
  EXPECT_EQ(RowIds(ReadAll(project, AlbumQueryOptions{})), all_ids);
}

TEST_F(AlbumQueryRelevanceTest, SelectedSortReplacesRelevanceOrder) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto relevance = StoreFixtureEmbeddings(project);
  const auto photo     = [this](sl_element_id_t id) -> const FixturePhoto& { return Photo(id); };
  const auto kept      = IdsOf({5, 1, 7, 4, 0, 2});

  for (const auto direction : {SortDirection::kAscending, SortDirection::kDescending}) {
    const AlbumQueryOptions options{.sort_field_     = AlbumSortField::kCaptureTime,
                                    .sort_direction_ = direction};
    const auto              result = ReadAllWithRelevance(project, options, relevance);
    EXPECT_EQ(RowIds(result),
              ExpectedFlatOrder(kept, photo, AlbumSortField::kCaptureTime, direction))
        << "direction " << static_cast<int>(direction);
    EXPECT_EQ(result.unique_file_count_, 6);
  }
  // Ascending capture time: f, e, a, then b and c (same time, file id), then h (unknown).
  EXPECT_EQ(
      RowIds(ReadAllWithRelevance(
          project, AlbumQueryOptions{.sort_field_ = AlbumSortField::kCaptureTime}, relevance)),
      IdsOf({5, 4, 0, 1, 2, 7}));
}

TEST_F(AlbumQueryRelevanceTest, GroupedSemanticResultKeepsGroupOrderAndRanksInsideGroups) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto relevance = StoreFixtureEmbeddings(project);

  // Camera groups keep their key order (unknown last); inside each group, relevance order.
  const auto cameras   = ReadAllWithRelevance(
      project, AlbumQueryOptions{.group_field_ = AlbumGroupField::kCameraModel}, relevance);
  EXPECT_EQ(GroupCounts(cameras),
            (std::vector<std::pair<std::string, int64_t>>{
                {"Canon R5", 2}, {"Nikon Z8", 2}, {"Sony A7", 1}, {"<unknown>", 1}}));
  EXPECT_EQ(RowIds(cameras), IdsOf({1, 0, 4, 2, 5, 7}));

  // Capture days keep the newest day first. Inside 2026-06-07 the relevance order (b, a, c)
  // replaces the timestamp order (b, c, a).
  const auto days = ReadAllWithRelevance(
      project, AlbumQueryOptions{.group_field_ = AlbumGroupField::kCaptureDay}, relevance);
  EXPECT_EQ(GroupCounts(days),
            (std::vector<std::pair<std::string, int64_t>>{
                {"2026-06-07", 3}, {"2026-06-06", 1}, {"2026-06-05", 1}, {"<unknown>", 1}}));
  EXPECT_EQ(RowIds(days), IdsOf({1, 0, 2, 4, 5, 7}));
}

TEST_F(AlbumQueryRelevanceTest, SemanticStatsCountOnlyKeptFiles) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto relevance = StoreFixtureEmbeddings(project);

  const auto result    = ReadAllWithRelevance(project, AlbumQueryOptions{}, relevance);
  ASSERT_TRUE(result.statistics_.has_value());
  EXPECT_EQ(result.statistics_->total_photo_count_, 6);
  EXPECT_EQ(BucketCounts(result.statistics_->camera_stats_),
            (std::vector<std::pair<std::string, int>>{
                {"Canon R5", 2}, {"Nikon Z8", 2}, {"(unknown)", 1}, {"Sony A7", 1}}));
  EXPECT_EQ(BucketCounts(result.statistics_->rating_stats_),
            (std::vector<std::pair<std::string, int>>{{"5", 2}, {"3", 3}, {"1", 1}}));

  const auto stats = Store(project).BuildFolderStats(0, std::nullopt, kActiveModel, relevance);
  EXPECT_EQ(stats.total_photo_count_, 6);
  EXPECT_EQ(BucketCounts(stats.camera_stats_), BucketCounts(result.statistics_->camera_stats_));

  // An Inspector filter combines with the kept set: rating 3 or above removes f (rating 1).
  FilterNode rating_filter{
      FilterNode::Type::Condition,
      {},
      {},
      FieldCondition{
          .field_ = FilterField::Rating, .op_ = CompareOp::GREATER_EQUAL, .value_ = int64_t{3}},
      std::nullopt};
  const auto filtered =
      ReadAllWithRelevance(project, AlbumQueryOptions{}, relevance, CompileFilter(rating_filter));
  EXPECT_EQ(RowIds(filtered), IdsOf({1, 7, 4, 0, 2}));
  ASSERT_TRUE(filtered.statistics_.has_value());
  EXPECT_EQ(filtered.statistics_->total_photo_count_, 5);
  EXPECT_EQ(BucketCounts(filtered.statistics_->camera_stats_),
            (std::vector<std::pair<std::string, int>>{
                {"Canon R5", 2}, {"Nikon Z8", 2}, {"(unknown)", 1}}));
}

TEST_F(AlbumQueryRelevanceTest, SemanticSelectAllReturnsTheKeptSet) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  const auto relevance = StoreFixtureEmbeddings(project);
  auto&      store     = Store(project);

  EXPECT_EQ(store.ReadAlbumFileIds(0, std::nullopt, AlbumQueryOptions{}, kActiveModel, 0, 1000,
                                   relevance),
            IdsOf({5, 1, 7, 4, 0, 2}));
  // The file position uses the same kept set and order.
  const auto position_of_h = store.ReadAlbumFilePosition(
      0, std::nullopt, AlbumQueryOptions{}, kActiveModel, ids_.at(7), std::nullopt, relevance);
  ASSERT_TRUE(position_of_h.has_value());
  EXPECT_EQ(position_of_h->occurrence_index_, 2);
  EXPECT_FALSE(store
                   .ReadAlbumFilePosition(0, std::nullopt, AlbumQueryOptions{}, kActiveModel,
                                          ids_.at(3), std::nullopt, relevance)
                   .has_value());
}

TEST_F(AlbumQueryRelevanceTest, SemanticReadOfAnUnregisteredModelFails) {
  ProjectService project(db_path_, meta_path_);
  BuildFixture(project);
  auto unregistered       = StoreFixtureEmbeddings(project);
  unregistered.model_key_ = "model-not-registered";
  auto& store             = Store(project);

  EXPECT_THROW((void)ReadAllWithRelevance(project, AlbumQueryOptions{}, unregistered),
               std::runtime_error);
  EXPECT_THROW((void)store.ReadAlbumFileIds(0, std::nullopt, AlbumQueryOptions{}, kActiveModel, 0,
                                            1000, unregistered),
               std::runtime_error);
  // The failed reads leave the connection usable: the same read without the search lists all.
  EXPECT_EQ(store
                .ReadAlbumFileIds(0, std::nullopt, AlbumQueryOptions{}, kActiveModel, 0, 1000,
                                  std::nullopt)
                .size(),
            ids_.size());
}

}  // namespace
}  // namespace alcedo
